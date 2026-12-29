#include "internal/world_sequence_timeline.h"

#include "design_tokens.h"
#include "internal/editor_file_write.h"
#include "internal/editor_identity.h"
#include "internal/flow_layout.h"
#include "internal/preview_viewport.h"
#include "internal/project_files.h"
#include "internal/render_preview.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/platform/entropy.h>

#include <QAction>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <limits>
#include <string_view>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
namespace
{
constexpr uint64 MAX_RULER_DIVISIONS = 60;
constexpr uint64 DEFAULT_PLAYBACK_END = 2 * sequencer::FLICKS_PER_SECOND + 1;
constexpr uint64 MAX_SLIDER_STEPS = std::numeric_limits<int>::max() - 1;
constexpr qsizetype AXIS_COUNT = 3;
constexpr int PLAYBACK_INTERVAL_MILLISECONDS = 16;
constexpr int PRESENTATION_INTERVAL_MILLISECONDS = 50;
constexpr uint64 NANOSECONDS_PER_SECOND = 1'000'000'000;
/// Submitted samples remembered while their images are on the way to the screen.
constexpr qsizetype MAX_SUBMITTED_SAMPLES = 256;
constexpr float64 ZOOM_STEP = 1.5;
/// Significant digits of a named position resolution.
constexpr int RESOLUTION_DIGITS = 3;
constexpr QLatin1StringView ROTATION{"rotation"};
constexpr QLatin1StringView SEQUENCE_SUFFIX{".luseq.json"};

std::string_view GetView(const QByteArray& bytes) noexcept
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

QByteArray GetDigestBytes(const sequencer::SequenceWorldDigest& digest)
{
    return QByteArray(reinterpret_cast<const char*>(digest.GetData()), static_cast<qsizetype>(digest.GetSize()));
}

/// Convert a clock interval to whole ticks without overflowing for any realistic session length.
uint64 GetElapsedTicks(uint64 nanoseconds, uint32 ticksPerSecond) noexcept
{
    return nanoseconds / NANOSECONDS_PER_SECOND * ticksPerSecond +
           nanoseconds % NANOSECONDS_PER_SECOND * ticksPerSecond / NANOSECONDS_PER_SECOND;
}

QJsonArray MakeAxes(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
} // namespace

WorldSequenceTimeline::WorldSequenceTimeline(QWidget* parent)
    : QWidget(parent), mSession(nullptr), mUnit(GetSequenceTimeUnits().first()),
      mNew(new QPushButton(tr("New Sequence"), this)), mOpen(new QPushButton(tr("Browse Sequences"), this)),
      mSave(new QPushButton(tr("Save"), this)), mPreview(new QPushButton(tr("Preview"), this)),
      mUndo(new QPushButton(tr("Undo"), this)), mRedo(new QPushButton(tr("Redo"), this)), mKey(new QPushButton(this)),
      mChannel(new QComboBox(this)), mView(new QComboBox(this)), mScrubber(new QSlider(Qt::Horizontal, this)),
      mTime(new QLineEdit(this)), mKeyEditor(new QWidget(this)), mKeyTime(new QLineEdit(mKeyEditor)),
      mKeyValue(new QLineEdit(mKeyEditor)), mKeyBlend(new QComboBox(mKeyEditor)), mRows(new SequenceTimelineView(this)),
      mProblemRow(new QWidget(this)), mProblem(new QLabel(mProblemRow)), mRepair(new QPushButton(mProblemRow)),
      mAlternativeRepair(new QPushButton(mProblemRow)), mPresentation(new QLabel(this)), mStatus(new QLabel(this))
{
    setObjectName(QStringLiteral("worldSequenceTimeline"));
    createActions();
    createLayout();
    connect(&mSession, &SequenceDocumentSession::Changed, this, &WorldSequenceTimeline::acceptDocument);
    connect(mNew, &QPushButton::clicked, this, &WorldSequenceTimeline::CreateSequence);
    connect(mOpen, &QPushButton::clicked, this, &WorldSequenceTimeline::BrowseSequencesRequested);
    connect(mSave, &QPushButton::clicked, this, [this]() { static_cast<void>(saveSequence()); });
    connect(mPreview, &QPushButton::clicked, this, [this]() {
        if (mIsPreviewing == true)
        {
            StopPreview();
        }
        else
        {
            startPreview();
        }
    });
    connect(mKey, &QPushButton::clicked, this, &WorldSequenceTimeline::setKey);
    connect(mChannel, &QComboBox::currentIndexChanged, this, [this]() { refreshControls(); });
    connect(mView, &QComboBox::activated, this, [this](int index) { setViewMode(static_cast<ViewMode>(index)); });
    QUndoStack& history = mSession.GetHistory();
    connect(mUndo, &QPushButton::clicked, &history, &QUndoStack::undo);
    connect(mRedo, &QPushButton::clicked, &history, &QUndoStack::redo);
    connect(&history, &QUndoStack::canUndoChanged, mUndo, &QPushButton::setEnabled);
    connect(&history, &QUndoStack::canRedoChanged, mRedo, &QPushButton::setEnabled);
    connect(&history, &QUndoStack::cleanChanged, this, [this]() { refreshControls(); });
    connect(&history, &QUndoStack::undoTextChanged, mUndo, [this](const QString& text) {
        mUndo->setText(text.isEmpty() == true ? tr("Undo") : tr("Undo %1").arg(text));
    });
    connect(&history, &QUndoStack::redoTextChanged, mRedo, [this](const QString& text) {
        mRedo->setText(text.isEmpty() == true ? tr("Redo") : tr("Redo %1").arg(text));
    });
    mUndo->setEnabled(false);
    mRedo->setEnabled(false);
    connect(mScrubber, &QSlider::valueChanged, this, [this](int position) {
        const sequence::SequenceDocument& document = mSession.GetDocument();
        const uint64 lastOffset = document.PlaybackEndTick - 1 - document.PlaybackStartTick;
        seek(document.PlaybackStartTick + math::Min(lastOffset, static_cast<uint64>(position) * mSliderStepTicks));
    });
    connect(mTime, &QLineEdit::editingFinished, this, [this]() {
        const sequence::SequenceDocument& document = mSession.GetDocument();
        if (mTime->text() == formatTime(mPlayheadTick))
        {
            return;
        }
        SequenceTimeText time;
        const SequenceTimeParse parsed = TryParseSequenceTime(mTime->text(), document.TicksPerSecond, mUnit, time);
        if (parsed == SequenceTimeParse::Invalid || time.IsNegative == true || time.Tick < document.PlaybackStartTick ||
            time.Tick >= document.PlaybackEndTick)
        {
            showStatus(tr("Enter a time from %1 to %2.")
                           .arg(formatTime(document.PlaybackStartTick), formatTime(document.PlaybackEndTick - 1)));
            mTime->setText(formatTime(mPlayheadTick));
            return;
        }
        // The playhead only samples, so the nearest earlier tick is as good as the typed time.
        seek(time.Tick);
    });
    connect(mKeyTime, &QLineEdit::returnPressed, this, &WorldSequenceTimeline::applyKeyTime);
    connect(mKeyValue, &QLineEdit::returnPressed, this, &WorldSequenceTimeline::applyKeyValue);
    connect(mKeyBlend, &QComboBox::activated, this, &WorldSequenceTimeline::applyKeyBlend);
    connect(mRows, &SequenceTimelineView::SelectionChanged, this, [this]() {
        clearProblem();
        refreshKeyEditor();
        refreshControls();
        refreshPresentation();
        const SequenceItem& item = mRows->GetSelection();
        const sequence::SequenceDocument& document = mSession.GetDocument();
        const bool hasTime = item.Kind == SequenceItemKind::Key || item.Kind == SequenceItemKind::CameraCut;
        if (hasTime == true && item.Tick >= document.PlaybackStartTick && item.Tick < document.PlaybackEndTick)
        {
            seek(item.Tick);
        }
    });
    connect(mRows, &SequenceTimelineView::SeekRequested, this, [this](uint64 tick) { seek(tick); });
    connect(mRows, &SequenceTimelineView::TrackEnabledRequested, this, &WorldSequenceTimeline::setTrackEnabled);
    connect(mRows, &SequenceTimelineView::MoveRequested, this, &WorldSequenceTimeline::moveItem);
    connect(mRows, &SequenceTimelineView::EditRequested, this, &WorldSequenceTimeline::focusKeyEditor);
    connect(mRows, &SequenceTimelineView::ContextMenuRequested, this, [this](const QPoint& positionGlobal) {
        QMenu menu(this);
        fillKeyMenu(menu);
        menu.exec(positionGlobal);
    });
    for (QPushButton* button : {mRepair, mAlternativeRepair})
    {
        connect(button, &QPushButton::clicked, this, [this, button]() {
            const qsizetype index = button == mRepair ? 0 : 1;
            if (index < mRepairs.size())
            {
                // The repair replaces this list, so run a copy.
                const Repair repair = mRepairs.at(index);
                if (repair.Confirm != nullptr && repair.Confirm() == false)
                {
                    return;
                }
                clearProblem();
                repair.Apply();
            }
        });
    }
    mPlaybackTimer.setInterval(PLAYBACK_INTERVAL_MILLISECONDS);
    mPlaybackTimer.setTimerType(Qt::PreciseTimer);
    connect(&mPlaybackTimer, &QTimer::timeout, this, [this]() { AdvancePlayback(time::NowTicks()); });
    // Project graph views count their images without a signal, so ask while a sample is on its way.
    mPresentationTimer.setInterval(PRESENTATION_INTERVAL_MILLISECONDS);
    connect(&mPresentationTimer, &QTimer::timeout, this, [this]() {
        if (mViewportOrNull.isNull() == false)
        {
            RecordPresentedRevision(mViewportOrNull->GetPresentedWorldLightingFrame().SequenceRevision);
        }
    });
    mRows->SetUnit(mUnit);
    showStatus(tr("Create a sequence or open one from Project Explorer."));
    refreshRows();
    refreshControls();
}

WorldSequenceTimeline::~WorldSequenceTimeline()
{
    // Destroying an edited history reports it clean, when the members its handlers read are already gone.
    mSession.GetHistory().disconnect(this);
}

QAction* WorldSequenceTimeline::addAction(const QString& objectName, // NOLINT(bugprone-easily-swappable-parameters)
                                          const QString& text,
                                          const QKeySequence& shortcut,
                                          void (WorldSequenceTimeline::*slot)())
{
    QAction* action = new QAction(text, this);
    action->setObjectName(objectName);
    // The rows deliver these keys while they have focus; a wider context would compete with the World's shortcuts.
    action->setShortcutContext(Qt::WidgetShortcut);
    action->setShortcut(shortcut);
    connect(action, &QAction::triggered, this, slot);
    mEditActions.append(action);
    return action;
}

void WorldSequenceTimeline::createActions()
{
    const auto addCommand =
        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
        [this](const QString& name,
               const QString& text,
               const QKeySequence& shortcut,
               const std::function<void()>& apply) {
            QAction* action = new QAction(text, this);
            action->setObjectName(name);
            action->setShortcutContext(Qt::WidgetShortcut);
            action->setShortcut(shortcut);
            connect(action, &QAction::triggered, this, apply);
            mSequenceActions.append(action);
            return action;
        };
    mPlay = addCommand(QStringLiteral("worldSequencePlay"), tr("Play"), Qt::Key_Space, [this]() {
        setPlaying(mIsPlaying == false);
    });
    addCommand(QStringLiteral("worldSequencePreviousKey"), tr("Previous Key"), Qt::Key_BracketLeft, [this]() {
        stepKey(false);
    });
    addCommand(QStringLiteral("worldSequencePreviousFrame"), tr("Previous Frame"), Qt::Key_Comma, [this]() {
        stepFrame(false);
    });
    addCommand(QStringLiteral("worldSequenceNextFrame"), tr("Next Frame"), Qt::Key_Period, [this]() {
        stepFrame(true);
    });
    addCommand(QStringLiteral("worldSequenceNextKey"), tr("Next Key"), Qt::Key_BracketRight, [this]() {
        stepKey(true);
    });
    addCommand(QStringLiteral("worldSequenceStart"), tr("Go to Start"), Qt::CTRL | Qt::Key_Home, [this]() {
        seek(mSession.GetDocument().PlaybackStartTick);
    });
    addCommand(QStringLiteral("worldSequenceEnd"), tr("Go to End"), Qt::CTRL | Qt::Key_End, [this]() {
        seek(mSession.GetDocument().PlaybackEndTick - 1);
    });
    addCommand(QStringLiteral("worldSequenceZoomIn"), tr("Zoom In"), Qt::Key_Plus, [this]() {
        mRows->ZoomBy(ZOOM_STEP);
    });
    addCommand(QStringLiteral("worldSequenceZoomOut"), tr("Zoom Out"), Qt::Key_Minus, [this]() {
        mRows->ZoomBy(1 / ZOOM_STEP);
    });
    addCommand(QStringLiteral("worldSequenceZoomRange"), tr("Zoom to Range"), Qt::Key_0, [this]() {
        mRows->ZoomToRange();
    });
    QAction* undo = addCommand(QStringLiteral("worldSequenceUndoKey"), tr("Undo"), QKeySequence::Undo, [this]() {
        mSession.GetHistory().undo();
    });
    QAction* redo =
        addCommand(QStringLiteral("worldSequenceRedoKey"), tr("Redo"), Qt::CTRL | Qt::SHIFT | Qt::Key_Z, [this]() {
            mSession.GetHistory().redo();
        });

    using Timeline = WorldSequenceTimeline;
    addAction(QStringLiteral("worldSequenceSetKey"), tr("Set Key"), Qt::Key_S, &Timeline::setKey);
    addAction(QStringLiteral("worldSequenceEditKey"), tr("Edit Time and Value"), Qt::Key_F2, &Timeline::focusKeyEditor);
    mWorldPosition = addAction(QStringLiteral("worldSequenceWorldPosition"),
                               tr("Key World Position…"),
                               {},
                               &Timeline::keyWorldPosition);
    mApplyPose =
        addAction(QStringLiteral("worldSequenceApplyPose"), tr("Apply Pose to World"), {}, &Timeline::applyPose);
    addAction(QStringLiteral("worldSequenceAddCamera"), tr("Add Camera from View"), {}, &Timeline::addCamera);
    mCameraKey = addAction(QStringLiteral("worldSequenceCameraKey"), tr("Set Camera Key"), {}, &Timeline::setCameraKey);
    addAction(QStringLiteral("worldSequenceCut"), tr("Cut to Camera"), Qt::Key_C, &Timeline::cutToCamera);
    addAction(QStringLiteral("worldSequenceShiftTrack"), tr("Shift Track…"), {}, &Timeline::shiftTrack);
    addAction(QStringLiteral("worldSequenceShiftFromKey"), tr("Shift from This Key…"), {}, &Timeline::shiftFromKey);
    mMute = addAction(QStringLiteral("worldSequenceMute"), tr("Mute Track"), Qt::Key_M, &Timeline::toggleTrack);
    addAction(QStringLiteral("worldSequenceDuplicate"), tr("Duplicate Track Muted"), {}, &Timeline::duplicateTrack);
    addAction(QStringLiteral("worldSequenceTrackUp"),
              tr("Move Track Up"),
              Qt::ALT | Qt::Key_Up,
              &Timeline::moveTrackUp);
    addAction(QStringLiteral("worldSequenceTrackDown"),
              tr("Move Track Down"),
              Qt::ALT | Qt::Key_Down,
              &Timeline::moveTrackDown);
    mRebind =
        addAction(QStringLiteral("worldSequenceRebind"), tr("Rebind to Selection"), {}, &Timeline::rebindSelection);
    mDelete = addAction(QStringLiteral("worldSequenceDelete"),
                        tr("Delete"),
                        QKeySequence::Delete,
                        &Timeline::deleteSelection);
    mRows->SetKeyboardActions(mSequenceActions + mEditActions);
    // The history buttons already show these two.
    mSequenceActions.removeOne(undo);
    mSequenceActions.removeOne(redo);
}

void WorldSequenceTimeline::createLayout()
{
    mNew->setObjectName(QStringLiteral("worldSequenceNew"));
    mKey->setObjectName(QStringLiteral("worldSequenceKey"));
    mPreview->setObjectName(QStringLiteral("worldSequencePreview"));
    mSave->setObjectName(QStringLiteral("worldSequenceSave"));
    mUndo->setObjectName(QStringLiteral("worldSequenceUndo"));
    mRedo->setObjectName(QStringLiteral("worldSequenceRedo"));
    mTime->setObjectName(QStringLiteral("worldSequenceTick"));
    mScrubber->setObjectName(QStringLiteral("worldSequenceScrubber"));
    mChannel->setObjectName(QStringLiteral("worldSequenceChannel"));
    mView->setObjectName(QStringLiteral("worldSequenceCameraView"));
    mKeyTime->setObjectName(QStringLiteral("worldSequenceKeyTime"));
    mKeyValue->setObjectName(QStringLiteral("worldSequenceKeyValue"));
    mKeyBlend->setObjectName(QStringLiteral("worldSequenceKeyBlend"));
    mProblem->setObjectName(QStringLiteral("worldSequenceProblem"));
    mRepair->setObjectName(QStringLiteral("worldSequenceRepair"));
    mAlternativeRepair->setObjectName(QStringLiteral("worldSequenceAlternativeRepair"));
    mPresentation->setObjectName(QStringLiteral("worldSequencePresentation"));
    mStatus->setObjectName(QStringLiteral("worldSequenceStatus"));

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    FlowLayout* files = new FlowLayout(nullptr, design::SPACING_SMALL);
    files->SetKeepsNaturalWidths(true);
    files->SetCentresItemsVertically(true);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    const auto addMenu = [this](const QString& name, const QString& text, void (WorldSequenceTimeline::*fill)(QMenu&)) {
        QToolButton* button = new QToolButton(this);
        button->setObjectName(name);
        button->setText(text);
        button->setPopupMode(QToolButton::InstantPopup);
        QMenu* menu = new QMenu(button);
        button->setMenu(menu);
        connect(menu, &QMenu::aboutToShow, this, [this, menu, fill]() {
            menu->clear();
            (this->*fill)(*menu);
        });
        return button;
    };
    for (QWidget* widget : QList<QWidget*>{
             mNew,
             mOpen,
             mSave,
             mPreview,
             mUndo,
             mRedo,
             addMenu(QStringLiteral("worldSequenceEditMenu"), tr("Edit"), &WorldSequenceTimeline::fillKeyMenu),
             addMenu(QStringLiteral("worldSequenceTimingMenu"), tr("Timing"), &WorldSequenceTimeline::fillTimingMenu)})
    {
        files->addWidget(widget);
    }
    layout->addLayout(files);

    FlowLayout* transport = new FlowLayout(nullptr, design::SPACING_SMALL);
    transport->SetKeepsNaturalWidths(true);
    transport->SetCentresItemsVertically(true);
    for (QAction* action : mSequenceActions.first(TRANSPORT_ACTIONS))
    {
        QToolButton* button = new QToolButton(this);
        button->setDefaultAction(action);
        transport->addWidget(button);
    }
    const auto addField = [](QWidget& inoutParent, QLayout& inoutLayout, const QString& text, QWidget* field) {
        QLabel* label = new QLabel(text, &inoutParent);
        label->setBuddy(field);
        inoutLayout.addWidget(label);
        inoutLayout.addWidget(field);
    };
    addField(*this, *transport, tr("Time"), mTime);
    addField(*this, *transport, tr("View"), mView);
    mView->addItems({tr("Editor camera"), tr("Sequence camera"), tr("Pilot camera")});
    for (const sequencer::SequenceChannel channel : {sequencer::SequenceChannel::Rotation,
                                                     sequencer::SequenceChannel::Translation,
                                                     sequencer::SequenceChannel::Scale})
    {
        mChannel->addItem(GetSequenceChannelName(channel), static_cast<int>(channel));
    }
    mChannel->addItem(tr("Visibility: Show"), static_cast<int>(sequencer::SequenceChannel::Visibility));
    mChannel->addItem(tr("Visibility: Hide"), static_cast<int>(sequencer::SequenceChannel::Visibility));
    addField(*this, *transport, tr("Channel"), mChannel);
    transport->addWidget(mKey);
    layout->addLayout(transport);

    mScrubber->setAccessibleName(tr("Sequence playhead"));
    mScrubber->setTracking(true);
    mScrubber->setTickPosition(QSlider::TicksBelow);
    layout->addWidget(mScrubber);
    layout->addWidget(mRows);

    FlowLayout* editor = new FlowLayout(mKeyEditor, design::SPACING_SMALL);
    editor->SetKeepsNaturalWidths(true);
    editor->SetCentresItemsVertically(true);
    editor->setContentsMargins(0, 0, 0, 0);
    addField(*mKeyEditor, *editor, tr("Key time"), mKeyTime);
    addField(*mKeyEditor, *editor, tr("Value"), mKeyValue);
    addField(*mKeyEditor, *editor, tr("Blend"), mKeyBlend);
    mKeyBlend->addItem(tr("Linear"), static_cast<int>(sequencer::SequenceInterpolation::Linear));
    mKeyBlend->addItem(tr("Step"), static_cast<int>(sequencer::SequenceInterpolation::Step));
    layout->addWidget(mKeyEditor);

    QHBoxLayout* problem = new QHBoxLayout(mProblemRow);
    problem->setContentsMargins(0, 0, 0, 0);
    problem->addWidget(mProblem, 1);
    problem->addWidget(mRepair);
    problem->addWidget(mAlternativeRepair);
    layout->addWidget(mProblemRow);
    mProblemRow->hide();
    for (QLabel* label : {mProblem, mPresentation, mStatus})
    {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
    }
    layout->addWidget(mPresentation);
    layout->addWidget(mStatus);
}

void WorldSequenceTimeline::SetWorld(const WorldDocument& world,
                                     const QString& path,
                                     const QString& root,
                                     PreviewViewport& inoutViewport,
                                     RenderPreview& inoutPreview,
                                     const QString& selected,
                                     bool canEdit)
{
    const bool hasChangedWorld = mWorldPath != path || mProjectRoot != root;
    if (hasChangedWorld == true || mViewportOrNull != &inoutViewport)
    {
        StopPreview();
        mHasCapture = false;
        mAccepted = {};
        if (mViewportOrNull.isNull() == false)
        {
            mViewportOrNull->disconnect(this);
        }
        if (mPreviewOrNull.isNull() == false)
        {
            mPreviewOrNull->disconnect(this);
        }
        connect(&inoutPreview, &RenderPreview::DrawableSizeChanged, this, [this]() {
            // A physical camera fits its sensor to the viewport, so a new shape needs a new sample.
            if (mSample.HasCamera == true && mSample.Camera.Optics != gameplay::camera::CameraOptics{})
            {
                samplePreview();
            }
        });
        connect(
            &inoutViewport,
            &PreviewViewport::ImagePresented,
            this,
            [this]() {
                if (mViewportOrNull.isNull() == false)
                {
                    RecordPresentedRevision(mViewportOrNull->GetPresentedWorldLightingFrame().SequenceRevision);
                }
            },
            Qt::QueuedConnection);
    }
    mWorldOrNull = &world;
    mWorldPath = path;
    mProjectRoot = root;
    mViewportOrNull = &inoutViewport;
    mPreviewOrNull = &inoutPreview;
    if (hasChangedWorld == true)
    {
        mSequencePath.clear();
        mSession.Clear();
        showStatus(tr("Create a sequence or open one from Project Explorer."));
    }
    if (mSelected != selected)
    {
        mStagedPlacement = {};
    }
    mSelected = selected;
    mCanEdit = canEdit;
    if (mIsPreviewing == true)
    {
        captureWorld();
        samplePreview();
    }
    refreshControls();
}

void WorldSequenceTimeline::StopPreview()
{
    setPlaying(false);
    leavePilot();
    mIsPreviewing = false;
    mHasGesture = false;
    mStagedPlacement = {};
    mViewMode = ViewMode::EditorCamera;
    mPresentationTimer.stop();
    if (mPreviewOrNull.isNull() == false && mViewportOrNull.isNull() == false)
    {
        mPreviewOrNull->SetSequencePreview({});
        mViewportOrNull->GetObjectInteraction().ClearSequencePose();
    }
    if (mHasPreparationProblem == true)
    {
        mHasPreparationProblem = false;
        clearProblem();
    }
    if (mSession.HasSequence() == true)
    {
        showStatus(tr("Preview stopped. Select Preview or scrub to resume."));
    }
    refreshControls();
    refreshPresentation();
}

bool WorldSequenceTimeline::IsPreviewing() const noexcept
{
    return mIsPreviewing;
}

bool WorldSequenceTimeline::ConfirmDiscard()
{
    if (mSession.GetHistory().isClean() == true)
    {
        return true;
    }
    const QMessageBox::StandardButton choice =
        QMessageBox::warning(this,
                             tr("Unsaved Sequence"),
                             tr("Save changes to the sequence?"),
                             QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                             QMessageBox::Cancel);
    if (choice == QMessageBox::Save)
    {
        return saveSequence();
    }
    return choice == QMessageBox::Discard;
}

bool WorldSequenceTimeline::tryReadWorldReference(bool shouldPin, sequencer::SequenceWorldReference& outWorld) const
{
    outWorld = {};
    if (mWorldOrNull == nullptr || mWorldOrNull->Loaded() == false)
    {
        return false;
    }
    if (mWorldOrNull->HasUuidRecords() == true)
    {
        identity::SourceObjectId document;
        if (TryMakeSequenceObjectId(mWorldOrNull->Draft().value("document"_L1).toString(), document) == false)
        {
            return false;
        }
        outWorld.Document.Value = document.Value;
        if (shouldPin == false)
        {
            return true;
        }
    }
    QFile world(mWorldPath);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (world.open(QIODevice::ReadOnly) == false || world.size() > WorldDocument::MAX_BYTES ||
        digest.addData(&world) == false)
    {
        return false;
    }
    const QByteArray bytes = digest.result();
    for (qsizetype index = 0; index < bytes.size(); ++index)
    {
        outWorld.ContentDigest[static_cast<usize>(index)] = static_cast<uint8>(bytes.at(index));
    }
    outWorld.HasContentDigest = true;
    return true;
}

bool WorldSequenceTimeline::matchesWorld(const sequencer::SequenceWorldReference& expected,
                                         sequencer::SequenceWorldReference& outWorld) const
{
    return tryReadWorldReference(expected.HasContentDigest, outWorld) == true &&
           expected.Document == outWorld.Document &&
           (expected.HasContentDigest == false ||
            (outWorld.HasContentDigest == true && expected.ContentDigest == outWorld.ContentDigest));
}

void WorldSequenceTimeline::CreateSequence()
{
    if (ConfirmDiscard() == false)
    {
        return;
    }
    sequence::SequenceDocument document;
    if (tryReadWorldReference(false, document.World) == false)
    {
        showStatus(tr("Save the World before creating a sequence."));
        return;
    }
    if (identity::TryGenerateUuidV4(platform::GetSystemEntropySource(), document.Sequence.Value) !=
        identity::UuidStatus::Success)
    {
        showStatus(DescribeEntropyUnavailable());
        return;
    }
    if (mWorldPath.isEmpty() == false)
    {
        const QByteArray relative = QDir(mProjectRoot).relativeFilePath(mWorldPath).toUtf8();
        static_cast<void>(document.WorldPath.Set(GetView(relative)));
    }
    document.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    document.PlaybackEndTick = DEFAULT_PLAYBACK_END;
    QByteArray source;
    QString error;
    if (TrySerializeSequence(document, source, error) == false)
    {
        showStatus(error);
        return;
    }
    StopPreview();
    mPlayheadTick = 0;
    mSequencePath.clear();
    if (mSession.Load(source, error) == false)
    {
        showStatus(error);
        return;
    }
    startPreview();
}

bool WorldSequenceTimeline::ReadProjectSequence(const QString& root,
                                                const QString& path,
                                                EditorSequenceSource& outSource,
                                                QString& outError)
{
    QFile file(path);
    const qint64 maximumBytes = static_cast<qint64>(sequence::MAX_SOURCE_BYTES);
    if (ProjectFiles::IsProjectFile(root, path) == false || file.open(QIODevice::ReadOnly) == false ||
        file.size() > maximumBytes)
    {
        outError = tr("Choose a readable sequence inside the project.");
        return false;
    }
    EditorSequenceSource candidate;
    candidate.Bytes = file.read(maximumBytes + 1);
    sequence::SequenceContentError error;
    sequence::SequenceDocument& document = candidate.Document;
    if (file.error() != QFileDevice::NoError || file.atEnd() == false)
    {
        outError = tr("The sequence could not be read. Refresh Project Explorer and try opening it again.");
        return false;
    }
    if (sequence::TryReadSequenceSource(GetView(candidate.Bytes), document, error) !=
        sequence::SequenceContentStatus::Success)
    {
        outError = GetSequenceFieldError(error);
        return false;
    }
    outSource = foundation::Move(candidate);
    return true;
}

bool WorldSequenceTimeline::IsForCurrentWorld(const EditorSequenceSource& source) const
{
    sequencer::SequenceWorldReference world;
    return matchesWorld(source.Document.World, world);
}

bool WorldSequenceTimeline::rebindSequence(const QString& path,
                                           const EditorSequenceSource& source,
                                           QByteArray& outSource)
{
    const sequence::SequenceDocument& clip = source.Document;
    const QString worldPath = mWorldPath;
    const QString relativeWorld = QDir(mProjectRoot).relativeFilePath(worldPath);
    if (mWorldOrNull == nullptr || mWorldOrNull->Loaded() == false || mWorldOrNull->HasUuidRecords() == true ||
        clip.World.Document != identity::AssetId{} || clip.World.HasContentDigest == false ||
        path.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == false ||
        (clip.WorldPath.Length != 0 && clip.WorldPath.View() != GetView(relativeWorld.toUtf8())))
    {
        showStatus(tr("Open the World revision this sequence was authored against, then open the sequence."));
        return false;
    }
    if (mWorldOrNull->Dirty() == true)
    {
        showStatus(tr("Save the World before reopening this sequence to rebind it."));
        return false;
    }

    // Resolve the original key against the same saved bytes that will be pinned, never the selection.
    QString error;
    QByteArray bytes;
    WorldDocument saved = *mWorldOrNull;
    if (ProjectFiles::Read(mProjectRoot, mWorldPath, WorldDocument::MAX_BYTES, bytes, error) == false ||
        saved.Load(bytes, error) == false)
    {
        showStatus(tr("Reopen the saved World before rebinding. %1").arg(error));
        return false;
    }
    QStringList targets;
    uint64 keyCount = 0;
    for (const sequence::SequenceTrackRecord& track : clip.Tracks)
    {
        keyCount += track.KeyCount;
    }
    for (const sequence::SequenceBindingRecord& binding : clip.Bindings)
    {
        if (binding.Kind == sequencer::SequenceBindingKind::SequenceCamera)
        {
            continue;
        }
        const QString key = getBoundEntity(binding);
        if (saved.GetObjectPlacement(saved.Entity(key)).value(ROTATION).toArray().size() != AXIS_COUNT)
        {
            showStatus(tr("Sequence target %1 is missing or has no editable transform in %2. "
                          "Restore the original target and save the World before reopening this sequence.")
                           .arg(key, relativeWorld));
            return false;
        }
        targets.append(saved.GetQualifiedEntityName(key));
    }
    if (saved.Draft() != mWorldOrNull->Draft())
    {
        showStatus(tr("The saved World changed. Reopen it before rebinding this sequence."));
        return false;
    }

    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    const QString previousDigest = QString::fromLatin1(GetDigestBytes(clip.World.ContentDigest).toHex());
    QMessageBox dialog(QMessageBox::Question, tr("Rebind Sequence"), {}, QMessageBox::Cancel, this);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setText(tr("Rebind %1 to the saved World %2?\nTargets: %3")
                       .arg(QDir(mProjectRoot).relativeFilePath(path), relativeWorld, targets.join(", "_L1)));
    dialog.setInformativeText(tr("Replace the World SHA-256 digest and save the sequence. "
                                 "The sequence ID, tracks and all %1 keys stay unchanged.\n\n"
                                 "Previous: %2\nSaved: %3")
                                  .arg(keyCount)
                                  .arg(previousDigest, QString::fromLatin1(digest.toHex())));
    QPushButton* rebind = dialog.addButton(tr("Rebind and Save"), QMessageBox::AcceptRole);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.exec();
    if (dialog.clickedButton() != rebind || ConfirmDiscard() == false)
    {
        return false;
    }

    // Either modal can run file notifications or save an edited copy of this very clip.
    EditorSequenceSource current;
    sequencer::SequenceWorldReference world;
    if (mWorldPath != worldPath || mWorldOrNull->Dirty() == true || mWorldOrNull->Draft() != saved.Draft() ||
        ProjectFiles::IsProjectFile(mProjectRoot, worldPath) == false || tryReadWorldReference(true, world) == false ||
        GetDigestBytes(world.ContentDigest) != digest ||
        ReadProjectSequence(mProjectRoot, path, current, error) == false || current.Bytes != source.Bytes)
    {
        showStatus(tr("The World or sequence changed. Reopen both files and review the binding again."));
        return false;
    }
    current.Document.World.ContentDigest = world.ContentDigest;
    if (TrySerializeSequence(current.Document, outSource, error) == false ||
        WriteEditorFileAtomically(path, outSource, error) == false)
    {
        showStatus(error);
        return false;
    }
    return true;
}

bool WorldSequenceTimeline::OpenSequence(const QString& path, const EditorSequenceSource& source)
{
    QByteArray rebound;
    const bool shouldRebind = IsForCurrentWorld(source) == false;
    const bool isAccepted = shouldRebind == true ? rebindSequence(path, source, rebound) : ConfirmDiscard();
    if (isAccepted == false)
    {
        return false;
    }
    QString error;
    StopPreview();
    mSequencePath = path;
    mPlayheadTick = source.Document.PlaybackStartTick;
    // The playhead is already in the opened document's ticks, so nothing is left to convert.
    mTicksPerSecond = 0;
    const bool isLoaded = shouldRebind == true ? mSession.LoadRepaired(source.Bytes, rebound, tr("Rebind"), error)
                                               : mSession.Load(source.Bytes, error);
    if (isLoaded == false)
    {
        showStatus(error);
        return false;
    }
    startPreview();
    if (shouldRebind == true)
    {
        Q_EMIT SequenceSaved(path);
    }
    return true;
}

bool WorldSequenceTimeline::saveSequence()
{
    if (mSequencePath.isEmpty() == false)
    {
        return SaveSequence(mSequencePath);
    }
    const QString worldPath = mWorldPath;
    const QString root = mProjectRoot;
    bool isAccepted = false;
    QString name =
        QInputDialog::getText(this, tr("Save Sequence"), tr("Sequence name"), QLineEdit::Normal, {}, &isAccepted)
            .trimmed();
    if (isAccepted == false || worldPath != mWorldPath || root != mProjectRoot)
    {
        return false;
    }
    if (name.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == true)
    {
        name.chop(SEQUENCE_SUFFIX.size());
    }
    if (name.isEmpty() == true || name.startsWith(QLatin1Char('.')) == true ||
        name.contains(QLatin1Char('/')) == true || name.contains(QLatin1Char('\\')) == true ||
        name.contains(QLatin1Char(':')) == true || name.contains(QChar::Null) == true)
    {
        showStatus(tr("Enter a sequence name without a folder path."));
        return false;
    }
    return SaveSequence(QFileInfo(worldPath).dir().filePath(name + SEQUENCE_SUFFIX));
}

bool WorldSequenceTimeline::SaveSequence(const QString& path)
{
    QString error;
    if (mSession.HasSequence() == false || path.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == false)
    {
        showStatus(tr("Create a sequence and give it a name before saving."));
        return false;
    }
    if (path == mSequencePath && QFileInfo::exists(path) == true)
    {
        if (ProjectFiles::IsProjectFile(mProjectRoot, path) == false)
        {
            showStatus(tr("Restore the sequence inside the project before saving."));
            return false;
        }
        if (WriteEditorFileAtomically(path, mSession.GetSource(), error) == false)
        {
            showStatus(error);
            return false;
        }
    }
    else if (ProjectFiles::Create(mProjectRoot,
                                  QDir(mProjectRoot).relativeFilePath(path),
                                  mSession.GetSource(),
                                  error) == false)
    {
        showStatus(QFileInfo::exists(path) == true
                       ? tr("A sequence with this name already exists. Choose another name.")
                       : error);
        return false;
    }
    mSequencePath = path;
    mSession.GetHistory().setClean();
    showStatus(tr("Saved %1.").arg(QFileInfo(path).fileName().chopped(SEQUENCE_SUFFIX.size())));
    Q_EMIT SequenceSaved(path);
    return true;
}

void WorldSequenceTimeline::startPreview()
{
    if (mIsPreviewing == true || mSession.HasSequence() == false)
    {
        return;
    }
    const sequence::SequenceDocument& document = mSession.GetDocument();
    if (matchesWorld(document.World, mPreviewWorld) == false)
    {
        showStatus(document.World.Document == identity::AssetId{}
                       ? tr("Reopen the saved clip from Browse Sequences to rebind it to the saved World.")
                       : tr("Open the World revision this sequence was authored against, then select Preview."));
        return;
    }
    mIsPreviewing = true;
    mHasCapture = false;
    mPresentationTimer.start();
    captureWorld();
    samplePreview();
    refreshControls();
}

void WorldSequenceTimeline::acceptDocument()
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    mStagedPlacement = {};
    if (document.Sequence != mAcceptedSequence)
    {
        // Another sequence starts from the authored World, never from the previous one's last sample.
        mAccepted = {};
        mAcceptedSequence = document.Sequence;
        mHasPreparationProblem = false;
    }
    if (mSession.HasSequence() == false)
    {
        mSequenceWorld = {};
        refreshRows();
        refreshControls();
        return;
    }
    if (mTicksPerSecond != document.TicksPerSecond)
    {
        // Only the playhead is approximated; authored times convert exactly or not at all.
        const float64 scale = static_cast<float64>(document.TicksPerSecond) / math::Max(uint32{1}, mTicksPerSecond);
        mPlayheadTick = mTicksPerSecond == 0
                            ? mPlayheadTick
                            : static_cast<uint64>(math::Floor(static_cast<float64>(mPlayheadTick) * scale + 0.5));
        mTicksPerSecond = document.TicksPerSecond;
    }
    mPlayheadTick = math::Clamp(mPlayheadTick, document.PlaybackStartTick, document.PlaybackEndTick - 1);
    refreshRows();
    // Undoing or redoing a World rebind changes the pinned World, so the preview must be admitted again.
    const bool isSameWorld = document.World.Document == mSequenceWorld.Document &&
                             document.World.HasContentDigest == mSequenceWorld.HasContentDigest &&
                             document.World.ContentDigest == mSequenceWorld.ContentDigest;
    mSequenceWorld = document.World;
    if (isSameWorld == false)
    {
        StopPreview();
        startPreview();
    }
    else if (mIsPreviewing == true)
    {
        prepareScene();
        samplePreview();
    }
    refreshControls();
}

