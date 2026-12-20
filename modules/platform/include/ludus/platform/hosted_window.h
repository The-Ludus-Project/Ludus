#pragma once

// Hosted windows: a platform::Window whose events come from a host channel
// instead of an OS window server. The editor owns a HostedWindowEndpoint and
// passes its channel address to the game process in
// HOSTED_WINDOW_ENVIRONMENT_VARIABLE; the game's WindowManager then creates a
// hosted window instead of a native one. The design and the channel protocol are
// owned by docs/architecture/editor-gui-systems.md, "The hosted window".

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/logging/debug_text.hpp>
#include <ludus/input/key.h>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/hosted_capture.h>
#include <ludus/platform/hosted_recording.h>
#include <ludus/platform/hosted_surface.h>

#include <string_view>

namespace ludus::platform
{
/// @brief Environment variable that selects the hosted window backend.
///
/// Its value is the channel address that HostedWindowEndpoint::GetChannelAddress()
/// returns. When the variable is present, WindowManager::Initialize() and
/// WindowManager::CreateWindow() use the hosted backend and never open a native
/// window; an invalid value or a refused connection makes them fail instead of
/// falling back. When it is absent, the native backend runs unchanged.
/// It is a zero-terminated character array so it can be passed to both
/// `std::string_view` and C environment APIs.
inline constexpr char HOSTED_WINDOW_ENVIRONMENT_VARIABLE[] = "LUDUS_HOSTED_WINDOW";

/// @brief Why an endpoint refused a connecting window.
enum class HostedRefusal : foundation::uint8
{
    /// No refusal.
    None,
    /// The peer process runs under another user id.
    WrongUser,
    /// The Hello carried a token other than this session's.
    BadToken,
    /// The Hello carried another protocol version or key-vocabulary size.
    IncompatibleVersion,
    /// The first message was not a well-formed Hello.
    MalformedHello,
    /// No complete Hello arrived within the handshake timeout.
    HandshakeTimeout,
};

/// @brief Connection state of a HostedWindowEndpoint.
enum class HostedConnectionState : foundation::uint8
{
    /// Not started, stopped, or Start() failed.
    Stopped,
    /// The channel accepts connections and has yet to admit a window.
    Listening,
    /// One authenticated window is connected. The endpoint has stopped accepting connections.
    Connected,
    /// The admitted window disconnected or violated the protocol. The session is over.
    Disconnected,
};

/// @brief Result of a HostedWindowEndpoint operation.
enum class HostedEndpointStatus : foundation::uint8
{
    /// Done. For a Send call, the message is queued for the connected window.
    Ok,
    /// No window is connected. A state change (extent, visibility, focus, close) is
    /// still recorded and reaches the window when it is admitted; a key is dropped.
    NotConnected,
    /// The window has not drained the bounded send queue, so this message was
    /// dropped. Once the queue drains, the endpoint sends the current extent and
    /// visibility, an Overflow reset and the current focus baseline.
    Overflow,
    /// An argument is out of range: a zero or overlong path, an extent above the
    /// protocol limit, a non-finite or non-positive scale, an invalid key or
    /// visibility.
    InvalidArgument,
    /// The call does not apply now: the endpoint is stopped or already started, a key
    /// was sent without focus, or a message followed SendClose().
    InvalidState,
    /// The target has no hosted-window support (browser) or the operating system
    /// refused to create the rendezvous.
    Unavailable,
    /// The endpoint could not allocate its session state, or system entropy for the
    /// token was unavailable.
    OutOfMemory,
};

/// @brief Editor-side endpoint of one hosted-window session.
///
/// Start() creates a Unix stream socket in a private directory (mode 0700) on
/// macOS and Linux, or a local named pipe on Windows. It draws a 32-byte random token. Pass
/// GetChannelAddress() to the game process as HOSTED_WINDOW_ENVIRONMENT_VARIABLE.
/// Pump() admits at most one window: the peer must run under this process's user
/// identity and present the token and protocol version in its first message.
/// Admission closes the listener. Refused peers are disconnected and counted,
/// and the endpoint keeps listening for the real window.
///
/// The Send calls mirror the native window vocabulary: extent in backing pixels
/// plus scale, visibility, focus enter (with the held-key baseline) and loss,
/// physical key transitions and close. Stop() or destruction closes the channel,
/// which the window reports as a close.
///
/// All I/O is nonblocking and bounded; no call waits for the game. The endpoint
/// owns no toolkit objects and has no thread affinity, but it is not
/// synchronized: use one instance from one thread at a time. Available on macOS,
/// Linux and Windows. Elsewhere Start() returns Unavailable.
class HostedWindowEndpoint final
{
public:
    /// Session parameters for Start().
    struct StartInfo final
    {
        /// Existing absolute directory in which Start() creates the private session
        /// directory on macOS and Linux. Borrowed for the call. The resulting socket
        /// path must fit in 103 bytes, so prefer a short temporary directory.
        /// Windows ignores this field and creates a local named pipe.
        std::string_view ParentDirectory;
        /// Initial extent in backing pixels; at most 32768 per axis. Zero is allowed.
        foundation::uint32 Width = 0;
        /// Initial extent in backing pixels; at most 32768 per axis. Zero is allowed.
        foundation::uint32 Height = 0;
        /// Initial backing scale (backing pixels per logical point), in (0, 16].
        foundation::float32 Scale = 1.0F;
        /// Initial visibility.
        WindowVisibility Visibility = WindowVisibility::Visible;
        /// @brief The adapter that imports the window's hosted surface, or null when there is
        /// none to announce (Metal, or a consumer without an adapter identity).
        ///
        /// Borrowed for the call; the endpoint copies it and sends it in the Welcome. The
        /// window then reports it from HostedSurfaceChannel::TryGetConsumerAdapter(), and a
        /// Vulkan or Direct3D 12 game selects the announced adapter.
        const HostedAdapterIdentity* ConsumerAdapterOrNull = nullptr;
    };

public:
    /// Construct a stopped endpoint. Does not allocate.
    HostedWindowEndpoint() noexcept;
    /// Stop the session, closing the channel and removing its directory.
    ~HostedWindowEndpoint() noexcept;
    /// Not copyable: one endpoint owns the session's channel, directory and token.
    HostedWindowEndpoint(const HostedWindowEndpoint&) = delete;
    /// Not copyable: one endpoint owns the session's channel, directory and token.
    HostedWindowEndpoint& operator=(const HostedWindowEndpoint&) = delete;
    /// Not movable: the editor keeps one endpoint per session in place for its lifetime.
    HostedWindowEndpoint(HostedWindowEndpoint&&) = delete;
    /// Not movable: the editor keeps one endpoint per session in place for its lifetime.
    HostedWindowEndpoint& operator=(HostedWindowEndpoint&&) = delete;

