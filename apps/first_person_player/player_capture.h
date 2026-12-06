#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/platform/hosted_capture.h>

#include <string_view>

// Frame captures of the first-person player (graphics debugging G4). In the editor's viewport the
// player answers the editor's capture requests through rhi::HostedGraphicsCapture. In a standalone
// launch, with `--capture-next-frame <directory>` after its own arguments, the player captures the
// frame after its first playable one and exits, as capture-aware SDK applications do. The contract
// is in docs/architecture/graphics-debugging.md, "Export and verify a detached capture", and the
// editor's use of it in "Delivered G4 editor capture controls".

namespace ludus::first_person
{
/// Command-line option that requests one standalone capture.
inline constexpr std::string_view CAPTURE_NEXT_FRAME_OPTION = "--capture-next-frame";
/// Longest capture directory the player accepts, in bytes.
inline constexpr foundation::usize MAX_CAPTURE_DIRECTORY_BYTES = 1024;
/// Time the capture has to find a frame and finish its native trace, in milliseconds.
inline constexpr foundation::uint64 CAPTURE_DEADLINE_MILLISECONDS = 60'000;
/// Name the player's captures give their producer, in the viewport and in its own window.
inline constexpr std::string_view PLAYER_PRODUCER_NAME = "First-person player";
static_assert(PLAYER_PRODUCER_NAME.size() < graphics::rhi::GRAPHICS_CAPTURE_TARGET_TEXT_BYTES);
static_assert(PLAYER_PRODUCER_NAME.size() <= platform::HOSTED_CAPTURE_PRODUCER_NAME_BYTES);

/// Where a standalone capture stands after a frame.
enum class PlayerCaptureProgress : foundation::uint8
{
    /// No capture was requested; the player plays on.
    None,
    /// The capture is armed or in progress.
    Pending,
    /// The capture completed and its manifest is published; the player exits successfully.
    Complete,
    /// The capture failed or was refused; the reason is logged and the player exits with an error.
    Failed,
};

/// @brief One standalone capture of the player's own device.
///
/// Armed between frames once the World first presents, so the capture covers a playable frame,
/// and polled after each later frame. Names the target Standalone with this process's identifier.
/// Owner thread only.
class PlayerCapture final
{
public:
    /// @brief Request a capture into `directory`, an existing directory the caller created.
    /// @return false for an empty or overlong directory; nothing is requested then.
    [[nodiscard]] bool Configure(std::string_view directory) noexcept;
    /// True when a capture was requested.
    [[nodiscard]] bool IsRequested() const noexcept;
    /// @brief Arm the capture after the first presented frame, then follow it.
    ///
    /// Call between frames, after each presented frame. Logs the outcome once it is terminal.
    /// @param device The device that renders the World.
    /// @param world The World's project-relative path, recorded in the manifest; empty when unknown.
    [[nodiscard]] PlayerCaptureProgress Advance(graphics::rhi::DeviceHandle device, std::string_view world) noexcept;

private:
    foundation::StaticString<MAX_CAPTURE_DIRECTORY_BYTES> mDirectory;
    bool mIsRequested = false;
    bool mIsArmed = false;
    graphics::rhi::GraphicsCaptureIdentity mIdentity;
};
} // namespace ludus::first_person
