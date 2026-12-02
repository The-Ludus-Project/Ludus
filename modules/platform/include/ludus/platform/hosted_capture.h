#pragma once

// Hosted capture transport: the editor asks a hosted game to capture one frame of its own
// device for a graphics debugger, and the game reports the request's progress over the same
// hosted-window channel as its frames. Platform moves bounded messages; the game's RHI
// capture bridge arms the capture and the editor owns target selection and the request
// directory. The contract is owned by docs/architecture/editor-gui-systems.md, "Hosted capture".

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/platform/hosted_surface.h>

#include <string_view>

namespace ludus::platform
{
/// Largest producer name a capture report carries, in UTF-8 bytes without a terminator.
inline constexpr foundation::usize HOSTED_CAPTURE_PRODUCER_NAME_BYTES = 63;
/// Capture requests the endpoint may have sent and not yet seen answered.
inline constexpr foundation::usize MAX_HOSTED_CAPTURE_REQUESTS = 4;
/// Longest capture deadline a request may carry, in milliseconds (ten minutes); the game's
/// RHI admits the same range.
inline constexpr foundation::uint64 MAX_HOSTED_CAPTURE_DEADLINE_MILLISECONDS = 600'000;
/// Longest capture root a hosted window accepts from the environment, in bytes.
inline constexpr foundation::usize HOSTED_CAPTURE_ROOT_BYTES = 1024;
/// Bytes of the random name the editor gives one capture's directory.
inline constexpr foundation::usize HOSTED_CAPTURE_DIRECTORY_NAME_BYTES = 16;

/// @brief Environment variable naming the directory under which a hosted game writes captures.
///
/// The editor sets it, as an absolute native path, when it launches a game into a hosted
/// window. Each capture request names one existing subdirectory of it, which the editor
/// creates before sending the request; the game never creates or chooses directories. The
/// hosted window reads it once when it is created (HostedCaptureChannel::GetCaptureRoot()).
inline constexpr char HOSTED_CAPTURE_DIRECTORY_ENVIRONMENT_VARIABLE[] = "LUDUS_HOSTED_CAPTURE_DIRECTORY";

/// Terminated producer name storage; bytes after the terminator are zero.
using HostedCaptureProducerName = foundation::StaticArray<char, HOSTED_CAPTURE_PRODUCER_NAME_BYTES + 1>;
/// Random directory name of one capture, spelled as lowercase hexadecimal on disk.
using HostedCaptureDirectoryName = foundation::StaticArray<foundation::uint8, HOSTED_CAPTURE_DIRECTORY_NAME_BYTES>;

/// @brief What an editor asks of the game's capture bridge.
enum class HostedCaptureRequestKind : foundation::uint8
{
    /// Report what a Capture would do now: the tool and the first reason it cannot capture.
    Query = 0,
    /// Capture the game's next eligible frame into the named directory.
    Capture = 1,
    /// Cancel a capture the game is running.
    Cancel = 2,
};

/// @brief One capture request.
///
/// Capture identifies one editor capture and is never reused by an editor process, so a
/// late report of an earlier capture is recognizable after the game restarts. Request
/// numbers increase strictly within a session.
struct HostedCaptureRequest final
{
    /// Query, Capture or Cancel.
    HostedCaptureRequestKind Kind = HostedCaptureRequestKind::Query;
    /// Editor capture identity: zero for Query, nonzero otherwise.
    foundation::uint64 Capture = 0;
    /// Nonzero request number, strictly increasing within one hosted-window session.
    foundation::uint64 Request = 0;
    /// Capture only: deadline in milliseconds, at least one. Zero for Query and Cancel.
    foundation::uint64 DeadlineMilliseconds = 0;
    /// Capture only: the subdirectory of HOSTED_CAPTURE_DIRECTORY_ENVIRONMENT_VARIABLE that
    /// receives the capture, not all zero. All zero for Query and Cancel.
    HostedCaptureDirectoryName Directory{};
};

/// @brief Whether the game's capture bridge interpreted a request.
enum class HostedCaptureResult : foundation::uint8
{
    /// The capture bridge answered; the report's state, error and tool are meaningful.
    Ok = 0,
    /// The game attached no capture bridge to its window. Every code is zero.
    Unattached = 1,
    /// Cancel: the request names a capture the game is not running. Every code is zero.
    UnknownCapture = 2,
};

/// @brief Lifecycle of one game capture; the values of rhi::GraphicsCaptureState.
enum class HostedCaptureState : foundation::uint8
{
    /// No request owns the game's capture adapter; the answer to a Query.
    Idle = 0,
    /// Admitted and waiting for an eligible frame.
    Armed = 1,
    /// Native capture started for the frame being recorded.
    Capturing = 2,
    /// Native stop issued; waiting for the artifact to be verified.
    Finalizing = 3,
    /// The artifact was verified and its manifest published. Terminal.
    Complete = 4,
    /// Terminal failure; the error names the reason.
    Failed = 5,
    /// Cancelled by the editor. Terminal.
    Cancelled = 6,
};

/// @brief Graphics debugger behind the game's capture adapter; the values of rhi::GraphicsCaptureTool.
enum class HostedCaptureTool : foundation::uint8
{
    /// The game's device has no capture adapter.
    None = 0,
    /// Apple's Metal capture manager, writing a `.gputrace` document.
    Metal = 1,
    /// RenderDoc's in-application API on Linux/Vulkan and Windows/D3D12.
    RenderDoc = 2,
};

/// @brief Why the game cannot capture, or why its capture failed; the values of
/// rhi::GraphicsCaptureError, whose documentation owns their meaning.
enum class HostedCaptureError : foundation::uint8
{
    /// No failure, or a Query whose Capture would be admitted.
    None = 0,
    /// The game has no ready device session to capture.
    InvalidTarget = 1,
    /// The request directory or deadline was rejected.
    InvalidRequest = 2,
    /// The game asked inside an open frame, or cancelled a finished capture.
    InvalidState = 3,
    /// The game's backend has no capture adapter in its build.
    UnsupportedBackend = 4,
    /// The tool runtime is not attached to the game process.
    ToolUnavailable = 5,
    /// The tool needs startup configuration; relaunch the game with capture support.
    RestartRequired = 6,
    /// Another capture, or an external tool session, owns the game's capture facility.
    Busy = 7,
    /// The capture directory is missing, unwritable or already holds the artifact.
    InvalidDestination = 8,
    /// No eligible frame was captured, or finalization did not finish, in time.
    DeadlineExceeded = 9,
    /// The game's device was lost before the capture finished.
    DeviceLost = 10,
    /// The game's device session ended before the capture finished.
    SessionEnded = 11,
    /// The captured frame failed before or during submission.
    FrameFailed = 12,
    /// The native capture tool reported a failure.
    NativeCaptureFailed = 13,
    /// The artifact was verified but its manifest could not be published.
    ManifestFailed = 14,
    /// The request named a capture that is neither current nor the most recent.
    StaleIdentity = 15,
};

/// @brief The game's answer to one HostedCaptureRequest, or progress of a running capture.
///
/// An answer names its request. A progress report has a zero Request, the Capture kind and the
/// capture it updates, and is sent when the capture's state changes after its answer. Frames
/// are the game device's frame sequence (rhi::GraphicsCaptureReport). HostedGeneration and
/// HostedSequence name the captured frame as the game presented it into the hosted surface:
/// the generation and sequence of the Present that carried it, so the editor can match the
/// capture with the image it displayed. They are zero until a frame is captured.
struct HostedCaptureReport final
{
    /// The answered request's kind; Capture for a progress report.
    HostedCaptureRequestKind Kind = HostedCaptureRequestKind::Query;
    /// Whether the capture bridge interpreted the request.
    HostedCaptureResult Result = HostedCaptureResult::Ok;
    /// The answered or updated capture; zero for a Query.
    foundation::uint64 Capture = 0;
    /// The answered request's number; zero for a progress report.
    foundation::uint64 Request = 0;
    /// Query: Idle. Otherwise the capture's state after the request.
    HostedCaptureState State = HostedCaptureState::Idle;
    /// Query: why a Capture would not be admitted now, or None. Otherwise the capture's error.
    HostedCaptureError Error = HostedCaptureError::None;
    /// The tool behind the game's capture adapter.
    HostedCaptureTool Tool = HostedCaptureTool::None;
    /// A complete, failed or cancelled capture kept an identified artifact in its directory.
    bool IsArtifactPreserved = false;
    /// The capture's manifest is published in its directory.
    bool IsManifestPublished = false;
    /// Game frame sequence when the capture was admitted.
    foundation::uint64 RequestedFrame = 0;
    /// Game frame sequence of the captured frame; zero before one is captured.
    foundation::uint64 CapturedFrame = 0;
    /// Frames skipped while armed because they were not eligible.
    foundation::uint32 SkippedFrames = 0;
    /// Hosted surface generation of the captured frame; zero before one is captured.
    foundation::uint32 HostedGeneration = 0;
    /// Hosted Present sequence of the captured frame; zero before one is captured.
    foundation::uint64 HostedSequence = 0;
    /// UTF-8 name the game gives its capture bridge, possibly empty.
    HostedCaptureProducerName ProducerName{};
};

/// @brief Producer side of the hosted capture channel, owned by a hosted window.
///
/// A capture bridge reaches it through NativeWindowInfo::HostedCaptureOrNull. While no
/// bridge is attached, the window answers every request itself (Unattached, or
/// UnknownCapture for a Cancel), so an editor learns that the game cannot capture instead
/// of waiting. Every call is nonblocking. Use it on the thread that pumps the window; it is
/// not synchronized. Capture messages never take the send room that the window keeps for
/// its surface messages, so a capture cannot delay a Present.
class HostedCaptureChannel
{
public:
    /// @brief Announce that a capture bridge answers requests from now on.
    ///
    /// Requests the window answered itself stay answered.
    virtual void AttachCapturer() noexcept = 0;
    /// @brief Stop answering requests; the window answers later requests itself.
    virtual void DetachCapturer() noexcept = 0;
    /// @brief Take the oldest request the window received from the endpoint.
    ///
    /// The window receives requests in HandleEvent(). An attached bridge must answer each
    /// taken request once with SendCaptureReport().
    /// @param outRequest The request; unchanged unless true is returned.
    /// @return true when a request was taken.
    [[nodiscard]] virtual bool TryTakeCaptureRequest(HostedCaptureRequest& outRequest) noexcept = 0;
    /// @brief The directory the editor named for captures when the window was created.
    ///
    /// Read from HOSTED_CAPTURE_DIRECTORY_ENVIRONMENT_VARIABLE. Empty when the variable is
    /// unset, empty or longer than HOSTED_CAPTURE_ROOT_BYTES. Valid while the window lives.
    [[nodiscard]] virtual std::string_view GetCaptureRoot() const noexcept = 0;
    /// @brief Send one answer or progress report.
    /// @return Ok; Busy when the capture send room is full (retry on a later frame);
    /// Disconnected; InvalidArgument for a report IsValidHostedCaptureReport() rejects.
    [[nodiscard]] virtual HostedSurfaceStatus SendCaptureReport(const HostedCaptureReport& report) noexcept = 0;

protected:
    /// Constructed only as part of a hosted window.
    HostedCaptureChannel() noexcept = default;
    /// Not destroyed through this interface.
    ~HostedCaptureChannel() = default;
    /// Not copyable through this interface.
    HostedCaptureChannel(const HostedCaptureChannel&) = default;
    /// Not copyable through this interface.
    HostedCaptureChannel& operator=(const HostedCaptureChannel&) = default;
    /// Not movable through this interface.
    HostedCaptureChannel(HostedCaptureChannel&&) = default;
    /// Not movable through this interface.
    HostedCaptureChannel& operator=(HostedCaptureChannel&&) = default;
};

/// @brief True when `request` has a known kind, a nonzero request number, and the capture
/// identity, deadline and directory its kind requires (HostedCaptureRequest). A Capture's
/// deadline is at most MAX_HOSTED_CAPTURE_DEADLINE_MILLISECONDS.
[[nodiscard]] bool IsValidHostedCaptureRequest(const HostedCaptureRequest& request) noexcept;

/// @brief True when `report` has known kinds and codes, a terminated UTF-8 producer name of
/// at most HOSTED_CAPTURE_PRODUCER_NAME_BYTES, and fields consistent with its kind and result.
///
/// An answer has a nonzero Request. A progress report has the Capture kind, an Ok result and a
/// nonzero capture. A Query answer has a zero capture and the Idle state. A report that is
/// not Ok carries only its kind, result, identities and name. A captured frame has a nonzero
/// sequence; a report without one has zero hosted fields.
[[nodiscard]] bool IsValidHostedCaptureReport(const HostedCaptureReport& report) noexcept;
} // namespace ludus::platform
