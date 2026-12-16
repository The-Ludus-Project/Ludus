#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::sample
{
/// HeldActions bit that GameHost maps to Space, the sample's interact action.
inline constexpr foundation::uint32 INTERACT_ACTION = 4;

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
} // namespace ludus::sample
