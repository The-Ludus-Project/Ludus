// Mixed mesh, analytic sphere, unbounded plane and half-plane scene through scene query interface v2 (issue 3684). The
// fixture's case records and raw linear path samples, with next-event estimation and continuation, are compared with
// the independent float64 oracle (mixed_query_oracle.h) once per provider list: BVH, full scan, and analytic surfaces
// first.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "mixed_query_cases.h"
#include "mixed_query_oracle.h"
#include "mixed_query_scene.h"
#include "renderer_composite.h"
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/graphics/renderer/scene_participation.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader_layout.h>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cmath>
#include <new>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace testing = ludus::graphics::renderer::testing;
namespace threading = ludus::foundation::threading;

namespace
{
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
constexpr uint32 INVALID_INDEX = ~uint32{0};
constexpr uint32 SOURCE_HIGH_SHIFT = 32;
constexpr uint32 RESULT_MISS = 0;
constexpr uint32 RESULT_SURFACE = 1;
constexpr uint32 RESULT_FAILURE = 2;
constexpr usize VECTOR_WORDS = 4;
constexpr usize CASE_VECTORS = 11;
constexpr usize PATH_VECTORS = 4;
// float32 shader geometry against the float64 oracle, relative to the distance in metres.
constexpr float64 DISTANCE_TOLERANCE = 2e-6;
constexpr float64 POSITION_TOLERANCE = 1e-5;
constexpr float64 NORMAL_TOLERANCE = 1e-5;
constexpr float64 COLOR_TOLERANCE = 1e-6;
// A path pair with the same vertices and light samples agrees to this fraction of its radiance, or to the absolute
// floor in linear radiance for paths whose glossy throughput is nearly zero.
constexpr float64 PATH_RELATIVE_TOLERANCE = 4e-3;
constexpr float64 PATH_ABSOLUTE_TOLERANCE = 2e-3;
// Pairs that may take another branch: a float32 and a float64 path part at silhouettes and shadow edges.
constexpr uint32 MAXIMUM_DIVERGED_PATHS = MIXED_PATH_COUNT / 200;
// Two mesh quads coincide with the back plane. Off the axis the two intersection formulas round differently, so the
// distances are not equal, the tie rule does not apply and either surface may win: about 1% of the paths.
constexpr uint32 MAXIMUM_COINCIDENT_PATHS = MIXED_PATH_COUNT / 50;
// The two quads are the scene's first meshes, so their triangles come first.
constexpr uint32 COINCIDENT_TRIANGLES = 4;
// Paths that must reach a second vertex, a floor on what the samples cover.
constexpr uint32 MINIMUM_CONTINUED_PATHS = MIXED_PATH_COUNT / 4;
constexpr float64 MEAN_RELATIVE_TOLERANCE = 5e-3;
// Path vertices on a bounded field, a floor on what the Field samples cover.
constexpr uint32 MINIMUM_FIELD_VERTICES = MIXED_PATH_COUNT / 100;
// A field march converges to ten micrometres, and a grazing ray stretches that along itself.
constexpr float64 FIELD_POSITION_TOLERANCE = 5e-5;
constexpr float64 FIELD_NORMAL_TOLERANCE = 5e-4;

struct RhiGuard final
{
    LUDUS_INLINE RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
};
struct PackageLocation final
{
    std::string_view Directory;
    std::string_view File;
    bool HasAnalyticQueries = true;
};
core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const PackageLocation& location)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(location.Directory).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(location.File, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}
rhi::DeviceHandle OpenDevice(rhi::SurfaceHandle& outSurface)
{
    rhi::DeviceHandle device{};
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, outSurface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        FAIL("Mixed scene query parity requires a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    return device;
}
rhi::RasterStatus Finish(renderer::RenderGraph& inoutGraph, rhi::RasterStatus status)
{
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = inoutGraph.Poll();
    }
    return status;
}
rhi::RasterStatus Submit(renderer::RenderGraph& inoutGraph,
                         const testing::MixedQueryScene& scene,
                         const renderer::SceneShaderInputs& inputs,
                         uint64 revision,
                         renderer::RenderGraphReport& outReport)
{
    StaticArray<renderer::ViewDescription, 1> cameras{};
    cameras[0].OrthographicCamera = true;
    return Finish(inoutGraph,
                  inoutGraph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                                    {scene.Items.GetData(), scene.Items.GetSize()},
                                    {cameras.GetData(), cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    outReport,
                                    &inputs));
}

