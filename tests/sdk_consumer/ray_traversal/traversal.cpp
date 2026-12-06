#include <ludus/foundation/base/assert_format.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/ray.h>

#include <bit>
#include <string_view>

#include "traversal_source.h"

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;

namespace
{
// The fixture reports through Info lines only, which release builds compile out.
[[maybe_unused]] constexpr logging::LogCategory LOG_TRAVERSAL{"R16c/R17c"};
/// CTest's SKIP_RETURN_CODE for a host without a GPU instance or adapter.
constexpr int SKIPPED = 77;
constexpr usize BYTE_BUDGET = usize{16} * 1024 * 1024;
constexpr usize TRIANGLE_VERTEX_COUNT = 3;
constexpr usize COORDINATE_COUNT = 3;
constexpr usize SPHERE_COUNT = 2;
constexpr uint32 SHAPE_INPUT_BINDING = 3;
constexpr uint32 TRIANGLE_HIT = 1;
constexpr uint32 PROCEDURAL_HIT = 2;
constexpr float32 TRIANGLE_DISTANCE = 3;
constexpr float32 MAX_DISTANCE = 8;
constexpr float32 SPHERE_RADIUS = 0.25F;
constexpr float32 TANGENT_OFFSET = 0.001F;
constexpr float64 DISTANCE_TOLERANCE = 0.0001;
constexpr float64 BARYCENTRIC_TOLERANCE = 0.00001;
constexpr float64 NORMAL_TOLERANCE = 0.0002;
constexpr uint32 SPHERE_MASK = 1;
constexpr uint32 TRIANGLE_MASK = 2;
constexpr uint32 MIXED_MASK = SPHERE_MASK | TRIANGLE_MASK;
constexpr uint32 INDICES[]{0, 1, 2};
constexpr float32 STATIC_TRIANGLE[]{
    -1,
    -1,
    -TRIANGLE_DISTANCE,
    1,
    -1,
    -TRIANGLE_DISTANCE,
    0,
    1,
    -TRIANGLE_DISTANCE,
};
struct Probe final
{
    float32 OriginWorld[COORDINATE_COUNT]{};
    float32 MinDistance = 0;
    float32 DirectionWorld[COORDINATE_COUNT]{0, 0, -1};
    float32 MaxDistance = MAX_DISTANCE;
    float32 Time = 0;
    uint32 IsVisibility = 0;
    uint32 Mask = MIXED_MASK;
    uint32 Padding = 0;
};
struct Hit final
{
    float32 Distance = 0;
    float32 U = 0;
    float32 V = 0;
    uint32 Kind = 0;
    uint32 Primitive = 0;
    uint32 Instance = 0;
    uint32 AnalyticSurface = 0;
    uint32 Candidates = 0;
    float32 NormalWorld[COORDINATE_COUNT]{};
    uint32 Padding = 0;
};
struct Sphere final
{
    float32 CenterGeometry[COORDINATE_COUNT];
    float32 Radius;
};
constexpr Sphere SPHERES[SPHERE_COUNT]{
    {{0, 0, -2}, SPHERE_RADIUS},
    {{0, 0, -4}, SPHERE_RADIUS},
};
static_assert(sizeof(Probe) == 48);
static_assert(sizeof(Hit) == 48);
static_assert(sizeof(Sphere) == 16);

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle)
{
    constexpr uint64 DEADLINE_TICKS = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 started = time::NowTicks();
    rhi::RasterStatus result = rhi::GetStatus(device, handle);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - started < DEADLINE_TICKS)
    {
        threading::YieldThread();
        result = rhi::GetStatus(device, handle);
    }
    LUDUS_REQUIRE(result == rhi::RasterStatus::Ready);
}
rhi::RayGeometryHandle BuildStaticTriangle(rhi::DeviceHandle device)
{
    rhi::RayGeometryHandle geometry;
    const rhi::RayGeometryDescription description
    {
        .Positions = STATIC_TRIANGLE,
        .VertexCount = TRIANGLE_VERTEX_COUNT,
        .Indices = INDICES,
        .IndexCount = TRIANGLE_VERTEX_COUNT,
        .ByteBudget = BYTE_BUDGET,
    };
    LUDUS_REQUIRE(rhi::CreateRayGeometry(device, description, geometry) == rhi::RasterStatus::Pending);
    WaitReady(device, geometry);
    return geometry;
}
rhi::RaySceneHandle BuildScene(rhi::DeviceHandle device,
                               rhi::RaySceneProfile profile,
                               const rhi::RayInstanceDescription* instances,
                               usize count)
{
    rhi::RaySceneHandle scene;
    const rhi::RaySceneDescription description
    {
        .Instances = instances,
        .Count = count,
        .ByteBudget = BYTE_BUDGET,
        .Profile = profile,
    };
    LUDUS_REQUIRE(rhi::CreateRayScene(device, description, scene) == rhi::RasterStatus::Pending);
    WaitReady(device, scene);
    return scene;
}
rhi::BufferHandle MakeStorage(rhi::DeviceHandle device, const void* data, usize bytes)
{
    rhi::BufferHandle buffer;
    LUDUS_REQUIRE(rhi::CreateBuffer(device,
                                    {rhi::BufferRole::Storage, bytes},
                                    {static_cast<const uint8*>(data), bytes},
                                    buffer) == rhi::RasterStatus::Ready);
    return buffer;
}