void WorldSequenceTimeline::captureWorld()
{
    if (mWorldOrNull == nullptr || mPreviewOrNull.isNull() == true)
    {
        return;
    }
    const QJsonObject draft = mWorldOrNull->Draft();
    const RenderScene& scene = mPreviewOrNull->Scene();
    if (mHasCapture == true && mCapturedScene == scene.Identity && mCapturedDraft == draft)
    {
        return;
    }
    mHasCapture = true;
    mCapturedDraft = draft;
    mCapturedScene = scene.Identity;
    mAdapter.Capture(*mWorldOrNull, scene, mPreviewWorld);
    refreshRows();
    prepareScene();
}

void WorldSequenceTimeline::prepareScene()
{
    sequence::SequenceDefinitionView definition;
    if (sequence::TryMakeSequenceDefinition(mSession.GetDocument(), definition) !=
        sequence::SequenceContentStatus::Success)
    {
        showProblem(tr("Free memory, then select Preview again."));
        return;
    }
    const sequencer::SequenceExtractionSettings settings{ .Limits = sequence::GetSequenceContentLimits() };
    sequencer::PreparedSequenceScene scene;
    sequencer::SequenceDiagnostic diagnostic;
    const sequencer::SequenceStatus status = sequencer::TryPrepareSequenceScene(definition.GetDefinition(),
                                                                                mAdapter.GetCatalog(),
                                                                                settings,
                                                                                scene,
                                                                                diagnostic);
    // A new or fully muted sequence writes nothing, so it previews the World as authored.
    if (status != sequencer::SequenceStatus::Success &&
        (status != sequencer::SequenceStatus::InvalidArgument || writesAnything() == true))
    {
        mHasPreparationProblem = true;
        showPreparationProblem(diagnostic);
        return;
    }
    mAccepted.Adapter = mAdapter;
    mAccepted.Scene = Move(scene);
    if (mHasPreparationProblem == true)
    {
        mHasPreparationProblem = false;
        clearProblem();
    }
}

