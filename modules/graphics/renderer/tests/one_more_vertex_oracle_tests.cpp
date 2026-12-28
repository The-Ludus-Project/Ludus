#include "one_more_vertex_oracle.h"
#include "thin_emitter_scene.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace
{
constexpr usize SURFACE_COUNT = 3;
constexpr usize TRIANGLE_COUNT = 5;
constexpr usize CORNER_COUNT = 3;
struct SparseReflector final
{
    StaticArray<renderer::internal::ReferenceSurfaceData, SURFACE_COUNT> Surfaces;
    renderer::internal::ReferenceSceneData Scene;
    SparseReflector()
    {
        for (renderer::internal::ReferenceSurfaceData& surface : Surfaces)
        {
            surface.Bsdf.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
            surface.Bsdf.BaseColor = {0.8F, 0.8F, 0.8F};
            surface.IsEmissionTwoSided = false;
        }
        Surfaces[2].Emission = {8, 8, 8};
        Surfaces[2].Bsdf.BaseColor = {};
        REQUIRE(Scene.Instances.TryResize(SURFACE_COUNT) == true);
        REQUIRE(Scene.Triangles.TryResize(TRIANGLE_COUNT) == true);
        Scene.InstanceCount = SURFACE_COUNT;
        const StaticArray<math::Vector3, TRIANGLE_COUNT * CORNER_COUNT> positions{{
            {-10, -10, 0.5F},
            {-10, 10, 0.5F},
            {10, -10, 0.5F},
            {10, -10, 0.5F},
            {-10, 10, 0.5F},
            {10, 10, 0.5F},
            {0.8F, -0.2F, -0.2F},
            {0.8F, -0.2F, 0.2F},
            {0.8F, 0.2F, -0.2F},
            {0.8F, 0.2F, -0.2F},
            {0.8F, -0.2F, 0.2F},
            {0.8F, 0.2F, 0.2F},
            {-0.6F, -0.2F, -0.5F},
            {-0.4F, -0.2F, -0.5F},
            {-0.5F, 0.2F, -0.5F},
        }};
        for (uint32 index = 0; index < TRIANGLE_COUNT; ++index)
        {
            renderer::internal::ReferenceTriangle& triangle = Scene.Triangles[index];
            triangle.Instance = index / 2;
            triangle.Primitive = index % 2;
            triangle.Error = {0.00001F, 0.00001F, 0.00001F};
            for (usize corner = 0; corner < CORNER_COUNT; ++corner)
            {
                triangle.Positions[corner] = positions[index * CORNER_COUNT + corner];
                triangle.Colors[corner] = {1, 1, 1, 1};
            }
            const math::Vector3 crossWorld = math::Cross(triangle.Positions[1] - triangle.Positions[0],
                                                         triangle.Positions[2] - triangle.Positions[0]);
            triangle.Area = math::Length(crossWorld) * 0.5F;
            triangle.GeometricNormal = crossWorld / math::Length(crossWorld);
            for (math::Vector3& normalWorld : triangle.Normals)
            {
                normalWorld = triangle.GeometricNormal;
            }
        }
        for (usize index = 0; index < SURFACE_COUNT; ++index)
        {
            Scene.Instances[index].Surface = &Surfaces[index];
            Scene.Instances[index].FirstTriangle = index * 2;
            Scene.Instances[index].TriangleCount = index == 2 ? 1 : 2;
        }
        REQUIRE(Scene.Emitters.TryAdd(4) == true);
        REQUIRE(renderer::internal::BuildReferenceBvh(Scene) == ludus::graphics::rhi::RasterStatus::Ready);
    }
};
} // namespace

