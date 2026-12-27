#include <ludus/foundation/math/aperture.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::foundation::math
{
namespace
{
/// Fewest edges of a polygon with an area.
constexpr uint32 MIN_POLYGON_EDGES = 3;
} // namespace

Vector2 SampleUnitAperture(uint32 bladeCount, const Vector2& sample) noexcept
{
    if (bladeCount < MIN_POLYGON_EDGES)
    {
        const float32 radius = Sqrt(sample.X);
        const float32 angle = kTauF * sample.Y;
        return {radius * Cos(angle), radius * Sin(angle)};
    }
    // Every triangle between the centre and an edge has the same area, so the first sample selects one uniformly and
    // its remainder is again uniform in [0, 1).
    const float32 edges = static_cast<float32>(bladeCount);
    const float32 scaled = sample.X * edges;
    const float32 edge = static_cast<float32>(Min(static_cast<uint32>(scaled), bladeCount - 1));
    const float32 radius = Sqrt(Min(scaled - edge, 1.0F));
    const float32 firstAngle = kTauF * edge / edges;
    const float32 secondAngle = kTauF * (edge + 1) / edges;
    const float32 firstWeight = radius * (1 - sample.Y);
    const float32 secondWeight = radius * sample.Y;
    return {firstWeight * Cos(firstAngle) + secondWeight * Cos(secondAngle),
            firstWeight * Sin(firstAngle) + secondWeight * Sin(secondAngle)};
}
} // namespace ludus::foundation::math
