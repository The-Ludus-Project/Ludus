#pragma once

#include "character_motion.h"
#include "character_scene.h"

#include <string_view>

namespace ludus::character_demo
{
/// Options shared by the window and the capture.
struct RunOptions final
{
    /// Existing directory for captured images, or empty to open a window.
    std::string_view CaptureDirectory;
    /// Time the fixed A5 pose against CPU-baked geometry or computed vertices.
    bool ShouldProfileSkinning = false;
    bool ShouldComputeSkinning = false;
    bool HasFormation = false;
    /// Replay CHARACTER_SCRIPT in the window instead of reading the keyboard.
    bool IsScripted = false;
    /// Presented window frames before a clean exit; zero runs until the window closes.
    uint64 FrameLimit = 0;
};
/// Play in a window: one TickDriver, sixty simulation ticks per second and the last Ready view every frame.
/// @return Process exit code.
[[nodiscard]] int RunWindow(CharacterMotion& inoutMotion, const RunOptions& options) noexcept;
/// Replay CHARACTER_SCRIPT without a window and write the lit and motion images of its named moments.
/// @return Process exit code; one when a tick, a draw or a file fails, 77 without a capable adapter.
[[nodiscard]] int RunCapture(CharacterMotion& inoutMotion, const RunOptions& options) noexcept;
} // namespace ludus::character_demo
