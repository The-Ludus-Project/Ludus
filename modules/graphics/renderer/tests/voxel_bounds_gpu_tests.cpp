#include "../src/internal/voxel_bounds.h"
#include "voxel_bounds_fixtures.h"

#include "voxel_bounds_bare_primary.h"
#include "voxel_bounds_bare_primary_count.h"
#include "voxel_bounds_bare_secondary.h"
#include "voxel_bounds_bare_secondary_count.h"
#include "voxel_bounds_chebyshev_primary.h"
#include "voxel_bounds_chebyshev_primary_count.h"
#include "voxel_bounds_chebyshev_secondary.h"
#include "voxel_bounds_chebyshev_secondary_count.h"
#include "voxel_bounds_directional_primary.h"
#include "voxel_bounds_directional_primary_count.h"
#include "voxel_bounds_directional_secondary.h"
#include "voxel_bounds_directional_secondary_count.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/compute_workload.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cstring>

namespace
{
using namespace ludus::foundation;
namespace format = ludus::content::voxel_format;
namespace rhi = ludus::graphics::rhi;
namespace testing = ludus::graphics::renderer::testing;
namespace voxel = ludus::content::voxel;
namespace bounds = ludus::graphics::renderer::internal;
using Status = rhi::RasterStatus;

constexpr uint32 GROUP_EDGE = 8;
constexpr uint32 PARITY_EXTENT = 64;
constexpr uint32 BENCH_EXTENT = 512;
constexpr usize WARMUP_DISPATCHES = 8;
constexpr usize TIMED_DISPATCHES = 32;
constexpr usize BUILD_TIMING_RUNS = 5;
constexpr uint64 TIMEOUT_NANOSECONDS = 60 * time::NANOSECONDS_PER_SECOND;
constexpr usize PARAMETER_VECTORS = 6;
constexpr uint32 COORD_MASK = 0xFFFU;
constexpr uint32 COORD_SHIFT = 12;
constexpr uint32 FACE_MASK = 0xFU;
constexpr uint32 HIT_BIT = 0x10000U;
constexpr float64 GPU_DISTANCE_TOLERANCE_CELLS = 1e-3;
constexpr usize MAXIMUM_WORKLOAD_BYTES = usize{256} * 1024 * 1024;
constexpr float64 MEDIAN_FRACTION = 0.5;
constexpr float64 P95_FRACTION = 0.95;

struct PackedHit final
{
    uint32 XY = 0;
    uint32 ZF = 0;
    uint32 Material = 0;
    uint32 DistanceBits = 0;
};

struct VisitCount final
{
    uint32 Steps = 0;
    uint32 Descents = 0;
};

struct DeviceSession final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};

    DeviceSession()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        description.EnableGpuTiming = true;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, Device, Surface);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:compute-storage] No Metal adapter");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::SetFrameTarget(Device, Surface, {8, 8, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    }

    ~DeviceSession()
    {
        rhi::Shutdown();
    }

    DeviceSession(const DeviceSession&) = delete;
    DeviceSession& operator=(const DeviceSession&) = delete;
};

struct ShaderSet final
{
    const char* NameOrNull = nullptr;
    bounds::VoxelBoundMode Mode = bounds::VoxelBoundMode::Bare;
    rhi::RasterShaderDescription Primary{};
    rhi::RasterShaderDescription PrimaryCount{};
    rhi::RasterShaderDescription Secondary{};
    rhi::RasterShaderDescription SecondaryCount{};
};

