#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::sample
{
/// @brief Checkpoint body layout of the scripted game.
///
/// The tick, applied command count, previous held actions and execution are little-endian uint64 values, followed
/// by the encoded behavior state. Acceptance tools read the same layout.
inline constexpr foundation::usize CHECKPOINT_TICK_OFFSET = 0;
inline constexpr foundation::usize CHECKPOINT_APPLIED_OFFSET = 8;
inline constexpr foundation::usize CHECKPOINT_PREVIOUS_ACTIONS_OFFSET = 16;
inline constexpr foundation::usize CHECKPOINT_EXECUTION_OFFSET = 24;
inline constexpr foundation::usize CHECKPOINT_STATE_OFFSET = 32;
/// Largest checkpoint body the game writes.
inline constexpr foundation::usize MAX_CHECKPOINT_BYTES = 256;
} // namespace ludus::sample