void WorldSequenceTimeline::showPreparationProblem(const sequencer::SequenceDiagnostic& diagnostic)
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const uint64 trackId = diagnostic.TrackId;
    const usize trackIndex = sequence::FindSequenceTrack(document, trackId);
    const uint64 bindingId = diagnostic.BindingId == 0 && trackIndex < document.Tracks.GetSize()
                                 ? document.Tracks[trackIndex].BindingId
                                 : diagnostic.BindingId;
    const Repair mute{tr("Mute Track"), [this, trackId]() { setTrackEnabled(trackId, false); }};
    const QString kept =
        mAccepted.Scene.IsPrepared() == true ? tr(" The last working preview stays visible.") : QString();
    switch (diagnostic.Status)
    {
        case sequencer::SequenceStatus::MissingBinding: {
            QList<Repair> repairs;
            if (canBindSelection() == true && findBinding(mSelected) == 0)
            {
                repairs.append(
                    {tr("Rebind to %1").arg(mWorldOrNull->GetQualifiedEntityName(mSelected)), [this, bindingId]() {
                         mRows->SetSelection({ .Kind = SequenceItemKind::Binding, .Id = bindingId });
                         rebindSelection();
                     }});
            }
            repairs.append(makeRemoveBindingRepair(bindingId));
            showProblem(tr("%1 is not in this World. Select the entity these tracks should drive, or restore it.%2")
                            .arg(getBindingName(bindingId), kept),
                        repairs);
            return;
        }
        case sequencer::SequenceStatus::UnsupportedChannel:
            showProblem(tr("%1 cannot be previewed: its target draws no mesh and is not a hinge.%2")
                            .arg(getTrackName(trackId), kept),
                        {mute});
            return;
        case sequencer::SequenceStatus::ConflictingWriter:
            showProblem(tr("%1 and %2 both write the same channel.%3")
                            .arg(getTrackName(trackId), getTrackName(diagnostic.OtherTrackId), kept),
                        {mute});
            return;
        case sequencer::SequenceStatus::InsufficientPrecision:
            showProblem(tr("%1 is too far from the World origin: positions there resolve only to %2 m. "
                           "Move the object or its parent closer to the origin.%3")
                            .arg(trackId == 0 ? getBindingName(bindingId) : getTrackName(trackId),
                                 QString::number(diagnostic.AchievableResolutionWorld, 'g', RESOLUTION_DIGITS),
                                 kept),
                        trackId == 0 ? QList<Repair>{} : QList<Repair>{mute});
            return;
        case sequencer::SequenceStatus::OutOfMemory:
        case sequencer::SequenceStatus::BudgetExceeded:
            showProblem(
                tr("This sequence needs more memory than a preview may use. Remove keys or tracks.%1").arg(kept));
            return;
        default:
            showProblem(tr("%1 cannot be previewed. Undo the last edit, or reopen the World and the sequence.%2")
                            .arg(bindingId == 0 ? tr("This sequence") : getBindingName(bindingId), kept));
            return;
    }
}

