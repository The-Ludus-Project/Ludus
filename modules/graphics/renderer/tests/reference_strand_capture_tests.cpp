#include "renderer_flat.h"
#include "renderer_reference_reduce.h"
#include "renderer_reference_strand.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr usize PIXELS = 4;
constexpr usize STRANDS = 6;
constexpr usize REFERENCE_BUDGET = usize{32} << 20;
constexpr uint32 SAMPLE_COUNT = 64;
constexpr uint32 MAX_DEPTH = 6;
constexpr float32 LINEAR_TOLERANCE = 0.008F;
using Pixels = StaticArray<rr::ReferencePixel, PIXELS>;

struct CaptureFixture final
{
    rr::Renderer Renderer;
    rr::Snapshot Snapshot;
};

void PrepareCapture(rhi::DeviceHandle device, rr::ReferenceTraversal traversal, CaptureFixture& inoutFixture)
{
    REQUIRE(inoutFixture.Renderer.Initialize(device,
                                             shaders::renderer_flat::Vertex(),
                                             shaders::renderer_flat::Fragment()) == Status::Ready);
    const rr::ReferenceRenderingOptions options
    {
        .Traversal = traversal,
        .CpuByteBudget = REFERENCE_BUDGET,
        .TilePixels = PIXELS,
        .GpuByteBudget = REFERENCE_BUDGET,
        .HasStrandTrace = traversal == rr::ReferenceTraversal::GpuCompute,
    };
    if (traversal == rr::ReferenceTraversal::GpuCompute)
    {
        REQUIRE(inoutFixture.Renderer.EnableReferenceRendering(shaders::renderer_reference_strand::Compute(),
                                                               shaders::renderer_reference_reduce::Compute(),
                                                               options) == Status::Ready);
    }
    else
    {
        REQUIRE(inoutFixture.Renderer.EnableReferenceRendering({}, options) == Status::Ready);
    }
    REQUIRE(inoutFixture.Renderer.CreateSnapshot(nullptr, 0, inoutFixture.Snapshot) == Status::Ready);
}

void CaptureAndRejectReplacement(CaptureFixture& inoutFixture,
                                 const rr::ReferenceCaptureDescription& description,
                                 rhi::SurfaceHandle surface,
                                 Pixels& outPixels)
{
    rr::ReferenceCapture capture;
    const Status begun = inoutFixture.Renderer.BeginReferenceCapture(inoutFixture.Snapshot, description, capture);
    CAPTURE(static_cast<uint32>(begun));
    REQUIRE((begun == Status::Ready || begun == Status::Pending));
    Status status = Status::Pending;
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        status = inoutFixture.Renderer.AdvanceReferenceCapture(capture, surface);
        threading::SleepFor(time::Milliseconds(1));
    }
    rr::ReferenceCaptureInfo info;
    REQUIRE(inoutFixture.Renderer.GetReferenceCaptureInfo(capture, info) == Status::Ready);
    CAPTURE(info.Failure, info.FailurePixel, info.FailureDepth, info.FailureSample, info.MinimumSamples);
    REQUIRE(status == Status::Ready);
    CHECK(info.MinimumSamples == SAMPLE_COUNT);
    REQUIRE(inoutFixture.Renderer.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) ==
            Status::Ready);
    rr::ReferenceStrandCaptureDescription oversized = *description.StrandsOrNull;
    oversized.GeometryByteBudget = 1;
    rr::ReferenceCaptureDescription replacement = description;
    replacement.StrandsOrNull = &oversized;
    CHECK(inoutFixture.Renderer.UpdateReferenceCapture(capture, inoutFixture.Snapshot, replacement) ==
          Status::CapacityExceeded);
    replacement = description;
    replacement.RouletteDepth = 1;
    CHECK(inoutFixture.Renderer.UpdateReferenceCapture(capture, inoutFixture.Snapshot, replacement) ==
          Status::Unsupported);
    rr::ReferenceCaptureInfo preserved;
    REQUIRE(inoutFixture.Renderer.GetReferenceCaptureInfo(capture, preserved) == Status::Ready);
    CHECK(preserved.Revision == info.Revision);
    CHECK(preserved.SceneFingerprintLow == info.SceneFingerprintLow);
    CHECK(preserved.MinimumSamples == SAMPLE_COUNT);
    Pixels retained;
    REQUIRE(inoutFixture.Renderer.CopyReferencePixels(capture, retained.GetData(), retained.GetSize()) ==
            Status::Ready);
    for (usize i = 0; i < retained.GetSize(); ++i)
    {
        CHECK(retained[i].Radiance == outPixels[i].Radiance);
    }
    REQUIRE(inoutFixture.Renderer.Release(capture) == Status::Ready);
}
[[nodiscard]] math::Vector3 RotateFixtureWorld(math::Vector3 valueWorld) noexcept
{
    return {valueWorld.Z, -valueWorld.Y, valueWorld.X};
}

