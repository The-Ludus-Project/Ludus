// Serial reference kernels for terrain aspect, curvature, local relief and static
// reference exposure; see terrain_fields.h for contracts and conventions shared
// with #3067 and environment generation (EG0).
//
// Thanks to Lyle W. Zevenbergen and Colin R. Thorne, "Quantitative Analysis of
// Land Surface Topography", Earth Surface Processes and Landforms 12(1), pp. 47-56,
// 1987 (https://doi.org/10.1002/esp.3290120107), and Igor V. Florinsky, "Accuracy
// of Local Topographic Variables Derived from Digital Elevation Models",
// International Journal of Geographical Information Science 12(1), pp. 47-61, 1998
// (https://doi.org/10.1080/136588198242003), for differential-geometric surface
// derivatives and curvature formulations. Thanks to Andrew D. Weiss, "Topographic
// Position and Landforms Analysis", ESRI User Conference, 2001, for neighborhood
// topographic position (local relief relative to surrounding mean elevation).
// Thanks to Jeff Dozier and James Frew, "Rapid Calculation of Terrain Parameters
// for Radiation Modeling from Digital Elevation Data", IEEE Transactions on
// Geoscience and Remote Sensing 28(5), pp. 963-969, 1990
// (https://doi.org/10.1109/36.58986), for directional incidence and horizon
// shadowing over gridded elevation models. No source code is copied from these works.

#include <ludus/content/terrain/terrain_fields.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::terrain
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::math::Vector3d;

constexpr uint32 MINIMUM_QUADRATIC_AXIS_SAMPLES = 3;
constexpr uint32 EXPOSURE_NORMAL_HALO_SAMPLES = 1;

struct GridCoordinate final
{
    uint32 X = 0;
    uint32 Z = 0;
};

struct FirstPartials final
{
    float64 GradientX = 0.0;
    float64 GradientZ = 0.0;
};

struct SecondPartials final
{
    float64 SecondX = 0.0;
    float64 SecondZ = 0.0;
    float64 MixedXZ = 0.0;
};

struct CeilSampleQuery final
{
    float64 DistanceMetres = 0.0;
    float64 SpacingMetres = 1.0;
    uint32 MaximumSamples = 0;
};

[[nodiscard]] bool AreAllFinite(BorrowedView<const float32> values) noexcept
{
    for (usize index = 0; index < values.GetSize(); ++index)
    {
        if (math::IsFinite(values[index]) == false)
        {
            return false;
        }
    }
    return true;
}

template <typename ElementType>
[[nodiscard]] bool HoldsOnePerSample(BorrowedView<ElementType> view, usize samples) noexcept
{
    return view.IsValid() == true && view.GetSize() == samples;
}

[[nodiscard]] float64
ReadElevation(const TerrainFieldGrid& grid, BorrowedView<const float32> elevationMetres, uint32 x, uint32 z) noexcept
{
    return static_cast<float64>(elevationMetres[(static_cast<usize>(z) * grid.Columns) + x]);
}

/// First partial derivatives dh/dx and dh/dz at point in binary64, matching TryComputeTerrainSlope.
[[nodiscard]] FirstPartials ComputeFirstPartials(const TerrainFieldGrid& grid,
                                                 BorrowedView<const float32> elevationMetres,
                                                 GridCoordinate point) noexcept
{
    const uint32 previousX = point.X == 0 ? point.X : point.X - 1;
    const uint32 nextX = math::Min(point.X + 1, grid.Columns - 1);
    const uint32 previousZ = point.Z == 0 ? point.Z : point.Z - 1;
    const uint32 nextZ = math::Min(point.Z + 1, grid.Rows - 1);
    const float64 runX = static_cast<float64>(nextX - previousX) * static_cast<float64>(grid.SpacingXMetres);
    const float64 runZ = static_cast<float64>(nextZ - previousZ) * static_cast<float64>(grid.SpacingZMetres);
    const float64 riseX =
        ReadElevation(grid, elevationMetres, nextX, point.Z) - ReadElevation(grid, elevationMetres, previousX, point.Z);
    const float64 riseZ =
        ReadElevation(grid, elevationMetres, point.X, nextZ) - ReadElevation(grid, elevationMetres, point.X, previousZ);
    return { .GradientX = riseX / runX, .GradientZ = riseZ / runZ };
}