struct DispatchFixture final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::RaySceneProfile Profile;
    rhi::RaySceneHandle Scene;
    std::string_view Entry = "TraceMotion";
    const void* ShapeDataOrNull = nullptr;
    usize ShapeBytes = 0;
    usize ShapeStride = 0;
};
// The nearest-rank 95th percentile of twenty samples is the second largest.
constexpr usize TRACE_SAMPLE_COUNT = 20;
struct TraceTimings final
{
    float64 GpuNanoseconds[TRACE_SAMPLE_COUNT]{};
    float64 FullNanoseconds[TRACE_SAMPLE_COUNT]{};
    usize GpuSamples = 0;
};
[[maybe_unused]] float64 FindTraceP95(const float64 (&samples)[TRACE_SAMPLE_COUNT])
{
    float64 largest = 0;
    float64 second = 0;
    for (float64 sample : samples)
    {
        if (sample >= largest)
        {
            second = largest;
            largest = sample;
        }
        else if (sample > second)
        {
            second = sample;
        }
    }
    return second;
}
void Trace(const DispatchFixture& fixture,
           BorrowedView<const Probe> probes,
           BorrowedView<Hit> outHits,
           rhi::RaySceneHandle* detachSceneOrNull = nullptr,
           TraceTimings* outTimingsOrNull = nullptr)
{
    constexpr uint32 PROBE_BINDING = 1;
    constexpr uint32 HIT_BINDING = 2;
    constexpr usize MOTION_BINDING_COUNT = 3;
    constexpr usize PROCEDURAL_BINDING_COUNT = 4;
    const bool hasShapeData = fixture.ShapeDataOrNull != nullptr;
    const usize bindingCount = hasShapeData == true ? PROCEDURAL_BINDING_COUNT : MOTION_BINDING_COUNT;
    const rhi::DeviceHandle device = fixture.Device;
    const usize rayBytes = probes.GetSize() * sizeof(Probe);
    const usize hitBytes = outHits.GetSize() * sizeof(Hit);
    rhi::BufferHandle rays = MakeStorage(device, probes.GetDataOrNull(), rayBytes);
    rhi::BufferHandle hits = MakeStorage(device, outHits.GetDataOrNull(), hitBytes);
    rhi::BufferHandle shapeData;
    if (hasShapeData == true)
    {
        shapeData = MakeStorage(device, fixture.ShapeDataOrNull, fixture.ShapeBytes);
    }
    rhi::RasterBinding bindings[PROCEDURAL_BINDING_COUNT]{
        {
            .Kind = rhi::RasterBindingKind::RayScene,
            .Visibility = rhi::RasterVisibility::Compute,
            .RayProfile = fixture.Profile,
        },
        {PROBE_BINDING, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, sizeof(Probe)},
        {HIT_BINDING, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, sizeof(Hit)},
        {SHAPE_INPUT_BINDING, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, fixture.ShapeStride},
    };
    rhi::RasterShaderDescription description;
    description.Artifact.Stage = rhi::ShaderStage::Compute;
    description.Artifact.Msl = TRAVERSAL_SOURCE;
    description.Artifact.MslEntry = fixture.Entry;
    description.Bindings = {bindings, bindingCount};
    rhi::RasterShaderHandle shader;
    LUDUS_REQUIRE(rhi::CreateRasterShader(device, description, shader) == rhi::RasterStatus::Ready);
    rhi::BindingLayoutHandle layout;
    LUDUS_REQUIRE(rhi::CreateBindingLayout(device, {bindings, bindingCount}, layout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resources[PROCEDURAL_BINDING_COUNT]{
        { .Scene = fixture.Scene },
        { .Binding = PROBE_BINDING, .Buffer = rays, .Size = rayBytes },
        { .Binding = HIT_BINDING, .Buffer = hits, .Size = hitBytes },
        { .Binding = SHAPE_INPUT_BINDING, .Buffer = shapeData, .Size = fixture.ShapeBytes },
    };
    rhi::BindingSetHandle set;
    LUDUS_REQUIRE(rhi::CreateBindingSet(device, layout, {resources, bindingCount}, set) == rhi::RasterStatus::Ready);
    rhi::ComputePipelineHandle pipeline;
    LUDUS_REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, pipeline) == rhi::RasterStatus::Ready);
    WaitReady(device, pipeline);

    // The same native argument type reflects for all three profiles. The authored
    // traversal contract must match at both the pipeline and snapshot boundaries.
    bindings[0].RayProfile = rhi::RaySceneProfile::StaticTriangles;
    rhi::BindingLayoutHandle staticLayout;
    LUDUS_REQUIRE(rhi::CreateBindingLayout(device, {bindings, bindingCount}, staticLayout) == rhi::RasterStatus::Ready);
    rhi::ComputePipelineHandle rejectedPipeline;
    rhi::BindingSetHandle rejectedSet;
    LUDUS_REQUIRE(rhi::CreateComputePipeline(device, {shader, staticLayout}, rejectedPipeline) ==
                  rhi::RasterStatus::InvalidDescription);
    LUDUS_REQUIRE(rhi::CreateBindingSet(device, staticLayout, {resources, bindingCount}, rejectedSet) ==
                  rhi::RasterStatus::InvalidDescription);
    LUDUS_REQUIRE(rhi::Destroy(device, staticLayout) == rhi::RasterStatus::Ready);

    LUDUS_REQUIRE(outTimingsOrNull == nullptr || detachSceneOrNull == nullptr);
    const usize iterationCount = outTimingsOrNull == nullptr ? 1 : TRACE_SAMPLE_COUNT + 1;
    for (usize iteration = 0; iteration < iterationCount; ++iteration)
    {
        const uint64 started = time::NowTicks();
        rhi::OrderedGraph graph;
        LUDUS_REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
        rhi::GraphVersion rayVersion;
        rhi::GraphVersion hitInitial;
        rhi::GraphVersion hitWritten;
        rhi::GraphVersion sceneVersion;
        rhi::GraphVersion shapeVersion;
        LUDUS_REQUIRE(rhi::ImportGraphBuffer(device, graph, rays, rayVersion) == rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(rhi::ImportGraphBuffer(device, graph, hits, hitInitial) == rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(rhi::NextGraphVersion(device, graph, hitInitial, hitWritten) == rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(rhi::ImportGraphRayScene(device, graph, fixture.Scene, sceneVersion) == rhi::RasterStatus::Ready);
        if (hasShapeData == true)
        {
            LUDUS_REQUIRE(rhi::ImportGraphBuffer(device, graph, shapeData, shapeVersion) == rhi::RasterStatus::Ready);
        }
        const rhi::GraphUse uses[PROCEDURAL_BINDING_COUNT]{
            {sceneVersion, rhi::GraphAccessMode::AccelerationStructureRead, 0, 0, rhi::RasterVisibility::Compute},
            {rayVersion, rhi::GraphAccessMode::StorageRead, 0, rayBytes, rhi::RasterVisibility::Compute},
            {hitWritten, rhi::GraphAccessMode::StorageReadWrite, 0, hitBytes, rhi::RasterVisibility::Compute},
            {shapeVersion, rhi::GraphAccessMode::StorageRead, 0, fixture.ShapeBytes, rhi::RasterVisibility::Compute},
        };
        rhi::ComputeDispatch dispatch{pipeline, set};
        dispatch.Groups[0] = static_cast<uint32>(probes.GetSize());
        rhi::GraphPassDescription pass;
        pass.Name = "R16c/R17c traversal fixture";
        pass.Uses = uses;
        pass.UseCount = bindingCount;
        pass.Dispatch = &dispatch;
        LUDUS_REQUIRE(rhi::AddGraphPass(device, graph, pass) == rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(rhi::AddGraphRoot(device, graph, hitWritten, rhi::GraphRoot::Readback) ==
                      rhi::RasterStatus::Ready);
        rhi::GraphReport report;
        LUDUS_REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == rhi::RasterStatus::Ready);
        bool hasBuildDependency = false;
        for (uint32 dependency = 0; dependency < report.ReportedDependencies; ++dependency)
        {
            const rhi::GraphDependency& edge = report.Dependencies[dependency];
            hasBuildDependency =
                hasBuildDependency == true || (edge.Before == rhi::GRAPH_EXTERNAL_INDEX &&
                                               edge.Source == rhi::GraphAccessMode::AccelerationStructureBuild &&
                                               edge.Destination == rhi::GraphAccessMode::AccelerationStructureRead);
        }
        LUDUS_REQUIRE(hasBuildDependency == true);
        if (detachSceneOrNull != nullptr)
        {
            LUDUS_REQUIRE(rhi::Destroy(device, *detachSceneOrNull) == rhi::RasterStatus::Ready);
            LUDUS_REQUIRE(rhi::GetStatus(device, fixture.Scene) == rhi::RasterStatus::InvalidHandle);
            rhi::RayResourceStats stats;
            LUDUS_REQUIRE(rhi::GetRayResourceStats(device, stats) == rhi::RasterStatus::Ready);
            LUDUS_REQUIRE(stats.DetachedBytes > 0);
        }
        if (detachSceneOrNull != nullptr)
        {
            LUDUS_REQUIRE(rhi::Destroy(device, set) == rhi::RasterStatus::Ready);
        }
        const bool isMeasured = outTimingsOrNull != nullptr && iteration != 0;
        const bool hasGpuTiming = isMeasured == true && rhi::ArmGpuPassTimings(device) == rhi::RasterStatus::Ready;
        rhi::SubmissionToken submission;
        LUDUS_REQUIRE(rhi::ExecuteOrderedGraph(device, fixture.Surface, graph, submission) == rhi::RasterStatus::Ready);
        rhi::ReadbackTicket ticket;
        LUDUS_REQUIRE(rhi::RequestBufferReadback(device, hits, 0, hitBytes, ticket) == rhi::RasterStatus::Pending);
        WaitReady(device, ticket);
        LUDUS_REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outHits.GetDataOrNull()), hitBytes) ==
                      rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
        WaitReady(device, submission);
        LUDUS_REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
        if (isMeasured == true)
        {
            outTimingsOrNull->FullNanoseconds[iteration - 1] = static_cast<float64>(time::NowTicks() - started);
            rhi::GpuPassTimings timings;
            if (hasGpuTiming == true && rhi::GetGpuPassTimings(device, timings) == rhi::RasterStatus::Ready &&
                timings.State == rhi::GpuTimingState::Available)
            {
                for (usize passIndex = 0; passIndex < timings.Count; ++passIndex)
                {
                    const rhi::GpuPassTiming& timing = timings.Passes[passIndex];
                    if (timing.Kind == rhi::GpuPassKind::Compute &&
                        timing.Timing.State == rhi::GpuTimingState::Available)
                    {
                        outTimingsOrNull->GpuNanoseconds[iteration - 1] = timing.Timing.DurationNanoseconds;
                        ++outTimingsOrNull->GpuSamples;
                        break;
                    }
                }
            }
        }
    }
    if (detachSceneOrNull == nullptr)
    {
        LUDUS_REQUIRE(rhi::Destroy(device, set) == rhi::RasterStatus::Ready);
    }
    LUDUS_REQUIRE(rhi::Destroy(device, pipeline) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, shader) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, rays) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, hits) == rhi::RasterStatus::Ready);
    if (hasShapeData == true)
    {
        LUDUS_REQUIRE(rhi::Destroy(device, shapeData) == rhi::RasterStatus::Ready);
    }
}

