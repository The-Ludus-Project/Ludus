#include "internal/camera_take_dialog.h"

#include "internal/world_sequence_timeline.h"

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QComboBox>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
using Status = sequence::SequenceContentStatus;

constexpr int DIALOG_WIDTH = 780;
constexpr int TABLE_HEIGHT = 250;
constexpr int SCALE_DIGITS = 4;
constexpr int ERROR_DIGITS = 4;
constexpr float64 MIN_SCALE = 0.01;
constexpr float64 MAX_SCALE = 1000;
constexpr float64 MIN_ERROR = 0.0001;
constexpr float64 MAX_ERROR = 100;
// Well below visible shake, so the raw camera still reads as handheld.
constexpr float64 DEFAULT_POSITION_ERROR = 0.001;
constexpr float64 DEFAULT_ROTATION_ERROR = 0.05;
constexpr int DEFAULT_SMOOTHING_MILLISECONDS = 200;
constexpr int SMOOTHING_STEP_MILLISECONDS = 50;
constexpr int DEFAULT_BUDGET = 4096;
constexpr int TIME_STEPS = 1000;
constexpr uint64 MICROSECONDS_PER_MILLISECOND = 1000;
constexpr float64 MICROSECONDS_PER_SECOND = 1.0e6;
constexpr float64 MILLIMETRES_PER_METRE = 1000;
constexpr float64 PERCENT = 100;
constexpr int REPORT_DIGITS = 2;
/// A fitted scale closer than this to the entered one is within handheld tracking noise.
constexpr float64 SCALE_TOLERANCE = 0.001;

enum Column : int
{
    TimeColumn,
    EventColumn,
    RawColumn,
    StabilizedColumn,
    ColumnCount,
};

/// A time cell that sorts by its seek position instead of its text.
class TimeItem final : public QTableWidgetItem
{
public:
    using QTableWidgetItem::QTableWidgetItem;

    bool operator<(const QTableWidgetItem& other) const override
    {
        return data(Qt::UserRole).toInt() < other.data(Qt::UserRole).toInt();
    }
};

QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString GetBreakName(sequence::CameraTakeBreak kind)
{
    switch (kind)
    {
        case sequence::CameraTakeBreak::TrackingLost:
            return CameraTakeDialog::tr("Tracking lost · hold, then cut");
        case sequence::CameraTakeBreak::Interval:
            return CameraTakeDialog::tr("Missing poses · hold, then cut");
        case sequence::CameraTakeBreak::Recentered:
            return CameraTakeDialog::tr("Recentered · hold, then continue from the held shot");
    }
    return {};
}

QString FormatError(const sequence::CameraTakeMarkReport& mark, const sequence::CameraTakeError& error, bool hasAngle)
{
    if (mark.IsTracked == false)
    {
        return CameraTakeDialog::tr("Not tracked");
    }
    QStringList parts{CameraTakeDialog::tr("%1 mm").arg(error.Position * MILLIMETRES_PER_METRE, 0, 'f', REPORT_DIGITS)};
    if (hasAngle == true)
    {
        parts.append(CameraTakeDialog::tr("%1°").arg(math::RadiansToDegrees(error.Rotation), 0, 'f', REPORT_DIGITS));
    }
    if (mark.HasFraming == true)
    {
        parts.append(CameraTakeDialog::tr("%1% of frame").arg(error.Framing * PERCENT, 0, 'f', REPORT_DIGITS));
    }
    return parts.join(QStringLiteral(" · "));
}

QDoubleSpinBox* MakeField(QWidget* parent, const QString& name, int digits, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* field = new QDoubleSpinBox(parent);
    field->setObjectName(name);
    field->setDecimals(digits);
    field->setRange(minimum, maximum);
    return field;
}
} // namespace