bool WorldSequenceTimeline::writesAnything() const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    bool hasWriter = document.CameraSelection.IsEmpty() == false;
    for (const sequence::SequenceTrackRecord& track : document.Tracks)
    {
        hasWriter = hasWriter == true || track.IsEnabled == true;
    }
    return hasWriter;
}

bool WorldSequenceTimeline::trySample(uint64 tick, SequencePreviewSample& outSample)
{
    const sequencer::PreparedSequenceScene& scene = mAccepted.Scene;
    mLimits = {};
    if (scene.IsPrepared() == false && mHasPreparationProblem == false)
    {
        static_cast<void>(mOverrides.TryResize(0));
        return true;
    }
    if (scene.IsPrepared() == false || mOverrides.TryResize(scene.GetOverrideCount()) == false ||
        sequencer::TryExtractSequenceOverrides(scene, {tick}, {mOverrides.GetData(), mOverrides.GetSize()}) !=
            sequencer::SequenceStatus::Success)
    {
        static_cast<void>(mOverrides.TryResize(0));
        return false;
    }
    mAccepted.Adapter.MakePreview({mOverrides.GetData(), mOverrides.GetSize()}, outSample, mLimits);
    sequencer::SequenceCameraSelection selection;
    outSample.HasCamera =
        sequencer::TryEvaluateSequenceCameraSelection(scene.GetPlan(), {tick}, selection) ==
            sequencer::SequenceStatus::Success &&
        sequencer::TryEvaluateSequenceCamera(scene.GetPlan().GetSequence(),
                                             selection.CameraBindingId,
                                             {tick},
                                             {
                                                 .ViewportAspect = mPreviewOrNull->GetViewportAspect(),
                                             },
                                             outSample.Camera) == sequencer::SequenceStatus::Success;
    return true;
}