    /// @brief Create the channel and token, and start listening.
    /// @param info Session parameters; the initial state reaches the window in its Welcome.
    /// @return Ok and state Listening; InvalidState when already started; InvalidArgument
    /// for an invalid initial state or a relative, empty or overlong Unix parent; OutOfMemory
    /// or Unavailable on resource failure. On failure the endpoint stays Stopped and
    /// leaves no directory behind.
    [[nodiscard]] HostedEndpointStatus Start(const StartInfo& info) noexcept;

    /// @brief End the session: close the channel, remove the socket and directory.
    ///
    /// A connected window observes channel loss and reports a close. Safe to call
    /// when stopped. The endpoint can be started again afterwards.
    void Stop() noexcept;

    /// @brief Channel address to publish in HOSTED_WINDOW_ENVIRONMENT_VARIABLE.
    ///
    /// Format `1:TOKEN:PATH` with 64 lowercase hexadecimal token digits. The path
    /// is an absolute Unix socket path or a logical Windows named-pipe address. The view
    /// points into the endpoint and stays valid until Stop() or destruction. It is
    /// a secret for the session: pass it only to the child's environment.
    /// @return The address, or an empty view when stopped.
    [[nodiscard]] std::string_view GetChannelAddress() const noexcept;

    /// @brief Absolute path of the private session directory, or empty when stopped.
    ///
    /// Valid until Stop() or destruction. Provided so callers can report or verify
    /// the location; the endpoint removes the directory itself.
    /// Windows uses a named pipe and returns an empty directory.
    [[nodiscard]] std::string_view GetDirectory() const noexcept;

    /// Current connection state.
    [[nodiscard]] HostedConnectionState GetState() const noexcept;
    /// Reason for the most recent refusal, or None.
    [[nodiscard]] HostedRefusal GetLastRefusal() const noexcept;
    /// Number of peers refused since Start().
    [[nodiscard]] foundation::uint32 GetRefusalCount() const noexcept;

    /// @brief Admit a pending window, progress its handshake, flush queued messages
    /// and detect disconnection.
    ///
    /// Call regularly, for example once per editor frame. A handshake that does not
    /// complete within 5 seconds of the connection is refused as HandshakeTimeout.
    /// @return Ok while the session runs (Listening or Connected); NotConnected after
    /// the window disconnected; InvalidState when stopped.
    HostedEndpointStatus Pump() noexcept;