void CompareHit(const Hit& actual, const Hit& expected, usize ray)
{
    LUDUS_REQUIRE_F(actual.Kind == expected.Kind, "ray {} hit kind {} expected {}", ray, actual.Kind, expected.Kind);
    if (expected.Kind == 0)
    {
        return;
    }
    LUDUS_REQUIRE_F(math::Abs(float64(actual.Distance) - float64(expected.Distance)) <= DISTANCE_TOLERANCE,
                    "ray {} distance {} expected {}",
                    ray,
                    actual.Distance,
                    expected.Distance);
    LUDUS_REQUIRE(actual.Primitive == expected.Primitive);
    LUDUS_REQUIRE(actual.Instance == expected.Instance);
    LUDUS_REQUIRE(actual.AnalyticSurface == expected.AnalyticSurface);
    LUDUS_REQUIRE(math::Abs(float64(actual.U) - float64(expected.U)) <= BARYCENTRIC_TOLERANCE);
    LUDUS_REQUIRE(math::Abs(float64(actual.V) - float64(expected.V)) <= BARYCENTRIC_TOLERANCE);
    for (usize axis = 0; axis < COORDINATE_COUNT; ++axis)
    {
        LUDUS_REQUIRE(math::Abs(float64(actual.NormalWorld[axis]) - float64(expected.NormalWorld[axis])) <=
                      NORMAL_TOLERANCE);
    }
}

