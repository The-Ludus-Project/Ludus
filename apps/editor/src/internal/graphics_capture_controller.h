#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/graphics_capture.h>

#include "internal/hosted_capture_client.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

// Editor graphics-debugger capture controls (G4). The request/state contract is owned by
// docs/architecture/graphics-debugging.md, "Editor, hosted game and SDK workflow".

namespace ludus::editor
{
class RenderPreview;

/// A process the editor can name as a capture target, with what Capture would do now.
struct GraphicsCaptureTargetOption final
{
    /// Workflow role of the target.
    graphics::rhi::GraphicsCaptureTargetRole Role = graphics::rhi::GraphicsCaptureTargetRole::Unspecified;
    /// Process identifier of the producer; zero when none is running.
    foundation::uint64 ProducerIdentity = 0;
    /// Device session or surface generation; a replacement with the same label changes it.
    foundation::uint64 SurfaceGeneration = 0;
    /// Display label, for example "Editor scene viewport".
    QString Label;
    /// Backend, tool and capability shown before arming.
    QString Capability;
    /// True when Capture would arm a request for this target now.
    bool IsAvailable = false;
    /// Why Capture is unavailable, and the step that makes it available.
    QString Reason;
};

/// Capture-controller lifecycle. Arming waits for the device's open frame to end.
enum class GraphicsCaptureControlState : foundation::uint8
{
    /// No request is active.
    Idle,
    /// Capture was pressed; the request is armed at the next frame boundary.
    Arming,
    /// The RHI admitted the request; it is Armed, Capturing or Finalizing.
    Active,
    /// The last request completed with a manifest.
    Complete,
    /// The last request failed or was refused; the last successful result is kept.
    Failed,
    /// The last request was cancelled; the last successful result is kept.
    Cancelled,
};

/// Paths of a completed capture.
struct GraphicsCaptureResult final
{
    /// Request-owned directory under the project's ignored out/captures/.
    QString Directory;
    /// Absolute path of the artifact file or bundle.
    QString Artifact;
    /// Absolute path of the published manifest.
    QString Manifest;
    /// The target the capture was requested for, as the report echoed it.
    QString TargetLabel;
    /// Session frame sequence of the captured frame.
    foundation::uint64 CapturedFrame = 0;
    /// Hosted Present sequence of the captured frame; zero outside a hosted game.
    foundation::uint64 HostedSequence = 0;
};

/// @brief GUI-thread owner of editor capture requests.
///
/// Lists the editor's capture targets with their backend, tool and capability, keeps the
/// user's selection by role, producer and generation, and refuses a selection whose target
/// was replaced or disappeared since it was chosen: Capture never redirects to another
/// process. A request is admitted between the viewport device's frames, polled with
/// rhi::GetGraphicsCaptureReport on a timer, and written to a fresh directory under the
/// project's ignored out/captures/. Capture never changes viewport publication, so a failed
/// or cancelled request keeps the last drawable view. Not synchronized.
///
/// A game playing in the viewport is a HostedProducer target. Its capture is requested over the
/// hosted-window channel (HostedCaptureClient) and runs in the game's own process, into a request
/// directory under the same out/captures/ that Play gave the game. The target is listed from the
/// game's answer to a Query; a game replaced or gone while its capture is pending ends that
/// capture with the reason and never receives it.
class GraphicsCaptureController final : public QObject
{
    Q_OBJECT
public:
    /// @param preview The viewport whose device captures EditorViewport frames; borrowed.
    explicit GraphicsCaptureController(RenderPreview* preview, QObject* parentOrNull = nullptr);
    /// Cancels an active request.
    ~GraphicsCaptureController() override;
    GraphicsCaptureController(const GraphicsCaptureController&) = delete;
    GraphicsCaptureController& operator=(const GraphicsCaptureController&) = delete;
    GraphicsCaptureController(GraphicsCaptureController&&) = delete;
    GraphicsCaptureController& operator=(GraphicsCaptureController&&) = delete;

