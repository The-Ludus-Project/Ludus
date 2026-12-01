// Surface materials of a RigidWorld and their mixing: geometric-mean friction, maximum restitution and named pair
// overrides. Both tables are reserved at initialization and kept sorted by identifier, so a lookup is a binary
// search with no allocation and no dependence on insertion order.

#include "internal/rigid_world_solver.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;

/// Index of the first entry whose key is not less than `key`, among the first `count` entries.
template <typename Entry, typename IsLess>
usize FindLowerBound(const foundation::Array<Entry>& entries, usize count, IsLess isLess) noexcept
{
    usize low = 0;
    usize high = count;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        if (isLess(entries[middle]) == true)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return low;
}

/// Insert `entry` before the first of the `inoutCount` sorted entries that `isLess` rejects, shifting the later
/// entries up by one and counting it. @pre inoutCount < inoutEntries.GetSize().
template <typename Entry, typename IsLess>
void InsertSorted(foundation::Array<Entry>& inoutEntries, usize& inoutCount, const Entry& entry, IsLess isLess) noexcept
{
    const usize position = FindLowerBound(inoutEntries, inoutCount, isLess);
    for (usize index = inoutCount; index > position; --index)
    {
        inoutEntries[index] = inoutEntries[index - 1];
    }
    inoutEntries[position] = entry;
    ++inoutCount;
}
} // namespace

Status internal::ValidateSurfaceMaterial(const SurfaceMaterial& surface) noexcept
{
    if (math::IsFinite(surface.Friction) == false || math::IsFinite(surface.Restitution) == false)
    {
        return Status::NonFiniteInput;
    }
    if (surface.Friction < 0.0 || surface.Friction > MAX_FRICTION_COEFFICIENT || surface.Restitution < 0.0 ||
        surface.Restitution > MAX_RESTITUTION_COEFFICIENT)
    {
        return Status::OutOfRange;
    }
    return Status::Success;
}

Status RigidWorld::TrySetSurfaceMaterial(uint32 material, const SurfaceMaterial& surface) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    const Status validation = internal::ValidateSurfaceMaterial(surface);
    if (validation != Status::Success)
    {
        return validation;
    }
    const auto isBefore = [material](const MaterialEntry& entry) { return entry.Material < material; };
    const usize position = FindLowerBound(mMaterials, mMaterialCount, isBefore);
    if (position < mMaterialCount && mMaterials[position].Material == material)
    {
        mMaterials[position].Surface = surface;
    }
    else
    {
        if (mMaterialCount == mSettings.MaxSurfaceMaterials)
        {
            return Status::CapacityExceeded;
        }
        InsertSorted(mMaterials, mMaterialCount, MaterialEntry{ .Material = material, .Surface = surface }, isBefore);
    }
    ++mEpoch;
    return Status::Success;
}

Status RigidWorld::TrySetMaterialPairOverride(uint32 firstMaterial,
                                              uint32 secondMaterial,
                                              const SurfaceMaterial& mixed) noexcept
{
    const Status phase = checkMutable();
    if (phase != Status::Success)
    {
        return phase;
    }
    const Status validation = internal::ValidateSurfaceMaterial(mixed);
    if (validation != Status::Success)
    {
        return validation;
    }
    const uint32 lower = math::Min(firstMaterial, secondMaterial);
    const uint32 higher = math::Max(firstMaterial, secondMaterial);
    const auto isBefore = [lower, higher](const MaterialPairEntry& entry) {
        return entry.Lower < lower || (entry.Lower == lower && entry.Higher < higher);
    };
    const usize position = FindLowerBound(mMaterialPairs, mMaterialPairCount, isBefore);
    if (position < mMaterialPairCount && mMaterialPairs[position].Lower == lower &&
        mMaterialPairs[position].Higher == higher)
    {
        mMaterialPairs[position].Mixed = mixed;
    }
    else
    {
        if (mMaterialPairCount == mSettings.MaxMaterialPairOverrides)
        {
            return Status::CapacityExceeded;
        }
        InsertSorted(mMaterialPairs,
                     mMaterialPairCount,
                     MaterialPairEntry{ .Lower = lower, .Higher = higher, .Mixed = mixed },
                     isBefore);
    }
    ++mEpoch;
    return Status::Success;
}

Status
RigidWorld::TryGetMixedMaterial(uint32 firstMaterial, uint32 secondMaterial, SurfaceMaterial& outMixed) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    outMixed = RigidWorldSolver::ResolveMaterial(*this, firstMaterial, secondMaterial);
    return Status::Success;
}

SurfaceMaterial
RigidWorldSolver::ResolveMaterial(const RigidWorld& world, uint32 firstMaterial, uint32 secondMaterial) noexcept
{
    const uint32 lower = math::Min(firstMaterial, secondMaterial);
    const uint32 higher = math::Max(firstMaterial, secondMaterial);
    const usize pair = FindLowerBound(world.mMaterialPairs,
                                      world.mMaterialPairCount,
                                      [lower, higher](const RigidWorld::MaterialPairEntry& entry) {
                                          return entry.Lower < lower || (entry.Lower == lower && entry.Higher < higher);
                                      });
    if (pair < world.mMaterialPairCount && world.mMaterialPairs[pair].Lower == lower &&
        world.mMaterialPairs[pair].Higher == higher)
    {
        return world.mMaterialPairs[pair].Mixed;
    }
    const auto findSurface = [&world](uint32 material) {
        const usize position =
            FindLowerBound(world.mMaterials, world.mMaterialCount, [material](const RigidWorld::MaterialEntry& entry) {
                return entry.Material < material;
            });
        return position < world.mMaterialCount && world.mMaterials[position].Material == material
                   ? world.mMaterials[position].Surface
                   : world.mSettings.Solver.DefaultMaterial;
    };
    const SurfaceMaterial first = findSurface(firstMaterial);
    const SurfaceMaterial second = findSurface(secondMaterial);
    // Geometric-mean friction keeps an authored zero-friction surface slippery against anything.
    return
    {
        .Friction = math::Sqrt(first.Friction * second.Friction),
        .Restitution = math::Max(first.Restitution, second.Restitution),
    };
}
} // namespace ludus::physics::rigid