// One record of vectors, as the fixture's record structs lay them out.
struct RecordView final
{
    const uint32* WordsOrNull = nullptr;
    [[nodiscard]] uint32 GetUint(usize vector, usize component) const
    {
        return WordsOrNull[vector * VECTOR_WORDS + component];
    }
    [[nodiscard]] float64 GetFloat(usize vector, usize component) const
    {
        return static_cast<float64>(std::bit_cast<float32>(GetUint(vector, component)));
    }
    [[nodiscard]] math::Vector3d GetVector(usize vector) const
    {
        return {GetFloat(vector, 0), GetFloat(vector, 1), GetFloat(vector, 2)};
    }
};
struct FixtureOutput final
{
    Array<uint32> Cases;
    Array<uint32> Paths;
    [[nodiscard]] RecordView GetCase(usize index) const
    {
        return {Cases.GetData() + index * CASE_VECTORS * VECTOR_WORDS};
    }
    [[nodiscard]] RecordView GetPath(usize index) const
    {
        return {Paths.GetData() + index * PATH_VECTORS * VECTOR_WORDS};
    }
};
Array<uint32> ReadBuffer(rhi::DeviceHandle device,
                         renderer::RenderGraph& inoutGraph,
                         const renderer::RenderGraphPlan& plan,
                         // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): elements, then words of each.
                         uint32 workItems,
                         usize words)
{
    uint32 resource = INVALID_INDEX;
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        resource = plan.Passes[i].WorkItemCount == workItems ? plan.Passes[i].Buffer0 : resource;
    }
    REQUIRE(resource != INVALID_INDEX);
    rhi::BufferHandle buffer;
    usize bufferBytes = 0;
    REQUIRE(inoutGraph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
    const usize readBytes = words * sizeof(uint32);
    REQUIRE(bufferBytes >= readBytes);
    Array<uint32> result;
    REQUIRE(result.TryResize(words) == true);
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus status = rhi::RequestBufferReadback(device, buffer, 0, readBytes, ticket);
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(result.GetData()), readBytes) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    return result;
}
FixtureOutput RunFixture(const PackageLocation& location, const testing::MixedQueryScene& scene)
{
    RhiGuard session;
    rhi::SurfaceHandle surface{};
    const rhi::DeviceHandle device = OpenDevice(surface);
    FixtureOutput output;
    {
        renderer::RenderGraph graph;
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const renderer::RenderGraphPlan plan = package->GetPlan();
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        REQUIRE(programs.HasAnalyticQueries == location.HasAnalyticQueries);
        REQUIRE(Finish(graph, graph.Initialize(device, plan, programs)) == rhi::RasterStatus::Ready);
        renderer::RenderGraphReport report;
        const rhi::RasterStatus updated = Submit(graph, scene, scene.Inputs, 1, report);
        CAPTURE(graph.GetLastFailureStage(), report.SceneDiagnostics.AnalyticError, report.SceneDiagnostics.FieldError);
        REQUIRE(updated == rhi::RasterStatus::Ready);
        CHECK(report.UnrenderedWorldFeatures == 0);
        namespace format = ludus::content::render_graph_format;
        if (format::HasSceneCollection(plan.Passes[0].SceneIntent, format::SceneRole::Surface) == true &&
            scene.Inputs.Fields.IsEmpty() == false)
        {
            StaticArray<renderer::SceneParticipationRecord, format::SCENE_ROLE_COUNT> records;
            REQUIRE(graph.GetSceneParticipation(renderer::SceneExtraction::Drawing,
                                                MIXED_QUERY_SOURCE_FIELD_ROOM,
                                                records) == true);
            CHECK(records[static_cast<usize>(format::SceneRole::Surface)].Status ==
                  renderer::SceneParticipation::IntentionallyExcluded);
            CHECK(records[static_cast<usize>(format::SceneRole::Blocker)].Status ==
                  renderer::SceneParticipation::Covered);
        }
        rhi::SubmissionToken completion;
        REQUIRE(graph.Render(surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        const uint64 beginning = time::NowTicks();
        rhi::RasterStatus status = rhi::GetStatus(device, completion);
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(POLL_INTERVAL);
            status = rhi::GetStatus(device, completion);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        output.Cases = ReadBuffer(device,
                                  graph,
                                  plan,
                                  MIXED_QUERY_CASE_COUNT,
                                  usize{MIXED_QUERY_CASE_COUNT} * CASE_VECTORS * VECTOR_WORDS);
        output.Paths =
            ReadBuffer(device, graph, plan, MIXED_PATH_COUNT, usize{MIXED_PATH_COUNT} * PATH_VECTORS * VECTOR_WORDS);
    }
    return output;
}

// What a case must report, derived by hand from the scene. Source zero expects no surface.
struct CaseExpectation final
{
    uint32 Status = RESULT_SURFACE;
    uint32 Failure = MIXED_QUERY_NO_FAILURE;
    uint32 SurfaceQueries = 1;
    uint32 VisibilityQueries = 0;
    uint64 Source = 0;
    uint32 Kind = LUDUS_SCENE_PRIMITIVE_KIND_NONE;
    bool IsFrontFace = true;
    float64 DistanceWorld = 0; ///< Hand-computed distance in metres.
    float64 DistanceSlack = 0; ///< Extra allowance for a ray that starts at an offset origin.
};
constexpr float64 SPAWN_SLACK = 1e-3;
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): source identity, kind, then distance.
CaseExpectation ExpectSurface(uint64 source, uint32 kind, float64 distanceWorld, bool isFrontFace = true)
{
    CaseExpectation result;
    result.Source = source;
    result.Kind = kind;
    result.DistanceWorld = distanceWorld;
    result.IsFrontFace = isFrontFace;
    return result;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): status, then the query counts in record order.
CaseExpectation ExpectStatus(uint32 status, uint32 surfaceQueries, uint32 visibilityQueries)
{
    CaseExpectation result;
    result.Status = status;
    result.SurfaceQueries = surfaceQueries;
    result.VisibilityQueries = visibilityQueries;
    return result;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): failure reason, then query count.
CaseExpectation ExpectFailure(uint32 reason, uint32 surfaceQueries)
{
    CaseExpectation result = ExpectStatus(RESULT_FAILURE, surfaceQueries, 0);
    result.Failure = reason;
    return result;
}
CaseExpectation GetExpectation(uint32 index)
{
    constexpr uint32 SPHERE = LUDUS_SCENE_PRIMITIVE_KIND_SPHERE;
    constexpr uint32 PLANE = LUDUS_SCENE_PRIMITIVE_KIND_PLANE;
    constexpr uint32 HALF_PLANE = LUDUS_SCENE_PRIMITIVE_KIND_HALF_PLANE;
    constexpr uint32 TRIANGLE = LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE;
    CaseExpectation result;
    switch (index)
    {
        case MIXED_QUERY_CASE_SPHERE_OUTSIDE:
        case MIXED_QUERY_CASE_SPHERE_INCLUSIVE:
        case MIXED_QUERY_CASE_RECORD_SPHERE:
            return ExpectSurface(MIXED_QUERY_SOURCE_SPHERE, SPHERE, 5);
        case MIXED_QUERY_CASE_SPHERE_INSIDE:
            return ExpectSurface(MIXED_QUERY_SOURCE_SPHERE, SPHERE, 1, false);
        case MIXED_QUERY_CASE_SPHERE_FAR_SIDE:
            return ExpectSurface(MIXED_QUERY_SOURCE_SPHERE, SPHERE, 7, false);
        case MIXED_QUERY_CASE_SPHERE_BELOW:
        case MIXED_QUERY_CASE_PLANE_PARALLEL:
        case MIXED_QUERY_CASE_PLANE_COPLANAR:
            return ExpectStatus(RESULT_MISS, 1, 0);
        case MIXED_QUERY_CASE_PLANE:
        case MIXED_QUERY_CASE_MASK_HOLE:
        case MIXED_QUERY_CASE_RECORD_PLANE:
        case MIXED_QUERY_CASE_TIE_PLANE:
            return ExpectSurface(MIXED_QUERY_SOURCE_BACK, PLANE, 12);
        case MIXED_QUERY_CASE_PLANE_BEHIND:
            return ExpectSurface(MIXED_QUERY_SOURCE_FLOOR, PLANE, 1, false);
        case MIXED_QUERY_CASE_MIRRORED:
            return ExpectSurface(MIXED_QUERY_SOURCE_ELLIPSOID, SPHERE, 5.25);
        case MIXED_QUERY_CASE_MASK_COVERED:
            return ExpectSurface(MIXED_QUERY_SOURCE_MASK, TRIANGLE, 2);
        case MIXED_QUERY_CASE_TIE_MESH:
            return ExpectSurface(MIXED_QUERY_SOURCE_TIE_LOW, TRIANGLE, 12);
        case MIXED_QUERY_CASE_TIE_ANALYTIC:
            return ExpectSurface(MIXED_QUERY_SOURCE_FLOOR, PLANE, 1);
        case MIXED_QUERY_CASE_TIE_EXCLUDED:
            result = ExpectSurface(MIXED_QUERY_SOURCE_TIE_HIGH, TRIANGLE, 12);
            result.SurfaceQueries = 2;
            return result;
        case MIXED_QUERY_CASE_SPAWN_INSIDE:
            result = ExpectSurface(MIXED_QUERY_SOURCE_SPHERE, SPHERE, 2, false);
            result.SurfaceQueries = 2;
            result.DistanceSlack = SPAWN_SLACK;
            return result;
        case MIXED_QUERY_CASE_SPAWN_OUTSIDE:
            return ExpectStatus(RESULT_MISS, 2, 0);
        case MIXED_QUERY_CASE_HALF:
        case MIXED_QUERY_CASE_RECORD_HALF:
            return ExpectSurface(MIXED_QUERY_SOURCE_HALF, HALF_PLANE, 5);
        case MIXED_QUERY_CASE_HALF_BEHIND:
            return ExpectSurface(MIXED_QUERY_SOURCE_HALF, HALF_PLANE, 5, false);
        case MIXED_QUERY_CASE_HALF_PAST_EDGE:
            return ExpectStatus(RESULT_MISS, 1, 0);
        case MIXED_QUERY_CASE_HALF_BLOCKED:
            return ExpectStatus(RESULT_SURFACE, 0, 1);
        case MIXED_QUERY_CASE_HALF_OPEN:
        case MIXED_QUERY_CASE_CLEAR:
        case MIXED_QUERY_CASE_OPEN_HOLE:
            return ExpectStatus(RESULT_MISS, 0, 1);
        case MIXED_QUERY_CASE_BLOCKED_ANALYTIC:
        case MIXED_QUERY_CASE_BLOCKED_MESH:
            return ExpectStatus(RESULT_SURFACE, 0, 1);
        case MIXED_QUERY_CASE_SHADOW_OFFSCREEN:
        case MIXED_QUERY_CASE_SHADOW_FAR:
            return ExpectStatus(RESULT_SURFACE, 1, 1);
        case MIXED_QUERY_CASE_LIT_BESIDE:
            return ExpectStatus(RESULT_MISS, 1, 1);
        case MIXED_QUERY_CASE_RECORD_PAYLOAD:
        case MIXED_QUERY_CASE_RECORD_KIND:
            return ExpectFailure(LUDUS_SCENE_FAILURE_HIT_RECORD, 1);
        case MIXED_QUERY_CASE_ADAPTER:
            return ExpectFailure(LUDUS_SCENE_FAILURE_INTERFACE_VERSION, 1);
        default:
            return ExpectFailure(LUDUS_SCENE_FAILURE_INTERFACE_VERSION, 0);
    }
}
bool AreNear(math::Vector3d first, math::Vector3d second, float64 tolerance)
{
    return math::Abs(first.X - second.X) <= tolerance && math::Abs(first.Y - second.Y) <= tolerance &&
           math::Abs(first.Z - second.Z) <= tolerance;
}
math::Vector3d ToDouble(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

// MixedQueryCaseRecord's vectors.
// NOLINTNEXTLINE(performance-enum-size): indexes the record's vectors.
enum CaseVector : usize
{
    CaseDiagnostics,
    CaseOrigin,
    CaseDirection,
    CaseHeader,
    CaseIdentity,
    CasePayload,
    CaseSource,
    CasePosition,
    CaseNormal,
    CaseColor,
    CaseMaterial,
};
void CheckCase(const testing::MixedQueryScene& source,
               const renderer::internal::ReferenceSceneData& scene,
               const RecordView& record,
               uint32 index)
{
    const CaseExpectation expected = GetExpectation(index);
    CAPTURE(index);
    CHECK(record.GetUint(CaseDiagnostics, 0) == expected.Status);
    CHECK(record.GetUint(CaseDiagnostics, 1) == expected.Failure);
    CHECK(record.GetUint(CaseDiagnostics, 2) == expected.SurfaceQueries);
    CHECK(record.GetUint(CaseDiagnostics, 3) == expected.VisibilityQueries);
    if (expected.Source == 0)
    {
        CHECK(record.GetUint(CaseHeader, 0) == 0);
        return;
    }
    const float64 distance = record.GetFloat(CasePosition, 3);
    CHECK(record.GetUint(CaseSource, 0) == static_cast<uint32>(expected.Source));
    CHECK(record.GetUint(CaseSource, 1) == static_cast<uint32>(expected.Source >> SOURCE_HIGH_SHIFT));
    CHECK(record.GetUint(CaseSource, 2) == expected.Kind);
    CHECK((record.GetUint(CaseSource, 3) != 0) == expected.IsFrontFace);
    CHECK(math::Abs(distance - expected.DistanceWorld) <=
          DISTANCE_TOLERANCE * expected.DistanceWorld + expected.DistanceSlack);
    // The oracle answers the ray the GPU recorded, except where the case excludes its first hit.
    if (index != MIXED_QUERY_CASE_TIE_EXCLUDED)
    {
        const testing::MixedQueryOracleHit hit = testing::TraceMixedQueryOracle(scene,
                                                                                source,
                                                                                {record.GetVector(CaseOrigin),
                                                                                 record.GetVector(CaseDirection),
                                                                                 record.GetFloat(CaseOrigin, 3),
                                                                                 record.GetFloat(CaseDirection, 3)},
                                                                                false,
                                                                                LUDUS_SCENE_PRIMITIVE_KIND_NONE,
                                                                                INVALID_INDEX);
        CHECK(hit.Kind == expected.Kind);
        CHECK(hit.SourceId == expected.Source);
        CHECK(record.GetUint(CaseIdentity, 2) == hit.Index);
        CHECK(math::Abs(distance - hit.DistanceWorld) <= DISTANCE_TOLERANCE * hit.DistanceWorld);
        CHECK(AreNear(record.GetVector(CasePosition), hit.PositionWorld, POSITION_TOLERANCE) == true);
        CHECK(AreNear(record.GetVector(CaseNormal), hit.NormalWorld, NORMAL_TOLERANCE) == true);
    }
    CHECK(record.GetFloat(CaseNormal, 3) >= 1 - NORMAL_TOLERANCE);
    const uint32 material = record.GetUint(CaseMaterial, 0);
    REQUIRE(material < source.Materials.GetSize());
    CHECK(record.GetUint(CaseMaterial, 1) == 1);
    CHECK(AreNear(record.GetVector(CaseColor), ToDouble(source.Materials[material].BaseColor), COLOR_TOLERANCE) ==
          true);
    CHECK(math::Abs(record.GetFloat(CaseColor, 3) - static_cast<float64>(source.Materials[material].Roughness)) <=
          COLOR_TOLERANCE);
    if (expected.Kind != LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE)
    {
        CHECK(source.Surfaces[record.GetUint(CaseIdentity, 2)].MaterialIndex == material);
    }
    if (index == MIXED_QUERY_CASE_RECORD_SPHERE || index == MIXED_QUERY_CASE_RECORD_PLANE ||
        index == MIXED_QUERY_CASE_RECORD_HALF)
    {
        CHECK(record.GetUint(CaseMaterial, 2) == 1);
    }
}

// MixedPathRecord's vectors.
// NOLINTNEXTLINE(performance-enum-size): indexes the record's vectors.
enum PathVector : usize
{
    PathRadiance,
    PathDirect,
    PathVertices,
    PathStream,
};
bool AreRadiancesNear(math::Vector3d first, math::Vector3d second)
{
    const float64 largest = math::Max(math::Max(math::Abs(second.X), math::Abs(second.Y)), math::Abs(second.Z));
    return AreNear(first, second, PATH_ABSOLUTE_TOLERANCE + PATH_RELATIVE_TOLERANCE * largest);
}
// True for a vertex word of the back plane or of a mesh quad that coincides with it.
bool IsOnBackPlane(const testing::MixedQueryScene& source, uint32 word)
{
    const uint32 kind = word >> MIXED_PATH_KIND_SHIFT;
    const uint32 index = word & ((1U << MIXED_PATH_KIND_SHIFT) - 1);
    return kind == LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE
               ? index < COINCIDENT_TRIANGLES
               : kind == LUDUS_SCENE_PRIMITIVE_KIND_PLANE && source.Surfaces[index].SourceId == MIXED_QUERY_SOURCE_BACK;
}
void CheckPaths(const testing::MixedQueryScene& source,
                const renderer::internal::ReferenceSceneData& scene,
                const FixtureOutput& output)
{
    uint32 diverged = 0;
    uint32 coincident = 0;
    uint32 mismatched = 0;
    uint32 voxelContinuations = 0;
    uint32 fieldVertices = 0;
    uint32 analyticVertices = 0;
    uint32 triangleVertices = 0;
    uint32 lightSamples = 0;
    uint32 continued = 0;
    math::Vector3d gpuTotal{};
    math::Vector3d cpuTotal{};
    for (uint32 item = 0; item < MIXED_PATH_COUNT; ++item)
    {
        const RecordView record = output.GetPath(item);
        CAPTURE(item);
        REQUIRE(record.GetUint(PathStream, 3) == MIXED_QUERY_NO_FAILURE);
        const uint64 key = (uint64{record.GetUint(PathStream, 1)} << SOURCE_HIGH_SHIFT) | record.GetUint(PathStream, 0);
        const testing::MixedPathOracleSample expected =
            testing::TraceMixedPathOracle(scene, source, item, {{key}, record.GetUint(PathStream, 2)});
        REQUIRE(expected.IsValid == true);
        const math::Vector3d radiance = record.GetVector(PathRadiance);
        gpuTotal = gpuTotal + radiance;
        cpuTotal = cpuTotal + expected.Radiance;
        const uint32 vertexCount = static_cast<uint32>(record.GetFloat(PathRadiance, 3));
        const uint32 lightCount = static_cast<uint32>(record.GetFloat(PathDirect, 3));
        const bool hasSameCounts = vertexCount == expected.VertexCount && lightCount == expected.LightCount;
        bool hasSameVertices = true;
        bool isCoincident = false;
        for (usize vertex = 0; vertex < expected.Vertices.GetSize(); ++vertex)
        {
            const uint32 word = record.GetUint(PathVertices, vertex);
            // Only the first difference tells why two paths part.
            if (hasSameVertices == true && word != expected.Vertices[vertex])
            {
                hasSameVertices = false;
                isCoincident =
                    IsOnBackPlane(source, word) == true && IsOnBackPlane(source, expected.Vertices[vertex]) == true;
            }
            const uint32 kind = word >> MIXED_PATH_KIND_SHIFT;
            voxelContinuations += vertex > 0 && kind == LUDUS_SCENE_PRIMITIVE_KIND_VOXEL ? 1U : 0U;
            fieldVertices += kind == LUDUS_SCENE_PRIMITIVE_KIND_FIELD ? 1U : 0U;
            triangleVertices += kind == LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE ? 1U : 0U;
            analyticVertices += kind == LUDUS_SCENE_PRIMITIVE_KIND_SPHERE || kind == LUDUS_SCENE_PRIMITIVE_KIND_PLANE ||
                                        kind == LUDUS_SCENE_PRIMITIVE_KIND_HALF_PLANE
                                    ? 1U
                                    : 0U;
        }
        lightSamples += lightCount;
        continued += vertexCount > 1 ? 1U : 0U;
        if (hasSameVertices == false || hasSameCounts == false)
        {
            coincident += isCoincident == true ? 1U : 0U;
            diverged += isCoincident == true ? 0U : 1U;
            continue;
        }
        const bool isNear = AreRadiancesNear(radiance, expected.Radiance) == true &&
                            AreRadiancesNear(record.GetVector(PathDirect), expected.DirectLight) == true;
        if (isNear == false)
        {
            CAPTURE(radiance.X, radiance.Y, radiance.Z, expected.Radiance.X, expected.Radiance.Y, expected.Radiance.Z);
            CHECK(isNear == true);
            ++mismatched;
        }
    }
    CHECK(mismatched == 0);
    CHECK(diverged <= MAXIMUM_DIVERGED_PATHS);
    CHECK(coincident <= MAXIMUM_COINCIDENT_PATHS);
    // The samples exercise every representation, next-event estimation and continuation.
    if (source.Inputs.Voxels.IsEmpty() == false)
    {
        CHECK(voxelContinuations > 0);
    }
    if (source.Inputs.Fields.IsEmpty() == false)
    {
        CHECK(fieldVertices > MINIMUM_FIELD_VERTICES);
    }
    CHECK(analyticVertices > MIXED_PATH_COUNT);
    CHECK(triangleVertices > 0);
    CHECK(lightSamples > MIXED_PATH_COUNT / 2);
    CHECK(continued > MINIMUM_CONTINUED_PATHS);
    INFO("GPU mean " << gpuTotal.X / MIXED_PATH_COUNT << ' ' << gpuTotal.Y / MIXED_PATH_COUNT << ' '
                     << gpuTotal.Z / MIXED_PATH_COUNT << "; CPU mean " << cpuTotal.X / MIXED_PATH_COUNT << ' '
                     << cpuTotal.Y / MIXED_PATH_COUNT << ' ' << cpuTotal.Z / MIXED_PATH_COUNT << "; diverged "
                     << diverged << ", coincident " << coincident);
    CHECK(math::Abs(gpuTotal.X - cpuTotal.X) <= MEAN_RELATIVE_TOLERANCE * cpuTotal.X);
    CHECK(math::Abs(gpuTotal.Y - cpuTotal.Y) <= MEAN_RELATIVE_TOLERANCE * cpuTotal.Y);
    CHECK(math::Abs(gpuTotal.Z - cpuTotal.Z) <= MEAN_RELATIVE_TOLERANCE * cpuTotal.Z);
}
void CheckMixedParity(const PackageLocation& location)
{
    const testing::MixedQueryScene source;
    const FixtureOutput output = RunFixture(location, source);
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, job) ==
            rhi::RasterStatus::Ready);
    for (uint32 index = 0; index < MIXED_QUERY_CASE_COUNT; ++index)
    {
        CheckCase(source, job->Scene, output.GetCase(index), index);
    }
    CheckPaths(source, job->Scene, output);
}
} // namespace

