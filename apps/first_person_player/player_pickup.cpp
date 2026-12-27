#include "player_pickup.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_PICKUP, "WorldPickup");
}

void PickupBinding::SetExcluded(bool isExcluded, PlayerScene& inoutScene) const noexcept
{
    for (usize index : Objects)
    {
        inoutScene.Items[index].IsIntentionallyExcluded = isExcluded;
    }
}

void PickupBinding::Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept
{
    if (hasAcceptedScene == false)
    {
        SetExcluded(false, inoutScene);
        LUDUS_LOG_WARN(LOG_PICKUP,
                       "Raster rejected pickup {} / {}. Check GPU resources and press E to retry.",
                       Grant.World,
                       Grant.Entity);
        return;
    }
    IsCollected = true;
    Grant.IsRetained = Grant.ShouldRetain;
    LUDUS_LOG_INFO(LOG_PICKUP, "Collected pickup {} / {}.", Grant.World, Grant.Entity);
}

bool PlayerPickups::Open(BorrowedView<WorldPickup> grants,
                         const PlayableSnapshot& snapshot,
                         PlayerScene& inoutScene,
                         WorldPickup* flashlightOrNull) noexcept
{
    if (grants.IsEmpty() == true && flashlightOrNull == nullptr)
    {
        mBindings.Clear();
        return true;
    }
    const parsing::JsonValue root = snapshot.Manifest.Root();
    const parsing::JsonValue objects = root.Get("objects");
    std::string_view world;
    if (root.Get("world").String(world) == false || objects.Count() > inoutScene.Items.GetSize())
    {
        return false;
    }
    Array<PickupBinding> bindings;
    const usize count = grants.GetSize() + (flashlightOrNull == nullptr ? 0 : 1);
    for (usize i = 0; i < count; ++i)
    {
        WorldPickup& grant = i < grants.GetSize() ? grants[i] : *flashlightOrNull;
        if (flashlightOrNull != nullptr && &grant != flashlightOrNull && grant.World == world &&
            grant.Entity == flashlightOrNull->Entity)
        {
            LUDUS_LOG_ERROR(LOG_PICKUP,
                            "pickups[{}] / {}: remove this route pickup. Flashlight already owns it.",
                            i,
                            grant.Entity);
            return false;
        }
        if (grant.World != world)
        {
            continue;
        }
        PickupBinding binding{ .Grant = grant, .Objects = {}, .IsCollected = grant.IsRetained };
        for (usize index = 0; index < objects.Count(); ++index)
        {
            const parsing::JsonValue object = objects.At(index);
            std::string_view entity;
            if (object.Get("entity").String(entity) == false || entity != grant.Entity)
            {
                continue;
            }
            bool isCollider = false;
            if (object.Get("staticCollider").Boolean(isCollider) == false || isCollider == true)
            {
                LUDUS_LOG_ERROR(LOG_PICKUP,
                                "pickups[{}] / {} / {}: disable Static Collider on the prop and prepare "
                                "the World again.",
                                i,
                                world,
                                grant.Entity);
                return false;
            }
            if (binding.Objects.TryAdd(index) == false)
            {
                return false;
            }
        }
        if (binding.Objects.IsEmpty() == true)
        {
            LUDUS_LOG_ERROR(LOG_PICKUP,
                            "pickups[{}] / {} / {}: no prepared prop. Choose an entity with visible "
                            "geometry and prepare the World again, or fix the route and relaunch.",
                            i,
                            world,
                            grant.Entity);
            return false;
        }
        if (bindings.TryAdd(Move(binding)) == false)
        {
            return false;
        }
    }
    for (const PickupBinding& binding : bindings)
    {
        if (binding.IsCollected == true)
        {
            binding.SetExcluded(true, inoutScene);
        }
    }
    mBindings = Move(bindings);
    return true;
}

PickupBinding* PlayerPickups::FindReachableOrNull(math::Vector3d eyeWorld,
                                                  const gameplay::traversal::WalkingController& walk) noexcept
{
    PickupBinding* nearestOrNull = nullptr;
    float64 nearestSquared = 0;
    for (PickupBinding& binding : mBindings)
    {
        const WorldPickup& grant = binding.Grant;
        const float64 distanceSquared = math::LengthSquared(grant.CentreWorld - eyeWorld);
        if (binding.IsCollected == false && distanceSquared <= grant.ReachMetres * grant.ReachMetres &&
            (nearestOrNull == nullptr || distanceSquared < nearestSquared))
        {
            nearestOrNull = &binding;
            nearestSquared = distanceSquared;
        }
    }
    return nearestOrNull != nullptr && walk.HasLineOfSight(nearestOrNull->Grant.CentreWorld) == true ? nearestOrNull
                                                                                                     : nullptr;
}
} // namespace ludus::first_person