void WorldSequenceTimeline::sampleGizmo(uint64 tick)
{
    const ViewportObjectInteraction& interaction = mViewportOrNull->GetObjectInteraction();
    const SequenceSceneAdapter& adapter = mAccepted.Scene.IsPrepared() == true ? mAccepted.Adapter : mAdapter;
    const usize target = adapter.FindTarget(mSelected);
    mSampledPlacement = interaction.GetBasePlacement();
    mSampledParentToWorld = interaction.GetBaseParentToWorld();
    if (mSampledPlacement.isEmpty() == true || target == sequencer::SEQUENCE_NO_INDEX)
    {
        return;
    }
    bool isAnimated = false;
    const math::Affine3 parentToWorld =
        adapter.MakeParentToWorld(target, {mOverrides.GetData(), mOverrides.GetSize()}, isAnimated);
    if (isAnimated == true)
    {
        mSampledParentToWorld = parentToWorld;
    }
    const uint64 bindingId = findBinding(mSelected);
    sequencer::SequenceObjectSample sample;
    if (bindingId == 0 || mAccepted.Scene.IsPrepared() == false ||
        sequencer::TryEvaluateSequenceObject(mAccepted.Scene.GetPlan().GetSequence(), bindingId, {tick}, sample) !=
            sequencer::SequenceStatus::Success)
    {
        return;
    }
    // Channels without a track keep their authored text, which the sample only approximates.
    for (const sequence::SequenceTrackRecord& track : mSession.GetDocument().Tracks)
    {
        if (track.BindingId != bindingId || track.IsEnabled == false)
        {
            continue;
        }
        if (track.Channel == sequencer::SequenceChannel::Translation)
        {
            mSampledPlacement.insert("position"_L1, MakeAxes(sample.TransformLocal.Translation));
        }
        else if (track.Channel == sequencer::SequenceChannel::Rotation)
        {
            mSampledPlacement.insert(ROTATION, WorldDocument::MakeGizmoDegrees(sample.TransformLocal.Rotation));
        }
        else if (track.Channel == sequencer::SequenceChannel::Scale)
        {
            mSampledPlacement.insert("scale"_L1, MakeAxes(sample.TransformLocal.Scale));
        }
    }
}

