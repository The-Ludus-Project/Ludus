#pragma once
#include <ludus/foundation/base/types.h>

// Preserve the status declaration for existing entity_id.h callers.
#include <ludus/gameplay/world/status.h>
namespace ludus::gameplay::world
{
struct EntityId final
{
    foundation::uint64 World = 0;
    foundation::uint32 Slot = 0;
    foundation::uint32 Generation = 0;
    [[nodiscard]] constexpr bool operator==(const EntityId&) const noexcept = default;
};
} // namespace ludus::gameplay::world
