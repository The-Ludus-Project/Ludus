#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/ray_triangle.hpp>
#include <ludus/foundation/math/scalar.hpp>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;

namespace
{
// The unit right triangle in the z = 0 plane, seen from z = 2.
constexpr math::Vector3 POSITION0{0, 0, 0};
constexpr math::Vector3 POSITION1{1, 0, 0};
constexpr math::Vector3 POSITION2{0, 1, 0};
constexpr math::Vector3 ORIGIN{0.25F, 0.5F, 2};
constexpr math::Vector3 DOWN{0, 0, -1};
constexpr float32 HEIGHT = 2;
constexpr float32 TOLERANCE = 1e-6F;

bool Intersect(math::Vector3 origin, math::Vector3 direction, float32& outDistance, math::Vector2& outBarycentric)
{
    return math::TryIntersectRayTriangle(origin,
                                         direction,
                                         POSITION0,
                                         POSITION1,
                                         POSITION2,
                                         outDistance,
                                         outBarycentric);
}
} // namespace

TEST_CASE("A ray meets a triangle at its plane distance and barycentrics", "[math][ray-triangle]")
{
    float32 distance = 0;
    math::Vector2 barycentric;
    REQUIRE(Intersect(ORIGIN, DOWN, distance, barycentric) == true);
    CHECK(distance == HEIGHT);
    CHECK(barycentric == math::Vector2{ORIGIN.X, ORIGIN.Y});

    // The distance is in units of the direction's length, and either winding hits.
    constexpr float32 SCALE = 4;
    REQUIRE(
        math::TryIntersectRayTriangle(ORIGIN, DOWN * SCALE, POSITION0, POSITION2, POSITION1, distance, barycentric) ==
        true);
    CHECK(math::Abs(distance - HEIGHT / SCALE) <= TOLERANCE);
    CHECK(barycentric == math::Vector2{ORIGIN.Y, ORIGIN.X});

    // A slanted ray reaches the hypotenuse's midpoint, on the boundary, which counts as inside.
    const math::Vector3 slanted = math::Vector3{0.5F, 0.5F, 0} - ORIGIN;
    REQUIRE(Intersect(ORIGIN, slanted, distance, barycentric) == true);
    CHECK(math::Abs(distance - 1) <= TOLERANCE);
    CHECK(math::Abs(barycentric.X + barycentric.Y - 1) <= TOLERANCE);
}

TEST_CASE("Rays that miss a triangle report zero outputs", "[math][ray-triangle]")
{
    const float32 infinity = std::numeric_limits<float32>::infinity();
    const float32 notANumber = std::numeric_limits<float32>::quiet_NaN();
    struct MissCase
    {
        math::Vector3 Origin;
        math::Vector3 Direction;
    };
    constexpr usize MISS_COUNT = 7;
    const StaticArray<MissCase, MISS_COUNT> misses{{
        {ORIGIN, -DOWN},                            // The plane is behind the origin.
        {ORIGIN, math::Vector3{1, 0, 0}},           // Parallel to the plane.
        {math::Vector3{0.25F, 0.5F, 0}, DOWN},      // Origin in the plane: distance zero.
        {math::Vector3{0.75F, 0.75F, 2}, DOWN},     // Outside, past the hypotenuse.
        {math::Vector3{-0.25F, 0.5F, 2}, DOWN},     // Outside, past the first edge.
        {ORIGIN, math::Vector3{0, 0, -notANumber}}, // Nonfinite direction.
        {math::Vector3{0, 0, infinity}, DOWN},      // Nonfinite distance.
    }};
    for (const MissCase& miss : misses)
    {
        float32 distance = 1;
        math::Vector2 barycentric{1, 1};
        CHECK(Intersect(miss.Origin, miss.Direction, distance, barycentric) == false);
        CHECK(distance == 0);
        CHECK(barycentric == math::Vector2{});
    }

    // A degenerate triangle has no plane.
    float32 distance = 1;
    math::Vector2 barycentric{1, 1};
    CHECK(math::TryIntersectRayTriangle(ORIGIN, DOWN, POSITION0, POSITION1, POSITION1 * 2, distance, barycentric) ==
          false);
    CHECK(distance == 0);
    CHECK(barycentric == math::Vector2{});
}

TEST_CASE("The triangle offset reaches the nearest face, edge or vertex point", "[math][ray-triangle]")
{
    struct OffsetCase
    {
        math::Vector3 Point;
        math::Vector3 Expected;
    };
    constexpr usize CASE_COUNT = 8;
    const StaticArray<OffsetCase, CASE_COUNT> cases{{
        {ORIGIN, {0, 0, -HEIGHT}},                 // Above the face.
        {{0.25F, 0.25F, -HEIGHT}, {0, 0, HEIGHT}}, // Below the face.
        {{0.25F, 0.25F, 0}, {}},                   // On the face.
        {{0.5F, -1, 0}, {0, 1, 0}},                // In the plane, past the first edge.
        {{1, 1, 0}, {-0.5F, -0.5F, 0}},            // In the plane, past the hypotenuse.
        {{-1, 0.5F, HEIGHT}, {1, 0, -HEIGHT}},     // Off the plane, past the last edge.
        {{-1, -1, HEIGHT}, {1, 1, -HEIGHT}},       // Nearest to position0.
        {{3, -1, 0}, {-2, 1, 0}},                  // Nearest to position1.
    }};
    // A translation that every corner represents exactly must not change an offset.
    constexpr usize SHIFT_COUNT = 2;
    const StaticArray<math::Vector3, SHIFT_COUNT> shifts{{{}, {1024, -2048, 512}}};
    for (const OffsetCase& sample : cases)
    {
        for (const math::Vector3 shift : shifts)
        {
            const math::Vector3 forward = math::ComputeTriangleOffset(sample.Point + shift,
                                                                      POSITION0 + shift,
                                                                      POSITION1 + shift,
                                                                      POSITION2 + shift);
            const math::Vector3 reversed = math::ComputeTriangleOffset(sample.Point + shift,
                                                                       POSITION2 + shift,
                                                                       POSITION1 + shift,
                                                                       POSITION0 + shift);
            CHECK(math::Length(forward - sample.Expected) <= TOLERANCE);
            CHECK(math::Length(reversed - sample.Expected) <= TOLERANCE);
        }
    }
    // Degenerate triangles are their segments, down to one point.
    CHECK(math::Length(math::ComputeTriangleOffset({0.5F, 1, 0}, POSITION0, POSITION1, POSITION1) -
                       math::Vector3{0, -1, 0}) <= TOLERANCE);
    CHECK(math::ComputeTriangleOffset({0, 0, HEIGHT}, POSITION0, POSITION0, POSITION0) == math::Vector3{0, 0, -HEIGHT});
}
