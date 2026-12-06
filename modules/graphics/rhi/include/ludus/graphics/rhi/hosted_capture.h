#pragma once

// Producer side of hosted capture (graphics debugging G4): a game rendering into a hosted
// window captures one frame of its own device when the editor asks, and reports the request
// over the window's capture channel. The editor owns target selection and the request
// directory. The contract is owned by docs/architecture/editor-gui-systems.md, "Hosted capture".

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/platform/hosted_capture.h>
#include <ludus/platform/native_window.h>

namespace ludus::graphics::rhi
{
/// Reports a bridge holds while the window's capture send room is full.
inline constexpr foundation::usize MAX_PENDING_HOSTED_CAPTURE_REPORTS = 8;

static_assert(platform::MAX_HOSTED_CAPTURE_DEADLINE_MILLISECONDS == MAX_GRAPHICS_CAPTURE_DEADLINE_MILLISECONDS,
              "a hosted capture admits the deadlines the RHI admits");
static_assert(platform::HOSTED_CAPTURE_PRODUCER_NAME_BYTES < GRAPHICS_CAPTURE_TARGET_TEXT_BYTES,
              "a producer name fits a capture target name");

/// @brief The RHI capture state a hosted capture report carries.
/// @param state A state IsValidHostedCaptureReport() admitted.
[[nodiscard]] GraphicsCaptureState GetGraphicsCaptureState(platform::HostedCaptureState state) noexcept;
/// @brief The RHI capture error a hosted capture report carries.
/// @param error An error IsValidHostedCaptureReport() admitted.
[[nodiscard]] GraphicsCaptureError GetGraphicsCaptureError(platform::HostedCaptureError error) noexcept;
/// @brief The RHI capture tool a hosted capture report carries.
/// @param tool A tool IsValidHostedCaptureReport() admitted.
[[nodiscard]] GraphicsCaptureTool GetGraphicsCaptureTool(platform::HostedCaptureTool tool) noexcept;

/// @brief Captures a hosted game's own frames for an editor's capture requests.
///
/// The bridge answers the editor's Query, Capture and Cancel requests with the device's
/// graphics capture facility (RequestGraphicsCapture). A Capture writes into the request's
/// directory under the window's capture root (platform::HostedCaptureChannel::GetCaptureRoot()),
/// which the editor created, and names the target as a
/// HostedProducer with this process's identifier and the producer name. After its answer, a
/// capture's state changes are sent as progress reports, the last one terminal. A captured
/// frame's report carries the hosted generation and Present sequence the frame was presented
/// as, so the editor can match the capture with the image it showed.
///
/// The bridge never waits: reports that do not fit the window's capture send room are kept
/// and sent on a later frame. Capturing never changes what the game presents, and the
/// capture covers only this process's device, never the editor's compositor.
///
/// Call order per frame, on the thread that pumps the window and owns the device: pump the
/// window, BeginFrame(device) between frames, the game's rhi::BeginFrame ... rhi::EndFrame,
/// then EndFrame(). Not synchronized. Without a capture adapter, or when the tool needs a
/// restart, every Capture is answered with the RHI's reason and rendering is unaffected.
class HostedGraphicsCapture final
{
public:
    /// Construct a detached bridge. Does not allocate.
    HostedGraphicsCapture() noexcept = default;
    /// Cancel an active capture and detach from the window.
    ~HostedGraphicsCapture() noexcept;
    /// Not copyable: one bridge answers one window's requests.
    HostedGraphicsCapture(const HostedGraphicsCapture&) = delete;
    /// Not copyable: one bridge answers one window's requests.
    HostedGraphicsCapture& operator=(const HostedGraphicsCapture&) = delete;
    /// Not movable: the window's channel is borrowed for the bridge's lifetime.
    HostedGraphicsCapture(HostedGraphicsCapture&&) = delete;
    /// Not movable: the window's channel is borrowed for the bridge's lifetime.
    HostedGraphicsCapture& operator=(HostedGraphicsCapture&&) = delete;

    /// @brief Answer capture requests for a hosted window.
    /// @param window The window's native information; its HostedCaptureOrNull is borrowed until
    /// Detach() or destruction, so the window must outlive the bridge's attachment.
    /// @param producerName UTF-8 name reported with every answer and recorded as the capture
    /// target's name, at most platform::HOSTED_CAPTURE_PRODUCER_NAME_BYTES bytes without zero
    /// bytes; may be empty.
    /// @return false, leaving the bridge detached, for a window that is not hosted, an invalid
    /// name, or a bridge that is already attached. A window without a capture root still
    /// attaches: every Query and Capture then reports InvalidDestination, so the editor names
    /// the relaunch that provides one.
    [[nodiscard]] bool Attach(const platform::NativeWindowInfo& window,
                              foundation::BorrowedView<const char> producerName) noexcept;
    /// @brief Cancel an active capture and stop answering requests; the window answers later
    /// requests itself. Safe when detached.
    void Detach() noexcept;
    /// @brief Name the World the game renders, recorded as the capture target's World.
    ///
    /// Use the identity the editor records for its own captures, the World's project-relative
    /// path, so a capture of the game and one of the editor viewport name the same World.
    /// Applies to captures armed after the call; one already armed keeps the World it was
    /// armed with. Kept across Attach() and Detach(). Does not allocate.
    /// @param world UTF-8 text shorter than GRAPHICS_CAPTURE_TARGET_TEXT_BYTES, without zero
    /// bytes or control characters; empty records no World.
    /// @return false, keeping the previous World, for text the manifest cannot record.
    [[nodiscard]] bool SetWorld(foundation::BorrowedView<const char> world) noexcept;
    /// @brief Answer requests, arm a requested capture and send pending reports.
    ///
    /// Call between frames, after pumping the window and before the game's BeginFrame, so a
    /// capture is armed outside an open frame. Nonblocking. Does nothing while detached.
    /// @param device The device that renders into the attached window.
    void BeginFrame(DeviceHandle device) noexcept;
    /// @brief Report the active capture's progress after the game's EndFrame.
    void EndFrame() noexcept;
    /// True while a capture this bridge armed has not reached a terminal state.
    [[nodiscard]] bool IsCapturing() const noexcept;

private:
    void answer(const platform::HostedCaptureRequest& request, const platform::HostedCaptureReport& report) noexcept;
    void queue(const platform::HostedCaptureReport& report) noexcept;
    void flush() noexcept;
    void query(DeviceHandle device, const platform::HostedCaptureRequest& request) noexcept;
    void capture(DeviceHandle device, const platform::HostedCaptureRequest& request) noexcept;
    void cancel(const platform::HostedCaptureRequest& request) noexcept;
    void poll() noexcept;
    [[nodiscard]] platform::HostedCaptureReport makeReport(const GraphicsCaptureReport& report) const noexcept;

    platform::HostedCaptureChannel* mChannelOrNull = nullptr;
    platform::HostedCaptureProducerName mProducerName{};
    /// Terminated World identity recorded with each capture; empty when the game named none.
    foundation::StaticArray<char, GRAPHICS_CAPTURE_TARGET_TEXT_BYTES> mWorld{};
    /// The editor's identity of the active capture; zero without one.
    foundation::uint64 mCapture = 0;
    GraphicsCaptureIdentity mIdentity;
    /// State of the active capture in the last report queued for it.
    GraphicsCaptureState mReportedState = GraphicsCaptureState::Idle;
    foundation::StaticArray<platform::HostedCaptureReport, MAX_PENDING_HOSTED_CAPTURE_REPORTS> mPending{};
    foundation::usize mPendingCount = 0;
};
} // namespace ludus::graphics::rhi
