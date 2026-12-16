#include "internal/render_preview.h"
#include "internal/wave_power.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrentRun>

namespace ludus::editor::wave_power
{
namespace
{
constexpr int32 DEFAULT_GRID = 128;
constexpr float64 MILLIMETRES = 1000;
constexpr float64 FINE_STEP_DIVISOR = 256;
constexpr int32 SIGNIFICANT_DIGITS = 7;
constexpr int32 DISTANCE_DECIMALS = 3;
constexpr float64 MAX_CLEARANCE = 1000;
constexpr float64 MIN_CLEARANCE = 0.001;
constexpr float64 MIN_TOLERANCE_PERCENT = 0.001;
constexpr float64 INITIAL_TOLERANCE_PERCENT = 0.1;

QString FormatValue(float64 value)
{
    return QString::number(value, 'g', SIGNIFICANT_DIGITS);
}

QString Describe(const Result& result, float64 tolerance)
{
    if (result.Error.isEmpty() == false)
        return result.Error;
    const Flux& flux = result.Power;
    const float64 residual = PERCENT * flux.Net / result.Reference;
    QString report = QStringLiteral("%1\n%2 mm   ·   %3 × %3 cells per face   ·   signed outward flux (%4)\n\n")
                         .arg(result.Model, FormatValue(result.Wavelength * MILLIMETRES))
                         .arg(result.Grid)
                         .arg(result.Units);
    for (int32 i = 0; i < FACE_COUNT; ++i)
    {
        report += QStringLiteral("%1%2   %3\n")
                      .arg(i % 2 == 0 ? QStringLiteral("−") : QStringLiteral("+"),
                           QStringLiteral("XYZ").mid(i / 2, 1),
                           FormatValue(flux.Faces[i]));
    }
    report += QStringLiteral("\nInward %1    Outward %2    Net %3\nResidual %4% of reference %5   ·   allowed ±%6%\n")
                  .arg(FormatValue(flux.Inward),
                       FormatValue(flux.Outward),
                       FormatValue(flux.Net),
                       FormatValue(residual),
                       FormatValue(result.Reference),
                       FormatValue(tolerance));
    return report;
}

QString RunScreen(const Screen& screen, Settings settings, float64 tolerance)
{
    Settings coarse = settings;
    coarse.Grid /= 2;
    const Result first = MeasureScreen(screen, coarse, FINE_STEP_DIVISOR);
    if (first.Error.isEmpty() == false)
        return first.Error;
    const Result second = MeasureScreen(screen, settings, FINE_STEP_DIVISOR / 2);
    if (second.Error.isEmpty() == false)
        return second.Error;
    const Result last = MeasureScreen(screen, settings, FINE_STEP_DIVISOR);
    if (last.Error.isEmpty() == false)
        return last.Error;
    // Sum absolute changes per face so opposing errors cannot cancel.
    float64 gridChange = 0;
    float64 stepChange = 0;
    for (int32 i = 0; i < FACE_COUNT; ++i)
    {
        gridChange += math::Abs(first.Power.Faces[i] - last.Power.Faces[i]) * PERCENT;
        stepChange += math::Abs(second.Power.Faces[i] - last.Power.Faces[i]) * PERCENT;
    }
    const float64 error = math::Abs(last.Power.Net) * PERCENT;
    const float64 variation = gridChange + stepChange;
    const QString verdict =
        error + variation <= tolerance
            ? QStringLiteral("Within tolerance on this refinement. Repeat at another clearance.")
            : (error - variation > tolerance
                   ? QStringLiteral("Outside tolerance. Refine again and inspect the boundary and missing paths.")
                   : QStringLiteral("Inconclusive. Increase the grid and repeat at another clearance."));
    return Describe(last, tolerance) +
           QStringLiteral("\nClearance %1 m   ·   derivative step λ/%2\nGrid change %3 pp   ·   step change %4 pp\n%5")
               .arg(FormatValue(settings.Clearance),
                    FormatValue(FINE_STEP_DIVISOR),
                    FormatValue(gridChange),
                    FormatValue(stepChange),
                    verdict);
}

class WavePowerView final : public QWidget
{
public:
    WavePowerView(RenderPreview* previewOrNull, QWidget* parentOrNull)
        : QWidget(parentOrNull), mPreviewOrNull(previewOrNull)
    {
        setObjectName(QStringLiteral("wavePowerTab"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        QLabel* summary =
            new QLabel(QStringLiteral("Measure signed power through a closed box around a lossless screen. "
                                      "The World calculation uses the CPU UTD edge operator and a scalar PEC model. It "
                                      "does not run your graph. "
                                      "To test another solver, load its complex probes."),
                       this);
        summary->setWordWrap(true);
        layout->addWidget(summary);
        QFormLayout* settings = new QFormLayout;
        mWavelength->setDecimals(DISTANCE_DECIMALS);
        mWavelength->setRange(MIN_WAVELENGTH_METRES * MILLIMETRES, MAX_WAVELENGTH_METRES * MILLIMETRES);
        mWavelength->setValue(DEFAULT_WAVELENGTH_METRES * MILLIMETRES);
        settings->addRow(QStringLiteral("Wavelength (mm)"), mWavelength);
        mClearance->setDecimals(DISTANCE_DECIMALS);
        mClearance->setRange(MIN_CLEARANCE, MAX_CLEARANCE);
        mClearance->setValue(DEFAULT_CLEARANCE_METRES);
        settings->addRow(QStringLiteral("Box clearance (m)"), mClearance);
        mGrid->setObjectName(QStringLiteral("wavePowerGrid"));
        for (int32 size = MIN_GRID * 2; size <= MAX_GRID; size *= 2)
        {
            mGrid->addItem(QString::number(size), size);
        }
        mGrid->setCurrentIndex(mGrid->findData(DEFAULT_GRID));
        settings->addRow(QStringLiteral("Cells per side"), mGrid);
        mTolerance->setDecimals(DISTANCE_DECIMALS);
        mTolerance->setRange(MIN_TOLERANCE_PERCENT, PERCENT);
        mTolerance->setValue(INITIAL_TOLERANCE_PERCENT);
        settings->addRow(QStringLiteral("Allowed residual (%)"), mTolerance);
        settings->addRow(QStringLiteral("Negative control"), mOmitReflection);
        connect(mOmitReflection, &QCheckBox::toggled, this, [this]() { mReport->clear(); });
        layout->addLayout(settings);
        QHBoxLayout* actions = new QHBoxLayout;
        mRun->setObjectName(QStringLiteral("measureWavePower"));
        actions->addWidget(mRun);
        actions->addWidget(mLoad);
        actions->addWidget(mCancel);
        connect(mCancel, &QPushButton::clicked, this, [this]() { cancelMeasurement(); });
        actions->addStretch();
        layout->addLayout(actions);
        mReport->setReadOnly(true);
        mReport->setObjectName(QStringLiteral("wavePowerReport"));
        mReport->setPlaceholderText(
            QStringLiteral("Use a point light above one XY screen and a passive sensor wall below. The screen is "
                           "treated as a perfect conductor regardless of its RGB material."));
        layout->addWidget(mReport);
        connect(mRun, &QPushButton::clicked, this, [this]() { measure(); });
        connect(mLoad, &QPushButton::clicked, this, [this]() { load(); });
        connect(&mWatcher, &QFutureWatcher<QString>::finished, this, [this]() {
            setBusy(false);
            if (mIsStale == false)
                mReport->setPlainText(mWatcher.result());
        });
        for (QDoubleSpinBox* input : {mWavelength, mClearance, mTolerance})
        {
            connect(input, &QDoubleSpinBox::valueChanged, this, [this]() { mReport->clear(); });
        }
        connect(mGrid, &QComboBox::currentIndexChanged, this, [this]() { mReport->clear(); });
        if (previewOrNull != nullptr)
        {
            connect(previewOrNull, &RenderPreview::Changed, this, [this]() { checkIdentity(); });
            connect(previewOrNull, &RenderPreview::Stopped, this, [this]() { invalidate(); });
            connect(previewOrNull, &QObject::destroyed, this, [this]() {
                invalidate();
                mRun->setEnabled(false);
            });
        }
        setBusy(false);
    }

    ~WavePowerView() override
    {
        cancelMeasurement();
    }

private:
    void cancelMeasurement()
    {
        if (mCancelled.isNull() == false)
            mCancelled->storeRelaxed(1);
    }
    void invalidate()
    {
        if (mIsWorld == true)
        {
            cancelMeasurement();
            mIsStale = true;
            mReport->setPlainText(QStringLiteral("The World changed. Measure again with the current scene."));
        }
    }
    void checkIdentity()
    {
        if (mPreviewOrNull.isNull() == true || mPreviewOrNull->Scene().Identity != mIdentity)
            invalidate();
    }
    void setBusy(bool isBusy)
    {
        mRun->setEnabled(isBusy == false && mPreviewOrNull.isNull() == false);
        mLoad->setEnabled(isBusy == false);
        mCancel->setEnabled(isBusy);
        mWavelength->setEnabled(isBusy == false);
        mClearance->setEnabled(isBusy == false);
        mGrid->setEnabled(isBusy == false);
        mOmitReflection->setEnabled(isBusy == false);
        mTolerance->setEnabled(isBusy == false);
        if (isBusy == true)
        {
            mCancelled = Cancellation::create(0);
            mIsStale = false;
            mReport->setPlainText(QStringLiteral("Integrating signed wave flux…"));
        }
    }
    void measure()
    {
        if (mPreviewOrNull.isNull() == true)
            return;
        mIsWorld = true;
        const RenderScene& scene = mPreviewOrNull->Scene();
        mIdentity = scene.Identity;
        Screen screen;
        const QString error = ExtractScreen(scene, screen);
        if (error.isEmpty() == false)
        {
            mReport->setPlainText(error);
            return;
        }
        setBusy(true);
        const Settings settings{mWavelength->value() / MILLIMETRES,
                                mClearance->value(),
                                mGrid->currentData().toInt(),
                                mOmitReflection->isChecked() == false,
                                mCancelled};
        mWatcher.setFuture(QtConcurrent::run(
            [screen, settings, tolerance = mTolerance->value()]() { return RunScreen(screen, settings, tolerance); }));
    }
    void load()
    {
        const QString path = QFileDialog::getOpenFileName(this,
                                                          QStringLiteral("Load closed-box fields"),
                                                          {},
                                                          QStringLiteral("Complex wave probes (*.luwave)"));
        if (path.isEmpty() == true)
            return;
        mIsWorld = false;
        setBusy(true);
        mWatcher.setFuture(QtConcurrent::run([path, tolerance = mTolerance->value(), cancelled = mCancelled]() {
            const Result result = ReadFields(path, cancelled);
            QString report = path + QStringLiteral("\n") + Describe(result, tolerance);
            if (result.Error.isEmpty() == true)
            {
                report += math::Abs(result.Power.Net / result.Reference) * PERCENT <= tolerance
                              ? QStringLiteral("Within tolerance for this file.")
                              : QStringLiteral("Outside tolerance for this file.");
                report += QStringLiteral(" Check convergence with finer probes and independent runs.");
            }
            return report;
        }));
    }
    QPointer<RenderPreview> mPreviewOrNull;
    QDoubleSpinBox* mWavelength = new QDoubleSpinBox(this);
    QDoubleSpinBox* mClearance = new QDoubleSpinBox(this);
    QDoubleSpinBox* mTolerance = new QDoubleSpinBox(this);
    QCheckBox* mOmitReflection = new QCheckBox(QStringLiteral("Omit the specular field"), this);
    QComboBox* mGrid = new QComboBox(this);
    QPushButton* mRun = new QPushButton(QStringLiteral("Measure PEC screen"), this);
    Cancellation mCancelled;
    QPushButton* mCancel = new QPushButton(QStringLiteral("Cancel"), this);
    QPushButton* mLoad = new QPushButton(QStringLiteral("Load complex probes…"), this);
    QPlainTextEdit* mReport = new QPlainTextEdit(this);
    QFutureWatcher<QString> mWatcher;
    QByteArray mIdentity;
    bool mIsWorld = false;
    bool mIsStale = false;
};
} // namespace
QWidget* CreateView(RenderPreview* previewOrNull, QWidget* parentOrNull)
{
    return new WavePowerView(previewOrNull, parentOrNull);
}
} // namespace ludus::editor::wave_power
