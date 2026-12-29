#include "renderer_flat.h"
#include "renderer_reference_reduce.h"
#include "renderer_reference_strand.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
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

template <usize PixelCount>
void CaptureAndRejectReplacement(CaptureFixture& inoutFixture,
                                 const rr::ReferenceCaptureDescription& description,
                                 rhi::SurfaceHandle surface,
                                 StaticArray<rr::ReferencePixel, PixelCount>& outPixels,
                                 uint32 tilesPerBand = 1)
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
    CHECK(info.MinimumSamples == description.TargetSamples);
    if (info.Traversal == rr::ReferenceTraversal::GpuCompute)
    {
        CHECK(info.GpuTransportDispatches ==
              uint64{description.TargetSamples} * info.GpuBandCount * tilesPerBand * (description.MaxDepth + 1));
    }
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
    CHECK(preserved.MinimumSamples == description.TargetSamples);
    StaticArray<rr::ReferencePixel, PixelCount> retained;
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
    // Cross both row and tile boundaries, leaving a partially occupied final group.
    constexpr uint32 WIDE = 129;
    constexpr uint32 ROWS = 2;
    constexpr usize WIDE_PIXELS = usize{WIDE} * ROWS;
    constexpr uint32 TILES = 3;
    StaticArray<rr::ReferenceProbeRay, WIDE_PIXELS> wideRays;
    for (usize i = 0; i < WIDE_PIXELS; ++i)
    {
        wideRays[i] = PROBES[i % PIXELS];
        if (i % 2 == 0)
        {
            wideRays[i].DirectionWorld = {0, 0, -1};
        }
    }
    const rr::ReferenceStrandCaptureDescription wideMaterial{ .Spans = {spans.GetData(), 1}, .Absorption = {} };
    rr::ReferenceCaptureDescription wide = description;
    wide.StrandsOrNull = &wideMaterial;
    wide.Width = WIDE;
    wide.Height = ROWS;
    wide.TargetSamples = 2;
    wide.ProbeRays = {wideRays.GetData(), WIDE_PIXELS};
    StaticArray<rr::ReferencePixel, WIDE_PIXELS> widePixels;
    CaptureAndRejectReplacement(gpu, wide, surface, widePixels, TILES);
    for (usize i = 0; i < WIDE_PIXELS; ++i)
    {
        CHECK(widePixels[i].Samples == wide.TargetSamples);
        CHECK(widePixels[i].Emission == (i % 2 == 0 ? wide.Environment : math::Vector3{}));
    }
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
                if (count == STRANDS && absorption == LIGHT && seed == 7)
                {
                    // Change only identity. Revisiting different spans of a single physical fiber must
                    // move every escaped path out of the multi-ID channel without changing the integral.
                    StaticArray<rr::ReferenceStrandSpan, STRANDS> sameFiber = spans;
                    for (rr::ReferenceStrandSpan& span : sameFiber)
                    {
                        span.Strand = 0;
                    }
                    rr::ReferenceStrandCaptureDescription grouped = material;
                    grouped.Spans = {sameFiber.GetData(), count};
                    grouped.ShouldGroupByStrand = true;
                    rr::ReferenceCaptureDescription study = description;
                    study.StrandsOrNull = &grouped;
                    for (CaptureFixture* fixture : {&cpu, &gpu})
                    {
                        Pixels single;
                        CaptureAndRejectReplacement(*fixture, study, surface, single);
                        for (usize pixel = 0; pixel < PIXELS; ++pixel)
                        {
                            CHECK(single[pixel].Indirect == math::Vector3{});
                            CHECK(math::Length(single[pixel].Radiance - scalar[pixel].Radiance) <= LINEAR_TOLERANCE);
                            CHECK(single[pixel].Direct == single[pixel].Radiance);
                        }
                    }
                }
            }
        }
    }
}