TEST_CASE("CPU hierarchical geometry sampling retains support and reduces sparse-reflector variance",
          "[renderer][one-more-vertex-nee][cpu]")
{
    SparseReflector fixture;
    renderer::testing::OneMoreVertexOracle oracle;
    REQUIRE(oracle.Build(fixture.Scene) == true);
    for (uint32 receiver = 0; receiver < TRIANGLE_COUNT; ++receiver)
    {
        CHECK(math::Abs(oracle.IntegratePdf(fixture.Scene, receiver, 4) - 1) < 0.00001F);
    }
    constexpr usize ESTIMATOR_COUNT = 3;
    constexpr uint32 SAMPLE_COUNT = 4096;
    const math::RandomKey key{42};
    StaticArray<float64, ESTIMATOR_COUNT> sums{};
    StaticArray<float64, ESTIMATOR_COUNT> squares{};
    ludus::graphics::rhi::RayInput ray;
    ray.Origin[2] = -1;
    ray.Direction[2] = 1;
    ray.MaxDistance = 2;
    for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        for (uint32 estimator = 0; estimator < ESTIMATOR_COUNT; ++estimator)
        {
            math::Vector3 emission;
            math::Vector3 direct;
            math::Vector3 indirect;
            const math::Vector3 total =
                oracle.Evaluate(fixture.Scene, ray, key, 0, sample, estimator, emission, direct, indirect);
            REQUIRE(math::IsFinite(total) == true);
            REQUIRE(indirect.X >= 0);
            const float64 value = static_cast<float64>(indirect.X);
            sums[estimator] += value;
            squares[estimator] += value * value;
        }
    }
    StaticArray<float64, ESTIMATOR_COUNT> means{};
    StaticArray<float64, ESTIMATOR_COUNT> variances{};
    for (usize estimator = 0; estimator < ESTIMATOR_COUNT; ++estimator)
    {
        means[estimator] = sums[estimator] / SAMPLE_COUNT;
        variances[estimator] = squares[estimator] / SAMPLE_COUNT - means[estimator] * means[estimator];
        INFO("estimator " << estimator << " mean " << means[estimator] << " variance " << variances[estimator]);
        CHECK(means[estimator] > 0);
    }
    INFO("MIS=" << means[0] << ", geometry=" << means[1] << ", BSDF=" << means[2]);
    const float64 uncertainty = 6 * math::Sqrt((variances[1] + variances[2]) / SAMPLE_COUNT);
    CHECK(math::Abs(means[1] - means[2]) < uncertainty);
    CHECK(math::Abs(means[0] - means[1]) < uncertainty);
    CHECK(variances[1] < variances[2] * 0.25);
}

TEST_CASE("CPU geometry samples on an uncovered reflector are null events with fixed-mip material maps",
          "[renderer][one-more-vertex-nee][cpu]")
{
    SparseReflector fixture;
    constexpr usize TEXEL_BYTES = 4;
    const StaticArray<uint8, TEXEL_BYTES> color{{128, 192, 255, 0}};
    const StaticArray<uint8, TEXEL_BYTES> surface{{128, 128, 255, 255}};
    const StaticArray<uint8, TEXEL_BYTES> emission{{255, 128, 64, 255}};
    fixture.Surfaces[1].Alpha = renderer::MaterialAlpha::Masked;
    fixture.Surfaces[1].HasTexture = true;
    fixture.Surfaces[1].HasSurfaceMap = true;
    fixture.Surfaces[2].HasEmissionMap = true;
    fixture.Scene.Instances[1].Texture =
        {color.GetData(), color.GetSize(), TEXEL_BYTES, 1, 1, ludus::graphics::rhi::RasterFormat::Rgba8Unorm};
    fixture.Scene.Instances[1].SurfaceMap =
        {surface.GetData(), surface.GetSize(), TEXEL_BYTES, 1, 1, ludus::graphics::rhi::RasterFormat::Rgba8Unorm};
    fixture.Scene.Instances[2].EmissionMap =
        {emission.GetData(), emission.GetSize(), TEXEL_BYTES, 1, 1, ludus::graphics::rhi::RasterFormat::Rgba8Unorm};
    renderer::testing::OneMoreVertexOracle oracle;
    REQUIRE(oracle.Build(fixture.Scene) == true);
    ludus::graphics::rhi::RayInput ray;
    ray.Origin[2] = -1;
    ray.Direction[2] = 1;
    ray.MaxDistance = 2;
    constexpr uint32 SAMPLE_COUNT = 256;
    constexpr uint32 ESTIMATOR_COUNT = 3;
    for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        for (uint32 estimator = 0; estimator < ESTIMATOR_COUNT; ++estimator)
        {
            math::Vector3 emissionRadiance;
            math::Vector3 direct;
            math::Vector3 indirect;
            const math::Vector3 total =
                oracle.Evaluate(fixture.Scene, ray, {42}, 0, sample, estimator, emissionRadiance, direct, indirect);
            REQUIRE(math::IsFinite(total) == true);
            CHECK(indirect.X == 0);
            CHECK(indirect.Y == 0);
            CHECK(indirect.Z == 0);
            CHECK(direct.X > direct.Y);
            CHECK(direct.Y > direct.Z);
        }
    }
}

