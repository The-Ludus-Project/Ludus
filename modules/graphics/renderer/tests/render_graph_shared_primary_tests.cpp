// Shared primary interactions between hybrid visibility and ray-only path tracing (issue 3687).
// Runs ONE authored path estimator (shared_path_tracer.slang) through BOTH RayOnly and Hybrid (opaque + masked raster
// visibility + procedural analytic queries) routes, across provider orders, camera poses, ties, cutouts, near clip,
// mismatched sensor contracts, off-camera mirror/shadow transport, resize, reload, and timing.

#include "renderer_composite.h"
#include "shared_primary_cases.h"
#include "shared_primary_scene.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader_layout.h>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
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
constexpr uint32 WIDTH = SHARED_PRIMARY_WIDTH;
constexpr uint32 HEIGHT = SHARED_PRIMARY_HEIGHT;
constexpr uint32 RESIZED_WIDTH = 128;
constexpr uint32 RESIZED_HEIGHT = 96;
constexpr uint32 PATH_BUFFER_CAPACITY = RESIZED_WIDTH * RESIZED_HEIGHT;
constexpr uint64 COLD_TIMEOUT_SECONDS = 120;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = COLD_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr uint32 INVALID_INDEX = ~uint32{0};
constexpr usize VECTOR_WORDS = 4;
constexpr usize RECORD_VECTORS = 4;
constexpr usize RECORD_WORDS = VECTOR_WORDS * RECORD_VECTORS;
constexpr uint32 RESULT_MISS = 0;
constexpr uint32 RESULT_SURFACE = 1;
constexpr uint32 RESULT_FAILURE = 2;
constexpr uint32 ROUTE_RAY_ONLY = 0;
constexpr uint32 ROUTE_HYBRID = 1;

constexpr float64 DISTANCE_TOLERANCE = 5e-4;
constexpr float64 RADIANCE_ABSOLUTE_TOLERANCE = 5e-3;
constexpr float64 RADIANCE_RELATIVE_TOLERANCE = 1e-2;
constexpr float64 MEAN_RELATIVE_TOLERANCE = 1e-2;
constexpr uint32 MAXIMUM_DIVERGED_PIXELS = SHARED_PRIMARY_PIXEL_COUNT / 100;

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

rhi::DeviceHandle OpenDevice(rhi::SurfaceHandle& outSurface, uint32 width = WIDTH, uint32 height = HEIGHT)
{
    rhi::DeviceHandle device{};
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = width, .Height = height }, description, device, outSurface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        FAIL("Shared primary interaction parity requires a GPU adapter");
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

rhi::RasterStatus SubmitWithView(renderer::RenderGraph& inoutGraph,
                                 BorrowedView<const renderer::RenderGraphMesh> meshes,
                                 BorrowedView<const renderer::RenderGraphItem> items,
                                 const renderer::ViewDescription& camera,
                                 const renderer::SceneShaderInputs& inputs,
                                 uint64 revision,
                                 renderer::RenderGraphReport& outReport)
{
    StaticArray<renderer::ViewDescription, 1> cameras{{camera}};
    return Finish(inoutGraph,
                  inoutGraph.Update(meshes,
                                    items,
                                    {cameras.GetData(), cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    outReport,
                                    &inputs,
                                    revision));
}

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

Array<uint32> ReadBufferBySlot(rhi::DeviceHandle device,
                               renderer::RenderGraph& inoutGraph,
                               const renderer::RenderGraphPlan& plan,
                               bool shouldReadCases,
                               usize words)
{
    uint32 resource = INVALID_INDEX;
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        if (plan.Passes[i].Program == ludus::content::render_graph_format::Technique::RayTracing)
        {
            resource = shouldReadCases == true ? plan.Passes[i].Buffer1 : plan.Passes[i].Buffer0;
        }
    }
    REQUIRE(resource != INVALID_INDEX);
    rhi::BufferHandle buffer;
    usize bufferBytes = 0;
    REQUIRE(inoutGraph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
    const usize readBytes = words * sizeof(uint32);
    REQUIRE(bufferBytes >= readBytes);
    Array<uint32> result;
    REQUIRE(result.TryResize(words) == true);
    constexpr usize READBACK_CHUNK_BYTES = 65536;
    uint8* destination = reinterpret_cast<uint8*>(result.GetData());
    for (usize offset = 0; offset < readBytes; offset += READBACK_CHUNK_BYTES)
    {
        const usize chunkBytes = std::min(READBACK_CHUNK_BYTES, readBytes - offset);
        rhi::ReadbackTicket ticket;
        rhi::RasterStatus status = rhi::RequestBufferReadback(device, buffer, offset, chunkBytes, ticket);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(POLL_INTERVAL);
            status = rhi::GetStatus(device, ticket);
        }
        CAPTURE(offset, chunkBytes, readBytes, static_cast<uint32>(status));
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, destination + offset, chunkBytes) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    }
    return result;
}