// Issue #2939. The strand kernel advances its depth and tile words between dispatches, so a lens must reach every
// segment and tile unchanged. The strands are dark enough that the sharp and defocused images differ.
TEST_CASE("Thin-lens camera rays reach strands alike on CPU and GPU",
          "[renderer][gpu][reference-compute][strand-capture][thin-lens]")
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
    // Three dispatch tiles, with the last group partially occupied.
    constexpr uint32 WIDE = 43;
    constexpr uint32 ROWS = 6;
    constexpr uint32 TILES = 3;
    constexpr usize IMAGE_PIXELS = usize{WIDE} * ROWS;
    using Image = StaticArray<rr::ReferencePixel, IMAGE_PIXELS>;
    constexpr float32 STRAND_DEPTH_WORLD = 2;
    const rr::ReferenceStrandSpan span
    {
        .CurveWorld = {{{-0.75F, 0, -STRAND_DEPTH_WORLD},
                        {-0.25F, 0.04F, -STRAND_DEPTH_WORLD},
                        {0.25F, -0.04F, -STRAND_DEPTH_WORLD},
                        {0.75F, 0, -STRAND_DEPTH_WORLD}}},
        .StartRadiusWorld = 0.1F,
        .EndRadiusWorld = 0.1F,
        .Strand = 0,
        .Caps = rr::REFERENCE_STRAND_START_CAP | rr::REFERENCE_STRAND_END_CAP,
    };
    const rr::ReferenceStrandCaptureDescription material
    {
        .Spans = {&span, 1},
        .Absorption = {0.9F, 1.3F, 1.8F},
    };
    rr::ReferenceCaptureDescription description;
    description.CameraPosition = {};
    REQUIRE(math::TryPerspectiveReverseZ(0.5F, 1, 0.1F, 20, description.WorldToClip) == math::MathStatus::Success);
    description.ReverseZ = true;
    description.Width = WIDE;
    description.Height = ROWS;
    description.MaxDepth = MAX_DEPTH;
    description.RouletteDepth = MAX_DEPTH;
    description.TargetSamples = SAMPLE_COUNT;
    description.SecondaryDistance = 8;
    description.Environment = {1, 0.75F, 0.5F};
    description.Seed = 2939;
    description.StrandsOrNull = &material;
    const auto captureBoth = [&](const rr::ReferenceThinLens& lens, Image& outScalar) {
        description.Lens = lens;
        Image compute;
        CaptureAndRejectReplacement(cpu, description, surface, outScalar);
        CaptureAndRejectReplacement(gpu, description, surface, compute, TILES);
        for (usize pixel = 0; pixel < IMAGE_PIXELS; ++pixel)
        {
            CAPTURE(pixel, outScalar[pixel].Radiance.X, compute[pixel].Radiance.X);
            CHECK(math::Length(outScalar[pixel].Radiance - compute[pixel].Radiance) <= LINEAR_TOLERANCE);
        }
    };
    Image sharp;
    Image focused;
    Image defocused;
    captureBoth({}, sharp);
    captureBoth(
        {
            .ApertureDiameterWorld = 0.4F,
            .IsFocusedAtInfinity = false,
            .FocusDistanceWorld = STRAND_DEPTH_WORLD,
        },
        focused);
    captureBoth(
        {
            .ApertureDiameterWorld = 0.4F,
            .IsFocusedAtInfinity = false,
            .FocusDistanceWorld = 0.5F,
            .BladeCount = 6,
        },
        defocused);
    const auto computeDifference = [&](const Image& image) {
        float32 difference = 0;
        for (usize pixel = 0; pixel < IMAGE_PIXELS; ++pixel)
        {
            difference += math::Length(image[pixel].Radiance - sharp[pixel].Radiance);
        }
        return difference / static_cast<float32>(IMAGE_PIXELS);
    };
    const float32 focusedDifference = computeDifference(focused);
    const float32 defocusedDifference = computeDifference(defocused);
    CAPTURE(focusedDifference, defocusedDifference);
    // Focusing on the strand keeps it nearly sharp; focusing far in front of it does not.
    CHECK(defocusedDifference > 2 * focusedDifference);
}