void CheckRotatedCapture(CaptureFixture& inoutFixture,
                         const rr::ReferenceCaptureDescription& description,
                         rhi::SurfaceHandle surface,
                         const Pixels& baseline)
{
    rr::ReferenceStrandSpan span = description.StrandsOrNull->Spans[0];
    for (math::Vector3& controlWorld : span.CurveWorld.Control)
    {
        controlWorld = RotateFixtureWorld(controlWorld);
    }
    rr::ReferenceStrandCaptureDescription material = *description.StrandsOrNull;
    material.Spans = {&span, 1};
    rr::ReferenceCaptureDescription rotated = description;
    StaticArray<rr::ReferenceProbeRay, PIXELS> probes;
    for (usize i = 0; i < probes.GetSize(); ++i)
    {
        const rr::ReferenceProbeRay& ray = description.ProbeRays[i];
        probes[i] = {RotateFixtureWorld(ray.OriginWorld), RotateFixtureWorld(ray.DirectionWorld)};
    }
    rotated.ProbeRays = {probes.GetData(), probes.GetSize()};
    rotated.StrandsOrNull = &material;
    Pixels pixels;
    CaptureAndRejectReplacement(inoutFixture, rotated, surface, pixels);
    for (usize i = 0; i < PIXELS; ++i)
    {
        CHECK(math::Length(pixels[i].Radiance - baseline[i].Radiance) <= LINEAR_TOLERANCE);
    }
}
} // namespace

TEST_CASE("Compact curved strands render through CPU and GPU reference capture",
          "[renderer][gpu][reference-compute][strand-capture]")
{
    rhi::Shutdown();
    struct ShutdownDevice final
    {
        ~ShutdownDevice()
        {
            rhi::Shutdown();
        }
    } shutdownDevice;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, deviceDescription, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No native compute adapter for strand capture.");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    CaptureFixture cpu;
    CaptureFixture gpu;
    PrepareCapture(device, rr::ReferenceTraversal::CpuOracle, cpu);
    PrepareCapture(device, rr::ReferenceTraversal::GpuCompute, gpu);
    constexpr float32 RADIUS = 0.1F;
    constexpr StaticArray<math::Vector3, STRANDS> CENTERS{{
        {0, 0, 2},
        {0, 0.17F, 2.26F},
        {0, -0.17F, 2.26F},
        {0, 0, 2.52F},
        {0, 0.3F, 2.52F},
        {0, -0.3F, 2.52F},
    }};
    StaticArray<rr::ReferenceStrandSpan, STRANDS> spans;
    for (usize i = 0; i < STRANDS; ++i)
    {
        const math::Vector3 centerWorld = CENTERS[i];
        spans[i] =
        {
            .CurveWorld = {{centerWorld + math::Vector3{-0.75F, 0, 0},
                            centerWorld + math::Vector3{-0.25F, 0.04F, 0},
                            centerWorld + math::Vector3{0.25F, -0.04F, 0.05F},
                            centerWorld + math::Vector3{0.75F, 0, 0.05F}}},
            .StartRadiusWorld = RADIUS,
            .EndRadiusWorld = RADIUS,
            .Strand = static_cast<uint32>(i),
            .Caps = rr::REFERENCE_STRAND_START_CAP | rr::REFERENCE_STRAND_END_CAP,
        };
    }
    constexpr StaticArray<rr::ReferenceProbeRay, PIXELS> PROBES{{
        {{0, -0.0675F, 0}, {0, 0, 1}},
        {{0, -0.0225F, 0}, {0, 0, 1}},
        {{0, 0.0225F, 0}, {0, 0, 1}},
        {{0, 0.0675F, 0}, {0, 0, 1}},
    }};
    rr::ReferenceCaptureDescription description;
    description.OrthographicCamera = true;
    description.Width = PIXELS;
    description.Height = 1;
    description.MaxDepth = MAX_DEPTH;
    description.RouletteDepth = MAX_DEPTH;
    description.TargetSamples = SAMPLE_COUNT;
    description.SecondaryDistance = 8;
    description.Environment = {1, 0.75F, 0.5F};
    description.ProbeRays = {PROBES.GetData(), PROBES.GetSize()};
    constexpr math::Vector3 DARK{0.9F, 1.3F, 1.8F};
    constexpr math::Vector3 LIGHT{0.04F, 0.07F, 0.11F};
    for (const usize count : {usize{1}, STRANDS})
    {
        for (const math::Vector3 absorption : {DARK, LIGHT})
        {
            const rr::ReferenceStrandCaptureDescription material
            {
                .Spans = {spans.GetData(), count},
                .Absorption = absorption,
            };
            description.StrandsOrNull = &material;
            for (const uint64 seed : {uint64{7}, uint64{31}})
            {
                description.Seed = seed;
                CAPTURE(count, seed, absorption.X);
                Pixels scalar;
                Pixels compute;
                CaptureAndRejectReplacement(cpu, description, surface, scalar);
                CaptureAndRejectReplacement(gpu, description, surface, compute);
                if (count == 1 && absorption == DARK && seed == 7)
                {
                    CheckRotatedCapture(cpu, description, surface, scalar);
                    CheckRotatedCapture(gpu, description, surface, compute);
                }
                float32 indirectRed = 0;
                for (usize pixel = 0; pixel < PIXELS; ++pixel)
                {
                    indirectRed += scalar[pixel].Indirect.X;
                    CAPTURE(pixel, scalar[pixel].Radiance.X, compute[pixel].Radiance.X);
                    CHECK(scalar[pixel].Radiance.X > 0);
                    CHECK(math::Length(scalar[pixel].Radiance - compute[pixel].Radiance) <= LINEAR_TOLERANCE);
                    CHECK(math::Length(scalar[pixel].Direct - compute[pixel].Direct) <= LINEAR_TOLERANCE);
                    CHECK(math::Length(scalar[pixel].Indirect - compute[pixel].Indirect) <= LINEAR_TOLERANCE);
                }
                if (count > 1)
                {
                    CHECK(indirectRed > 0);
                }
            }
        }
    }
}