TEST_CASE("Mixed scene queries and paths match the CPU oracle with the triangle BVH",
          "[render-graph][gpu][mixed-query][reference-compute]")
{
    CheckMixedParity({LUDUS_RG3_MIXED_QUERY_BVH_DIRECTORY, "rg2_mixed_query_bvh.lurgrt"});
}

TEST_CASE("Mixed scene queries and paths match the CPU oracle with the full triangle scan",
          "[render-graph][gpu][mixed-query][reference-compute]")
{
    CheckMixedParity({LUDUS_RG3_MIXED_QUERY_SCAN_DIRECTORY, "rg2_mixed_query_scan.lurgrt"});
}

TEST_CASE("Mixed scene queries and paths match the CPU oracle with analytic surfaces first",
          "[render-graph][gpu][mixed-query][reference-compute]")
{
    CheckMixedParity({LUDUS_RG3_MIXED_QUERY_REORDERED_DIRECTORY, "rg2_mixed_query_reordered.lurgrt"});
}

TEST_CASE("Mixed scene query provider order changes no record", "[render-graph][gpu][mixed-query][reference-compute]")
{
    const testing::MixedQueryScene source;
    const FixtureOutput first = RunFixture({LUDUS_RG3_MIXED_QUERY_BVH_DIRECTORY, "rg2_mixed_query_bvh.lurgrt"}, source);
    const FixtureOutput second =
        RunFixture({LUDUS_RG3_MIXED_QUERY_REORDERED_DIRECTORY, "rg2_mixed_query_reordered.lurgrt"}, source);
    for (uint32 index = 0; index < MIXED_QUERY_CASE_COUNT; ++index)
    {
        CAPTURE(index);
        CHECK(second.GetCase(index).GetUint(CaseDiagnostics, 0) == first.GetCase(index).GetUint(CaseDiagnostics, 0));
        CHECK(second.GetCase(index).GetUint(CaseIdentity, 2) == first.GetCase(index).GetUint(CaseIdentity, 2));
        CHECK(second.GetCase(index).GetUint(CasePosition, 3) == first.GetCase(index).GetUint(CasePosition, 3));
    }
}

