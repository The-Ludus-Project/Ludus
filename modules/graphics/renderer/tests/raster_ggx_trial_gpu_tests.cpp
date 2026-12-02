#include "../src/internal/ggx_albedo_table.h"
#include "raster_ggx_trial_baseline.h"
#include "raster_ggx_trial_compensated.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/raster.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace internal = ludus::graphics::renderer::internal;
using Status = rhi::RasterStatus;
constexpr uint32 WIDTH_PIXELS = 1920;
constexpr uint32 HEIGHT_PIXELS = 1080;
constexpr usize WARMUP_COUNT = 8;
constexpr usize FRAME_COUNT = 64;
constexpr usize TRIANGLE_VERTEX_COUNT = 3;
constexpr usize TABLE_BYTES = sizeof(internal::GgxAlbedoTable);
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000;
constexpr float64 FRAME_OVERHEAD_BUDGET_MS = 0.25;
constexpr usize P95_INDEX = (95 * FRAME_COUNT + 99) / 100 - 1;
constexpr usize VARIANT_COUNT = 2;
using Durations = StaticArray<float64, FRAME_COUNT>;

struct RhiSession final
{
    ~RhiSession()
    {
        rhi::Shutdown();
    }
};

template <typename Handle>
void WaitForResource(rhi::DeviceHandle device, Handle handle, Status status)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == Status::Ready);
}

struct TrialPipeline final
{
    rhi::RasterPipelineHandle Pipeline;
    rhi::BindingSetHandle Bindings;
};

TrialPipeline CreateTrialPipeline(rhi::DeviceHandle device,
                                  rhi::RasterShaderHandle vertex,
                                  const rhi::RasterShaderDescription& fragment,
                                  rhi::BufferHandle table)
{
    rhi::RasterShaderHandle fragmentHandle;
    const Status fragmentStatus = rhi::CreateRasterShader(device, fragment, fragmentHandle);
    WaitForResource(device, fragmentHandle, fragmentStatus);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, fragment.Bindings, layout) == Status::Ready);
    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = table, .Size = TABLE_BYTES };
    const BorrowedView<const rhi::RasterBindingResource> resources =
        fragment.Bindings.IsEmpty() == true ? BorrowedView<const rhi::RasterBindingResource>{}
                                            : BorrowedView<const rhi::RasterBindingResource>{&resource, 1};
    TrialPipeline result;
    REQUIRE(rhi::CreateBindingSet(device, layout, resources, result.Bindings) == Status::Ready);
    const rhi::RasterPipelineDescription description
    {
        .Vertex = vertex,
        .Fragment = fragmentHandle,
        .Layout = layout,
        .Streams = {},
        .Attributes = {},
        .Target = rhi::RasterTarget::Rgba8Unorm,
    };
    const Status pipelineStatus = rhi::CreateRasterPipeline(device, description, result.Pipeline);
    WaitForResource(device, result.Pipeline, pipelineStatus);
    return result;
}

void MeasureFrame(rhi::DeviceHandle device,
                  rhi::SurfaceHandle surface,
                  rhi::TextureHandle target,
                  const rhi::RasterDraw& draw,
                  float64& outFrameMilliseconds,
                  float64& outPassMilliseconds)
{
    REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
    const Status passCounter = rhi::ArmGpuPassTimings(device);
    REQUIRE((passCounter == Status::Ready || passCounter == Status::Unsupported));
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    constexpr char SCOPE_NAME[] = "GGX trial raster";
    rhi::GpuScopeDescription scope;
    REQUIRE(rhi::MakeGpuScope(1, {SCOPE_NAME, sizeof(SCOPE_NAME) - 1}, scope) == true);
    REQUIRE(rhi::BeginGpuScope(device, scope) == Status::Ready);
    REQUIRE(rhi::BeginRasterPass(device, { .Color = target }) == Status::Ready);
    REQUIRE(rhi::DrawIndexed(device, draw) == Status::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device, completion) == Status::Ready);
    WaitForResource(device, completion, rhi::GetStatus(device, completion));
    rhi::GpuTiming frame;
    REQUIRE(rhi::GetGpuTiming(device, frame) == Status::Ready);
    REQUIRE(frame.State == rhi::GpuTimingState::Available);
    outFrameMilliseconds = frame.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND;
    outPassMilliseconds = 0;
    if (passCounter == Status::Ready)
    {
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(device, timings) == Status::Ready);
        if (timings.State == rhi::GpuTimingState::Available && timings.Count == 1 &&
            timings.Passes[0].Timing.State == rhi::GpuTimingState::Available)
        {
            outPassMilliseconds = timings.Passes[0].Timing.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND;
        }
    }
}
using LinearPixel = StaticArray<uint8, 4>;

LinearPixel ReadCenterPixel(rhi::DeviceHandle device, rhi::TextureHandle target)
{
    constexpr uint32 SAMPLE_COLUMN = WIDTH_PIXELS * 3 / 4;
    const rhi::TextureRegion center{ .X = SAMPLE_COLUMN, .Y = HEIGHT_PIXELS / 2, .Width = 1, .Height = 1 };
    rhi::ReadbackTicket readback;
    const Status status = rhi::RequestTextureReadback(device, target, center, sizeof(LinearPixel), readback);
    WaitForResource(device, readback, status);
    LinearPixel pixel{};
    REQUIRE(rhi::CopyReadback(device, readback, reinterpret_cast<uint8*>(pixel.GetData()), sizeof(pixel)) ==
            Status::Ready);
    REQUIRE(rhi::Release(device, readback) == Status::Ready);
    return pixel;
}

} // namespace

