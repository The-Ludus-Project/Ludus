// CPU checks of analytic scene surfaces (issue 3684): the public picking trace against the independent mixed-scene
// oracle, the preparation of their records and materials, and every admission failure. No GPU is used.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "mixed_query_oracle.h"
#include "mixed_query_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace testing = ludus::graphics::renderer::testing;

namespace
{
constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
constexpr float64 TOLERANCE = 1e-9;
constexpr float64 FAR_DISTANCE = 1000;

renderer::RenderGraphSceneDescription Describe(const testing::MixedQueryScene& source,
                                               renderer::SceneShaderDiagnostics& outDiagnostics)
{
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    description.DiagnosticsOrNull = &outDiagnostics;
    return description;
}
rhi::RasterStatus Build(const renderer::RenderGraphSceneDescription& description,
                        core::UniquePtr<renderer::internal::ReferenceJob>& outJob)
{
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    return renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, outJob);
}
} // namespace

TEST_CASE("Analytic surface picking agrees with the independent oracle", "[renderer][analytic-surface]")
{
    const testing::MixedQueryScene source;
    renderer::internal::ReferenceSceneData empty;
    constexpr uint32 DIRECTIONS = 512;
    // The golden angle in radians spreads directions over the sphere.
    constexpr float64 GOLDEN_ANGLE = 2.399963229728653;
    const StaticArray<math::Vector3d, 3> origins{{{0, -7, 2}, {0, 2, 1}, {1, -10, -3}}};
    uint32 hitCount = 0;
    for (const math::Vector3d& origin : origins)
    {
        for (uint32 index = 0; index < DIRECTIONS; ++index)
        {
            const float64 z = 1 - (2.0 * index + 1) / DIRECTIONS;
            const float64 radius = std::sqrt(1 - z * z);
            const math::Vector3d direction{radius * std::cos(GOLDEN_ANGLE * index),
                                           radius * std::sin(GOLDEN_ANGLE * index),
                                           z};
            const testing::MixedQueryOracleHit expected =
                testing::TraceMixedQueryOracle(empty,
                                               source,
                                               {origin, direction, 0, FAR_DISTANCE},
                                               false,
                                               LUDUS_SCENE_PRIMITIVE_KIND_NONE,
                                               0);
            renderer::AnalyticSurfaceHit hit;
            const bool isHit = renderer::TryTraceAnalyticSurfaces(source.Inputs.AnalyticSurfaces,
                                                                  origin,
                                                                  direction,
                                                                  0,
                                                                  FAR_DISTANCE,
                                                                  hit);
            CAPTURE(index, origin.X, origin.Y, origin.Z);
            REQUIRE(isHit == (expected.Kind != LUDUS_SCENE_PRIMITIVE_KIND_NONE));
            if (isHit == false)
            {
                continue;
            }
            ++hitCount;
            CHECK(hit.Index == expected.Index);
            CHECK(hit.SourceId == expected.SourceId);
            CHECK(hit.IsFrontFace == expected.IsFrontFace);
            CHECK(math::Abs(hit.DistanceWorld - expected.DistanceWorld) <= TOLERANCE * (1 + expected.DistanceWorld));
            CHECK(math::Dot(hit.NormalWorld, expected.NormalWorld) >= 1 - TOLERANCE);
        }
    }
    CHECK(hitCount > DIRECTIONS);
}

TEST_CASE("Analytic surface picking resolves ties, parallel rays and unbounded distances",
          "[renderer][analytic-surface]")
{
    const testing::MixedQueryScene source;
    const auto trace =
        [&source](math::Vector3d origin, math::Vector3d direction, renderer::AnalyticSurfaceHit& outHit) {
            return renderer::TryTraceAnalyticSurfaces(source.Inputs.AnalyticSurfaces,
                                                      origin,
                                                      direction,
                                                      0,
                                                      std::numeric_limits<float64>::infinity(),
                                                      outHit);
        };
    renderer::AnalyticSurfaceHit hit;
    // Coincident floors: the lower source, submitted second.
    REQUIRE(trace({0, -10, 1}, {0, 0, -1}, hit) == true);
    CHECK(hit.SourceId == MIXED_QUERY_SOURCE_FLOOR);
    CHECK(hit.DistanceWorld == 1);
    // Parallel to both planes, then inside one: the output keeps the earlier hit.
    CHECK(trace({0, -10, 3}, {-1, 0, 0}, hit) == false);
    CHECK(trace({0, -10, 0}, {1, 0, 0}, hit) == false);
    CHECK(hit.SourceId == MIXED_QUERY_SOURCE_FLOOR);
    // The half-plane stops the ray above its edge and passes the one below.
    CHECK(trace({0, -10, 1.75}, {1, 0, 0}, hit) == false);
    REQUIRE(trace({0, -10, 3}, {1, 0, 0}, hit) == true);
    CHECK(hit.SourceId == MIXED_QUERY_SOURCE_HALF);
    CHECK(hit.DistanceWorld == 20);
    // A mirrored ellipsoid keeps its outward front side.
    REQUIRE(trace({3, -4, .5}, {0, 1, 0}, hit) == true);
    CHECK(hit.SourceId == MIXED_QUERY_SOURCE_ELLIPSOID);
    CHECK(hit.IsFrontFace == true);
    CHECK(hit.DistanceWorld == 5.25);
    CHECK(hit.NormalWorld.Y == -1);
}