void WorldSequenceTimeline::samplePreview()
{
    if (mIsPreviewing == false || mViewportOrNull.isNull() == true || mPreviewOrNull.isNull() == true)
    {
        return;
    }
    mSample = {};
    const bool hasSample = trySample(mPlayheadTick, mSample);
    sampleGizmo(mPlayheadTick);
    if (mViewMode == ViewMode::PilotCamera && mSample.HasCamera == true &&
        (mHasPilotSample == false || mPilotSample != mSample.Camera))
    {
        // Follow the sequence to a new sample, but never discard navigation because an object changed.
        mPilotSample = mSample.Camera;
        mHasPilotSample = mPreviewOrNull->TryAdoptView(mSample.Camera);
    }
    ViewportObjectInteraction& interaction = mViewportOrNull->GetObjectInteraction();
    if (mStagedPlacement.isEmpty() == false)
    {
        interaction.SetSequencePose(mStagedPlacement, mSampledParentToWorld);
        showStagedPose(mStagedPlacement);
        showStatus(tr("Set Key keeps this pose of %1 at %2.")
                       .arg(mWorldOrNull->GetQualifiedEntityName(mSelected), formatTime(mPlayheadTick)));
        return;
    }
    if (mSelected.isEmpty() == false)
    {
        interaction.SetSequencePose(mSampledPlacement, mSampledParentToWorld);
    }
    SequencePreviewSample shown = mSample;
    shown.HasCamera = mSample.HasCamera == true && mViewMode == ViewMode::SequenceCamera;
    mPreviewOrNull->SetSequencePreview(shown);
    notePresentation();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    if (hasSample == false || mHasPreparationProblem == true)
    {
        showStatus(tr("Resolve the problem above to preview the current edit."));
    }
    else if (document.Tracks.IsEmpty() == true && document.Bindings.IsEmpty() == true)
    {
        showStatus(tr("Select an entity and set a key, drag its gizmo, or add a camera from the current view."));
    }
    else if (mSample.HiddenLights.isEmpty() == false && mPreviewOrNull->IsProjectGraphShown() == false)
    {
        showStatus(tr("Show a lit project graph to preview light visibility keys."));
    }
    else if (mLimits.Collapsed.isEmpty() == false)
    {
        showStatus(tr("Give %1 a nonzero scale before previewing its pose.")
                       .arg(mWorldOrNull->GetQualifiedEntityName(mLimits.Collapsed)));
    }
    else if (mLimits.HiddenInWorld.isEmpty() == false)
    {
        showStatus(tr("%1 is hidden in the World, so its Show keys draw nothing. Show it in the World first.")
                       .arg(mWorldOrNull->GetQualifiedEntityName(mLimits.HiddenInWorld)));
    }
    else if (mLimits.MovedFoliage.isEmpty() == false)
    {
        showStatus(tr("The plants on %1 are hidden while it is away from its place in the World. Key its authored "
                      "transform to show them.")
                       .arg(mWorldOrNull->GetQualifiedEntityName(mLimits.MovedFoliage)));
    }
    else
    {
        const bool hasTransform = mOverrides.IsEmpty() == false && mSample.Transforms.isEmpty() == true &&
                                  mSample.HiddenObjects.isEmpty() == true && mSample.HiddenLights.isEmpty() == true;
        showStatus(hasTransform == true
                       ? tr("The animated entities have no visible geometry. Parent a mesh to them, or wait for the "
                            "World to load.")
                       : tr("%1 · %2 tracks")
                             .arg(mSequencePath.isEmpty() == true
                                      ? tr("Unsaved sequence")
                                      : QFileInfo(mSequencePath).fileName().chopped(SEQUENCE_SUFFIX.size()))
                             .arg(document.Tracks.GetSize()));
    }
}

