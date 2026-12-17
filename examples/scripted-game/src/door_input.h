#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::sample
{
/// HeldActions bit that GameHost maps to Space, the sample's interact action.
inline constexpr foundation::uint32 INTERACT_ACTION = 4;
/// HeldActions bit that GameHost maps to D and Right. Held at the interact edge, it selects the second door.
inline constexpr foundation::uint32 SECOND_DOOR_ACTION = 2;
/// HeldActions bit that GameHost maps to A and Left. Held at the interact edge, it locks the selected door for
/// that interaction: the game withholds the door capability, so the rule's door request is rejected.
inline constexpr foundation::uint32 LOCK_ACTION = 1;

/// @brief Whether one Update's held actions start a fresh door interaction.
///
/// A fresh interaction is a rising edge of the interact action between consecutive Update calls. Holding the
/// action produces no further interactions; GameHost reports a key held across focus changes as released until
/// it is released and pressed again.
/// @param heldActions HeldActions of the current Update.
/// @param previousActions HeldActions of the previous Update, or 0 before the first.
[[nodiscard]] constexpr bool IsFreshInteraction(foundation::uint32 heldActions,
                                                foundation::uint32 previousActions) noexcept
{
    return (heldActions & INTERACT_ACTION) != 0 && (previousActions & INTERACT_ACTION) == 0;
}

/// @brief Door index a fresh interaction targets: 1 when SECOND_DOOR_ACTION is held, otherwise 0.
[[nodiscard]] constexpr foundation::usize GetInteractionDoor(foundation::uint32 heldActions) noexcept
{
    return (heldActions & SECOND_DOOR_ACTION) != 0 ? 1 : 0;
}

/// @brief Whether a fresh interaction finds its door locked.
[[nodiscard]] constexpr bool IsDoorLocked(foundation::uint32 heldActions) noexcept
{
    return (heldActions & LOCK_ACTION) != 0;
}
} // namespace ludus::sample