struct RouteOutput final
{
    Array<uint32> Paths;
    Array<uint32> Cases;
    float64 InitializeMilliseconds = 0;
    float64 FrameMilliseconds = 0;
    float64 SteadyStateRenderMilliseconds = 0;
};

RouteOutput RunRoute(rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     const PackageLocation& location,
                     BorrowedView<const renderer::RenderGraphMesh> meshes,
                     BorrowedView<const renderer::RenderGraphItem> items,
                     const renderer::ViewDescription& camera,
                     const renderer::SceneShaderInputs& inputs,
                     bool hasCases,
                     uint32 width = WIDTH,
                     uint32 height = HEIGHT,
                     uint64 revision = 1,
                     uint32 warmupFrames = 0,
                     uint32 timedFrames = 0)
{
    RouteOutput output;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraph graph;
    const uint64 initStart = time::NowTicks();
    const rhi::RasterStatus initStatus =
        Finish(graph, graph.Initialize(device, package->GetPlan(), programs, nullptr, width, height));
    CAPTURE(location.File, static_cast<uint32>(graph.GetLastFailureStage()), static_cast<uint32>(initStatus));
    REQUIRE(initStatus == rhi::RasterStatus::Ready);
    output.InitializeMilliseconds =
        static_cast<float64>(time::NowTicks() - initStart) / static_cast<float64>(time::NANOSECONDS_PER_MILLISECOND);
    REQUIRE(Finish(graph, graph.Resize(width, height)) == rhi::RasterStatus::Ready);
    StaticArray<float32, 1> defaultUniform{{0.0F}};
    Array<renderer::RenderGraphItem> adjustedItems;
    REQUIRE(adjustedItems.TryResize(items.GetSize()) == true);
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        adjustedItems[i] = items[i];
        if (package->GetPlan().Description.UniformValueCount == 0)
        {
            adjustedItems[i].Uniforms = {};
            // The ray-only graph has no raster masked producer; ray tracing uses SceneShaderMaterial::IsAlphaMasked.
            adjustedItems[i].Coverage = renderer::RenderGraphMaterial::Opaque;
        }
        else if (adjustedItems[i].Uniforms.IsEmpty() == true)
        {
            adjustedItems[i].Uniforms = {defaultUniform.GetData(), defaultUniform.GetSize()};
        }
    }
    const BorrowedView<const renderer::RenderGraphItem> submitItems{adjustedItems.GetData(), adjustedItems.GetSize()};
    for (uint32 i = 0; i < warmupFrames; ++i)
    {
        renderer::RenderGraphReport warmupReport;
        REQUIRE(SubmitWithView(graph, meshes, submitItems, camera, inputs, revision + i, warmupReport) ==
                rhi::RasterStatus::Ready);
    }
    renderer::RenderGraphReport report;
    const uint64 frameStart = time::NowTicks();
    REQUIRE(SubmitWithView(graph, meshes, submitItems, camera, inputs, revision + warmupFrames, report) ==
            rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(graph.Render(surface, width, height, completion) == rhi::RasterStatus::Ready);
    const uint64 waitStart = time::NowTicks();
    rhi::RasterStatus renderStatus = rhi::GetStatus(device, completion);
    while (renderStatus == rhi::RasterStatus::Pending && time::NowTicks() - waitStart < COLD_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(POLL_INTERVAL);
        renderStatus = rhi::GetStatus(device, completion);
    }
    REQUIRE(renderStatus == rhi::RasterStatus::Ready);
    output.FrameMilliseconds =
        static_cast<float64>(time::NowTicks() - frameStart) / static_cast<float64>(time::NANOSECONDS_PER_MILLISECOND);
    if (timedFrames > 0)
    {
        const uint64 steadyStart = time::NowTicks();
        for (uint32 i = 0; i < timedFrames; ++i)
        {
            rhi::SubmissionToken frameToken;
            REQUIRE(graph.Render(surface, width, height, frameToken) == rhi::RasterStatus::Ready);
            const uint64 frameWaitStart = time::NowTicks();
            rhi::RasterStatus frameStatus = rhi::GetStatus(device, frameToken);
            while (frameStatus == rhi::RasterStatus::Pending &&
                   time::NowTicks() - frameWaitStart < COLD_TIMEOUT_NANOSECONDS)
            {
                threading::SleepFor(POLL_INTERVAL);
                frameStatus = rhi::GetStatus(device, frameToken);
            }
            REQUIRE(frameStatus == rhi::RasterStatus::Ready);
        }
        output.SteadyStateRenderMilliseconds = static_cast<float64>(time::NowTicks() - steadyStart) /
                                               static_cast<float64>(time::NANOSECONDS_PER_MILLISECOND) /
                                               static_cast<float64>(timedFrames);
    }
    CHECK(report.Conflicting == 0);
    CHECK(report.Unsupported == 0);
    const usize pixelCount = static_cast<usize>(width) * static_cast<usize>(height);
    output.Paths = ReadBufferBySlot(device, graph, package->GetPlan(), false, pixelCount * RECORD_WORDS);
    if (hasCases == true)
    {
        output.Cases =
            ReadBufferBySlot(device, graph, package->GetPlan(), true, SHARED_PRIMARY_CASE_COUNT * RECORD_WORDS);
    }
    return output;
}

