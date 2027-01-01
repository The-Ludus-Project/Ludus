#pragma once

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/input/touch.h>

#include <game-activity/GameActivityEvents.h>

// GameActivity motion events as the shared touch contract (docs/architecture/touch-input.md). Used by the GameActivity
// hosts (apps/mobile, apps/device_player) on android_main's thread.
namespace ludus::mobile
{
/// One pointer of a motion event.
struct MotionPointer final
{
    input::TouchRecord Record;    ///< Its surface-local pixel position; SurfaceGeneration is the host's to set.
    foundation::uint32 Index = 0; ///< Position in the event, for diagnostics only. Android reuses it.
    foundation::int32 Tool = 0;   ///< AMOTION_EVENT_TOOL_TYPE_*.
    bool IsTouch = false;         ///< False for a mouse or unknown tool, whose record is not a contact.
};

struct MotionBatch final
{
    foundation::StaticArray<MotionPointer, GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT> Pointers{};
    foundation::usize Count = 0;
};

enum class MotionResult : foundation::uint8
{
    Pointers,     ///< The batch holds the event's changed pointers. It can be empty.
    AllCancelled, ///< The system cancelled every contact without naming one.
    Oversized,    ///< The event names more pointers than GameActivity stores; drop the gesture.
};

/// Translate the pointers that an event changed.
[[nodiscard]] MotionResult TranslateMotion(const GameActivityMotionEvent& event, MotionBatch& outBatch) noexcept;
} // namespace ludus::mobile