Hit FindProceduralHit(const Probe& probe)
{
    // Independent binary64 quadratic for the vertical world-space fixture rays.
    Hit result;
    float64 closest = float64(probe.MaxDistance);
    if ((probe.Mask & SPHERE_MASK) != 0)
    {
        for (usize surface = 0; surface < SPHERE_COUNT; ++surface)
        {
            const Sphere& sphere = SPHERES[surface];
            const float64 x = float64(probe.OriginWorld[0]) - float64(sphere.CenterGeometry[0]);
            const float64 y = float64(probe.OriginWorld[1]) - float64(sphere.CenterGeometry[1]);
            const float64 z = float64(probe.OriginWorld[2]) - float64(sphere.CenterGeometry[2]);
            const float64 c = x * x + y * y + z * z - float64(sphere.Radius) * float64(sphere.Radius);
            const float64 discriminant = z * z - c;
            if (discriminant < 0)
            {
                continue;
            }
            const float64 root = math::Sqrt(discriminant);
            const float64 nearDistance = z - root;
            const float64 distance = nearDistance >= float64(probe.MinDistance) ? nearDistance : z + root;
            if (distance >= float64(probe.MinDistance) && distance <= closest)
            {
                closest = distance;
                result =
                {
                    .Distance = static_cast<float32>(distance),
                    .Kind = PROCEDURAL_HIT,
                    .AnalyticSurface = static_cast<uint32>(surface),
                };
            }
        }
    }
    // Every mixed-fixture ray intersects the interior of the control triangle's projection.
    if ((probe.Mask & TRIANGLE_MASK) != 0 && TRIANGLE_DISTANCE >= probe.MinDistance &&
        float64(TRIANGLE_DISTANCE) <= closest)
    {
        result = { .Distance = TRIANGLE_DISTANCE, .Kind = TRIANGLE_HIT, .Instance = 1 };
    }
    return result;
}
void TestProcedural(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const rhi::RayCapabilities& limits)
{
    constexpr float32 BOUNDS_HALF_WIDTH = 0.5F;
    constexpr float32 MINIMUM_Z = -4.5F;
    constexpr float32 MAXIMUM_Z = -1.5F;
    rhi::RayProceduralBounds bounds[]{
        {{-BOUNDS_HALF_WIDTH, -BOUNDS_HALF_WIDTH, MINIMUM_Z}, {BOUNDS_HALF_WIDTH, BOUNDS_HALF_WIDTH, MAXIMUM_Z}},
    };
    rhi::RayProceduralGeometryDescription description{ .Bounds = bounds, .ByteBudget = BYTE_BUDGET };
    rhi::RayGeometryHandle box;
    rhi::RayProceduralGeometryDescription rejected = description;
    rejected.Bounds = {bounds, limits.MaxProceduralBounds + 1};
    LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, rejected, box) == rhi::RasterStatus::CapacityExceeded);
    rejected = description;
    rejected.ByteBudget = sizeof(rhi::RayProceduralBounds);
    LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, rejected, box) == rhi::RasterStatus::CapacityExceeded);
    const float32 originalMinimum = bounds[0].MinimumGeometry[0];
    bounds[0].MinimumGeometry[0] = bounds[0].MaximumGeometry[0];
    LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, description, box) == rhi::RasterStatus::InvalidDescription);
    LUDUS_REQUIRE(rhi::GetStatus(device, box) == rhi::RasterStatus::InvalidHandle);
    bounds[0].MinimumGeometry[0] = originalMinimum;
    LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, description, box) == rhi::RasterStatus::Pending);
    // Authored bounds may be discarded as soon as creation returns.
    bounds[0] = {};
    WaitReady(device, box);
    rhi::RayAllocation boxAllocation;
    LUDUS_REQUIRE(rhi::GetRayAllocation(device, box, boxAllocation) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(boxAllocation.ResidentBytes > sizeof(rhi::RayProceduralBounds));
    LUDUS_REQUIRE(boxAllocation.ResidentBytes + boxAllocation.ScratchBytes <= BYTE_BUDGET);
    rhi::RayGeometryHandle triangle = BuildStaticTriangle(device);
    const rhi::RayInstanceDescription instances[]{
        { .Geometry = box, .Mask = SPHERE_MASK },
        { .Geometry = triangle, .Mask = TRIANGLE_MASK },
    };
    rhi::RaySceneHandle rejectedScene;
    LUDUS_REQUIRE(rhi::CreateRayScene(device, {instances, 1, BYTE_BUDGET}, rejectedScene) ==
                  rhi::RasterStatus::InvalidDescription);
    constexpr rhi::RaySceneProfile PROFILE = rhi::RaySceneProfile::Procedural;
    rhi::RaySceneHandle scene = BuildScene(device, PROFILE, instances, 2);
    LUDUS_REQUIRE(rhi::Destroy(device, box) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, triangle) == rhi::RasterStatus::Ready);

    // Closed interval checks around the near bounding box surface and the triangle.
    // A positive-width gap between adjacent representable floats gives the split to the left interval.
    constexpr float32 NEAR_HIT = 2 - SPHERE_RADIUS;
    constexpr float32 AFTER_NEAR_SPHERE = 2.5F;
    constexpr float32 BEFORE_FAR_SPHERE = 3.5F;
    constexpr float32 AFTER_FAR_SPHERE = 4.5F;
    constexpr float32 INSIDE_BOX_MISS = 0.375F;
    constexpr usize SPLIT_COUNT = 6;
    constexpr float32 SPLITS[SPLIT_COUNT]{
        NEAR_HIT - TANGENT_OFFSET,
        NEAR_HIT,
        NEAR_HIT + TANGENT_OFFSET,
        TRIANGLE_DISTANCE - TANGENT_OFFSET,
        TRIANGLE_DISTANCE,
        TRIANGLE_DISTANCE + TANGENT_OFFSET,
    };
    constexpr usize CONTROL_COUNT = 9;
    constexpr usize PROBE_COUNT = CONTROL_COUNT + SPLIT_COUNT * 2;
    Probe probes[PROBE_COUNT]{
        { .OriginWorld = {INSIDE_BOX_MISS, 0, 0}, .Mask = SPHERE_MASK },
        { .Mask = SPHERE_MASK },
        { .MinDistance = AFTER_NEAR_SPHERE, .Mask = SPHERE_MASK },
        { .OriginWorld = {SPHERE_RADIUS - TANGENT_OFFSET, 0, 0}, .Mask = SPHERE_MASK },
        { .OriginWorld = {SPHERE_RADIUS + TANGENT_OFFSET, 0, 0}, .Mask = SPHERE_MASK },
        { .OriginWorld = {SPHERE_RADIUS, 0, 0}, .Mask = SPHERE_MASK },
        {},
        { .MinDistance = BEFORE_FAR_SPHERE, .MaxDistance = AFTER_FAR_SPHERE, .IsVisibility = 1 },
        { .IsVisibility = 1 },
    };
    for (usize split = 0; split < SPLIT_COUNT; ++split)
    {
        const float32 boundary = SPLITS[split];
        // The combined request also tests empty subintervals and a farther valid hit.
        probes[CONTROL_COUNT + 2 * split].MaxDistance = boundary;
        probes[CONTROL_COUNT + 2 * split + 1].MinDistance = std::bit_cast<float32>(std::bit_cast<uint32>(boundary) + 1);
    }
    Hit hits[PROBE_COUNT]{};
    Trace({device, surface, PROFILE, scene, "TraceProcedural", SPHERES, sizeof(SPHERES), sizeof(Sphere)},
          probes,
          hits,
          &scene);
    for (usize ray = 0; ray < PROBE_COUNT; ++ray)
    {
        const Hit expected = FindProceduralHit(probes[ray]);
        if (probes[ray].IsVisibility == 0)
        {
            CompareHit(hits[ray], expected, ray);
        }
        else
        {
            LUDUS_REQUIRE((hits[ray].Kind != 0) == (expected.Kind != 0));
        }
    }
    for (usize split = 0; split < SPLIT_COUNT; ++split)
    {
        const Hit& left = hits[CONTROL_COUNT + 2 * split];
        const Hit& right = hits[CONTROL_COUNT + 2 * split + 1];
        CompareHit(left.Kind != 0 ? left : right, hits[6], split);
    }
    LUDUS_REQUIRE(hits[0].Candidates >= 1);
    LUDUS_LOG_INFO(LOG_TRAVERSAL,
                   "Procedural BLAS {} resident, {} scratch bytes. Tangent and interval hits verified.",
                   boxAllocation.ResidentBytes,
                   boxAllocation.ScratchBytes);
}

// Compare a shared object-space bound with one world-space bound per instance.
constexpr usize CYLINDER_COUNT = 3;
constexpr usize PACKED_COMPONENT_COUNT = COORDINATE_COUNT + 1;
constexpr float32 HALF_TUBE_LENGTH = 4;
constexpr float32 TUBE_RADIUS_Y = 0.1875F;
constexpr float32 TUBE_RADIUS_Z = 0.125F;
constexpr float64 LARGE_WORLD_OFFSET = 4096;
struct TubePose final
{
    math::Vector3d CenterWorld;
    math::Vector3d AxisWorld;
};
struct Cylinder final
{
    float32 CenterWorldAndHalfLength[PACKED_COMPONENT_COUNT];
    float32 WorldToGeometryX[PACKED_COMPONENT_COUNT];
    float32 WorldToGeometryY[PACKED_COMPONENT_COUNT];
    float32 WorldToGeometryZ[PACKED_COMPONENT_COUNT];
};
static_assert(sizeof(Cylinder) == 64);

math::Vector3d GetTubeLateralAxis(const TubePose& tube)
{
    return {-tube.AxisWorld.Y, tube.AxisWorld.X, 0};
}