ShaderSet MakeShaderSet(bounds::VoxelBoundMode mode) noexcept
{
    ShaderSet result{};
    result.Mode = mode;
    if (mode == bounds::VoxelBoundMode::Bare)
    {
        result.NameOrNull = "Bare";
        result.Primary = ludus::shaders::voxel_bounds_bare_primary::Compute();
        result.PrimaryCount = ludus::shaders::voxel_bounds_bare_primary_count::Compute();
        result.Secondary = ludus::shaders::voxel_bounds_bare_secondary::Compute();
        result.SecondaryCount = ludus::shaders::voxel_bounds_bare_secondary_count::Compute();
    }
    else if (mode == bounds::VoxelBoundMode::Chebyshev)
    {
        result.NameOrNull = "Chebyshev";
        result.Primary = ludus::shaders::voxel_bounds_chebyshev_primary::Compute();
        result.PrimaryCount = ludus::shaders::voxel_bounds_chebyshev_primary_count::Compute();
        result.Secondary = ludus::shaders::voxel_bounds_chebyshev_secondary::Compute();
        result.SecondaryCount = ludus::shaders::voxel_bounds_chebyshev_secondary_count::Compute();
    }
    else
    {
        result.NameOrNull = "Directional";
        result.Primary = ludus::shaders::voxel_bounds_directional_primary::Compute();
        result.PrimaryCount = ludus::shaders::voxel_bounds_directional_primary_count::Compute();
        result.Secondary = ludus::shaders::voxel_bounds_directional_secondary::Compute();
        result.SecondaryCount = ludus::shaders::voxel_bounds_directional_secondary_count::Compute();
    }
    return result;
}

uint32 PackFloat(float64 value) noexcept
{
    return std::bit_cast<uint32>(static_cast<float32>(value));
}

StaticArray<uint32, PARAMETER_VECTORS * 4> BuildParameters(ludus::graphics::renderer::VoxelCoordinates size,
                                                           const testing::VoxelBenchmarkCamera& camera,
                                                           uint32 extent) noexcept
{
    const uint32 chunkX = format::GetCoveringCount(size[0], format::CHUNK_EDGE_CELLS);
    const uint32 chunkY = format::GetCoveringCount(size[1], format::CHUNK_EDGE_CELLS);
    const uint32 chunkZ = format::GetCoveringCount(size[2], format::CHUNK_EDGE_CELLS);
    return {{
        size[0],
        size[1],
        size[2],
        chunkX,
        chunkY,
        chunkZ,
        extent,
        extent,
        PackFloat(camera.OriginCell.X),
        PackFloat(camera.OriginCell.Y),
        PackFloat(camera.OriginCell.Z),
        PackFloat(camera.MaxDistanceCell),
        PackFloat(camera.Forward.X),
        PackFloat(camera.Forward.Y),
        PackFloat(camera.Forward.Z),
        PackFloat(camera.HalfTanFov),
        PackFloat(camera.Right.X),
        PackFloat(camera.Right.Y),
        PackFloat(camera.Right.Z),
        0U,
        PackFloat(camera.Up.X),
        PackFloat(camera.Up.Y),
        PackFloat(camera.Up.Z),
        0U,
    }};
}

Array<uint32> PadNodesToVec4(const Array<uint32>& source)
{
    const usize padded = ((source.GetSize() + 3) / 4) * 4;
    Array<uint32> output;
    REQUIRE(output.TryResize(padded) == true);
    for (usize i = 0; i < padded; ++i)
    {
        output[i] = i < source.GetSize() ? source[i] : 0U;
    }
    return output;
}

void WaitForWorkload(rhi::DeviceHandle device, rhi::ComputeWorkload& inoutWorkload, Status status)
{
    REQUIRE((status == Status::Ready || status == Status::Pending) == true);
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = inoutWorkload.Poll();
        if (status == Status::Pending)
        {
            threading::YieldThread();
        }
    }
    REQUIRE(status == Status::Ready);
}

void ReadBuffer(rhi::DeviceHandle device, rhi::BufferHandle buffer, void* destination, usize bytes)
{
    constexpr usize READBACK_CHUNK_BYTES = usize{256} * 1024;
    uint8* outBytes = static_cast<uint8*>(destination);
    for (usize offset = 0; offset < bytes; offset += READBACK_CHUNK_BYTES)
    {
        const usize chunkBytes = math::Min(READBACK_CHUNK_BYTES, bytes - offset);
        rhi::ReadbackTicket ticket;
        Status status = rhi::RequestBufferReadback(device, buffer, offset, chunkBytes, ticket);
        const uint64 start = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            REQUIRE(rhi::PollLifetime(device) == Status::Ready);
            status = rhi::GetStatus(device, ticket);
            if (status == Status::Pending)
            {
                threading::YieldThread();
            }
        }
        CAPTURE(offset, chunkBytes, bytes);
        REQUIRE(status == Status::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, outBytes + offset, chunkBytes) == Status::Ready);
        REQUIRE(rhi::Release(device, ticket) == Status::Ready);
    }
}

