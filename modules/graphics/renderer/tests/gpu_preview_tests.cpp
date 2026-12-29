#include "baseline_renderer_flat.h"
#include "baseline_renderer_gpu_preview_image.h"
#include "baseline_renderer_output.h"
#include "baseline_renderer_shadow.h"
#include "l6_scene.h"
#include "recipe_ab_timing.h"
#include "renderer_authored.h"
#include "renderer_authored_shadow.h"
#include "renderer_clustered_surface.h"
#include "renderer_clustered_surface_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_gpu_preview.h"
#include "renderer_gpu_preview_image.h"
#include "renderer_gpu_preview_software.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_overlay.h"
#include "renderer_shadow.h"
#include "renderer_surface.h"
#include "renderer_surface_shadow.h"
#include "thin_emitter_scene.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using S = rhi::RasterStatus;
/// The renderer-owned budget for one asynchronous wait, which can include cold shader preparation.
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
/// Call poll, yielding between calls, until its status leaves Pending or this wait's own budget ends.
template <typename Poll>
S WaitWhilePending(S status, const Poll& poll)
{
    const uint64 startedTicks = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - startedTicks < COLD_TIMEOUT_NANOSECONDS)
    {
        threading::YieldThread();
        status = poll();
    }
    return status;
}
S BeginPreview(rr::Renderer& inoutRenderer,
               rr::Snapshot snapshot,
               const rr::ReferenceCaptureDescription& description,
               rr::GpuPreview& outPreview)
{
    const S status = inoutRenderer.BeginGpuPreview(snapshot, description, outPreview);
    return WaitWhilePending(status, [&inoutRenderer, &outPreview]() {
        rr::GpuPreviewInfo information;
        return inoutRenderer.GetGpuPreviewInfo(outPreview, information);
    });
}
void WaitPreview(rr::Renderer& renderer, rr::GpuPreview preview, uint32 samples)
{
    rr::GpuPreviewInfo info;
    const S status = WaitWhilePending(S::Pending, [&renderer, &info, preview, samples]() {
        const S polled = renderer.GetGpuPreviewInfo(preview, info);
        REQUIRE((polled == S::Ready || polled == S::Pending));
        return info.CompletedSamples < samples ? S::Pending : S::Ready;
    });
    REQUIRE(status == S::Ready);
    REQUIRE(info.CompletedSamples == samples);
}
void ReadImage(rhi::DeviceHandle device, rr::GpuPreviewImage image, uint8* output, usize size)
{
    // Acceptance only: production preview never calls either readback service.
    rhi::ReadbackTicket ticket;
    S status = rhi::RequestTextureReadback(device,
                                           image.Texture,
                                           {0, 0, 0, image.Width, image.Height},
                                           usize(image.Width) * 4,
                                           ticket);
    status = WaitWhilePending(status, [device, ticket]() { return rhi::GetStatus(device, ticket); });
    REQUIRE(status == S::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, output, size) == S::Ready);
    REQUIRE(rhi::Release(device, ticket) == S::Ready);
}
uint8 Display(float32 value)
{
    value /= 1 + value;
    const float32 encoded = value <= .0031308F ? value * 12.92F : 1.055F * std::pow(value, 1.0F / 2.4F) - .055F;
    return static_cast<uint8>(std::lround(encoded * 255));
}
} // namespace
TEST_CASE("GPU preview transports emissive RGB on GPU and preserves leased output", "[renderer][gpu][gpu-preview]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    rhi::RayCapabilities rayCapabilities;
    if (rhi::GetRayCapabilities(device, rayCapabilities) == S::Unsupported)
    {
        CHECK(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                        shaders::renderer_gpu_preview_image::Vertex(),
                                        shaders::renderer_gpu_preview_image::Fragment(),
                                        {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Unsupported);
        CHECK(renderer.PollGpuPreview() == S::NotReady);
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing unavailable; raster remains "
             "independently testable");
    }
    // Malformed shape reflection must reject before retaining GPU resources.
    for (usize axis = 0; axis < 2; ++axis)
    {
        rhi::RasterShaderDescription malformed = shaders::renderer_gpu_preview::Compute();
        malformed.WorkgroupSize[axis] = 0;
        CHECK(renderer.EnableGpuPreview(malformed,
                                        shaders::renderer_gpu_preview_image::Vertex(),
                                        shaders::renderer_gpu_preview_image::Fragment(),
                                        {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) ==
              S::InvalidDescription);
        CHECK(renderer.PollGpuPreview() == S::NotReady);
    }
    rhi::RasterShaderDescription nonplanar = shaders::renderer_gpu_preview::Compute();
    nonplanar.WorkgroupSize[2] = 2;
    CHECK(renderer.EnableGpuPreview(nonplanar,
                                    shaders::renderer_gpu_preview_image::Vertex(),
                                    shaders::renderer_gpu_preview_image::Fragment(),
                                    {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::InvalidDescription);
    CHECK(renderer.PollGpuPreview() == S::NotReady);
    rhi::ComputeCapabilities computeCapabilities;
    REQUIRE(rhi::GetComputeCapabilities(device, computeCapabilities) == S::Ready);
    rhi::RasterShaderDescription oversized = shaders::renderer_gpu_preview::Compute();
    oversized.WorkgroupSize[0] = computeCapabilities.MaxWorkgroupSize[0] + 1;
    CHECK(renderer.EnableGpuPreview(oversized,
                                    shaders::renderer_gpu_preview_image::Vertex(),
                                    shaders::renderer_gpu_preview_image::Fragment(),
                                    {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Unsupported);
    CHECK(renderer.PollGpuPreview() == S::NotReady);
    rhi::RasterShaderDescription oldKernel = shaders::renderer_gpu_preview::Compute();
    constexpr usize COMPUTE_BINDING_COUNT = 6;
    rhi::RasterBinding oldBindings[COMPUTE_BINDING_COUNT];
    for (usize index = 0; index < COMPUTE_BINDING_COUNT; ++index)
    {
        oldBindings[index] = oldKernel.Bindings[index];
    }
    oldBindings[0].MinSize = 208;
    oldKernel.Bindings = oldBindings;
    CHECK(renderer.EnableGpuPreview(oldKernel,
                                    shaders::renderer_gpu_preview_image::Vertex(),
                                    shaders::renderer_gpu_preview_image::Fragment(),
                                    {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::InvalidDescription);
    REQUIRE(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                      shaders::renderer_gpu_preview_image::Vertex(),
                                      shaders::renderer_gpu_preview_image::Fragment(),
                                      {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Ready);
    CHECK(renderer.DisableReferenceRendering() == S::InvalidState);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::MaterialProgram program;
    S status = renderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                          shaders::renderer_lit::Fragment(),
                                          shaders::renderer_lit_shadow::Fragment(),
                                          program);
    const uint64 setupStart = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - setupStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(program);
    }
    REQUIRE(status == S::Ready);
    rr::Snapshot snapshot;
    REQUIRE(ludus::qa::BuildL6Snapshot(renderer, program, snapshot, -.7F) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = .7F;
    capture.CameraPosition.Z -= .7F;
    capture.Width = capture.Height = 2;
    capture.TargetSamples = 128;
    capture.MaxDepth = 4;
    capture.Seed = 871;
    // Authored constant environment is permitted; the renderer invents no lights.
    capture.Environment = {.3F, .4F, .5F};
    rr::DirectLight authoredLight;
    authoredLight.SourceId = 41;
    authoredLight.Direction = {0, 0, 1};
    authoredLight.Intensity = .2F;
    capture.Lights = &authoredLight;
    capture.LightCount = 1;
    rr::ReferenceCapture oracle;
    REQUIRE(renderer.BeginReferenceCapture(snapshot, capture, oracle) == S::Ready);
    status = S::Pending;
    const uint64 oracleStart = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - oracleStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.AdvanceReferenceCapture(oracle);
    }
    REQUIRE(status == S::Ready);
    rr::ReferencePixel reference[4];
    REQUIRE(renderer.CopyReferencePixels(oracle, reference, 4) == S::Ready);
    float32 indirect = 0;
    for (const rr::ReferencePixel& pixel : reference)
    {
        indirect += pixel.Indirect.X;
    }
    REQUIRE(indirect > .01F);
    REQUIRE(renderer.Release(oracle) == S::Ready);
    rr::GpuPreview preview;
    rr::ReferenceCaptureDescription rejected = capture;
    rr::DirectLight light;
    rejected.Lights = &light;
    rejected.LightCount = 1;
    CHECK(renderer.BeginGpuPreview(snapshot, rejected, preview) == S::InvalidDescription);
    rejected = capture;
    rejected.Width = rejected.Height = 4096;
    CHECK(renderer.BeginGpuPreview(snapshot, rejected, preview) == S::CapacityExceeded);
    rejected = capture;
    rejected.Lens.ApertureDiameterWorld = .1F;
    CHECK(renderer.BeginGpuPreview(snapshot, rejected, preview) == S::Unsupported);
    REQUIRE(BeginPreview(renderer, snapshot, capture, preview) == S::Ready);
    REQUIRE(renderer.Release(snapshot) == S::Ready);
    REQUIRE(renderer.Release(program) == S::Ready);
    rr::GpuPreviewFrame frames[2];
    rr::GpuPreviewImage images[2];
    uint8 early[16], retained[16], final[16];
    for (uint32 sample = 1; sample <= 2; ++sample)
    {
        rhi::SubmissionToken token;
        REQUIRE(renderer.AdvanceGpuPreview(preview, surface, token) == S::Ready);
        WaitPreview(renderer, preview, sample);
        REQUIRE(renderer.AcquireGpuPreviewFrame(preview, frames[sample - 1], images[sample - 1]) == S::Ready);
    }
    ReadImage(device, images[0], early, sizeof(early));
    rhi::SubmissionToken blocked;
    CHECK(renderer.AdvanceGpuPreview(preview, surface, blocked) == S::NotReady);
    rr::GpuPreviewFrame staleFrame = frames[1];
    REQUIRE(renderer.Release(frames[1]) == S::Ready);
    CHECK(renderer.Release(staleFrame) == S::InvalidHandle);
    for (uint32 sample = 3; sample <= capture.TargetSamples; ++sample)
    {
        rhi::SubmissionToken token;
        REQUIRE(renderer.AdvanceGpuPreview(preview, surface, token) == S::Ready);
        WaitPreview(renderer, preview, sample);
    }
    REQUIRE(renderer.AcquireGpuPreviewFrame(preview, frames[1], images[1]) == S::Ready);
    ReadImage(device, images[0], retained, sizeof(retained));
    CHECK(std::memcmp(early, retained, sizeof(early)) == 0);
    ReadImage(device, images[1], final, sizeof(final));
    for (usize pixel = 0; pixel < 4; ++pixel)
    {
        const float32 expected[]{reference[pixel].Radiance.X, reference[pixel].Radiance.Y, reference[pixel].Radiance.Z};
        for (usize channel = 0; channel < 3; ++channel)
        {
            CAPTURE(pixel, channel, final[pixel * 4 + channel], Display(expected[channel]));
            CHECK(math::Abs(float32(final[pixel * 4 + channel]) - float32(Display(expected[channel]))) <= 2);
        }
        CHECK(final[pixel * 4 + 3] == 255);
        CHECK_FALSE((final[pixel * 4] == 255 && final[pixel * 4 + 1] == 0 && final[pixel * 4 + 2] == 255));
    }
    rr::GpuPreview staleJob = preview;
    REQUIRE(renderer.Release(preview) == S::Ready);
    rr::GpuPreviewInfo info;
    CHECK(renderer.GetGpuPreviewInfo(staleJob, info) == S::InvalidHandle);
    // Parent cancellation retains acquired texture until the consumer releases it.
    ReadImage(device, images[1], retained, sizeof(retained));
    CHECK(std::memcmp(final, retained, sizeof(final)) == 0);
    REQUIRE(renderer.Release(frames[0]) == S::Ready);
    REQUIRE(renderer.Release(frames[1]) == S::Ready);
    CHECK(rhi::GetStatus(device, images[1].Texture) == S::InvalidHandle);
}

TEST_CASE("Interactive raster viewport updates World snapshots and camera without tracing", "[renderer][gpu][viewport]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    const math::Vector3 positions[]{{-1, -1, .5F}, {1, -1, .5F}, {1, 1, .5F}, {-1, 1, .5F}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh({positions, 4, indices, 6}, mesh) == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.SourceId = 1;
    item.Material.Color = {1, 0, 0, 1};
    rr::Snapshot world;
    REQUIRE(renderer.CreateSnapshot(&item, 1, world) == S::Ready);
    rr::RasterViewport viewport;
    REQUIRE(viewport.Initialize(renderer, device, 8, 8, 1, rr::ViewportColorMode::PreferHdr, true) == S::Ready);
    rr::ViewDescription camera;
    rr::ViewReport report;
    REQUIRE(viewport.Update(world, camera, report) == S::Ready);
    rr::ViewportFrame frames[2];
    rr::ViewportImage images[2];
    const auto render = [&](uint32 slot) {
        rhi::SubmissionToken producer;
        REQUIRE(viewport.Render(surface, producer) == S::Ready);
        const uint64 timeout = time::NowTicks();
        S status = S::Pending;
        do
        {
            status = viewport.Acquire(frames[slot], images[slot]);
        } while (status == S::Pending && time::NowTicks() - timeout < 10 * time::NANOSECONDS_PER_SECOND);
        REQUIRE(status == S::Ready);
    };
    render(0);
    constexpr usize center = (usize{4} * 8 + 4) * 4;
    uint8 oldImage[256], newImage[256], retained[256];
    ReadImage(device, {images[0].Texture, images[0].Producer, 8, 8, 0}, oldImage, sizeof(oldImage));
    REQUIRE(oldImage[center] >= 126);
    REQUIRE(oldImage[center + 1] == 0);
    item.Material.Color = {0, 1, 0, 1};
    REQUIRE(renderer.ReplaceSnapshot(&item, 1, world) == S::Ready);
    REQUIRE(viewport.Update(world, camera, report) == S::Ready);
    render(1);
    ReadImage(device, {images[1].Texture, images[1].Producer, 8, 8, 0}, newImage, sizeof(newImage));
    CHECK(newImage[center] == 0);
    CHECK(newImage[center + 1] >= 126);
    rhi::SubmissionToken blocked;
    CHECK(viewport.Render(surface, blocked) == S::NotReady);
    ReadImage(device, {images[0].Texture, images[0].Producer, 8, 8, 0}, retained, sizeof(retained));
    CHECK(std::memcmp(oldImage, retained, sizeof(oldImage)) == 0);
    rr::ViewportFrame stale = frames[1];
    REQUIRE(viewport.Release(frames[1]) == S::Ready);
    CHECK(viewport.Release(stale) == S::InvalidHandle);
    camera.WorldToClip.Columns[3].X = 4;
    REQUIRE(viewport.Update(world, camera, report) == S::Ready);
    CHECK(report.Visible == 0);
    render(1);
    ReadImage(device, {images[1].Texture, images[1].Producer, 8, 8, 0}, newImage, sizeof(newImage));
    CHECK(newImage[center] == 0);
    CHECK(newImage[center + 1] == 0);
    REQUIRE(viewport.Release(frames[0]) == S::Ready);
    REQUIRE(viewport.Release(frames[1]) == S::Ready);
    REQUIRE(renderer.Release(world) == S::Ready);
    REQUIRE(renderer.Release(mesh) == S::Ready);
    viewport.Reset();
}

TEST_CASE("Interactive raster viewport shows a gradient backdrop only when asked",
          "[renderer][gpu][viewport][backdrop]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 32;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    // A red quad over the middle of the screen; the rows above and below it show the background.
    constexpr float32 QUAD_DEPTH = .5F;
    constexpr float32 QUAD_HALF_HEIGHT = .25F;
    const math::Vector3 positions[]{{-1, -QUAD_HALF_HEIGHT, QUAD_DEPTH},
                                    {1, -QUAD_HALF_HEIGHT, QUAD_DEPTH},
                                    {1, QUAD_HALF_HEIGHT, QUAD_DEPTH},
                                    {-1, QUAD_HALF_HEIGHT, QUAD_DEPTH}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh({positions, 4, indices, 6}, mesh) == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.SourceId = 1;
    item.Material.Color = {1, 0, 0, 1};
    rr::Snapshot world;
    REQUIRE(renderer.CreateSnapshot(&item, 1, world) == S::Ready);
    constexpr usize CHANNELS = 4;
    constexpr usize IMAGE_BYTES = WIDTH * HEIGHT * CHANNELS;
    const auto readPixel = [&](bool hasBackdrop, uint32 row, uint8(&outPixel)[CHANNELS]) {
        rr::RasterViewport viewport;
        REQUIRE(viewport.Initialize(renderer,
                                    device,
                                    WIDTH,
                                    HEIGHT,
                                    1,
                                    rr::ViewportColorMode::Linear8,
                                    false,
                                    rr::ToneCurve::Reinhard,
                                    hasBackdrop) == S::Ready);
        rr::ViewDescription camera;
        rr::ViewReport report;
        REQUIRE(viewport.Update(world, camera, report) == S::Ready);
        rhi::SubmissionToken producer;
        REQUIRE(viewport.Render(surface, producer) == S::Ready);
        rr::ViewportFrame frame;
        rr::ViewportImage image;
        const uint64 timeout = time::NowTicks();
        S status = S::Pending;
        do
        {
            status = viewport.Acquire(frame, image);
        } while (status == S::Pending && time::NowTicks() - timeout < 10 * time::NANOSECONDS_PER_SECOND);
        REQUIRE(status == S::Ready);
        uint8 pixels[IMAGE_BYTES];
        ReadImage(device, {image.Texture, image.Producer, WIDTH, HEIGHT, 0}, pixels, sizeof(pixels));
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            outPixel[channel] = pixels[(usize{row} * WIDTH) * CHANNELS + channel];
        }
        REQUIRE(viewport.Release(frame) == S::Ready);
        viewport.Reset();
    };
    constexpr uint32 TOP_ROW = 0;
    constexpr uint32 MIDDLE_ROW = HEIGHT / 2;
    constexpr uint32 BOTTOM_ROW = HEIGHT - 1;
    // sRGB endpoints of the surface.viewportTop and surface.viewport tokens, within the gradient's one-row slack.
    constexpr int SLACK = 2;
    uint8 top[CHANNELS];
    uint8 middle[CHANNELS];
    uint8 bottom[CHANNELS];
    readPixel(true, TOP_ROW, top);
    readPixel(true, MIDDLE_ROW, middle);
    readPixel(true, BOTTOM_ROW, bottom);
    CHECK(std::abs(static_cast<int>(top[0]) - 15) <= SLACK);
    CHECK(std::abs(static_cast<int>(top[1]) - 21) <= SLACK);
    CHECK(std::abs(static_cast<int>(top[2]) - 27) <= SLACK);
    CHECK(std::abs(static_cast<int>(bottom[0]) - 9) <= SLACK);
    CHECK(std::abs(static_cast<int>(bottom[1]) - 12) <= SLACK);
    CHECK(std::abs(static_cast<int>(bottom[2]) - 15) <= SLACK);
    CHECK(top[2] > bottom[2]);
    // Covered pixels are unchanged by the backdrop.
    CHECK(middle[0] >= 126);
    CHECK(middle[1] == 0);
    // Without the option the background stays black, as before.
    readPixel(false, TOP_ROW, top);
    readPixel(false, BOTTOM_ROW, bottom);
    for (usize channel = 0; channel < 3; ++channel)
    {
        CHECK(top[channel] == 0);
        CHECK(bottom[channel] == 0);
    }
    if (std::getenv("LUDUS_RENDERER_BENCHMARK") != nullptr)
    {
        // Frame time of a 1080p viewport, render to acquire, with and without the backdrop in the output pass.
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        constexpr uint32 BENCHMARK_FRAMES = 40;
        for (const bool hasBackdrop : {false, true})
        {
            rr::RasterViewport viewport;
            REQUIRE(viewport.Initialize(renderer,
                                        device,
                                        BENCHMARK_WIDTH,
                                        BENCHMARK_HEIGHT,
                                        1,
                                        rr::ViewportColorMode::Linear8,
                                        false,
                                        rr::ToneCurve::Reinhard,
                                        hasBackdrop) == S::Ready);
            rr::ViewDescription camera;
            rr::ViewReport report;
            REQUIRE(viewport.Update(world, camera, report) == S::Ready);
            uint64 totalTicks = 0;
            for (uint32 frameIndex = 0; frameIndex < BENCHMARK_FRAMES; ++frameIndex)
            {
                const uint64 start = time::NowTicks();
                rhi::SubmissionToken producer;
                REQUIRE(viewport.Render(surface, producer) == S::Ready);
                rr::ViewportFrame frame;
                rr::ViewportImage image;
                S status = S::Pending;
                while (status == S::Pending)
                {
                    status = viewport.Acquire(frame, image);
                }
                REQUIRE(status == S::Ready);
                totalTicks += time::NowTicks() - start;
                REQUIRE(viewport.Release(frame) == S::Ready);
            }
            std::printf("BACKDROPBENCH,%s,%ux%u,%u,%llu\n",
                        hasBackdrop == true ? "backdrop" : "flat",
                        BENCHMARK_WIDTH,
                        BENCHMARK_HEIGHT,
                        BENCHMARK_FRAMES,
                        static_cast<unsigned long long>(totalTicks));
            viewport.Reset();
        }
    }
    REQUIRE(renderer.Release(world) == S::Ready);
    REQUIRE(renderer.Release(mesh) == S::Ready);
}

TEST_CASE("Interactive raster viewport antialiases display edges only when asked",
          "[renderer][gpu][viewport][antialiasing]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    constexpr uint32 EXTENT = 32;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    // A white triangle whose hypotenuse crosses the image diagonally, an edge at a 45 degree slope.
    constexpr float32 TRIANGLE_DEPTH = .5F;
    const math::Vector3 positions[]{{-1, -1, TRIANGLE_DEPTH}, {1, -1, TRIANGLE_DEPTH}, {-1, 1, TRIANGLE_DEPTH}};
    const uint32 indices[]{0, 1, 2};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh({positions, 3, indices, 3}, mesh) == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.SourceId = 1;
    item.Material.Color = {1, 1, 1, 1};
    rr::Snapshot world;
    REQUIRE(renderer.CreateSnapshot(&item, 1, world) == S::Ready);
    constexpr usize CHANNELS = 4;
    constexpr usize IMAGE_BYTES = EXTENT * EXTENT * CHANNELS;
    const auto render = [&](rr::SpatialAntialiasing antialiasing, uint8(&outPixels)[IMAGE_BYTES]) {
        rr::RasterViewport viewport;
        REQUIRE(viewport.Initialize(renderer,
                                    device,
                                    EXTENT,
                                    EXTENT,
                                    1,
                                    rr::ViewportColorMode::Linear8,
                                    false,
                                    rr::ToneCurve::Reinhard,
                                    false,
                                    antialiasing) == S::Ready);
        rr::ViewDescription camera;
        rr::ViewReport report;
        REQUIRE(viewport.Update(world, camera, report) == S::Ready);
        rhi::SubmissionToken producer;
        REQUIRE(viewport.Render(surface, producer) == S::Ready);
        rr::ViewportFrame frame;
        rr::ViewportImage image;
        const uint64 timeout = time::NowTicks();
        S status = S::Pending;
        do
        {
            status = viewport.Acquire(frame, image);
        } while (status == S::Pending && time::NowTicks() - timeout < 10 * time::NANOSECONDS_PER_SECOND);
        REQUIRE(status == S::Ready);
        ReadImage(device, {image.Texture, image.Producer, EXTENT, EXTENT, 0}, outPixels, IMAGE_BYTES);
        REQUIRE(viewport.Release(frame) == S::Ready);
        viewport.Reset();
    };
    uint8 off[IMAGE_BYTES];
    uint8 fast[IMAGE_BYTES];
    uint8 balanced[IMAGE_BYTES];
    render(rr::SpatialAntialiasing::Off, off);
    render(rr::SpatialAntialiasing::Fast, fast);
    render(rr::SpatialAntialiasing::Balanced, balanced);
    uint8 fill = 0;
    for (usize byte = 0; byte < IMAGE_BYTES; byte += CHANNELS)
    {
        fill = std::max(fill, off[byte]);
    }
    REQUIRE(fill > 0);
    const auto countIntermediate = [&](const uint8(&pixels)[IMAGE_BYTES]) {
        usize count = 0;
        for (usize byte = 0; byte < IMAGE_BYTES; byte += CHANNELS)
        {
            count += pixels[byte] != 0 && pixels[byte] != fill ? 1 : 0;
        }
        return count;
    };
    // Without filtering the rasterized edge has only the two values; with it the edge gains intermediate steps.
    CHECK(countIntermediate(off) == 0);
    CHECK(countIntermediate(fast) > 0);
    CHECK(countIntermediate(balanced) > 0);
    for (const uint8* pixels : {static_cast<const uint8*>(fast), static_cast<const uint8*>(balanced)})
    {
        usize changed = 0;
        for (usize byte = 0; byte < IMAGE_BYTES; byte += CHANNELS)
        {
            // Filtering blends between the two values and never overshoots them.
            CHECK(pixels[byte] <= fill);
            changed += pixels[byte] != off[byte] ? 1 : 0;
        }
        // Only a thin band along the edge changes; flat areas, such as the corners, are untouched.
        CHECK(changed > 0);
        CHECK(changed < usize{EXTENT} * 6);
        CHECK(pixels[(usize{1} * EXTENT + EXTENT - 2) * CHANNELS] == off[(usize{1} * EXTENT + EXTENT - 2) * CHANNELS]);
        CHECK(pixels[(usize{EXTENT - 2} * EXTENT + 1) * CHANNELS] == off[(usize{EXTENT - 2} * EXTENT + 1) * CHANNELS]);
    }
    if (std::getenv("LUDUS_RENDERER_BENCHMARK") != nullptr)
    {
        // Frame time of a 1080p viewport, render to acquire, per antialiasing mode. Timings on a software device are
        // noisy, so each mode runs several times, interleaved, and the median is reported.
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        constexpr uint32 BENCHMARK_FRAMES = 40;
        constexpr usize BENCHMARK_RUNS = 15;
        constexpr usize MODE_COUNT = 3;
        uint64 totals[MODE_COUNT][BENCHMARK_RUNS]{};
        for (usize run = 0; run < BENCHMARK_RUNS; ++run)
        {
            for (usize mode = 0; mode < MODE_COUNT; ++mode)
            {
                rr::RasterViewport viewport;
                REQUIRE(viewport.Initialize(renderer,
                                            device,
                                            BENCHMARK_WIDTH,
                                            BENCHMARK_HEIGHT,
                                            1,
                                            rr::ViewportColorMode::Linear8,
                                            false,
                                            rr::ToneCurve::Reinhard,
                                            false,
                                            static_cast<rr::SpatialAntialiasing>(mode)) == S::Ready);
                rr::ViewDescription camera;
                rr::ViewReport report;
                REQUIRE(viewport.Update(world, camera, report) == S::Ready);
                for (uint32 frameIndex = 0; frameIndex < BENCHMARK_FRAMES; ++frameIndex)
                {
                    const uint64 start = time::NowTicks();
                    rhi::SubmissionToken producer;
                    REQUIRE(viewport.Render(surface, producer) == S::Ready);
                    rr::ViewportFrame frame;
                    rr::ViewportImage image;
                    S status = S::Pending;
                    while (status == S::Pending)
                    {
                        status = viewport.Acquire(frame, image);
                    }
                    REQUIRE(status == S::Ready);
                    totals[mode][run] += time::NowTicks() - start;
                    REQUIRE(viewport.Release(frame) == S::Ready);
                }
                viewport.Reset();
            }
        }
        for (usize mode = 0; mode < MODE_COUNT; ++mode)
        {
            std::sort(totals[mode], totals[mode] + BENCHMARK_RUNS);
            std::printf("AABENCH,%s,%ux%u,%u,%llu\n",
                        mode == 0 ? "off" : (mode == 1 ? "fast" : "balanced"),
                        BENCHMARK_WIDTH,
                        BENCHMARK_HEIGHT,
                        BENCHMARK_FRAMES,
                        static_cast<unsigned long long>(totals[mode][BENCHMARK_RUNS / 2]));
        }
    }
    REQUIRE(renderer.Release(world) == S::Ready);
    REQUIRE(renderer.Release(mesh) == S::Ready);
}

TEST_CASE("Interactive raster viewport composes a depth-tested overlay into its scene", "[renderer][gpu][viewport]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    constexpr uint32 EXTENT = 8;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::OverlayRenderer overlays;
    S overlaySetup =
        overlays.Initialize(device, shaders::renderer_overlay::Vertex(), shaders::renderer_overlay::Fragment());
    const uint64 setupStart = time::NowTicks();
    while (overlaySetup == S::Pending && time::NowTicks() - setupStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        overlaySetup = overlays.Poll();
    }
    REQUIRE(overlaySetup == S::Ready);
    // A red quad at depth 0.5 under the conventional identity camera.
    constexpr float32 QUAD_DEPTH = .5F;
    const math::Vector3 positions[]{{-1, -1, QUAD_DEPTH}, {1, -1, QUAD_DEPTH}, {1, 1, QUAD_DEPTH}, {-1, 1, QUAD_DEPTH}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh({positions, 4, indices, 6}, mesh) == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.SourceId = 1;
    item.Material.Color = {1, 0, 0, 1};
    rr::Snapshot world;
    REQUIRE(renderer.CreateSnapshot(&item, 1, world) == S::Ready);
    rr::RasterViewport viewport;
    rr::OverlayList list;
    REQUIRE(list.Initialize() == S::Ready);
    // A horizontal green line through the center pixel, either in front of or behind the quad.
    const auto prepare = [&](float32 depth, rr::OverlayDepth test, rr::PreparedOverlay& outOverlay) {
        list.Clear();
        rr::OverlayStyle style;
        style.Depth = test;
        REQUIRE(list.Line({-1, 0, depth, 1}, {1, 0, depth, 1}, {0, 1, 0, 1}, 2, EXTENT, EXTENT, style) == S::Ready);
        S prepared = overlays.Prepare(list, {}, outOverlay);
        const uint64 start = time::NowTicks();
        while (prepared == S::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND)
        {
            REQUIRE(overlays.Poll() == S::Ready);
            prepared = overlays.GetStatus(outOverlay);
        }
        REQUIRE(prepared == S::Ready);
    };
    rr::PreparedOverlay behind;
    rr::PreparedOverlay xRay;
    rr::PreparedOverlay inFront;
    prepare(.75F, rr::OverlayDepth::Conventional, behind);
    prepare(.75F, rr::OverlayDepth::Always, xRay);
    prepare(.25F, rr::OverlayDepth::Conventional, inFront);
    rhi::RasterCapabilities capabilities;
    REQUIRE(rhi::GetRasterCapabilities(device, capabilities) == S::Ready);
    if (capabilities.HdrColor == true)
    {
        // An HDR scene target cannot take the RGBA8 overlay pipelines.
        REQUIRE(viewport.Initialize(renderer, device, EXTENT, EXTENT, 1, rr::ViewportColorMode::PreferHdr) == S::Ready);
        CHECK(viewport.SetOverlay(&overlays, behind) == S::Unsupported);
        viewport.Reset();
    }
    CHECK(viewport.SetOverlay(&overlays, behind) == S::InvalidState);
    REQUIRE(viewport.Initialize(renderer, device, EXTENT, EXTENT, 1, rr::ViewportColorMode::Linear8) == S::Ready);
    rr::ViewDescription camera;
    rr::ViewReport report;
    REQUIRE(viewport.Update(world, camera, report) == S::Ready);
    constexpr usize CENTER = (usize{EXTENT / 2} * EXTENT + EXTENT / 2) * 4;
    constexpr uint8 VISIBLE = 64;
    StaticArray<uint8, usize{EXTENT} * EXTENT * 4> image{};
    const auto render = [&]() {
        rhi::SubmissionToken producer;
        REQUIRE(viewport.Render(surface, producer) == S::Ready);
        rr::ViewportFrame frame;
        rr::ViewportImage display;
        const uint64 start = time::NowTicks();
        S status = S::Pending;
        do
        {
            status = viewport.Acquire(frame, display);
        } while (status == S::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND);
        REQUIRE(status == S::Ready);
        ReadImage(device, {display.Texture, display.Producer, EXTENT, EXTENT, 0}, image.GetData(), image.GetSize());
        REQUIRE(viewport.Release(frame) == S::Ready);
    };
    REQUIRE(viewport.SetOverlay(&overlays, behind) == S::Ready);
    render();
    CHECK(image[CENTER] >= 126);
    CHECK(image[CENTER + 1] == 0);
    REQUIRE(viewport.SetOverlay(&overlays, xRay) == S::Ready);
    // A replaced version may be released at once; accepted frames retain its resources.
    REQUIRE(overlays.Release(behind) == S::Ready);
    render();
    CHECK(image[CENTER] < VISIBLE);
    CHECK(image[CENTER + 1] > VISIBLE);
    REQUIRE(viewport.SetOverlay(&overlays, inFront) == S::Ready);
    render();
    CHECK(image[CENTER] < VISIBLE);
    CHECK(image[CENTER + 1] > VISIBLE);
    REQUIRE(viewport.SetOverlay(nullptr, {}) == S::Ready);
    render();
    CHECK(image[CENTER] >= 126);
    CHECK(image[CENTER + 1] == 0);
    REQUIRE(overlays.Release(xRay) == S::Ready);
    REQUIRE(overlays.Release(inFront) == S::Ready);
    viewport.Reset();
    REQUIRE(renderer.Release(world) == S::Ready);
    REQUIRE(renderer.Release(mesh) == S::Ready);
    overlays.Reset();
}

TEST_CASE("Surface maps and authored punctual/area lights agree across raster and GPU reference",
          "[renderer][gpu][fidelity]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    deviceDescription.Preferred.RayQueries = true;
    deviceDescription.Storage.ResourcesPerKind = 128;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, deviceDescription, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    rr::Limits limits;
    limits.Materials = 16;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment(), limits) ==
            S::Ready);
    rhi::RayCapabilities rayCapabilities;
    if (rhi::GetRayCapabilities(device, rayCapabilities) == S::Unsupported)
    {
        CHECK(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                        shaders::renderer_gpu_preview_image::Vertex(),
                                        shaders::renderer_gpu_preview_image::Fragment(),
                                        {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Unsupported);
        CHECK(renderer.PollGpuPreview() == S::NotReady);
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing unavailable; raster remains "
             "independently testable");
    }
    REQUIRE(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                      shaders::renderer_gpu_preview_image::Vertex(),
                                      shaders::renderer_gpu_preview_image::Fragment(),
                                      {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::MaterialProgram program;
    rr::MaterialProgram clusteredProgram;
    const auto waitProgram = [&renderer](const rr::MaterialProgram& value, S status) {
        const uint64 start = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND)
        {
            status = renderer.GetStatus(value);
        }
        REQUIRE(status == S::Ready);
    };
    waitProgram(program,
                renderer.PrewarmLitProgram(shaders::renderer_surface::Vertex(),
                                           shaders::renderer_surface::Fragment(),
                                           shaders::renderer_surface_shadow::Fragment(),
                                           program));
    waitProgram(clusteredProgram,
                renderer.PrewarmLitProgram(shaders::renderer_clustered_surface::Vertex(),
                                           shaders::renderer_clustered_surface::Fragment(),
                                           shaders::renderer_clustered_surface_shadow::Fragment(),
                                           clusteredProgram));
    const math::Vector3 positions[]{{-2, -2, .7F}, {2, -2, .7F}, {2, 2, .7F}, {-2, 2, .7F}};
    const math::Vector3 normals[]{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}};
    const math::Vector2 uvs[]{{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const uint32 indices[]{0, 2, 1, 0, 3, 2};
    rr::MeshDescription meshDescription{positions, 4, indices, 6};
    meshDescription.Normals = normals;
    meshDescription.Texcoords = uvs;
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh(meshDescription, mesh) == S::Ready);
    // Linear packed map tilts toward +U, modulates roughness and removes metallic.
    // The UV-derived bitangent follows +V even on this clockwise camera-facing quad.
    const uint8 mapBytes[]{204, 128, 128, 0};
    rhi::TextureHandle map;
    rhi::TextureDescription mapDescription{1, 1, rhi::RasterFormat::Rgba8Unorm};
    mapDescription.RetainCpuContent = true;
    REQUIRE(rhi::CreateTexture(device, mapDescription, {{mapBytes, 4}, 4}, map) == S::Ready);
    rr::DirectLight light;
    light.SourceId = 73;
    light.Intensity = 1;
    light.Direction = {-.6F, 0, .8F};
    light.Position = {.6F, 0, -.1F};
    light.Range = 10;
    light.InnerCos = .95F;
    light.OuterCos = .5F;
    rr::LitMaterialDescription material;
    material.SurfaceMap = map;
    material.Metallic = 1;
    material.Roughness = .8F;
    material.Surface.Tint = {.6F, .3F, .1F, 1};
    rr::LightSelection selection;
    rr::MaterialVersion retained;
    REQUIRE(renderer.CreateLitMaterial(program, material, retained, selection) == S::Ready);
    constexpr uint32 LIGHT_CASE_COUNT = 7;
    constexpr usize RASTER_MATERIAL_COUNT = usize{LIGHT_CASE_COUNT} * 2;
    rr::MaterialVersion rasterMaterials[RASTER_MATERIAL_COUNT];
    const auto selectLight = [&light](uint32 kind) {
        light.Kind = kind == 3                ? rr::LightKind::Point
                     : kind == 4 || kind == 6 ? rr::LightKind::AreaOneSided
                     : kind == 5              ? rr::LightKind::AreaTwoSided
                                              : static_cast<rr::LightKind>(kind);
        light.Direction = kind == 2 || kind == 4 ? math::Vector3{0, 0, 1}
                          : kind >= 5            ? math::Vector3{0, 0, -1}
                                                 : math::Vector3{-.6F, 0, .8F};
        light.Position = kind == 3 ? math::Vector3{.003F, 0, .696F} : math::Vector3{.6F, 0, -.1F};
        light.Intensity = kind == 3 ? .0001F : 1;
    };
    rr::LightClusterDescription cluster;
    for (uint32 kind = 0; kind < LIGHT_CASE_COUNT; ++kind)
    {
        selectLight(kind);
        material.Lights = &light;
        material.LightCount = 1;
        material.Clusters = nullptr;
        REQUIRE(renderer.CreateLitMaterial(program, material, rasterMaterials[usize(kind) * 2], selection) == S::Ready);
        material.Clusters = &cluster;
        REQUIRE(
            renderer.CreateLitMaterial(clusteredProgram, material, rasterMaterials[usize(kind) * 2 + 1], selection) ==
            S::Ready);
        CHECK(selection.Dropped == 0);
    }
    REQUIRE(rhi::Destroy(device, map) == S::Ready);
    // The material retains map backing after the public texture owner is destroyed.
    for (uint32 kind = 0; kind < LIGHT_CASE_COUNT; ++kind)
    {
        selectLight(kind);
        rr::SceneItem item;
        item.Geometry = mesh;
        item.Surface = retained;
        item.SourceId = 9;
        rr::Snapshot snapshot;
        REQUIRE(renderer.CreateSnapshot(&item, 1, snapshot) == S::Ready);
        rr::ReferenceCaptureDescription capture;
        capture.OrthographicCamera = true;
        capture.Width = capture.Height = 1;
        capture.CenterRays = true;
        capture.TargetSamples = 1;
        capture.MaxDepth = 1;
        capture.Lights = &light;
        capture.LightCount = 1;
        rr::ReferenceCapture oracle;
        REQUIRE(renderer.BeginReferenceCapture(snapshot, capture, oracle) == S::Ready);
        S status = S::Pending;
        while (status == S::Pending)
        {
            status = renderer.AdvanceReferenceCapture(oracle);
        }
        REQUIRE(status == S::Ready);
        rr::ReferencePixel reference;
        REQUIRE(renderer.CopyReferencePixels(oracle, &reference, 1) == S::Ready);
        REQUIRE(reference.Samples == 1);
        if (kind == 6)
        {
            REQUIRE(reference.Direct.X == 0);
        }
        else
        {
            REQUIRE(reference.Direct.X > .01F);
        }
        // Independent center-pixel expectation: linear data, reconstructed tangent
        // direction, clockwise mesh normal, texture-removed metallic and fixed BRDF.
        const float32 normalY = 1.0F / 255;
        const math::Vector3 expectedNormalWorld{.6F, normalY, -math::Sqrt(1 - .36F - normalY * normalY)};
        math::Vector3 expected;
        REQUIRE(rr::EvaluateLitBrdf({.6F, .3F, .1F},
                                    0,
                                    .8F * (128.0F / 255),
                                    expectedNormalWorld,
                                    {0, 0, -1},
                                    {.6F, 0, -.8F},
                                    expected) == S::Ready);
        if (kind != 0)
        {
            const float32 window = kind == 3 ? 1.0F : 1 - .0001F;
            // The near point is 0.005m away: intensity 1e-4 / the 1e-4 m²
            // attenuation floor equals one, rather than the unbounded value four.
            const float32 cone = (.8F - .5F) / (.95F - .5F);
            const float32 emitterCosine = kind == 6 ? 0.F : kind >= 4 ? .8F : 1.F;
            expected = expected * (window * window * (kind == 2 ? cone * cone : emitterCosine));
        }
        CHECK(math::Length(reference.Direct - expected) < .00001F);
        for (uint32 mode = 0; mode < 2; ++mode)
        {
            rr::SceneItem rasterItem = item;
            rasterItem.Surface = rasterMaterials[usize(kind) * 2 + mode];
            rr::Snapshot rasterSnapshot;
            REQUIRE(renderer.CreateSnapshot(&rasterItem, 1, rasterSnapshot) == S::Ready);
            rr::RasterViewport viewport;
            REQUIRE(viewport.Initialize(renderer, device, 1, 1) == S::Ready);
            rr::ViewDescription camera;
            camera.OrthographicCamera = true;
            camera.CameraForward = {0, 0, 1};
            rr::ViewReport report;
            REQUIRE(viewport.Update(rasterSnapshot, camera, report) == S::Ready);
            rhi::SubmissionToken producer;
            REQUIRE(viewport.Render(surface, producer) == S::Ready);
            rr::ViewportFrame rasterFrame;
            rr::ViewportImage rasterImage;
            S imageStatus = S::Pending;
            const uint64 start = time::NowTicks();
            do
            {
                imageStatus = viewport.Acquire(rasterFrame, rasterImage);
            } while (imageStatus == S::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND);
            REQUIRE(imageStatus == S::Ready);
            uint8 rasterPixel[4]{};
            ReadImage(device, {rasterImage.Texture, rasterImage.Producer, 1, 1, 0}, rasterPixel, sizeof(rasterPixel));
            CHECK(std::abs(int(rasterPixel[0]) - int(Display(expected.X))) <= 1);
            CHECK(std::abs(int(rasterPixel[1]) - int(Display(expected.Y))) <= 1);
            CHECK(std::abs(int(rasterPixel[2]) - int(Display(expected.Z))) <= 1);
            REQUIRE(viewport.Release(rasterFrame) == S::Ready);
            viewport.Reset();
            REQUIRE(renderer.Release(rasterSnapshot) == S::Ready);
        }

        rr::GpuPreview preview;
        REQUIRE(BeginPreview(renderer, snapshot, capture, preview) == S::Ready);
        rhi::SubmissionToken token;
        REQUIRE(renderer.AdvanceGpuPreview(preview, surface, token) == S::Ready);
        WaitPreview(renderer, preview, 1);
        rr::GpuPreviewFrame frame;
        rr::GpuPreviewImage image;
        REQUIRE(renderer.AcquireGpuPreviewFrame(preview, frame, image) == S::Ready);
        uint8 pixel[4]{};
        ReadImage(device, image, pixel, sizeof(pixel));
        CHECK(std::abs(int(pixel[0]) - int(Display(reference.Direct.X))) <= 1);
        CHECK(std::abs(int(pixel[1]) - int(Display(reference.Direct.Y))) <= 1);
        CHECK(std::abs(int(pixel[2]) - int(Display(reference.Direct.Z))) <= 1);
        CHECK(pixel[3] == 255);
        REQUIRE(renderer.Release(frame) == S::Ready);
        REQUIRE(renderer.Release(preview) == S::Ready);
        REQUIRE(renderer.Release(oracle) == S::Ready);
        REQUIRE(renderer.Release(snapshot) == S::Ready);
    }
    for (rr::MaterialVersion& value : rasterMaterials)
    {
        REQUIRE(renderer.Release(value) == S::Ready);
    }
    REQUIRE(renderer.Release(retained) == S::Ready);
    REQUIRE(renderer.Release(mesh) == S::Ready);
    REQUIRE(renderer.Release(clusteredProgram) == S::Ready);
    REQUIRE(renderer.Release(program) == S::Ready);
    renderer.Reset();
}

TEST_CASE("CPU and GPU reference transport retained HDR source radiance and authored vertex color",
          "[renderer][gpu][authored]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = true;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    rhi::RayCapabilities rayCapabilities;
    if (rhi::GetRayCapabilities(device, rayCapabilities) == S::Unsupported)
    {
        CHECK(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                        shaders::renderer_gpu_preview_image::Vertex(),
                                        shaders::renderer_gpu_preview_image::Fragment(),
                                        {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Unsupported);
        CHECK(renderer.PollGpuPreview() == S::NotReady);
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing unavailable; raster remains "
             "independently testable");
    }
    REQUIRE(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                      shaders::renderer_gpu_preview_image::Vertex(),
                                      shaders::renderer_gpu_preview_image::Fragment(),
                                      {usize{64} * 1024 * 1024, usize{64} * 1024 * 1024, 1}) == S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::MaterialProgram program;
    S status = renderer.PrewarmLitProgram(shaders::renderer_authored::Vertex(),
                                          shaders::renderer_authored::Fragment(),
                                          shaders::renderer_authored_shadow::Fragment(),
                                          program);
    const uint64 setupStart = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - setupStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(program);
    }
    REQUIRE(status == S::Ready);
    // Pixel (4,4) hits interior barycentrics (0.1534976065, 0.2254052907), where
    // a three-term interpolation of constant white rounds one ULP above one.
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr float32 QUAD_RIGHT_MESH = 1.969098448753357F;
    constexpr float32 QUAD_TOP_MESH = 2.881896495819092F;
    StaticArray<math::Vector3, QUAD_VERTEX_COUNT> positionsMesh{};
    positionsMesh[0] = {-1, -1, .5F};
    positionsMesh[1] = {QUAD_RIGHT_MESH, -1, .5F};
    positionsMesh[2] = {QUAD_RIGHT_MESH, QUAD_TOP_MESH, .5F};
    positionsMesh[QUAD_VERTEX_COUNT - 1] = {-1, QUAD_TOP_MESH, .5F};
    StaticArray<math::Vector3, QUAD_VERTEX_COUNT> normalsMesh{};
    normalsMesh.Fill({0, 0, 1});
    StaticArray<math::Vector4, QUAD_VERTEX_COUNT> colors{};
    colors.Fill({.25F, 1, .5F, 1});
    const StaticArray<uint32, QUAD_INDEX_COUNT> indices{{0, 1, 2, 0, 2, 3}};
    rr::MeshDescription geometry{positionsMesh.GetData(),
                                 positionsMesh.GetSize(),
                                 indices.GetData(),
                                 indices.GetSize()};
    geometry.Normals = normalsMesh.GetData();
    geometry.Colors = {colors.GetData(), colors.GetSize()};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh(geometry, mesh) == S::Ready);
    rr::LitMaterialDescription material;
    material.AreAuthoredInputsEnabled = true;
    material.Roughness = 1;
    rr::MaterialVersion version;
    rr::LightSelection selected;
    REQUIRE(renderer.CreateLitMaterial(program, material, version, selected) == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.Surface = version;
    item.SourceId = 1;
    rr::Snapshot snapshot;
    REQUIRE(renderer.CreateSnapshot(&item, 1, snapshot) == S::Ready);
    constexpr usize ENVIRONMENT_PIXELS = usize{32} * 16;
    math::Vector4 pixels[ENVIRONMENT_PIXELS];
    for (math::Vector4& pixel : pixels)
    {
        pixel = {.02F, .02F, .02F, 1};
    }
    pixels[4 * 32 + 9] = {64, 8, 2, 1};
    rr::EnvironmentMap environment;
    rr::EnvironmentDescription hdr;
    hdr.PixelsOrNull = pixels;
    hdr.Width = 32;
    hdr.Height = 16;
    hdr.FilterWidth = 16;
    hdr.FilterSamples = 16;
    hdr.CpuByteBudget = usize{1024} * 1024;
    status = environment.Initialize(device, hdr);
    const uint64 environmentStart = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - environmentStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = environment.GetStatus();
    }
    REQUIRE(status == S::Ready);
    rr::ReferenceCaptureDescription capture;
    capture.OrthographicCamera = true;
    capture.Width = capture.Height = 8;
    capture.TargetSamples = 1024;
    capture.MaxDepth = 1;
    capture.CenterRays = true;
    capture.WorldToClip.Columns[2].Z = -1;
    capture.WorldToClip.Columns[3].Z = 1;
    capture.EnvironmentTextureOrNull = &environment;
    rr::ReferenceCapture oracle;
    REQUIRE(renderer.BeginReferenceCapture(snapshot, capture, oracle) == S::Ready);
    rr::GpuPreview preview;
    REQUIRE(BeginPreview(renderer, snapshot, capture, preview) == S::Ready);
    environment.Reset(); // Accepted captures own the source, not the public wrapper.
    const uint64 oracleStart = time::NowTicks();
    status = S::Pending;
    while (status == S::Pending && time::NowTicks() - oracleStart < 20 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.AdvanceReferenceCapture(oracle);
    }
    REQUIRE(status == S::Ready);
    constexpr usize CAPTURE_PIXELS = usize{8} * 8;
    rr::ReferencePixel reference[CAPTURE_PIXELS];
    REQUIRE(renderer.CopyReferencePixels(oracle, reference, CAPTURE_PIXELS) == S::Ready);
    rr::ReferenceCaptureInfo information;
    REQUIRE(renderer.GetReferenceCaptureInfo(oracle, information) == S::Ready);
    CHECK(information.ProfileVersion == rr::LIGHTING_PROFILE_VERSION);
    CHECK(information.InvalidContributions == 0);
    rhi::SubmissionToken completion;
    for (uint32 sample = 1; sample <= capture.TargetSamples; ++sample)
    {
        completion = {};
        REQUIRE(renderer.AdvanceGpuPreview(preview, surface, completion) == S::Ready);
        WaitPreview(renderer, preview, sample);
    }
    rr::GpuPreviewFrame frame;
    rr::GpuPreviewImage image;
    REQUIRE(renderer.AcquireGpuPreviewFrame(preview, frame, image) == S::Ready);
    uint8 result[CAPTURE_PIXELS * 4]{};
    ReadImage(device, image, result, sizeof(result));
    int32 totalError = 0;
    for (usize pixel = 0; pixel < CAPTURE_PIXELS; ++pixel)
    {
        CHECK(reference[pixel].Direct.X > .01F);
        const uint8 expected[]{Display(reference[pixel].Direct.X),
                               Display(reference[pixel].Direct.Y),
                               Display(reference[pixel].Direct.Z)};
        for (usize channel = 0; channel < 3; ++channel)
        {
            const int32 difference = static_cast<int32>(result[pixel * 4 + channel]) - expected[channel];
            totalError += difference < 0 ? -difference : difference;
        }
        CHECK(result[pixel * 4 + 3] == 255);
    }
    // Independent importance distributions differ in FP32 CDF quantization; compare
    // aggregate convergence, not a byte-identical random trajectory.
    CHECK(totalError < static_cast<int32>(CAPTURE_PIXELS * 3 * 3));
    REQUIRE(renderer.Release(frame) == S::Ready);
}

TEST_CASE("Ray admission distinguishes GPU, RHI resource and CPU scratch ceilings", "[renderer][gpu][ray-memory]")
{
    rhi::Shutdown();
    struct DeviceGuard final
    {
        ~DeviceGuard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    deviceDescription.Preferred.RayQueries = true;
    rr::GpuPreviewOptions options;
    options.CpuByteBudget = usize{1} * 1024 * 1024;
    options.GpuByteBudget = usize{1} * 1024 * 1024;
    rr::ReferenceCaptureDescription capture;
    capture.Width = capture.Height = 8;
    capture.OrthographicCamera = true;
    rr::SceneMemoryBudget expected = rr::SceneMemoryBudget::GpuPreview;
    SECTION("GPU budget counts pixel resources")
    {
        options.GpuByteBudget = 1024;
    }
    SECTION("CPU scratch counts pixel initialization independently of geometry")
    {
        capture.Width = capture.Height = 256;
        options.GpuByteBudget = usize{8} * 1024 * 1024;
        expected = rr::SceneMemoryBudget::CpuScratch;
    }
    SECTION("RHI resource budget includes other live device resources")
    {
        capture.Width = capture.Height = 256;
        options.CpuByteBudget = options.GpuByteBudget = usize{8} * 1024 * 1024;
        deviceDescription.Storage.ResourceBytes = uint64{1} * 1024 * 1024;
        expected = rr::SceneMemoryBudget::RhiResources;
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, deviceDescription, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No GPU adapter on this host");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer context;
    REQUIRE(context.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    rhi::RayCapabilities rayCapabilities;
    if (rhi::GetRayCapabilities(device, rayCapabilities) == S::Unsupported)
    {
        CHECK(context.EnableTriangleRayPipeline(shaders::renderer_gpu_preview::Compute(),
                                                shaders::renderer_gpu_preview_image::Vertex(),
                                                shaders::renderer_gpu_preview_image::Fragment(),
                                                options) == S::Unsupported);
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing unavailable; ray admission needs the "
             "triangle ray pipeline");
    }
    REQUIRE(context.EnableTriangleRayPipeline(shaders::renderer_gpu_preview::Compute(),
                                              shaders::renderer_gpu_preview_image::Vertex(),
                                              shaders::renderer_gpu_preview_image::Fragment(),
                                              options) == S::Ready);
    constexpr usize VERTEX_COUNT = 3;
    StaticArray<math::Vector3, VERTEX_COUNT> positions{{{0, 0, .5F}, {1, 0, .5F}, {0, 1, .5F}}};
    StaticArray<uint32, VERTEX_COUNT> indices{{0, 1, 2}};
    rr::RenderGraphMesh mesh;
    mesh.Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    rr::RenderGraphItem item;
    item.SourceId = 1;
    rr::SceneShaderDiagnostics diagnostics;
    rr::RenderGraphSceneDescription scene;
    scene.Meshes = {&mesh, 1};
    scene.Items = {&item, 1};
    scene.DiagnosticsOrNull = &diagnostics;
    rr::GpuPreview output;
    REQUIRE(context.BeginGpuPreview({}, capture, output, &scene) == S::CapacityExceeded);
    CHECK(diagnostics.ExceededBudget == expected);
    CHECK(diagnostics.RequiredBytes > diagnostics.AvailableBytes);
    if (expected == rr::SceneMemoryBudget::GpuPreview)
    {
        CHECK(diagnostics.AvailableBytes > 0);
        CHECK(diagnostics.AvailableBytes < options.GpuByteBudget);
    }
}

TEST_CASE("Opaque ray optimization preserves masked candidates in mixed scenes", "[renderer][gpu][gpu-preview]")
{
    rhi::Shutdown();
    struct Guard final
    {
        LUDUS_INLINE ~Guard() noexcept
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = true;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities capabilities;
    if (rhi::GetRayCapabilities(device, capabilities) == S::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Native ray queries are unavailable");
    }
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.EnableGpuPreview(shaders::renderer_gpu_preview::Compute(),
                                      shaders::renderer_gpu_preview_image::Vertex(),
                                      shaders::renderer_gpu_preview_image::Fragment(),
                                      {usize{32} * 1024 * 1024, usize{32} * 1024 * 1024, 1}) == S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::MaterialProgram program;
    S status = renderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                          shaders::renderer_lit::Fragment(),
                                          shaders::renderer_lit_shadow::Fragment(),
                                          program);
    const uint64 beginning = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(program);
    }
    REQUIRE(status == S::Ready);
    constexpr usize CORNER_COUNT = 3;
    const StaticArray<math::Vector3, CORNER_COUNT> positions{{{-1, -1, .25F}, {1, -1, .25F}, {0, 1, .25F}}};
    const StaticArray<uint32, CORNER_COUNT> indices{{0, 2, 1}};
    rr::Mesh mesh;
    const StaticArray<math::Vector3, CORNER_COUNT> normals{{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}}};
    rr::MeshDescription geometry{positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    geometry.Normals = normals.GetData();
    REQUIRE(renderer.CreateMesh(geometry, mesh) == S::Ready);
    rr::LitMaterialDescription material;
    material.Emission = {1, 0, 0};
    material.Metallic = 1;
    material.Surface.Tint = {0, 0, 0, 0};
    material.Surface.Alpha = rr::MaterialAlpha::Masked;
    material.Surface.Tint.W = 0;
    rr::LightSelection selection;
    rr::MaterialVersion masked;
    rr::MaterialVersion opaque;
    REQUIRE(renderer.CreateLitMaterial(program, material, masked, selection) == S::Ready);
    material.Emission = {0, 1, 0};
    material.Surface.Alpha = rr::MaterialAlpha::Opaque;
    material.Surface.Tint.W = 1;
    REQUIRE(renderer.CreateLitMaterial(program, material, opaque, selection) == S::Ready);
    constexpr usize ITEM_COUNT = 2;
    StaticArray<rr::SceneItem, ITEM_COUNT> items{};
    items[0].SourceId = 1;
    items[0].Geometry = mesh;
    items[0].Surface = masked;
    items[1].SourceId = 2;
    items[1].Geometry = mesh;
    items[1].Surface = opaque;
    items[1].Transform.Translation.Z = .5F;
    rr::Snapshot snapshot;
    REQUIRE(renderer.CreateSnapshot(items.GetData(), items.GetSize(), snapshot) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    capture.Width = 1;
    capture.Height = 1;
    capture.TargetSamples = 1;
    capture.MaxDepth = 1;
    capture.OrthographicCamera = true;
    capture.CenterRays = true;
    rr::GpuPreview preview;
    REQUIRE(BeginPreview(renderer, snapshot, capture, preview) == S::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(renderer.AdvanceGpuPreview(preview, surface, completion) == S::Ready);
    WaitPreview(renderer, preview, 1);
    rr::GpuPreviewFrame frame;
    rr::GpuPreviewImage image;
    REQUIRE(renderer.AcquireGpuPreviewFrame(preview, frame, image) == S::Ready);
    constexpr usize PIXEL_BYTES = 4;
    StaticArray<uint8, PIXEL_BYTES> pixel{};
    ReadImage(device, image, pixel.GetData(), pixel.GetSize());
    CHECK(pixel[0] == 0);
    CHECK(pixel[1] == Display(1));
    CHECK(pixel[2] == 0);
    REQUIRE(renderer.Release(frame) == S::Ready);
    REQUIRE(renderer.Release(preview) == S::Ready);
}

namespace
{
using namespace ludus::graphics::renderer::testing;
/// The flat, output and shadow programs a renderer initializes with: the LUSL recipes or their Slang originals.
struct OutputPrograms final
{
    rhi::RasterShaderDescription FlatVertex{};
    rhi::RasterShaderDescription FlatFragment{};
    rhi::RasterShaderDescription OutputVertex{};
    rhi::RasterShaderDescription OutputFragment{};
    rhi::RasterShaderDescription ShadowFragment{};
};

OutputPrograms GetLuslOutputPrograms() noexcept
{
    return {shaders::renderer_flat::Vertex(),
            shaders::renderer_flat::Fragment(),
            shaders::renderer_output::Vertex(),
            shaders::renderer_output::Fragment(),
            shaders::renderer_shadow::Fragment()};
}

OutputPrograms GetSlangOutputPrograms() noexcept
{
    return {shaders::baseline_renderer_flat::Vertex(),
            shaders::baseline_renderer_flat::Fragment(),
            shaders::baseline_renderer_output::Vertex(),
            shaders::baseline_renderer_output::Fragment(),
            shaders::baseline_renderer_shadow::Fragment()};
}

void InitializeOutputRenderer(rr::Renderer& outRenderer, rhi::DeviceHandle device, const OutputPrograms& programs)
{
    REQUIRE(outRenderer.Initialize(device, programs.FlatVertex, programs.FlatFragment) == S::Ready);
    REQUIRE(outRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                        shaders::renderer_composite::Fragment()) == S::Ready);
    REQUIRE(outRenderer.InitializeLighting(programs.OutputVertex, programs.OutputFragment, programs.ShadowFragment) ==
            S::Ready);
}

/// A white triangle whose hypotenuse crosses the image diagonally, over an uncovered backdrop.
struct EdgeScene final
{
    rr::Mesh Mesh{};
    rr::Snapshot World{};
};

void BuildEdgeScene(rr::Renderer& inoutRenderer, EdgeScene& outScene)
{
    constexpr float32 TRIANGLE_DEPTH = .5F;
    const math::Vector3 positions[]{{-1, -1, TRIANGLE_DEPTH}, {1, -1, TRIANGLE_DEPTH}, {-1, 1, TRIANGLE_DEPTH}};
    const uint32 indices[]{0, 1, 2};
    REQUIRE(inoutRenderer.CreateMesh({positions, 3, indices, 3}, outScene.Mesh) == S::Ready);
    rr::SceneItem item;
    item.Geometry = outScene.Mesh;
    item.SourceId = 1;
    // Above one, so the tone curves and the sRGB encode each change the covered pixels.
    item.Material.Color = {1, .6F, .3F, 1};
    REQUIRE(inoutRenderer.CreateSnapshot(&item, 1, outScene.World) == S::Ready);
}

/// The display options one parity image is drawn with.
struct OutputOptions final
{
    rr::SpatialAntialiasing Antialiasing = rr::SpatialAntialiasing::Off;
    rr::ToneCurve Curve = rr::ToneCurve::Reinhard;
    rr::ViewportColorMode ColorMode = rr::ViewportColorMode::Linear8;
    bool HasBackdrop = false;
};

constexpr uint32 OUTPUT_EXTENT = 32;
constexpr usize OUTPUT_CHANNELS = 4;
constexpr usize OUTPUT_IMAGE_BYTES = usize{OUTPUT_EXTENT} * OUTPUT_EXTENT * OUTPUT_CHANNELS;
constexpr float32 OUTPUT_EXPOSURE = 2;

void RenderEdgeScene(rr::Renderer& inoutRenderer,
                     rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     const EdgeScene& scene,
                     const OutputOptions& options,
                     uint8 (&outPixels)[OUTPUT_IMAGE_BYTES])
{
    rr::RasterViewport viewport;
    REQUIRE(viewport.Initialize(inoutRenderer,
                                device,
                                OUTPUT_EXTENT,
                                OUTPUT_EXTENT,
                                OUTPUT_EXPOSURE,
                                options.ColorMode,
                                false,
                                options.Curve,
                                options.HasBackdrop,
                                options.Antialiasing) == S::Ready);
    rr::ViewDescription camera;
    rr::ViewReport report;
    REQUIRE(viewport.Update(scene.World, camera, report) == S::Ready);
    rhi::SubmissionToken producer;
    REQUIRE(viewport.Render(surface, producer) == S::Ready);
    rr::ViewportFrame frame;
    rr::ViewportImage image;
    const uint64 timeout = time::NowTicks();
    S status = S::Pending;
    do
    {
        status = viewport.Acquire(frame, image);
    } while (status == S::Pending && time::NowTicks() - timeout < 10 * time::NANOSECONDS_PER_SECOND);
    REQUIRE(status == S::Ready);
    ReadImage(device, {image.Texture, image.Producer, OUTPUT_EXTENT, OUTPUT_EXTENT, 0}, outPixels, OUTPUT_IMAGE_BYTES);
    REQUIRE(viewport.Release(frame) == S::Ready);
    viewport.Reset();
}
} // namespace

TEST_CASE("The LUSL output recipe renders its Slang original's pixels", "[renderer][gpu][viewport][lusl]")
{
    // LUSL L5d wave 2: the viewport's display pass drawn by renderer_output (with renderer_flat) and by their Slang
    // originals (shaders/renderer_output.slang, renderer_flat.slang) on one device, for every antialiasing mode, tone
    // curve, colour mode and backdrop; every byte must match. With LUDUS_RENDERER_BENCHMARK set it also times the two
    // programs A/B in 1080p Balanced frames.
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = IsRecipeBenchmark();
    const uint32 extent = IsRecipeBenchmark() == true ? 1920 : OUTPUT_EXTENT;
    const uint32 height = IsRecipeBenchmark() == true ? 1080 : OUTPUT_EXTENT;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = extent, .Height = height }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer lusl;
    rr::Renderer slang;
    InitializeOutputRenderer(lusl, device, GetLuslOutputPrograms());
    InitializeOutputRenderer(slang, device, GetSlangOutputPrograms());
    EdgeScene luslScene;
    EdgeScene slangScene;
    BuildEdgeScene(lusl, luslScene);
    BuildEdgeScene(slang, slangScene);
    usize cases = 0;
    usize distinctFromOff = 0;
    for (const rr::SpatialAntialiasing antialiasing :
         {rr::SpatialAntialiasing::Off, rr::SpatialAntialiasing::Fast, rr::SpatialAntialiasing::Balanced})
    {
        for (const rr::ToneCurve curve : {rr::ToneCurve::Reinhard, rr::ToneCurve::PbrNeutral})
        {
            for (const rr::ViewportColorMode mode : {rr::ViewportColorMode::Linear8, rr::ViewportColorMode::PreferHdr})
            {
                for (const bool hasBackdrop : {false, true})
                {
                    const OutputOptions options
                    {
                        .Antialiasing = antialiasing,
                        .Curve = curve,
                        .ColorMode = mode,
                        .HasBackdrop = hasBackdrop,
                    };
                    CAPTURE(static_cast<uint32>(antialiasing),
                            static_cast<uint32>(curve),
                            static_cast<uint32>(mode),
                            hasBackdrop);
                    uint8 luslPixels[OUTPUT_IMAGE_BYTES];
                    uint8 slangPixels[OUTPUT_IMAGE_BYTES];
                    RenderEdgeScene(lusl, device, surface, luslScene, options, luslPixels);
                    RenderEdgeScene(slang, device, surface, slangScene, options, slangPixels);
                    CHECK(std::memcmp(luslPixels, slangPixels, OUTPUT_IMAGE_BYTES) == 0);
                    // Equality is not vacuous: the covered corner and, with the backdrop, the uncovered one are lit.
                    CHECK(luslPixels[(usize{OUTPUT_EXTENT - 2} * OUTPUT_EXTENT + 1) * OUTPUT_CHANNELS] > 0);
                    if (hasBackdrop == true)
                    {
                        CHECK(luslPixels[(usize{1} * OUTPUT_EXTENT + OUTPUT_EXTENT - 2) * OUTPUT_CHANNELS] > 0);
                    }
                    if (antialiasing != rr::SpatialAntialiasing::Off)
                    {
                        uint8 offPixels[OUTPUT_IMAGE_BYTES];
                        OutputOptions off = options;
                        off.Antialiasing = rr::SpatialAntialiasing::Off;
                        RenderEdgeScene(lusl, device, surface, luslScene, off, offPixels);
                        distinctFromOff += std::memcmp(luslPixels, offPixels, OUTPUT_IMAGE_BYTES) != 0 ? 1 : 0;
                    }
                    ++cases;
                }
            }
        }
    }
    // The antialiased cases reach the edge search, so the port's FXAA path is compared too.
    CHECK(cases == 24);
    CHECK(distinctFromOff == 16);

    if (IsRecipeBenchmark() == false)
    {
        return;
    }
    StaticArray<rr::RasterViewport, RECIPE_AB_VARIANTS> viewports;
    StaticArray<rr::Renderer*, RECIPE_AB_VARIANTS> renderers{};
    StaticArray<const EdgeScene*, RECIPE_AB_VARIANTS> scenes{};
    renderers[RECIPE_AB_SLANG] = &slang;
    renderers[RECIPE_AB_LUSL] = &lusl;
    scenes[RECIPE_AB_SLANG] = &slangScene;
    scenes[RECIPE_AB_LUSL] = &luslScene;
    for (usize variant = 0; variant < RECIPE_AB_VARIANTS; ++variant)
    {
        REQUIRE(viewports[variant].Initialize(*renderers[variant],
                                              device,
                                              extent,
                                              height,
                                              OUTPUT_EXPOSURE,
                                              rr::ViewportColorMode::Linear8,
                                              false,
                                              rr::ToneCurve::PbrNeutral,
                                              true,
                                              rr::SpatialAntialiasing::Balanced) == S::Ready);
        rr::ViewDescription camera;
        rr::ViewReport report;
        REQUIRE(viewports[variant].Update(scenes[variant]->World, camera, report) == S::Ready);
    }
    RunRecipeAbTiming(device, "output_balanced", extent, height, [&](usize variant) {
        rhi::SubmissionToken producer;
        REQUIRE(viewports[variant].Render(surface, producer) == S::Ready);
        rr::ViewportFrame frame;
        rr::ViewportImage image;
        S status = S::Pending;
        while (status == S::Pending)
        {
            status = viewports[variant].Acquire(frame, image);
        }
        REQUIRE(status == S::Ready);
        REQUIRE(viewports[variant].Release(frame) == S::Ready);
    });
    for (rr::RasterViewport& viewport : viewports)
    {
        viewport.Reset();
    }
}

namespace
{
constexpr uint32 IMAGE_PARITY_WIDTH = 8;
constexpr uint32 IMAGE_PARITY_HEIGHT = 4;
constexpr usize IMAGE_PARITY_PIXELS = usize{IMAGE_PARITY_WIDTH} * IMAGE_PARITY_HEIGHT;
constexpr usize IMAGE_PARITY_BYTES = IMAGE_PARITY_PIXELS * 4;
using ImageParityPixels = StaticArray<uint8, IMAGE_PARITY_BYTES>;

/// Poll `handle` until it leaves Pending; true when it became Ready.
template <typename Handle>
bool AwaitImageParity(rhi::DeviceHandle device, Handle handle)
{
    const uint64 start = time::NowTicks();
    S status = rhi::GetStatus(device, handle);
    while (status == S::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = rhi::GetStatus(device, handle);
    }
    return status == S::Ready;
}

/// Draw the GPU preview's image pass with `vertex` and `fragment` over a fixed colour buffer, with the given
/// parameters (width, height, ToneMap exposure, one for PBR Neutral), as the renderer binds it (gpu_preview_services.h,
/// GPU_IMAGE_BINDINGS), and read the RGBA8 target back.
ImageParityPixels DrawGpuPreviewImage(rhi::DeviceHandle device,
                                      rhi::SurfaceHandle surface,
                                      const rhi::RasterShaderDescription& vertex,
                                      const rhi::RasterShaderDescription& fragment,
                                      math::Vector4 parameters)
{
    // Radiance across the curves' ranges, a negative-alpha pixel the pass shows in magenta, and dark values below the
    // sRGB linear segment.
    StaticArray<math::Vector4, IMAGE_PARITY_PIXELS> colors{};
    for (usize pixel = 0; pixel < IMAGE_PARITY_PIXELS; ++pixel)
    {
        const float32 step = static_cast<float32>(pixel);
        colors[pixel] = {.0005F * step * step, .1F * step, 4 - .12F * step, 1};
    }
    colors[5].W = -1;
    rhi::RasterShaderHandle vertexShader;
    rhi::RasterShaderHandle fragmentShader;
    REQUIRE(rhi::CreateRasterShader(device, vertex, vertexShader) != S::InvalidDescription);
    REQUIRE(rhi::CreateRasterShader(device, fragment, fragmentShader) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, vertexShader) == true);
    REQUIRE(AwaitImageParity(device, fragmentShader) == true);
    const rhi::RasterBinding layoutBindings[]{
        {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, sizeof(math::Vector4)},
        {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Fragment, sizeof(math::Vector4)}};
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, {layoutBindings, 2}, layout) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, layout) == true);
    rhi::BufferHandle uniform;
    rhi::BufferHandle colorBuffer;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Uniform, sizeof(parameters)},
                              {reinterpret_cast<const uint8*>(&parameters), sizeof(parameters)},
                              uniform) != S::InvalidDescription);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Storage, sizeof(colors)},
                              {reinterpret_cast<const uint8*>(colors.GetData()), sizeof(colors)},
                              colorBuffer) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, uniform) == true);
    REQUIRE(AwaitImageParity(device, colorBuffer) == true);
    const rhi::RasterBindingResource values[]{{0, uniform, 0, sizeof(math::Vector4)},
                                              {1, colorBuffer, 0, sizeof(colors)}};
    rhi::BindingSetHandle bindings;
    REQUIRE(rhi::CreateBindingSet(device, layout, {values, 2}, bindings) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, bindings) == true);
    const math::Vector2 quad[]{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rhi::BufferHandle vertices;
    rhi::BufferHandle indexBuffer;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Vertex, sizeof(quad)},
                              {reinterpret_cast<const uint8*>(quad), sizeof(quad)},
                              vertices) != S::InvalidDescription);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Index32, sizeof(indices)},
                              {reinterpret_cast<const uint8*>(indices), sizeof(indices)},
                              indexBuffer) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, vertices) == true);
    REQUIRE(AwaitImageParity(device, indexBuffer) == true);
    const rhi::RasterVertexStream streams[]{{sizeof(math::Vector2), false}};
    const rhi::RasterVertexAttribute attributes[]{{0, 0, 0, rhi::RasterVertexFormat::Float2}};
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(
        rhi::CreateRasterPipeline(
            device,
            {vertexShader, fragmentShader, layout, streams, attributes, false, false, rhi::RasterTarget::Rgba8Unorm},
            pipeline) != S::InvalidDescription);
    REQUIRE(AwaitImageParity(device, pipeline) == true);
    rhi::TextureHandle target;
    REQUIRE(rhi::CreateTexture(device,
                               {IMAGE_PARITY_WIDTH, IMAGE_PARITY_HEIGHT, rhi::RasterFormat::Rgba8Unorm, true},
                               {},
                               target) == S::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = target;
    const rhi::RasterVertexSlice slices[]{{vertices, 0, sizeof(quad)}};
    rhi::RasterDraw draw;
    draw.Pipeline = pipeline;
    draw.Bindings = bindings;
    draw.Vertices = {slices, 1};
    draw.Indices = indexBuffer;
    draw.IndexCount = 6;
    draw.VertexCount = 4;
    REQUIRE(rhi::BeginRasterPass(device, pass) == S::Ready);
    REQUIRE(rhi::DrawIndexed(device, draw) == S::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device, completion) == S::Ready);
    rhi::ReadbackTicket readback;
    const S requested = rhi::RequestTextureReadback(device,
                                                    target,
                                                    {0, 0, 0, IMAGE_PARITY_WIDTH, IMAGE_PARITY_HEIGHT},
                                                    usize{IMAGE_PARITY_WIDTH} * 4,
                                                    readback);
    REQUIRE((requested == S::Ready || requested == S::Pending));
    REQUIRE(AwaitImageParity(device, completion) == true);
    REQUIRE(AwaitImageParity(device, readback) == true);
    ImageParityPixels pixels{};
    REQUIRE(rhi::CopyReadback(device, readback, pixels.GetData(), pixels.GetSize()) == S::Ready);
    static_cast<void>(rhi::Release(device, readback));
    static_cast<void>(rhi::Destroy(device, uniform));
    static_cast<void>(rhi::Destroy(device, colorBuffer));
    static_cast<void>(rhi::Destroy(device, vertices));
    static_cast<void>(rhi::Destroy(device, indexBuffer));
    static_cast<void>(rhi::Destroy(device, target));
    static_cast<void>(rhi::Destroy(device, pipeline));
    static_cast<void>(rhi::Destroy(device, bindings));
    static_cast<void>(rhi::Destroy(device, layout));
    static_cast<void>(rhi::Destroy(device, fragmentShader));
    static_cast<void>(rhi::Destroy(device, vertexShader));
    return pixels;
}
} // namespace