CameraTakeDialog::CameraTakeDialog(QWidget* parent,
                                   sequence::CameraTake&& take,
                                   const QString& digest,
                                   const CameraTakeHost& host)
    : QDialog(parent), mTake(Move(take)), mDigest(digest), mHost(host)
{
    setWindowTitle(tr("Import handheld camera take"));
    setObjectName(QStringLiteral("cameraTakeDialog"));
    setMinimumWidth(DIALOG_WIDTH);
    QFormLayout* layout = new QFormLayout(this);

    const float64 seconds =
        static_cast<float64>(mTake.Samples.GetLast().CaptureUs - mTake.Samples[0].CaptureUs) / MICROSECONDS_PER_SECOND;
    QLabel* summary = new QLabel(tr("%1 · %2\n%3%4 samples over %5 s · capture time ± %6 µs · gaps over %7 ms cut")
                                     .arg(ToText(mTake.Device.View()), ToText(mTake.Method.View()))
                                     .arg(mTake.IsSynthetic == true ? tr("Synthetic, not a measurement · ") : QString())
                                     .arg(mTake.Samples.GetSize())
                                     .arg(seconds, 0, 'f', REPORT_DIGITS)
                                     .arg(mTake.TimingUncertaintyUs)
                                     .arg(mTake.MaximumGapUs / MICROSECONDS_PER_MILLISECOND),
                                 this);
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    summary->setObjectName(QStringLiteral("cameraTakeSummary"));
    layout->addRow(summary);

    mStart = new QComboBox(this);
    mStart->setObjectName(QStringLiteral("cameraTakeStart"));
    mStart->addItem(tr("Current view"));
    if (mTake.HasStart == true)
    {
        mStart->addItem(tr("Shot previewed while recording"));
        mStart->setCurrentIndex(1);
    }
    layout->addRow(tr("Starting shot"), mStart);
    layout->addRow(
        tr("Lens"),
        new QLabel(
            mTake.Lens == sequence::CameraTakeLens::Device
                ? tr("Device · %1° vertical")
                      .arg(math::RadiansToDegrees(static_cast<float64>(mTake.VerticalFov)), 0, 'f', REPORT_DIGITS)
                : tr("Current view. The take records motion only."),
            this));

    mTrackingScale = MakeField(this, QStringLiteral("cameraTakeScale"), SCALE_DIGITS, MIN_SCALE, MAX_SCALE);
    mTrackingScale->setValue(1);
    mTrackingScale->setToolTip(tr("True metres for each tracked metre. Measure a known distance to calibrate it."));
    mFitScale = new QPushButton(tr("Fit to marks"), this);
    mFitScale->setObjectName(QStringLiteral("cameraTakeFitScale"));
    QHBoxLayout* scale = new QHBoxLayout;
    scale->addWidget(mTrackingScale, 1);
    scale->addWidget(mFitScale);
    layout->addRow(tr("Tracking scale"), scale);
    mUnits = MakeField(this, QStringLiteral("cameraTakeUnits"), SCALE_DIGITS, MIN_SCALE, MAX_SCALE);
    mUnits->setValue(1);
    mUnits->setToolTip(tr("Camera travel in the World for each metre of device travel."));
    layout->addRow(tr("World units per metre"), mUnits);
    mSmoothing = new QSpinBox(this);
    mSmoothing->setObjectName(QStringLiteral("cameraTakeSmoothing"));
    mSmoothing->setRange(0, static_cast<int>(sequence::MAX_CAMERA_TAKE_SMOOTHING_US / MICROSECONDS_PER_MILLISECOND));
    mSmoothing->setSingleStep(SMOOTHING_STEP_MILLISECONDS);
    mSmoothing->setValue(DEFAULT_SMOOTHING_MILLISECONDS);
    mSmoothing->setSuffix(tr(" ms"));
    layout->addRow(tr("Stabilize over ±"), mSmoothing);
    mPositionError = MakeField(this, QStringLiteral("cameraTakePositionError"), ERROR_DIGITS, MIN_ERROR, MAX_ERROR);
    mPositionError->setValue(DEFAULT_POSITION_ERROR);
    layout->addRow(tr("Position error (World units)"), mPositionError);
    mRotationError = MakeField(this, QStringLiteral("cameraTakeRotationError"), ERROR_DIGITS, MIN_ERROR, MAX_ERROR);
    mRotationError->setValue(DEFAULT_ROTATION_ERROR);
    layout->addRow(tr("Rotation error (°)"), mRotationError);
    mBudget = new QSpinBox(this);
    mBudget->setObjectName(QStringLiteral("cameraTakeBudget"));
    mBudget->setRange(2, static_cast<int>(sequence::GetSequenceContentLimits().Sampler.MaxKeys));
    mBudget->setValue(DEFAULT_BUDGET);
    layout->addRow(tr("Max keys"), mBudget);

    mReport = new QLabel(this);
    mReport->setObjectName(QStringLiteral("cameraTakeReport"));
    mReport->setTextFormat(Qt::PlainText);
    mReport->setWordWrap(true);
    layout->addRow(mReport);

    mView = new QComboBox(this);
    mView->setObjectName(QStringLiteral("cameraTakeView"));
    mView->addItem(tr("Before import"));
    mView->addItem(tr("Raw"));
    mView->addItem(tr("Stabilized"));
    mView->setCurrentIndex(static_cast<int>(View::Stabilized));
    layout->addRow(tr("Show"), mView);
    mTime = new QSlider(Qt::Horizontal, this);
    mTime->setObjectName(QStringLiteral("cameraTakeTime"));
    mTime->setRange(0, TIME_STEPS);
    mTime->setAccessibleName(tr("Time within the take"));
    mTimeText = new QLabel(this);
    QHBoxLayout* time = new QHBoxLayout;
    time->addWidget(mTime, 1);
    time->addWidget(mTimeText);
    layout->addRow(tr("Seek"), time);
    mTable = new QTableWidget(0, ColumnCount, this);
    mTable->setObjectName(QStringLiteral("cameraTakeEvents"));
    mTable->setHorizontalHeaderLabels({tr("Time"), tr("Mark or gap"), tr("Raw error"), tr("Stabilized error")});
    mTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mTable->horizontalHeader()->setStretchLastSection(true);
    mTable->verticalHeader()->hide();
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->setMinimumHeight(TABLE_HEIGHT);
    layout->addRow(mTable);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    QPushButton* preview = buttons->addButton(tr("Preview"), QDialogButtonBox::ActionRole);
    preview->setObjectName(QStringLiteral("cameraTakePreview"));
    mImport = buttons->addButton(tr("Add stabilized camera"), QDialogButtonBox::AcceptRole);
    mImport->setObjectName(QStringLiteral("cameraTakeImport"));
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    layout->addRow(buttons);

    for (QDoubleSpinBox* field : {mTrackingScale, mUnits, mPositionError, mRotationError})
    {
        connect(field, &QDoubleSpinBox::valueChanged, this, &CameraTakeDialog::invalidate);
    }
    connect(mSmoothing, &QSpinBox::valueChanged, this, &CameraTakeDialog::invalidate);
    connect(mBudget, &QSpinBox::valueChanged, this, &CameraTakeDialog::invalidate);
    connect(mStart, &QComboBox::currentIndexChanged, this, &CameraTakeDialog::invalidate);
    connect(mFitScale, &QPushButton::clicked, this, [this]() {
        mTrackingScale->setValue(mRaw.Report.FittedScale);
        convert();
    });
    connect(preview, &QPushButton::clicked, this, &CameraTakeDialog::convert);
    connect(mView, &QComboBox::currentIndexChanged, this, &CameraTakeDialog::showSample);
    connect(mTime, &QSlider::valueChanged, this, &CameraTakeDialog::showSample);
    connect(mTable, &QTableWidget::currentCellChanged, this, [this](int row) {
        const QTableWidgetItem* itemOrNull = mTable->item(row, TimeColumn);
        if (itemOrNull != nullptr)
        {
            mTime->setValue(itemOrNull->data(Qt::UserRole).toInt());
        }
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &CameraTakeDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    mFitScale->setEnabled(false);
    convert();
}

const QByteArray& CameraTakeDialog::GetCandidate() const
{
    return getShownVariant().Source;
}

uint64 CameraTakeDialog::GetCameraId() const
{
    return getShownVariant().Report.BindingId;
}

bool CameraTakeDialog::event(QEvent* event)
{
    const bool isHandled = QDialog::event(event);
    if (event->type() == QEvent::LayoutRequest && layout() != nullptr)
    {
        // A wrapped report needs more height than the form reserves. Grow instead of clipping it.
        const int needed = layout()->totalHeightForWidth(width());
        if (needed > height())
        {
            resize(width(), needed);
        }
    }
    return isHandled;
}

const CameraTakeDialog::Variant& CameraTakeDialog::getShownVariant() const
{
    return mView->currentIndex() == static_cast<int>(View::Raw) ? mRaw : mStabilized;
}

sequence::CameraTakeImport CameraTakeDialog::readSettings() const
{
    sequence::CameraTakeImport settings;
    settings.Camera.Camera = mHost.View;
    // A view through a physical camera carries its resolved optics; a new camera starts with the lens alone.
    settings.Camera.Camera.Optics = {};
    if (mStart->currentIndex() != 0)
    {
        settings.Camera.Camera.Pose = mTake.StartToWorld;
    }
    settings.StartTick = mHost.StartTick;
    settings.TrackingScale = mTrackingScale->value();
    settings.UnitsPerMetre = mUnits->value();
    settings.SmoothingUs = static_cast<uint64>(mSmoothing->value()) * MICROSECONDS_PER_MILLISECOND;
    settings.PositionError = mPositionError->value();
    settings.RotationError = math::DegreesToRadians(mRotationError->value());
    settings.MaxKeys = static_cast<usize>(mBudget->value());
    return settings;
}

bool CameraTakeDialog::tryConvert(const sequence::CameraTakeImport& settings,
                                  Variant& outVariant,
                                  QString& outError) const
{
    sequence::CameraTakeImport request = settings;
    const bool isRaw = settings.SmoothingUs == 0;
    const QByteArray label = (isRaw == true ? tr("Handheld · raw") : tr("Handheld · stabilized")).toUtf8();
    const QByteArray recipe =
        QStringLiteral("v1 camera-take take=%1 scale=%2 units=%3 smoothing_us=%4 error=%5 radians=%6")
            .arg(mDigest)
            .arg(settings.TrackingScale)
            .arg(settings.UnitsPerMetre)
            .arg(settings.SmoothingUs)
            .arg(settings.PositionError)
            .arg(settings.RotationError)
            .toUtf8();
    sequence::SequenceDocument draft;
    sequence::SequenceContentError problem;
    Variant result;
    if (request.Camera.Label.Set({label.constData(), static_cast<usize>(label.size())}) == false ||
        request.Generation.Set({recipe.constData(), static_cast<usize>(recipe.size())}) == false)
    {
        outError = tr("Shorten the numeric inputs so the generation notes fit in the sequence.");
        return false;
    }
    if (sequence::TryReadSequenceSource({mHost.Source.constData(), static_cast<usize>(mHost.Source.size())},
                                        draft,
                                        problem) != Status::Success ||
        sequence::TryImportCameraTake(mTake, request, draft, result.Report, problem) != Status::Success)
    {
        const usize needed = result.Report.PositionKeyCount + result.Report.RotationKeyCount;
        outError = problem.Reason.View().empty() == true
                       ? tr("Check %1.").arg(ToText(problem.Field.View()))
                       : tr("%1 (%2)").arg(ToText(problem.Reason.View()), ToText(problem.Field.View()));
        if (needed > request.MaxKeys)
        {
            outError += tr(" This move needs %1 keys.").arg(needed);
        }
        return false;
    }
    sequence::SequenceDefinitionView definition;
    sequencer::SequenceDiagnostic diagnostic;
    if (sequence::TryMakeSequenceDefinition(draft, definition) != Status::Success ||
        sequencer::TryPrepareSequenceScene(definition.GetDefinition(),
                                           mHost.Adapter.GetCatalog(),
                                           { .Limits = sequence::GetSequenceContentLimits() },
                                           result.Scene,
                                           diagnostic) != sequencer::SequenceStatus::Success)
    {
        outError = tr("Rebind the sequence's missing World objects, then import the take again.");
        return false;
    }
    content::Bytes bytes;
    if (sequence::TryWriteSequenceSource(draft, bytes, problem) != Status::Success)
    {
        outError = tr("The sequence would exceed its size limit. Allow a larger error or split the take.");
        return false;
    }
    result.Source =
        QByteArray(reinterpret_cast<const char*>(bytes.Data().data()), static_cast<qsizetype>(bytes.Data().size()));
    result.IsReady = true;
    outVariant = Move(result);
    return true;
}

void CameraTakeDialog::convert()
{
    invalidate();
    if (mHost.IsCurrent() == false)
    {
        mReport->setText(tr("The World or sequence changed. Cancel and import the take again."));
        return;
    }
    sequence::CameraTakeImport settings = readSettings();
    Variant raw;
    Variant stabilized;
    QString error;
    const bool hasStabilized = settings.SmoothingUs != 0;
    if (hasStabilized == true && tryConvert(settings, stabilized, error) == false)
    {
        mReport->setText(error);
        return;
    }
    // A shaken raw path can need more keys than its stabilized version. Report that without hiding the other.
    settings.SmoothingUs = 0;
    const bool hasRaw = tryConvert(settings, raw, error);
    if (hasRaw == false && hasStabilized == false)
    {
        mReport->setText(error);
        return;
    }
    mRaw = Move(raw);
    mStabilized = Move(stabilized);
    mIsValid = true;
    if (getShownVariant().IsReady == false)
    {
        mView->setCurrentIndex(static_cast<int>(hasRaw == true ? View::Raw : View::Stabilized));
    }
    const float64 fitted = (hasRaw == true ? mRaw : mStabilized).Report.FittedScale;
    mFitScale->setEnabled(hasRaw == true && fitted != 0 &&
                          math::Abs(fitted - mTrackingScale->value()) > SCALE_TOLERANCE);
    describe();
    if (hasRaw == false)
    {
        mReport->setText(mReport->text() + QStringLiteral("\n") + tr("Raw is unavailable: %1").arg(error));
    }
    fillTable();
    showSample();
}

void CameraTakeDialog::invalidate()
{
    // Keep the last validated comparison visible while the settings are edited.
    mIsValid = false;
    mImport->setEnabled(false);
    mFitScale->setEnabled(false);
    mReport->setText(tr("Preview to compare the camera before adding it."));
}

void CameraTakeDialog::describe()
{
    const Variant& shown = mStabilized.IsReady == true ? mStabilized : mRaw;
    const sequence::CameraTakeReport& report = shown.Report;
    QStringList lines{
        tr("%1 – %2 · %3 tracked poses · %4 gaps · longest bridged interval %5 ms")
            .arg(mHost.FormatTime(report.FirstTick), mHost.FormatTime(report.LastTick))
            .arg(report.TrackedCount)
            .arg(report.Gaps.GetSize())
            .arg(static_cast<float64>(report.LongestIntervalUs) / static_cast<float64>(MICROSECONDS_PER_MILLISECOND),
                 0,
                 'f',
                 1)};
    if (mRaw.IsReady == true)
    {
        lines.append(tr("Raw: %1 position and %2 rotation keys")
                         .arg(mRaw.Report.PositionKeyCount)
                         .arg(mRaw.Report.RotationKeyCount));
    }
    if (mStabilized.IsReady == true)
    {
        lines.append(tr("Stabilized: %1 position and %2 rotation keys · moved by at most %3 and %4°")
                         .arg(mStabilized.Report.PositionKeyCount)
                         .arg(mStabilized.Report.RotationKeyCount)
                         .arg(mStabilized.Report.PositionChange, 0, 'f', ERROR_DIGITS)
                         .arg(math::RadiansToDegrees(mStabilized.Report.RotationChange), 0, 'f', REPORT_DIGITS));
    }
    if (report.FittedScale != 0)
    {
        lines.append(tr("The marks fit a tracking scale of %1.").arg(report.FittedScale, 0, 'f', SCALE_DIGITS));
    }
    else if (mTake.Marks.IsEmpty() == true)
    {
        lines.append(tr("This take has no reference marks, so its accuracy is unknown."));
    }
    mReport->setText(lines.join(QStringLiteral("\n")));
}

void CameraTakeDialog::fillTable()
{
    const sequence::CameraTakeReport& report = (mRaw.IsReady == true ? mRaw : mStabilized).Report;
    const QSignalBlocker blocker(mTable);
    mTable->setRowCount(0);
    const auto addRow = [&](float64 fraction, const QString& event, const QString& raw, const QString& stabilized) {
        const int row = mTable->rowCount();
        mTable->insertRow(row);
        const int position = qRound(fraction * TIME_STEPS);
        const float64 span = static_cast<float64>(report.LastTick - report.FirstTick);
        QTableWidgetItem* time =
            new TimeItem(mHost.FormatTime(report.FirstTick + static_cast<uint64>(fraction * span)));
        time->setData(Qt::UserRole, position);
        mTable->setItem(row, TimeColumn, time);
        mTable->setItem(row, EventColumn, new QTableWidgetItem(event));
        mTable->setItem(row, RawColumn, new QTableWidgetItem(raw));
        mTable->setItem(row, StabilizedColumn, new QTableWidgetItem(stabilized));
    };
    const float64 span = static_cast<float64>(report.LastTick - report.FirstTick);
    for (const sequence::CameraTakeGap& gap : report.Gaps)
    {
        addRow(static_cast<float64>(gap.LastTick - report.FirstTick) / span,
               GetBreakName(gap.Kind),
               tr("held from %1").arg(mHost.FormatTime(gap.FirstTick)),
               {});
    }
    uint64 firstUs = 0;
    uint64 lastUs = 0;
    for (const sequence::CameraTakeSample& sample : mTake.Samples)
    {
        if (sample.Origin != 0)
        {
            firstUs = lastUs == 0 && firstUs == 0 ? sample.CaptureUs : firstUs;
            lastUs = sample.CaptureUs;
        }
    }
    for (usize index = 0; index < report.Marks.GetSize(); ++index)
    {
        const sequence::CameraTakeMark& mark = mTake.Marks[index];
        const sequence::CameraTakeMarkReport& measured = report.Marks[index];
        const uint64 time = math::Clamp(mark.CaptureUs, firstUs, lastUs);
        const QString label =
            mark.Label.View().empty() == true ? tr("Mark %1").arg(index + 1) : ToText(mark.Label.View());
        addRow(static_cast<float64>(time - firstUs) / static_cast<float64>(lastUs - firstUs),
               label,
               FormatError(measured, measured.Raw, mark.HasRotation),
               mStabilized.IsReady == true ? FormatError(mStabilized.Report.Marks[index],
                                                         mStabilized.Report.Marks[index].Stabilized,
                                                         mark.HasRotation)
                                           : QString());
    }
    mTable->sortItems(TimeColumn);
}

void CameraTakeDialog::showSample()
{
    const View view = static_cast<View>(mView->currentIndex());
    const Variant& timed = mRaw.IsReady == true ? mRaw : mStabilized;
    const Variant& shown = getShownVariant();
    if (timed.IsReady == false)
    {
        return;
    }
    mImport->setEnabled(mIsValid == true && view != View::Original && shown.IsReady == true);
    mImport->setText(view == View::Raw ? tr("Add raw camera") : tr("Add stabilized camera"));
    const uint64 span = timed.Report.LastTick - timed.Report.FirstTick;
    const uint64 position = static_cast<uint64>(mTime->value());
    const uint64 tick =
        timed.Report.FirstTick + span / TIME_STEPS * position + span % TIME_STEPS * position / TIME_STEPS;
    mTimeText->setText(mHost.FormatTime(tick));
    SequencePreviewSample sample;
    bool hasSample = false;
    if (view == View::Original)
    {
        hasSample = mHost.SampleOriginal(tick, sample);
    }
    else if (shown.IsReady == true)
    {
        Array<sequencer::SequenceTargetOverride> packet;
        SequenceSceneAdapter::PreviewLimits limits;
        sequencer::SequenceCameraSelection camera;
        hasSample = packet.TryResize(shown.Scene.GetOverrideCount()) == true &&
                    sequencer::TryExtractSequenceOverrides(shown.Scene, {tick}, {packet.GetData(), packet.GetSize()}) ==
                        sequencer::SequenceStatus::Success;
        if (hasSample == true)
        {
            mHost.Adapter.MakePreview({packet.GetData(), packet.GetSize()}, sample, limits);
            sample.HasCamera =
                sequencer::TryEvaluateSequenceCameraSelection(shown.Scene.GetPlan(), {tick}, camera) ==
                    sequencer::SequenceStatus::Success &&
                sequencer::TryEvaluateSequenceCamera(shown.Scene.GetPlan().GetSequence(),
                                                     camera.CameraBindingId,
                                                     {tick},
                                                     { .ViewportAspect = mHost.ViewportAspect },
                                                     sample.Camera) == sequencer::SequenceStatus::Success;
        }
    }
    if (hasSample == true && mHost.IsCurrent() == true)
    {
        mHost.Show(sample);
    }
}

void CameraTakeDialog::accept()
{
    if (mHost.IsCurrent() == false)
    {
        invalidate();
        mReport->setText(tr("The World or sequence changed. Cancel and import the take again."));
        return;
    }
    if (mImport->isEnabled() == true)
    {
        QDialog::accept();
    }
}

void WorldSequenceTimeline::chooseCameraTake()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      tr("Import camera take"),
                                                      mProjectRoot,
                                                      tr("Camera takes (*.camera-take.json);;JSON files (*.json)"));
    if (path.isEmpty() == false)
    {
        ImportCameraTake(path);
    }
}