Hit FindTubeHit(const Probe& probe, const TubePose (&tubes)[CYLINDER_COUNT])
{
    const math::Vector3d originWorld{float64(probe.OriginWorld[0]),
                                     float64(probe.OriginWorld[1]),
                                     float64(probe.OriginWorld[2])};
    const math::Vector3d directionWorld{float64(probe.DirectionWorld[0]),
                                        float64(probe.DirectionWorld[1]),
                                        float64(probe.DirectionWorld[2])};
    float64 best = float64(probe.MaxDistance);
    Hit hit;
    for (usize tubeIndex = 0; tubeIndex < CYLINDER_COUNT; ++tubeIndex)
    {
        const TubePose& tube = tubes[tubeIndex];
        const math::Vector3d acrossWorld = GetTubeLateralAxis(tube);
        const math::Vector3d offsetWorld = originWorld - tube.CenterWorld;
        const float64 y = math::Dot(offsetWorld, acrossWorld);
        const float64 z = offsetWorld.Z;
        const float64 dy = math::Dot(directionWorld, acrossWorld);
        const float64 dz = directionWorld.Z;
        constexpr float64 RADIUS_Y_SQUARED = float64(TUBE_RADIUS_Y) * float64(TUBE_RADIUS_Y);
        constexpr float64 RADIUS_Z_SQUARED = float64(TUBE_RADIUS_Z) * float64(TUBE_RADIUS_Z);
        const float64 a = dy * dy / RADIUS_Y_SQUARED + dz * dz / RADIUS_Z_SQUARED;
        const float64 b = y * dy / RADIUS_Y_SQUARED + z * dz / RADIUS_Z_SQUARED;
        const float64 c = y * y / RADIUS_Y_SQUARED + z * z / RADIUS_Z_SQUARED - 1;
        const float64 discriminant = b * b - a * c;
        if (a == 0 || discriminant < 0)
        {
            continue;
        }
        const float64 delta = math::Sqrt(discriminant);
        const float64 roots[]{(-b - delta) / a, (-b + delta) / a};
        for (float64 distance : roots)
        {
            if (distance < float64(probe.MinDistance) || distance > best ||
                math::Abs(math::Dot(offsetWorld + directionWorld * distance, tube.AxisWorld)) >
                    float64(HALF_TUBE_LENGTH))
            {
                continue;
            }
            const math::Vector3d gradientWorld = acrossWorld * ((y + distance * dy) / RADIUS_Y_SQUARED) +
                                                 math::Vector3d{0, 0, (z + distance * dz) / RADIUS_Z_SQUARED};
            const math::Vector3d normalWorld =
                gradientWorld * (1 / math::Sqrt(math::Dot(gradientWorld, gradientWorld)));
            best = distance;
            hit =
            {
                .Distance = static_cast<float32>(distance),
                .Kind = PROCEDURAL_HIT,
                .Instance = static_cast<uint32>(tubeIndex),
                .NormalWorld = {static_cast<float32>(normalWorld.X),
                                static_cast<float32>(normalWorld.Y),
                                static_cast<float32>(normalWorld.Z)},
            };
        }
    }
    return hit;
}

