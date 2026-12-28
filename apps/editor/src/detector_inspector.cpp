#include "internal/detector_sweep.h"

#include "internal/render_scene.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTemporaryFile>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
namespace
{
constexpr int32 WINDOW_WIDTH = 940;
constexpr int32 WINDOW_HEIGHT = 760;
constexpr int32 PLOT_HEIGHT = 230;
constexpr int32 DIGITS = 8;
constexpr int32 HEXADECIMAL = 16;
constexpr float64 HALF_TURN = 180;
constexpr float64 DEGREES_PER_RADIAN = HALF_TURN / math::kPi;

QString FormatNumber(float64 value)
{
    return QString::number(value, 'g', DIGITS);
}
QString FormatPosition(math::Vector3d positionWorld)
{
    return QStringLiteral("(%1, %2, %3)")
        .arg(FormatNumber(positionWorld.X), FormatNumber(positionWorld.Y), FormatNumber(positionWorld.Z));
}
QString FormatAxis(math::Vector3 axisWorld)
{
    return FormatPosition(
        {static_cast<float64>(axisWorld.X), static_cast<float64>(axisWorld.Y), static_cast<float64>(axisWorld.Z)});
}
QString DescribeLeg(renderer::DetectorLeg leg)
{
    switch (leg)
    {
        case renderer::DetectorLeg::Clear:
            return QStringLiteral("clear");
        case renderer::DetectorLeg::Screen:
            return QStringLiteral("blocked by half-plane");
        case renderer::DetectorLeg::Geometry:
            return QStringLiteral("blocked by mesh or other geometry");
        case renderer::DetectorLeg::Untested:
            return QStringLiteral("not tested");
    }
    return {};
}

enum class Track : uint8
{
    Real,
    Imaginary,
    Phase,
    Power,
    Count,
};
QString GetTrackName(Track track)
{
    switch (track)
    {
        case Track::Real:
            return QStringLiteral("Real");
        case Track::Imaginary:
            return QStringLiteral("Imaginary");
        case Track::Phase:
            return QStringLiteral("Phase (°)");
        case Track::Power:
            return QStringLiteral("Power");
        case Track::Count:
            break;
    }
    return {};
}
bool TryGetValue(const VirtualDetectorCell& cell, Track track, float64& outValue)
{
    if (cell.Status != VirtualDetectorStatus::Measured)
    {
        return false;
    }
    switch (track)
    {
        case Track::Real:
            outValue = cell.Field.Real;
            return true;
        case Track::Imaginary:
            outValue = cell.Field.Imaginary;
            return true;
        case Track::Phase:
            if (cell.Field.Real == 0 && cell.Field.Imaginary == 0)
            {
                return false;
            }
            outValue = math::Atan2(cell.Field.Imaginary, cell.Field.Real) * DEGREES_PER_RADIAN;
            return true;
        case Track::Power:
            outValue = cell.RelativePower;
            return true;
        case Track::Count:
            break;
    }
    return false;
}

class DetectorPlot final : public QWidget
{
public:
    explicit DetectorPlot(QWidget* parentOrNull) : QWidget(parentOrNull)
    {
        setMinimumHeight(PLOT_HEIGHT);
        setAccessibleName(QStringLiteral("Field and relative power by column"));
    }
    void Show(const DetectorMeasurement& measurement, uint32 selected)
    {
        mMeasurement = measurement;
        mSelected = selected;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().base());
        if (mMeasurement.Cells.isEmpty() == true)
        {
            return;
        }
        painter.setRenderHint(QPainter::Antialiasing);
        constexpr int32 TRACKS = static_cast<int32>(Track::Count);
        constexpr int32 PADDING = 6;
        const int32 left = fontMetrics().horizontalAdvance(QStringLiteral("Imaginary   −000.0000   "));
        const int32 band = height() / TRACKS;
        const uint32 columns = mMeasurement.Detector.Columns;
        const uint32 start = mSelected - mSelected % columns;
        const float64 spacing = static_cast<float64>(width() - left - PADDING * 2) / columns;
        const auto getX = [left, spacing](uint32 column) { return left + (column + 0.5) * spacing; };
        for (int32 index = 0; index < TRACKS; ++index)
        {
            const Track track = static_cast<Track>(index);
            const int32 top = index * band + PADDING;
            const int32 bottom = (index + 1) * band - PADDING;
            float64 low = track == Track::Phase ? -HALF_TURN : 0;
            float64 high = track == Track::Phase ? HALF_TURN : 0;
            float64 value = 0;
            for (uint32 column = 0; column < columns; ++column)
            {
                if (TryGetValue(mMeasurement.Cells.at(start + column), track, value) == true)
                {
                    low = math::Min(low, value);
                    high = math::Max(high, value);
                }
            }
            if (low == high)
            {
                high = 1;
            }
            const auto getY = [top, bottom, low, high](float64 sample) {
                return bottom - (sample - low) / (high - low) * (bottom - top);
            };
            painter.setPen(palette().text().color());
            painter.drawText(PADDING, (top + bottom) / 2, GetTrackName(track));
            constexpr int32 SCALE_DIGITS = 3;
            const QRect labels(PADDING, top, left - PADDING * 2, bottom - top);
            painter.drawText(labels, Qt::AlignTop | Qt::AlignRight, QString::number(high, 'g', SCALE_DIGITS));
            painter.drawText(labels, Qt::AlignBottom | Qt::AlignRight, QString::number(low, 'g', SCALE_DIGITS));
            painter.setPen(palette().mid().color());
            painter.drawLine(QPointF(left, getY(0)), QPointF(width() - PADDING, getY(0)));
            const float64 cursor = getX(mSelected % columns);
            painter.drawLine(QPointF(cursor, top), QPointF(cursor, bottom));
            painter.setPen(QPen(palette().highlight(), 2));
            bool hasPrevious = false;
            QPointF previous;
            float64 last = 0;
            for (uint32 column = 0; column < columns; ++column)
            {
                if (TryGetValue(mMeasurement.Cells.at(start + column), track, value) == false)
                {
                    hasPrevious = false;
                    continue;
                }
                const QPointF point(getX(column), getY(value));
                if (hasPrevious == true && (track != Track::Phase || math::Abs(value - last) <= HALF_TURN))
                {
                    painter.drawLine(previous, point);
                }
                else
                {
                    painter.drawPoint(point);
                }
                if (start + column == mSelected)
                {
                    constexpr float64 MARK_RADIUS = 3;
                    painter.drawEllipse(point, MARK_RADIUS, MARK_RADIUS);
                }
                previous = point;
                last = value;
                hasPrevious = true;
            }
        }
    }

private:
    DetectorMeasurement mMeasurement;
    uint32 mSelected = 0;
};