TEST_CASE("Analytic surfaces stay outside the triangle hierarchy and the scene bounds", "[renderer][analytic-surface]")
{
    const testing::MixedQueryScene source;
    renderer::SceneShaderDiagnostics diagnostics;
    renderer::RenderGraphSceneDescription description = Describe(source, diagnostics);
    core::UniquePtr<renderer::internal::ReferenceJob> mixed;
    REQUIRE(Build(description, mixed) == rhi::RasterStatus::Ready);
    description.Inputs.AnalyticSurfaces = {};
    core::UniquePtr<renderer::internal::ReferenceJob> triangles;
    REQUIRE(Build(description, triangles) == rhi::RasterStatus::Ready);
    CHECK(mixed->Scene.Triangles.GetSize() == triangles->Scene.Triangles.GetSize());
    CHECK(mixed->Scene.Nodes.GetSize() == triangles->Scene.Nodes.GetSize());
    CHECK(mixed->Scene.Bounds.Min == triangles->Scene.Bounds.Min);
    CHECK(mixed->Scene.Bounds.Max == triangles->Scene.Bounds.Max);
    CHECK(triangles->AnalyticSurfaces.IsEmpty() == true);
    REQUIRE(mixed->AnalyticSurfaces.GetSize() == source.Surfaces.GetSize());
    for (usize index = 0; index < source.Surfaces.GetSize(); ++index)
    {
        const renderer::internal::ReferenceAnalyticSurface& admitted = mixed->AnalyticSurfaces[index];
        CHECK(admitted.Instance == source.Items.GetSize() + index);
        CHECK(admitted.Surface.SourceId == source.Surfaces[index].SourceId);
        const renderer::ReferenceBsdf& bsdf = mixed->Scene.Instances[admitted.SurfaceIndex].Surface->Bsdf;
        CHECK(bsdf.BaseColor == source.Materials[source.Surfaces[index].MaterialIndex].BaseColor);
        CHECK(bsdf.Roughness == source.Materials[source.Surfaces[index].MaterialIndex].Roughness);
    }
}

TEST_CASE("A scene of analytic surfaces alone prepares without triangles", "[renderer][analytic-surface]")
{
    const testing::MixedQueryScene source;
    renderer::SceneShaderDiagnostics diagnostics;
    renderer::RenderGraphSceneDescription description = Describe(source, diagnostics);
    description.Meshes = {};
    description.Items = {};
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(Build(description, job) == rhi::RasterStatus::Ready);
    CHECK(job->Scene.Triangles.IsEmpty() == true);
    CHECK(job->AnalyticSurfaces.GetSize() == source.Surfaces.GetSize());
}

TEST_CASE("Analytic surface admission names the refused instance", "[renderer][analytic-surface]")
{
    testing::MixedQueryScene source;
    renderer::SceneShaderDiagnostics diagnostics;
    const auto build = [&source, &diagnostics](bool areErrorsAllowed) {
        diagnostics = {};
        renderer::RenderGraphSceneDescription description = Describe(source, diagnostics);
        description.AreErrorsAllowed = areErrorsAllowed;
        core::UniquePtr<renderer::internal::ReferenceJob> job;
        return Build(description, job);
    };
    constexpr usize SPHERE = 3;
    SECTION("Shape")
    {
        source.Surfaces[SPHERE].ShapeToWorld.Columns[0] = {};
        CHECK(build(false) == rhi::RasterStatus::InvalidDescription);
        CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::Shape);
        CHECK(diagnostics.ErrorSourceId == MIXED_QUERY_SOURCE_SPHERE);
    }
    SECTION("Missing material")
    {
        source.Surfaces[SPHERE].MaterialIndex = testing::MixedQueryScene::MaterialCount;
        CHECK(build(false) == rhi::RasterStatus::InvalidDescription);
        CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::MissingMaterial);
        CHECK(diagnostics.ErrorSourceId == MIXED_QUERY_SOURCE_SPHERE);
        // The diagnostic policy draws the error material and keeps the named cause.
        CHECK(build(true) == rhi::RasterStatus::Ready);
        CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::MissingMaterial);
    }
    SECTION("Masked, textured or emissive material")
    {
        for (const uint32 material : {testing::MixedQueryScene::Masked, testing::MixedQueryScene::Lamp})
        {
            CAPTURE(material);
            source.Surfaces[SPHERE].MaterialIndex = material;
            CHECK(build(false) == rhi::RasterStatus::Unsupported);
            CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::UnsupportedMaterial);
            CHECK(diagnostics.ErrorSourceId == MIXED_QUERY_SOURCE_SPHERE);
            CHECK(diagnostics.ErrorMaterial == material);
        }
    }
    SECTION("Capacity")
    {
        Array<renderer::AnalyticSurface> surfaces;
        REQUIRE(surfaces.TryResize(usize{renderer::MAX_ANALYTIC_SURFACES} + 1) == true);
        for (usize index = 0; index < surfaces.GetSize(); ++index)
        {
            surfaces[index].SourceId = index + 1;
            surfaces[index].MaterialIndex = testing::MixedQueryScene::Floor;
        }
        source.Inputs.AnalyticSurfaces = {surfaces.GetData(), surfaces.GetSize()};
        CHECK(build(false) == rhi::RasterStatus::CapacityExceeded);
        CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::Capacity);
        source.Inputs.AnalyticSurfaces = {surfaces.GetData(), renderer::MAX_ANALYTIC_SURFACES};
        CHECK(build(false) == rhi::RasterStatus::Ready);
    }
}
