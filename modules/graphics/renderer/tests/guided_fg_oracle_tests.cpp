#include "guided_fg_oracle.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;

TEST_CASE("FG photon oracle traces scattering and estimates diffuse photon density", "[renderer][guided-fg][oracle]")
{
    FgOracleTriangle floor{{-10, -10, 0}, {10, -10, 0}, {0, 10, 0}, {}};
    floor.Material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    floor.Material.BaseColor = {0.5F, 0.5F, 0.5F};
    const StaticArray<math::Vector3, FG_ORACLE_DEPTH> samples{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
    FgOraclePhotons photons{};
    REQUIRE(TraceFgOraclePhotons({&floor, 1}, {0, 0, 1}, {0, 0, -1}, {2, 2, 2}, samples, photons) == true);
    REQUIRE(photons[0].IsValid == true);
    CHECK(photons[0].IsCaustic == false);
    CHECK(photons[1].IsValid == false);
    CHECK(photons[0].PositionWorld.Z == 0);
    const math::Vector3d density = GatherFgOraclePhotons({photons.GetData(), photons.GetSize()},
                                                         {0, 0, 0},
                                                         {0, 0, 1},
                                                         {0, 0, 1},
                                                         floor.Material,
                                                         1,
                                                         false);
    constexpr float64 TOLERANCE = 1e-7;
    CHECK(math::Abs(density.X - 1 / (math::kPi * math::kPi)) < TOLERANCE);
    CHECK(GatherFgOraclePhotons({photons.GetData(), photons.GetSize()},
                                {0, 0, 0},
                                {0, 0, 1},
                                {0, 0, 1},
                                floor.Material,
                                1,
                                true)
              .X == 0);
    CHECK(GatherFgOraclePhotons({photons.GetData(), photons.GetSize()},
                                {0, 0, 2},
                                {0, 0, 1},
                                {0, 0, 1},
                                floor.Material,
                                1,
                                false)
              .X == 0);
}
TEST_CASE("FG guide mixture preserves emitted energy and reconnection is reversible", "[renderer][guided-fg][oracle]")
{
    constexpr uint32 CELLS = 16;
    constexpr uint32 UNIFORM_PATHS = 7;
    constexpr float64 TOLERANCE = 1e-12;
    float64 energy = 0;
    for (uint32 cell = 0; cell < CELLS; ++cell)
    {
        const uint32 paths = cell + 1;
        const float64 expectedCount = paths + static_cast<float64>(UNIFORM_PATHS) / CELLS;
        energy += expectedCount * ComputeFgOracleFluxScale(paths, UNIFORM_PATHS);
    }
    CHECK(math::Abs(energy - 1) < TOLERANCE);
    const math::Vector3d oldOffsetWorld{0, 0, 1};
    const math::Vector3d newOffsetWorld{1, 0, 2};
    const math::Vector3d normalWorld{0, 0, 1};
    const float64 forward = ComputeFgOracleJacobian(oldOffsetWorld, newOffsetWorld, normalWorld);
    const float64 reverse = ComputeFgOracleJacobian(newOffsetWorld, oldOffsetWorld, normalWorld);
    CHECK(math::Abs(forward * reverse - 1) < TOLERANCE);
    CHECK(ComputeFgOracleJacobian({}, newOffsetWorld, normalWorld) == 0);
    const float64 first = ComputeFgOraclePairWeight(2, 1, 0.5, 1);
    const float64 second = ComputeFgOraclePairWeight(1, 2, 1, 0.5);
    CHECK(first + second == 1);
    CHECK(ComputeFgOraclePairWeight(1, 1, 0, 0) == 0);
}
TEST_CASE("FG photon oracle distinguishes a glossy-to-diffuse caustic", "[renderer][guided-fg][oracle]")
{
    StaticArray<FgOracleTriangle, 2> triangles{};
    triangles[0] = {{-10, -10, 10}, {10, -10, -10}, {0, 10, 0}, {}};
    triangles[0].Material.Scattering.Model = ludus::content::scene_format::MaterialModel::Conductor;
    triangles[0].Material.Scattering.Eta = {{0.2F, 0.2F, 0.2F}};
    triangles[0].Material.Scattering.K = {{3, 3, 3}};
    triangles[0].Material.Scattering.AlphaU = 0.0001F;
    triangles[0].Material.Scattering.AlphaV = 0.0001F;
    triangles[1] = {{2, -10, -10}, {2, -10, 10}, {2, 10, 0}, {}};
    triangles[1].Material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    const StaticArray<math::Vector3, FG_ORACLE_DEPTH> samples{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
    FgOraclePhotons photons{};
    REQUIRE(TraceFgOraclePhotons({triangles.GetData(), triangles.GetSize()},
                                 {0, 0, 1},
                                 {0, 0, -1},
                                 {1, 1, 1},
                                 samples,
                                 photons) == true);
    CHECK(photons[0].IsValid == false);
    REQUIRE(photons[1].IsValid == true);
    CHECK(photons[1].IsCaustic == true);
    CHECK(photons[1].Flux.X > 0);
    CHECK(photons[1].Flux.X <= 1);
}

TEST_CASE("FG fixed-radius density smooths a step and gathers from a close disconnected plane",
          "[renderer][guided-fg][oracle]")
{
    // Thanks to Hey and Purgathofer, "Advanced Radiance Estimation for Photon Map Global
    // Illumination", Computer Graphics Forum 21(3), https://doi.org/10.1111/1467-8659.00704.
    // This control integrates the ordinary disk across a half-plane edge and keeps its
    // full-area normalization, so a geometric support correction has an independent baseline.
    constexpr float64 RADIUS_WORLD = 0.25;
    constexpr usize CELLS_PER_RADIUS = 48;
    constexpr float64 CELL_WIDTH_WORLD = RADIUS_WORLD / CELLS_PER_RADIUS;
    constexpr float64 CELL_AREA_WORLD = CELL_WIDTH_WORLD * CELL_WIDTH_WORLD;
    constexpr math::Vector3d NORMAL_WORLD{0, 0, 1};
    renderer::ReferenceBsdf receiver;
    receiver.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    receiver.BaseColor = {1, 1, 1};
    Array<FgOraclePhoton> photons;
    for (usize row = 0; row < 2 * CELLS_PER_RADIUS; ++row)
    {
        for (usize column = 0; column < 2 * CELLS_PER_RADIUS; ++column)
        {
            const float64 xWorld = (static_cast<float64>(column) + 0.5) * CELL_WIDTH_WORLD - 2 * RADIUS_WORLD;
            const float64 yWorld = (static_cast<float64>(row) + 0.5) * CELL_WIDTH_WORLD - RADIUS_WORLD;
            const math::Vector3d flux{CELL_AREA_WORLD, CELL_AREA_WORLD, CELL_AREA_WORLD};
            REQUIRE(photons.TryAdd({{xWorld, yWorld, 0}, NORMAL_WORLD, NORMAL_WORLD, flux, true, true}) == true);
        }
    }
    const BorrowedView<const FgOraclePhoton> records{photons.GetData(), photons.GetSize()};
    const auto measure = [&](math::Vector3d positionWorld) {
        return GatherFgOraclePhotons(records, positionWorld, NORMAL_WORLD, NORMAL_WORLD, receiver, RADIUS_WORLD, true)
                   .X *
               math::kPi;
    };
    // Area of a disk cap cut at half the radius, as a fraction of the full disk.
    constexpr float64 CAP_ANGLE_DIVISOR = 3;
    constexpr float64 CAP_TRIANGLE_DIVISOR = 4;
    const float64 cap = 1.0 / CAP_ANGLE_DIVISOR - math::Sqrt(CAP_ANGLE_DIVISOR) / (CAP_TRIANGLE_DIVISOR * math::kPi);
    // Midpoint cell membership approximates the circular boundary with a grid.
    constexpr float64 GRID_TOLERANCE = 0.015;
    CHECK(math::Abs(measure({-RADIUS_WORLD, 0, 0}) - 1) < GRID_TOLERANCE);
    CHECK(math::Abs(measure({-RADIUS_WORLD / 2, 0, 0}) - (1 - cap)) < GRID_TOLERANCE);
    CHECK(math::Abs(measure({0, 0, 0}) - 0.5) < GRID_TOLERANCE);
    CHECK(math::Abs(measure({RADIUS_WORLD / 2, 0, 0}) - cap) < GRID_TOLERANCE);
    CHECK(measure({RADIUS_WORLD, 0, 0}) == 0);

    // The near probe belongs to a plane with no incident photons of its own. Its leakage
    // is the intersection of that offset sphere with the uniformly illuminated plane.
    constexpr float64 NEAR_PLANE_FRACTION = 0.05;
    constexpr float64 FAR_PLANE_FRACTION = 0.125;
    const float64 leaked = measure({-RADIUS_WORLD, 0, NEAR_PLANE_FRACTION * RADIUS_WORLD});
    CHECK(math::Abs(leaked - (1 - NEAR_PLANE_FRACTION * NEAR_PLANE_FRACTION)) < GRID_TOLERANCE);
    CHECK(measure({-RADIUS_WORLD, 0, FAR_PLANE_FRACTION * RADIUS_WORLD}) == 0);
}