void ExecuteGraph(rhi::DeviceHandle device, rhi::SurfaceHandle surface, rhi::OrderedGraph& inoutGraph)
{
    const uint64 start = time::NowTicks();
    rhi::SubmissionToken completion;
    Status status = rhi::ExecuteOrderedGraph(device, surface, inoutGraph, completion);
    while (status == Status::NotReady && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        threading::YieldThread();
        status = rhi::ExecuteOrderedGraph(device, surface, inoutGraph, completion);
    }
    REQUIRE(status == Status::Ready);
    while (rhi::GetStatus(device, completion) == Status::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        threading::YieldThread();
    }
    REQUIRE(rhi::GetStatus(device, completion) == Status::Ready);
}

rhi::ComputeWorkload BuildWorkload(rhi::DeviceHandle device,
                                   const StaticArray<uint32, PARAMETER_VECTORS * 4>& parameters,
                                   const Array<uint32>& paddedNodes,
                                   const Array<PackedHit>& primaryInput,
                                   uint32 extent,
                                   const rhi::RasterShaderDescription& shader,
                                   const char* passNameOrNull,
                                   bool isSecondary,
                                   bool isCounted,
                                   usize& outHitBufferIndex,
                                   usize& outStatsBufferIndex)
{
    const usize rayCount = static_cast<usize>(extent) * static_cast<usize>(extent);
    const usize parameterBytes = parameters.GetSize() * sizeof(uint32);
    const usize nodeBytes = paddedNodes.GetSize() * sizeof(uint32);
    const usize hitBytes = rayCount * sizeof(PackedHit);
    const usize primaryBytes = primaryInput.GetSize() * sizeof(PackedHit);
    const usize statsBytes = rayCount * sizeof(VisitCount);

    StaticArray<rhi::ComputeWorkloadBuffer, 5> buffers{};
    StaticArray<rhi::ComputeWorkloadBinding, 5> bindings{};
    usize count = 0;
    buffers[count] = {parameterBytes, {reinterpret_cast<const uint8*>(parameters.GetData()), parameterBytes}, true, {}};
    bindings[count] = {static_cast<uint32>(count), static_cast<uint32>(count), 0, parameterBytes, false};
    ++count;
    buffers[count] = {nodeBytes, {reinterpret_cast<const uint8*>(paddedNodes.GetData()), nodeBytes}, true, {}};
    bindings[count] = {static_cast<uint32>(count), static_cast<uint32>(count), 0, nodeBytes, false};
    ++count;
    if (isSecondary == true)
    {
        buffers[count] = {primaryBytes,
                          {reinterpret_cast<const uint8*>(primaryInput.GetData()), primaryBytes},
                          true,
                          {}};
        bindings[count] = {static_cast<uint32>(count), static_cast<uint32>(count), 0, primaryBytes, false};
        ++count;
    }
    outHitBufferIndex = count;
    buffers[count] = {hitBytes, {}, false, {}};
    bindings[count] = {static_cast<uint32>(count), static_cast<uint32>(count), 0, hitBytes, true};
    ++count;
    outStatsBufferIndex = count;
    if (isCounted == true)
    {
        buffers[count] = {statsBytes, {}, false, {}};
        bindings[count] = {static_cast<uint32>(count), static_cast<uint32>(count), 0, statsBytes, true};
        ++count;
    }

    rhi::ComputeWorkloadKernel kernel{};
    kernel.NameOrNull = passNameOrNull;
    kernel.Shader = shader;
    kernel.Bindings = {bindings.GetData(), count};
    kernel.GroupsX = extent / GROUP_EDGE;
    kernel.GroupsY = extent / GROUP_EDGE;
    kernel.GroupsZ = 1;

    rhi::ComputeWorkloadDescription description{};
    description.Buffers = {buffers.GetData(), count};
    description.Kernels = {&kernel, 1};
    description.MaximumBufferBytes = MAXIMUM_WORKLOAD_BYTES;

    rhi::ComputeWorkload workload;
    const Status status = workload.Initialize(device, description);
    WaitForWorkload(device, workload, status);
    return workload;
}