    /// @brief Publish a new extent in backing pixels and scale.
    /// @return Ok, NotConnected (recorded for the Welcome), Overflow, InvalidArgument or InvalidState.
    HostedEndpointStatus
    SendResize(foundation::uint32 width, foundation::uint32 height, foundation::float32 scale) noexcept;
    /// @brief Publish a visibility change; Minimized makes the window publish a zero extent.
    /// @return Ok, NotConnected (recorded for the Welcome), Overflow, InvalidArgument or InvalidState.
    HostedEndpointStatus SendVisibility(WindowVisibility visibility) noexcept;
    /// @brief Give the window keyboard focus with the keys currently held.
    ///
    /// The window delivers a FocusEntered reset carrying this baseline without
    /// press edges, as Cocoa and Wayland do. Calling it again while focused replaces
    /// the baseline. Invalid key slots in `baseline` are ignored.
    /// @return Ok, NotConnected (recorded for the Welcome), Overflow or InvalidState.
    HostedEndpointStatus SendFocusEntered(const input::FocusBaseline& baseline) noexcept;
    /// @brief Take keyboard focus away; the window delivers a FocusLost reset. No-op when unfocused.
    /// @return Ok, NotConnected (recorded for the Welcome), Overflow or InvalidState.
    HostedEndpointStatus SendFocusLost() noexcept;
    /// @brief Deliver one physical key transition to the focused window.
    /// @param key A valid physical key, usually from MapCocoaKeyCode() or MapEvdevKeyCode().
    /// @param transition Down or Up.
    /// @param isRepeat True for an operating-system auto-repeat Down.
    /// @return Ok; NotConnected (dropped); InvalidState without focus; InvalidArgument for
    /// an invalid key; Overflow.
    HostedEndpointStatus SendKey(input::Key key, input::KeyTransition transition, bool isRepeat) noexcept;
    /// Whether the connected child opted into relative pointer motion on macOS.
    [[nodiscard]] bool ShouldForwardRelativePointer() const noexcept;

    /// Send one relative motion sample after the user explicitly captured the pointer.
    /// Called on the endpoint thread while the opted-in child has focus.
    /// @return Ok; InvalidArgument for out-of-range motion; InvalidState without an opted-in
    /// focused child or after close; NotConnected if the channel fails while sending;
    /// Overflow if dropped; Unavailable on other targets.
    HostedEndpointStatus SendRelativePointerMotion(const input::RelativePointerMotion& motion) noexcept;

    /// @brief Ask the window to close, as clicking a native close button would.
    ///
    /// The window reports the close from its next HandleEvent(). Later Send calls
    /// return InvalidState.
    /// @return Ok, NotConnected (recorded for the Welcome), Overflow or InvalidState.
    HostedEndpointStatus SendClose() noexcept;

    /// @brief Take the oldest hosted surface message the window sent.
    ///
    /// Pump() receives them: an Images event carries a new generation and owns its
    /// sharing handles (Mach send rights received through the session's Mach
    /// rendezvous on macOS, file descriptors received with `SCM_RIGHTS`); a Present
    /// event names a completed image. Events keep their arrival order. At most eight
    /// are queued; until they are taken, the endpoint stops reading the window, which
    /// then sees its surface calls report Busy. Disconnection discards queued events.
    /// @param outEvent The event; unchanged unless true is returned.
    /// @return true when an event was taken.
    [[nodiscard]] bool TryTakeSurfaceEvent(HostedSurfaceEvent& outEvent) noexcept;

    /// @brief Return a presented image to the window once the consumer's sampling has completed.
    ///
    /// A release is never dropped: when the send queue is full it waits, in order,
    /// and is sent once the queue drains. The window applies it only to the use of the image
    /// that `sequence` names, so a duplicate or late release cannot return a later frame
    /// drawn into the same image.
    /// @param generation Generation of the released image.
    /// @param image Index of the released image in that generation.
    /// @param sequence The sequence number of the Present event that announced this use of the image.
    /// @return Ok; NotConnected; InvalidArgument for a zero generation or sequence or an index
    /// outside the generation; InvalidState when stopped; Overflow when twenty-four
    /// Presented and Release replies are already waiting.
    HostedEndpointStatus
    SendRelease(foundation::uint32 generation, foundation::uint32 image, foundation::uint64 sequence) noexcept;

