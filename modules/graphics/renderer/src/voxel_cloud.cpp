#include <ludus/graphics/renderer/voxel_cloud.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/half_float.h"
#include "internal/render_graph_atmosphere.h"

// Deterministic voxel cloud fixtures and their distance fields (VoxelCloudDescription).
//
// Thanks to Andrew Schneider, Nubis³: Methods (and Madness) to Model and Render Immersive Real-Time Voxel-Based
// Clouds, SIGGRAPH 2023 Advances in Real-Time Rendering in Games, pp. 80-119 and 155-169 of the slides: a voxel
// density field ray-marched with a precomputed distance field that places steps outside the cloud. Ludus keeps the
// field and the distance field but not Nubis's up-res noise, adaptive inner steps or jitter, and skips only steps the
// distance field proves empty. https://www.guerrilla-games.com/read/nubis-cubed
// Thanks to Pedro F. Felzenszwalb and Daniel P. Huttenlocher, Distance Transforms of Sampled Functions, Theory of
// Computing 8(19), 2012, pp. 415-428, for the exact separable squared Euclidean distance transform below.
// https://doi.org/10.4086/toc.2012.v008a019
// Thanks to Chris Wellons, Prospecting for Hash Functions (2018), for the lowbias32 hash of the erosion lattice.
// https://nullprogram.com/blog/2018/07/31/

