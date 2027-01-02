#include "environment_sun.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/math/vector.hpp>

// Thanks to Paul Debevec, "High Dynamic Range Lighting", GDC 2004 Programming Track (USC ICT), handout pp. 8-9
// (www.debevec.org/IBL2004/), for representing a captured sky as an image without the sun plus a directional
// source that carries the sun's energy. Ludus adopts that separation for environments whose sun was not clipped:
// the source takes the radiance integral of the removed texels. Recovering a clipped sun from a photographed
// diffuse sphere belongs to capture, so a clipped image is reported instead.
namespace ludus::content::scene_cook::importers
{
namespace
{
namespace format = scene_format;
namespace math = foundation::math;

/// Smallest ratio of the brightest texel to the mean radiance over the sphere. Overcast captures stay below ten and
/// a captured sun exceeds thousands, so the margin only skips work on maps that the share test would also reject.
constexpr float64 MIN_PEAK_CONTRAST = 16;
/// The region keeps texels above this fraction of the peak, which covers the solar disk and its lens blur.
constexpr float64 REGION_PEAK_FRACTION = 0.01;
/// The region also stays above this multiple of the mean radiance, so a weak peak does not flood the sky.
constexpr float64 REGION_MEAN_MULTIPLE = 4;
/// Largest angular distance of a region texel from the centroid. A wider source casts no sharp edge, and the fixed
/// sky-visibility directions, each about ten degrees in radius, already resolve it.
constexpr float64 MAX_REGION_RADIUS_RADIANS = math::DegreesToRadians(5.0);
/// Smallest share of the irradiance on a plane facing the peak.
constexpr float64 MIN_FACING_SHARE = 0.2;
/// Texels within this fraction of the peak share its value; RGBE keeps 8 bits, so only repeated values qualify.
constexpr float64 PLATEAU_PEAK_FRACTION = 0.999;
/// A captured sun darkens toward its limb, so at most about three texels repeat its brightest value.
constexpr uint32 MIN_PLATEAU_TEXELS = 4;
/// Mean angular radius of the sun seen from Earth, 0.2666 degrees.
constexpr float64 SOLAR_RADIUS_RADIANS = math::DegreesToRadians(0.2666);
/// A plateau of this solid angle, a quarter of the solar disk, is flatter than limb darkening allows.
constexpr float64 MIN_PLATEAU_SOLID_ANGLE = math::kPi * SOLAR_RADIUS_RADIANS * SOLAR_RADIUS_RADIANS * 0.25;
/// Most boundary texels that one filled texel averages. Larger boundaries, which occur where rows converge at a
/// pole, are sampled at a fixed stride.
constexpr usize MAX_BOUNDARY_SAMPLES = 512;
/// Neighbouring texels of one texel, including diagonals.
constexpr int32 NEIGHBOUR_REACH = 1;

enum class TexelState : uint8
{
    Outside,
    Region,
    Boundary,
};
struct Texel final
{
    uint32 Column = 0;
    uint32 Row = 0;
};
/// Latitude/longitude geometry of an image.
class TexelGrid final
{
public:
    TexelGrid(uint32 width, uint32 height) noexcept : mWidth(width), mHeight(height) {}
    [[nodiscard]] usize GetIndex(Texel texel) const noexcept
    {
        return usize{texel.Row} * mWidth + texel.Column;
    }
    /// Exact solid angle of every texel in a row.
    [[nodiscard]] float64 ComputeSolidAngle(uint32 row) const noexcept
    {
        // cos(a) - cos(b) as a product keeps its precision next to the poles.
        return 2 * math::Sin(GetPolarAngle(row)) * math::Sin(0.5 * math::kPi / mHeight) * math::kTau / mWidth;
    }
    /// Angle from +Y to the centre of a row.
    [[nodiscard]] float64 GetPolarAngle(uint32 row) const noexcept
    {
        return (row + 0.5) * math::kPi / mHeight;
    }
    /// Angle from +X toward +Z to the centre of a column.
    [[nodiscard]] float64 GetLongitude(uint32 column) const noexcept
    {
        return (column + 0.5) * math::kTau / mWidth;
    }
    [[nodiscard]] math::Vector3d ComputeDirection(Texel texel) const noexcept
    {
        const float64 polar = GetPolarAngle(texel.Row);
        const float64 longitude = GetLongitude(texel.Column);
        return {math::Sin(polar) * math::Cos(longitude), math::Cos(polar), math::Sin(polar) * math::Sin(longitude)};
    }
    /// The texel at an offset, wrapping the longitude seam and continuing over a pole on the opposite meridian.
    [[nodiscard]] Texel GetNeighbour(Texel texel, int32 columnOffset, int32 rowOffset) const noexcept
    {
        int64 row = int64{texel.Row} + rowOffset;
        int64 column = int64{texel.Column} + columnOffset + mWidth;
        if (row < 0 || row >= mHeight)
        {
            row = texel.Row;
            column += mWidth / 2;
        }
        return {static_cast<uint32>(column % mWidth), static_cast<uint32>(row)};
    }
    /// Diagonal of the largest texel.
    [[nodiscard]] float64 GetTexelDiagonalRadians() const noexcept
    {
        const float64 rowRadians = math::kPi / mHeight;
        const float64 columnRadians = math::kTau / mWidth;
        return math::Sqrt(rowRadians * rowRadians + columnRadians * columnRadians);
    }

private:
    uint32 mWidth;
    uint32 mHeight;
};
[[nodiscard]] float64 ComputeLuminance(const math::Vector3d& rgb) noexcept
{
    return .2126 * rgb.X + .7152 * rgb.Y + .0722 * rgb.Z; // ludus-style: magic-number Rec.709 luminance weights
}
[[nodiscard]] math::Vector3d GetTexelRgb(const Array<float32>& rgb, usize texel) noexcept
{
    const usize at = texel * LIGHTING_IMAGE_CHANNEL_COUNT;
    return {static_cast<float64>(rgb[at]), static_cast<float64>(rgb[at + 1]), static_cast<float64>(rgb[at + 2])};
}
[[nodiscard]] math::Vector3d Scale(const math::Vector3d& value, const math::Vector3d& scale) noexcept
{
    return {value.X * scale.X, value.Y * scale.Y, value.Z * scale.Z};
}
/// Compensated RGB integral.
struct RgbSum final
{
    math::CompensatedSum X;
    math::CompensatedSum Y;
    math::CompensatedSum Z;

