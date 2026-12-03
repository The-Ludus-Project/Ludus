#include "internal/static_lighting_corners.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer::internal
{
namespace
{
namespace format = content::scene_format;
// Sample 1/1024 of the way from a corner towards its face centroid so an
// occluder touching the edge can give each incident face its own limit.
constexpr float32 CORNER_INSET_FRACTION = 1.F / 1024;
// Require every channel's range to fit a 1% band, with a floor in irradiance
// units for very dark paths. The common random stream reduces comparison noise.
constexpr float32 SHARING_RELATIVE_TOLERANCE = .01F;
constexpr float32 SHARING_ABSOLUTE_IRRADIANCE = 1e-5F;
constexpr int32 CORNER_CODE_SCALE = 1024;
constexpr uint16 HALF_EXPONENT_BIAS = 15;
constexpr uint16 HALF_FRACTION_BITS = 10;
constexpr uint16 HALF_SIGN_BIT = 0x8000;
constexpr usize IRRADIANCE_CHANNELS = 3;

[[nodiscard]] math::Vector2 GetCornerBarycentric(uint32 corner) noexcept
{
    const float32 inset = CORNER_INSET_FRACTION * ReferenceProbeAddress::CENTROID_COORDINATE;
    const float32 dominant = 1 - 2 * inset;
    return {corner == 1 ? dominant : inset, corner == 2 ? dominant : inset};
}

[[nodiscard]] bool IsRangeShareable(math::Vector3 minimum, math::Vector3 maximum) noexcept
{
    const math::Vector3 range = maximum - minimum;
    const math::Vector3 tolerance = maximum * SHARING_RELATIVE_TOLERANCE;
    return range.X <= SHARING_ABSOLUTE_IRRADIANCE + tolerance.X &&
           range.Y <= SHARING_ABSOLUTE_IRRADIANCE + tolerance.Y && range.Z <= SHARING_ABSOLUTE_IRRADIANCE + tolerance.Z;
}

[[nodiscard]] int32 QuantizeCorner(float32 value, float32 samples, float32 scale) noexcept
{
    const float32 normalized = math::Clamp((value / samples) / scale, 0.F, 1.F);
    return static_cast<int32>(math::Floor(static_cast<float64>(normalized) * CORNER_CODE_SCALE + .5));
}

// Codes in [-1024, 2048] divided by 1024 are exactly representable in binary16,
// so deriving the fourth code in integer space preserves the affine relation
// even after conversion. Nonzero codes here always encode normal values.
[[nodiscard]] uint16 EncodeCornerCode(int32 code) noexcept
{
    if (code == 0)
    {
        return 0;
    }
    const uint16 sign = code < 0 ? HALF_SIGN_BIT : 0;
    uint32 magnitude = static_cast<uint32>(code < 0 ? -code : code);
    uint32 exponent = HALF_EXPONENT_BIAS;
    if (magnitude >= 2 * CORNER_CODE_SCALE)
    {
        magnitude /= 2;
        ++exponent;
    }
    while (magnitude < CORNER_CODE_SCALE)
    {
        magnitude *= 2;
        --exponent;
    }
    return static_cast<uint16>(sign | (exponent << HALF_FRACTION_BITS) | (magnitude - CORNER_CODE_SCALE));
}
} // namespace

uint64 StaticLightingCorners::GetSupportBytes(uint64 siteCount) noexcept
{
    return siteCount * (sizeof(Corner) + sizeof(uint32));
}

bool StaticLightingCorners::isBefore(const Corner& left, const Corner& right) noexcept
{
    if (left.Placement != right.Placement)
    {
        return left.Placement < right.Placement;
    }
    if (left.PositionWorld.X != right.PositionWorld.X)
    {
        return left.PositionWorld.X < right.PositionWorld.X;
    }
    if (left.PositionWorld.Y != right.PositionWorld.Y)
    {
        return left.PositionWorld.Y < right.PositionWorld.Y;
    }
    if (left.PositionWorld.Z != right.PositionWorld.Z)
    {
        return left.PositionWorld.Z < right.PositionWorld.Z;
    }
    if (left.NormalWorld.X != right.NormalWorld.X)
    {
        return left.NormalWorld.X < right.NormalWorld.X;
    }
    if (left.NormalWorld.Y != right.NormalWorld.Y)
    {
        return left.NormalWorld.Y < right.NormalWorld.Y;
    }
    if (left.NormalWorld.Z != right.NormalWorld.Z)
    {
        return left.NormalWorld.Z < right.NormalWorld.Z;
    }
    return left.Site < right.Site;
}

bool StaticLightingCorners::areCompatible(const Corner& left, const Corner& right) noexcept
{
    return left.Placement == right.Placement && left.PositionWorld == right.PositionWorld &&
           left.NormalWorld == right.NormalWorld;
}

bool StaticLightingCorners::Prepare(BorrowedView<const ReferenceTriangle> triangles) noexcept
{
    const usize siteCount = triangles.GetSize() * BAKE_CORNERS_PER_TRIANGLE;
    if (mCorners.TryEnsureCapacity(siteCount) == false || mStreams.TryResize(siteCount) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < triangles.GetSize(); ++i)
    {
        const ReferenceTriangle& triangle = triangles[i];
        if (triangle.Area <= 0)
        {
            continue;
        }
        for (uint32 corner = 0; corner < BAKE_CORNERS_PER_TRIANGLE; ++corner)
        {
            const math::Vector2 barycentric = GetCornerBarycentric(corner);
            const uint32 site = i * BAKE_CORNERS_PER_TRIANGLE + corner;
            LUDUS_REQUIRE(mCorners.TryAdd(
            {
                .PositionWorld = triangle.Positions[corner],
                .NormalWorld = OrientReferenceGeometricNormal(triangle, barycentric.X, barycentric.Y),
                .Placement = triangle.Instance,
                .Site = site,
            }) == true);
        }
    }
    if (mCorners.GetSize() > 1)
    {
        Sort(mCorners.GetData(), mCorners.GetSize(), &isBefore);
    }
    for (usize i = 0; i < mCorners.GetSize();)
    {
        const Corner& first = mCorners[i];
        do
        {
            mStreams[mCorners[i].Site] = first.Site;
            ++i;
        } while (i < mCorners.GetSize() && areCompatible(first, mCorners[i]) == true);
    }
    return true;
}

ReferenceProbeAddress
StaticLightingCorners::GetAddress(uint32 site, uint32 sample, bool shouldIncludeAnalyticDirect) const noexcept
{
    return
    {
        .TriangleIndex = site / BAKE_CORNERS_PER_TRIANGLE,
        .SampleIndex = sample,
        .ShouldIncludeAnalyticDirect = shouldIncludeAnalyticDirect,
        .Barycentric = GetCornerBarycentric(site % BAKE_CORNERS_PER_TRIANGLE),
        .Stream = mStreams[site],
    };
}

void StaticLightingCorners::Share(BorrowedView<ReferenceSum> inoutIrradiance, float32 samples) const noexcept
{
    for (usize first = 0; first < mCorners.GetSize();)
    {
        usize end = first + 1;
        const Corner& corner = mCorners[first];
        math::Vector3 minimum = inoutIrradiance[corner.Site].Value;
        math::Vector3 maximum = minimum;
        ReferenceSum sum;
        sum.Add(minimum);
        for (; end < mCorners.GetSize() && areCompatible(corner, mCorners[end]) == true; ++end)
        {
            const math::Vector3 value = inoutIrradiance[mCorners[end].Site].Value;
            minimum = {math::Min(minimum.X, value.X), math::Min(minimum.Y, value.Y), math::Min(minimum.Z, value.Z)};
            maximum = {math::Max(maximum.X, value.X), math::Max(maximum.Y, value.Y), math::Max(maximum.Z, value.Z)};
            sum.Add(value);
        }
        if (end > first + 1 && IsRangeShareable(minimum / samples, maximum / samples) == true)
        {
            const math::Vector3 shared = sum.Value / static_cast<float32>(end - first);
            for (usize i = first; i < end; ++i)
            {
                inoutIrradiance[mCorners[i].Site].Value = shared;
            }
        }
        first = end;
    }
}

void EncodeStaticLightingCornerTile(const format::BakeChartLayout& layout,
                                    usize tile,
                                    BorrowedView<const ReferenceSum> corners,
                                    float32 samples,
                                    math::Vector3 scale,
                                    BorrowedView<uint8> inoutPixels) noexcept
{
    // Thanks to Cem Yuksel, "Mesh Color Textures", HPG 2017, §3.1,
    // https://doi.org/10.1145/3105762.3105780 for the fourth texel of the diagonal
    // footprint. Use one level in Ludus's existing triangle tiles and derive the
    // extrapolation after quantizing corners so the filter retains the plane.
    LUDUS_ASSERT(corners.IsValid() == true && corners.GetSize() == BAKE_CORNERS_PER_TRIANGLE);
    LUDUS_ASSERT(inoutPixels.IsValid() == true &&
                 inoutPixels.GetSize() == usize(layout.Width) * layout.Height * CORNER_CHART_TEXEL_BYTES);
    const usize columns = layout.Width / format::BAKE_CHART_TILE_PIXELS;
    const usize tileX = (tile % columns) * format::BAKE_CHART_TILE_PIXELS;
    const usize tileY = (tile / columns) * format::BAKE_CHART_TILE_PIXELS;
    constexpr usize INTERIOR_TEXELS = format::BAKE_CHART_TILE_PIXELS;
    StaticArray<StaticArray<int32, IRRADIANCE_CHANNELS>, INTERIOR_TEXELS> codes{};
    for (usize corner = 0; corner < BAKE_CORNERS_PER_TRIANGLE; ++corner)
    {
        const math::Vector3 value = corners[corner].Value;
        codes[corner] = {QuantizeCorner(value.X, samples, scale.X),
                         QuantizeCorner(value.Y, samples, scale.Y),
                         QuantizeCorner(value.Z, samples, scale.Z)};
    }
    for (usize channel = 0; channel < IRRADIANCE_CHANNELS; ++channel)
    {
        codes[BAKE_CORNERS_PER_TRIANGLE][channel] = codes[1][channel] + codes[2][channel] - codes[0][channel];
    }
    for (usize y = 0; y < format::BAKE_CHART_TILE_PIXELS; ++y)
    {
        for (usize x = 0; x < format::BAKE_CHART_TILE_PIXELS; ++x)
        {
            const usize interior = (y > 1 ? 2U : 0U) + (x > 1 ? 1U : 0U);
            uint8* const texel =
                inoutPixels.GetDataOrNull() + ((tileY + y) * layout.Width + tileX + x) * CORNER_CHART_TEXEL_BYTES;
            for (usize channel = 0; channel < IRRADIANCE_CHANNELS; ++channel)
            {
                const uint16 value = EncodeCornerCode(codes[interior][channel]);
                LUDUS_REQUIRE(TryWriteLittleEndian(value, {texel + channel * sizeof(value), sizeof(value)}) == true);
            }
            const uint16 alpha = EncodeCornerCode(CORNER_CODE_SCALE);
            LUDUS_REQUIRE(TryWriteLittleEndian(alpha, {texel + IRRADIANCE_CHANNELS * sizeof(alpha), sizeof(alpha)}) ==
                          true);
        }
    }
}
} // namespace ludus::graphics::renderer::internal