TEST_CASE("A ray graph without the analytic provider rejects a scene with analytic surfaces",
          "[render-graph][gpu][mixed-query]")
{
    const testing::MixedQueryScene source;
    RhiGuard session;
    rhi::SurfaceHandle surface{};
    const rhi::DeviceHandle device = OpenDevice(surface);
    renderer::RenderGraph graph;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_MIXED_QUERY_TRIANGLES_DIRECTORY, "rg2_mixed_query_triangles.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasAnalyticQueries == false);
    REQUIRE(Finish(graph, graph.Initialize(device, package->GetPlan(), programs)) == rhi::RasterStatus::Ready);
    // The triangles alone are accepted and drawable.
    renderer::SceneShaderInputs triangles = source.Inputs;
    triangles.AnalyticSurfaces = {};
    renderer::RenderGraphReport report;
    REQUIRE(Submit(graph, source, triangles, 1, report) == rhi::RasterStatus::Ready);
    CHECK(Submit(graph, source, source.Inputs, 2, report) == rhi::RasterStatus::Unsupported);
    CHECK(graph.GetLastRejection() == renderer::RenderGraphSceneRejection::AnalyticSurfaceProvider);
    CHECK(report.SceneDiagnostics.AnalyticError == renderer::AnalyticSurfaceError::MissingProvider);
    CHECK(report.SceneDiagnostics.ErrorSourceId == source.Surfaces[0].SourceId);
    renderer::VoxelInstance grid;
    grid.SourceId = 39;
    triangles.Voxels = {&grid, 1};
    CHECK(Submit(graph, source, triangles, 3, report) == rhi::RasterStatus::Unsupported);
    CHECK(graph.GetLastRejection() == renderer::RenderGraphSceneRejection::VoxelProvider);
    CHECK(report.SceneDiagnostics.ErrorSourceId == grid.SourceId);
    triangles.Voxels = {};
    renderer::BoundedField field;
    field.SourceId = MIXED_QUERY_SOURCE_FIELD_ROOM;
    triangles.Fields = {&field, 1};
    CHECK(Submit(graph, source, triangles, 4, report) == rhi::RasterStatus::Unsupported);
    CHECK(graph.GetLastRejection() == renderer::RenderGraphSceneRejection::FieldProvider);
    CHECK(report.SceneDiagnostics.FieldError == renderer::BoundedFieldError::MissingProvider);
    CHECK(report.SceneDiagnostics.ErrorSourceId == field.SourceId);
    // The accepted scene stays drawable after every rejection.
    rhi::SubmissionToken completion;
    CHECK(graph.Render(surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
}

TEST_CASE("A provider built before half-planes rejects them instead of tracing another shape",
          "[render-graph][gpu][mixed-query]")
{
    const testing::MixedQueryScene source;
    RhiGuard session;
    rhi::SurfaceHandle surface{};
    const rhi::DeviceHandle device = OpenDevice(surface);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_MIXED_QUERY_SCAN_DIRECTORY, "rg2_mixed_query_scan.lurgrt"});
    renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasHalfPlaneQueries == true);
    programs.HasHalfPlaneQueries = false;
    renderer::RenderGraph graph;
    REQUIRE(Finish(graph, graph.Initialize(device, package->GetPlan(), programs)) == rhi::RasterStatus::Ready);
    renderer::AnalyticSurface shape = source.Surfaces[0];
    renderer::SceneShaderInputs inputs = source.Inputs;
    inputs.AnalyticSurfaces = {&shape, 1};
    shape.Kind = renderer::AnalyticSurfaceKind::Plane;
    renderer::RenderGraphReport report;
    REQUIRE(Submit(graph, source, inputs, 1, report) == rhi::RasterStatus::Ready);
    shape.Kind = renderer::AnalyticSurfaceKind::HalfPlane;
    CHECK(Submit(graph, source, inputs, 2, report) == rhi::RasterStatus::Unsupported);
    CHECK(graph.GetLastRejection() == renderer::RenderGraphSceneRejection::AnalyticSurfaceProvider);
    CHECK(report.SceneDiagnostics.AnalyticError == renderer::AnalyticSurfaceError::StaleProvider);
    CHECK(report.SceneDiagnostics.ErrorSourceId == shape.SourceId);
}

