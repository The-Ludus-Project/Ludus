#include <ludus/content/voxel/voxel_raycast.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/voxel_detail.h"

#include <bit>

namespace ludus::content::voxel
{
namespace
{
using detail::AXIS_COUNT;
using foundation::int64;
using Triple = foundation::StaticArray<float64, AXIS_COUNT>;
using CellTriple = foundation::StaticArray<int64, AXIS_COUNT>;

/// Faces entered when moving toward +axis (the cell's negative face) and toward -axis (its positive face).
constexpr foundation::StaticArray<VoxelFace, AXIS_COUNT> ENTERED_MOVING_POSITIVE = {
    {VoxelFace::NegativeX, VoxelFace::NegativeY, VoxelFace::NegativeZ}};
constexpr foundation::StaticArray<VoxelFace, AXIS_COUNT> ENTERED_MOVING_NEGATIVE = {
    {VoxelFace::PositiveX, VoxelFace::PositiveY, VoxelFace::PositiveZ}};

/// IEEE binary64 positive infinity.
constexpr foundation::uint64 POSITIVE_INFINITY_BITS = 0x7ff0000000000000ULL;
/// Infinite distance; also the boundary distance along an axis the ray does not move on.
constexpr float64 INFINITE_DISTANCE = std::bit_cast<float64>(POSITIVE_INFINITY_BITS);

/// Cell containing a coordinate for a ray moving with `direction` along its axis: a coordinate on
/// a boundary belongs to the cell the ray moves into, or to the positive side when it does not move.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a ray's coordinate and direction on one axis.
[[nodiscard]] int64 GetCellCoordinate(float64 coordinate, float64 direction) noexcept
{
    if (direction < 0.0)
    {
        return static_cast<int64>(-foundation::math::Floor(-coordinate)) - 1;
    }
    return static_cast<int64>(foundation::math::Floor(coordinate));
}

/// Ray parameter at which the ray leaves cell `cell` along one axis.
[[nodiscard]] float64 GetExitDistance(int64 cell, float64 origin, float64 direction) noexcept
{
    if (direction > 0.0)
    {
        return (static_cast<float64>(cell + 1) - origin) / direction;
    }
    if (direction < 0.0)
    {
        return (static_cast<float64>(cell) - origin) / direction;
    }
    return INFINITE_DISTANCE;
}

[[nodiscard]] VoxelFace GetEnteredFace(usize axis, float64 direction) noexcept
{
    return direction > 0.0 ? ENTERED_MOVING_POSITIVE[axis] : ENTERED_MOVING_NEGATIVE[axis];
}
} // namespace

VoxelStatus RaycastVoxelCells(const VoxelGrid& grid, const VoxelRay& ray, VoxelRayHit& outHit) noexcept
{
    const Triple origin = {{ray.Origin.X, ray.Origin.Y, ray.Origin.Z}};
    const Triple direction = {{ray.Direction.X, ray.Direction.Y, ray.Direction.Z}};
    const Triple size = {
        {static_cast<float64>(grid.SizeX), static_cast<float64>(grid.SizeY), static_cast<float64>(grid.SizeZ)}};
    bool isDirectionZero = true;
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (foundation::math::IsFinite(origin[axis]) == false || foundation::math::IsFinite(direction[axis]) == false)
        {
            return VoxelStatus::InvalidArgument;
        }
        isDirectionZero = isDirectionZero == true && direction[axis] == 0.0;
    }
    if (isDirectionZero == true || (ray.MaxDistance >= 0.0) == false)
    {
        return VoxelStatus::InvalidArgument;
    }