/// Second partial derivatives d2h/dx2, d2h/dz2 and d2h/dxdz at point in binary64.
[[nodiscard]] SecondPartials ComputeSecondPartials(const TerrainFieldGrid& grid,
                                                   BorrowedView<const float32> elevationMetres,
                                                   GridCoordinate point) noexcept
{
    SecondPartials partials;
    const float64 spacingX = static_cast<float64>(grid.SpacingXMetres);
    const float64 spacingZ = static_cast<float64>(grid.SpacingZMetres);
    if (grid.Columns >= MINIMUM_QUADRATIC_AXIS_SAMPLES)
    {
        uint32 centerX = point.X;
        if (point.X == 0)
        {
            centerX = 1;
        }
        else if (point.X + 1 == grid.Columns)
        {
            centerX = grid.Columns - 2;
        }
        const float64 left = ReadElevation(grid, elevationMetres, centerX - 1, point.Z);
        const float64 middle = ReadElevation(grid, elevationMetres, centerX, point.Z);
        const float64 right = ReadElevation(grid, elevationMetres, centerX + 1, point.Z);
        partials.SecondX = (right - (2.0 * middle) + left) / (spacingX * spacingX);
    }

    if (grid.Rows >= MINIMUM_QUADRATIC_AXIS_SAMPLES)
    {
        uint32 centerZ = point.Z;
        if (point.Z == 0)
        {
            centerZ = 1;
        }
        else if (point.Z + 1 == grid.Rows)
        {
            centerZ = grid.Rows - 2;
        }
        const float64 back = ReadElevation(grid, elevationMetres, point.X, centerZ - 1);
        const float64 middle = ReadElevation(grid, elevationMetres, point.X, centerZ);
        const float64 front = ReadElevation(grid, elevationMetres, point.X, centerZ + 1);
        partials.SecondZ = (front - (2.0 * middle) + back) / (spacingZ * spacingZ);
    }

    const uint32 previousX = point.X == 0 ? point.X : point.X - 1;
    const uint32 nextX = math::Min(point.X + 1, grid.Columns - 1);
    const uint32 previousZ = point.Z == 0 ? point.Z : point.Z - 1;
    const uint32 nextZ = math::Min(point.Z + 1, grid.Rows - 1);
    const float64 runX = static_cast<float64>(nextX - previousX) * spacingX;
    const float64 runZ = static_cast<float64>(nextZ - previousZ) * spacingZ;
    const float64 northDifference = ReadElevation(grid, elevationMetres, nextX, previousZ) -
                                    ReadElevation(grid, elevationMetres, previousX, previousZ);
    const float64 southDifference =
        ReadElevation(grid, elevationMetres, nextX, nextZ) - ReadElevation(grid, elevationMetres, previousX, nextZ);
    partials.MixedXZ = (southDifference - northDifference) / (runX * runZ);
    return partials;
}

/// Bilinearly sample elevation in continuous grid coordinates inside [0, Columns-1] x [0, Rows-1].
[[nodiscard]] float64 SampleElevationBilinear(const TerrainFieldGrid& grid,
                                              BorrowedView<const float32> elevationMetres,
                                              float64 gridX,
                                              float64 gridZ) noexcept
{
    const float64 clampedX = math::Clamp(gridX, 0.0, static_cast<float64>(grid.Columns - 1));
    const float64 clampedZ = math::Clamp(gridZ, 0.0, static_cast<float64>(grid.Rows - 1));
    const uint32 x0 = static_cast<uint32>(math::Floor(clampedX));
    const uint32 z0 = static_cast<uint32>(math::Floor(clampedZ));
    const uint32 x1 = math::Min(x0 + 1, grid.Columns - 1);
    const uint32 z1 = math::Min(z0 + 1, grid.Rows - 1);
    const float64 fractionX = clampedX - static_cast<float64>(x0);
    const float64 fractionZ = clampedZ - static_cast<float64>(z0);
    const float64 h00 = ReadElevation(grid, elevationMetres, x0, z0);
    const float64 h10 = ReadElevation(grid, elevationMetres, x1, z0);
    const float64 h01 = ReadElevation(grid, elevationMetres, x0, z1);
    const float64 h11 = ReadElevation(grid, elevationMetres, x1, z1);
    const float64 top = math::Lerp(h00, h10, fractionX);
    const float64 bottom = math::Lerp(h01, h11, fractionX);
    return math::Lerp(top, bottom, fractionZ);
}