namespace
{
namespace thin = ludus::graphics::renderer::testing;
/// A thin-emitter variant as reference data: one surface each for the receiver, the wire and the blocker. The scene
/// borrows this object's surfaces, so it is neither copied nor moved.
struct ThinEmitterReference final
{
    static constexpr usize RECEIVER_SURFACE = 0;
    static constexpr usize WIRE_SURFACE = 1;
    static constexpr usize BLOCKER_SURFACE = 2;
    StaticArray<renderer::internal::ReferenceSurfaceData, SURFACE_COUNT> Surfaces;
    renderer::internal::ReferenceSceneData Scene;
    explicit ThinEmitterReference(thin::ThinEmitterVariant variant)
    {
        for (renderer::internal::ReferenceSurfaceData& surface : Surfaces)
        {
            surface.Bsdf.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
            surface.Bsdf.BaseColor = {};
            surface.IsEmissionTwoSided = false;
        }
        Surfaces[RECEIVER_SURFACE].Bsdf.BaseColor = thin::THIN_RECEIVER_ALBEDO;
        Surfaces[WIRE_SURFACE].Emission = {thin::WIRE_RADIANCE, thin::WIRE_RADIANCE, thin::WIRE_RADIANCE};
        const thin::ThinEmitterQuads quads = thin::MakeThinEmitterQuads(variant);
        const usize quadCount = thin::GetThinEmitterQuadCount(variant);
        const usize surfaceCount = variant == thin::ThinEmitterVariant::Blocked ? SURFACE_COUNT : SURFACE_COUNT - 1;
        REQUIRE(Scene.Instances.TryResize(surfaceCount) == true);
        REQUIRE(Scene.Triangles.TryResize(quadCount * 2) == true);
        Scene.InstanceCount = surfaceCount;
        for (uint32 index = 0; index < Scene.Triangles.GetSize(); ++index)
        {
            const usize quad = index / 2;
            const usize surface = quad == thin::THIN_RECEIVER_QUAD  ? RECEIVER_SURFACE
                                  : quad == thin::THIN_BLOCKER_QUAD ? BLOCKER_SURFACE
                                                                    : WIRE_SURFACE;
            renderer::internal::ReferenceInstance& instance = Scene.Instances[surface];
            instance.Surface = &Surfaces[surface];
            if (instance.TriangleCount == 0)
            {
                instance.FirstTriangle = index;
            }
            renderer::internal::ReferenceTriangle& triangle = Scene.Triangles[index];
            triangle.Instance = static_cast<uint32>(surface);
            triangle.Primitive = static_cast<uint32>(instance.TriangleCount);
            ++instance.TriangleCount;
            for (usize corner = 0; corner < CORNER_COUNT; ++corner)
            {
                triangle.Positions[corner] =
                    quads[quad][thin::THIN_EMITTER_TRIANGULATION[(index % 2) * CORNER_COUNT + corner]];
                triangle.Colors[corner] = {1, 1, 1, 1};
            }
            // Position error as scene preparation bounds it: affine rounding plus the triangle's extent.
            constexpr float32 EXTENT_ERROR = 2e-6F;
            float32 extentWorld = 0;
            for (const math::Vector3& positionWorld : triangle.Positions)
            {
                const math::Vector3 errorWorld = renderer::internal::ComputeReferencePositionError({}, positionWorld);
                triangle.Error = {math::Max(triangle.Error.X, errorWorld.X),
                                  math::Max(triangle.Error.Y, errorWorld.Y),
                                  math::Max(triangle.Error.Z, errorWorld.Z)};
                const math::Vector3 edgeWorld = positionWorld - triangle.Positions[0];
                extentWorld = math::Max(
                    extentWorld,
                    math::Max(math::Abs(edgeWorld.X), math::Max(math::Abs(edgeWorld.Y), math::Abs(edgeWorld.Z))));
            }
            const float32 extentErrorWorld = extentWorld * EXTENT_ERROR;
            triangle.Error = triangle.Error + math::Vector3{extentErrorWorld, extentErrorWorld, extentErrorWorld};
            const math::Vector3 crossWorld = math::Cross(triangle.Positions[1] - triangle.Positions[0],
                                                         triangle.Positions[2] - triangle.Positions[0]);
            triangle.Area = math::Length(crossWorld) * 0.5F;
            triangle.GeometricNormal = crossWorld / math::Length(crossWorld);
            for (math::Vector3& normalWorld : triangle.Normals)
            {
                normalWorld = triangle.GeometricNormal;
            }
            if (surface == WIRE_SURFACE)
            {
                REQUIRE(Scene.Emitters.TryAdd(index) == true);
            }
        }
        REQUIRE(renderer::internal::BuildReferenceBvh(Scene) == ludus::graphics::rhi::RasterStatus::Ready);
    }
    ThinEmitterReference(const ThinEmitterReference&) = delete;
    ThinEmitterReference& operator=(const ThinEmitterReference&) = delete;
};

/// Mean direct radiance, red channel, that the oracle estimates over the receiver square [-1, 1].
float64 MeasureThinEmitterDirect(thin::ThinEmitterVariant variant)
{
    const ThinEmitterReference fixture(variant);
    renderer::testing::OneMoreVertexOracle oracle;
    REQUIRE(oracle.Build(fixture.Scene) == true);
    constexpr uint32 IMAGE_EXTENT = 16;
    constexpr uint32 SAMPLE_COUNT = 1024;
    constexpr uint32 GEOMETRY_ESTIMATOR = 1;
    const math::RandomKey key{4069};
    float64 sum = 0;
    for (uint32 pixel = 0; pixel < IMAGE_EXTENT * IMAGE_EXTENT; ++pixel)
    {
        // Parallel rays along +z start past the wire, so they see only the receiver.
        ludus::graphics::rhi::RayInput ray;
        const uint32 column = pixel % IMAGE_EXTENT;
        const uint32 row = pixel / IMAGE_EXTENT;
        ray.Origin[0] = (static_cast<float32>(column) + .5F) * 2 / IMAGE_EXTENT - 1;
        ray.Origin[1] = (static_cast<float32>(row) + .5F) * 2 / IMAGE_EXTENT - 1;
        ray.Origin[2] = 1;
        ray.Direction[2] = 1;
        ray.MaxDistance = thin::THIN_RECEIVER_DISTANCE_WORLD;
        for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
        {
            math::Vector3 emission;
            math::Vector3 direct;
            math::Vector3 indirect;
            const math::Vector3 total =
                oracle.Evaluate(fixture.Scene, ray, key, pixel, sample, GEOMETRY_ESTIMATOR, emission, direct, indirect);
            REQUIRE(math::IsFinite(total) == true);
            sum += static_cast<float64>(direct.X);
        }
    }
    return sum / (static_cast<float64>(IMAGE_EXTENT) * IMAGE_EXTENT * SAMPLE_COUNT);
}
} // namespace

TEST_CASE("The one-more-vertex oracle keeps a micrometre-scale emitter's light and its nearby blocker's shadow",
          "[renderer][one-more-vertex-nee][cpu][thin-emitter]")
{
    constexpr float64 RELATIVE_TOLERANCE = 2e-3;
    const float64 controlMean = MeasureThinEmitterDirect(thin::ThinEmitterVariant::Control);
    REQUIRE(controlMean > 0);
    const float64 thinMean = MeasureThinEmitterDirect(thin::ThinEmitterVariant::Thin);
    const float64 keptShare = thinMean * thin::WIRE_CONTROL_AREA_SCALE / controlMean;
    CAPTURE(thinMean, controlMean, keptShare);
    CHECK(math::Abs(keptShare - 1) <= RELATIVE_TOLERANCE);
    CHECK(MeasureThinEmitterDirect(thin::ThinEmitterVariant::Blocked) == 0);
}