    /// @brief Tell the window that the consumer's compositor submitted a frame sampling an image.
    ///
    /// Send it at most once for each Present event, after the submission and before the image's
    /// SendRelease(). An image released without it was never shown. Like a release it is never
    /// dropped and keeps its order with releases.
    /// @param generation Generation of the shown image, as the Present event named it.
    /// @param image Index of the shown image in that generation.
    /// @param sequence The Present event's sequence number.
    /// @return Ok; NotConnected; InvalidArgument for a zero generation or sequence or an index
    /// outside the generation; InvalidState when stopped; Overflow when twenty-four
    /// Presented and Release replies are already waiting.
    HostedEndpointStatus
    SendPresented(foundation::uint32 generation, foundation::uint32 image, foundation::uint64 sequence) noexcept;

    /// @brief Ask the window's recorder to start or stop a recording.
    ///
    /// The window answers each request once with a RecordingAcknowledgement event, and a
    /// started recording streams Sample events until its Stop is acknowledged. A window
    /// without a recorder answers a Start with Unsupported. Requests are never dropped
    /// silently: a full send queue refuses one with Overflow.
    /// @param request Start with a recording above every recording started this session,
    /// or Stop of a started recording; Request above every earlier request.
    /// @return Ok; NotConnected; InvalidArgument for zero or non-increasing identities;
    /// InvalidState when stopped, after SendClose() or with MAX_HOSTED_RECORDING_REQUESTS
    /// requests unacknowledged; Overflow.
    HostedEndpointStatus SendRecordingRequest(const HostedRecordingRequest& request) noexcept;

    /// @brief Take the oldest recording message the window sent.
    ///
    /// Pump() receives them, in arrival order and separately from surface events. They are
    /// kept after the window disconnects, so a recording retains what arrived before the
    /// loss, until Stop() or the next Start(). At most 128 are queued: a sample arriving at
    /// a full queue is dropped and counted (GetDroppedRecordingEvents()); it never holds
    /// back the window's frames. The window acknowledges only requests this endpoint sent
    /// and samples only recordings it started; anything else is a protocol violation.
    /// @param outEvent The event; unchanged unless true is returned.
    /// @return true when an event was taken.
    [[nodiscard]] bool TryTakeRecordingEvent(HostedRecordingEvent& outEvent) noexcept;

    /// Recording events dropped at a full queue since Start(); zero when stopped.
    [[nodiscard]] foundation::uint64 GetDroppedRecordingEvents() const noexcept;

    /// @brief Ask the window's capture bridge to query, start or cancel a capture.
    ///
    /// The window answers each request once with a capture report, and a started capture
    /// sends a progress report on each later state change. A window without a capture bridge
    /// answers itself (HostedCaptureResult::Unattached). Requests are never dropped silently:
    /// a full send queue refuses one with Overflow.
    /// @param request A Query; a Capture with an identity above every capture started this
    /// session; or a Cancel of a started capture. Request above every earlier capture request.
    /// @return Ok; NotConnected; InvalidArgument for a request IsValidHostedCaptureRequest()
    /// rejects or non-increasing identities; InvalidState when stopped, after SendClose() or
    /// with MAX_HOSTED_CAPTURE_REQUESTS requests unanswered; Overflow.
    HostedEndpointStatus SendCaptureRequest(const HostedCaptureRequest& request) noexcept;

    /// @brief Take the oldest capture report the window sent.
    ///
    /// Pump() receives them in arrival order, separately from surface and recording events.
    /// They are kept after the window disconnects until Stop() or the next Start(). At most
    /// 16 are queued, four of them kept for answers: a progress report arriving at a full
    /// queue is dropped and counted (GetDroppedCaptureReports()). The window answers only
    /// requests this endpoint sent and reports progress only for captures it started;
    /// anything else is a protocol violation.
    /// @param outReport The report; unchanged unless true is returned.
    /// @return true when a report was taken.
    [[nodiscard]] bool TryTakeCaptureReport(HostedCaptureReport& outReport) noexcept;

    /// Take the oldest queued development update on the pump thread. False preserves outUpdate.
    /// Overflow is reported in Dropped on the next delivery. Stop discards pending updates.
    [[nodiscard]] bool TryTakeDebugText(foundation::logging::DebugUpdate& outUpdate) noexcept;

    /// Capture progress reports dropped at a full queue since Start(); zero when stopped.
    [[nodiscard]] foundation::uint64 GetDroppedCaptureReports() const noexcept;

    /// @brief The operating system's identifier of the admitted window's process.
    ///
    /// Read from the connection's peer credentials at admission (the named-pipe client on
    /// Windows), not from anything the window sends. Kept after a disconnection.
    /// @return The process identifier, or zero before a window is admitted or when stopped.
    [[nodiscard]] foundation::uint64 GetPeerProcessId() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::platform