float64 Percentile(Array<uint64>& inoutValues, float64 fraction) noexcept
{
    std::sort(inoutValues.begin(), inoutValues.end());
    const usize index = static_cast<usize>(fraction * static_cast<float64>(inoutValues.GetSize() - 1));
    return static_cast<float64>(inoutValues[index]);
}

void CheckHitsAgainstOracle(const voxel::VoxelGrid& grid,
                            const testing::VoxelBenchmarkCamera& camera,
                            const Array<PackedHit>& hits,
                            uint32 extent,
                            const char* labelOrNull)
{
    for (uint32 py = 0; py < extent; ++py)
    {
        for (uint32 px = 0; px < extent; ++px)
        {
            const math::Vector3d direction = testing::MakePrimaryRayDirection(camera, {px, py, extent, extent});
            voxel::VoxelRayHit expected;
            REQUIRE(voxel::RaycastVoxelCells(grid, {camera.OriginCell, direction, camera.MaxDistanceCell}, expected) ==
                    voxel::VoxelStatus::Success);
            const PackedHit actual = hits[static_cast<usize>(py) * extent + px];
            const bool isHit = (actual.ZF & HIT_BIT) != 0;
            CAPTURE(labelOrNull, px, py);
            REQUIRE(isHit == expected.IsHit);
            if (expected.IsHit == false)
            {
                continue;
            }
            const uint32 cellX = actual.XY & COORD_MASK;
            const uint32 cellY = (actual.XY >> COORD_SHIFT) & COORD_MASK;
            const uint32 cellZ = actual.ZF & COORD_MASK;
            const uint32 face = (actual.ZF >> COORD_SHIFT) & FACE_MASK;
            const float32 distance = std::bit_cast<float32>(actual.DistanceBits);
            CHECK(cellX == expected.CellX);
            CHECK(cellY == expected.CellY);
            CHECK(cellZ == expected.CellZ);
            CHECK(face == static_cast<uint32>(expected.EnteredFace));
            CHECK(actual.Material == expected.Material);
            CHECK(math::Abs(static_cast<float64>(distance) - expected.Distance) <= GPU_DISTANCE_TOLERANCE_CELLS);
        }
    }
}

