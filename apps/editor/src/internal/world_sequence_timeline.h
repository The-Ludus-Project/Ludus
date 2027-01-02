#pragma once

#include "internal/render_preview.h"
#include "internal/sequence_document_session.h"
#include "internal/sequence_scene_adapter.h"
#include "internal/sequence_time_text.h"
#include "internal/sequence_timeline_view.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <functional>

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QSlider;

namespace ludus::editor
{
class PreviewViewport;
class WorldDocument;
class RendererWorkspace;

/// A validated editor sequence source and its authored bindings.
struct EditorSequenceSource final
{
    QByteArray Bytes;
    content::sequence_content::SequenceDocument Document;
};

/// Authors one sequence against the open World.
///
/// Sampling shows poses, visibility and the sequence camera in the viewport without editing the World. Every edit
/// goes through the shared sequence commands as one undo step, so a rejected edit changes nothing and its reason
/// and repair appear beside the key editor. The last accepted sample stays visible while a change cannot be
/// prepared.
class WorldSequenceTimeline final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldSequenceTimeline(QWidget* parent);
    ~WorldSequenceTimeline() override;

    void SetWorld(const WorldDocument& world,
                  const QString& path,
                  const QString& root,
                  PreviewViewport& inoutViewport,
                  RenderPreview& inoutPreview,
                  const QString& selected,
                  bool canEdit);
    void StopPreview();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    void SetCaptureWorkspace(RendererWorkspace& inoutWorkspace);
#endif
    [[nodiscard]] bool IsPreviewing() const noexcept;
    [[nodiscard]] bool ConfirmDiscard();
    /// Read and validate an editable project sequence before changing the active World or timeline.
    [[nodiscard]] static bool
    ReadProjectSequence(const QString& root, const QString& path, EditorSequenceSource& outSource, QString& outError);
    [[nodiscard]] bool IsForCurrentWorld(const EditorSequenceSource& source) const;
    [[nodiscard]] bool OpenSequence(const QString& path, const EditorSequenceSource& source);
    void CreateSequence();
    [[nodiscard]] bool SaveSequence(const QString& path);
    /// Compare a recorded handheld camera take with the open sequence and add the accepted camera as one undo step.
    /// A rejected or cancelled take leaves the sequence and its cameras unchanged.
    void ImportCameraTake(const QString& path);
    /// Keep a gizmo placement as an uncommitted pose at the playhead, for Set Key or Apply Pose to World.
    void StagePlacement(const QString& entity, const QJsonObject& placement);
    /// Show a live gizmo drag at the playhead; an empty placement ends it. Playback pauses at the drag's start.
    void UpdateGesture(const QString& entity, const QJsonObject& placement);

    /// Advance a playing preview to a monotonic clock reading. Late calls skip samples instead of falling behind.
    /// @param nowTicks foundation::time::NowTicks() reading in nanoseconds.
    void AdvancePlayback(foundation::uint64 nowTicks);
    [[nodiscard]] bool IsPlaying() const noexcept;
    /// Tick the preview was last asked to show.
    [[nodiscard]] foundation::uint64 GetPlayheadTick() const noexcept;
    /// Record which sequence revision the visible image was drawn from. An older revision than the last is ignored.
    void RecordPresentedRevision(foundation::uint64 revision);

Q_SIGNALS:
    void BrowseSequencesRequested();
    void SequenceSaved(const QString& path);
    /// Write a sampled or staged pose to the World as an ordinary placement edit. Sent after the preview stops.
    void ApplyPoseRequested(const QString& entity, const QJsonObject& placement);

private:
    /// A named action that resolves a rejected edit.
    struct Repair final
    {
        QString Name;
        std::function<void()> Apply;
        /// Asked before Apply when the repair discards authored data; false keeps the problem and its repairs.
        std::function<bool()> Confirm = nullptr;
    };
    enum class ViewMode : foundation::uint8
    {
        EditorCamera,   ///< Navigate freely; never edits camera keys.
        SequenceCamera, ///< Look through the camera selected at the playhead.
        PilotCamera,    ///< Start at the sequence camera and navigate to a new pose to key.
    };
    struct PresentedSample final
    {
        foundation::uint64 Revision = 0;
        foundation::uint64 Tick = 0;
    };
    /// One accepted preparation with the World revision its target indices belong to.
    struct AcceptedScene final
    {
        SequenceSceneAdapter Adapter;
        gameplay::sequencer::PreparedSequenceScene Scene;
    };