TEST_CASE("A ray graph without providers accepts the surfaces its Scene excludes", "[render-graph][gpu][mixed-query]")
{
    namespace format = ludus::content::render_graph_format;
    const testing::MixedQueryScene source;
    RhiGuard session;
    rhi::SurfaceHandle surface{};
    const rhi::DeviceHandle device = OpenDevice(surface);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_MIXED_QUERY_TRIANGLES_DIRECTORY, "rg2_mixed_query_triangles.lurgrt"});
    // Declare the triangles alone in every role the rays use.
    uint32 service = 0;
    uint32 intent = 0;
    for (const format::SceneRole role :
         {format::SceneRole::Receiver, format::SceneRole::Blocker, format::SceneRole::Surface})
    {
        service |= format::GetSceneClassBit(role, format::SceneClass::Opaque);
        intent |= uint32{1} << (format::SCENE_ROLE_FLAG_SHIFT + static_cast<uint32>(role));
    }
    intent |= service;
    renderer::RenderGraphPlan plan = package->GetPlan();
    Array<format::Pass> passes;
    REQUIRE(passes.TryAddRange(plan.Passes) == true);
    for (format::Pass& pass : passes)
    {
        if (format::IsImageTechnique(pass.Program) == false)
        {
            pass.SceneIntent = intent;
            pass.SceneService = service;
        }
    }
    plan.Passes = passes.AsView();
    renderer::RenderGraph graph;
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(Finish(graph, graph.Initialize(device, plan, programs)) == rhi::RasterStatus::Ready);
    renderer::SceneShaderInputs inputs = source.Inputs;
    renderer::VoxelInstance grid;
    grid.SourceId = 39;
    inputs.Voxels = {&grid, 1};
    renderer::BoundedField field;
    field.SourceId = MIXED_QUERY_SOURCE_FIELD_ROOM;
    inputs.Fields = {&field, 1};
    renderer::RenderGraphReport report;
    REQUIRE(Submit(graph, source, inputs, 1, report) == rhi::RasterStatus::Ready);
    StaticArray<renderer::SceneParticipationRecord, format::SCENE_ROLE_COUNT> records;
    for (const uint64 sourceId : {grid.SourceId, field.SourceId, source.Surfaces[0].SourceId})
    {
        CAPTURE(sourceId);
        REQUIRE(graph.GetSceneParticipation(renderer::SceneExtraction::Drawing, sourceId, records) == true);
        CHECK(records[static_cast<usize>(format::SceneRole::Blocker)].Status ==
              renderer::SceneParticipation::IntentionallyExcluded);
    }
    rhi::SubmissionToken completion;
    CHECK(graph.Render(surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
}

TEST_CASE("Transformed voxel records match V1 and mixed paths see emissive cells",
          "[render-graph][gpu][mixed-query][voxel-query][reference-compute]")
{
    namespace voxel = ludus::content::voxel;
    voxel::VoxelGrid grid;
    REQUIRE(voxel::TryParseVoxelSource(R"({"format":"ludus.voxel-source","version":1,"size":[32,16,24],
        "cellSizeMetres":0.5,"palette":[{"baseColor":[255,0,0]},{"baseColor":[255,255,255],"emission":1}],
        "boxes":[{"minimum":[16,4,4],"maximum":[28,12,20],"material":2}],
        "cells":[[16,1,6,1]]})",
                                       grid)
                .IsSuccess() == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    renderer::VoxelAsset asset;
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
    const renderer::VoxelInstance instance{39,
                                           {{{0, 0.25F, 0}, {-0.5F, 0, 0}, {0, 0, 0.25F}}, {-1, -3, 0.25F}},
                                           &asset};
    testing::MixedQueryScene source;
    source.Inputs.Voxels = {&instance, 1};
    const FixtureOutput output =
        RunFixture({LUDUS_RG3_MIXED_QUERY_VOXEL_DIRECTORY, "rg2_mixed_query_voxel.lurgrt"}, source);
    for (uint32 i = 0; i <= MIXED_VOXEL_INSIDE; ++i)
    {
        CAPTURE(i);
        const RecordView record = output.GetCase(i);
        REQUIRE(record.GetUint(CaseDiagnostics, 1) == MIXED_QUERY_NO_FAILURE);
        REQUIRE(record.GetUint(CaseSource, 2) == LUDUS_SCENE_PRIMITIVE_KIND_VOXEL);
        CHECK(record.GetUint(CaseMaterial, 2) == 1);
        // Independently invert the quarter turn, scale and half-metre cells for the V1 oracle.
        const math::Vector3d origin = record.GetVector(CaseOrigin);
        const math::Vector3d direction = record.GetVector(CaseDirection);
        const voxel::VoxelRay ray{{(origin.Y + 3) * 8, -(origin.X + 1) * 4, (origin.Z - 0.25) * 8},
                                  {direction.Y * 8, -direction.X * 4, direction.Z * 8},
                                  record.GetFloat(CaseDirection, 3)};
        voxel::VoxelRayHit expected;
        REQUIRE(voxel::RaycastVoxelCells(grid, ray, expected) == voxel::VoxelStatus::Success);
        REQUIRE(expected.IsHit == true);
        CHECK(record.GetUint(CasePayload, 0) == expected.CellX);
        CHECK(record.GetUint(CasePayload, 1) == expected.CellY);
        CHECK(record.GetUint(CasePayload, 2) == expected.CellZ);
        CHECK(record.GetUint(CasePayload, 3) == static_cast<uint32>(expected.EnteredFace));
        CHECK(record.GetUint(CaseMaterial, 0) == expected.Material);
        CHECK(math::Abs(record.GetFloat(CasePosition, 3) - expected.Distance) <= DISTANCE_TOLERANCE);
        CHECK(AreNear(record.GetVector(CasePosition), origin + direction * expected.Distance, POSITION_TOLERANCE) ==
              true);
        renderer::VoxelInteraction cpu;
        REQUIRE(renderer::TryTraceVoxels(source.Inputs.Voxels, {origin, direction, 0, ray.MaxDistance}, cpu) == true);
        CHECK(cpu.Hit.Material == expected.Material);
        CHECK(cpu.Hit.EnteredFace == expected.EnteredFace);
        CHECK(cpu.PrimitiveIndex == record.GetUint(CaseIdentity, 2));
        CHECK(AreNear(record.GetVector(CaseNormal), cpu.NormalWorld, NORMAL_TOLERANCE) == true);
    }
    CHECK(output.GetCase(MIXED_VOXEL_CLEAR).GetUint(CaseDiagnostics, 0) == RESULT_MISS);
    CHECK(output.GetCase(MIXED_VOXEL_BLOCKED).GetUint(CaseDiagnostics, 0) == RESULT_SURFACE);
    CHECK(output.GetCase(MIXED_VOXEL_EXCLUDE).GetUint(CasePayload, 0) == 17);
    CHECK(output.GetCase(MIXED_VOXEL_CORRUPT).GetUint(CaseDiagnostics, 1) == LUDUS_SCENE_FAILURE_HIT_RECORD);
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, job) ==
            rhi::RasterStatus::Ready);
    CheckPaths(source, job->Scene, output);
}