void ExecuteWorkloadOnce(rhi::DeviceHandle device, rhi::SurfaceHandle surface, rhi::ComputeWorkload& inoutWorkload)
{
    rhi::OrderedGraph graph;
    REQUIRE(inoutWorkload.BuildGraph(graph) == Status::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
    ExecuteGraph(device, surface, graph);
}

void ReportTimingAndCounts(DeviceSession& inoutSession,
                           const char* fixtureLabelOrNull,
                           const char* modeLabelOrNull,
                           const char* rayKindOrNull,
                           rhi::ComputeWorkload& inoutTimingWorkload,
                           rhi::ComputeWorkload& inoutCountWorkload,
                           usize statsBufferIndex,
                           uint32 extent)
{
    for (usize warmup = 0; warmup < WARMUP_DISPATCHES; ++warmup)
    {
        ExecuteWorkloadOnce(inoutSession.Device, inoutSession.Surface, inoutTimingWorkload);
    }
    Array<uint64> passNanoseconds;
    REQUIRE(passNanoseconds.TryResize(TIMED_DISPATCHES) == true);
    bool hasPassTiming = true;
    for (usize sample = 0; sample < TIMED_DISPATCHES; ++sample)
    {
        const Status armStatus = rhi::ArmGpuPassTimings(inoutSession.Device);
        if (armStatus == Status::Unsupported)
        {
            hasPassTiming = false;
            break;
        }
        REQUIRE(armStatus == Status::Ready);
        ExecuteWorkloadOnce(inoutSession.Device, inoutSession.Surface, inoutTimingWorkload);
        rhi::GpuPassTimings passes;
        const uint64 start = time::NowTicks();
        do
        {
            REQUIRE(rhi::PollLifetime(inoutSession.Device) == Status::Ready);
            REQUIRE(rhi::GetGpuPassTimings(inoutSession.Device, passes) == Status::Ready);
            if (passes.State == rhi::GpuTimingState::Pending)
            {
                threading::YieldThread();
            }
        } while (passes.State == rhi::GpuTimingState::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS);
        REQUIRE(passes.State == rhi::GpuTimingState::Available);
        REQUIRE(passes.Count > 0);
        passNanoseconds[sample] = static_cast<uint64>(passes.Passes[0].Timing.DurationNanoseconds);
    }
    // Count visits in a separate pass with no timing perturbation.
    ExecuteWorkloadOnce(inoutSession.Device, inoutSession.Surface, inoutCountWorkload);
    const usize rayCount = static_cast<usize>(extent) * static_cast<usize>(extent);
    Array<VisitCount> counts;
    REQUIRE(counts.TryResize(rayCount) == true);
    rhi::BufferHandle statsBuffer;
    REQUIRE(inoutCountWorkload.GetBuffer(statsBufferIndex, statsBuffer) == Status::Ready);
    ReadBuffer(inoutSession.Device, statsBuffer, counts.GetData(), rayCount * sizeof(VisitCount));
    uint64 totalSteps = 0;
    uint64 totalDescents = 0;
    uint64 activeRays = 0;
    Array<uint64> stepDistribution;
    REQUIRE(stepDistribution.TryResize(rayCount) == true);
    usize activeIndex = 0;
    for (usize i = 0; i < rayCount; ++i)
    {
        if (counts[i].Steps > 0)
        {
            totalSteps += counts[i].Steps;
            totalDescents += counts[i].Descents;
            ++activeRays;
            stepDistribution[activeIndex++] = counts[i].Steps;
        }
    }
    std::sort(stepDistribution.GetData(), stepDistribution.GetData() + activeIndex);
    const float64 meanSteps = activeRays > 0 ? static_cast<float64>(totalSteps) / static_cast<float64>(activeRays) : 0;
    const float64 meanDescents =
        activeRays > 0 ? static_cast<float64>(totalDescents) / static_cast<float64>(activeRays) : 0;
    const float64 p95Steps =
        activeIndex > 0
            ? static_cast<float64>(
                  stepDistribution[static_cast<usize>(P95_FRACTION * static_cast<float64>(activeIndex - 1))])
            : 0;
    const float64 p50Ms =
        hasPassTiming == true ? Percentile(passNanoseconds, MEDIAN_FRACTION) / time::NANOSECONDS_PER_MILLISECOND : -1.0;
    const float64 p95Ms =
        hasPassTiming == true ? Percentile(passNanoseconds, P95_FRACTION) / time::NANOSECONDS_PER_MILLISECOND : -1.0;
    WARN("V3_BENCH fixture=" << fixtureLabelOrNull << " mode=" << modeLabelOrNull << " rays=" << rayKindOrNull
                             << " active=" << activeRays << " gpu_p50_ms=" << p50Ms << " gpu_p95_ms=" << p95Ms
                             << " mean_steps=" << meanSteps << " p95_steps=" << p95Steps
                             << " mean_descents=" << meanDescents);
}
} // namespace