[[nodiscard]] bool TryComputeCeilSamples(CeilSampleQuery query, uint32& outSamples) noexcept
{
    const float64 ratio = query.DistanceMetres / query.SpacingMetres;
    if (math::IsFinite(ratio) == false || ratio < 0.0)
    {
        return false;
    }
    const float64 ceiled = math::Ceil(ratio);
    if (math::IsFinite(ceiled) == false || ceiled > static_cast<float64>(query.MaximumSamples))
    {
        return false;
    }
    outSamples = static_cast<uint32>(ceiled);
    return true;
}
} // namespace

Vector3d ComputeTerrainCompassDirectionWorld(float64 azimuthRadians) noexcept
{
    return {math::Sin(azimuthRadians), 0.0, -math::Cos(azimuthRadians)};
}

TerrainFieldStatus TryComputeTerrainAspect(const TerrainFieldGrid& grid,
                                           BorrowedView<const float32> elevationMetres,
                                           const TerrainAspectParameters& parameters,
                                           BorrowedView<TerrainAspectSample> outAspect) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainFieldStatus::InvalidGrid;
    }
    const usize samples = GetTerrainSampleCount(grid);
    if (HoldsOnePerSample(elevationMetres, samples) == false || HoldsOnePerSample(outAspect, samples) == false)
    {
        return TerrainFieldStatus::InvalidStorage;
    }
    if (math::IsFinite(parameters.MinimumSlope) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }
    if (parameters.MinimumSlope < 0)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    if (AreAllFinite(elevationMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }

    Array<TerrainAspectSample> aspectScratch;
    if (aspectScratch.TryResize(samples) == false)
    {
        return TerrainFieldStatus::AllocationFailed;
    }

    const float64 minimumSlope = static_cast<float64>(parameters.MinimumSlope);
    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        for (uint32 x = 0; x < grid.Columns; ++x)
        {
            const FirstPartials first = ComputeFirstPartials(grid, elevationMetres, { .X = x, .Z = z });
            const float64 gradientX = first.GradientX;
            const float64 gradientZ = first.GradientZ;
            const float64 slope = math::Sqrt((gradientX * gradientX) + (gradientZ * gradientZ));
            if (math::IsFinite(slope) == false)
            {
                return TerrainFieldStatus::InvalidArgument;
            }
            TerrainAspectSample result;
            if (slope > minimumSlope)
            {
                // Downhill horizontal vector is (-gradientX, -gradientZ).
                // World East is +X and World North is -Z, so east = -gradientX and north = +gradientZ.
                float64 radians = math::Atan2(-gradientX, gradientZ);
                if (radians < 0.0)
                {
                    radians += math::kTau;
                }
                if (radians >= math::kTau || radians == 0.0)
                {
                    radians = 0.0;
                }
                float32 narrowedRadians = 0;
                if (math::TryConvertToFloat32(radians, narrowedRadians) == false)
                {
                    return TerrainFieldStatus::InvalidArgument;
                }
                if (narrowedRadians >= math::kTauF || narrowedRadians == 0)
                {
                    narrowedRadians = 0;
                }
                result.Radians = narrowedRadians;
                result.IsDefined = true;
            }
            aspectScratch[(static_cast<usize>(z) * grid.Columns) + x] = result;
        }
    }

    for (usize sample = 0; sample < samples; ++sample)
    {
        outAspect[sample] = aspectScratch[sample];
    }
    return TerrainFieldStatus::Success;
}

