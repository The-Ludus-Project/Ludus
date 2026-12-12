#pragma once

// Logical resource keys of a decoded playable World. A provider names prepared content by these keys
// in hosted RenderFrame snapshots and GameHost resolves them against the same decoded snapshot
// (docs/decisions/0028-hosted-world-presentation.md, "Snapshot interface and ownership").

#include <ludus/foundation/base/types.h>

namespace ludus::first_person
{
/// Logical key of the prepared scene: its environment, sky and cooked lighting.
inline constexpr foundation::uint64 PLAYABLE_SCENE_RESOURCE_KEY = 1;

/// Logical key of entry `index` in the decoded scene's mesh or material table.
/// Keys start at one so that zero never names a resource.
/// @param index Zero-based table index.
/// @return The index plus one.
[[nodiscard]] constexpr foundation::uint64 GetPlayableResourceKey(foundation::usize index) noexcept
{
    return static_cast<foundation::uint64>(index) + 1;
}

/// Table index named by a logical mesh or material key.
/// @param key A key from GetPlayableResourceKey.
/// @param count Number of entries in the table the key addresses.
/// @param outIndex Receives the zero-based index; unchanged on failure.
/// @return False for zero or a key beyond the table.
[[nodiscard]] constexpr bool
TryGetPlayableResourceIndex(foundation::uint64 key, foundation::usize count, foundation::usize& outIndex) noexcept
{
    if (key == 0 || key > static_cast<foundation::uint64>(count))
    {
        return false;
    }
    outIndex = static_cast<foundation::usize>(key - 1);
    return true;
}
} // namespace ludus::first_person