namespace
{
void CheckFieldParity(const PackageLocation& location)
{
    testing::MixedQueryScene source;
    source.UseFields();
    const FixtureOutput output = RunFixture(location, source);
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(description, camera, CPU_SCENE_BYTES, job) ==
            rhi::RasterStatus::Ready);

    struct SurfaceCase final
    {
        uint32 Index;
        uint64 Source;
        uint32 Kind;
        float64 DistanceWorld;
        bool IsFrontFace;
        uint32 SurfaceQueries;
    };
    constexpr uint32 FIELD = LUDUS_SCENE_PRIMITIVE_KIND_FIELD;
    constexpr uint32 TRIANGLE = LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE;
    // Distances by hand: the field spans 0.4 m to each side of y = -2, and its corners are quarter ellipsoids.
    const StaticArray<SurfaceCase, 7> surfaces{{
        {MIXED_FIELD_OUTSIDE, MIXED_QUERY_SOURCE_FIELD_ROOM, FIELD, 1.6, true, 1},
        {MIXED_FIELD_BESIDE, MIXED_QUERY_SOURCE_MASK, TRIANGLE, 2, true, 1},
        {MIXED_FIELD_GRAZING, MIXED_QUERY_SOURCE_FIELD_ROOM, FIELD, 1.783687, true, 1},
        {MIXED_FIELD_CORNER, MIXED_QUERY_SOURCE_FIELD_ROOM, FIELD, 1.748803, true, 1},
        {MIXED_FIELD_INSIDE, MIXED_QUERY_SOURCE_FIELD_ROOM, FIELD, 0.275, false, 1},
        {MIXED_FIELD_FLOOR, MIXED_QUERY_SOURCE_FLOOR, LUDUS_SCENE_PRIMITIVE_KIND_PLANE, 1, true, 1},
        {MIXED_FIELD_EXCLUDED, MIXED_QUERY_SOURCE_MASK, TRIANGLE, 2, true, 2},
    }};
    for (const SurfaceCase& expected : surfaces)
    {
        CAPTURE(expected.Index);
        const RecordView record = output.GetCase(expected.Index);
        CHECK(record.GetUint(CaseDiagnostics, 0) == RESULT_SURFACE);
        CHECK(record.GetUint(CaseDiagnostics, 1) == MIXED_QUERY_NO_FAILURE);
        CHECK(record.GetUint(CaseDiagnostics, 2) == expected.SurfaceQueries);
        CHECK(record.GetUint(CaseSource, 0) == static_cast<uint32>(expected.Source));
        CHECK(record.GetUint(CaseSource, 2) == expected.Kind);
        CHECK((record.GetUint(CaseSource, 3) != 0) == expected.IsFrontFace);
        CHECK(record.GetUint(CaseMaterial, 1) == 1);
        const bool isExcluded = expected.Index == MIXED_FIELD_EXCLUDED;
        const testing::MixedQueryOracleHit hit =
            testing::TraceMixedQueryOracle(job->Scene,
                                           source,
                                           {record.GetVector(CaseOrigin),
                                            record.GetVector(CaseDirection),
                                            record.GetFloat(CaseOrigin, 3),
                                            record.GetFloat(CaseDirection, 3)},
                                           false,
                                           isExcluded == true ? FIELD : LUDUS_SCENE_PRIMITIVE_KIND_NONE,
                                           isExcluded == true ? 0 : INVALID_INDEX);
        CHECK(hit.SourceId == expected.Source);
        CHECK(record.GetUint(CaseIdentity, 2) == hit.Index);
        CHECK(math::Abs(hit.DistanceWorld - expected.DistanceWorld) <= FIELD_POSITION_TOLERANCE);
        CHECK(math::Abs(record.GetFloat(CasePosition, 3) - hit.DistanceWorld) <= FIELD_POSITION_TOLERANCE);
        CHECK(AreNear(record.GetVector(CasePosition), hit.PositionWorld, FIELD_POSITION_TOLERANCE) == true);
        CHECK(AreNear(record.GetVector(CaseNormal), hit.NormalWorld, FIELD_NORMAL_TOLERANCE) == true);
    }
    // A stored field hit decodes to the same interaction, bit for bit.
    CHECK(output.GetCase(MIXED_FIELD_OUTSIDE).GetUint(CaseMaterial, 2) == 1);

