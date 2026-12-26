#include "internal/voxel_bounds.h"

#include <ludus/graphics/renderer/voxel_query.hpp>

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
namespace format = content::voxel_format;
using content::voxel::VoxelFace;
constexpr usize AXES = VOXEL_AXES;
constexpr uint32 BLOCK = format::BLOCK_EDGE_CELLS;
constexpr uint32 CHUNK = format::CHUNK_EDGE_CELLS;
constexpr uint32 CHILD = LUDUS_VOXEL_CHILD_BASE;
static_assert(BLOCK == LUDUS_VOXEL_EDGE && CHILD == format::UINT16_VALUE_COUNT);
using Triple = StaticArray<float64, AXES>;
static_assert(static_cast<usize>(VoxelFace::PositiveZ) == 2 * AXES);
static_assert(CHUNK == BLOCK * BLOCK);
static_assert(LUDUS_VOXEL_NODE_TAG_BITS == internal::VOXEL_NODE_TAG_BITS &&
              LUDUS_VOXEL_NODE_TAG_MASK == internal::VOXEL_NODE_TAG_MASK &&
              LUDUS_VOXEL_NODE_TAG_EMPTY == internal::VOXEL_NODE_TAG_EMPTY &&
              LUDUS_VOXEL_NODE_TAG_UNIFORM == internal::VOXEL_NODE_TAG_UNIFORM &&
              LUDUS_VOXEL_NODE_TAG_MIXED == internal::VOXEL_NODE_TAG_MIXED &&
              LUDUS_VOXEL_BOUND_BITS == internal::VOXEL_DIRECTIONAL_BITS &&
              LUDUS_VOXEL_BOUND_MASK == internal::VOXEL_DIRECTIONAL_MASK);

template <typename T>
T ReadValidatedField(BorrowedView<const uint8> bytes, usize offset) noexcept
{
    T value{};
    [[maybe_unused]] const bool isRead =
        TryReadLittleEndian(BorrowedView<const uint8>(bytes.GetDataOrNull() + offset, bytes.GetSize() - offset), value);
    LUDUS_ASSERT(isRead == true);
    return value;
}

uint32 GetIndex(VoxelCoordinates cell, VoxelCoordinates size) noexcept
{
    return (cell[2] * size[1] + cell[1]) * size[0] + cell[0];
}

struct VoxelMaterialLookup final
{
    uint32 Material = 0;
    uint32 Edge = 0;
    uint32 Bounds = 0;
};