    void createActions();
    void createLayout();
    QAction* addAction(const QString& objectName,
                       const QString& text,
                       const QKeySequence& shortcut,
                       void (WorldSequenceTimeline::*slot)());
    void fillKeyMenu(QMenu& inoutMenu);
    void generateKeys();
    void chooseCameraTake();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    void exportSequence();
    QPointer<RendererWorkspace> mCaptureWorkspaceOrNull;
#endif
    void fillAlignMenu(QMenu& inoutMenu);
    void fillTimingMenu(QMenu& inoutMenu);

    [[nodiscard]] bool rebindSequence(const QString& path, const EditorSequenceSource& source, QByteArray& outSource);
    [[nodiscard]] bool saveSequence();
    [[nodiscard]] bool tryReadWorldReference(bool shouldPin,
                                             gameplay::sequencer::SequenceWorldReference& outWorld) const;
    [[nodiscard]] bool matchesWorld(const gameplay::sequencer::SequenceWorldReference& expected,
                                    gameplay::sequencer::SequenceWorldReference& outWorld) const;

    void startPreview();
    void acceptDocument();
    void captureWorld();
    /// Prepare the current document, keeping the last accepted scene when it fails.
    void prepareScene();
    void showPreparationProblem(const gameplay::sequencer::SequenceDiagnostic& diagnostic);
    void samplePreview();
    /// Whether an enabled track or a camera would change what the World shows.
    [[nodiscard]] bool writesAnything() const;
    [[nodiscard]] bool trySample(foundation::uint64 tick, SequencePreviewSample& outSample);
    void sampleGizmo(foundation::uint64 tick);
    void showStagedPose(const QJsonObject& placement);
    void notePresentation();

    void seek(foundation::uint64 tick);
    void stepFrame(bool isForward);
    void stepKey(bool isForward);
    void setPlaying(bool shouldPlay);
    void setViewMode(ViewMode mode);
    void leavePilot();

    [[nodiscard]] bool canBindSelection() const;
    /// Binding of a World entity, or zero.
    [[nodiscard]] foundation::uint64 findBinding(const QString& entity) const;
    [[nodiscard]] QString getBoundEntity(const content::sequence_content::SequenceBindingRecord& binding) const;
    [[nodiscard]] QString getBindingName(foundation::uint64 bindingId) const;
    [[nodiscard]] QString getTrackName(foundation::uint64 trackId) const;
    [[nodiscard]] QString formatTime(foundation::uint64 tick) const;
    [[nodiscard]] QString describeInterval(foundation::uint64 tick) const;
    [[nodiscard]] bool isMissing(const content::sequence_content::SequenceBindingRecord& binding) const;
    /// Camera the selection or playhead refers to, or zero.
    [[nodiscard]] foundation::uint64 getActiveCamera() const;
    /// Existing track writing a channel of a binding, preferring an enabled one, or zero.
    [[nodiscard]] foundation::uint64 findTrack(foundation::uint64 bindingId,
                                               gameplay::sequencer::SequenceChannel channel) const;
    [[nodiscard]] bool tryGetSelectedKey(content::sequence_content::SequenceKey& outKey) const;

    /// Apply an edit; a rejection explains itself with the given repairs, or with those its cause implies.
    bool applyEdit(const QString& name, const SequenceDocumentSession::Edit& edit, const QList<Repair>& repairs = {});
    [[nodiscard]] QString describeError(const content::sequence_content::SequenceContentError& error) const;
    void setKey();
    /// Set keys of one entity in one undo step, creating its binding and tracks as needed.
    bool setObjectKeys(const QString& entity,
                       const QList<content::sequence_content::SequenceKey>& keys,
                       const QString& name);
    [[nodiscard]] bool tryMakeObjectBinding(const QString& entity,
                                            content::sequence_content::SequenceBindingRecord& outBinding);
    /// Say when a turn between neighbouring rotation keys is longer than the shortest-path blend can show.
    void offerMiddleKey(foundation::uint64 trackId, const QJsonArray& degrees);
    void keyWorldPosition();
    void applyPose();
    void addCamera();
    void setCameraKey();
    void cutToCamera();
    void deleteSelection();
    void moveItem(const SequenceItem& item, foundation::uint64 destination);
    void shiftTrack();
    void shiftFromKey();
    void askShift(bool isFromKey);
    void toggleTrack();
    void setTrackEnabled(foundation::uint64 trackId, bool isEnabled);
    void duplicateTrack();
    void moveTrackUp();
    void moveTrackDown();
    void moveTrack(bool isUp);
    void rebindSelection();
    void focusKeyEditor();
    void applyKeyTime();
    void applyKeyValue();
    void applyKeyBlend();
    void askPlaybackRange();
    void convertTimebase(foundation::uint32 ticksPerSecond);
    void askTimebase();
    void setUnit(const SequenceTimeUnit& unit);