    // Clip the ray to the grid box [0, Size]. On ties the lowest axis names the entered face; a near
    // distance of exactly zero means the ray starts on the face it enters through.
    VoxelRayHit hit;
    float64 entry = 0.0;
    float64 boxExit = INFINITE_DISTANCE;
    usize entryAxis = AXIS_COUNT;
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (direction[axis] == 0.0)
        {
            // A ray in a face plane belongs to the positive side, so the plane at Size lies outside.
            if (origin[axis] < 0.0 || origin[axis] >= size[axis])
            {
                outHit = hit;
                return VoxelStatus::Success;
            }
            continue;
        }
        const float64 lower = (0.0 - origin[axis]) / direction[axis];
        const float64 upper = (size[axis] - origin[axis]) / direction[axis];
        const float64 near = lower < upper ? lower : upper;
        const float64 far = lower < upper ? upper : lower;
        if (near > entry || (near == 0.0 && entryAxis == AXIS_COUNT))
        {
            // Store a start on the face as positive zero, whatever the sign of the quotient.
            entry = near > 0.0 ? near : 0.0;
            entryAxis = axis;
        }
        boxExit = far < boxExit ? far : boxExit;
    }
    // A ray that misses the box, touches it only along an edge or at a corner, starts on its boundary
    // moving out, or ends before reaching it, misses every cell.
    if (entry >= boxExit || entry > ray.MaxDistance)
    {
        outHit = hit;
        return VoxelStatus::Success;
    }

    // First cell: on the entry face pick the boundary cell exactly; elsewhere follow the motion rule.
    CellTriple cell{};
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const int64 last = static_cast<int64>(size[axis]) - 1;
        if (axis == entryAxis)
        {
            cell[axis] = direction[axis] > 0.0 ? 0 : last;
            continue;
        }
        const float64 position = origin[axis] + entry * direction[axis];
        int64 coordinate = GetCellCoordinate(position, direction[axis]);
        coordinate = coordinate < 0 ? 0 : coordinate;
        cell[axis] = coordinate > last ? last : coordinate;
    }
    VoxelFace face = entryAxis == AXIS_COUNT ? VoxelFace::None : GetEnteredFace(entryAxis, direction[entryAxis]);
    float64 distance = entry;

    // Every step advances at least one axis toward the far side, so the walk ends within SizeX + SizeY + SizeZ steps.
    while (true)
    {
        const uint16 material = GetVoxelCell(grid,
                                             static_cast<uint32>(cell[0]),
                                             static_cast<uint32>(cell[1]),
                                             static_cast<uint32>(cell[2]));
        if (material != voxel_format::EMPTY_CELL)
        {
            hit.IsHit = true;
            hit.CellX = static_cast<uint32>(cell[0]);
            hit.CellY = static_cast<uint32>(cell[1]);
            hit.CellZ = static_cast<uint32>(cell[2]);
            hit.Material = material;
            hit.EnteredFace = face;
            hit.Distance = distance;
            break;
        }
        Triple exits{};
        float64 next = INFINITE_DISTANCE;
        for (usize axis = 0; axis < AXIS_COUNT; ++axis)
        {
            exits[axis] = GetExitDistance(cell[axis], origin[axis], direction[axis]);
            next = exits[axis] < next ? exits[axis] : next;
        }
        if (next > ray.MaxDistance)
        {
            break;
        }
        // Step every axis whose boundary is crossed at `next`, so edge and corner contacts are skipped.
        bool isOutside = false;
        usize steppedAxis = AXIS_COUNT;
        for (usize axis = 0; axis < AXIS_COUNT; ++axis)
        {
            if (exits[axis] != next)
            {
                continue;
            }
            cell[axis] += direction[axis] > 0.0 ? 1 : -1;
            steppedAxis = steppedAxis == AXIS_COUNT ? axis : steppedAxis;
            isOutside = isOutside == true || cell[axis] < 0 || cell[axis] >= static_cast<int64>(size[axis]);
        }
        if (isOutside == true)
        {
            break;
        }
        face = GetEnteredFace(steppedAxis, direction[steppedAxis]);
        distance = next;
    }
    outHit = hit;
    return VoxelStatus::Success;
}
} // namespace ludus::content::voxel