void WorldSequenceTimeline::showStagedPose(const QJsonObject& placement)
{
    const SequenceSceneAdapter& adapter = mAccepted.Scene.IsPrepared() == true ? mAccepted.Adapter : mAdapter;
    const usize target = adapter.FindTarget(mSelected);
    if (target == sequencer::SEQUENCE_NO_INDEX)
    {
        return;
    }
    SequencePreviewSample shown = mSample;
    shown.HasCamera = mSample.HasCamera == true && mViewMode == ViewMode::SequenceCamera;
    adapter.ApplyPose(target,
                      math::Compose(mSampledParentToWorld, WorldDocument::MakeSceneMeshToParent(mSampledPlacement)),
                      math::Compose(mSampledParentToWorld, WorldDocument::MakeSceneMeshToParent(placement)),
                      shown);
    mPreviewOrNull->SetSequencePreview(shown);
    notePresentation();
}

void WorldSequenceTimeline::notePresentation()
{
    const PresentedSample submitted{ .Revision = mPreviewOrNull->GetSequencePreviewRevision(), .Tick = mPlayheadTick };
    // Equal samples share a revision, so an image already showing it also shows this time.
    if (mSubmitted.isEmpty() == false && mSubmitted.last().Revision == submitted.Revision)
    {
        mSubmitted.last().Tick = submitted.Tick;
        if (mPresented.Revision == submitted.Revision)
        {
            mPresented.Tick = submitted.Tick;
        }
    }
    else
    {
        mSubmitted.append(submitted);
        if (mSubmitted.size() > MAX_SUBMITTED_SAMPLES)
        {
            mSubmitted.removeFirst();
        }
    }
    refreshPresentation();
}

void WorldSequenceTimeline::RecordPresentedRevision(uint64 revision)
{
    if (revision <= mPresented.Revision)
    {
        return;
    }
    for (const PresentedSample& submitted : mSubmitted)
    {
        if (submitted.Revision == revision)
        {
            mPresented = submitted;
            refreshPresentation();
            return;
        }
    }
}

void WorldSequenceTimeline::refreshPresentation()
{
    const bool hasPresented = mIsPreviewing == true && mPresented.Revision != 0;
    mRows->SetPlayhead(mPlayheadTick, mPresented.Tick, hasPresented);
    if (mIsPreviewing == false)
    {
        mPresentation->setText(mSession.HasSequence() == true ? tr("World pose · sequence preview is off") : QString());
        return;
    }
    const QString requested = formatTime(mPlayheadTick) + describeInterval(mPlayheadTick);
    if (hasPresented == true && mPresented.Tick == mPlayheadTick)
    {
        mPresentation->setText(tr("Sequence preview · showing %1").arg(requested));
    }
    else if (hasPresented == true)
    {
        mPresentation->setText(tr("Sequence preview · showing %1 · requested %2, not drawn yet")
                                   .arg(formatTime(mPresented.Tick) + describeInterval(mPresented.Tick), requested));
    }
    else
    {
        mPresentation->setText(tr("Sequence preview · requested %1, not drawn yet").arg(requested));
    }
}

void WorldSequenceTimeline::seek(uint64 tick)
{
    if (mSession.HasSequence() == false)
    {
        return;
    }
    setPlaying(false);
    const sequence::SequenceDocument& document = mSession.GetDocument();
    mStagedPlacement = {};
    mPlayheadTick = math::Clamp(tick, document.PlaybackStartTick, document.PlaybackEndTick - 1);
    refreshScrubber();
    if (mIsPreviewing == true)
    {
        samplePreview();
    }
    else
    {
        startPreview();
    }
}

void WorldSequenceTimeline::stepFrame(bool isForward)
{
    if (mSession.HasSequence() == true)
    {
        seek(StepSequenceFrame(mPlayheadTick, mSession.GetDocument().TicksPerSecond, mUnit, isForward));
    }
}

void WorldSequenceTimeline::stepKey(bool isForward)
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const SequenceItem& item = mRows->GetSelection();
    const bool hasTrack = item.Kind == SequenceItemKind::Track || item.Kind == SequenceItemKind::Key;
    bool hasKey = false;
    uint64 nearest = mPlayheadTick;
    for (usize trackIndex = 0; trackIndex < document.Tracks.GetSize(); ++trackIndex)
    {
        const sequence::SequenceTrackRecord& track = document.Tracks[trackIndex];
        if (hasTrack == true && track.TrackId != item.Id)
        {
            continue;
        }
        for (usize keyIndex = 0; keyIndex < track.KeyCount; ++keyIndex)
        {
            sequence::SequenceKey key;
            const bool isUsable = sequence::TryGetSequenceKey(document, trackIndex, keyIndex, key) == true &&
                                  key.Tick >= document.PlaybackStartTick && key.Tick < document.PlaybackEndTick &&
                                  (isForward == true ? key.Tick > mPlayheadTick : key.Tick < mPlayheadTick);
            if (isUsable == true && (hasKey == false || (isForward == true ? key.Tick < nearest : key.Tick > nearest)))
            {
                hasKey = true;
                nearest = key.Tick;
            }
        }
    }
    if (hasKey == false)
    {
        return;
    }
    if (hasTrack == true)
    {
        mRows->SetSelection({ .Kind = SequenceItemKind::Key, .Id = item.Id, .Tick = nearest });
        clearProblem();
        refreshKeyEditor();
    }
    seek(nearest);
}

void WorldSequenceTimeline::setPlaying(bool shouldPlay)
{
    if (shouldPlay == mIsPlaying)
    {
        return;
    }
    if (shouldPlay == true)
    {
        startPreview();
        if (mIsPreviewing == false)
        {
            return;
        }
        const sequence::SequenceDocument& document = mSession.GetDocument();
        mStagedPlacement = {};
        mPlaybackOrigin = mPlayheadTick == document.PlaybackEndTick - 1 ? document.PlaybackStartTick : mPlayheadTick;
        mHasPlaybackClock = false;
        mPlaybackTimer.start();
    }
    else
    {
        mPlaybackTimer.stop();
    }
    mIsPlaying = shouldPlay;
    mPlay->setText(shouldPlay == true ? tr("Pause") : tr("Play"));
}

void WorldSequenceTimeline::AdvancePlayback(uint64 nowTicks)
{
    if (mIsPlaying == false)
    {
        return;
    }
    if (mHasPlaybackClock == false)
    {
        mHasPlaybackClock = true;
        mPlaybackStartedAt = nowTicks;
    }
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const uint64 span = document.PlaybackEndTick - document.PlaybackStartTick;
    // The position comes from the clock, so a slow frame is skipped rather than played late.
    uint64 offset = mPlaybackOrigin - document.PlaybackStartTick +
                    GetElapsedTicks(nowTicks - mPlaybackStartedAt, document.TicksPerSecond);
    const bool isFinished = mIsLooping == false && offset >= span - 1;
    offset = isFinished == true ? span - 1 : offset % span;
    mPlayheadTick = document.PlaybackStartTick + offset;
    refreshScrubber();
    samplePreview();
    if (isFinished == true)
    {
        setPlaying(false);
    }
}