TEST_CASE("GPU voxel empty-space bounds match V1 oracle when full, reset and partly rebuilt",
          "[voxel-query][voxel-bounds][gpu]")
{
    DeviceSession session;
    voxel::VoxelGrid grid;
    REQUIRE(testing::TryBuildSparseCourtyardGrid(grid) == true);
    Array<uint8> bytes;
    REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    ludus::graphics::renderer::VoxelAsset asset;
    REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
    const testing::VoxelBenchmarkCamera camera = testing::MakeBenchmarkCamera(true);
    const StaticArray<uint32, PARAMETER_VECTORS * 4> parameters =
        BuildParameters(asset.GetSize(), camera, PARITY_EXTENT);
    Array<PackedHit> dummyPrimary;
    REQUIRE(dummyPrimary.TryResize(1) == true);
    Array<PackedHit> hits;
    REQUIRE(hits.TryResize(static_cast<usize>(PARITY_EXTENT) * PARITY_EXTENT) == true);

    for (const bounds::VoxelBoundMode mode :
         {bounds::VoxelBoundMode::Bare, bounds::VoxelBoundMode::Chebyshev, bounds::VoxelBoundMode::Directional})
    {
        const ShaderSet shaders = MakeShaderSet(mode);
        for (uint32 cacheState = 0; cacheState < 3; ++cacheState)
        {
            if (mode == bounds::VoxelBoundMode::Bare && cacheState != 0)
            {
                continue;
            }
            bounds::VoxelBoundHierarchy hierarchy;
            REQUIRE(bounds::TryBuildVoxelBoundHierarchy(asset, mode, hierarchy) == true);
            if (cacheState == 1)
            {
                bounds::ResetVoxelBounds(hierarchy);
            }
            else if (cacheState == 2)
            {
                bounds::ResetVoxelBoundSubset(hierarchy,
                                              { .FirstNode = 0, .NodeCount = hierarchy.Nodes.GetSize(), .Stride = 2 });
            }
            const Array<uint32> paddedNodes = PadNodesToVec4(hierarchy.Nodes);
            usize hitIndex = 0;
            usize statsIndex = 0;
            rhi::ComputeWorkload workload = BuildWorkload(session.Device,
                                                          parameters,
                                                          paddedNodes,
                                                          dummyPrimary,
                                                          PARITY_EXTENT,
                                                          shaders.Primary,
                                                          "VoxelBoundsParity",
                                                          false,
                                                          false,
                                                          hitIndex,
                                                          statsIndex);
            rhi::OrderedGraph graph;
            REQUIRE(workload.BuildGraph(graph) == Status::Ready);
            rhi::GraphReport report;
            REQUIRE(rhi::CompileOrderedGraph(session.Device, graph, report) == Status::Ready);
            ExecuteGraph(session.Device, session.Surface, graph);
            rhi::BufferHandle hitBuffer;
            REQUIRE(workload.GetBuffer(hitIndex, hitBuffer) == Status::Ready);
            ReadBuffer(session.Device, hitBuffer, hits.GetData(), hits.GetSize() * sizeof(PackedHit));
            CheckHitsAgainstOracle(grid, camera, hits, PARITY_EXTENT, shaders.NameOrNull);
        }
    }
}