QString DescribeTrial(const DetectorTrial& trial)
{
    const renderer::VirtualDetector& detector = trial.Measurement.Detector;
    constexpr int32 LENGTH_DIGITS = 6;
    const QString width = trial.OpeningWorld == 0
                              ? QStringLiteral("No screens")
                              : QStringLiteral("Slit %1 m")
                                    .arg(QString::number(static_cast<float64>(trial.OpeningWorld), 'g', LENGTH_DIGITS));
    const VirtualDetectorCell& cell = trial.Measurement.Cells[trial.Cell];
    return QStringLiteral("%1   ·   %2 × %3   ·   %4   ·   %5")
        .arg(width)
        .arg(detector.Columns)
        .arg(detector.Rows)
        .arg(detector.FootprintSamples == 1 ? QStringLiteral("Point") : QStringLiteral("Area mean"),
             cell.Status == VirtualDetectorStatus::Measured
                 ? QStringLiteral("Power %1").arg(FormatNumber(cell.RelativePower))
                 : QStringLiteral("Unresolved"));
}

class DetectorInspector final : public QDialog
{
public:
    DetectorInspector(QWidget& inoutParent,
                      const RenderScene& scene,
                      const DetectorMeasurement& measurement,
                      int32 selectedCell)
        : QDialog(&inoutParent), mScene(scene), mOriginal(measurement)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName(QStringLiteral("detectorInspector"));
        setWindowTitle(QStringLiteral("Detector • Field inspector"));
        resize(WINDOW_WIDTH, WINDOW_HEIGHT);
        QVBoxLayout* layout = new QVBoxLayout(this);
        QHBoxLayout* selection = new QHBoxLayout;
        mTrial->setObjectName(QStringLiteral("detectorTrial"));
        mTrial->setAccessibleName(QStringLiteral("Measurement"));
        mTrial->addItem(QStringLiteral("Original measurement"));
        selection->addWidget(mTrial, 1);
        const renderer::VirtualDetector& grid = measurement.Detector;
        const uint32 cell =
            selectedCell < 0 ? grid.Rows / 2 * grid.Columns + grid.Columns / 2 : static_cast<uint32>(selectedCell);
        QHBoxLayout* coordinates = new QHBoxLayout(mSelection);
        coordinates->setContentsMargins(0, 0, 0, 0);
        addCount(*coordinates,
                 QStringLiteral("Column"),
                 mColumn,
                 static_cast<int32>(grid.Columns),
                 cell % grid.Columns);
        addCount(*coordinates, QStringLiteral("Row"), mRow, static_cast<int32>(grid.Rows), cell / grid.Columns);
        selection->addWidget(mSelection);
        layout->addLayout(selection);
        mCoordinate->setTextInteractionFlags(Qt::TextSelectableByMouse);
        mCoordinate->setWordWrap(true);
        layout->addWidget(mCoordinate);
        layout->addWidget(mPlot, 2);
        mPath->setAccessibleName(QStringLiteral("Centre path"));
        mPath->setObjectName(QStringLiteral("detectorPath"));
        layout->addWidget(mPath);
        mLeg->setWordWrap(true);
        mLeg->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(mLeg);
        mReport->setReadOnly(true);
        layout->addWidget(mReport, 1);
        QHBoxLayout* experiment = new QHBoxLayout;
        const renderer::VirtualDetector& detector = scene.Detector.Detector;
        addCount(*experiment, QStringLiteral("Alternate columns"), mColumns, 0, alternateCount(detector.Columns));
        addCount(*experiment, QStringLiteral("Rows"), mRows, 0, alternateCount(detector.Rows));
        experiment->addStretch();
        experiment->addWidget(mRun);
        experiment->addWidget(mRecipe);
        experiment->addWidget(mSave);
        experiment->addWidget(mOpen);
        layout->addLayout(experiment);
        mStatus->setWordWrap(true);
        mStatus->setTextFormat(Qt::PlainText);
        layout->addWidget(mStatus);
        mRun->setObjectName(QStringLiteral("runDetectorSweep"));
        mSave->setEnabled(false);
        connect(mPath, &QComboBox::currentIndexChanged, this, [this]() { showLeg(); });
        connect(mTrial, &QComboBox::currentIndexChanged, this, [this]() { refresh(); });
        for (QSpinBox* count : {mColumn, mRow, mColumns, mRows})
        {
            connect(count, &QSpinBox::valueChanged, this, [this]() { refresh(); });
        }
        connect(mRun, &QPushButton::clicked, this, [this]() { run(makePlan()); });
        connect(mRecipe, &QPushButton::clicked, this, [this]() { save(false); });
        connect(mSave, &QPushButton::clicked, this, [this]() { save(true); });
        connect(mOpen, &QPushButton::clicked, this, [this]() { openExperiment(); });
        connect(&mWriter, &QFutureWatcher<QString>::finished, this, [this]() {
            setEnabled(true);
            mStatus->setText(mWriter.result());
        });
        connect(&mWorker, &QFutureWatcher<DetectorSweep>::finished, this, [this]() { acceptSweep(mWorker.result()); });
        refresh();
    }