TEST_CASE("The LUSL GPU preview image recipe renders its Slang original's pixels", "[renderer][gpu][gpu-preview][lusl]")
{
    // LUSL L5d wave 2: the image pass of renderer_gpu_preview_image.lusl and of its Slang original
    // (shaders/renderer_gpu_preview_image.slang) on one device, in each of its three display modes; every byte must
    // match. The colours stay finite: the original's isfinite guard may fold away under Metal's fast math, where the
    // port tests the bits (IsFiniteBits).
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                        { .Width = IMAGE_PARITY_WIDTH, .Height = IMAGE_PARITY_HEIGHT },
                                                        description,
                                                        device,
                                                        surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    constexpr float32 EXPOSURE = 1.3F;
    const math::Vector4 modes[]{{IMAGE_PARITY_WIDTH, IMAGE_PARITY_HEIGHT, 0, 0},
                                {IMAGE_PARITY_WIDTH, IMAGE_PARITY_HEIGHT, EXPOSURE, 0},
                                {IMAGE_PARITY_WIDTH, IMAGE_PARITY_HEIGHT, EXPOSURE, 1}};
    ImageParityPixels previous{};
    for (usize mode = 0; mode < 3; ++mode)
    {
        CAPTURE(mode);
        const ImageParityPixels lusl = DrawGpuPreviewImage(device,
                                                           surface,
                                                           shaders::renderer_gpu_preview_image::Vertex(),
                                                           shaders::renderer_gpu_preview_image::Fragment(),
                                                           modes[mode]);
        const ImageParityPixels slang = DrawGpuPreviewImage(device,
                                                            surface,
                                                            shaders::baseline_renderer_gpu_preview_image::Vertex(),
                                                            shaders::baseline_renderer_gpu_preview_image::Fragment(),
                                                            modes[mode]);
        CHECK(std::memcmp(lusl.GetData(), slang.GetData(), IMAGE_PARITY_BYTES) == 0);
        // Equality is not vacuous: the invalid pixel shows magenta, and each mode changes the image.
        const usize invalid = usize{5} * 4;
        CHECK(lusl[invalid] == 255);
        CHECK(lusl[invalid + 1] == 0);
        CHECK(lusl[invalid + 2] == 255);
        if (mode > 0)
        {
            CHECK(std::memcmp(lusl.GetData(), previous.GetData(), IMAGE_PARITY_BYTES) != 0);
        }
        previous = lusl;
    }
}