TerrainFieldStatus TryComputeTerrainCurvature(const TerrainFieldGrid& grid,
                                              BorrowedView<const float32> elevationMetres,
                                              const TerrainCurvatureParameters& parameters,
                                              BorrowedView<TerrainCurvatureSample> outCurvature) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainFieldStatus::InvalidGrid;
    }
    const usize samples = GetTerrainSampleCount(grid);
    if (HoldsOnePerSample(elevationMetres, samples) == false || HoldsOnePerSample(outCurvature, samples) == false)
    {
        return TerrainFieldStatus::InvalidStorage;
    }
    if (math::IsFinite(parameters.MinimumSlope) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }
    if (parameters.MinimumSlope < 0)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    if (AreAllFinite(elevationMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }

    Array<TerrainCurvatureSample> curvatureScratch;
    if (curvatureScratch.TryResize(samples) == false)
    {
        return TerrainFieldStatus::AllocationFailed;
    }

    const float64 minimumSlope = static_cast<float64>(parameters.MinimumSlope);
    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        for (uint32 x = 0; x < grid.Columns; ++x)
        {
            const FirstPartials first = ComputeFirstPartials(grid, elevationMetres, { .X = x, .Z = z });
            const float64 gradientX = first.GradientX;
            const float64 gradientZ = first.GradientZ;
            const SecondPartials second = ComputeSecondPartials(grid, elevationMetres, { .X = x, .Z = z });
            const float64 secondX = second.SecondX;
            const float64 secondZ = second.SecondZ;
            const float64 mixedXZ = second.MixedXZ;

            const float64 gradientXSquared = gradientX * gradientX;
            const float64 gradientZSquared = gradientZ * gradientZ;
            const float64 slopeSquared = gradientXSquared + gradientZSquared;
            const float64 slope = math::Sqrt(slopeSquared);
            const float64 onePlusSlopeSquared = 1.0 + slopeSquared;
            const float64 normalLength = math::Sqrt(onePlusSlopeSquared);
            const float64 normalLengthCubed = onePlusSlopeSquared * normalLength;

            // Positive mean curvature corresponds to convex-upward topography (ridges/crests).
            const float64 meanNumerator = ((1.0 + gradientZSquared) * secondX) -
                                          (2.0 * gradientX * gradientZ * mixedXZ) +
                                          ((1.0 + gradientXSquared) * secondZ);
            const float64 meanCurvature = -0.5 * meanNumerator / normalLengthCubed;

            float64 profileCurvature = 0.0;
            float64 tangentialCurvature = 0.0;
            if (slope > minimumSlope)
            {
                const float64 profileNumerator = (gradientXSquared * secondX) +
                                                 (2.0 * gradientX * gradientZ * mixedXZ) + (gradientZSquared * secondZ);
                const float64 tangentialNumerator = (gradientZSquared * secondX) -
                                                    (2.0 * gradientX * gradientZ * mixedXZ) +
                                                    (gradientXSquared * secondZ);
                profileCurvature = -profileNumerator / (slopeSquared * normalLengthCubed);
                tangentialCurvature = -tangentialNumerator / (slopeSquared * normalLength);
            }

            TerrainCurvatureSample sample;
            if (math::TryConvertToFloat32(meanCurvature, sample.MeanPerMetre) == false ||
                math::TryConvertToFloat32(profileCurvature, sample.ProfilePerMetre) == false ||
                math::TryConvertToFloat32(tangentialCurvature, sample.TangentialPerMetre) == false)
            {
                return TerrainFieldStatus::InvalidArgument;
            }
            if (sample.MeanPerMetre == 0)
            {
                sample.MeanPerMetre = 0;
            }
            if (sample.ProfilePerMetre == 0)
            {
                sample.ProfilePerMetre = 0;
            }
            if (sample.TangentialPerMetre == 0)
            {
                sample.TangentialPerMetre = 0;
            }
            curvatureScratch[(static_cast<usize>(z) * grid.Columns) + x] = sample;
        }
    }

    for (usize sample = 0; sample < samples; ++sample)
    {
        outCurvature[sample] = curvatureScratch[sample];
    }
    return TerrainFieldStatus::Success;
}