    void Add(const math::Vector3d& value) noexcept
    {
        X.Add(value.X);
        Y.Add(value.Y);
        Z.Add(value.Z);
    }
    [[nodiscard]] math::Vector3d GetValue() const noexcept
    {
        return {X.GetResult(), Y.GetResult(), Z.GetResult()};
    }
};
/// One read-only measurement pass, followed by the texels it selects.
class PeakRegion final
{
public:
    PeakRegion(const DecodedLightingImage& image, const math::Vector3d& scaleRgb) noexcept
        : mImage(image), mScaleRgb(scaleRgb), mGrid(image.Width, image.Height)
    {
    }
    /// Find the brightest texel and the mean luminance over the sphere.
    void MeasurePeak(SunSeparation& inoutSeparation) noexcept
    {
        float64 total = 0;
        for (uint32 row = 0; row < mImage.Height; ++row)
        {
            const float64 solidAngle = mGrid.ComputeSolidAngle(row);
            for (uint32 column = 0; column < mImage.Width; ++column)
            {
                const float64 luminance = computeLuminance(mGrid.GetIndex({column, row}));
                total += luminance * solidAngle;
                if (luminance > inoutSeparation.PeakLuminance)
                {
                    inoutSeparation.PeakLuminance = luminance;
                    mPeak = {column, row};
                }
            }
        }
        mMeanLuminance = total / (2 * math::kTau);
        inoutSeparation.PeakContrast = mMeanLuminance > 0 ? inoutSeparation.PeakLuminance / mMeanLuminance : 0;
    }
    /// Flood the texels connected to the peak above the region threshold, and list the texels around them.
    [[nodiscard]] bool Collect(SunSeparation& inoutSeparation) noexcept
    {
        const float64 threshold =
            math::Max(inoutSeparation.PeakLuminance * REGION_PEAK_FRACTION, mMeanLuminance * REGION_MEAN_MULTIPLE);
        const float64 plateau = inoutSeparation.PeakLuminance * PLATEAU_PEAK_FRACTION;
        Array<TexelState> states;
        if (states.TryResize(usize{mImage.Width} * mImage.Height) == false || mRegion.TryAdd(mPeak) == false)
        {
            return false;
        }
        states[mGrid.GetIndex(mPeak)] = TexelState::Region;
        for (usize next = 0; next < mRegion.GetSize(); ++next)
        {
            const Texel texel = mRegion[next];
            if (computeLuminance(mGrid.GetIndex(texel)) >= plateau)
            {
                ++inoutSeparation.PlateauTexels;
                mPlateauSolidAngle += mGrid.ComputeSolidAngle(texel.Row);
            }
            for (int32 rowOffset = -NEIGHBOUR_REACH; rowOffset <= NEIGHBOUR_REACH; ++rowOffset)
            {
                for (int32 columnOffset = -NEIGHBOUR_REACH; columnOffset <= NEIGHBOUR_REACH; ++columnOffset)
                {
                    const Texel neighbour = mGrid.GetNeighbour(texel, columnOffset, rowOffset);
                    const usize index = mGrid.GetIndex(neighbour);
                    if (states[index] != TexelState::Outside)
                    {
                        continue;
                    }
                    const bool isRegion = computeLuminance(index) > threshold;
                    states[index] = isRegion == true ? TexelState::Region : TexelState::Boundary;
                    Array<Texel>& list = isRegion == true ? mRegion : mBoundary;
                    if (list.TryAdd(neighbour) == false)
                    {
                        return false;
                    }
                }
            }
        }
        inoutSeparation.RegionTexels = static_cast<uint32>(mRegion.GetSize());
        return true;
    }
    [[nodiscard]] bool IsPlateauClipped(const SunSeparation& separation) const noexcept
    {
        return separation.PlateauTexels >= MIN_PLATEAU_TEXELS && mPlateauSolidAngle >= MIN_PLATEAU_SOLID_ANGLE;
    }
    /// Compute the texels that replace the region, and describe the energy they remove.
    [[nodiscard]] bool TryMeasureRemoval(SunSeparation& inoutSeparation) noexcept
    {
        if (fillRegion() == false)
        {
            return false;
        }
        RgbSum irradiance;
        RgbSum centroid;
        float64 solidAngle = 0;
        for (usize i = 0; i < mRegion.GetSize(); ++i)
        {
            const float64 texelSolidAngle = mGrid.ComputeSolidAngle(mRegion[i].Row);
            const math::Vector3d removed =
                Scale(GetTexelRgb(mImage.Rgb, mGrid.GetIndex(mRegion[i])) - GetTexelRgb(mFill, i), mScaleRgb) *
                texelSolidAngle;
            irradiance.Add(removed);
            centroid.Add(mGrid.ComputeDirection(mRegion[i]) * ComputeLuminance(removed));
            solidAngle += texelSolidAngle;
        }
        inoutSeparation.IrradianceRgb = irradiance.GetValue();
        // A region around a whole circle of latitude can have no centroid; the peak then stands in and is not compact.
        const math::Vector3d sum = centroid.GetValue();
        const float64 length = math::Length(sum);
        inoutSeparation.DirectionToSunWorld = length > 0 ? sum * (1 / length) : mGrid.ComputeDirection(mPeak);
        // A disk of solid angle S has sin(radius / 2) = sqrt(S / (4 pi)).
        const float64 halfSine = math::Sqrt(math::Min(solidAngle / (2 * math::kTau), 1.0));
        inoutSeparation.AngularRadiusRadians =
            2 * math::Atan2(halfSine, math::Sqrt(math::Max(1 - halfSine * halfSine, 0.0)));
        return measureShares(inoutSeparation);
    }
    [[nodiscard]] bool IsCompact(const SunSeparation& separation) const noexcept
    {
        const float64 limit = math::Min(MAX_REGION_RADIUS_RADIANS + mGrid.GetTexelDiagonalRadians(), math::kHalfPi);
        const float64 minimumCosine = math::Cos(limit);
        for (const Texel texel : mRegion)
        {
            if (math::Dot(mGrid.ComputeDirection(texel), separation.DirectionToSunWorld) < minimumCosine)
            {
                return false;
            }
        }
        return separation.AngularRadiusRadians <= static_cast<float64>(format::MAX_LIGHT_ANGULAR_RADIUS_RADIANS);
    }
    /// Store the replacement texels.
    void Apply(DecodedLightingImage& inoutImage) const noexcept
    {
        for (usize i = 0; i < mRegion.GetSize(); ++i)
        {
            const usize destination = mGrid.GetIndex(mRegion[i]) * LIGHTING_IMAGE_CHANNEL_COUNT;
            for (usize channel = 0; channel < LIGHTING_IMAGE_CHANNEL_COUNT; ++channel)
            {
                inoutImage.Rgb[destination + channel] = mFill[i * LIGHTING_IMAGE_CHANNEL_COUNT + channel];
            }
        }
    }

private:
    [[nodiscard]] float64 computeLuminance(usize texel) const noexcept
    {
        return ComputeLuminance(Scale(GetTexelRgb(mImage.Rgb, texel), mScaleRgb));
    }
    /// Inverse square distance weights keep the filled texels continuous with the surrounding sky.
    [[nodiscard]] bool fillRegion() noexcept
    {
        const usize stride = (mBoundary.GetSize() + MAX_BOUNDARY_SAMPLES - 1) / MAX_BOUNDARY_SAMPLES;
        Array<math::Vector3d> directions;
        Array<math::Vector3d> values;
        for (usize i = 0; i < mBoundary.GetSize(); i += stride)
        {
            if (directions.TryAdd(mGrid.ComputeDirection(mBoundary[i])) == false ||
                values.TryAdd(GetTexelRgb(mImage.Rgb, mGrid.GetIndex(mBoundary[i]))) == false)
            {
                return false;
            }
        }
        if (mFill.TryResize(mRegion.GetSize() * LIGHTING_IMAGE_CHANNEL_COUNT) == false)
        {
            return false;
        }
        for (usize i = 0; i < mRegion.GetSize(); ++i)
        {
            const math::Vector3d direction = mGrid.ComputeDirection(mRegion[i]);
            math::Vector3d sum{};
            float64 weightSum = 0;
            for (usize sample = 0; sample < directions.GetSize(); ++sample)
            {
                const math::Vector3d offset = directions[sample] - direction;
                const float64 weight = 1 / math::Dot(offset, offset);
                sum = sum + values[sample] * weight;
                weightSum += weight;
            }
            const math::Vector3d fill = weightSum > 0 ? sum * (1 / weightSum) : math::Vector3d{};
            // A coloured edge can exceed one channel of a dim region texel; the sun never carries negative energy.
            const math::Vector3d original = GetTexelRgb(mImage.Rgb, mGrid.GetIndex(mRegion[i]));
            const usize at = i * LIGHTING_IMAGE_CHANNEL_COUNT;
            mFill[at] = static_cast<float32>(math::Min(fill.X, original.X));
            mFill[at + 1] = static_cast<float32>(math::Min(fill.Y, original.Y));
            mFill[at + 2] = static_cast<float32>(math::Min(fill.Z, original.Z));
        }
        return true;
    }
    [[nodiscard]] bool measureShares(SunSeparation& inoutSeparation) const noexcept
    {
        // The horizontal part of each column's direction against the sun; rows scale it by the polar sine.
        const math::Vector3d& sun = inoutSeparation.DirectionToSunWorld;
        Array<float64> columnCosines;
        if (columnCosines.TryResize(mImage.Width) == false)
        {
            return false;
        }
        for (uint32 column = 0; column < mImage.Width; ++column)
        {
            const float64 longitude = mGrid.GetLongitude(column);
            columnCosines[column] = math::Cos(longitude) * sun.X + math::Sin(longitude) * sun.Z;
        }
        float64 horizontal = 0;
        float64 facing = 0;
        for (uint32 row = 0; row < mImage.Height; ++row)
        {
            const float64 solidAngle = mGrid.ComputeSolidAngle(row);
            const float64 polarSine = math::Sin(mGrid.GetPolarAngle(row));
            const float64 polarCosine = math::Cos(mGrid.GetPolarAngle(row));
            for (uint32 column = 0; column < mImage.Width; ++column)
            {
                const float64 flux = computeLuminance(mGrid.GetIndex({column, row})) * solidAngle;
                horizontal += flux * math::Max(polarCosine, 0.0);
                facing += flux * math::Max(polarSine * columnCosines[column] + polarCosine * sun.Y, 0.0);
            }
        }
        const float64 removed = ComputeLuminance(inoutSeparation.IrradianceRgb);
        const float64 removedHorizontal = removed * math::Max(sun.Y, 0.0);
        inoutSeparation.HorizontalIrradianceShare = horizontal > 0 ? math::Min(removedHorizontal / horizontal, 1.0) : 0;
        inoutSeparation.FacingIrradianceShare = facing > 0 ? math::Min(removed / facing, 1.0) : 0;
        return true;
    }