void WorldSequenceTimeline::ImportCameraTake(const QString& path)
{
    const QList<Repair> chooseAgain{{tr("Choose Another Take…"), [this]() { chooseCameraTake(); }}};
    if (mCanEdit == false || mIsPreviewing == false || mPreviewOrNull.isNull() == true ||
        mHasPreparationProblem == true || mStagedPlacement.isEmpty() == false || mViewMode == ViewMode::PilotCamera)
    {
        showProblem(tr("Start Preview, finish any staged pose and leave Pilot, then import the take again."));
        return;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        showProblem(tr("%1 cannot be read: %2").arg(path, file.errorString()), chooseAgain);
        return;
    }
    const QByteArray bytes = file.read(static_cast<qint64>(sequence::MAX_CAMERA_TAKE_BYTES) + 1);
    sequence::CameraTake take;
    sequence::SequenceContentError problem;
    if (sequence::TryReadCameraTake({bytes.constData(), static_cast<usize>(bytes.size())}, take, problem) !=
        Status::Success)
    {
        const QString field = ToText(problem.Field.View());
        const QString reason = ToText(problem.Reason.View());
        showProblem(tr("This camera take was not imported. %1")
                        .arg(reason.isEmpty() == true ? tr("Check %1.").arg(field) : tr("%1 (%2)").arg(reason, field)),
                    chooseAgain);
        return;
    }
    setPlaying(false);
    clearProblem();
    const QByteArray base = mSession.GetSource();
    const QByteArray world = mCapturedScene;
    const auto isCurrent = [this, base, world]() {
        return mSession.GetSource() == base && mCapturedScene == world && mPreviewOrNull.isNull() == false &&
               mIsPreviewing == true;
    };
    const CameraTakeHost host
    {
        .Source = base,
        .Adapter = mAdapter,
        .StartTick = mPlayheadTick,
        .View = mPreviewOrNull->GetVisibleCameraSample(),
        .ViewportAspect = mPreviewOrNull->GetViewportAspect(),
        .IsCurrent = isCurrent,
        .SampleOriginal = [this](uint64 tick, SequencePreviewSample& outSample) { return trySample(tick, outSample); },
        .Show = [this](const SequencePreviewSample& sample) { mPreviewOrNull->SetSequencePreview(sample); },
        .FormatTime = [this](uint64 tick) { return formatTime(tick); },
    };
    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
    CameraTakeDialog dialog(this, Move(take), QString::fromLatin1(digest), host);
    const bool isAccepted = dialog.exec() == QDialog::Accepted;
    if (isAccepted == true && isCurrent() == true)
    {
        const QByteArray candidate = dialog.GetCandidate();
        if (applyEdit(
                tr("Import camera take"),
                [&candidate](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                    return sequence::TryReadSequenceSource(
                        {candidate.constData(), static_cast<usize>(candidate.size())},
                        inoutDocument,
                        outError);
                }) == true)
        {
            mRows->SetSelection({ .Kind = SequenceItemKind::Binding, .Id = dialog.GetCameraId() });
            refreshKeyEditor();
            // Keep looking through the take that was just compared. Choosing Editor camera returns to the free view.
            setViewMode(ViewMode::SequenceCamera);
            return;
        }
    }
    // Return to the playhead and the view that was visible before the comparison.
    samplePreview();
}
} // namespace ludus::editor