TerrainFieldStatus TryGetTerrainLocalReliefHaloSamples(const TerrainFieldGrid& grid,
                                                       const TerrainLocalReliefParameters& parameters,
                                                       uint32& outHaloX,
                                                       uint32& outHaloZ) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainFieldStatus::InvalidGrid;
    }
    if (math::IsFinite(parameters.RadiusMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }
    if (parameters.RadiusMetres <= 0)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    uint32 haloX = 0;
    uint32 haloZ = 0;
    if (TryComputeCeilSamples(
            {
                .DistanceMetres = static_cast<float64>(parameters.RadiusMetres),
                .SpacingMetres = static_cast<float64>(grid.SpacingXMetres),
                .MaximumSamples = MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES,
            },
            haloX) == false ||
        TryComputeCeilSamples(
            {
                .DistanceMetres = static_cast<float64>(parameters.RadiusMetres),
                .SpacingMetres = static_cast<float64>(grid.SpacingZMetres),
                .MaximumSamples = MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES,
            },
            haloZ) == false)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    outHaloX = haloX;
    outHaloZ = haloZ;
    return TerrainFieldStatus::Success;
}

TerrainFieldStatus TryComputeTerrainLocalRelief(const TerrainFieldGrid& grid,
                                                BorrowedView<const float32> elevationMetres,
                                                const TerrainLocalReliefParameters& parameters,
                                                BorrowedView<TerrainLocalReliefSample> outLocalRelief) noexcept
{
    uint32 haloX = 0;
    uint32 haloZ = 0;
    const TerrainFieldStatus haloStatus = TryGetTerrainLocalReliefHaloSamples(grid, parameters, haloX, haloZ);
    if (haloStatus != TerrainFieldStatus::Success)
    {
        return haloStatus;
    }
    const usize samples = GetTerrainSampleCount(grid);
    if (HoldsOnePerSample(elevationMetres, samples) == false || HoldsOnePerSample(outLocalRelief, samples) == false)
    {
        return TerrainFieldStatus::InvalidStorage;
    }
    if (AreAllFinite(elevationMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }

    Array<TerrainLocalReliefSample> reliefScratch;
    if (reliefScratch.TryResize(samples) == false)
    {
        return TerrainFieldStatus::AllocationFailed;
    }

    const float64 radiusMetres = static_cast<float64>(parameters.RadiusMetres);
    const float64 radiusSquared = radiusMetres * radiusMetres;
    const float64 spacingX = static_cast<float64>(grid.SpacingXMetres);
    const float64 spacingZ = static_cast<float64>(grid.SpacingZMetres);

    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        const uint32 minimumZ = z > haloZ ? z - haloZ : 0;
        const uint32 maximumZ = math::Min(z + haloZ, grid.Rows - 1);
        for (uint32 x = 0; x < grid.Columns; ++x)
        {
            const uint32 minimumX = x > haloX ? x - haloX : 0;
            const uint32 maximumX = math::Min(x + haloX, grid.Columns - 1);
            const float64 centerElevation = ReadElevation(grid, elevationMetres, x, z);

            float64 sumElevation = 0.0;
            float64 minimumElevation = centerElevation;
            float64 maximumElevation = centerElevation;
            uint64 count = 0;
            for (uint32 neighbourZ = minimumZ; neighbourZ <= maximumZ; ++neighbourZ)
            {
                const float64 deltaZMetres = (static_cast<float64>(neighbourZ) - static_cast<float64>(z)) * spacingZ;
                const float64 deltaZSquared = deltaZMetres * deltaZMetres;
                for (uint32 neighbourX = minimumX; neighbourX <= maximumX; ++neighbourX)
                {
                    const float64 deltaXMetres =
                        (static_cast<float64>(neighbourX) - static_cast<float64>(x)) * spacingX;
                    if ((deltaXMetres * deltaXMetres) + deltaZSquared > radiusSquared)
                    {
                        continue;
                    }
                    const float64 value = ReadElevation(grid, elevationMetres, neighbourX, neighbourZ);
                    sumElevation += value;
                    minimumElevation = math::Min(minimumElevation, value);
                    maximumElevation = math::Max(maximumElevation, value);
                    ++count;
                }
            }

            const float64 meanElevation = sumElevation / static_cast<float64>(count);
            const float64 relativeElevation = centerElevation - meanElevation;
            const float64 spanElevation = maximumElevation - minimumElevation;

            TerrainLocalReliefSample sample;
            if (math::TryConvertToFloat32(relativeElevation, sample.RelativeElevationMetres) == false ||
                math::TryConvertToFloat32(spanElevation, sample.ElevationSpanMetres) == false)
            {
                return TerrainFieldStatus::InvalidArgument;
            }
            if (sample.RelativeElevationMetres == 0)
            {
                sample.RelativeElevationMetres = 0;
            }
            if (sample.ElevationSpanMetres == 0)
            {
                sample.ElevationSpanMetres = 0;
            }
            reliefScratch[(static_cast<usize>(z) * grid.Columns) + x] = sample;
        }
    }

    for (usize sample = 0; sample < samples; ++sample)
    {
        outLocalRelief[sample] = reliefScratch[sample];
    }
    return TerrainFieldStatus::Success;
}

