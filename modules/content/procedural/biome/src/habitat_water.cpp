// WB08 water input: wet samples from a mask or the terrain's drainage, and the exact distance to the nearest one.
//
// Thanks to Pedro F. Felzenszwalb and Daniel P. Huttenlocher, "Distance Transforms of Sampled Functions", Theory of
// Computing 8 (2012), article 19, pp. 415-428 (https://doi.org/10.4086/toc.2012.v008a019), for the linear-time exact
// transform by lower envelopes of parabolas, applied here to columns and then rows with their own spacing.
#include <ludus/content/procedural/biome/habitat_plan.h>

#include "internal/habitat_layers.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;

/// Square metres in one hectare.
constexpr float64 SQUARE_METRES_PER_HECTARE = 10000.0;
/// Squared distance of a sample that no water reaches; larger than any squared distance on a terrain.
constexpr float64 NO_WATER_SQUARED = 1.0e30;

struct GridSize final
{
    usize Columns = 0;
    usize Rows = 0;
};

[[nodiscard]] GridSize GetGridSize(const TerrainSampleRegion& region) noexcept
{
    return
    {
        .Columns = static_cast<usize>(region.Maximum.X - region.Minimum.X) + 1,
        .Rows = static_cast<usize>(region.Maximum.Z - region.Minimum.Z) + 1,
    };
}

/// Working storage of one line of the transform.
struct TransformLine final
{
    Array<float64> Values;
    Array<usize> Vertices;     ///< Samples whose parabolas form the envelope.
    Array<float64> Boundaries; ///< Position where each parabola takes over from the previous one.

    [[nodiscard]] bool TryResize(usize count) noexcept
    {
        return Values.TryResize(count) == true && Vertices.TryResize(count) == true &&
               Boundaries.TryResize(count) == true;
    }
};

/// Replaces count values, offset by first and spaced by step, with the least of value + (spacing * distance)^2.
void TransformValues(usize first,
                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the stride, the count, then the spacing.
                     usize step,
                     usize count,
                     float64 spacingMetres,
                     TransformLine& inoutLine,
                     Array<float64>& inoutSquared) noexcept
{
    const float64 scale = spacingMetres * spacingMetres;
    usize envelope = 0;
    for (usize i = 0; i < count; ++i)
    {
        const float64 value = inoutSquared[first + i * step];
        inoutLine.Values[i] = value;
        if (value >= NO_WATER_SQUARED)
        {
            continue;
        }
        const float64 position = static_cast<float64>(i);
        float64 boundary = 0;
        while (envelope > 0)
        {
            const usize vertex = inoutLine.Vertices[envelope - 1];
            const float64 other = static_cast<float64>(vertex);
            boundary = ((value + scale * position * position) - (inoutLine.Values[vertex] + scale * other * other)) /
                       (2 * scale * (position - other));
            if (boundary > inoutLine.Boundaries[envelope - 1])
            {
                break;
            }
            --envelope;
        }
        inoutLine.Vertices[envelope] = i;
        inoutLine.Boundaries[envelope] = envelope == 0 ? -1.0 : boundary;
        ++envelope;
    }
    if (envelope == 0)
    {
        return;
    }
    usize current = 0;
    for (usize i = 0; i < count; ++i)
    {
        const float64 position = static_cast<float64>(i);
        while (current + 1 < envelope && inoutLine.Boundaries[current + 1] < position)
        {
            ++current;
        }
        const usize vertex = inoutLine.Vertices[current];
        const float64 distance = position - static_cast<float64>(vertex);
        inoutSquared[first + i * step] = inoutLine.Values[vertex] + scale * distance * distance;
    }
}
} // namespace

struct HabitatWaterAccess final
{
    [[nodiscard]] static HabitatStatus Build(const EnvironmentFieldSet& fieldSet,
                                             BorrowedView<const uint8> wetSamples,
                                             HabitatWater& outWater,
                                             HabitatFailure& outFailure) noexcept
    {
        const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
        HabitatWater water;
        water.mRegion = fieldSet.GetDomainRegion();
        const GridSize size = GetGridSize(water.mRegion);
        const usize count = size.Columns * size.Rows;
        Array<float64> squared;
        TransformLine line;
        if (squared.TryResize(count) == false || water.mDistancesMetres.TryResize(count) == false ||
            line.TryResize(math::Max(size.Columns, size.Rows)) == false)
        {
            return FailHabitatAllocation(outFailure);
        }
        for (usize i = 0; i < count; ++i)
        {
            const bool isWet = wetSamples[i] != 0;
            squared[i] = isWet == true ? 0 : NO_WATER_SQUARED;
            water.mWetSampleCount += isWet == true ? 1 : 0;
        }
        for (usize column = 0; column < size.Columns; ++column)
        {
            TransformValues(column,
                            size.Columns,
                            size.Rows,
                            static_cast<float64>(elevation.SpacingZMetres),
                            line,
                            squared);
        }
        for (usize row = 0; row < size.Rows; ++row)
        {
            TransformValues(row * size.Columns,
                            1,
                            size.Columns,
                            static_cast<float64>(elevation.SpacingXMetres),
                            line,
                            squared);
        }
        for (usize i = 0; i < count; ++i)
        {
            water.mDistancesMetres[i] = squared[i] >= NO_WATER_SQUARED ? HABITAT_NO_WATER_DISTANCE_METRES
                                                                       : static_cast<float32>(math::Sqrt(squared[i]));
        }
        outWater = foundation::Move(water);
        return HabitatStatus::Success;
    }
};