void TestOrientedBounds(rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    // The third direction is close to the first. All three paths cross in the XY projection.
    constexpr float64 THIRD_DIRECTION_X = 0.61;
    const TubePose tubes[CYLINDER_COUNT]{
        {{LARGE_WORLD_OFFSET, -LARGE_WORLD_OFFSET, -2}, {0.6, 0.8, 0}},
        {{LARGE_WORLD_OFFSET, -LARGE_WORLD_OFFSET, -4}, {0.8, -0.6, 0}},
        {{LARGE_WORLD_OFFSET, -LARGE_WORLD_OFFSET, -6},
         {THIRD_DIRECTION_X, math::Sqrt(1 - THIRD_DIRECTION_X * THIRD_DIRECTION_X), 0}},
    };
    constexpr rhi::RaySceneProfile PROFILE = rhi::RaySceneProfile::Procedural;
    rhi::RaySceneHandle orientedScene;
    rhi::RaySceneHandle axisAlignedScene;
    Cylinder cylinders[CYLINDER_COUNT]{};
    rhi::RayInstanceDescription oriented[CYLINDER_COUNT]{};
    rhi::RayInstanceDescription axisAligned[CYLINDER_COUNT]{};
    const rhi::RayProceduralBounds boxGeometry{{-HALF_TUBE_LENGTH, -1, -1}, {HALF_TUBE_LENGTH, 1, 1}};
    const auto buildBox = [device](const rhi::RayProceduralBounds& bounds, rhi::RayAllocation& outAllocation) {
        rhi::RayGeometryHandle geometry;
        const rhi::RayProceduralGeometryDescription description{{&bounds, 1}, BYTE_BUDGET};
        LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, description, geometry) == rhi::RasterStatus::Pending);
        WaitReady(device, geometry);
        LUDUS_REQUIRE(rhi::GetRayAllocation(device, geometry, outAllocation) == rhi::RasterStatus::Ready);
        return geometry;
    };
    rhi::RayAllocation orientedAllocation;
    const uint64 sharedBuildStarted = time::NowTicks();
    rhi::RayGeometryHandle shared = buildBox(boxGeometry, orientedAllocation);
    // The build costs feed only the log line below, which release builds compile out.
    [[maybe_unused]] uint64 orientedBuildTicks = time::NowTicks() - sharedBuildStarted;
    [[maybe_unused]] uint64 axisAlignedBuildTicks = 0;
    [[maybe_unused]] usize axisAlignedBytes = 0;
    for (usize index = 0; index < CYLINDER_COUNT; ++index)
    {
        const TubePose& tube = tubes[index];
        const math::Vector3d acrossWorld = GetTubeLateralAxis(tube);
        const float32 x = static_cast<float32>(tube.CenterWorld.X);
        const float32 y = static_cast<float32>(tube.CenterWorld.Y);
        const float32 z = static_cast<float32>(tube.CenterWorld.Z);
        cylinders[index] = {
            {x, y, z, HALF_TUBE_LENGTH},
            {static_cast<float32>(tube.AxisWorld.X), static_cast<float32>(tube.AxisWorld.Y), 0, 0},
            {static_cast<float32>(acrossWorld.X / float64(TUBE_RADIUS_Y)),
             static_cast<float32>(acrossWorld.Y / float64(TUBE_RADIUS_Y)),
             0,
             0},
            {0, 0, 1 / TUBE_RADIUS_Z, 0},
        };
        oriented[index] =
        {
            .Geometry = shared,
            .Transform =
                {
                    static_cast<float32>(tube.AxisWorld.X),
                    static_cast<float32>(acrossWorld.X) * TUBE_RADIUS_Y,
                    0,
                    x,
                    static_cast<float32>(tube.AxisWorld.Y),
                    static_cast<float32>(acrossWorld.Y) * TUBE_RADIUS_Y,
                    0,
                    y,
                    0,
                    0,
                    TUBE_RADIUS_Z,
                    z,
                },
        };
        // Pad the world-space conversion by more than one world-coordinate ULP.
        constexpr float64 WORLD_BOUND_PAD = 0.001;
        const float32 extentX =
            static_cast<float32>(math::Abs(tube.AxisWorld.X) * float64(HALF_TUBE_LENGTH) +
                                 math::Abs(acrossWorld.X) * float64(TUBE_RADIUS_Y) + WORLD_BOUND_PAD);
        const float32 extentY =
            static_cast<float32>(math::Abs(tube.AxisWorld.Y) * float64(HALF_TUBE_LENGTH) +
                                 math::Abs(acrossWorld.Y) * float64(TUBE_RADIUS_Y) + WORLD_BOUND_PAD);
        const rhi::RayProceduralBounds boundsWorld{{x - extentX, y - extentY, z - TUBE_RADIUS_Z},
                                                   {x + extentX, y + extentY, z + TUBE_RADIUS_Z}};
        rhi::RayAllocation allocation;
        const uint64 buildStarted = time::NowTicks();
        axisAligned[index].Geometry = buildBox(boundsWorld, allocation);
        axisAlignedBuildTicks += time::NowTicks() - buildStarted;
        axisAlignedBytes += allocation.ResidentBytes;
    }
    const uint64 orientedSceneStarted = time::NowTicks();
    orientedScene = BuildScene(device, PROFILE, oriented, CYLINDER_COUNT);
    orientedBuildTicks += time::NowTicks() - orientedSceneStarted;
    const uint64 axisSceneStarted = time::NowTicks();
    axisAlignedScene = BuildScene(device, PROFILE, axisAligned, CYLINDER_COUNT);
    axisAlignedBuildTicks += time::NowTicks() - axisSceneStarted;
    rhi::RayAllocation orientedSceneAllocation;
    rhi::RayAllocation axisSceneAllocation;
    LUDUS_REQUIRE(rhi::GetRayAllocation(device, orientedScene, orientedSceneAllocation) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::GetRayAllocation(device, axisAlignedScene, axisSceneAllocation) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, shared) == rhi::RasterStatus::Ready);
    for (rhi::RayInstanceDescription& instance : axisAligned)
    {
        LUDUS_REQUIRE(rhi::Destroy(device, instance.Geometry) == rhi::RasterStatus::Ready);
    }

    constexpr usize PROBE_COUNT = 10;
    constexpr float32 MINIMUM_SECOND_TUBE = 3;
    constexpr float32 MINIMUM_THIRD_TUBE = 5;
    constexpr float32 HIGH_AFTER_FIRST_TUBE = 3;
    constexpr float32 SAMPLE_OBLIQUE = 1.5F;
    constexpr float32 LATERAL_NEAR_EDGE = TUBE_RADIUS_Y - 0.002F;
    constexpr float32 LATERAL_OUTSIDE_EDGE = TUBE_RADIUS_Y + 0.002F;
    Probe probes[PROBE_COUNT]{
        {},
        { .MinDistance = MINIMUM_SECOND_TUBE },
        { .MinDistance = MINIMUM_THIRD_TUBE },
        { .OriginWorld = {SAMPLE_OBLIQUE, 0, 0} },
        { .OriginWorld = {0, SAMPLE_OBLIQUE, 0} },
        {
            .OriginWorld = {-0.8F * LATERAL_NEAR_EDGE, 0.6F * LATERAL_NEAR_EDGE, 0},
            .MaxDistance = HIGH_AFTER_FIRST_TUBE,
        },
        {
            .OriginWorld = {-0.8F * LATERAL_OUTSIDE_EDGE, 0.6F * LATERAL_OUTSIDE_EDGE, 0},
            .MaxDistance = HIGH_AFTER_FIRST_TUBE,
        },
        { .OriginWorld = {0, 1, -2}, .DirectionWorld = {0.6F, 0.8F, 0}, .MaxDistance = 2 },
        { .OriginWorld = {1.2F, 1.6F, 0} },
        { .OriginWorld = {1.6F, -1.2F, 0} },
    };
    for (Probe& probe : probes)
    {
        probe.OriginWorld[0] += static_cast<float32>(LARGE_WORLD_OFFSET);
        probe.OriginWorld[1] -= static_cast<float32>(LARGE_WORLD_OFFSET);
    }
    Hit orientedHits[PROBE_COUNT]{};
    Hit axisHits[PROBE_COUNT]{};
    TraceTimings orientedTimings;
    TraceTimings axisTimings;
    Trace({device, surface, PROFILE, orientedScene, "TraceCylinders", cylinders, sizeof(cylinders), sizeof(Cylinder)},
          probes,
          orientedHits,
          nullptr,
          &orientedTimings);
    Trace(
        {device, surface, PROFILE, axisAlignedScene, "TraceCylinders", cylinders, sizeof(cylinders), sizeof(Cylinder)},
        probes,
        axisHits,
        nullptr,
        &axisTimings);
    LUDUS_REQUIRE(rhi::Destroy(device, orientedScene) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, axisAlignedScene) == rhi::RasterStatus::Ready);
    uint32 orientedCandidates = 0;
    uint32 axisAlignedCandidates = 0;
    for (usize ray = 0; ray < PROBE_COUNT; ++ray)
    {
        const Hit expected = FindTubeHit(probes[ray], tubes);
        CompareHit(orientedHits[ray], expected, ray);
        CompareHit(axisHits[ray], expected, ray);
        orientedCandidates += orientedHits[ray].Candidates;
        axisAlignedCandidates += axisHits[ray].Candidates;
    }
    LUDUS_REQUIRE(orientedCandidates < axisAlignedCandidates);
    LUDUS_LOG_INFO(
        LOG_TRAVERSAL,
        "Cylinder oriented/axis-aligned: {}/{} candidates, {}/{} BLAS bytes and {}/{} scene bytes on identical rays.",
        orientedCandidates,
        axisAlignedCandidates,
        orientedAllocation.ResidentBytes,
        axisAlignedBytes,
        orientedSceneAllocation.ResidentBytes,
        axisSceneAllocation.ResidentBytes);
    LUDUS_LOG_INFO(LOG_TRAVERSAL,
                   "Cylinder build oriented/axis-aligned: {}/{} ns.",
                   orientedBuildTicks,
                   axisAlignedBuildTicks);
    LUDUS_LOG_INFO(LOG_TRAVERSAL,
                   "Cylinder full p95 oriented/axis-aligned: {}/{} ns.",
                   FindTraceP95(orientedTimings.FullNanoseconds),
                   FindTraceP95(axisTimings.FullNanoseconds));
    if (orientedTimings.GpuSamples == TRACE_SAMPLE_COUNT && axisTimings.GpuSamples == TRACE_SAMPLE_COUNT)
    {
        LUDUS_LOG_INFO(LOG_TRAVERSAL,
                       "Cylinder GPU pass p95 oriented/axis-aligned: {}/{} ns.",
                       FindTraceP95(orientedTimings.GpuNanoseconds),
                       FindTraceP95(axisTimings.GpuNanoseconds));
    }
    else
    {
        LUDUS_LOG_INFO(LOG_TRAVERSAL,
                       "Cylinder GPU pass timing available for {}/{} samples.",
                       orientedTimings.GpuSamples,
                       axisTimings.GpuSamples);
    }
}

