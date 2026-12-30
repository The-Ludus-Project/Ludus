#include "l6_scene.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/base/window.h>

#include <catch2/catch_test_macros.hpp>
#include <emscripten.h>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
using Traversal = renderer::ReferenceTraversal;
constexpr uint32 EXTENT = 8;
constexpr uint32 SAMPLE_COUNT = 16;
constexpr usize BUDGET_BYTES = usize{64} * 1024 * 1024;
constexpr uint64 TIMEOUT_TICKS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr float32 SCENE_OFFSET_METERS = -0.7F;

struct Session final
{
    renderer::Renderer Renderer;
    renderer::Snapshot Snapshot;
};

// WebGPU delivers completions only after JSPI yields to the browser.
template <typename Poll>
void AwaitReady(Status status, const Poll& poll)
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_TICKS)
    {
        emscripten_sleep(1);
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

Status Prepare(rhi::DeviceHandle device, Traversal traversal, Session& outSession)
{
    renderer::Renderer& engine = outSession.Renderer;
    AwaitReady(engine.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()),
               [&] { return engine.Poll(); });
    renderer::ReferenceRenderingOptions options{traversal, BUDGET_BYTES, 0, EXTENT * EXTENT, BUDGET_BYTES};
    if (traversal == Traversal::GpuCompute)
    {
        const Status enabled = engine.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                               shaders::renderer_reference_reduce::Compute(),
                                                               options);
        if (enabled == Status::Unsupported)
        {
            // Rejection must leave the renderer disabled and able to accept an explicit caller choice.
            options.Traversal = Traversal::CpuOracle;
            REQUIRE(engine.EnableReferenceRendering({}, options) == Status::Ready);
            return enabled;
        }
        REQUIRE(enabled == Status::Ready);
    }
    else
    {
        REQUIRE(engine.EnableReferenceRendering({}, options) == Status::Ready);
    }
    AwaitReady(engine.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()),
               [&] { return engine.PollViews(); });
    AwaitReady(engine.InitializeLighting(shaders::renderer_output::Vertex(),
                                         shaders::renderer_output::Fragment(),
                                         shaders::renderer_shadow::Fragment()),
               [&] { return engine.PollLighting(); });
    renderer::MaterialProgram program;
    AwaitReady(engine.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                        shaders::renderer_lit::Fragment(),
                                        shaders::renderer_lit_shadow::Fragment(),
                                        program),
               [&] { return engine.GetStatus(program); });
    return ludus::qa::BuildL6Snapshot(engine, program, outSession.Snapshot, SCENE_OFFSET_METERS, true);
}

void Capture(Session& inoutSession,
             rhi::SurfaceHandle surface,
             Traversal traversal,
             const renderer::ReferenceCaptureDescription& description,
             Array<renderer::ReferencePixel>& outPixels,
             renderer::ReferenceCaptureInfo& outInfo)
{
    renderer::Renderer& engine = inoutSession.Renderer;
    renderer::ReferenceCapture capture;
    Status status = engine.BeginReferenceCapture(inoutSession.Snapshot, description, capture);
    REQUIRE((status == Status::Pending || status == Status::Ready));
    const uint64 start = time::NowTicks();
    do
    {
        if (traversal == Traversal::GpuCompute)
        {
            emscripten_sleep(1);
        }
        status = engine.AdvanceReferenceCapture(capture, surface);
    } while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_TICKS);
    REQUIRE(status == Status::Ready);
    REQUIRE(engine.GetReferenceCaptureInfo(capture, outInfo) == Status::Ready);
    REQUIRE(outInfo.Traversal == traversal);
    REQUIRE(outInfo.Complete == true);
    REQUIRE(outInfo.InvalidContributions == 0);
    REQUIRE(outInfo.MinimumSamples == SAMPLE_COUNT);
    REQUIRE(outInfo.MaximumSamples == SAMPLE_COUNT);
    REQUIRE(outPixels.TryResize(EXTENT * EXTENT) == true);
    REQUIRE(engine.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) == Status::Ready);
    REQUIRE(engine.Release(capture) == Status::Ready);
}