    /// Ask before discarding or changing authored data. Cancel is the default.
    [[nodiscard]] bool
    confirmChange(const QString& title, const QString& question, const QString& details, const QString& action);
    /// Offer to delete a missing target's binding together with its tracks and keys.
    [[nodiscard]] Repair makeRemoveBindingRepair(foundation::uint64 bindingId);
    void showStatus(const QString& message);
    void showProblem(const QString& message, const QList<Repair>& repairs = {});
    void clearProblem();
    void refreshControls();
    void refreshRows();
    void refreshKeyEditor();
    void refreshScrubber();
    void refreshPresentation();

    const WorldDocument* mWorldOrNull = nullptr;
    QPointer<PreviewViewport> mViewportOrNull;
    QPointer<RenderPreview> mPreviewOrNull;
    QString mWorldPath;
    QString mProjectRoot;
    QString mSelected;
    QString mSequencePath;
    SequenceDocumentSession mSession;
    /// The World the open World's saved bytes identify, admitted when the preview started.
    gameplay::sequencer::SequenceWorldReference mPreviewWorld;
    /// Identity of the sequence that mAccepted samples.
    foundation::identity::AssetId mAcceptedSequence;
    /// The World reference of the accepted document.
    gameplay::sequencer::SequenceWorldReference mSequenceWorld;
    /// The current World revision, which bindings and new keys resolve against.
    SequenceSceneAdapter mAdapter;
    QJsonObject mCapturedDraft;
    QByteArray mCapturedScene;
    bool mHasCapture = false;
    AcceptedScene mAccepted;
    foundation::Array<gameplay::sequencer::SequenceTargetOverride> mOverrides;
    SequencePreviewSample mSample;
    SequenceSceneAdapter::PreviewLimits mLimits;
    /// Uncommitted pose of the selection at the playhead.
    QJsonObject mStagedPlacement;
    QJsonObject mSampledPlacement;
    foundation::math::Affine3 mSampledParentToWorld;
    QList<PresentedSample> mSubmitted;
    PresentedSample mPresented;
    QList<Repair> mRepairs;
    RenderPreview::NavigationView mViewBeforePilot;
    QTimer mPlaybackTimer;
    QTimer mPresentationTimer;
    SequenceTimeUnit mUnit;
    SequenceItem mEditedItem;
    gameplay::camera::CameraSample mPilotSample;
    foundation::uint32 mTicksPerSecond = 0;
    foundation::uint64 mPlayheadTick = 0;
    foundation::uint64 mPlaybackOrigin = 0;
    foundation::uint64 mPlaybackStartedAt = 0;
    foundation::uint64 mSliderStepTicks = 1;
    ViewMode mViewMode = ViewMode::EditorCamera;
    bool mIsPreviewing = false;
    bool mIsPlaying = false;
    bool mIsLooping = true;
    bool mCanEdit = false;
    bool mHasGesture = false;
    bool mHasPreparationProblem = false;
    bool mHasPlaybackClock = false;
    bool mHasPilotView = false;
    bool mHasPilotSample = false;

    QPushButton* mNew;
    QPushButton* mOpen;
    QPushButton* mSave;
    QPushButton* mPreview;
    QPushButton* mUndo;
    QPushButton* mRedo;
    QPushButton* mKey;
    QComboBox* mChannel;
    QComboBox* mView;
    QSlider* mScrubber;
    QLineEdit* mTime;
    QWidget* mKeyEditor;
    QLineEdit* mKeyTime;
    QLineEdit* mKeyValue;
    QComboBox* mKeyBlend;
    SequenceTimelineView* mRows;
    QWidget* mProblemRow;
    QLabel* mProblem;
    QPushButton* mRepair;
    QPushButton* mAlternativeRepair;
    QLabel* mPresentation;
    QLabel* mStatus;
    QAction* mPlay;
    QAction* mCameraKey;
    QAction* mDelete;
    QAction* mMute;
    QAction* mRebind;
    QAction* mWorldPosition;
    QAction* mApplyPose;
    QList<QAction*> mEditActions;
    /// The transport row shows play and the four steps; the Timing menu lists the rest.
    static constexpr qsizetype TRANSPORT_ACTIONS = 5;
    QList<QAction*> mSequenceActions;
};
} // namespace ludus::editor
