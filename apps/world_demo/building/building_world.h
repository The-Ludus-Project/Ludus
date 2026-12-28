#pragma once

#include <ludus/content/procedural/architecture/building_plan.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/gameplay/world/component_pool.hpp>
#include <ludus/gameplay/world/entity_registry.h>

namespace ludus::world_demo::building
{
using namespace content::procedural;
namespace world = gameplay::world;

inline constexpr usize MAX_INSTANCES = MAX_BUILDING_CELLS + static_cast<usize>(MAX_BUILDING_AXIS) * 2;
inline constexpr usize MAX_PRODUCT_BYTES = usize{64} * 1024;
inline constexpr GenerationCacheLimits CACHE_LIMITS{64, MAX_PRODUCT_BYTES};

struct Placement final
{
    // Span zero is a floor. Facade IDs are nonzero.
    FacadeSlot Shape;
    uint16 Room = 0;
    uint16 East = 0;
    uint16 South = 0;
    bool operator==(const Placement&) const noexcept = default;
};

struct BuildingWorld final
{
    world::EntityRegistry Registry;
    world::ComponentPool<Placement> Placements;
    RouteAction Action;
    PlanPoint Player;
    bool IsOpen = false;
    bool WasPressed = false;

    [[nodiscard]] const Placement* FindFloor(PlanPoint point) const noexcept;
    [[nodiscard]] bool TryMove(PlanPoint destination) noexcept;
    void Interact(bool isPressed) noexcept;
    [[nodiscard]] bool TryLoad(foundation::BorrowedView<const uint8> bytes) noexcept;
};

struct Budget final
{
    usize PeakPlacements = 2 * MAX_INSTANCES;
    usize PeakCookedBytes = 2 * MAX_PRODUCT_BYTES;
};

/// One pending revision. Changing the input requires staging again.
class BuildingSession final
{
public:
    [[nodiscard]] GenerationStatus Stage(const BuildingInput& input, Budget budget = {}) noexcept;
    [[nodiscard]] GenerationStatus Publish(uint64 revision) noexcept;
    void Discard() noexcept;
    [[nodiscard]] LUDUS_INLINE const BuildingWorld& GetActive() const noexcept
    {
        return mActive;
    }
    [[nodiscard]] LUDUS_INLINE const BuildingPlan& GetPreview() const noexcept
    {
        return mPreview;
    }
    [[nodiscard]] LUDUS_INLINE uint64 GetRevision() const noexcept
    {
        return mRevision;
    }
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const uint8> GetProduct() const noexcept
    {
        return mAccepted.GetBytes();
    }

private:
    MemoryGenerationCacheStore mCache{CACHE_LIMITS};
    BuildingPlan mPreview;
    BuildingWorld mActive;
    GenerationByteWriter mAccepted;
    GenerationByteWriter mCandidate;
    uint64 mRevision = 0;
};
} // namespace ludus::world_demo::building