    /// @brief Follow the visible World viewport.
    /// @return false while a request is arming or active; the request keeps its viewport.
    [[nodiscard]] bool SetPreviewSource(RenderPreview* preview);
    /// @brief Follow the game playing in the World viewport, or none.
    ///
    /// Call again when the game connects, disconnects or is replaced. A new game is asked what a
    /// capture would do; a capture pending for another game ends without being redirected.
    /// @param targetOrNull The game's capture channel; borrowed until the next call.
    /// @param producerName The game's display name; may be empty.
    void SetHostedTarget(HostedCaptureTarget* targetOrNull, const QString& producerName);
    /// Whether Play starts games with Metal's capture layer; saved in the editor's preferences.
    [[nodiscard]] static bool IsHostedCaptureLayerEnabled();
    /// @brief Start later Play sessions with or without Metal's capture layer, and save the choice.
    void SetHostedCaptureLayerEnabled(bool isEnabled);
    /// World recorded with each request. An absolute path is recorded relative to the project
    /// root, or as its file name when it lies outside the project.
    void SetWorldIdentity(const QString& world);
    /// Project root whose out/captures/ receives captures; the current directory when empty.
    void SetProjectRoot(const QString& root);
    /// @brief Refuse Capture with a reason while another tool owns the target, such as a
    /// profiling recording; empty clears it.
    void SetBusyReason(const QString& reason);

    /// Targets the editor can name now, the editor viewport first.
    [[nodiscard]] QList<GraphicsCaptureTargetOption> GetTargets() const;
    /// @brief Select a target by role, producer and generation, as listed by GetTargets().
    void SelectTarget(const GraphicsCaptureTargetOption& target);
    /// The selected target, as it was when selected; Unspecified role before any selection.
    [[nodiscard]] const GraphicsCaptureTargetOption& GetSelectedTarget() const noexcept;
    /// @brief Why the selection cannot be captured now; empty when Capture would arm it.
    [[nodiscard]] QString GetSelectionProblem() const;

    /// @brief Capture the selected target's next eligible frame.
    /// @return false, with the reason in GetStatus() and nothing written, when the selection
    /// is missing, stale or unavailable, a request is active, or the destination cannot be made.
    [[nodiscard]] bool Capture();
    /// Cancel the arming or active request; the RHI keeps an identified partial artifact.
    void Cancel();
    /// Poll the active request now (the timer also does this).
    void Poll();

    [[nodiscard]] GraphicsCaptureControlState GetState() const noexcept;
    /// True while a request is arming or active.
    [[nodiscard]] bool IsBusy() const noexcept;
    /// Status of the last request or refusal, with its repair.
    [[nodiscard]] QString GetStatus() const;
    /// The active or last request's RHI report; default before any request.
    [[nodiscard]] const graphics::rhi::GraphicsCaptureReport& GetReport() const noexcept;
    /// The last completed capture, kept when a later request fails; empty paths before one.
    [[nodiscard]] const GraphicsCaptureResult& GetLastResult() const noexcept;
    /// Directory of the active or last request, holding any preserved partial artifact.
    [[nodiscard]] QString GetLastDirectory() const;

    /// Text naming a capture error and its repair for a tool; shared with the status.
    [[nodiscard]] static QString DescribeError(graphics::rhi::GraphicsCaptureError error,
                                               graphics::rhi::GraphicsCaptureTool tool);
    /// Display name of a target role.
    [[nodiscard]] static QString DescribeRole(graphics::rhi::GraphicsCaptureTargetRole role);