    struct StatusCase final
    {
        uint32 Index;
        uint32 Status;
        uint32 Failure;
    };
    const StaticArray<StatusCase, 9> statuses{{
        {MIXED_FIELD_SPAWN_OUTSIDE, RESULT_MISS, MIXED_QUERY_NO_FAILURE},
        {MIXED_FIELD_CORRUPT, RESULT_FAILURE, LUDUS_SCENE_FAILURE_HIT_RECORD},
        {MIXED_FIELD_EXHAUSTED, RESULT_FAILURE, LUDUS_SCENE_FAILURE_TRAVERSAL},
        {MIXED_FIELD_EXHAUSTED_VISIBILITY, RESULT_FAILURE, LUDUS_SCENE_FAILURE_TRAVERSAL},
        {MIXED_FIELD_EXHAUSTED_BLOCKED, RESULT_SURFACE, MIXED_QUERY_NO_FAILURE},
        {MIXED_FIELD_SHEET, RESULT_FAILURE, LUDUS_SCENE_FAILURE_SCENE_DATA},
        {MIXED_FIELD_SHEET_VISIBILITY, RESULT_SURFACE, MIXED_QUERY_NO_FAILURE},
        {MIXED_FIELD_SHADOW_OFFSCREEN, RESULT_SURFACE, MIXED_QUERY_NO_FAILURE},
        {MIXED_FIELD_LIT, RESULT_MISS, MIXED_QUERY_NO_FAILURE},
    }};
    for (const StatusCase& expected : statuses)
    {
        CAPTURE(expected.Index);
        const RecordView record = output.GetCase(expected.Index);
        CHECK(record.GetUint(CaseDiagnostics, 0) == expected.Status);
        CHECK(record.GetUint(CaseDiagnostics, 1) == expected.Failure);
        CHECK(record.GetUint(CaseHeader, 0) == 0);
    }
    CheckPaths(source, job->Scene, output);
}
} // namespace