TerrainFieldStatus TryGetTerrainExposureHaloSamples(const TerrainFieldGrid& grid,
                                                    const TerrainExposureParameters& parameters,
                                                    uint32& outHaloX,
                                                    uint32& outHaloZ) noexcept
{
    if (IsTerrainFieldGridValid(grid) == false)
    {
        return TerrainFieldStatus::InvalidGrid;
    }
    if (math::IsFinite(parameters.AzimuthRadians) == false || math::IsFinite(parameters.ElevationRadians) == false ||
        math::IsFinite(parameters.HorizonSearchDistanceMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }
    if (parameters.ElevationRadians < 0 || parameters.ElevationRadians > math::kHalfPiF ||
        parameters.HorizonSearchDistanceMetres < 0)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    if (parameters.HorizonSearchDistanceMetres == 0)
    {
        outHaloX = EXPOSURE_NORMAL_HALO_SAMPLES;
        outHaloZ = EXPOSURE_NORMAL_HALO_SAMPLES;
        return TerrainFieldStatus::Success;
    }

    const float64 distance = static_cast<float64>(parameters.HorizonSearchDistanceMetres);
    const float64 minimumSpacing =
        math::Min(static_cast<float64>(grid.SpacingXMetres), static_cast<float64>(grid.SpacingZMetres));
    uint32 stepCount = 0;
    if (TryComputeCeilSamples(
            {
                .DistanceMetres = distance,
                .SpacingMetres = minimumSpacing,
                .MaximumSamples = MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES,
            },
            stepCount) == false)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    uint32 horizonHaloX = 0;
    uint32 horizonHaloZ = 0;
    if (TryComputeCeilSamples(
            {
                .DistanceMetres = distance,
                .SpacingMetres = static_cast<float64>(grid.SpacingXMetres),
                .MaximumSamples = MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES,
            },
            horizonHaloX) == false ||
        TryComputeCeilSamples(
            {
                .DistanceMetres = distance,
                .SpacingMetres = static_cast<float64>(grid.SpacingZMetres),
                .MaximumSamples = MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES,
            },
            horizonHaloZ) == false)
    {
        return TerrainFieldStatus::InvalidArgument;
    }
    outHaloX = math::Max(EXPOSURE_NORMAL_HALO_SAMPLES, horizonHaloX);
    outHaloZ = math::Max(EXPOSURE_NORMAL_HALO_SAMPLES, horizonHaloZ);
    return TerrainFieldStatus::Success;
}

TerrainFieldStatus TryComputeTerrainExposure(const TerrainFieldGrid& grid,
                                             BorrowedView<const float32> elevationMetres,
                                             const TerrainExposureParameters& parameters,
                                             BorrowedView<float32> outExposure) noexcept
{
    uint32 haloX = 0;
    uint32 haloZ = 0;
    const TerrainFieldStatus haloStatus = TryGetTerrainExposureHaloSamples(grid, parameters, haloX, haloZ);
    if (haloStatus != TerrainFieldStatus::Success)
    {
        return haloStatus;
    }
    const usize samples = GetTerrainSampleCount(grid);
    if (HoldsOnePerSample(elevationMetres, samples) == false || HoldsOnePerSample(outExposure, samples) == false)
    {
        return TerrainFieldStatus::InvalidStorage;
    }
    if (AreAllFinite(elevationMetres) == false)
    {
        return TerrainFieldStatus::NonFiniteInput;
    }

    Array<float32> exposureScratch;
    if (exposureScratch.TryResize(samples) == false)
    {
        return TerrainFieldStatus::AllocationFailed;
    }

    const float64 azimuth = static_cast<float64>(parameters.AzimuthRadians);
    const float64 elevationAngle = math::Min(static_cast<float64>(parameters.ElevationRadians), math::kHalfPi);
    const float64 cosElevation = math::Cos(elevationAngle);
    const float64 sinElevation = math::Sin(elevationAngle);
    const Vector3d horizontalDirection = ComputeTerrainCompassDirectionWorld(azimuth);
    const float64 sourceX = cosElevation * horizontalDirection.X;
    const float64 sourceY = sinElevation;
    const float64 sourceZ = cosElevation * horizontalDirection.Z;

    const float64 horizonDistance = static_cast<float64>(parameters.HorizonSearchDistanceMetres);
    const float64 spacingX = static_cast<float64>(grid.SpacingXMetres);
    const float64 spacingZ = static_cast<float64>(grid.SpacingZMetres);
    const float64 stepMetres = math::Min(spacingX, spacingZ);
    uint32 horizonSteps = 0;
    if (horizonDistance > 0.0)
    {
        const bool isValidSteps = TryComputeCeilSamples(
            {
                .DistanceMetres = horizonDistance,
                .SpacingMetres = stepMetres,
                .MaximumSamples = MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES,
            },
            horizonSteps);
        LUDUS_ASSERT(isValidSteps == true);
        (void)isValidSteps;
    }

    const float64 maximumColumn = static_cast<float64>(grid.Columns - 1);
    const float64 maximumRow = static_cast<float64>(grid.Rows - 1);

    for (uint32 z = 0; z < grid.Rows; ++z)
    {
        for (uint32 x = 0; x < grid.Columns; ++x)
        {
            const FirstPartials first = ComputeFirstPartials(grid, elevationMetres, { .X = x, .Z = z });
            const float64 gradientX = first.GradientX;
            const float64 gradientZ = first.GradientZ;
            const float64 normalLength = math::Sqrt((gradientX * gradientX) + 1.0 + (gradientZ * gradientZ));
            if (math::IsFinite(normalLength) == false)
            {
                return TerrainFieldStatus::InvalidArgument;
            }
            const float64 normalX = -gradientX / normalLength;
            const float64 normalY = 1.0 / normalLength;
            const float64 normalZ = -gradientZ / normalLength;

            float64 exposure = math::Clamp((normalX * sourceX) + (normalY * sourceY) + (normalZ * sourceZ), 0.0, 1.0);
            if (exposure > 0.0 && horizonSteps > 0 && cosElevation > 0.0)
            {
                const float64 originElevation = ReadElevation(grid, elevationMetres, x, z);
                for (uint32 step = 1; step <= horizonSteps; ++step)
                {
                    const float64 travelMetres = math::Min(static_cast<float64>(step) * stepMetres, horizonDistance);
                    const float64 probeX =
                        static_cast<float64>(x) + ((horizontalDirection.X * travelMetres) / spacingX);
                    const float64 probeZ =
                        static_cast<float64>(z) + ((horizontalDirection.Z * travelMetres) / spacingZ);
                    if (probeX < 0.0 || probeX > maximumColumn || probeZ < 0.0 || probeZ > maximumRow)
                    {
                        break;
                    }
                    const float64 probeElevation = SampleElevationBilinear(grid, elevationMetres, probeX, probeZ);
                    const float64 riseMetres = probeElevation - originElevation;
                    if ((riseMetres * cosElevation) > (travelMetres * sinElevation))
                    {
                        exposure = 0.0;
                        break;
                    }
                }
            }

            exposureScratch[(static_cast<usize>(z) * grid.Columns) + x] = static_cast<float32>(exposure);
        }
    }

    for (usize sample = 0; sample < samples; ++sample)
    {
        outExposure[sample] = exposureScratch[sample];
    }
    return TerrainFieldStatus::Success;
}
} // namespace ludus::content::terrain
