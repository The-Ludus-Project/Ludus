#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::sample
{
/// Checkpoint schema the game writes. Schema 1 had one door; the game still restores it.
inline constexpr foundation::uint32 CHECKPOINT_SCHEMA_VERSION = 2;
/// Checkpoint schema of the single-door game.
inline constexpr foundation::uint32 SINGLE_DOOR_CHECKPOINT_SCHEMA_VERSION = 1;
/// Door instances in the sample world.
inline constexpr foundation::usize DOOR_COUNT = 2;

/// @brief Checkpoint body layout of the scripted game, schema 2.
///
/// The tick, the first door's applied command count, previous held actions, execution, the second door's applied
/// command count, the last invocation's door request (operation and CommandStatus, both 0 when it made none) and
/// the first door's encoded state size are little-endian uint64 values. The two doors' encoded behavior states
/// follow, first door first. Acceptance tools read the same layout.
inline constexpr foundation::usize CHECKPOINT_TICK_OFFSET = 0;
inline constexpr foundation::usize CHECKPOINT_APPLIED_OFFSET = 8;
inline constexpr foundation::usize CHECKPOINT_PREVIOUS_ACTIONS_OFFSET = 16;
inline constexpr foundation::usize CHECKPOINT_EXECUTION_OFFSET = 24;
inline constexpr foundation::usize CHECKPOINT_SECOND_APPLIED_OFFSET = 32;
inline constexpr foundation::usize CHECKPOINT_REQUEST_OPERATION_OFFSET = 40;
inline constexpr foundation::usize CHECKPOINT_REQUEST_STATUS_OFFSET = 48;
inline constexpr foundation::usize CHECKPOINT_FIRST_STATE_BYTES_OFFSET = 56;
inline constexpr foundation::usize CHECKPOINT_STATE_OFFSET = 64;
/// Where schema 1 placed its only door's encoded state; the fields before it match schema 2.
inline constexpr foundation::usize SINGLE_DOOR_CHECKPOINT_STATE_OFFSET = 32;
/// Largest encoded state of one door.
inline constexpr foundation::usize MAX_DOOR_STATE_BYTES = 256;
/// Largest checkpoint body the game writes.
inline constexpr foundation::usize MAX_CHECKPOINT_BYTES = CHECKPOINT_STATE_OFFSET + DOOR_COUNT * MAX_DOOR_STATE_BYTES;
} // namespace ludus::sample