private:
    static uint32 alternateCount(uint32 count)
    {
        constexpr uint32 REFINEMENT = 3;
        return count <= REFINEMENT ? count * REFINEMENT : (count / 2) | 1U;
    }
    static void addCount(QHBoxLayout& inoutLayout, const QString& title, QSpinBox* count, int32 extent, uint32 value)
    {
        LUDUS_ASSERT(count != nullptr);
        QLabel* label = new QLabel(title);
        label->setBuddy(count);
        count->setAccessibleName(title);
        count->setRange(extent == 0 ? 1 : 0,
                        extent == 0 ? static_cast<int32>(renderer::MAX_VIRTUAL_DETECTOR_CELLS) : extent - 1);
        count->setValue(static_cast<int32>(value));
        inoutLayout.addWidget(label);
        inoutLayout.addWidget(count);
    }
    [[nodiscard]] uint32 getOriginalCell() const
    {
        return static_cast<uint32>(mRow->value()) * mOriginal.Detector.Columns + static_cast<uint32>(mColumn->value());
    }
    [[nodiscard]] DetectorSweep makePlan() const
    {
        return PlanDetectorSweep(mScene, getOriginalCell(), QSize(mColumns->value(), mRows->value()));
    }
    void refresh()
    {
        const bool isOriginal = mTrial->currentIndex() == 0;
        const bool canSelect = isOriginal == true && mOriginal.Cells.isEmpty() == false;
        mSelection->setVisible(canSelect);
        mColumns->setEnabled(isOriginal);
        mRows->setEnabled(isOriginal);
        mSelected = getOriginalCell();
        mShown = mOriginal;
        if (isOriginal == false)
        {
            const DetectorTrial& trial = mResults.Trials.at(mTrial->currentIndex() - 1);
            mSelected = trial.Cell;
            mShown = trial.Measurement;
        }
        const DetectorSweep plan = makePlan();
        const bool canRun = canSelect == true && plan.Error.isEmpty() == true &&
                            AreDetectorsEqual(mOriginal.Detector, mScene.Detector.Detector) == true;
        mRun->setEnabled(canRun);
        mRecipe->setEnabled(canRun);
        if (isOriginal == false)
        {
            mStatus->setText(QStringLiteral("Frozen CPU results • %1 trials at the same world coordinate. Choose "
                                            "Original measurement to plan a new sweep.")
                                 .arg(mResults.Trials.size()));
        }
        else if (canRun == true)
        {
            mStatus->setText(QStringLiteral("%1 trials • %2 field samples • half, original and double opening at both "
                                            "resolutions, then point and area without screens.")
                                 .arg(plan.Trials.size())
                                 .arg(plan.Recipe.value(QStringLiteral("samples")).toInt()));
        }
        else
        {
            mStatus->setText(
                canSelect == false || plan.Error.isEmpty() == true
                    ? QStringLiteral("Measure the current slit World to plan a sweep, or open a saved experiment.")
                    : plan.Error);
        }
        if (mShown.Cells.isEmpty() == true)
        {
            mCoordinate->clear();
            mReport->clear();
            mPlot->Show({}, 0);
            mPath->clear();
            mLeg->clear();
            mPath->setEnabled(false);
            return;
        }
        mPath->setEnabled(true);
        const renderer::VirtualDetector& detector = mShown.Detector;
        const VirtualDetectorCell& cell = mShown.Cells.at(mSelected);
        mCoordinate->setText(
            QStringLiteral("Row %1   ·   Columns 0 – %2 along X %3   ·   Y %4\nColumn %5 at %6 m   ·   %7")
                .arg(mSelected / detector.Columns)
                .arg(detector.Columns - 1)
                .arg(FormatAxis(detector.AxisXWorld), FormatAxis(detector.AxisYWorld))
                .arg(mSelected % detector.Columns)
                .arg(FormatPosition(cell.PositionWorld),
                     cell.Status == VirtualDetectorStatus::Measured
                         ? QStringLiteral("Re %1   Im %2   Phase (°) %3   Power %4")
                               .arg(FormatNumber(cell.Field.Real),
                                    FormatNumber(cell.Field.Imaginary),
                                    DescribeDetectorPhase(cell),
                                    FormatNumber(cell.RelativePower))
                         : QString::fromUtf8(renderer::DescribeVirtualDetectorStatus(cell.Status))));
        mPlot->Show(mShown, mSelected);
        mReport->setPlainText(DescribeDetectorMeasurement(mShown));
        const QSignalBlocker blocker(mPath);
        const int32 previous = mPath->currentIndex();
        mPath->clear();
        mPath->addItem(QStringLiteral("Direct   •   Source → detector"));
        if (mShown.Paths.isEmpty() == false)
        {
            const renderer::DetectorPaths& paths = mShown.Paths.at(mSelected);
            for (uint32 index = 0; index < paths.EdgeCount; ++index)
            {
                const renderer::DetectorEdgePath& edge = paths.Edges[index];
                const QString name = QStringLiteral("Edge %1   •   %2 m")
                                         .arg(edge.SourceId, 0, HEXADECIMAL)
                                         .arg(FormatPosition(edge.PointWorld));
                mPath->addItem(name + QStringLiteral("   •   Source → edge   •   ") + DescribeLeg(edge.Incident));
                mPath->addItem(name + QStringLiteral("   •   Edge → detector   •   ") + DescribeLeg(edge.Outgoing));
            }
        }
        mPath->setCurrentIndex(previous >= 0 && previous < mPath->count() ? previous : 0);
        showLeg();
    }
    void showLeg()
    {
        if (mShown.Paths.isEmpty() == true)
        {
            mLeg->setText(QStringLiteral("No centre path records in this file. Measure again for leg visibility."));
            return;
        }
        const renderer::DetectorPaths& paths = mShown.Paths.at(mSelected);
        const int32 leg = mPath->currentIndex();
        if (leg <= 0)
        {
            mLeg->setText(
                QStringLiteral("Direct • %1. %2")
                    .arg(
                        DescribeLeg(paths.Direct),
                        mShown.Cells.at(mSelected).HasBlockedPath == true
                            ? QStringLiteral(
                                  "Geometry blocked a path within this footprint. Check both legs of each centre term.")
                            : QString()));
            return;
        }
        const renderer::DetectorEdgePath& edge = paths.Edges[static_cast<usize>((leg - 1) / 2)];
        mLeg->setText(
            QStringLiteral("Source → edge %1   ·   Edge → detector %2   ·   Candidate Re %3   Im %4   ·   %5")
                .arg(DescribeLeg(edge.Incident),
                     DescribeLeg(edge.Outgoing),
                     FormatNumber(edge.Field.Real),
                     FormatNumber(edge.Field.Imaginary),
                     edge.Incident == renderer::DetectorLeg::Clear && edge.Outgoing == renderer::DetectorLeg::Clear
                         ? QStringLiteral("Both legs clear")
                         : QStringLiteral("Term excluded")));
    }

    void run(const DetectorSweep& plan)
    {
        if (plan.Error.isEmpty() == false)
        {
            mStatus->setText(plan.Error);
            return;
        }
        setEnabled(false);
        mStatus->setText(QStringLiteral("Measuring frozen World…"));
        mWorker.setFuture(QtConcurrent::run([scene = mScene, plan]() { return RunDetectorSweep(scene, plan); }));
    }
    void acceptSweep(const DetectorSweep& result)
    {
        setEnabled(true);
        if (result.Error.isEmpty() == false)
        {
            mStatus->setText(result.Error);
            return;
        }
        mResults = result;
        const QSignalBlocker blocker(mTrial);
        mTrial->clear();
        mTrial->addItem(QStringLiteral("Original measurement"));
        for (const DetectorTrial& trial : result.Trials)
        {
            mTrial->addItem(DescribeTrial(trial));
        }
        mTrial->setCurrentIndex(1);
        mSave->setEnabled(true);
        refresh();
    }
    void save(bool shouldIncludeEvidence)
    {
        const QString path =
            QFileDialog::getSaveFileName(this,
                                         QStringLiteral("Save detector experiment"),
                                         shouldIncludeEvidence == true ? QStringLiteral("slit.results.json")
                                                                       : QStringLiteral("slit.luexperiment.json"),
                                         QStringLiteral("Detector experiment (*.json)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        const DetectorSweep sweep = shouldIncludeEvidence == true ? mResults : makePlan();
        setEnabled(false);
        mStatus->setText(QStringLiteral("Saving detector experiment…"));
        mWriter.setFuture(QtConcurrent::run([path, sweep, shouldIncludeEvidence]() {
            const QByteArray bytes = EncodeDetectorSweep(sweep, shouldIncludeEvidence);
            if (shouldIncludeEvidence == true)
            {
                // Publish the complete file without replacing a prior run.
                QTemporaryFile result(path + QStringLiteral(".XXXXXX"));
                if (result.open() == false || result.write(bytes) != bytes.size() || result.flush() == false ||
                    result.rename(path) == false)
                {
                    return QStringLiteral("Could not save results to %1. Choose a new name in a writable folder.")
                        .arg(path);
                }
                result.setAutoRemove(false);
            }
            else
            {
                QSaveFile file(path);
                if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() ||
                    file.commit() == false)
                {
                    return QStringLiteral("Could not save %1. Choose a writable folder.").arg(path);
                }
            }
            return QStringLiteral("Saved %1").arg(path);
        }));
    }
    void openExperiment()
    {
        const QString path = QFileDialog::getOpenFileName(this,
                                                          QStringLiteral("Open results or replay a detector recipe"),
                                                          {},
                                                          QStringLiteral("Detector experiment (*.json)"));
        if (path.isEmpty() == true)
        {
            return;
        }
        setEnabled(false);
        mStatus->setText(QStringLiteral("Opening results or replaying recipe…"));
        mWorker.setFuture(QtConcurrent::run([scene = mScene, path]() {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly) == false || file.size() > MAX_SWEEP_BYTES)
            {
                DetectorSweep failure;
                failure.Error =
                    QStringLiteral("Choose a readable detector experiment of at most %1 bytes.").arg(MAX_SWEEP_BYTES);
                return failure;
            }
            const DetectorSweep result = DecodeDetectorSweep(file.read(MAX_SWEEP_BYTES + 1), scene);
            if (result.Error.isEmpty() == true && result.Trials.first().Measurement.Cells.isEmpty() == true)
            {
                return RunDetectorSweep(scene, result);
            }
            return result;
        }));
    }
    RenderScene mScene;
    DetectorMeasurement mOriginal;
    DetectorMeasurement mShown;
    uint32 mSelected = 0;
    DetectorSweep mResults;
    QFutureWatcher<DetectorSweep> mWorker;
    QFutureWatcher<QString> mWriter;
    QComboBox* mTrial = new QComboBox(this);
    QWidget* mSelection = new QWidget(this);
    QSpinBox* mColumn = new QSpinBox(this);
    QSpinBox* mRow = new QSpinBox(this);
    QLabel* mCoordinate = new QLabel(this);
    DetectorPlot* mPlot = new DetectorPlot(this);
    QComboBox* mPath = new QComboBox(this);
    QLabel* mLeg = new QLabel(this);
    QPlainTextEdit* mReport = new QPlainTextEdit(this);
    QSpinBox* mColumns = new QSpinBox(this);
    QSpinBox* mRows = new QSpinBox(this);
    QPushButton* mRun = new QPushButton(QStringLiteral("Run sweep"), this);
    QPushButton* mRecipe = new QPushButton(QStringLiteral("Save recipe…"), this);
    QPushButton* mSave = new QPushButton(QStringLiteral("Save results…"), this);
    QPushButton* mOpen = new QPushButton(QStringLiteral("Open / replay…"), this);
    QLabel* mStatus = new QLabel(this);
};
} // namespace

void OpenDetectorInspector(QWidget& inoutParent,
                           const RenderScene& scene,
                           const DetectorMeasurement& measurement,
                           int32 selectedCell)
{
    DetectorInspector* inspector = new DetectorInspector(inoutParent, scene, measurement, selectedCell);
    inspector->show();
}
} // namespace ludus::editor