TEST_CASE("Bounded fields match the closed-form box and mixed paths cross meshes and planes with them",
          "[render-graph][gpu][mixed-query][bounded-field][reference-compute]")
{
    CheckFieldParity({LUDUS_RG3_MIXED_QUERY_FIELD_DIRECTORY, "rg2_mixed_query_field.lurgrt"});
}

TEST_CASE("Reordered scene collections match the full scan and closed-form field oracle",
          "[render-graph][gpu][mixed-query][collections][reference-compute]")
{
    CheckFieldParity({LUDUS_RG3_MIXED_QUERY_COLLECTION_DIRECTORY, "rg2_mixed_query_collection.lurgrt"});
}

TEST_CASE("Triangle scan collections match the full scan and closed-form field oracle",
          "[render-graph][gpu][mixed-query][collections][reference-compute]")
{
    CheckFieldParity({LUDUS_RG3_MIXED_QUERY_SCAN_COLLECTION_DIRECTORY, "rg2_mixed_query_scan_collection.lurgrt"});
}

TEST_CASE("A blocker-only field casts an off-camera shadow but yields the primary hit to the mesh",
          "[render-graph][gpu][mixed-query][collections][reference-compute]")
{
    testing::MixedQueryScene source;
    source.UseFields();
    const FixtureOutput output =
        RunFixture({LUDUS_RG3_MIXED_QUERY_BLOCKER_FIELD_DIRECTORY, "rg2_mixed_query_blocker_field.lurgrt"}, source);
    const RecordView closest = output.GetCase(MIXED_FIELD_OUTSIDE);
    CHECK(closest.GetUint(CaseDiagnostics, 0) == RESULT_SURFACE);
    CHECK(closest.GetUint(CaseSource, 0) == MIXED_QUERY_SOURCE_MASK);
    CHECK(math::Abs(closest.GetFloat(CasePosition, 3) - 2) <= DISTANCE_TOLERANCE);
    CHECK(output.GetCase(MIXED_FIELD_SHADOW_OFFSCREEN).GetUint(CaseDiagnostics, 0) == RESULT_SURFACE);
    CHECK(output.GetCase(MIXED_FIELD_LIT).GetUint(CaseDiagnostics, 0) == RESULT_MISS);
    CHECK(output.GetCase(MIXED_FIELD_EXHAUSTED_VISIBILITY).GetUint(CaseDiagnostics, 0) == RESULT_FAILURE);
}

TEST_CASE("Empty scene collections miss and leave segments clear even in a populated World",
          "[render-graph][gpu][mixed-query][collections][reference-compute]")
{
    const testing::MixedQueryScene source;
    const FixtureOutput output =
        RunFixture({LUDUS_RG3_MIXED_QUERY_EMPTY_DIRECTORY, "rg2_mixed_query_empty.lurgrt", false}, source);
    for (const uint32 index : {MIXED_QUERY_CASE_SPHERE_OUTSIDE,
                               MIXED_QUERY_CASE_MASK_COVERED,
                               MIXED_QUERY_CASE_BLOCKED_ANALYTIC,
                               MIXED_QUERY_CASE_BLOCKED_MESH})
    {
        CAPTURE(index);
        const RecordView record = output.GetCase(index);
        CHECK(record.GetUint(CaseDiagnostics, 0) == RESULT_MISS);
        CHECK(record.GetUint(CaseDiagnostics, 1) == MIXED_QUERY_NO_FAILURE);
    }
}

TEST_CASE("Scene collections preserve masked holes, stable ties and exclusions",
          "[render-graph][gpu][mixed-query][collections][reference-compute]")
{
    CheckMixedParity({LUDUS_RG3_MIXED_QUERY_TIES_DIRECTORY, "rg2_mixed_query_ties.lurgrt"});
}