TEST_CASE("Measure the rough-metal trial in an offscreen raster pass", "[.raster-ggx-trial-gpu]")
{
    const RhiSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH_PIXELS, .Height = HEIGHT_PIXELS }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No raster adapter for the GGX trial");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == Status::Ready);
    rhi::BufferHandle table;
    const Status tableStatus =
        rhi::CreateBuffer(device,
                          { .Role = rhi::BufferRole::Storage, .Size = TABLE_BYTES },
                          {reinterpret_cast<const uint8*>(internal::GGX_ALBEDO_TABLE.GetData()), TABLE_BYTES},
                          table);
    WaitForResource(device, table, tableStatus);

    rhi::RasterShaderHandle vertex;
    const Status vertexStatus =
        rhi::CreateRasterShader(device, ludus::shaders::raster_ggx_trial_baseline::Vertex(), vertex);
    WaitForResource(device, vertex, vertexStatus);
    const StaticArray<TrialPipeline, VARIANT_COUNT> pipelines{{
        CreateTrialPipeline(device, vertex, ludus::shaders::raster_ggx_trial_baseline::Fragment(), {}),
        CreateTrialPipeline(device, vertex, ludus::shaders::raster_ggx_trial_compensated::Fragment(), table),
    }};
    rhi::TextureHandle target;
    const Status textureStatus =
        rhi::CreateTexture(device, {WIDTH_PIXELS, HEIGHT_PIXELS, rhi::RasterFormat::Rgba8Unorm, true}, {}, target);
    WaitForResource(device, target, textureStatus);
    constexpr StaticArray<uint16, TRIANGLE_VERTEX_COUNT> INDICES{{0, 1, 2}};
    rhi::BufferHandle indexBuffer;
    REQUIRE(rhi::CreateBuffer(device,
                              { .Role = rhi::BufferRole::Index16, .Size = sizeof(INDICES) },
                              {reinterpret_cast<const uint8*>(INDICES.GetData()), sizeof(INDICES)},
                              indexBuffer) == Status::Ready);
    StaticArray<Durations, VARIANT_COUNT> frames{};
    StaticArray<Durations, VARIANT_COUNT> passes{};
    StaticArray<LinearPixel, VARIANT_COUNT> pixels{};
    for (usize sample = 0; sample < WARMUP_COUNT + FRAME_COUNT; ++sample)
    {
        for (usize order = 0; order < VARIANT_COUNT; ++order)
        {
            const usize variant = (sample + order) % VARIANT_COUNT;
            const rhi::RasterDraw draw
            {
                .Pipeline = pipelines[variant].Pipeline,
                .Bindings = pipelines[variant].Bindings,
                .Vertices = {},
                .Indices = indexBuffer,
                .IndexCount = TRIANGLE_VERTEX_COUNT,
                .VertexCount = TRIANGLE_VERTEX_COUNT,
            };
            float64 frameMilliseconds = 0;
            float64 passMilliseconds = 0;
            MeasureFrame(device, surface, target, draw, frameMilliseconds, passMilliseconds);
            if (sample == 0)
            {
                pixels[variant] = ReadCenterPixel(device, target);
            }
            if (sample >= WARMUP_COUNT)
            {
                frames[variant][sample - WARMUP_COUNT] = frameMilliseconds;
                passes[variant][sample - WARMUP_COUNT] = passMilliseconds;
            }
        }
    }
    for (usize variant = 0; variant < VARIANT_COUNT; ++variant)
    {
        std::sort(frames[variant].GetData(), frames[variant].GetData() + FRAME_COUNT);
        std::sort(passes[variant].GetData(), passes[variant].GetData() + FRAME_COUNT);
    }
    // The compensated sample must carry more energy in every channel. Opaque alpha checks both draws covered it.
    constexpr usize ALPHA_CHANNEL = 3;
    constexpr uint8 OPAQUE_ALPHA = 255;
    CHECK(pixels[0][ALPHA_CHANNEL] == OPAQUE_ALPHA);
    CHECK(pixels[1][ALPHA_CHANNEL] == OPAQUE_ALPHA);
    for (usize channel = 0; channel < ALPHA_CHANNEL; ++channel)
    {
        CHECK(pixels[0][channel] > 0);
        CHECK(pixels[1][channel] > pixels[0][channel]);
    }
    const float64 delta = frames[1][P95_INDEX] - frames[0][P95_INDEX];
    WARN(adapter.Name << " 1920x1080 linear RGBA8 offscreen, p95 frame " << frames[0][P95_INDEX] << " -> "
                      << frames[1][P95_INDEX] << " ms, p95 raster " << passes[0][P95_INDEX] << " -> "
                      << passes[1][P95_INDEX] << " ms (0 means unavailable), overhead " << delta << " ms against "
                      << FRAME_OVERHEAD_BUDGET_MS << " ms, compensation table " << TABLE_BYTES << " bytes");
}