constexpr usize KEY_COUNT = 3;
constexpr usize MOVING_TRIANGLE_COUNT = 2;
constexpr usize TRIANGLE_SCALARS = TRIANGLE_VERTEX_COUNT * COORDINATE_COUNT;
constexpr usize KEY_SCALARS = MOVING_TRIANGLE_COUNT * TRIANGLE_SCALARS;
constexpr usize MOTION_POSITION_COUNT = KEY_COUNT * KEY_SCALARS;
constexpr uint32 MOTION_INDICES[]{0, 1, 2, 3, 4, 5};
constexpr float32 TWIST_OFFSET_Y = 6;
constexpr float32 STATIC_CONTROL_X = 8;
constexpr float32 FIRST_QUARTER = 0.25F;
constexpr float32 THIRD_QUARTER = 0.75F;
constexpr float32 KEY_OFFSET_X[KEY_COUNT]{-2, 2, -1};
constexpr float32 TWIST[KEY_COUNT][TRIANGLE_SCALARS]{
    {-1, -1, -2, 1, -1, -4, 0, 1, -3},
    {-1, -1, -4, 1, -1, -2, 1, 1, -3},
    {-1, -1, -2, 1, -1, -4, -1, 1, -3},
};
void FillMotionKeys(float32 shiftZ, float32 (&outPositionsGeometry)[MOTION_POSITION_COUNT])
{
    for (usize key = 0; key < KEY_COUNT; ++key)
    {
        for (usize vertex = 0; vertex < TRIANGLE_VERTEX_COUNT; ++vertex)
        {
            const usize start = vertex * COORDINATE_COUNT;
            float32* translated = &outPositionsGeometry[key * KEY_SCALARS + start];
            translated[0] = STATIC_TRIANGLE[start] + KEY_OFFSET_X[key];
            translated[1] = STATIC_TRIANGLE[start + 1];
            translated[2] = STATIC_TRIANGLE[start + 2] + shiftZ;
            float32* twisted = &outPositionsGeometry[key * KEY_SCALARS + TRIANGLE_SCALARS + start];
            twisted[0] = TWIST[key][start];
            twisted[1] = TWIST[key][start + 1] + TWIST_OFFSET_Y;
            twisted[2] = TWIST[key][start + 2] + shiftZ;
        }
    }
}
Hit FindMotionHit(const Probe& probe, const float32 (&positionsGeometry)[MOTION_POSITION_COUNT])
{
    // Freeze each triangle in double precision at the supplied shutter time,
    // then solve the projected vertical ray and reconstruct its z coordinate.
    const usize segment = probe.Time < 0.5F ? 0 : 1;
    const float64 fraction = 2 * float64(probe.Time) - float64(segment);
    Hit result;
    for (usize triangle = 0; triangle < MOVING_TRIANGLE_COUNT; ++triangle)
    {
        float64 frozen[TRIANGLE_SCALARS]{};
        for (usize scalar = 0; scalar < TRIANGLE_SCALARS; ++scalar)
        {
            const usize from = segment * KEY_SCALARS + triangle * TRIANGLE_SCALARS + scalar;
            frozen[scalar] = float64(positionsGeometry[from]) * (1 - fraction) +
                             float64(positionsGeometry[from + KEY_SCALARS]) * fraction;
        }
        const float64 edgeOneX = frozen[COORDINATE_COUNT] - frozen[0];
        const float64 edgeOneY = frozen[COORDINATE_COUNT + 1] - frozen[1];
        const float64 edgeTwoX = frozen[2 * COORDINATE_COUNT] - frozen[0];
        const float64 edgeTwoY = frozen[2 * COORDINATE_COUNT + 1] - frozen[1];
        const float64 x = float64(probe.OriginWorld[0]) - frozen[0];
        const float64 y = float64(probe.OriginWorld[1]) - frozen[1];
        const float64 determinant = edgeOneX * edgeTwoY - edgeOneY * edgeTwoX;
        const float64 u = (x * edgeTwoY - y * edgeTwoX) / determinant;
        const float64 v = (edgeOneX * y - edgeOneY * x) / determinant;
        const float64 distance = -(frozen[2] + u * (frozen[COORDINATE_COUNT + 2] - frozen[2]) +
                                   v * (frozen[2 * COORDINATE_COUNT + 2] - frozen[2]));
        if (u >= 0 && v >= 0 && u + v <= 1 && distance >= float64(probe.MinDistance) &&
            distance <= float64(probe.MaxDistance))
        {
            result =
            {
                .Distance = static_cast<float32>(distance),
                .U = static_cast<float32>(u),
                .V = static_cast<float32>(v),
                .Kind = TRIANGLE_HIT,
                .Primitive = static_cast<uint32>(triangle),
            };
        }
    }
    if (probe.OriginWorld[0] == STATIC_CONTROL_X)
    {
        result = { .Distance = TRIANGLE_DISTANCE, .U = 0.25F, .V = 0.5F, .Kind = TRIANGLE_HIT, .Instance = 1 };
    }
    return result;
}
void TestMotion(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const rhi::RayCapabilities& limits)
{
    float32 originalGeometry[MOTION_POSITION_COUNT]{};
    float32 replacementGeometry[MOTION_POSITION_COUNT]{};
    FillMotionKeys(0, originalGeometry);
    FillMotionKeys(-1, replacementGeometry);
    rhi::RayMotionGeometryDescription description
    {
        .KeyframePositions = originalGeometry,
        .Indices = MOTION_INDICES,
        .VertexCount = MOVING_TRIANGLE_COUNT * TRIANGLE_VERTEX_COUNT,
        .KeyframeCount = KEY_COUNT,
        .ByteBudget = BYTE_BUDGET,
    };
    rhi::RayGeometryHandle original;
    rhi::RayMotionGeometryDescription rejected = description;
    rejected.KeyframeCount = limits.MaxMotionKeyframes + 1;
    LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, rejected, original) == rhi::RasterStatus::CapacityExceeded);
    rejected = description;
    rejected.KeyframePositions = {originalGeometry, MOTION_POSITION_COUNT - 1};
    LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, rejected, original) == rhi::RasterStatus::InvalidDescription);
    rejected = description;
    rejected.ByteBudget = sizeof(originalGeometry) + sizeof(MOTION_INDICES);
    LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, rejected, original) == rhi::RasterStatus::CapacityExceeded);
    LUDUS_REQUIRE(rhi::GetStatus(device, original) == rhi::RasterStatus::InvalidHandle);
    LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, description, original) == rhi::RasterStatus::Pending);
    WaitReady(device, original);
    rhi::RayAllocation allocation;
    LUDUS_REQUIRE(rhi::GetRayAllocation(device, original, allocation) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(allocation.ResidentBytes > sizeof(originalGeometry) + sizeof(MOTION_INDICES));
    LUDUS_REQUIRE(allocation.ResidentBytes + allocation.ScratchBytes <= BYTE_BUDGET);
    rhi::RayGeometryHandle control = BuildStaticTriangle(device);
    rhi::RayInstanceDescription instances[]{{ .Geometry = original }, { .Geometry = control }};
    constexpr usize TRANSFORM_TRANSLATION_X = 3;
    instances[1].Transform[TRANSFORM_TRANSLATION_X] = STATIC_CONTROL_X;
    constexpr rhi::RaySceneProfile PROFILE = rhi::RaySceneProfile::TriangleMotion;
    rhi::RaySceneHandle oldScene = BuildScene(device, PROFILE, instances, 2);

    description.KeyframePositions = replacementGeometry;
    rhi::RayGeometryHandle replacement;
    LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, description, replacement) == rhi::RasterStatus::Pending);
    WaitReady(device, replacement);
    instances[0].Geometry = replacement;
    rhi::RaySceneHandle newScene = BuildScene(device, PROFILE, instances, 2);
    LUDUS_REQUIRE(rhi::Destroy(device, original) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, replacement) == rhi::RasterStatus::Ready);
    LUDUS_REQUIRE(rhi::Destroy(device, control) == rhi::RasterStatus::Ready);

    constexpr float32 SWEPT_SILHOUETTE_X = 0.69F;
    constexpr usize PROBE_COUNT = 12;
    const Probe probes[PROBE_COUNT]{
        {},
        { .Time = FIRST_QUARTER },
        { .Time = 1 },
        { .OriginWorld = {-1, 0, 0}, .Time = FIRST_QUARTER },
        { .OriginWorld = {0.5F, 0, 0}, .Time = THIRD_QUARTER },
        { .OriginWorld = {2, 0, 0}, .Time = 0.5F - TANGENT_OFFSET },
        { .OriginWorld = {2, 0, 0}, .Time = 0.5F },
        { .OriginWorld = {2, 0, 0}, .Time = 0.5F + TANGENT_OFFSET },
        { .OriginWorld = {SWEPT_SILHOUETTE_X, TWIST_OFFSET_Y, 0}, .Time = FIRST_QUARTER },
        { .OriginWorld = {SWEPT_SILHOUETTE_X, TWIST_OFFSET_Y, 0}, .Time = 1 },
        { .OriginWorld = {0, TWIST_OFFSET_Y, 0}, .Time = THIRD_QUARTER },
        { .OriginWorld = {STATIC_CONTROL_X, 0, 0}, .Time = THIRD_QUARTER },
    };
    Hit before[PROBE_COUNT]{};
    Hit after[PROBE_COUNT]{};
    Trace({device, surface, PROFILE, newScene}, probes, after, &newScene);
    Trace({device, surface, PROFILE, oldScene}, probes, before, &oldScene);
    for (usize ray = 0; ray < PROBE_COUNT; ++ray)
    {
        CompareHit(before[ray], FindMotionHit(probes[ray], originalGeometry), ray);
        CompareHit(after[ray], FindMotionHit(probes[ray], replacementGeometry), ray);
    }
    LUDUS_REQUIRE(before[0].Kind == 0);
    LUDUS_REQUIRE(before[1].Kind == TRIANGLE_HIT);
    LUDUS_REQUIRE(before[2].Kind == 0);
    LUDUS_REQUIRE(before[1].Distance != after[1].Distance);
    LUDUS_LOG_INFO(LOG_TRAVERSAL,
                   "Motion BLAS {} resident, {} scratch bytes. Both generations verified.",
                   allocation.ResidentBytes,
                   allocation.ScratchBytes);
}