VoxelMaterialLookup LookupMaterial(const VoxelAsset& asset, VoxelCoordinates cell) noexcept
{
    const VoxelCoordinates size = asset.GetSize();
    VoxelCoordinates chunks{};
    VoxelCoordinates chunk{};
    for (usize i = 0; i < AXES; ++i)
    {
        chunks[i] = format::GetCoveringCount(size[i], CHUNK);
        chunk[i] = cell[i] / CHUNK;
    }
    const Array<uint32>& nodes = asset.GetNodes();
    uint32 value = nodes[GetIndex(chunk, chunks)];
    uint32 edge = CHUNK;
    while ((value & LUDUS_VOXEL_NODE_TAG_MASK) == LUDUS_VOXEL_NODE_TAG_MIXED)
    {
        edge /= BLOCK;
        VoxelCoordinates local{};
        for (usize i = 0; i < AXES; ++i)
        {
            local[i] = cell[i] / edge % BLOCK;
        }
        value = nodes[(value >> LUDUS_VOXEL_NODE_TAG_BITS) + GetIndex(local, {{BLOCK, BLOCK, BLOCK}})];
    }
    if ((value & LUDUS_VOXEL_NODE_TAG_MASK) == LUDUS_VOXEL_NODE_TAG_UNIFORM)
    {
        return { .Material = value >> LUDUS_VOXEL_NODE_TAG_BITS, .Edge = edge, .Bounds = 0 };
    }
    return { .Material = 0, .Edge = edge, .Bounds = value >> LUDUS_VOXEL_NODE_TAG_BITS };
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

// Thanks to John Amanatides and Andrew Woo, "A Fast Voxel Traversal Algorithm for Ray Tracing",
// Eurographics 1987, pp. 3–10, and Ulschmid et al., NAADF §§3.1–3.2 (docs/architecture/voxel-worlds.md).
// Jump to the exit plane of the largest empty node. At that distance an intermediate cell plane on
// another axis may tie, so recover the crossed cell on every axis before choosing the entered face.
bool TraceGrid(const VoxelInstance& instance,
               uint32 instanceIndex,
               const math::Matrix3& inverseTranspose,
               const VoxelQueryRay& ray,
               VoxelInteraction& outHit) noexcept
{
    const VoxelAsset& asset = *instance.AssetOrNull;
    const VoxelCoordinates size = asset.GetSize();
    Triple origin{};
    Triple direction{};
    float64 distance = ray.MinimumDistanceWorld;
    float64 far = 0;
    bool hasExit = false;
    usize faceAxis = AXES;
    for (usize i = 0; i < AXES; ++i)
    {
        const math::Vector3d row = Widen(inverseTranspose.Columns[i]);
        origin[i] = math::Dot(row, ray.OriginWorld - Widen(instance.ObjectToWorld.Translation)) / asset.GetCellSize();
        direction[i] = math::Dot(row, ray.DirectionWorld) / asset.GetCellSize();
        if (math::IsFinite(origin[i]) == false || math::IsFinite(direction[i]) == false)
        {
            return false;
        }
        if (direction[i] == 0)
        {
            if (origin[i] < 0 || origin[i] >= size[i])
            {
                return false;
            }
            continue;
        }
        const float64 lower = -origin[i] / direction[i];
        const float64 upper = (size[i] - origin[i]) / direction[i];
        const float64 near = math::Min(lower, upper);
        far = hasExit == true ? math::Min(far, math::Max(lower, upper)) : math::Max(lower, upper);
        hasExit = true;
        if (near > distance || (near == distance && faceAxis == AXES))
        {
            distance = near;
            faceAxis = i;
        }
    }
    for (uint32 step = 0; step < size[0] + size[1] + size[2] && distance < far && distance <= ray.MaximumDistanceWorld;
         ++step)
    {
        VoxelCoordinates coordinates{};
        for (usize i = 0; i < AXES; ++i)
        {
            const float64 position = origin[i] + distance * direction[i];
            const float64 plane = math::Floor(position + 0.5);
            const bool hasCrossed = direction[i] != 0 && (plane - origin[i]) / direction[i] == distance;
            const float64 coordinate = hasCrossed == true ? plane : position;
            const float64 cell = direction[i] < 0 ? -math::Floor(-coordinate) - 1 : math::Floor(coordinate);
            if ((cell >= 0 && cell < size[i]) == false)
            {
                return false;
            }
            if (step != 0 && hasCrossed == true && faceAxis == AXES)
            {
                faceAxis = i;
            }
            coordinates[i] = static_cast<uint32>(cell);
        }
        const VoxelMaterialLookup lookup = LookupMaterial(asset, coordinates);
        const uint32 material = lookup.Material;
        uint32 edge = lookup.Edge;
        const uint32 bounds = lookup.Bounds;
        const uint32 feature = GetIndex(coordinates, size);
        const auto isExcluded = [instanceIndex, feature](VoxelCellReference reference) noexcept {
            return reference.InstanceIndex == instanceIndex && reference.PrimitiveIndex == feature;
        };
        if (material != 0 && isExcluded(ray.FirstExcluded) == false && isExcluded(ray.SecondExcluded) == false)
        {
            outHit.Hit = {true,
                          coordinates[0],
                          coordinates[1],
                          coordinates[2],
                          static_cast<uint16>(material),
                          VoxelFace::None,
                          distance};
            outHit.PrimitiveIndex = feature;
            outHit.InstanceIndex = instanceIndex;
            outHit.PositionWorld = ray.OriginWorld + ray.DirectionWorld * distance;
            if (faceAxis != AXES)
            {
                outHit.Hit.EnteredFace = static_cast<VoxelFace>(faceAxis * 2 + (direction[faceAxis] > 0 ? 1 : 2));
                const math::Vector3d normal = Widen(inverseTranspose.Columns[faceAxis]);
                outHit.NormalWorld = normal * ((direction[faceAxis] > 0 ? -1.0 : 1.0) / math::Length(normal));
            }
            return true;
        }
        // A uniform node still contains many distinct cells. Only the excluded cell is transparent.
        if (material != 0)
        {
            edge = 1;
        }
        float64 next = far;
        for (usize i = 0; i < AXES; ++i)
        {
            if (direction[i] != 0)
            {
                const uint32 nodeCoordinate = coordinates[i] / edge;
                uint32 minNode = nodeCoordinate;
                uint32 maxNode = nodeCoordinate + 1;
                if (material == 0)
                {
                    const uint32 negativeBound =
                        (bounds >> (static_cast<uint32>(i * 2) * LUDUS_VOXEL_BOUND_BITS)) & LUDUS_VOXEL_BOUND_MASK;
                    const uint32 positiveBound =
                        (bounds >> (static_cast<uint32>(i * 2 + 1) * LUDUS_VOXEL_BOUND_BITS)) & LUDUS_VOXEL_BOUND_MASK;
                    minNode = nodeCoordinate - negativeBound;
                    maxNode = nodeCoordinate + positiveBound + 1;
                }
                const uint32 plane = (direction[i] > 0 ? maxNode : minNode) * edge;
                next = math::Min(next, (plane - origin[i]) / direction[i]);
            }
        }
        faceAxis = AXES;
        distance = next;
    }
    return false;
}

bool Trace(BorrowedView<const VoxelInstance> instances,
           const VoxelQueryRay& ray,
           bool isVisibility,
           VoxelInteraction& outHit) noexcept
{
    if (instances.IsValid() == false || instances.GetSize() > MAX_VOXEL_INSTANCES ||
        math::IsFinite(ray.OriginWorld) == false || math::IsFinite(ray.DirectionWorld) == false ||
        math::Dot(ray.DirectionWorld, ray.DirectionWorld) == 0 ||
        (ray.MinimumDistanceWorld >= 0 && ray.MinimumDistanceWorld <= ray.MaximumDistanceWorld) == false)
    {
        return false;
    }
    VoxelInteraction nearest;
    for (usize index = 0; index < instances.GetSize(); ++index)
    {
        const VoxelInstance& instance = instances[index];
        math::Matrix3 inverseTranspose;
        if (TryGetVoxelNormalMatrix(instance, inverseTranspose) == false)
        {
            return false;
        }
        VoxelInteraction candidate;
        if (TraceGrid(instance, static_cast<uint32>(index), inverseTranspose, ray, candidate) == true &&
            (nearest.Hit.IsHit == false || candidate.Hit.Distance < nearest.Hit.Distance ||
             (candidate.Hit.Distance == nearest.Hit.Distance &&
              instance.SourceId < instances[nearest.InstanceIndex].SourceId)))
        {
            nearest = candidate;
            if (isVisibility == true)
            {
                break;
            }
        }
    }
    if (nearest.Hit.IsHit == false)
    {
        return false;
    }
    outHit = nearest;
    return true;
}
} // namespace