HabitatStatus TryBuildHabitatWater(const EnvironmentFieldSet& fieldSet,
                                   BorrowedView<const uint8> wetSamples,
                                   HabitatWater& outWater,
                                   HabitatFailure& outFailure) noexcept
{
    outFailure = {};
    if (fieldSet.HasTerrain() == false)
    {
        return FailHabitat(HabitatStatus::MissingRequiredSource,
                           "The fields hold no terrain.",
                           "Bind a terrain before measuring water.",
                           outFailure);
    }
    const GridSize size = GetGridSize(fieldSet.GetDomainRegion());
    if (wetSamples.IsValid() == false || wetSamples.GetSize() != size.Columns * size.Rows)
    {
        return FailHabitat(HabitatStatus::InvalidArgument,
                           "The water mask does not match the terrain.",
                           "Supply one byte for every sample of the complete terrain.",
                           outFailure);
    }
    return HabitatWaterAccess::Build(fieldSet, wetSamples, outWater, outFailure);
}

HabitatStatus TryBuildHabitatDrainageWater(const EnvironmentFieldSet& fieldSet,
                                           const HabitatDrainageWater& settings,
                                           HabitatWater& outWater,
                                           HabitatFailure& outFailure) noexcept
{
    outFailure = {};
    if (fieldSet.HasTerrain() == false || fieldSet.HasDrainage() == false)
    {
        return FailHabitat(HabitatStatus::MissingRequiredSource,
                           "The recipe finds water in the terrain's drainage, which has not been computed.",
                           "Build the fields with drainage enabled, or remove drainage_water.",
                           outFailure);
    }
    const TerrainSampleRegion region = fieldSet.GetGridRegion();
    const GridSize size = GetGridSize(region);
    const GridSize domain = GetGridSize(fieldSet.GetDomainRegion());
    if (size.Columns != domain.Columns || size.Rows != domain.Rows)
    {
        return FailHabitat(HabitatStatus::InsufficientSupport,
                           "The fields cover only a tile, but the nearest water may lie outside it.",
                           "Find water once from the fields of the complete terrain.",
                           outFailure);
    }
    const EnvironmentFieldDescriptor& elevation = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
    const float64 sampleHectares = static_cast<float64>(elevation.SpacingXMetres) *
                                   static_cast<float64>(elevation.SpacingZMetres) / SQUARE_METRES_PER_HECTARE;
    Array<uint8> wetSamples;
    if (wetSamples.TryResize(size.Columns * size.Rows) == false)
    {
        return FailHabitatAllocation(outFailure);
    }
    usize index = 0;
    for (int64 z = region.Minimum.Z; z <= region.Maximum.Z; ++z)
    {
        for (int64 x = region.Minimum.X; x <= region.Maximum.X; ++x)
        {
            const TerrainSampleAddress sample{ .X = x, .Z = z };
            EnvironmentScalarSample ground{};
            EnvironmentScalarSample filled{};
            EnvironmentScalarSample accumulation{};
            if (fieldSet.TryReadGridSampleScalar(EnvironmentFieldChannel::Elevation, sample, ground) !=
                    EnvironmentFieldStatus::Success ||
                fieldSet.TryReadGridSampleScalar(EnvironmentFieldChannel::DrainageFilledElevation, sample, filled) !=
                    EnvironmentFieldStatus::Success ||
                fieldSet.TryReadGridSampleScalar(EnvironmentFieldChannel::DrainageAccumulation, sample, accumulation) !=
                    EnvironmentFieldStatus::Success)
            {
                return FailHabitat(HabitatStatus::InvalidArgument,
                                   "The drainage of a sample cannot be read.",
                                   "Build the fields again.",
                                   outFailure);
            }
            const float64 depth = static_cast<float64>(filled.Value) - static_cast<float64>(ground.Value);
            const float64 upslopeHectares = static_cast<float64>(accumulation.Value) * sampleHectares;
            const bool isLake = settings.MinimumDepthMetres > 0 && depth >= settings.MinimumDepthMetres;
            const bool isStream =
                settings.MinimumUpslopeHectares > 0 && upslopeHectares >= settings.MinimumUpslopeHectares;
            wetSamples[index] = isLake == true || isStream == true ? 1 : 0;
            ++index;
        }
    }
    return HabitatWaterAccess::Build(fieldSet, wetSamples.AsView(), outWater, outFailure);
}
} // namespace ludus::content::procedural
