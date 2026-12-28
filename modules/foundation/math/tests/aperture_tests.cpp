#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/math/aperture.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;

namespace
{
constexpr uint32 SAMPLES_PER_AXIS = 512;
/// Columns per polygon edge. Every edge owns an equal interval of the first sample, so a grid that divides evenly
/// among the edges leaves only the midpoint rule's own error.
constexpr uint32 COLUMNS_PER_EDGE = 128;
constexpr float64 MOMENT_TOLERANCE = 2.0e-4;
constexpr float32 POINT_TOLERANCE = 2.0e-6F;

struct Moments final
{
    float64 MeanX = 0;
    float64 MeanY = 0;
    /// Mean of x*x, y*y and x*y.
    float64 XX = 0;
    float64 YY = 0;
    float64 XY = 0;
    float32 MaximumRadius = 0;
};

/// Midpoint quadrature of the mapping over the unit square.
Moments ComputeMoments(uint32 bladeCount)
{
    Moments result;
    const uint32 columns = bladeCount == 0 ? SAMPLES_PER_AXIS : bladeCount * COLUMNS_PER_EDGE;
    for (uint32 row = 0; row < SAMPLES_PER_AXIS; ++row)
    {
        for (uint32 column = 0; column < columns; ++column)
        {
            const math::Vector2 point =
                math::SampleUnitAperture(bladeCount,
                                         {(static_cast<float32>(column) + 0.5F) / static_cast<float32>(columns),
                                          (static_cast<float32>(row) + 0.5F) / SAMPLES_PER_AXIS});
            const float64 x = float64{point.X};
            const float64 y = float64{point.Y};
            result.MeanX += x;
            result.MeanY += y;
            result.XX += x * x;
            result.YY += y * y;
            result.XY += x * y;
            result.MaximumRadius = math::Max(result.MaximumRadius, math::Length(point));
        }
    }
    const float64 count = static_cast<float64>(columns) * SAMPLES_PER_AXIS;
    result.MeanX /= count;
    result.MeanY /= count;
    result.XX /= count;
    result.YY /= count;
    result.XY /= count;
    return result;
}
} // namespace

TEST_CASE("Aperture samples have the second moments of a uniform disk or regular polygon", "[math][aperture]")
{
    for (const uint32 blades : {0U, 3U, 4U, 5U, 6U, 9U, 32U})
    {
        CAPTURE(blades);
        const Moments moments = ComputeMoments(blades);
        // A uniform regular n-gon of circumradius one has (2 + cos(2 pi / n)) / 12 about each axis; the disk's 1/4 is
        // its limit.
        const float64 expected = blades == 0 ? 0.25 : (2 + math::Cos(2 * math::kPi / blades)) / 12;
        CHECK(math::Abs(moments.MeanX) <= MOMENT_TOLERANCE);
        CHECK(math::Abs(moments.MeanY) <= MOMENT_TOLERANCE);
        CHECK(math::Abs(moments.XX - expected) <= MOMENT_TOLERANCE);
        CHECK(math::Abs(moments.YY - expected) <= MOMENT_TOLERANCE);
        CHECK(math::Abs(moments.XY) <= MOMENT_TOLERANCE);
        CHECK(moments.MaximumRadius <= 1 + POINT_TOLERANCE);
    }
}

TEST_CASE("Polygonal apertures start at +X and turn counterclockwise", "[math][aperture]")
{
    constexpr float32 ALMOST_ONE = 0.99999994F;
    constexpr uint32 SQUARE = 4;
    // The first sample's quarter just below 1/4 reaches the first edge, whose ends the second sample selects.
    const math::Vector2 first = math::SampleUnitAperture(SQUARE, {0.25F * ALMOST_ONE, 0});
    CHECK(math::Abs(first.X - 1) <= POINT_TOLERANCE);
    CHECK(math::Abs(first.Y) <= POINT_TOLERANCE);
    const math::Vector2 second = math::SampleUnitAperture(SQUARE, {0.25F * ALMOST_ONE, ALMOST_ONE});
    CHECK(math::Abs(second.X) <= POINT_TOLERANCE);
    CHECK(math::Abs(second.Y - 1) <= POINT_TOLERANCE);
    // The largest representable sample stays on the last blade.
    const math::Vector2 last = math::SampleUnitAperture(SQUARE, {ALMOST_ONE, 0});
    CHECK(math::Abs(last.X) <= POINT_TOLERANCE);
    CHECK(math::Abs(last.Y + 1) <= POINT_TOLERANCE);
    // Counts below a triangle are the disk.
    CHECK(math::SampleUnitAperture(2, {0.25F, 0.125F}).X == math::SampleUnitAperture(0, {0.25F, 0.125F}).X);
}