content::voxel::VoxelResult VoxelAsset::Load(BorrowedView<const uint8> bytes) noexcept
{
    content::voxel::VoxelGrid grid;
    content::voxel::VoxelCookStatistics counts;
    const content::voxel::VoxelResult decoded = content::voxel::TryDecodeVoxelAsset(bytes, grid, &counts);
    if (decoded.IsSuccess() == false)
    {
        return decoded;
    }
    const uint32 firstBlock = counts.ChunkCount;
    const uint32 firstCell = firstBlock + counts.MixedChunkCount * format::BLOCK_CELLS;
    Array<uint32> nodes;
    if (nodes.TryResize(firstCell + counts.StoredBlockCount * format::BLOCK_CELLS) == false)
    {
        return { .Status = content::voxel::VoxelStatus::AllocationFailed, .Field = "nodes" };
    }
    usize offset = format::HEADER_BYTES + grid.Palette.GetSize() * format::PALETTE_RECORD_BYTES;
    static_assert(format::CHUNK_RECORD_BYTES == format::BLOCK_REFERENCE_BYTES);
    for (uint32 i = 0; i < firstCell; ++i)
    {
        const uint16 kind = ReadValidatedField<uint16>(bytes, offset + format::CHUNK_KIND_FIELD);
        nodes[i] =
            kind == static_cast<uint16>(format::VoxelNodeKind::Mixed)
                ? CHILD + (i < firstBlock ? firstBlock : firstCell) +
                      ReadValidatedField<uint32>(bytes, offset + format::CHUNK_MIXED_INDEX_FIELD) * format::BLOCK_CELLS
                : ReadValidatedField<uint16>(bytes, offset + format::CHUNK_MATERIAL_FIELD);
        offset += format::CHUNK_RECORD_BYTES;
    }
    for (usize i = firstCell; i < nodes.GetSize(); ++i)
    {
        nodes[i] = ReadValidatedField<uint16>(bytes, offset);
        offset += sizeof(uint16);
    }
    const VoxelCoordinates size{{grid.SizeX, grid.SizeY, grid.SizeZ}};
    const float64 cellSize = static_cast<float64>(grid.CellSizeMicrometres) / format::CELL_SIZE_UNITS_PER_METRE;
    internal::VoxelBoundHierarchy bounded;
    if (internal::TryBuildVoxelBoundHierarchyFromRawNodes({nodes.GetData(), nodes.GetSize()},
                                                          size,
                                                          cellSize,
                                                          internal::VoxelBoundMode::Directional,
                                                          bounded) == false)
    {
        return { .Status = content::voxel::VoxelStatus::AllocationFailed, .Field = "bounds" };
    }
    mNodes = Move(bounded.Nodes);
    mSize = size;
    mCellSize = cellSize;
    mPalette = Move(grid.Palette);
    return {};
}

bool TryGetVoxelNormalMatrix(const VoxelInstance& instance, math::Matrix3& outMatrix) noexcept
{
    return instance.SourceId != 0 && instance.AssetOrNull != nullptr &&
           instance.AssetOrNull->GetNodes().IsEmpty() == false && math::IsFinite(instance.ObjectToWorld) == true &&
           math::TryNormalMatrix(instance.ObjectToWorld, {}, outMatrix) == math::MathStatus::Success;
}
bool TryTraceVoxels(BorrowedView<const VoxelInstance> instances,
                    const VoxelQueryRay& ray,
                    VoxelInteraction& outHit) noexcept
{
    return Trace(instances, ray, false, outHit);
}
bool IsVoxelOccluded(BorrowedView<const VoxelInstance> instances, const VoxelQueryRay& ray) noexcept
{
    VoxelInteraction hit;
    return Trace(instances, ray, true, hit);
}
} // namespace ludus::graphics::renderer
