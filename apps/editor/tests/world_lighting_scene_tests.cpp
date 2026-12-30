#include "internal/render_scene.h"
#include "internal/world_lighting_coverage.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
TEST_CASE("World lighting counts a shared emitter's flux per placement", "[editor][world][world-lighting]")
{
    // The first triangle spans a 2 by 1 metre box. The second fits inside the same bounds, so adding it
    // changes only the numerator of the lighting estimate. The box has 4 square metres of surface.
    RenderScene scene;
    scene.Lit = true;
    scene.Meshes.resize(1);
    scene.Meshes[0].Positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    scene.Meshes[0].Indices = {0, 1, 2};
    scene.Surfaces.resize(1);
    PreviewSurface& surface = scene.Surfaces[0];
    surface.Emission = {1, 1, 1};
    surface.IsEmissionTwoSided = true;
    surface.HasEmissionPower = true;
    constexpr foundation::float32 LUMENS_PER_PLACEMENT = 0.03F;
    surface.EmissionPower = LUMENS_PER_PLACEMENT;
    PreviewObject lamp;
    lamp.Surface = 0;
    lamp.Transform.Columns[0].X = 2;
    scene.Objects.append(lamp);
    const WorldLightingSummary single = SummarizeWorldLighting(scene, true);
    REQUIRE(single.EmittedLumens == Catch::Approx(LUMENS_PER_PLACEMENT));
    REQUIRE(DescribeWorldLighting(single).Repair == WorldLightingRepair::AddSun);

    // Mirrored, with half the first triangle's area.
    lamp.Transform.Columns[0] = {0, -1, 0};
    lamp.Transform.Columns[1] = {-1, 0, 0};
    lamp.Transform.Translation = {2, 1, 0};
    scene.Objects.append(lamp);
    const WorldLightingSummary pair = SummarizeWorldLighting(scene, true);
    CHECK(pair.EmissiveObjectCount == 2);
    CHECK(pair.EmittedLumens == Catch::Approx(2 * LUMENS_PER_PLACEMENT));
    const WorldLightingCoverage coverage = DescribeWorldLighting(pair);
    CHECK(coverage.Warning.isEmpty() == true);
    CHECK(coverage.Repair == WorldLightingRepair::None);

    SECTION("Radiance scales with the placed area and number of emitting sides")
    {
        surface.HasEmissionPower = false;
        constexpr foundation::float64 TOTAL_AREA_SQUARE_METRES = 1.5;
        CHECK(SummarizeWorldLighting(scene, true).EmittedLumens ==
              Catch::Approx(2 * foundation::math::kPi * TOTAL_AREA_SQUARE_METRES));
    }
    SECTION("Zero requested flux overrides a nonzero emission colour")
    {
        surface.EmissionPower = 0;
        const WorldLightingSummary dark = SummarizeWorldLighting(scene, true);
        CHECK(dark.EmissiveObjectCount == 0);
        CHECK(dark.EmittedLumens == 0);
    }
    SECTION("Display-only surfaces do not light the World")
    {
        surface.IsEmissionDisplayOnly = true;
        CHECK(SummarizeWorldLighting(scene, true).EmittedLumens == 0);
    }
    SECTION("Collapsed triangles cannot emit the requested flux")
    {
        scene.Meshes[0].Indices = {0, 1, 1};
        const WorldLightingSummary collapsed = SummarizeWorldLighting(scene, true);
        CHECK(collapsed.EmittedLumens == 0);
        CHECK(collapsed.EmissiveObjectCount == 0);
    }
}
} // namespace ludus::editor
