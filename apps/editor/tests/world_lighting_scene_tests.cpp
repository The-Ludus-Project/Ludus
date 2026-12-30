#include "internal/render_scene.h"
#include "internal/world_lighting_coverage.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QColor>
#include <QImage>

#include <limits>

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
TEST_CASE("World lighting averages an emission map over the part each lamp shows", "[editor][world][world-lighting]")
{
    using foundation::float32;
    using foundation::float64;
    // A shared image: the left half is white and the right half is black. Each lamp is a unit square.
    constexpr int IMAGE_SIDE = 8;
    RenderScene scene;
    scene.Lit = true;
    QImage pixels(IMAGE_SIDE, IMAGE_SIDE, QImage::Format_RGBA8888);
    for (int y = 0; y < IMAGE_SIDE; ++y)
    {
        for (int x = 0; x < IMAGE_SIDE; ++x)
        {
            pixels.setPixelColor(x, y, x < IMAGE_SIDE / 2 ? Qt::white : Qt::black);
        }
    }
    scene.Textures.resize(1);
    scene.Textures[0].Pixels = pixels;
    scene.Meshes.resize(1);
    PreviewMesh& mesh = scene.Meshes[0];
    mesh.Positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    mesh.Indices = {0, 1, 2, 0, 2, 3};
    scene.Surfaces.resize(1);
    PreviewSurface& surface = scene.Surfaces[0];
    surface.Emission = {1, 1, 1};
    surface.EmissionTexture = 0;
    PreviewObject lamp;
    lamp.Surface = 0;
    scene.Objects.append(lamp);
    const auto placeOnImage = [&mesh](float32 left, float32 right) {
        mesh.Uvs = {{left, 0}, {right, 0}, {right, 1}, {left, 1}};
    };
    constexpr float32 HALF_IMAGE = 0.5F;

    // The whole image, its lit half and its dark half. The image average is one half in every case.
    placeOnImage(0, 1);
    CHECK(SummarizeWorldLighting(scene, true).EmittedLumens == Catch::Approx(foundation::math::kPi / 2));
    placeOnImage(0, HALF_IMAGE);
    CHECK(SummarizeWorldLighting(scene, true).EmittedLumens == Catch::Approx(foundation::math::kPi));
    placeOnImage(HALF_IMAGE, 1);
    CHECK(SummarizeWorldLighting(scene, true).EmittedLumens == 0);

    SECTION("Coordinates past the image repeat or clamp like the renderer")
    {
        placeOnImage(1, 1 + HALF_IMAGE);
        surface.Repeat = true;
        CHECK(ComputeEmissionMapMean(scene, scene.Objects[0]) == foundation::math::Vector3{1, 1, 1});
        surface.Repeat = false;
        CHECK(ComputeEmissionMapMean(scene, scene.Objects[0]) == foundation::math::Vector3{});
    }
    SECTION("A triangle with a non-finite coordinate is left out")
    {
        placeOnImage(0, HALF_IMAGE);
        mesh.Uvs[1].X = std::numeric_limits<float32>::quiet_NaN();
        CHECK(ComputeEmissionMapMean(scene, scene.Objects[0]) == foundation::math::Vector3{1, 1, 1});
    }
    SECTION("Triangles count by world area")
    {
        // The first triangle shows white and the second black. Moving one corner makes the first three times larger.
        constexpr float32 WHITE = 0.25F;
        constexpr float32 BLACK = 0.75F;
        constexpr float32 LARGE_EDGE = 3;
        constexpr float64 WHITE_SHARE = 0.75;
        mesh.Positions = {{0, 0, 0}, {LARGE_EDGE, 0, 0}, {0, 1, 0}, {0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        mesh.Indices = {0, 1, 2, 3, 4, 5};
        mesh.Uvs = {{WHITE, 0}, {WHITE, 0}, {WHITE, 0}, {BLACK, 0}, {BLACK, 0}, {BLACK, 0}};
        CHECK(static_cast<float64>(ComputeEmissionMapMean(scene, scene.Objects[0]).X) == Catch::Approx(WHITE_SHARE));
    }
}
} // namespace ludus::editor