    const DecodedLightingImage& mImage;
    math::Vector3d mScaleRgb;
    TexelGrid mGrid;
    Texel mPeak;
    float64 mMeanLuminance = 0;
    float64 mPlateauSolidAngle = 0;
    Array<Texel> mRegion;
    Array<Texel> mBoundary;
    Array<float32> mFill;
};
} // namespace

Status SeparateEnvironmentSun(const math::Vector3d& radianceScaleRgb,
                              DecodedLightingImage& inoutImage,
                              SunSeparation& outSeparation) noexcept
{
    SunSeparation separation;
    const usize texels = usize{inoutImage.Width} * inoutImage.Height;
    if (inoutImage.Rgb.GetSize() != texels * LIGHTING_IMAGE_CHANNEL_COUNT)
    {
        return Status::Invalid;
    }
    if (texels == 0)
    {
        separation.Outcome = SunSeparationOutcome::NoImage;
        outSeparation = separation;
        return Status::Ok;
    }
    PeakRegion region(inoutImage, radianceScaleRgb);
    region.MeasurePeak(separation);
    separation.Outcome = SunSeparationOutcome::NoDominantPeak;
    if (separation.PeakContrast < MIN_PEAK_CONTRAST)
    {
        outSeparation = separation;
        return Status::Ok;
    }
    if (region.Collect(separation) == false)
    {
        return Status::OutOfMemory;
    }
    if (region.IsPlateauClipped(separation) == true)
    {
        separation.Outcome = SunSeparationOutcome::ClippedPeak;
        outSeparation = separation;
        return Status::Ok;
    }
    if (region.TryMeasureRemoval(separation) == false)
    {
        return Status::OutOfMemory;
    }
    if (region.IsCompact(separation) == true && separation.FacingIrradianceShare >= MIN_FACING_SHARE)
    {
        const math::Vector3d& irradiance = separation.IrradianceRgb;
        const float64 largest = math::Max(irradiance.X, math::Max(irradiance.Y, irradiance.Z));
        separation.Outcome = largest <= static_cast<float64>(format::MAX_LIGHT_INTENSITY)
                                 ? SunSeparationOutcome::Separated
                                 : SunSeparationOutcome::OutsideLightProfile;
    }
    if (separation.Outcome == SunSeparationOutcome::Separated)
    {
        region.Apply(inoutImage);
    }
    outSeparation = separation;
    return Status::Ok;
}

std::string_view GetSunSeparationName(SunSeparationOutcome outcome) noexcept
{
    switch (outcome)
    {
        case SunSeparationOutcome::NotRequested:
            break;
        case SunSeparationOutcome::Separated:
            return "separated";
        case SunSeparationOutcome::NoImage:
            return "no_image";
        case SunSeparationOutcome::NoDominantPeak:
            return "no_dominant_peak";
        case SunSeparationOutcome::ClippedPeak:
            return "clipped_peak";
        case SunSeparationOutcome::OutsideLightProfile:
            return "outside_light_profile";
    }
    return "not_requested";
}

std::string_view DescribeSunRejection(SunSeparationOutcome outcome) noexcept
{
    switch (outcome)
    {
        case SunSeparationOutcome::NotRequested:
        case SunSeparationOutcome::Separated:
            break;
        case SunSeparationOutcome::NoImage:
            return "no Sun was separated: the scene has no environment image. Choose an HDR environment, or add a "
                   "World light";
        case SunSeparationOutcome::NoDominantPeak:
            return "no Sun was separated: no compact peak dominates the environment, as in an overcast sky. The "
                   "environment is unchanged; add a World light for a sharp shadow";
        case SunSeparationOutcome::ClippedPeak:
            return "no Sun was separated: the brightest texels form a flat plateau, so the capture clipped the sun "
                   "and its energy is unknown. Choose an unclipped HDR environment, or add a World light with a "
                   "measured illuminance";
        case SunSeparationOutcome::OutsideLightProfile:
            return "no Sun was separated: the peak exceeds the analytic light limits of 1000000 lux per channel and "
                   "128 lights. Scale the environment down, or remove a source light";
    }
    return {};
}
} // namespace ludus::content::scene_cook::importers