struct ParitySummary final
{
    uint32 ComparedPixels = 0;
    uint32 FirstHitMatches = 0;
    uint32 FirstHitMismatches = 0;
    uint32 ContinuationMismatches = 0;
    uint32 RadianceMismatches = 0;
    uint32 DirectLightMismatches = 0;
    float64 MaxDistanceError = 0;
    math::Vector3d RayOnlyMean{};
    math::Vector3d HybridMean{};
};

ParitySummary CompareRoutes(const RouteOutput& rayOnly, const RouteOutput& hybrid, uint32 pixelCount)
{
    ParitySummary summary;
    summary.ComparedPixels = pixelCount;
    for (uint32 pixel = 0; pixel < pixelCount; ++pixel)
    {
        const RecordView control{rayOnly.Paths.GetData() + static_cast<usize>(pixel) * RECORD_WORDS};
        const RecordView candidate{hybrid.Paths.GetData() + static_cast<usize>(pixel) * RECORD_WORDS};
        REQUIRE(control.GetUint(3, 3) == SHARED_PRIMARY_NO_FAILURE);
        REQUIRE(candidate.GetUint(3, 3) == SHARED_PRIMARY_NO_FAILURE);

        const math::Vector3d controlRadiance = control.GetVector(0);
        const math::Vector3d hybridRadiance = candidate.GetVector(0);
        summary.RayOnlyMean = summary.RayOnlyMean + controlRadiance;
        summary.HybridMean = summary.HybridMean + hybridRadiance;

        const uint32 controlStatus = control.GetUint(2, 3);
        const uint32 hybridStatus = candidate.GetUint(2, 3);
        const uint32 controlSource = control.GetUint(2, 1);
        const uint32 hybridSource = candidate.GetUint(2, 1);
        const float64 controlDistance = control.GetFloat(2, 2);
        const float64 hybridDistance = candidate.GetFloat(2, 2);
        const bool isSameFirstHit =
            controlStatus == hybridStatus && controlSource == hybridSource &&
            (controlStatus != RESULT_SURFACE ||
             std::abs(controlDistance - hybridDistance) <= DISTANCE_TOLERANCE * std::max(1.0, controlDistance));
        if (isSameFirstHit == true)
        {
            summary.FirstHitMatches += 1;
            if (controlStatus == RESULT_SURFACE)
            {
                summary.MaxDistanceError =
                    std::max(summary.MaxDistanceError, std::abs(controlDistance - hybridDistance));
            }
            const bool isSameContinuation = control.GetUint(3, 0) == candidate.GetUint(3, 0) &&
                                            std::abs(control.GetFloat(3, 1) - candidate.GetFloat(3, 1)) <=
                                                DISTANCE_TOLERANCE * std::max(1.0, control.GetFloat(3, 1));
            if (isSameContinuation == false)
            {
                summary.ContinuationMismatches += 1;
            }
        }
        else
        {
            summary.FirstHitMismatches += 1;
        }

        const math::Vector3d directDelta = control.GetVector(1) - candidate.GetVector(1);
        const float64 maxDirectDelta =
            std::max({std::abs(directDelta.X), std::abs(directDelta.Y), std::abs(directDelta.Z)});
        const math::Vector3d controlDirect = control.GetVector(1);
        const float64 directScale =
            std::max({1.0, std::abs(controlDirect.X), std::abs(controlDirect.Y), std::abs(controlDirect.Z)});
        if (isSameFirstHit == true &&
            maxDirectDelta > std::max(RADIANCE_ABSOLUTE_TOLERANCE, RADIANCE_RELATIVE_TOLERANCE * directScale))
        {
            summary.DirectLightMismatches += 1;
        }

        const math::Vector3d radianceDelta = controlRadiance - hybridRadiance;
        const float64 maxRadianceDelta =
            std::max({std::abs(radianceDelta.X), std::abs(radianceDelta.Y), std::abs(radianceDelta.Z)});
        const float64 radianceScale =
            std::max({1.0, std::abs(controlRadiance.X), std::abs(controlRadiance.Y), std::abs(controlRadiance.Z)});
        if (isSameFirstHit == true &&
            maxRadianceDelta > std::max(RADIANCE_ABSOLUTE_TOLERANCE, RADIANCE_RELATIVE_TOLERANCE * radianceScale))
        {
            summary.RadianceMismatches += 1;
        }
    }
    const float64 inverseCount = 1.0 / static_cast<float64>(pixelCount);
    summary.RayOnlyMean = summary.RayOnlyMean * inverseCount;
    summary.HybridMean = summary.HybridMean * inverseCount;
    return summary;
}