TEST_CASE("Measure GPU voxel empty-space bounds on Sparse courtyard and Dense lattice",
          "[.benchmark][voxel-bounds][gpu]")
{
    DeviceSession session;
    rhi::DeviceInfo deviceInfo;
    if (rhi::GetDeviceInfo(session.Device, deviceInfo) == rhi::DeviceStatus::Ready)
    {
        WARN("V3_ADAPTER name=" << deviceInfo.Adapter.Name.GetData()
                                << " kind=" << static_cast<uint32>(deviceInfo.Adapter.Kind));
    }

    for (const bool isSparse : {true, false})
    {
        const char* fixtureLabel = isSparse == true ? "SparseCourtyard" : "DenseLattice";
        voxel::VoxelGrid grid;
        REQUIRE((isSparse == true ? testing::TryBuildSparseCourtyardGrid(grid)
                                  : testing::TryBuildDenseLatticeGrid(grid)) == true);
        Array<uint8> bytes;
        REQUIRE(voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
        ludus::graphics::renderer::VoxelAsset asset;
        REQUIRE(asset.Load({bytes.GetData(), bytes.GetSize()}).IsSuccess() == true);
        const testing::VoxelBenchmarkCamera camera = testing::MakeBenchmarkCamera(isSparse);
        const StaticArray<uint32, PARAMETER_VECTORS * 4> parameters =
            BuildParameters(asset.GetSize(), camera, BENCH_EXTENT);
        Array<PackedHit> dummyPrimary;
        REQUIRE(dummyPrimary.TryResize(1) == true);
        Array<PackedHit> primaryHits;
        REQUIRE(primaryHits.TryResize(static_cast<usize>(BENCH_EXTENT) * BENCH_EXTENT) == true);

        for (const bounds::VoxelBoundMode mode :
             {bounds::VoxelBoundMode::Bare, bounds::VoxelBoundMode::Chebyshev, bounds::VoxelBoundMode::Directional})
        {
            const ShaderSet shaders = MakeShaderSet(mode);
            StaticArray<uint64, BUILD_TIMING_RUNS> buildNanoseconds{};
            bounds::VoxelBoundHierarchy hierarchy;
            bounds::VoxelBoundBuildStats buildStats{};
            for (usize run = 0; run < BUILD_TIMING_RUNS; ++run)
            {
                REQUIRE(bounds::TryBuildVoxelBoundHierarchy(asset, mode, hierarchy, &buildStats) == true);
                buildNanoseconds[run] = buildStats.BuildNanoseconds;
            }
            std::sort(buildNanoseconds.begin(), buildNanoseconds.end());
            const float64 buildMedianMs =
                static_cast<float64>(buildNanoseconds[BUILD_TIMING_RUNS / 2]) / time::NANOSECONDS_PER_MILLISECOND;
            const Array<uint32> paddedNodes = PadNodesToVec4(hierarchy.Nodes);
            const usize residentBytes = paddedNodes.GetSize() * sizeof(uint32);
            WARN("V3_BUILD fixture=" << fixtureLabel << " mode=" << shaders.NameOrNull
                                     << " build_median_ms=" << buildMedianMs << " nodes=" << buildStats.NodeCount
                                     << " resident_bytes=" << residentBytes << " side_table_bytes="
                                     << buildStats.SideTableBoundBytes << " cooked_luvox_bytes=" << bytes.GetSize()
                                     << " empty_chunks=" << buildStats.EmptyChunkCount << " empty_blocks="
                                     << buildStats.EmptyBlockCount << " empty_cells=" << buildStats.EmptyCellCount
                                     << " nonzero_bounds=" << buildStats.NonZeroBoundCount);

            usize primaryHitIndex = 0;
            usize primaryStatsIndex = 0;
            rhi::ComputeWorkload primaryTiming = BuildWorkload(session.Device,
                                                               parameters,
                                                               paddedNodes,
                                                               dummyPrimary,
                                                               BENCH_EXTENT,
                                                               shaders.Primary,
                                                               "VoxelPrimary",
                                                               false,
                                                               false,
                                                               primaryHitIndex,
                                                               primaryStatsIndex);
            rhi::ComputeWorkload primaryCount = BuildWorkload(session.Device,
                                                              parameters,
                                                              paddedNodes,
                                                              dummyPrimary,
                                                              BENCH_EXTENT,
                                                              shaders.PrimaryCount,
                                                              "VoxelPrimaryCount",
                                                              false,
                                                              true,
                                                              primaryHitIndex,
                                                              primaryStatsIndex);
            ReportTimingAndCounts(session,
                                  fixtureLabel,
                                  shaders.NameOrNull,
                                  "primary",
                                  primaryTiming,
                                  primaryCount,
                                  primaryStatsIndex,
                                  BENCH_EXTENT);
            rhi::BufferHandle primaryHitBuffer;
            REQUIRE(primaryTiming.GetBuffer(primaryHitIndex, primaryHitBuffer) == Status::Ready);
            ReadBuffer(session.Device,
                       primaryHitBuffer,
                       primaryHits.GetData(),
                       primaryHits.GetSize() * sizeof(PackedHit));

            usize secondaryHitIndex = 0;
            usize secondaryStatsIndex = 0;
            rhi::ComputeWorkload secondaryTiming = BuildWorkload(session.Device,
                                                                 parameters,
                                                                 paddedNodes,
                                                                 primaryHits,
                                                                 BENCH_EXTENT,
                                                                 shaders.Secondary,
                                                                 "VoxelSecondary",
                                                                 true,
                                                                 false,
                                                                 secondaryHitIndex,
                                                                 secondaryStatsIndex);
            rhi::ComputeWorkload secondaryCount = BuildWorkload(session.Device,
                                                                parameters,
                                                                paddedNodes,
                                                                primaryHits,
                                                                BENCH_EXTENT,
                                                                shaders.SecondaryCount,
                                                                "VoxelSecondaryCount",
                                                                true,
                                                                true,
                                                                secondaryHitIndex,
                                                                secondaryStatsIndex);
            ReportTimingAndCounts(session,
                                  fixtureLabel,
                                  shaders.NameOrNull,
                                  "secondary",
                                  secondaryTiming,
                                  secondaryCount,
                                  secondaryStatsIndex,
                                  BENCH_EXTENT);
        }
    }
}