void Compare(Session& inoutCpu, Session& inoutGpu, rhi::SurfaceHandle surface, uint64 seed, uint32 depth)
{
    renderer::ReferenceCaptureDescription description;
    description.Width = EXTENT;
    description.Height = EXTENT;
    description.TargetSamples = SAMPLE_COUNT;
    description.Seed = seed;
    description.MaxDepth = depth;
    description.Environment = {0.5F, 0.5F, 0.5F};
    description.OrthographicCamera = true;
    constexpr usize TRANSLATION_COLUMN = 3;
    // Pan up to include the emitter as well as its contribution on the diffuse wall.
    constexpr float32 CAMERA_HEIGHT_METERS = 0.75F;
    description.WorldToClip.Columns[TRANSLATION_COLUMN].Y = -CAMERA_HEIGHT_METERS;
    description.CameraPosition.Y += CAMERA_HEIGHT_METERS;
    description.WorldToClip.Columns[TRANSLATION_COLUMN].Z = -SCENE_OFFSET_METERS;
    description.CameraPosition.Z += SCENE_OFFSET_METERS;
    Array<renderer::ReferencePixel> cpu;
    Array<renderer::ReferencePixel> gpu;
    renderer::ReferenceCaptureInfo cpuInfo;
    renderer::ReferenceCaptureInfo gpuInfo;
    Capture(inoutCpu, surface, Traversal::CpuOracle, description, cpu, cpuInfo);
    Capture(inoutGpu, surface, Traversal::GpuCompute, description, gpu, gpuInfo);
    REQUIRE(cpuInfo.SceneFingerprintLow == gpuInfo.SceneFingerprintLow);
    REQUIRE(cpuInfo.SceneFingerprintHigh == gpuInfo.SceneFingerprintHigh);
    // Match the ordinary geometric bounds in reference_compute_tests.cpp.
    constexpr float32 PIXEL_TOLERANCE = 2e-3F;
    constexpr float32 RMSE_TOLERANCE = 2e-4F;
    float32 squaredDistance = 0;
    bool hasEmission = false;
    bool hasDirect = false;
    bool hasIndirect = false;
    for (usize i = 0; i < cpu.GetSize(); ++i)
    {
        REQUIRE(cpu[i].Samples == SAMPLE_COUNT);
        REQUIRE(gpu[i].Samples == SAMPLE_COUNT);
        const float32 distance = math::Distance(cpu[i].Radiance, gpu[i].Radiance);
        CHECK(distance <= PIXEL_TOLERANCE);
        CHECK(math::Distance(cpu[i].Emission, gpu[i].Emission) <= PIXEL_TOLERANCE);
        CHECK(math::Distance(cpu[i].Direct, gpu[i].Direct) <= PIXEL_TOLERANCE);
        CHECK(math::Distance(cpu[i].Indirect, gpu[i].Indirect) <= PIXEL_TOLERANCE);
        squaredDistance += distance * distance;
        hasEmission |= cpu[i].Emission.X > 0;
        hasDirect |= cpu[i].Direct.X > 0;
        hasIndirect |= cpu[i].Indirect.X > 0;
    }
    CHECK(math::Sqrt(squaredDistance / static_cast<float32>(cpu.GetSize())) <= RMSE_TOLERANCE);
    CHECK(hasEmission == true);
    CHECK(hasDirect == true);
    if (depth > 1)
    {
        CHECK(hasIndirect == true);
    }
    WARN("RT1 pair seed=" << seed << " depth=" << depth << " samples=" << SAMPLE_COUNT);
}
} // namespace

TEST_CASE("WebGPU RT1 geometric raw AOVs match the Wasm CPU oracle", "[reference-compute]")
{
    ludus::platform::WindowManager manager;
    core::UniquePtr<ludus::platform::Window> window;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.CanvasSelector = "#canvas";
    settings.Width = EXTENT;
    settings.Height = EXTENT;
    settings.CaptureBrowserInput = false;
    REQUIRE(manager.Initialize({}) == true);
    REQUIRE(manager.CreateWindow(settings, window) == true);
    rhi::DeviceDescription description;
    description.Selection = rhi::BackendSelection::WebGPU;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceStatus status = rhi::CreateDevice({}, window->GetNativeWindowInfo(), description, device, surface);
    const uint64 start = time::NowTicks();
    while (status == rhi::DeviceStatus::Pending && time::NowTicks() - start < TIMEOUT_TICKS)
    {
        emscripten_sleep(1);
        rhi::DeviceInfo information;
        status = rhi::GetDeviceInfo(device, information);
    }
    REQUIRE(status == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = EXTENT, .Height = EXTENT }) == rhi::DeviceStatus::Ready);
    {
        Session gpu;
        const Status enabled = Prepare(device, Traversal::GpuCompute, gpu);
        if (enabled == Status::Unsupported)
        {
            WARN("RT1 Unsupported before pipeline creation");
        }
        else
        {
            REQUIRE(enabled == Status::Ready);
            Session cpu;
            REQUIRE(Prepare(device, Traversal::CpuOracle, cpu) == Status::Ready);
            constexpr uint64 SINGLE_BOUNCE_SEED = 123;
            constexpr uint64 MULTIPLE_BOUNCE_SEED = 871;
            constexpr uint32 MULTIPLE_BOUNCE_DEPTH = 4;
            Compare(cpu, gpu, surface, SINGLE_BOUNCE_SEED, 1);
            Compare(cpu, gpu, surface, MULTIPLE_BOUNCE_SEED, MULTIPLE_BOUNCE_DEPTH);
        }
    }
    rhi::Shutdown();
}