void CheckUnavailable(rhi::DeviceHandle device, rhi::RaySceneProfile profile)
{
    const rhi::RaySceneDescription description{ .ByteBudget = BYTE_BUDGET, .Profile = profile };
    rhi::RaySceneHandle scene;
    LUDUS_REQUIRE(rhi::CreateRayScene(device, description, scene) == rhi::RasterStatus::Unsupported);
    const rhi::RasterBinding binding
    {
        .Kind = rhi::RasterBindingKind::RayScene,
        .Visibility = rhi::RasterVisibility::Compute,
        .RayProfile = profile,
    };
    rhi::BindingLayoutHandle layout;
    LUDUS_REQUIRE(rhi::CreateBindingLayout(device, {&binding, 1}, layout) == rhi::RasterStatus::Unsupported);
}
} // namespace

int main()
{
    logging::LogConfig logging;
    logging.Mode = logging::LogMode::Synchronous;
    logging.EnableFile = false;
    logging.EnableDebugger = false;
    static_cast<void>(logging::LogSystem::Initialize(logging));

    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Preferred.RayQueries = true;
    deviceDescription.EnableGpuTiming = true;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, deviceDescription, device, surface, &failure);
    // A Linux runner without a Vulkan driver fails at instance creation, before adapter selection.
    if (started != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::InstanceUnavailable ||
                                                failure.Error == rhi::StartupError::AdapterUnavailable))
    {
        LUDUS_LOG_INFO(LOG_TRAVERSAL, "No GPU instance or adapter available for traversal qualification");
        logging::LogSystem::Shutdown();
        return SKIPPED;
    }
    LUDUS_REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities limits;
    const rhi::RasterStatus capabilities = rhi::GetRayCapabilities(device, limits);
    LUDUS_REQUIRE(capabilities == rhi::RasterStatus::Ready || capabilities == rhi::RasterStatus::Unsupported);
    if (limits.ProceduralIntersections == true)
    {
        TestProcedural(device, surface, limits);
        TestOrientedBounds(device, surface);
    }
    else
    {
        CheckUnavailable(device, rhi::RaySceneProfile::Procedural);
        rhi::RayGeometryHandle geometry;
        LUDUS_REQUIRE(limits.MaxProceduralBounds == 0);
        LUDUS_REQUIRE(rhi::CreateProceduralRayGeometry(device, {}, geometry) == rhi::RasterStatus::Unsupported);
        LUDUS_LOG_INFO(LOG_TRAVERSAL,
                       "[capability-unavailable:procedural-intersections] Procedural traversal returned Unsupported");
    }
    if (limits.Motion == true)
    {
        TestMotion(device, surface, limits);
    }
    else
    {
        CheckUnavailable(device, rhi::RaySceneProfile::TriangleMotion);
        rhi::RayGeometryHandle geometry;
        LUDUS_REQUIRE(limits.MaxMotionKeyframes == 0);
        LUDUS_REQUIRE(rhi::CreateMotionRayGeometry(device, {}, geometry) == rhi::RasterStatus::Unsupported);
        LUDUS_LOG_INFO(LOG_TRAVERSAL, "[capability-unavailable:ray-motion] Triangle motion returned Unsupported");
    }
    if (capabilities == rhi::RasterStatus::Ready)
    {
        rhi::RayResourceStats stats;
        LUDUS_REQUIRE(rhi::GetRayResourceStats(device, stats) == rhi::RasterStatus::Ready);
        LUDUS_REQUIRE(stats.Geometries == 0 && stats.Scenes == 0 && stats.BuildScratchBytes == 0);
    }
    rhi::Shutdown();
    logging::LogSystem::Shutdown();
    return 0;
}