void CheckMeanAgreement(const math::Vector3d& rayOnlyMean, const math::Vector3d& hybridMean)
{
    const auto checkChannel = [](float64 control, float64 candidate) {
        const float64 tolerance = std::max(RADIANCE_ABSOLUTE_TOLERANCE, MEAN_RELATIVE_TOLERANCE * std::abs(control));
        CHECK(std::abs(candidate - control) <= tolerance);
    };
    checkChannel(rayOnlyMean.X, hybridMean.X);
    checkChannel(rayOnlyMean.Y, hybridMean.Y);
    checkChannel(rayOnlyMean.Z, hybridMean.Z);
}
} // namespace

TEST_CASE("Hybrid visibility and ray-only path tracing share primary interactions and one estimator",
          "[render-graph][gpu][scene-query][hybrid][shared-primary]")
{
    RhiGuard guard;
    rhi::SurfaceHandle surface;
    const rhi::DeviceHandle device = OpenDevice(surface);
    const testing::SharedPrimaryScene scene;
    const renderer::ViewDescription poseA =
        testing::SharedPrimaryScene::MakePerspectiveView({0.0F, -4.0F, 1.5F}, {0.0F, 2.0F, 1.5F}, WIDTH, HEIGHT);

    const PackageLocation rayOnlyPackage{LUDUS_RG3_SHARED_PRIMARY_RAY_ONLY_DIRECTORY,
                                         "rg2_shared_primary_ray_only.lurgrt"};
    const PackageLocation hybridBvhPackage{LUDUS_RG3_SHARED_PRIMARY_HYBRID_BVH_DIRECTORY,
                                           "rg2_shared_primary_hybrid_bvh.lurgrt"};
    const PackageLocation hybridScanPackage{LUDUS_RG3_SHARED_PRIMARY_HYBRID_SCAN_DIRECTORY,
                                            "rg2_shared_primary_hybrid_scan.lurgrt"};
    const PackageLocation hybridReorderedPackage{LUDUS_RG3_SHARED_PRIMARY_HYBRID_REORDERED_DIRECTORY,
                                                 "rg2_shared_primary_hybrid_reordered.lurgrt"};

    const BorrowedView<const renderer::RenderGraphMesh> meshes{scene.Meshes.GetData(), scene.Meshes.GetSize()};
    const BorrowedView<const renderer::RenderGraphItem> items{scene.Items.GetData(), scene.Items.GetSize()};

    SECTION("Pose A parity, contract probes, provider variants, resize, reload, and timing")
    {
        const RouteOutput rayOnly =
            RunRoute(device, surface, rayOnlyPackage, meshes, items, poseA, scene.Inputs, false, WIDTH, HEIGHT, 1, 1);
        const RouteOutput hybridBvh =
            RunRoute(device, surface, hybridBvhPackage, meshes, items, poseA, scene.Inputs, true, WIDTH, HEIGHT, 1, 1);
        const RouteOutput hybridScan =
            RunRoute(device, surface, hybridScanPackage, meshes, items, poseA, scene.Inputs, true, WIDTH, HEIGHT, 1, 1);
        const RouteOutput hybridReordered = RunRoute(device,
                                                     surface,
                                                     hybridReorderedPackage,
                                                     meshes,
                                                     items,
                                                     poseA,
                                                     scene.Inputs,
                                                     true,
                                                     WIDTH,
                                                     HEIGHT,
                                                     1,
                                                     1);
        constexpr uint32 TIMED_FRAMES = 10;
        const RouteOutput rayOnlyTimed = RunRoute(device,
                                                  surface,
                                                  rayOnlyPackage,
                                                  meshes,
                                                  items,
                                                  poseA,
                                                  scene.Inputs,
                                                  false,
                                                  WIDTH,
                                                  HEIGHT,
                                                  1,
                                                  1,
                                                  TIMED_FRAMES);
        const RouteOutput hybridTimed = RunRoute(device,
                                                 surface,
                                                 hybridBvhPackage,
                                                 meshes,
                                                 items,
                                                 poseA,
                                                 scene.Inputs,
                                                 true,
                                                 WIDTH,
                                                 HEIGHT,
                                                 1,
                                                 1,
                                                 TIMED_FRAMES);

        // Count hits per source ID to verify foreground ordering (both ways), cutouts, plane, mirror and lamp.
        uint32 frontQuadCount = 0;
        uint32 sphereCount = 0;
        uint32 floorCount = 0;
        uint32 wallBackCount = 0;
        uint32 maskCoveredCount = 0;
        uint32 cutoutSphereCount = 0;
        uint32 mirrorCount = 0;
        uint32 lampCount = 0;
        uint32 missCount = 0;
        for (uint32 pixel = 0; pixel < SHARED_PRIMARY_PIXEL_COUNT; ++pixel)
        {
            const RecordView hit{hybridBvh.Paths.GetData() + static_cast<usize>(pixel) * RECORD_WORDS};
            const uint32 status = hit.GetUint(2, 3);
            const uint32 source = hit.GetUint(2, 1);
            if (status == RESULT_MISS)
            {
                missCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_FRONT_QUAD)
            {
                frontQuadCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_SPHERE)
            {
                sphereCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_FLOOR)
            {
                floorCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_WALL_BACK)
            {
                wallBackCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_MASK)
            {
                maskCoveredCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_TIE_HIGH)
            {
                cutoutSphereCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_MIRROR)
            {
                mirrorCount += 1;
            }
            else if (source == SHARED_PRIMARY_SOURCE_LAMP)
            {
                lampCount += 1;
            }
        }
        std::printf("[shared-primary] coverage: front_quad=%u sphere=%u floor=%u wall_back=%u mask_solid=%u "
                    "cutout_sphere=%u mirror=%u lamp=%u miss=%u\n",
                    frontQuadCount,
                    sphereCount,
                    floorCount,
                    wallBackCount,
                    maskCoveredCount,
                    cutoutSphereCount,
                    mirrorCount,
                    lampCount,
                    missCount);
        CHECK(frontQuadCount > 0);
        CHECK(sphereCount > 0);
        CHECK(floorCount > 0);
        CHECK(wallBackCount > 0);
        CHECK(maskCoveredCount > 0);
        CHECK(cutoutSphereCount > 0);
        CHECK(mirrorCount > 0);

        const ParitySummary summary = CompareRoutes(rayOnly, hybridBvh, SHARED_PRIMARY_PIXEL_COUNT);
        std::printf("[shared-primary] poseA: matches=%u/%u first_mismatch=%u cont_mismatch=%u rad_mismatch=%u "
                    "direct_mismatch=%u "
                    "max_dist=%.6g mean_ray=(%.5f,%.5f,%.5f) mean_hybrid=(%.5f,%.5f,%.5f) "
                    "init_ms=(ray=%.2f,hybrid=%.2f) frame_ms=(ray=%.2f,hybrid=%.2f) steady_ms=(ray=%.2f,hybrid=%.2f)\n",
                    summary.FirstHitMatches,
                    summary.ComparedPixels,
                    summary.FirstHitMismatches,
                    summary.ContinuationMismatches,
                    summary.RadianceMismatches,
                    summary.DirectLightMismatches,
                    summary.MaxDistanceError,
                    summary.RayOnlyMean.X,
                    summary.RayOnlyMean.Y,
                    summary.RayOnlyMean.Z,
                    summary.HybridMean.X,
                    summary.HybridMean.Y,
                    summary.HybridMean.Z,
                    rayOnly.InitializeMilliseconds,
                    hybridBvh.InitializeMilliseconds,
                    rayOnly.FrameMilliseconds,
                    hybridBvh.FrameMilliseconds,
                    rayOnlyTimed.SteadyStateRenderMilliseconds,
                    hybridTimed.SteadyStateRenderMilliseconds);
        CHECK(summary.FirstHitMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CHECK(summary.ContinuationMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CHECK(summary.DirectLightMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CHECK(summary.RadianceMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CheckMeanAgreement(summary.RayOnlyMean, summary.HybridMean);

        // Provider order and triangle traversal strategy must agree on every pixel.
        const ParitySummary scanSummary = CompareRoutes(hybridBvh, hybridScan, SHARED_PRIMARY_PIXEL_COUNT);
        const ParitySummary reorderedSummary = CompareRoutes(hybridBvh, hybridReordered, SHARED_PRIMARY_PIXEL_COUNT);
        CHECK(scanSummary.FirstHitMismatches == 0);
        CHECK(scanSummary.RadianceMismatches == 0);
        CHECK(reorderedSummary.FirstHitMismatches == 0);
        CHECK(reorderedSummary.RadianceMismatches == 0);

        // Contract probes.
        const auto getCase = [&hybridBvh](usize index) {
            return RecordView{hybridBvh.Cases.GetData() + index * RECORD_WORDS};
        };
        const RecordView jitter = getCase(SHARED_PRIMARY_CASE_JITTER_ROUTE);
        CHECK(jitter.GetUint(0, 0) == RESULT_FAILURE);
        CHECK(jitter.GetUint(0, 3) == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        CHECK(jitter.GetUint(3, 0) == ROUTE_RAY_ONLY);

        const RecordView thinLens = getCase(SHARED_PRIMARY_CASE_THIN_LENS_ROUTE);
        CHECK(thinLens.GetUint(0, 0) == RESULT_FAILURE);
        CHECK(thinLens.GetUint(0, 3) == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        CHECK(thinLens.GetUint(3, 0) == ROUTE_RAY_ONLY);

        const RecordView shutter = getCase(SHARED_PRIMARY_CASE_SHUTTER_ROUTE);
        CHECK(shutter.GetUint(0, 0) == RESULT_FAILURE);
        CHECK(shutter.GetUint(0, 3) == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        CHECK(shutter.GetUint(3, 0) == ROUTE_RAY_ONLY);

        const RecordView nearClip = getCase(SHARED_PRIMARY_CASE_NEAR_CLIP);
        CHECK(nearClip.GetUint(0, 0) == RESULT_FAILURE);
        CHECK(nearClip.GetUint(0, 3) == LUDUS_SCENE_FAILURE_STORED_RECORD);

        const RecordView mirrorOffscreen = getCase(SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN);
        CHECK(mirrorOffscreen.GetUint(0, 0) == RESULT_SURFACE);
        CHECK(mirrorOffscreen.GetUint(0, 1) == LUDUS_SCENE_PRIMITIVE_KIND_SPHERE);
        CHECK(mirrorOffscreen.GetUint(3, 3) == SHARED_PRIMARY_SOURCE_OFFSCREEN);

        const RecordView shadowOffscreen = getCase(SHARED_PRIMARY_CASE_SHADOW_OFFSCREEN);
        CHECK(shadowOffscreen.GetUint(0, 0) == RESULT_SURFACE);
        CHECK(shadowOffscreen.GetUint(0, 3) == SHARED_PRIMARY_NO_FAILURE);

        const RecordView roundtrip = getCase(SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP);
        CHECK(roundtrip.GetUint(0, 0) == RESULT_SURFACE);
        CHECK(roundtrip.GetUint(0, 1) == LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE);
        CHECK(roundtrip.GetUint(3, 3) == SHARED_PRIMARY_SOURCE_FRONT_QUAD);
        CHECK(roundtrip.GetUint(3, 0) == ROUTE_HYBRID);

        // Camera motion: Pose B.
        const renderer::ViewDescription poseBRender =
            testing::SharedPrimaryScene::MakePerspectiveView({0.8F, -3.5F, 1.8F}, {-0.2F, 2.2F, 1.4F}, WIDTH, HEIGHT);
        const RouteOutput rayOnlyB =
            RunRoute(device, surface, rayOnlyPackage, meshes, items, poseBRender, scene.Inputs, false);
        const RouteOutput hybridB =
            RunRoute(device, surface, hybridBvhPackage, meshes, items, poseBRender, scene.Inputs, true);
        const ParitySummary summaryB = CompareRoutes(rayOnlyB, hybridB, SHARED_PRIMARY_PIXEL_COUNT);
        CHECK(summaryB.FirstHitMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CheckMeanAgreement(summaryB.RayOnlyMean, summaryB.HybridMean);

        // Resize: 128x96.
        const renderer::ViewDescription resizedView =
            testing::SharedPrimaryScene::MakePerspectiveView({0.0F, -4.0F, 1.5F},
                                                             {0.0F, 2.0F, 1.5F},
                                                             RESIZED_WIDTH,
                                                             RESIZED_HEIGHT);
        const RouteOutput rayOnlyResized = RunRoute(device,
                                                    surface,
                                                    rayOnlyPackage,
                                                    meshes,
                                                    items,
                                                    resizedView,
                                                    scene.Inputs,
                                                    false,
                                                    RESIZED_WIDTH,
                                                    RESIZED_HEIGHT);
        const RouteOutput hybridResized = RunRoute(device,
                                                   surface,
                                                   hybridBvhPackage,
                                                   meshes,
                                                   items,
                                                   resizedView,
                                                   scene.Inputs,
                                                   true,
                                                   RESIZED_WIDTH,
                                                   RESIZED_HEIGHT);
        const ParitySummary resizedSummary = CompareRoutes(rayOnlyResized, hybridResized, PATH_BUFFER_CAPACITY);
        CHECK(resizedSummary.FirstHitMismatches <= PATH_BUFFER_CAPACITY / 100);
        CheckMeanAgreement(resizedSummary.RayOnlyMean, resizedSummary.HybridMean);

        // Reload: re-initialize hybrid graph with a fresh instance and verify identical sample output.
        const RouteOutput hybridReloaded =
            RunRoute(device, surface, hybridBvhPackage, meshes, items, poseA, scene.Inputs, true, WIDTH, HEIGHT, 1, 1);
        const ParitySummary reloadSummary = CompareRoutes(hybridBvh, hybridReloaded, SHARED_PRIMARY_PIXEL_COUNT);
        CHECK(reloadSummary.FirstHitMismatches == 0);
        CHECK(reloadSummary.RadianceMismatches == 0);

        // Reload at a higher generation revision (42): both routes agree identically on the new generation.
        const RouteOutput rayOnlyReloaded42 =
            RunRoute(device, surface, rayOnlyPackage, meshes, items, poseA, scene.Inputs, false, WIDTH, HEIGHT, 42);
        const RouteOutput hybridReloaded42 =
            RunRoute(device, surface, hybridBvhPackage, meshes, items, poseA, scene.Inputs, true, WIDTH, HEIGHT, 42);
        const ParitySummary reload42Summary =
            CompareRoutes(rayOnlyReloaded42, hybridReloaded42, SHARED_PRIMARY_PIXEL_COUNT);
        CHECK(reload42Summary.FirstHitMismatches == 0);
        CHECK(reload42Summary.RadianceMismatches == 0);
    }

    SECTION("Hybrid visibility keeps a distance field among the rasterized meshes")
    {
        renderer::BoundedField field;
        field.SourceId = SHARED_PRIMARY_SOURCE_FIELD;
        field.FieldToWorld.Translation = {0.4F, 2.6F, 1.8F};
        field.HalfExtent = {0.25F, 0.1F, 0.2F};
        field.Radius = 0.1F;
        field.MaterialIndex = testing::SharedPrimaryScene::Wall;
        renderer::SceneShaderInputs inputs = scene.Inputs;
        inputs.Fields = {&field, 1};
        const renderer::ViewDescription view =
            testing::SharedPrimaryScene::MakePerspectiveView({0.0F, -4.0F, 1.5F}, {0.0F, 2.0F, 1.5F}, WIDTH, HEIGHT);
        const RouteOutput rayOnly = RunRoute(device, surface, rayOnlyPackage, meshes, items, view, inputs, false);
        const RouteOutput hybrid = RunRoute(device, surface, hybridBvhPackage, meshes, items, view, inputs, true);
        usize fieldPixels = 0;
        usize frontPixels = 0;
        for (usize pixel = 0; pixel < SHARED_PRIMARY_PIXEL_COUNT; ++pixel)
        {
            const uint32 sourceId = RecordView{hybrid.Paths.GetData() + pixel * RECORD_WORDS}.GetUint(2, 1);
            fieldPixels += sourceId == SHARED_PRIMARY_SOURCE_FIELD ? 1U : 0U;
            frontPixels += sourceId == SHARED_PRIMARY_SOURCE_FRONT_QUAD ? 1U : 0U;
        }
        CHECK(fieldPixels > 0);
        CHECK(frontPixels > 0);
        const ParitySummary summary = CompareRoutes(rayOnly, hybrid, SHARED_PRIMARY_PIXEL_COUNT);
        CHECK(summary.FirstHitMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CHECK(summary.RadianceMismatches <= MAXIMUM_DIVERGED_PIXELS);
        CheckMeanAgreement(summary.RayOnlyMean, summary.HybridMean);
    }

    SECTION("Exact ties resolve identically both ways and background misses stay clear")
    {
        // One mesh quad at y = 6, one coincident analytic plane at y = 6.
        StaticArray<math::Vector3, 4> tieQuad{{{-4, 6, -4}, {4, 6, -4}, {4, 6, 4}, {-4, 6, 4}}};
        StaticArray<uint32, 6> tieIndices{{0, 1, 2, 0, 2, 3}};
        uint32 meshMaterial = 0;
        StaticArray<renderer::RenderGraphMesh, 1> tieMeshes{};
        tieMeshes[0].Geometry = {tieQuad.GetData(), tieQuad.GetSize(), tieIndices.GetData(), tieIndices.GetSize()};
        tieMeshes[0].MaterialBindings = {&meshMaterial, 1};
        StaticArray<renderer::RenderGraphItem, 1> tieItems{};
        tieItems[0].SourceId = SHARED_PRIMARY_SOURCE_TIE_MESH;
        tieItems[0].MeshIndex = 0;
        tieItems[0].Material.Color = {1, 1, 1, 1};
        StaticArray<renderer::SceneShaderMaterial, 1> tieMaterials{};
        tieMaterials[0].BaseColor = {0.4F, 0.7F, 0.3F};
        tieMaterials[0].Roughness = 0.8F;
        StaticArray<renderer::AnalyticSurface, 1> tiePlane{};
        tiePlane[0] = {SHARED_PRIMARY_SOURCE_TIE_LOW,
                       renderer::AnalyticSurfaceKind::Plane,
                       {{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}}, {0, 6, 0}},
                       0};
        renderer::SceneShaderInputs tieInputs;
        tieInputs.Materials = {tieMaterials.GetData(), tieMaterials.GetSize()};
        tieInputs.AnalyticSurfaces = {tiePlane.GetData(), tiePlane.GetSize()};
        const renderer::ViewDescription straightView =
            testing::SharedPrimaryScene::MakePerspectiveView({0, -2, 0}, {0, 6, 0}, WIDTH, HEIGHT);

        // Plane source (40) < Mesh source (47): analytic plane wins center pixel.
        const RouteOutput rayPlane = RunRoute(device,
                                              surface,
                                              rayOnlyPackage,
                                              {tieMeshes.GetData(), 1},
                                              {tieItems.GetData(), 1},
                                              straightView,
                                              tieInputs,
                                              false);
        const RouteOutput hybridPlane = RunRoute(device,
                                                 surface,
                                                 hybridBvhPackage,
                                                 {tieMeshes.GetData(), 1},
                                                 {tieItems.GetData(), 1},
                                                 straightView,
                                                 tieInputs,
                                                 true);
        const usize centerPixel = (HEIGHT / 2) * WIDTH + (WIDTH / 2);
        const RecordView rayPlaneHit{rayPlane.Paths.GetData() + centerPixel * RECORD_WORDS};
        const RecordView hybridPlaneHit{hybridPlane.Paths.GetData() + centerPixel * RECORD_WORDS};
        CHECK(rayPlaneHit.GetUint(2, 1) == SHARED_PRIMARY_SOURCE_TIE_LOW);
        CHECK(hybridPlaneHit.GetUint(2, 1) == SHARED_PRIMARY_SOURCE_TIE_LOW);

        // Plane source (48) > Mesh source (47): mesh wins center pixel.
        tiePlane[0].SourceId = SHARED_PRIMARY_SOURCE_TIE_HIGH;
        const RouteOutput rayMesh = RunRoute(device,
                                             surface,
                                             rayOnlyPackage,
                                             {tieMeshes.GetData(), 1},
                                             {tieItems.GetData(), 1},
                                             straightView,
                                             tieInputs,
                                             false);
        const RouteOutput hybridMesh = RunRoute(device,
                                                surface,
                                                hybridBvhPackage,
                                                {tieMeshes.GetData(), 1},
                                                {tieItems.GetData(), 1},
                                                straightView,
                                                tieInputs,
                                                true);
        const RecordView rayMeshHit{rayMesh.Paths.GetData() + centerPixel * RECORD_WORDS};
        const RecordView hybridMeshHit{hybridMesh.Paths.GetData() + centerPixel * RECORD_WORDS};
        CHECK(rayMeshHit.GetUint(2, 1) == SHARED_PRIMARY_SOURCE_TIE_MESH);
        CHECK(hybridMeshHit.GetUint(2, 1) == SHARED_PRIMARY_SOURCE_TIE_MESH);

        // Background miss: look away from the tie quad with no analytic plane.
        tieInputs.AnalyticSurfaces = {};
        const renderer::ViewDescription missView =
            testing::SharedPrimaryScene::MakePerspectiveView({0, -2, 0}, {0, -10, 0}, WIDTH, HEIGHT);
        const RouteOutput hybridMiss = RunRoute(device,
                                                surface,
                                                hybridBvhPackage,
                                                {tieMeshes.GetData(), 1},
                                                {tieItems.GetData(), 1},
                                                missView,
                                                tieInputs,
                                                true);
        const RecordView missHit{hybridMiss.Paths.GetData() + centerPixel * RECORD_WORDS};
        CHECK(missHit.GetUint(2, 3) == RESULT_MISS);
    }
}