namespace
{
namespace thin = ludus::graphics::renderer::testing;

/// The display output holds eight bits after an exposure of at most 1e4, so one micrometre wire is too dim to measure.
/// Wires this far apart add up without shadowing each other and stay within micrometres of the origin's precision.
constexpr usize PREVIEW_WIRES_PER_AXIS = 32;
constexpr usize PREVIEW_WIRE_COUNT = PREVIEW_WIRES_PER_AXIS * PREVIEW_WIRES_PER_AXIS;
constexpr float32 PREVIEW_WIRE_SPACING_WORLD = 1e-4F;
constexpr float32 PREVIEW_WIRE_RADIANCE = 10000;
constexpr float32 PREVIEW_EXPOSURE = 10000;
constexpr uint32 PREVIEW_THIN_EXTENT = 16;
constexpr usize PREVIEW_THIN_BYTES = usize{PREVIEW_THIN_EXTENT} * PREVIEW_THIN_EXTENT * 4;
constexpr usize PREVIEW_THIN_ITEM_COUNT = 3;
constexpr usize PREVIEW_BUDGET_BYTES = usize{64} * 1024 * 1024;

/// One mesh of quads, each with its own flat normal.
rr::Mesh CreateQuadMesh(rr::Renderer& inoutRenderer, const Array<thin::ThinEmitterQuad>& quads)
{
    Array<math::Vector3> positions;
    Array<math::Vector3> normals;
    Array<uint32> indices;
    for (const thin::ThinEmitterQuad& quad : quads)
    {
        const math::Vector3 crossWorld = math::Cross(quad[1] - quad[0], quad[3] - quad[0]);
        const uint32 first = static_cast<uint32>(positions.GetSize());
        for (const math::Vector3& cornerWorld : quad)
        {
            REQUIRE(positions.TryAdd(cornerWorld) == true);
            REQUIRE(normals.TryAdd(crossWorld / math::Length(crossWorld)) == true);
        }
        for (const uint32 corner : thin::THIN_EMITTER_TRIANGULATION)
        {
            REQUIRE(indices.TryAdd(first + corner) == true);
        }
    }
    rr::MeshDescription description{positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    description.Normals = normals.GetData();
    rr::Mesh mesh;
    S status = inoutRenderer.CreateMesh(description, mesh);
    status = WaitWhilePending(status, [&inoutRenderer, mesh]() { return inoutRenderer.GetStatus(mesh); });
    REQUIRE(status == S::Ready);
    return mesh;
}
/// Grey reflectance and one-sided emitted radiance of one item.
struct QuadMaterial final
{
    float32 Albedo = 0;
    float32 Radiance = 0;
};
/// A Diffuse item with one-sided emission.
rr::SceneItem CreateQuadItem(rr::Renderer& inoutRenderer,
                             rr::MaterialProgram program,
                             const Array<thin::ThinEmitterQuad>& quads,
                             const QuadMaterial& quadMaterial)
{
    rr::LitMaterialDescription material;
    material.Surface.Tint = {quadMaterial.Albedo, quadMaterial.Albedo, quadMaterial.Albedo, 1};
    material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    material.Emission = {quadMaterial.Radiance, quadMaterial.Radiance, quadMaterial.Radiance};
    material.IsEmissionTwoSided = false;
    rr::LightSelection selection;
    rr::SceneItem item;
    S status = inoutRenderer.CreateLitMaterial(program, material, item.Surface, selection);
    status = WaitWhilePending(status, [&inoutRenderer, &item]() { return inoutRenderer.GetStatus(item.Surface); });
    REQUIRE(status == S::Ready);
    item.Geometry = CreateQuadMesh(inoutRenderer, quads);
    return item;
}
/// The receiver, the optional grid of micrometre wires and the optional blocker at blockerDepthWorld. A blocker depth
/// of zero omits it.
rr::Snapshot CreateThinPreviewSnapshot(rr::Renderer& inoutRenderer,
                                       rr::MaterialProgram program,
                                       bool hasWires,
                                       float32 blockerDepthWorld)
{
    StaticArray<rr::SceneItem, PREVIEW_THIN_ITEM_COUNT> items{};
    usize count = 0;
    Array<thin::ThinEmitterQuad> quads;
    REQUIRE(quads.TryAdd(thin::MakeFacingSquare(thin::THIN_RECEIVER_HALF_EXTENT_WORLD,
                                                thin::THIN_RECEIVER_DISTANCE_WORLD)) == true);
    items[count++] = CreateQuadItem(inoutRenderer, program, quads, { .Albedo = 1 });
    if (hasWires == true)
    {
        quads.Clear();
        for (usize wire = 0; wire < PREVIEW_WIRE_COUNT; ++wire)
        {
            const usize column = wire % PREVIEW_WIRES_PER_AXIS;
            const usize row = wire / PREVIEW_WIRES_PER_AXIS;
            constexpr float32 CENTER = (static_cast<float32>(PREVIEW_WIRES_PER_AXIS) - 1) / 2;
            const math::Vector3 centerWorld{(static_cast<float32>(column) - CENTER) * PREVIEW_WIRE_SPACING_WORLD,
                                            (static_cast<float32>(row) - CENTER) * PREVIEW_WIRE_SPACING_WORLD,
                                            0};
            for (usize face = 0; face < thin::WIRE_FACE_COUNT; ++face)
            {
                thin::ThinEmitterQuad quad = thin::MakeWireFace(face, thin::ThinEmitterVariant::Thin);
                for (math::Vector3& cornerWorld : quad)
                {
                    cornerWorld = cornerWorld + centerWorld;
                }
                REQUIRE(quads.TryAdd(quad) == true);
            }
        }
        items[count++] = CreateQuadItem(inoutRenderer, program, quads, { .Radiance = PREVIEW_WIRE_RADIANCE });
    }
    if (blockerDepthWorld > 0)
    {
        quads.Clear();
        REQUIRE(quads.TryAdd(thin::MakeThinBlocker(blockerDepthWorld)) == true);
        items[count++] = CreateQuadItem(inoutRenderer, program, quads, {});
    }
    for (usize index = 0; index < count; ++index)
    {
        items[index].SourceId = index + 1;
    }
    rr::Snapshot snapshot;
    REQUIRE(inoutRenderer.CreateSnapshot(items.GetData(), count, snapshot) == S::Ready);
    for (usize index = 0; index < count; ++index)
    {
        static_cast<void>(inoutRenderer.Release(items[index].Surface));
        static_cast<void>(inoutRenderer.Release(items[index].Geometry));
    }
    return snapshot;
}
/// Mean linear radiance of a grey preview after its last sample. A failed pixel shows magenta and fails the case.
float64 MeasurePreview(rhi::DeviceHandle device,
                       rhi::SurfaceHandle surface,
                       rr::Renderer& inoutRenderer,
                       rr::Snapshot snapshot,
                       const rr::ReferenceCaptureDescription& capture)
{
    rr::GpuPreview preview;
    REQUIRE(BeginPreview(inoutRenderer, snapshot, capture, preview) == S::Ready);
    for (uint32 sample = 1; sample <= capture.TargetSamples; ++sample)
    {
        rhi::SubmissionToken token;
        REQUIRE(inoutRenderer.AdvanceGpuPreview(preview, surface, token) == S::Ready);
        WaitPreview(inoutRenderer, preview, sample);
    }
    rr::GpuPreviewFrame frame;
    rr::GpuPreviewImage image;
    REQUIRE(inoutRenderer.AcquireGpuPreviewFrame(preview, frame, image) == S::Ready);
    StaticArray<uint8, PREVIEW_THIN_BYTES> pixels{};
    ReadImage(device, image, pixels.GetData(), pixels.GetSize());
    REQUIRE(inoutRenderer.Release(frame) == S::Ready);
    REQUIRE(inoutRenderer.Release(preview) == S::Ready);
    float64 sum = 0;
    for (usize pixel = 0; pixel < PREVIEW_THIN_BYTES; pixel += 4)
    {
        REQUIRE(pixels[pixel] == pixels[pixel + 1]);
        REQUIRE(pixels[pixel] < 255);
        // Invert Display: sRGB, then Reinhard.
        const float64 encoded = static_cast<float64>(pixels[pixel]) / 255;
        const float64 display = encoded <= .04045 ? encoded / 12.92 : std::pow((encoded + .055) / 1.055, 2.4);
        sum += display / (1 - display) / static_cast<float64>(PREVIEW_EXPOSURE);
    }
    return sum / (static_cast<float64>(PREVIEW_THIN_EXTENT) * PREVIEW_THIN_EXTENT);
}
/// Mean radiance of the CPU oracle, which ends a ray toward a surface at the surface endpoint fraction.
float64
MeasureOracle(rr::Renderer& inoutRenderer, rr::Snapshot snapshot, const rr::ReferenceCaptureDescription& capture)
{
    rr::ReferenceCapture oracle;
    REQUIRE(inoutRenderer.BeginReferenceCapture(snapshot, capture, oracle) == S::Ready);
    const S status = WaitWhilePending(S::Pending, [&inoutRenderer, oracle]() {
        return inoutRenderer.AdvanceReferenceCapture(oracle);
    });
    REQUIRE(status == S::Ready);
    Array<rr::ReferencePixel> pixels;
    REQUIRE(pixels.TryResize(usize{capture.Width} * capture.Height) == true);
    REQUIRE(inoutRenderer.CopyReferencePixels(oracle, pixels.GetData(), pixels.GetSize()) == S::Ready);
    REQUIRE(inoutRenderer.Release(oracle) == S::Ready);
    float64 sum = 0;
    for (const rr::ReferencePixel& pixel : pixels)
    {
        sum += static_cast<float64>(pixel.Radiance.X);
    }
    return sum / static_cast<float64>(pixels.GetSize());
}
/// Compare a grid of thin wires with the CPU oracle, then check both nearby blockers, with one traversal.
void CheckThinEmitterPreview(bool isNativeTraversal)
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = isNativeTraversal;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities rayCapabilities;
    if (isNativeTraversal == true && rhi::GetRayCapabilities(device, rayCapabilities) == S::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the software traversal "
             "case covers the shared transport");
    }
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    S status = renderer.EnableGpuPreview(isNativeTraversal == true ? shaders::renderer_gpu_preview::Compute()
                                                                   : shaders::renderer_gpu_preview_software::Compute(),
                                         shaders::renderer_gpu_preview_image::Vertex(),
                                         shaders::renderer_gpu_preview_image::Fragment(),
                                         {PREVIEW_BUDGET_BYTES, PREVIEW_BUDGET_BYTES, PREVIEW_EXPOSURE});
    status = WaitWhilePending(status, [&renderer]() { return renderer.PollGpuPreview(); });
    REQUIRE(status == S::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    rr::MaterialProgram program;
    status = renderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                        shaders::renderer_lit::Fragment(),
                                        shaders::renderer_lit_shadow::Fragment(),
                                        program);
    status = WaitWhilePending(status, [&renderer, program]() { return renderer.GetStatus(program); });
    REQUIRE(status == S::Ready);
    // Parallel rays along +z over [-1, 1] squared start one metre past the wires, so they see only the receiver.
    rr::ReferenceCaptureDescription capture;
    capture.Width = PREVIEW_THIN_EXTENT;
    capture.Height = PREVIEW_THIN_EXTENT;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[2].Z = .25F;
    capture.WorldToClip.Columns[3].Z = -.25F;
    capture.TargetSamples = 512;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 4069;
    {
        rr::Snapshot snapshot = CreateThinPreviewSnapshot(renderer, program, true, 0);
        const float64 expected = MeasureOracle(renderer, snapshot, capture);
        REQUIRE(expected > 0);
        const float64 keptShare = MeasurePreview(device, surface, renderer, snapshot, capture) / expected;
        CAPTURE(expected, keptShare);
        constexpr float64 RELATIVE_TOLERANCE = 1e-2;
        CHECK(math::Abs(keptShare - 1) <= RELATIVE_TOLERANCE);
        REQUIRE(renderer.Release(snapshot) == S::Ready);
    }
    {
        rr::Snapshot snapshot = CreateThinPreviewSnapshot(renderer, program, true, thin::THIN_BLOCKER_DISTANCE_WORLD);
        CHECK(MeasurePreview(device, surface, renderer, snapshot, capture) == 0);
        REQUIRE(renderer.Release(snapshot) == S::Ready);
    }
    // A point light is no surface, so its ray still ends one representable step before it.
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Point;
    light.Intensity = 1e-3F;
    light.Range = 100;
    capture.Lights = &light;
    capture.LightCount = 1;
    capture.TargetSamples = 1;
    for (const bool hasBlocker : {false, true})
    {
        CAPTURE(hasBlocker);
        rr::Snapshot snapshot =
            CreateThinPreviewSnapshot(renderer,
                                      program,
                                      false,
                                      hasBlocker == true ? thin::POINT_LIGHT_BLOCKER_DISTANCE_WORLD : 0);
        const float64 mean = MeasurePreview(device, surface, renderer, snapshot, capture);
        CHECK((mean == 0) == hasBlocker);
        REQUIRE(renderer.Release(snapshot) == S::Ready);
    }
}
} // namespace

TEST_CASE("GPU preview keeps a micrometre-scale emitter's light and the shadows of nearby blockers",
          "[renderer][gpu][gpu-preview][reference-compute][thin-emitter]")
{
    CheckThinEmitterPreview(false);
}

TEST_CASE("GPU preview native rays keep a micrometre-scale emitter's light and the shadows of nearby blockers",
          "[renderer][gpu][gpu-preview][reference-compute][thin-emitter]")
{
    CheckThinEmitterPreview(true);
}
