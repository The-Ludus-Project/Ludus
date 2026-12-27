#include "internal/voxel_bounds.h"

#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

// Thanks to A. Ulschmid, M. Ott, J. Macho, M. Wimmer and S. Ohrhallinger (TU Wien),
// "NAADF: Globally Illuminated Voxel Worlds Accelerated with Nested Axis-Aligned Distance Fields",
// Computer Graphics Forum, 2026, e70413, doi:10.1111/cgf.70413 (§§3.1–3.3), for the 4³ hierarchy
// and six-direction 5-bit axis-aligned empty-space bounds packed in empty 32-bit node words.
// Thanks to John Amanatides and Andrew Woo, "A Fast Voxel Traversal Algorithm for Ray Tracing",
// Eurographics 1987, pp. 3–10, for exact grid stepping.
// Ludus clamps cell-level bounds inside each 4³ mixed block so identical-block sharing stays valid,
// and keeps bounds a derived cache where zero payload bits mean "skip only this node".
namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace
{
namespace format = content::voxel_format;
using content::voxel::VoxelFace;
using BoundsArray = StaticArray<uint32, VOXEL_BOUND_FACE_COUNT>;
using Triple = StaticArray<float64, VOXEL_AXES>;
constexpr uint32 BLOCK_EDGE = format::BLOCK_EDGE_CELLS;
constexpr uint32 CHUNK_EDGE = format::CHUNK_EDGE_CELLS;
constexpr uint32 BLOCK_CELLS = format::BLOCK_CELLS;
constexpr uint32 CHILD_BASE = LUDUS_VOXEL_CHILD_BASE;
constexpr uint32 NODE_WORD_BITS = sizeof(uint32) * 8U;
constexpr int32 DIRECTION_COUNT = 26;
constexpr uint32 SIDE_CHEBYSHEV_BYTES = sizeof(uint8);
constexpr uint32 SIDE_DIRECTIONAL_BYTES = sizeof(uint32);
constexpr usize FACE_NEGATIVE_X = 0;
constexpr usize FACE_POSITIVE_X = 1;
constexpr usize FACE_NEGATIVE_Y = 2;
constexpr usize FACE_POSITIVE_Y = 3;
constexpr usize FACE_NEGATIVE_Z = 4;
constexpr usize FACE_POSITIVE_Z = 5;
static_assert(VOXEL_NODE_TAG_BITS + VOXEL_BOUND_FACE_COUNT * VOXEL_DIRECTIONAL_BITS == NODE_WORD_BITS);
static_assert(VOXEL_CHEBYSHEV_BITS <= NODE_WORD_BITS - VOXEL_NODE_TAG_BITS);
static_assert(BLOCK_EDGE == LUDUS_VOXEL_EDGE && CHUNK_EDGE == BLOCK_EDGE * BLOCK_EDGE);

constexpr uint32 ComputeLinearIndex(uint32 x, uint32 y, uint32 z, VoxelCoordinates size) noexcept
{
    return (z * size[1] + y) * size[0] + x;
}

constexpr uint32 ComputeLinearIndex(VoxelCoordinates coordinates, VoxelCoordinates size) noexcept
{
    return ComputeLinearIndex(coordinates[0], coordinates[1], coordinates[2], size);
}

constexpr uint32 ComputePrefixIndex(uint32 x, uint32 y, uint32 z, VoxelCoordinates size) noexcept
{
    const uint32 width = size[0] + 1;
    const uint32 height = size[1] + 1;
    return (z * height + y) * width + x;
}

// 3D inclusive-exclusive summed-area table of occupied (non-empty) nodes, allowing O(1) emptiness tests.
bool TryBuildOccupiedPrefix(const Array<uint8>& isOccupied, VoxelCoordinates size, Array<uint32>& outPrefix) noexcept
{
    const usize prefixCount =
        static_cast<usize>(size[0] + 1) * static_cast<usize>(size[1] + 1) * static_cast<usize>(size[2] + 1);
    if (outPrefix.TryResize(prefixCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < prefixCount; ++i)
    {
        outPrefix[i] = 0;
    }
    for (uint32 z = 0; z < size[2]; ++z)
    {
        for (uint32 y = 0; y < size[1]; ++y)
        {
            uint32 rowSum = 0;
            for (uint32 x = 0; x < size[0]; ++x)
            {
                rowSum += isOccupied[ComputeLinearIndex(x, y, z, size)];
                const uint32 previousY = outPrefix[ComputePrefixIndex(x + 1, y, z + 1, size)];
                const uint32 previousZ = outPrefix[ComputePrefixIndex(x + 1, y + 1, z, size)];
                const uint32 previousYZ = outPrefix[ComputePrefixIndex(x + 1, y, z, size)];
                outPrefix[ComputePrefixIndex(x + 1, y + 1, z + 1, size)] = rowSum + previousY + previousZ - previousYZ;
            }
        }
    }
    return true;
}

struct IndexBox final
{
    VoxelCoordinates Min{};
    VoxelCoordinates Max{};
};

struct OccupiedPrefix final
{
    const Array<uint32>* SumsOrNull = nullptr;
    VoxelCoordinates Size{};
};

// True when every node in [box.Min, box.Max] (inclusive) is empty.
bool IsBoxEmptyPrefix(const OccupiedPrefix& prefix, IndexBox box) noexcept
{
    const Array<uint32>& sums = *prefix.SumsOrNull;
    const VoxelCoordinates size = prefix.Size;
    const uint32 x0 = box.Min[0];
    const uint32 x1 = box.Max[0] + 1;
    const uint32 y0 = box.Min[1];
    const uint32 y1 = box.Max[1] + 1;
    const uint32 z0 = box.Min[2];
    const uint32 z1 = box.Max[2] + 1;
    const uint32 sum = sums[ComputePrefixIndex(x1, y1, z1, size)] - sums[ComputePrefixIndex(x0, y1, z1, size)] -
                       sums[ComputePrefixIndex(x1, y0, z1, size)] - sums[ComputePrefixIndex(x1, y1, z0, size)] +
                       sums[ComputePrefixIndex(x0, y0, z1, size)] + sums[ComputePrefixIndex(x0, y1, z0, size)] +
                       sums[ComputePrefixIndex(x1, y0, z0, size)] - sums[ComputePrefixIndex(x0, y0, z0, size)];
    return sum == 0;
}

// Exact Chebyshev radius d in [0, VOXEL_CHEBYSHEV_MAX_BOUND] such that [node - d, node + d]^3 is
// wholly inside [0, size) and contains only empty nodes. Uses a 26-connected BFS seeded from occupied nodes.
bool TryComputeChebyshevField(const Array<uint8>& isOccupied, VoxelCoordinates size, Array<uint8>& outRadii) noexcept
{
    const usize total = isOccupied.GetSize();
    if (outRadii.TryResize(total) == false)
    {
        return false;
    }
    constexpr uint32 UNVISITED = ~uint32{0};
    Array<uint32> distance;
    Array<uint32> queue;
    if (distance.TryResize(total) == false || queue.TryResize(total) == false)
    {
        return false;
    }
    usize tail = 0;
    for (usize i = 0; i < total; ++i)
    {
        if (isOccupied[i] != 0)
        {
            distance[i] = 0;
            queue[tail++] = static_cast<uint32>(i);
        }
        else
        {
            distance[i] = UNVISITED;
        }
    }
    usize head = 0;
    const uint32 sizeX = size[0];
    const uint32 sizeY = size[1];
    const uint32 slice = sizeX * sizeY;
    while (head < tail)
    {
        const uint32 current = queue[head++];
        const uint32 nextDistance = distance[current] + 1;
        if (nextDistance > VOXEL_CHEBYSHEV_MAX_BOUND + 1)
        {
            continue;
        }
        const uint32 z = current / slice;
        const uint32 rem = current - z * slice;
        const uint32 y = rem / sizeX;
        const uint32 x = rem - y * sizeX;
        const uint32 minZ = z > 0 ? z - 1 : 0;
        const uint32 maxZ = z + 1 < size[2] ? z + 1 : size[2] - 1;
        const uint32 minY = y > 0 ? y - 1 : 0;
        const uint32 maxY = y + 1 < sizeY ? y + 1 : sizeY - 1;
        const uint32 minX = x > 0 ? x - 1 : 0;
        const uint32 maxX = x + 1 < sizeX ? x + 1 : sizeX - 1;
        for (uint32 nz = minZ; nz <= maxZ; ++nz)
        {
            for (uint32 ny = minY; ny <= maxY; ++ny)
            {
                for (uint32 nx = minX; nx <= maxX; ++nx)
                {
                    if (nx == x && ny == y && nz == z)
                    {
                        continue;
                    }
                    const uint32 neighbor = ComputeLinearIndex(nx, ny, nz, size);
                    if (distance[neighbor] == UNVISITED)
                    {
                        distance[neighbor] = nextDistance;
                        queue[tail++] = neighbor;
                    }
                }
            }
        }
    }
    for (uint32 z = 0; z < size[2]; ++z)
    {
        for (uint32 y = 0; y < sizeY; ++y)
        {
            for (uint32 x = 0; x < sizeX; ++x)
            {
                const uint32 index = ComputeLinearIndex(x, y, z, size);
                if (isOccupied[index] != 0)
                {
                    outRadii[index] = 0;
                    continue;
                }
                uint32 wall = math::Min(math::Min(x, sizeX - 1 - x), math::Min(y, sizeY - 1 - y));
                wall = math::Min(wall, math::Min(z, size[2] - 1 - z));
                uint32 radius = wall;
                if (distance[index] != UNVISITED && distance[index] > 0)
                {
                    radius = math::Min(radius, distance[index] - 1);
                }
                outRadii[index] = static_cast<uint8>(math::Min(radius, VOXEL_CHEBYSHEV_MAX_BOUND));
            }
        }
    }
    static_assert(DIRECTION_COUNT == static_cast<int32>(VOXEL_AXES * VOXEL_AXES * VOXEL_AXES - 1));
    return true;
}

// Grow a guaranteed-empty axis-aligned box round-robin across the six faces (-X, +X, -Y, +Y, -Z, +Z).
BoundsArray GrowDirectionalBoundsPrefix(const OccupiedPrefix& prefix, VoxelCoordinates origin) noexcept
{
    const VoxelCoordinates size = prefix.Size;
    uint32 minX = origin[0];
    uint32 maxX = origin[0];
    uint32 minY = origin[1];
    uint32 maxY = origin[1];
    uint32 minZ = origin[2];
    uint32 maxZ = origin[2];
    BoundsArray bounds{};
    bool hasGrown = true;
    while (hasGrown == true)
    {
        hasGrown = false;
        if (bounds[FACE_NEGATIVE_X] < VOXEL_DIRECTIONAL_MAX_BOUND && minX > 0 &&
            IsBoxEmptyPrefix(prefix, {{{minX - 1, minY, minZ}}, {{minX - 1, maxY, maxZ}}}) == true)
        {
            --minX;
            ++bounds[FACE_NEGATIVE_X];
            hasGrown = true;
        }
        if (bounds[FACE_POSITIVE_X] < VOXEL_DIRECTIONAL_MAX_BOUND && maxX + 1 < size[0] &&
            IsBoxEmptyPrefix(prefix, {{{maxX + 1, minY, minZ}}, {{maxX + 1, maxY, maxZ}}}) == true)
        {
            ++maxX;
            ++bounds[FACE_POSITIVE_X];
            hasGrown = true;
        }
        if (bounds[FACE_NEGATIVE_Y] < VOXEL_DIRECTIONAL_MAX_BOUND && minY > 0 &&
            IsBoxEmptyPrefix(prefix, {{{minX, minY - 1, minZ}}, {{maxX, minY - 1, maxZ}}}) == true)
        {
            --minY;
            ++bounds[FACE_NEGATIVE_Y];
            hasGrown = true;
        }
        if (bounds[FACE_POSITIVE_Y] < VOXEL_DIRECTIONAL_MAX_BOUND && maxY + 1 < size[1] &&
            IsBoxEmptyPrefix(prefix, {{{minX, maxY + 1, minZ}}, {{maxX, maxY + 1, maxZ}}}) == true)
        {
            ++maxY;
            ++bounds[FACE_POSITIVE_Y];
            hasGrown = true;
        }
        if (bounds[FACE_NEGATIVE_Z] < VOXEL_DIRECTIONAL_MAX_BOUND && minZ > 0 &&
            IsBoxEmptyPrefix(prefix, {{{minX, minY, minZ - 1}}, {{maxX, maxY, minZ - 1}}}) == true)
        {
            --minZ;
            ++bounds[FACE_NEGATIVE_Z];
            hasGrown = true;
        }
        if (bounds[FACE_POSITIVE_Z] < VOXEL_DIRECTIONAL_MAX_BOUND && maxZ + 1 < size[2] &&
            IsBoxEmptyPrefix(prefix, {{{minX, minY, maxZ + 1}}, {{maxX, maxY, maxZ + 1}}}) == true)
        {
            ++maxZ;
            ++bounds[FACE_POSITIVE_Z];
            hasGrown = true;
        }
    }
    return bounds;
}

uint64 MakeBlockBoxMask(IndexBox box) noexcept
{
    uint64 mask = 0;
    for (uint32 z = box.Min[2]; z <= box.Max[2]; ++z)
    {
        for (uint32 y = box.Min[1]; y <= box.Max[1]; ++y)
        {
            for (uint32 x = box.Min[0]; x <= box.Max[0]; ++x)
            {
                const uint32 bit = (z * BLOCK_EDGE + y) * BLOCK_EDGE + x;
                mask |= uint64{1} << bit;
            }
        }
    }
    return mask;
}

uint32 ComputeBlockCellChebyshev(uint64 occupiedMask, VoxelCoordinates cell) noexcept
{
    const uint32 x = cell[0];
    const uint32 y = cell[1];
    const uint32 z = cell[2];
    uint32 radius = 0;
    for (uint32 candidate = 1; candidate < BLOCK_EDGE; ++candidate)
    {
        if (x < candidate || y < candidate || z < candidate || x + candidate >= BLOCK_EDGE ||
            y + candidate >= BLOCK_EDGE || z + candidate >= BLOCK_EDGE)
        {
            break;
        }
        const IndexBox cube{
            {{x - candidate, y - candidate, z - candidate}},
            {{x + candidate, y + candidate, z + candidate}},
        };
        if ((occupiedMask & MakeBlockBoxMask(cube)) != 0)
        {
            break;
        }
        radius = candidate;
    }
    return radius;
}

BoundsArray ComputeBlockCellDirectional(uint64 occupiedMask, VoxelCoordinates cell) noexcept
{
    uint32 minX = cell[0];
    uint32 maxX = cell[0];
    uint32 minY = cell[1];
    uint32 maxY = cell[1];
    uint32 minZ = cell[2];
    uint32 maxZ = cell[2];
    BoundsArray bounds{};
    bool hasGrown = true;
    while (hasGrown == true)
    {
        hasGrown = false;
        if (minX > 0 && (occupiedMask & MakeBlockBoxMask({{{minX - 1, minY, minZ}}, {{minX - 1, maxY, maxZ}}})) == 0)
        {
            --minX;
            ++bounds[FACE_NEGATIVE_X];
            hasGrown = true;
        }
        if (maxX + 1 < BLOCK_EDGE &&
            (occupiedMask & MakeBlockBoxMask({{{maxX + 1, minY, minZ}}, {{maxX + 1, maxY, maxZ}}})) == 0)
        {
            ++maxX;
            ++bounds[FACE_POSITIVE_X];
            hasGrown = true;
        }
        if (minY > 0 && (occupiedMask & MakeBlockBoxMask({{{minX, minY - 1, minZ}}, {{maxX, minY - 1, maxZ}}})) == 0)
        {
            --minY;
            ++bounds[FACE_NEGATIVE_Y];
            hasGrown = true;
        }
        if (maxY + 1 < BLOCK_EDGE &&
            (occupiedMask & MakeBlockBoxMask({{{minX, maxY + 1, minZ}}, {{maxX, maxY + 1, maxZ}}})) == 0)
        {
            ++maxY;
            ++bounds[FACE_POSITIVE_Y];
            hasGrown = true;
        }
        if (minZ > 0 && (occupiedMask & MakeBlockBoxMask({{{minX, minY, minZ - 1}}, {{maxX, maxY, minZ - 1}}})) == 0)
        {
            --minZ;
            ++bounds[FACE_NEGATIVE_Z];
            hasGrown = true;
        }
        if (maxZ + 1 < BLOCK_EDGE &&
            (occupiedMask & MakeBlockBoxMask({{{minX, minY, maxZ + 1}}, {{maxX, maxY, maxZ + 1}}})) == 0)
        {
            ++maxZ;
            ++bounds[FACE_POSITIVE_Z];
            hasGrown = true;
        }
    }
    return bounds;
}

bool HasAnyBound(const BoundsArray& bounds) noexcept
{
    for (usize face = 0; face < VOXEL_BOUND_FACE_COUNT; ++face)
    {
        if (bounds[face] != 0)
        {
            return true;
        }
    }
    return false;
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

struct LookupResult final
{
    uint32 Material = 0;
    uint32 Edge = 0;
    BoundsArray Bounds{};
};

LookupResult LookupNode(const VoxelBoundHierarchy& hierarchy, VoxelCoordinates cell, uint32& inoutDescents) noexcept
{
    LookupResult result{};
    const VoxelCoordinates size = hierarchy.Size;
    VoxelCoordinates chunks{};
    VoxelCoordinates chunk{};
    for (usize i = 0; i < VOXEL_AXES; ++i)
    {
        chunks[i] = format::GetCoveringCount(size[i], CHUNK_EDGE);
        chunk[i] = cell[i] / CHUNK_EDGE;
    }
    const Array<uint32>& nodes = hierarchy.Nodes;
    uint32 edge = CHUNK_EDGE;
    uint32 word = nodes[ComputeLinearIndex(chunk, chunks)];
    ++inoutDescents;
    if (hierarchy.Mode == VoxelBoundMode::Bare)
    {
        while (word >= CHILD_BASE)
        {
            edge /= BLOCK_EDGE;
            VoxelCoordinates local{};
            for (usize i = 0; i < VOXEL_AXES; ++i)
            {
                local[i] = cell[i] / edge % BLOCK_EDGE;
            }
            word = nodes[word - CHILD_BASE + ComputeLinearIndex(local, {{BLOCK_EDGE, BLOCK_EDGE, BLOCK_EDGE}})];
            ++inoutDescents;
        }
        result.Material = word;
        result.Edge = edge;
        return result;
    }
    while ((word & VOXEL_NODE_TAG_MASK) == VOXEL_NODE_TAG_MIXED)
    {
        edge /= BLOCK_EDGE;
        VoxelCoordinates local{};
        for (usize i = 0; i < VOXEL_AXES; ++i)
        {
            local[i] = cell[i] / edge % BLOCK_EDGE;
        }
        const uint32 childOffset = word >> VOXEL_NODE_TAG_BITS;
        word = nodes[childOffset + ComputeLinearIndex(local, {{BLOCK_EDGE, BLOCK_EDGE, BLOCK_EDGE}})];
        ++inoutDescents;
    }
    result.Edge = edge;
    if ((word & VOXEL_NODE_TAG_MASK) == VOXEL_NODE_TAG_UNIFORM)
    {
        result.Material = word >> VOXEL_NODE_TAG_BITS;
        return result;
    }
    const uint32 payload = word >> VOXEL_NODE_TAG_BITS;
    if (hierarchy.Mode == VoxelBoundMode::Chebyshev)
    {
        const uint32 radius = payload & VOXEL_CHEBYSHEV_MASK;
        for (usize face = 0; face < VOXEL_BOUND_FACE_COUNT; ++face)
        {
            result.Bounds[face] = radius;
        }
    }
    else
    {
        for (usize face = 0; face < VOXEL_BOUND_FACE_COUNT; ++face)
        {
            result.Bounds[face] = (payload >> (face * VOXEL_DIRECTIONAL_BITS)) & VOXEL_DIRECTIONAL_MASK;
        }
    }
    return result;
}
} // namespace

bool TryBuildVoxelBoundHierarchyFromRawNodes(BorrowedView<const uint32> sourceNodes,
                                             VoxelCoordinates size,
                                             float64 cellSize,
                                             VoxelBoundMode mode,
                                             VoxelBoundHierarchy& outHierarchy,
                                             VoxelBoundBuildStats* outStatsOrNull) noexcept
{
    if (sourceNodes.IsEmpty() == true)
    {
        return false;
    }
    const VoxelCoordinates chunkCounts = {{format::GetCoveringCount(size[0], CHUNK_EDGE),
                                           format::GetCoveringCount(size[1], CHUNK_EDGE),
                                           format::GetCoveringCount(size[2], CHUNK_EDGE)}};
    const uint32 chunkTotal = chunkCounts[0] * chunkCounts[1] * chunkCounts[2];
    if (chunkTotal > sourceNodes.GetSize())
    {
        return false;
    }
    uint32 mixedChunkCount = 0;
    uint32 firstCell = static_cast<uint32>(sourceNodes.GetSize());
    for (uint32 chunkIndex = 0; chunkIndex < chunkTotal; ++chunkIndex)
    {
        const uint32 word = sourceNodes[chunkIndex];
        if (word >= CHILD_BASE)
        {
            ++mixedChunkCount;
        }
    }
    const uint32 firstBlock = chunkTotal;
    firstCell = firstBlock + mixedChunkCount * BLOCK_CELLS;
    if (firstCell > sourceNodes.GetSize() || (sourceNodes.GetSize() - firstCell) % BLOCK_CELLS != 0)
    {
        return false;
    }
    const uint32 storedBlockCount = static_cast<uint32>((sourceNodes.GetSize() - firstCell) / BLOCK_CELLS);

    VoxelBoundHierarchy hierarchy{};
    hierarchy.Mode = mode;
    hierarchy.Size = size;
    hierarchy.CellSize = cellSize;
    hierarchy.FirstBlock = firstBlock;
    hierarchy.FirstCell = firstCell;
    if (hierarchy.Nodes.TryResize(sourceNodes.GetSize()) == false)
    {
        return false;
    }

    VoxelBoundBuildStats stats{};
    stats.NodeCount = sourceNodes.GetSize();
    stats.InlineNodeBytes = sourceNodes.GetSize() * sizeof(uint32);
    if (mode == VoxelBoundMode::Bare)
    {
        stats.SideTableBoundBytes = 0;
        for (usize i = 0; i < sourceNodes.GetSize(); ++i)
        {
            hierarchy.Nodes[i] = sourceNodes[i];
        }
        outHierarchy = Move(hierarchy);
        if (outStatsOrNull != nullptr)
        {
            *outStatsOrNull = stats;
        }
        return true;
    }
    stats.SideTableBoundBytes =
        sourceNodes.GetSize() * (mode == VoxelBoundMode::Chebyshev ? SIDE_CHEBYSHEV_BYTES : SIDE_DIRECTIONAL_BYTES);

    const time::Timestamp start = time::Now();

    // Chunk-level emptiness grid.
    Array<uint8> chunkOccupied;
    if (chunkOccupied.TryResize(chunkTotal) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < chunkTotal; ++i)
    {
        const uint32 word = sourceNodes[i];
        chunkOccupied[i] = word == 0 ? 0 : 1;
        if (word == 0)
        {
            ++stats.EmptyChunkCount;
        }
    }

    // Block-level emptiness grid covering all chunks (including empty chunks).
    const VoxelCoordinates blockCounts = {
        {chunkCounts[0] * BLOCK_EDGE, chunkCounts[1] * BLOCK_EDGE, chunkCounts[2] * BLOCK_EDGE}};
    const usize blockTotal =
        static_cast<usize>(blockCounts[0]) * static_cast<usize>(blockCounts[1]) * static_cast<usize>(blockCounts[2]);
    Array<uint8> blockOccupied;
    if (blockOccupied.TryResize(blockTotal) == false)
    {
        return false;
    }
    for (uint32 cz = 0; cz < chunkCounts[2]; ++cz)
    {
        for (uint32 cy = 0; cy < chunkCounts[1]; ++cy)
        {
            for (uint32 cx = 0; cx < chunkCounts[0]; ++cx)
            {
                const uint32 chunkWord = sourceNodes[ComputeLinearIndex(cx, cy, cz, chunkCounts)];
                for (uint32 bz = 0; bz < BLOCK_EDGE; ++bz)
                {
                    for (uint32 by = 0; by < BLOCK_EDGE; ++by)
                    {
                        for (uint32 bx = 0; bx < BLOCK_EDGE; ++bx)
                        {
                            const uint32 globalIndex = ComputeLinearIndex(cx * BLOCK_EDGE + bx,
                                                                          cy * BLOCK_EDGE + by,
                                                                          cz * BLOCK_EDGE + bz,
                                                                          blockCounts);
                            if (chunkWord == 0)
                            {
                                blockOccupied[globalIndex] = 0;
                            }
                            else if (chunkWord < CHILD_BASE)
                            {
                                blockOccupied[globalIndex] = 1;
                            }
                            else
                            {
                                const uint32 childOffset = chunkWord - CHILD_BASE;
                                const uint32 localIndex =
                                    ComputeLinearIndex(bx, by, bz, {{BLOCK_EDGE, BLOCK_EDGE, BLOCK_EDGE}});
                                blockOccupied[globalIndex] = sourceNodes[childOffset + localIndex] == 0 ? 0 : 1;
                            }
                        }
                    }
                }
            }
        }
    }

    Array<uint8> chunkChebyshev;
    Array<uint8> blockChebyshev;
    Array<uint32> chunkPrefix;
    Array<uint32> blockPrefix;
    if (mode == VoxelBoundMode::Chebyshev)
    {
        if (TryComputeChebyshevField(chunkOccupied, chunkCounts, chunkChebyshev) == false ||
            TryComputeChebyshevField(blockOccupied, blockCounts, blockChebyshev) == false)
        {
            return false;
        }
    }
    else
    {
        if (TryBuildOccupiedPrefix(chunkOccupied, chunkCounts, chunkPrefix) == false ||
            TryBuildOccupiedPrefix(blockOccupied, blockCounts, blockPrefix) == false)
        {
            return false;
        }
    }

    // Encode chunk nodes.
    for (uint32 cz = 0; cz < chunkCounts[2]; ++cz)
    {
        for (uint32 cy = 0; cy < chunkCounts[1]; ++cy)
        {
            for (uint32 cx = 0; cx < chunkCounts[0]; ++cx)
            {
                const uint32 chunkIndex = ComputeLinearIndex(cx, cy, cz, chunkCounts);
                const uint32 word = sourceNodes[chunkIndex];
                if (word >= CHILD_BASE)
                {
                    hierarchy.Nodes[chunkIndex] = PackMixedVoxelNode(word - CHILD_BASE);
                }
                else if (word != 0)
                {
                    hierarchy.Nodes[chunkIndex] = PackUniformVoxelNode(word);
                }
                else if (mode == VoxelBoundMode::Chebyshev)
                {
                    const uint32 radius = chunkChebyshev[chunkIndex];
                    hierarchy.Nodes[chunkIndex] = PackChebyshevVoxelNode(radius);
                    if (radius != 0)
                    {
                        ++stats.NonZeroBoundCount;
                    }
                }
                else
                {
                    const BoundsArray bounds = GrowDirectionalBoundsPrefix(
                        {
                            .SumsOrNull = &chunkPrefix,
                            .Size = chunkCounts,
                        },
                        {{cx, cy, cz}});
                    hierarchy.Nodes[chunkIndex] = PackDirectionalVoxelNode(bounds);
                    if (HasAnyBound(bounds) == true)
                    {
                        ++stats.NonZeroBoundCount;
                    }
                }
            }
        }
    }

    // Encode block-reference nodes for mixed chunks.
    for (uint32 cz = 0; cz < chunkCounts[2]; ++cz)
    {
        for (uint32 cy = 0; cy < chunkCounts[1]; ++cy)
        {
            for (uint32 cx = 0; cx < chunkCounts[0]; ++cx)
            {
                const uint32 chunkWord = sourceNodes[ComputeLinearIndex(cx, cy, cz, chunkCounts)];
                if (chunkWord < CHILD_BASE)
                {
                    continue;
                }
                const uint32 childOffset = chunkWord - CHILD_BASE;
                for (uint32 bz = 0; bz < BLOCK_EDGE; ++bz)
                {
                    for (uint32 by = 0; by < BLOCK_EDGE; ++by)
                    {
                        for (uint32 bx = 0; bx < BLOCK_EDGE; ++bx)
                        {
                            const uint32 localIndex =
                                ComputeLinearIndex(bx, by, bz, {{BLOCK_EDGE, BLOCK_EDGE, BLOCK_EDGE}});
                            const uint32 nodeIndex = childOffset + localIndex;
                            const uint32 word = sourceNodes[nodeIndex];
                            if (word >= CHILD_BASE)
                            {
                                hierarchy.Nodes[nodeIndex] = PackMixedVoxelNode(word - CHILD_BASE);
                            }
                            else if (word != 0)
                            {
                                hierarchy.Nodes[nodeIndex] = PackUniformVoxelNode(word);
                            }
                            else
                            {
                                ++stats.EmptyBlockCount;
                                const uint32 gx = cx * BLOCK_EDGE + bx;
                                const uint32 gy = cy * BLOCK_EDGE + by;
                                const uint32 gz = cz * BLOCK_EDGE + bz;
                                if (mode == VoxelBoundMode::Chebyshev)
                                {
                                    const uint32 radius = blockChebyshev[ComputeLinearIndex(gx, gy, gz, blockCounts)];
                                    hierarchy.Nodes[nodeIndex] = PackChebyshevVoxelNode(radius);
                                    if (radius != 0)
                                    {
                                        ++stats.NonZeroBoundCount;
                                    }
                                }
                                else
                                {
                                    const BoundsArray bounds =
                                        GrowDirectionalBoundsPrefix({ .SumsOrNull = &blockPrefix, .Size = blockCounts },
                                                                    {{gx, gy, gz}});
                                    hierarchy.Nodes[nodeIndex] = PackDirectionalVoxelNode(bounds);
                                    if (HasAnyBound(bounds) == true)
                                    {
                                        ++stats.NonZeroBoundCount;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Encode cell nodes inside stored mixed blocks. Bounds remain strictly inside [0, 4)^3 so sharing stays valid.
    for (uint32 blockIndex = 0; blockIndex < storedBlockCount; ++blockIndex)
    {
        const usize base = firstCell + static_cast<usize>(blockIndex) * BLOCK_CELLS;
        uint64 occupiedMask = 0;
        for (uint32 i = 0; i < BLOCK_CELLS; ++i)
        {
            if (sourceNodes[base + i] != 0)
            {
                occupiedMask |= uint64{1} << i;
            }
        }
        for (uint32 lz = 0; lz < BLOCK_EDGE; ++lz)
        {
            for (uint32 ly = 0; ly < BLOCK_EDGE; ++ly)
            {
                for (uint32 lx = 0; lx < BLOCK_EDGE; ++lx)
                {
                    const uint32 localIndex = ComputeLinearIndex(lx, ly, lz, {{BLOCK_EDGE, BLOCK_EDGE, BLOCK_EDGE}});
                    const usize nodeIndex = base + localIndex;
                    const uint32 word = sourceNodes[nodeIndex];
                    if (word != 0)
                    {
                        hierarchy.Nodes[nodeIndex] = PackUniformVoxelNode(word);
                    }
                    else
                    {
                        ++stats.EmptyCellCount;
                        if (mode == VoxelBoundMode::Chebyshev)
                        {
                            const uint32 radius = ComputeBlockCellChebyshev(occupiedMask, {{lx, ly, lz}});
                            hierarchy.Nodes[nodeIndex] = PackChebyshevVoxelNode(radius);
                            if (radius != 0)
                            {
                                ++stats.NonZeroBoundCount;
                            }
                        }
                        else
                        {
                            const BoundsArray bounds = ComputeBlockCellDirectional(occupiedMask, {{lx, ly, lz}});
                            hierarchy.Nodes[nodeIndex] = PackDirectionalVoxelNode(bounds);
                            if (HasAnyBound(bounds) == true)
                            {
                                ++stats.NonZeroBoundCount;
                            }
                        }
                    }
                }
            }
        }
    }

    const time::Timestamp end = time::Now();
    stats.BuildNanoseconds = end.Nanoseconds >= start.Nanoseconds ? end.Nanoseconds - start.Nanoseconds : 0;

    outHierarchy = Move(hierarchy);
    if (outStatsOrNull != nullptr)
    {
        *outStatsOrNull = stats;
    }
    return true;
}

bool TryBuildVoxelBoundHierarchy(const VoxelAsset& asset,
                                 VoxelBoundMode mode,
                                 VoxelBoundHierarchy& outHierarchy,
                                 VoxelBoundBuildStats* outStatsOrNull) noexcept
{
    const Array<uint32>& encodedNodes = asset.GetNodes();
    if (encodedNodes.IsEmpty() == true)
    {
        return false;
    }
    Array<uint32> rawNodes;
    if (rawNodes.TryResize(encodedNodes.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < encodedNodes.GetSize(); ++i)
    {
        const uint32 word = encodedNodes[i];
        const uint32 tag = word & VOXEL_NODE_TAG_MASK;
        if (tag == VOXEL_NODE_TAG_EMPTY)
        {
            rawNodes[i] = 0;
        }
        else if (tag == VOXEL_NODE_TAG_UNIFORM)
        {
            rawNodes[i] = word >> VOXEL_NODE_TAG_BITS;
        }
        else if (tag == VOXEL_NODE_TAG_MIXED)
        {
            rawNodes[i] = CHILD_BASE + (word >> VOXEL_NODE_TAG_BITS);
        }
        else
        {
            return false;
        }
    }
    return TryBuildVoxelBoundHierarchyFromRawNodes({rawNodes.GetData(), rawNodes.GetSize()},
                                                   asset.GetSize(),
                                                   asset.GetCellSize(),
                                                   mode,
                                                   outHierarchy,
                                                   outStatsOrNull);
}

void ResetVoxelBounds(VoxelBoundHierarchy& inoutHierarchy) noexcept
{
    if (inoutHierarchy.Mode == VoxelBoundMode::Bare)
    {
        return;
    }
    for (usize i = 0; i < inoutHierarchy.Nodes.GetSize(); ++i)
    {
        if ((inoutHierarchy.Nodes[i] & VOXEL_NODE_TAG_MASK) == VOXEL_NODE_TAG_EMPTY)
        {
            inoutHierarchy.Nodes[i] = VOXEL_NODE_TAG_EMPTY;
        }
    }
}

void ResetVoxelBoundSubset(VoxelBoundHierarchy& inoutHierarchy, VoxelBoundResetRange range) noexcept
{
    if (inoutHierarchy.Mode == VoxelBoundMode::Bare || range.Stride == 0)
    {
        return;
    }
    const usize limit = math::Min(inoutHierarchy.Nodes.GetSize(), range.FirstNode + range.NodeCount);
    for (usize i = range.FirstNode; i < limit; ++i)
    {
        if ((i % range.Stride) < range.ClearedPerStride &&
            (inoutHierarchy.Nodes[i] & VOXEL_NODE_TAG_MASK) == VOXEL_NODE_TAG_EMPTY)
        {
            inoutHierarchy.Nodes[i] = VOXEL_NODE_TAG_EMPTY;
        }
    }
}

bool TryTraceVoxelBounds(const VoxelInstance& instance,
                         const VoxelBoundHierarchy& hierarchy,
                         uint32 instanceIndex,
                         const VoxelQueryRay& ray,
                         VoxelInteraction& outHit,
                         VoxelTraversalStats* outStatsOrNull) noexcept
{
    math::Matrix3 inverseTranspose;
    if (hierarchy.Nodes.IsEmpty() == true || TryGetVoxelNormalMatrix(instance, inverseTranspose) == false ||
        math::IsFinite(ray.OriginWorld) == false || math::IsFinite(ray.DirectionWorld) == false ||
        math::Dot(ray.DirectionWorld, ray.DirectionWorld) == 0 ||
        (ray.MinimumDistanceWorld >= 0 && ray.MinimumDistanceWorld <= ray.MaximumDistanceWorld) == false)
    {
        return false;
    }
    const VoxelCoordinates size = hierarchy.Size;
    Triple origin{};
    Triple direction{};
    float64 distance = ray.MinimumDistanceWorld;
    float64 far = 0;
    bool hasExit = false;
    usize faceAxis = VOXEL_AXES;
    for (usize i = 0; i < VOXEL_AXES; ++i)
    {
        const math::Vector3d row = Widen(inverseTranspose.Columns[i]);
        origin[i] = math::Dot(row, ray.OriginWorld - Widen(instance.ObjectToWorld.Translation)) / hierarchy.CellSize;
        direction[i] = math::Dot(row, ray.DirectionWorld) / hierarchy.CellSize;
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
        if (near > distance || (near == distance && faceAxis == VOXEL_AXES))
        {
            distance = near;
            faceAxis = i;
        }
    }
    VoxelTraversalStats stats{};
    const uint32 stepLimit = size[0] + size[1] + size[2];
    for (uint32 step = 0; step < stepLimit && distance < far && distance <= ray.MaximumDistanceWorld; ++step)
    {
        VoxelCoordinates coordinates{};
        for (usize i = 0; i < VOXEL_AXES; ++i)
        {
            const float64 position = origin[i] + distance * direction[i];
            const float64 plane = math::Floor(position + 0.5);
            const bool hasCrossed = direction[i] != 0 && (plane - origin[i]) / direction[i] == distance;
            const float64 coordinate = hasCrossed == true ? plane : position;
            const float64 cell = direction[i] < 0 ? -math::Floor(-coordinate) - 1 : math::Floor(coordinate);
            if ((cell >= 0 && cell < size[i]) == false)
            {
                if (outStatsOrNull != nullptr)
                {
                    *outStatsOrNull = stats;
                }
                return false;
            }
            if (step != 0 && hasCrossed == true && faceAxis == VOXEL_AXES)
            {
                faceAxis = i;
            }
            coordinates[i] = static_cast<uint32>(cell);
        }
        ++stats.Steps;
        const LookupResult lookup = LookupNode(hierarchy, coordinates, stats.Descents);
        const uint32 feature = ComputeLinearIndex(coordinates, size);
        const auto isExcluded = [instanceIndex, feature](VoxelCellReference reference) noexcept {
            return reference.InstanceIndex == instanceIndex && reference.PrimitiveIndex == feature;
        };
        if (lookup.Material != 0 && isExcluded(ray.FirstExcluded) == false && isExcluded(ray.SecondExcluded) == false)
        {
            outHit.Hit = {true,
                          coordinates[0],
                          coordinates[1],
                          coordinates[2],
                          static_cast<uint16>(lookup.Material),
                          VoxelFace::None,
                          distance};
            outHit.PrimitiveIndex = feature;
            outHit.InstanceIndex = instanceIndex;
            outHit.PositionWorld = ray.OriginWorld + ray.DirectionWorld * distance;
            if (faceAxis != VOXEL_AXES)
            {
                outHit.Hit.EnteredFace = static_cast<VoxelFace>(faceAxis * 2 + (direction[faceAxis] > 0 ? 1 : 2));
                const math::Vector3d normal = Widen(inverseTranspose.Columns[faceAxis]);
                outHit.NormalWorld = normal * ((direction[faceAxis] > 0 ? -1.0 : 1.0) / math::Length(normal));
            }
            if (outStatsOrNull != nullptr)
            {
                *outStatsOrNull = stats;
            }
            return true;
        }
        const uint32 edge = lookup.Material != 0 ? 1U : lookup.Edge;
        float64 next = far;
        for (usize i = 0; i < VOXEL_AXES; ++i)
        {
            if (direction[i] != 0)
            {
                const uint32 nodeCoord = coordinates[i] / edge;
                const uint32 minNode = lookup.Material != 0 ? nodeCoord : nodeCoord - lookup.Bounds[i * 2];
                const uint32 maxNode = lookup.Material != 0 ? nodeCoord + 1 : nodeCoord + lookup.Bounds[i * 2 + 1] + 1;
                const uint32 plane = (direction[i] > 0 ? maxNode : minNode) * edge;
                next = math::Min(next, (plane - origin[i]) / direction[i]);
            }
        }
        faceAxis = VOXEL_AXES;
        distance = next;
    }
    if (outStatsOrNull != nullptr)
    {
        *outStatsOrNull = stats;
    }
    return false;
}
} // namespace ludus::graphics::renderer::internal