namespace ludus::graphics::renderer
{
using namespace ludus::foundation;

namespace
{
/// One spherical puff of the cumulus fixture: centre and radius in voxels.
struct VoxelCloudPuff final
{
    float64 X = 0;
    float64 Y = 0;
    float64 Z = 0;
    float64 Radius = 0;
};

constexpr usize CUMULUS_PUFF_COUNT = 7;
// The tower: a broad body, two flanking lobes, two low lobes, a column and a turret near the top.
constexpr StaticArray<VoxelCloudPuff, CUMULUS_PUFF_COUNT> CUMULUS_PUFFS{{
    {32, 10, 32, 11},
    {24, 12, 30, 8},
    {40, 11, 34, 9},
    {28, 8, 40, 7},
    {42, 8, 24, 6},
    {32, 18, 28, 8},
    {34, 24, 30, 6},
}};
// Flat base in voxels above the box floor, and the height over which density rises above it.
constexpr float64 CUMULUS_BASE_VOXELS = 4;
constexpr float64 CUMULUS_BASE_RAMP_VOXELS = 2;
// Depth in voxels inside the puffs' union over which the shape reaches full density.
constexpr float64 CUMULUS_EDGE_VOXELS = 4;
// Erosion: value noise subtracts up to this much of the shape, which thins the edges and leaves the core dense.
constexpr float64 CUMULUS_EROSION = 0.45;
// Lattice cell of the erosion noise's first octave in voxels; the second octave halves it with half the weight.
constexpr float64 CUMULUS_NOISE_CELL_VOXELS = 6;
constexpr uint32 CUMULUS_NOISE_OCTAVES = 2;
// The one-voxel-thick shelf: layer, X and Z ranges in voxels (inclusive) and density.
constexpr uint32 SHELF_LAYER = 27;
constexpr uint32 SHELF_FIRST_X = 10;
constexpr uint32 SHELF_LAST_X = 53;
constexpr uint32 SHELF_FIRST_Z = 18;
constexpr uint32 SHELF_LAST_Z = 45;
constexpr float64 SHELF_DENSITY = 0.25;

// Quantization steps exact in half-float storage: density in [0, 1] and distances below 2048/16 voxels.
constexpr float64 DENSITY_STEPS = 1024;
constexpr float64 DISTANCE_STEPS = 16;
// Half precision represents every multiple of 1/16 below 2^11 / 16 exactly.
constexpr float64 HALF_EXACT_SIXTEENTHS = 2048;
static_assert(static_cast<float64>(VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS) * DISTANCE_STEPS < HALF_EXACT_SIXTEENTHS);
// Squared distance standing for "no occupied voxel on this line yet", above every real squared distance in the grid.
constexpr float64 UNREACHED_SQUARED_VOXELS = 16777216;

constexpr uint32 HASH_SHIFT_FIRST = 16;
constexpr uint32 HASH_SHIFT_SECOND = 15;
constexpr uint32 HASH_MULTIPLIER_FIRST = 0x7feb352dU;
constexpr uint32 HASH_MULTIPLIER_SECOND = 0x846ca68bU;
constexpr uint32 HASH_X = 0x8da6b343U;
constexpr uint32 HASH_Y = 0xcb1ab31fU;
constexpr uint32 HASH_Z = 0xd8163841U;
constexpr uint32 HASH_OCTAVE = 0x165667b1U;
constexpr uint32 HASH_VALUE_SHIFT = 8;
constexpr float64 HASH_VALUE_SCALE = 1.0 / 16777216.0;

uint32 MixHash(uint32 value) noexcept
{
    value ^= value >> HASH_SHIFT_FIRST;
    value *= HASH_MULTIPLIER_FIRST;
    value ^= value >> HASH_SHIFT_SECOND;
    value *= HASH_MULTIPLIER_SECOND;
    value ^= value >> HASH_SHIFT_FIRST;
    return value;
}

/// Value in [0, 1) of an erosion lattice point.
float64 HashLattice(int64 x, int64 y, int64 z, uint32 octave) noexcept
{
    const uint32 mixed = static_cast<uint32>(x) * HASH_X ^ static_cast<uint32>(y) * HASH_Y ^
                         static_cast<uint32>(z) * HASH_Z ^ octave * HASH_OCTAVE;
    return static_cast<float64>(MixHash(mixed) >> HASH_VALUE_SHIFT) * HASH_VALUE_SCALE;
}

/// Smoothstep 3t^2 - 2t^3 of a fraction in [0, 1].
float64 Smooth(float64 t) noexcept
{
    constexpr float64 SQUARE_WEIGHT = 3;
    return t * t * (SQUARE_WEIGHT - 2 * t);
}

float64 Lerp(float64 a, float64 b, float64 t) noexcept
{
    return a + (b - a) * t;
}

/// Trilinear value noise with smoothstep weights, in [0, 1), at a point in lattice cells.
float64 SampleValueNoise(math::Vector3d positionCells, uint32 octave) noexcept
{
    const float64 floorX = math::Floor(positionCells.X);
    const float64 floorY = math::Floor(positionCells.Y);
    const float64 floorZ = math::Floor(positionCells.Z);
    const int64 x = static_cast<int64>(floorX);
    const int64 y = static_cast<int64>(floorY);
    const int64 z = static_cast<int64>(floorZ);
    const float64 u = Smooth(positionCells.X - floorX);
    const float64 v = Smooth(positionCells.Y - floorY);
    const float64 w = Smooth(positionCells.Z - floorZ);
    const auto row = [&](int64 dy, int64 dz) noexcept {
        return Lerp(HashLattice(x, y + dy, z + dz, octave), HashLattice(x + 1, y + dy, z + dz, octave), u);
    };
    return Lerp(Lerp(row(0, 0), row(1, 0), v), Lerp(row(0, 1), row(1, 1), v), w);
}

float64 EvaluateCumulusDensity(uint32 x, uint32 y, uint32 z) noexcept
{
    const math::Vector3d centerVoxels{static_cast<float64>(x) + 0.5,
                                      static_cast<float64>(y) + 0.5,
                                      static_cast<float64>(z) + 0.5};
    if (y == SHELF_LAYER && x >= SHELF_FIRST_X && x <= SHELF_LAST_X && z >= SHELF_FIRST_Z && z <= SHELF_LAST_Z)
    {
        return SHELF_DENSITY;
    }
    if (centerVoxels.Y < CUMULUS_BASE_VOXELS)
    {
        return 0;
    }
    // Signed distance in voxels to the union of the puffs, negative inside.
    float64 distance = UNREACHED_SQUARED_VOXELS;
    for (const VoxelCloudPuff& puff : CUMULUS_PUFFS)
    {
        const math::Vector3d offset = centerVoxels - math::Vector3d{puff.X, puff.Y, puff.Z};
        distance = math::Min(distance, math::Sqrt(math::Dot(offset, offset)) - puff.Radius);
    }
    const float64 shape = math::Clamp(-distance / CUMULUS_EDGE_VOXELS, 0.0, 1.0) *
                          math::Clamp((centerVoxels.Y - CUMULUS_BASE_VOXELS) / CUMULUS_BASE_RAMP_VOXELS, 0.0, 1.0);
    if (shape <= 0)
    {
        return 0;
    }
    float64 noise = 0;
    float64 weight = 1;
    float64 weightSum = 0;
    float64 cellVoxels = CUMULUS_NOISE_CELL_VOXELS;
    for (uint32 octave = 0; octave < CUMULUS_NOISE_OCTAVES; ++octave)
    {
        noise += weight * SampleValueNoise(centerVoxels * (1 / cellVoxels), octave);
        weightSum += weight;
        weight *= 0.5;
        cellVoxels *= 0.5;
    }
    noise /= weightSum;
    return math::Clamp((shape - CUMULUS_EROSION * noise) / (1 - CUMULUS_EROSION), 0.0, 1.0);
}

/// One axis-aligned line of the grid: count samples starting at index first, stride apart.
struct VoxelLine
{
    usize First = 0;
    usize Stride = 1;
    usize Count = 0;
};

/// Felzenszwalb and Huttenlocher's lower envelope of parabolas: outDistance[q] = min over p of (q - p)^2 + f[p] for
/// the samples of line, read and written through squared.
void TransformLine(BorrowedView<float32> squared, const VoxelLine& line) noexcept
{
    const usize first = line.First;
    const usize stride = line.Stride;
    const usize count = line.Count;
    constexpr usize LINE_CAPACITY = 64;
    static_assert(VOXEL_CLOUD_COUNT_X <= LINE_CAPACITY && VOXEL_CLOUD_COUNT_Y <= LINE_CAPACITY &&
                  VOXEL_CLOUD_COUNT_Z <= LINE_CAPACITY);
    StaticArray<float64, LINE_CAPACITY> values{};
    StaticArray<usize, LINE_CAPACITY> parabolas{};
    StaticArray<float64, LINE_CAPACITY + 1> boundaries{};
    for (usize q = 0; q < count; ++q)
    {
        values[q] = static_cast<float64>(squared[first + q * stride]);
    }
    constexpr float64 UNBOUNDED = 1e30;
    usize k = 0;
    parabolas[0] = 0;
    boundaries[0] = -UNBOUNDED;
    boundaries[1] = UNBOUNDED;
    const auto intersect = [&values](usize q, usize p) noexcept {
        const float64 fq = values[q] + static_cast<float64>(q * q);
        const float64 fp = values[p] + static_cast<float64>(p * p);
        return (fq - fp) / (2 * (static_cast<float64>(q) - static_cast<float64>(p)));
    };
    for (usize q = 1; q < count; ++q)
    {
        // boundaries[0] lies below every crossing of these bounded values, so the loop stops at k = 0.
        float64 crossing = intersect(q, parabolas[k]);
        while (crossing <= boundaries[k])
        {
            --k;
            crossing = intersect(q, parabolas[k]);
        }
        ++k;
        parabolas[k] = q;
        boundaries[k] = crossing;
        boundaries[k + 1] = UNBOUNDED;
    }
    k = 0;
    for (usize q = 0; q < count; ++q)
    {
        while (boundaries[k + 1] < static_cast<float64>(q))
        {
            ++k;
        }
        const float64 offset = static_cast<float64>(q) - static_cast<float64>(parabolas[k]);
        squared[first + q * stride] =
            static_cast<float32>(math::Min(offset * offset + values[parabolas[k]], UNREACHED_SQUARED_VOXELS));
    }
}
} // namespace

bool BuildVoxelCloudField(VoxelCloudFixture fixture,
                          BorrowedView<float32> outDensity,
                          BorrowedView<float32> outDistanceVoxels) noexcept
{
    if (fixture != VoxelCloudFixture::Cumulus || outDensity.GetSize() != VOXEL_CLOUD_VOXEL_COUNT ||
        outDistanceVoxels.GetSize() != VOXEL_CLOUD_VOXEL_COUNT)
    {
        return false;
    }
    for (uint32 y = 0; y < VOXEL_CLOUD_COUNT_Y; ++y)
    {
        for (uint32 z = 0; z < VOXEL_CLOUD_COUNT_Z; ++z)
        {
            for (uint32 x = 0; x < VOXEL_CLOUD_COUNT_X; ++x)
            {
                const usize index = GetVoxelCloudIndex(x, y, z);
                const float64 density =
                    math::Floor(EvaluateCumulusDensity(x, y, z) * DENSITY_STEPS + 0.5) / DENSITY_STEPS;
                outDensity[index] = static_cast<float32>(density);
                // Squared distances stay exact integers in float32 below UNREACHED_SQUARED_VOXELS (2^24).
                outDistanceVoxels[index] = density > 0 ? 0.0F : static_cast<float32>(UNREACHED_SQUARED_VOXELS);
            }
        }
    }
    // Separable passes along X, Z and Y give the exact squared distance between voxel centres.
    for (uint32 y = 0; y < VOXEL_CLOUD_COUNT_Y; ++y)
    {
        for (uint32 z = 0; z < VOXEL_CLOUD_COUNT_Z; ++z)
        {
            TransformLine(outDistanceVoxels,
                          VoxelLine{ .First = GetVoxelCloudIndex(0, y, z), .Stride = 1, .Count = VOXEL_CLOUD_COUNT_X });
        }
    }
    for (uint32 y = 0; y < VOXEL_CLOUD_COUNT_Y; ++y)
    {
        for (uint32 x = 0; x < VOXEL_CLOUD_COUNT_X; ++x)
        {
            TransformLine(outDistanceVoxels,
                          VoxelLine
                          {
                              .First = GetVoxelCloudIndex(x, y, 0),
                              .Stride = VOXEL_CLOUD_COUNT_X,
                              .Count = VOXEL_CLOUD_COUNT_Z,
                          });
        }
    }
    constexpr usize LAYER_STRIDE = usize{VOXEL_CLOUD_COUNT_X} * VOXEL_CLOUD_COUNT_Z;
    for (uint32 z = 0; z < VOXEL_CLOUD_COUNT_Z; ++z)
    {
        for (uint32 x = 0; x < VOXEL_CLOUD_COUNT_X; ++x)
        {
            TransformLine(outDistanceVoxels,
                          VoxelLine
                          {
                              .First = GetVoxelCloudIndex(x, 0, z),
                              .Stride = LAYER_STRIDE,
                              .Count = VOXEL_CLOUD_COUNT_Y,
                          });
        }
    }
    constexpr float64 MAXIMUM_DISTANCE = static_cast<float64>(VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS);
    for (usize index = 0; index < VOXEL_CLOUD_VOXEL_COUNT; ++index)
    {
        const float64 squared = static_cast<float64>(outDistanceVoxels[index]);
        const float64 distance =
            squared >= UNREACHED_SQUARED_VOXELS
                ? MAXIMUM_DISTANCE
                : math::Min(math::Floor(math::Sqrt(squared) * DISTANCE_STEPS) / DISTANCE_STEPS, MAXIMUM_DISTANCE);
        outDistanceVoxels[index] = static_cast<float32>(distance);
    }
    return true;
}

namespace internal
{
bool TryEncodeVoxelCloudAtlas(VoxelCloudFixture fixture, BorrowedView<uint8> outBytes) noexcept
{
    if (outBytes.GetSize() != VOXEL_CLOUD_ATLAS_BYTES)
    {
        return false;
    }
    Array<float32> density;
    Array<float32> distance;
    if (density.TryResize(VOXEL_CLOUD_VOXEL_COUNT) == false || distance.TryResize(VOXEL_CLOUD_VOXEL_COUNT) == false ||
        BuildVoxelCloudField(fixture,
                             {density.GetData(), density.GetSize()},
                             {distance.GetData(), distance.GetSize()}) == false)
    {
        return false;
    }
    constexpr uint32 SLICES_PER_ROW = LUDUS_VOXEL_CLOUD_ATLAS_SLICES_PER_ROW;
    constexpr usize CHANNEL_BYTES = sizeof(uint16);
    constexpr usize ATLAS_CHANNELS = VOXEL_CLOUD_ATLAS_TEXEL_BYTES / CHANNEL_BYTES;
    const uint16 one = EncodeHalf(1);
    for (uint32 y = 0; y < VOXEL_CLOUD_COUNT_Y; ++y)
    {
        for (uint32 z = 0; z < VOXEL_CLOUD_COUNT_Z; ++z)
        {
            for (uint32 x = 0; x < VOXEL_CLOUD_COUNT_X; ++x)
            {
                const usize index = GetVoxelCloudIndex(x, y, z);
                const usize column = usize{y % SLICES_PER_ROW} * VOXEL_CLOUD_COUNT_X + x;
                const usize row = usize{y / SLICES_PER_ROW} * VOXEL_CLOUD_COUNT_Z + z;
                const usize offset = row * VOXEL_CLOUD_ATLAS_ROW_BYTES + column * VOXEL_CLOUD_ATLAS_TEXEL_BYTES;
                const StaticArray<uint16, ATLAS_CHANNELS> channels{
                    {EncodeHalf(density[index]), EncodeHalf(distance[index]), 0, one}};
                for (usize channel = 0; channel < channels.GetSize(); ++channel)
                {
                    static_cast<void>(TryWriteLittleEndian(
                        channels[channel],
                        {outBytes.GetDataOrNull() + offset + channel * CHANNEL_BYTES, CHANNEL_BYTES}));
                }
            }
        }
    }
    return true;
}
} // namespace internal
} // namespace ludus::graphics::renderer