    /// @brief Whether the World can be played in its own window for a standalone capture.
    /// @param reason Why not, with the repair; ignored when available.
    void SetStandaloneAvailability(bool isAvailable, const QString& reason);
    /// Why a standalone capture cannot start now; empty when CaptureStandalone() would launch it.
    [[nodiscard]] QString GetStandaloneProblem() const;
    /// @brief Capture the World's next playable frame in a standalone window (the fallback).
    ///
    /// Creates a request directory under out/captures/ and emits StandaloneCaptureRequested() so
    /// the window launches Play in its own window with that request. The player captures the
    /// frame after its first playable one as a Standalone producer and exits; the result is read
    /// from its manifest. Ends with BeginStandaloneLaunch() and EndStandaloneLaunch().
    /// @return false, with the reason in GetStatus(), when a request is active or none can start.
    [[nodiscard]] bool CaptureStandalone();
    /// The standalone Play job started; the capture now waits for the player's manifest.
    void BeginStandaloneLaunch();
    /// @brief The standalone Play job ended, or its launch was refused.
    /// @param refusal Why Play did not start; empty when the job ran and ended.
    void EndStandaloneLaunch(const QString& refusal);
    /// The hosted capture client; for tests and diagnostics.
    [[nodiscard]] const HostedCaptureClient& GetHostedClient() const noexcept;

Q_SIGNALS:
    /// Targets, selection, state or status changed.
    void Changed();
    /// Whether Play starts games with Metal's capture layer changed.
    void HostedCaptureLayerChanged(bool isEnabled);
    /// Play the World in its own window with a capture request into `directory`.
    void StandaloneCaptureRequested(const QString& directory);
    /// Stop the standalone Play job of an active standalone capture.
    void StandaloneCaptureCancelRequested();

private:
    [[nodiscard]] GraphicsCaptureTargetOption describeViewport() const;
    /// The editor viewport or compositor: both render on the viewport's device.
    [[nodiscard]] GraphicsCaptureTargetOption describeDeviceTarget(graphics::rhi::GraphicsCaptureTargetRole role) const;
    [[nodiscard]] GraphicsCaptureTargetOption describeHosted() const;
    [[nodiscard]] bool captureHosted();
    /// Finish a standalone capture from its manifest; false while none is published.
    [[nodiscard]] bool finishStandaloneFromManifest();
    void updateHosted();
    void finishHosted();
    [[nodiscard]] static QString describeHostedError(graphics::rhi::GraphicsCaptureError error,
                                                     graphics::rhi::GraphicsCaptureTool tool);
    [[nodiscard]] bool tryArm();
    void finish(GraphicsCaptureControlState state, const QString& status);
    void refuse(const QString& status);
    void connectPreview();
    QPointer<RenderPreview> mPreview;
    QMetaObject::Connection mDeviceStopping;
    QMetaObject::Connection mDeviceChanged;
    /// The viewport device generation the targets were last announced with.
    foundation::uint64 mListedDeviceSerial = 0;
    QTimer mTimer;
    GraphicsCaptureTargetOption mSelected;
    bool mHasSelection = false;
    HostedCaptureClient mHosted;
    QString mHostedName;
    /// The active or last request went to the hosted game.
    bool mIsHostedRequest = false;
    /// Ends a hosted request whose game never reports a terminal state.
    QTimer mHostedDeadline;
    /// The active or last request is a standalone launch.
    bool mIsStandaloneRequest = false;
    /// The standalone Play job started and has not ended.
    bool mIsStandaloneLaunched = false;
    /// Cancel stopped the standalone Play job; its end is a cancellation.
    bool mIsStandaloneCancelRequested = false;
    bool mIsStandaloneAvailable = false;
    QString mStandaloneReason;
    /// Looks for the standalone player's manifest while its Play job runs.
    QTimer mStandaloneWatch;
    /// Ends a standalone request whose Play job never starts.
    QTimer mStandaloneStart;
    QString mWorld;
    QString mProjectRoot;
    QString mBusyReason;
    GraphicsCaptureControlState mState = GraphicsCaptureControlState::Idle;
    graphics::rhi::GraphicsCaptureTarget mArmingTarget;
    QString mArmingLabel;
    foundation::uint32 mArmingPolls = 0;
    QString mDirectory;
    graphics::rhi::GraphicsCaptureIdentity mIdentity;
    graphics::rhi::GraphicsCaptureReport mReport;
    GraphicsCaptureResult mLastResult;
    QString mStatus;
};
} // namespace ludus::editor
