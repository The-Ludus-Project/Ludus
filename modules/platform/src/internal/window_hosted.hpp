#pragma once

// Hosted window backend (macOS, Linux and Windows). WindowManager selects it when
// HOSTED_WINDOW_ENVIRONMENT_VARIABLE is present. OpenWindow() is the
// connection-independent half, so tests can drive it over a socketpair.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/platform/base/window.h>
#include <ludus/platform/hosted_recording.h>
#include <ludus/platform/hosted_surface.h>
#include <ludus/platform/hosted_window.h>

#include "hosted_protocol.hpp"
#include "hosted_socket.hpp"

namespace ludus::platform::hosted
{
/// Time CreateWindow() waits for the endpoint's Welcome or refusal. The editor admits the window on its GUI thread,
/// which can stall for seconds while it opens a large World, so this is generous: an endpoint that stops or exits
/// closes the connection, which ends the wait at once.
inline constexpr uint32 WELCOME_TIMEOUT_MILLISECONDS = 60'000;
/// Bytes buffered from the channel between HandleEvent() calls.
inline constexpr usize RECEIVE_BUFFER_BYTES = 4096;
static_assert(RECEIVE_BUFFER_BYTES >= MAX_FRAME_BYTES);
/// Bytes queued while the endpoint does not drain its socket.
inline constexpr usize SEND_BUFFER_BYTES = static_cast<usize>(8) * 1024;
/// Send room recording messages never take: the version-3 send queue for Images and
/// Present, so a recording cannot make a frame's Present report Busy sooner.
inline constexpr usize SURFACE_SEND_RESERVE_BYTES = 1024;
static_assert(SURFACE_SEND_RESERVE_BYTES >= 2 * MAX_SURFACE_MESSAGE_BYTES &&
              SEND_BUFFER_BYTES >= SURFACE_SEND_RESERVE_BYTES + (2 * MAX_MESSAGE_BYTES));
/// Releases received but not yet taken by the surface producer: every image of four generations.
inline constexpr usize MAX_QUEUED_RELEASES = 4 * HOSTED_SURFACE_IMAGE_COUNT;

/// True when HOSTED_WINDOW_ENVIRONMENT_VARIABLE is present in the environment.
[[nodiscard]] bool IsRequested() noexcept;

/// Validate the channel address; the hosted backend needs no other initialization.
[[nodiscard]] bool Initialize() noexcept;

/// @brief Connect to the address in the environment and open a hosted window.
///
/// Fails (null) on a malformed address, a connection failure, a peer under another
/// user id, a refusal or a missing Welcome within WELCOME_TIMEOUT_MILLISECONDS.
[[nodiscard]] foundation::UniquePtr<Window> CreateWindow(const Window::CreateInfo& info) noexcept;

/// Send the Hello for `token` on a freshly connected socket.
[[nodiscard]] bool
TrySendHello(NativeStream descriptor, const Token& token, bool shouldReceiveRelativePointer = false) noexcept;

/// @brief Wait for the Welcome on a connection whose Hello was sent, then build the window.
///
/// The window implements HostedSurfaceChannel for RHI and HostedRecordingChannel for a
/// recorder, and publishes both in its NativeWindowInfo; `token` authenticates its Mach
/// rendezvous messages.
///
/// Takes ownership of `connection` whatever the outcome. The caller configured it
/// with TryConfigureSocket() before sending the Hello, so HandleEvent() never blocks;
/// it is not reconfigured here because macOS rejects socket options once a refusing
/// endpoint has closed its side. The window publishes the
/// Welcome's extent, scale and visibility; bytes that followed the Welcome are
/// processed by its first HandleEvent().
/// @param outRefusal The endpoint's reason when it refused; unchanged otherwise.
/// @return The window, or null on refusal, channel loss, a protocol violation or timeout.
[[nodiscard]] foundation::UniquePtr<Window> OpenWindow(SocketDescriptor&& connection,
                                                       const Token& token,
                                                       const Window::CreateInfo& info,
                                                       uint32 timeoutMilliseconds,
                                                       HostedRefusal& outRefusal) noexcept;
} // namespace ludus::platform::hosted