bool WorldSequenceTimeline::IsPlaying() const noexcept
{
    return mIsPlaying;
}

uint64 WorldSequenceTimeline::GetPlayheadTick() const noexcept
{
    return mPlayheadTick;
}

void WorldSequenceTimeline::setViewMode(ViewMode mode)
{
    if (mode != ViewMode::EditorCamera)
    {
        startPreview();
        if (mIsPreviewing == false || mSample.HasCamera == false)
        {
            showProblem(tr("This sequence has no camera to look through."),
                        {{tr("Add Camera from View"), [this]() { addCamera(); }}});
            refreshControls();
            return;
        }
    }
    leavePilot();
    mViewMode = mode;
    if (mode == ViewMode::PilotCamera)
    {
        mViewBeforePilot = mPreviewOrNull->GetNavigationView();
        mHasPilotView = true;
    }
    samplePreview();
    refreshControls();
}

void WorldSequenceTimeline::leavePilot()
{
    if (mHasPilotView == true && mPreviewOrNull.isNull() == false)
    {
        mPreviewOrNull->RestoreNavigationView(mViewBeforePilot);
    }
    mHasPilotView = false;
    mHasPilotSample = false;
}

void WorldSequenceTimeline::showStatus(const QString& message)
{
    mStatus->setText(message);
}

void WorldSequenceTimeline::showProblem(const QString& message, const QList<Repair>& repairs)
{
    mRepairs = repairs;
    mProblem->setText(message);
    mRepair->setVisible(repairs.isEmpty() == false);
    mAlternativeRepair->setVisible(repairs.size() > 1);
    mRepair->setText(repairs.isEmpty() == true ? QString() : repairs.at(0).Name);
    mAlternativeRepair->setText(repairs.size() > 1 ? repairs.at(1).Name : QString());
    mProblemRow->show();
}

void WorldSequenceTimeline::clearProblem()
{
    // A preparation problem describes the document, so only a working preparation clears it.
    if (mHasPreparationProblem == false)
    {
        mRepairs.clear();
        mProblem->clear();
        mProblemRow->hide();
    }
}

void WorldSequenceTimeline::refreshControls()
{
    const bool hasWorld = mWorldOrNull != nullptr && mWorldOrNull->Loaded() == true;
    const bool hasSequence = hasWorld == true && mSession.HasSequence() == true;
    const bool isPosing = mIsPreviewing == true && canBindSelection() == true;
    const SequenceItem& item = mRows->GetSelection();
    const usize trackIndex = sequence::FindSequenceTrack(mSession.GetDocument(), item.Id);
    const bool hasTrack = (item.Kind == SequenceItemKind::Track || item.Kind == SequenceItemKind::Key) &&
                          trackIndex < mSession.GetDocument().Tracks.GetSize();
    mNew->setEnabled(hasWorld);
    mOpen->setEnabled(hasWorld);
    mSave->setEnabled(mSession.HasSequence());
    mPreview->setEnabled(hasSequence);
    mPreview->setText(mIsPreviewing == true ? tr("Stop Preview") : tr("Preview"));
    mKey->setText(tr("Set %1 Key").arg(mChannel->currentText().section(':'_L1, 0, 0)));
    for (QWidget* widget : QList<QWidget*>{mTime, mScrubber, mView, mRows})
    {
        widget->setEnabled(hasSequence);
    }
    for (QAction* action : mSequenceActions)
    {
        action->setEnabled(hasSequence);
    }
    for (QAction* action : mEditActions)
    {
        action->setEnabled(hasSequence == true && mCanEdit == true);
    }
    mChannel->setEnabled(isPosing);
    mKey->setEnabled(isPosing);
    mWorldPosition->setEnabled(isPosing);
    mApplyPose->setEnabled(isPosing);
    mCameraKey->setEnabled(mIsPreviewing == true && mCanEdit == true);
    mDelete->setEnabled(mDelete->isEnabled() == true && item.Kind != SequenceItemKind::None);
    mMute->setEnabled(mMute->isEnabled() == true && hasTrack == true);
    mMute->setText(hasTrack == true && mSession.GetDocument().Tracks[trackIndex].IsEnabled == false ? tr("Unmute Track")
                                                                                                    : tr("Mute Track"));
    mRebind->setEnabled(mRebind->isEnabled() == true && canBindSelection() == true &&
                        (hasTrack == true || item.Kind == SequenceItemKind::Binding));
    const QSignalBlocker blocker(mView);
    mView->setCurrentIndex(static_cast<int>(mViewMode));
}

void WorldSequenceTimeline::refreshRows()
{
    if (mSession.HasSequence() == false)
    {
        mRows->Clear();
        refreshKeyEditor();
        refreshPresentation();
        return;
    }
    const sequence::SequenceDocument& document = mSession.GetDocument();
    QHash<uint64, QString> names;
    QSet<uint64> missing;
    for (const sequence::SequenceBindingRecord& binding : document.Bindings)
    {
        names.insert(binding.BindingId, getBindingName(binding.BindingId));
        if (isMissing(binding) == true)
        {
            missing.insert(binding.BindingId);
        }
    }
    const SequenceItem item = mRows->GetSelection();
    mRows->SetDocument(document, names, missing);
    sequence::SequenceKey key;
    if (item.Kind == SequenceItemKind::Key && tryGetSelectedKey(key) == false)
    {
        // Undo removed the selected key, so keep its track.
        mRows->SetSelection({ .Kind = SequenceItemKind::Track, .Id = item.Id });
    }
    mEditedItem = {};
    refreshKeyEditor();
    refreshScrubber();
    refreshPresentation();
}

void WorldSequenceTimeline::refreshKeyEditor()
{
    const SequenceItem& item = mRows->GetSelection();
    const bool hasTime = item.Kind == SequenceItemKind::Key || item.Kind == SequenceItemKind::CameraCut;
    mKeyEditor->setEnabled(hasTime == true && mCanEdit == true);
    if (item == mEditedItem && hasTime == true)
    {
        return; // Keep a draft that has not been applied.
    }
    mEditedItem = item;
    sequence::SequenceKey key;
    const bool hasKey = tryGetSelectedKey(key);
    mKeyTime->setText(hasTime == true ? formatTime(item.Tick) : QString());
    mKeyValue->setText(hasKey == true ? FormatSequenceValue(key) : QString());
    mKeyValue->setCursorPosition(0);
    mKeyValue->setEnabled(hasKey);
    mKeyBlend->setEnabled(hasKey == true && key.Channel != sequencer::SequenceChannel::Visibility);
    mKeyBlend->setCurrentIndex(mKeyBlend->findData(
        static_cast<int>(key.Channel == sequencer::SequenceChannel::Visibility ? sequencer::SequenceInterpolation::Step
                                                                               : key.Interpolation)));
}

void WorldSequenceTimeline::refreshScrubber()
{
    if (mSession.HasSequence() == false)
    {
        return;
    }
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const uint64 span = document.PlaybackEndTick - 1 - document.PlaybackStartTick;
    const uint64 frameStep =
        math::Max(uint64{1}, uint64{document.TicksPerSecond} * mUnit.Rate.Denominator / mUnit.Rate.Numerator);
    mSliderStepTicks = math::Max(frameStep, (span + MAX_SLIDER_STEPS - 1) / MAX_SLIDER_STEPS);
    const uint64 steps = (span + mSliderStepTicks - 1) / mSliderStepTicks;
    const uint64 minimumInterval = (steps + MAX_RULER_DIVISIONS - 1) / MAX_RULER_DIVISIONS;
    const uint64 secondInterval = math::Min(MAX_SLIDER_STEPS, document.TicksPerSecond / mSliderStepTicks);
    const QSignalBlocker blocker(mScrubber);
    mScrubber->setRange(0, static_cast<int>(steps));
    mScrubber->setTickInterval(static_cast<int>(math::Max(uint64{1}, math::Max(minimumInterval, secondInterval))));
    const uint64 offset = mPlayheadTick - document.PlaybackStartTick;
    const uint64 step = (offset + mSliderStepTicks / 2) / mSliderStepTicks;
    mScrubber->setValue(offset == span ? mScrubber->maximum() : static_cast<int>(step));
    mTime->setText(formatTime(mPlayheadTick));
}
} // namespace ludus::editor
