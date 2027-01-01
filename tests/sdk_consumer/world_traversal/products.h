#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/playable_world/world_traversal.h>

namespace ludus::gameplay::world::testing
{
using namespace foundation;
inline constexpr uint32 EDGE = 8;
inline constexpr uint32 PAGE_COUNT = 4;
inline constexpr uint64 DOMAIN = 17;
inline constexpr usize PAYLOAD_LIMIT = 65536;
inline constexpr TraversalBudget LIMITS{2, 3, 1, PAYLOAD_LIMIT, EDGE};

struct Products final
{
    Array<uint8> Manifest;
    content::terrain::TerrainCookedRevision Field;
    StaticArray<Array<uint8>, PAGE_COUNT> Plants;
    Array<uint8> Stale;
    Array<uint8> Floating;
    TraversalBinding Binding;
    TraversalSource Source;
    resources::Manager Manager;
    bool IsReady = false;
    resources::Status LoadResult = resources::Status::Ok; ///< Outcome of the bridge load once ready.

    ~Products() noexcept;
    bool TryCook() noexcept;
    [[nodiscard]] bool HasLeases(uint32 count) const noexcept;
};
} // namespace ludus::gameplay::world::testing
