#include "../src/internal/ggx_albedo_table.h"
#include "../src/internal/ltc_table_data.h"
#include "anisotropic_ltc_trial.h"
#include "brush_ltc_0.h"
#include "brush_ltc_1.h"
#include "raster_ggx_trial_baseline.h"
#include "raster_ggx_trial_compensated.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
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
namespace brush = ludus::renderer_tests::brush;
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
                                  rhi::BufferHandle table,
                                  usize tableBytes)
{
    rhi::RasterShaderHandle fragmentHandle;
    const Status fragmentStatus = rhi::CreateRasterShader(device, fragment, fragmentHandle);
    WaitForResource(device, fragmentHandle, fragmentStatus);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, fragment.Bindings, layout) == Status::Ready);
    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = table, .Size = tableBytes };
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

struct TrialTiming
{
    float64 FrameMilliseconds = 0;
    float64 PassMilliseconds = 0;
};

TrialTiming MeasureFrame(rhi::DeviceHandle device,
                         rhi::SurfaceHandle surface,
                         rhi::TextureHandle target,
                         const rhi::RasterDraw& draw)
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
    TrialTiming measured;
    measured.FrameMilliseconds = frame.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND;
    if (passCounter == Status::Ready)
    {
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(device, timings) == Status::Ready);
        if (timings.State == rhi::GpuTimingState::Available && timings.Count == 1 &&
            timings.Passes[0].Timing.State == rhi::GpuTimingState::Available)
        {
            measured.PassMilliseconds = timings.Passes[0].Timing.DurationNanoseconds / NANOSECONDS_PER_MILLISECOND;
        }
    }
    return measured;
}
using LinearPixel = StaticArray<uint8, 4>;

LinearPixel ReadTrialPixel(rhi::DeviceHandle device, rhi::TextureHandle target, uint32 column)
{
    const rhi::TextureRegion center{ .X = column, .Y = HEIGHT_PIXELS / 2, .Width = 1, .Height = 1 };
    rhi::ReadbackTicket readback;
    const Status status = rhi::RequestTextureReadback(device, target, center, sizeof(LinearPixel), readback);
    WaitForResource(device, readback, status);
    LinearPixel pixel{};
    REQUIRE(rhi::CopyReadback(device, readback, reinterpret_cast<uint8*>(pixel.GetData()), sizeof(pixel)) ==
            Status::Ready);
    REQUIRE(rhi::Release(device, readback) == Status::Ready);
    return pixel;
}

constexpr usize PROBE_COUNT = brush::VIEW_COUNT * brush::BRUSH_COUNT;
constexpr uint32 STRIPE_WIDTH = WIDTH_PIXELS / PROBE_COUNT;
static_assert(STRIPE_WIDTH * PROBE_COUNT == WIDTH_PIXELS);
constexpr float64 UNORM_SCALE = 255;

void PackBrushTable(const brush::Table& table, Array<internal::LtcTableEntry>& outWords)
{
    constexpr usize HEADER_WORDS = 3;
    constexpr usize FIRST_PROBE = internal::LTC_TABLE_ENTRY_COUNT + HEADER_WORDS;
    constexpr usize FIRST_CELL = FIRST_PROBE + PROBE_COUNT;
    REQUIRE(outWords.TryAddRange({internal::LTC_TABLE.GetData(), internal::LTC_TABLE_ENTRY_COUNT}) == true);
    outWords.Add({brush::LEFT, brush::RIGHT, brush::HALF_HEIGHT, brush::ROUGHNESS});
    outWords.Add({float32(1 / math::DegreesToRadians(brush::BRUSH_STEP)),
                  float32(1 / math::DegreesToRadians(brush::VIEW_STEP)),
                  float32(brush::BRUSH_COLUMNS),
                  float32(FIRST_CELL)});
    outWords.Add({float32(STRIPE_WIDTH), float32(FIRST_PROBE), float32(UNORM_SCALE), 0});
    for (const float64 view : brush::VIEWS)
    {
        const float64 theta = math::DegreesToRadians(view);
        for (const brush::Brush sample : brush::BRUSHES)
        {
            const float32 sign = sample.IsMirrored == true ? -1.0F : 1.0F;
            outWords.Add({float32(math::Sin(theta)),
                          float32(math::Cos(theta)),
                          float32(math::DegreesToRadians(sample.Degrees)),
                          sample.IsEqual == true ? 0.0F : sign});
        }
    }
    for (const brush::Cell& cell : table)
    {
        outWords.Add({cell.Shape.X, cell.Shape.Y, cell.Shape.Z, cell.Shape.W});
        outWords.Add({cell.OffsetAndNorm.X, cell.OffsetAndNorm.Y, 0, 0});
    }
}

void CheckBrushPixels(rhi::DeviceHandle device, rhi::TextureHandle target, const brush::Table& table, bool shouldUseFit)
{
    uint32 column = STRIPE_WIDTH / 2;
    for (const float64 view : brush::VIEWS)
    {
        for (const brush::Brush sample : brush::BRUSHES)
        {
            const LinearPixel pixel = ReadTrialPixel(device, target, column);
            const float64 value = (float64(pixel[0]) + float64(pixel[1]) / UNORM_SCALE) / UNORM_SCALE;
            const float64 expected = brush::Predict(table, sample, view, shouldUseFit);
            CAPTURE(view, sample.Degrees, sample.IsMirrored, sample.IsEqual, shouldUseFit, value, expected);
            CHECK(pixel[3] == 255);
            CHECK(math::Abs(value - expected) < 0.00002);
            SUCCEED("raster " << shouldUseFit << " " << column << " " << value << " " << expected);
            column += STRIPE_WIDTH;
        }
    }
}

void MeasureTrial(bool isBrush)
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
        SKIP("[capability-unavailable:portable-raster] No raster adapter for the GGX trial");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == Status::Ready);
    const uint64 start = time::NowTicks();
    const brush::Table fit = isBrush == true ? brush::FitTable() : brush::Table{};
    const uint64 fitted = time::NowTicks();
    Array<internal::LtcTableEntry> words;
    if (isBrush == true)
    {
        PackBrushTable(fit, words);
    }
    const uint64 packed = time::NowTicks();
    const usize tableBytes = isBrush == true ? words.GetSize() * sizeof(internal::LtcTableEntry) : TABLE_BYTES;
    const uint8* bytes = isBrush == true ? reinterpret_cast<const uint8*>(words.GetData())
                                         : reinterpret_cast<const uint8*>(internal::GGX_ALBEDO_TABLE.GetData());
    rhi::BufferHandle table;
    const Status tableStatus =
        rhi::CreateBuffer(device, { .Role = rhi::BufferRole::Storage, .Size = tableBytes }, {bytes, tableBytes}, table);
    WaitForResource(device, table, tableStatus);
    const uint64 uploaded = time::NowTicks();
    namespace shaders = ludus::shaders;
    rhi::RasterShaderHandle vertex;
    const Status vertexStatus = rhi::CreateRasterShader(device,
                                                        isBrush == true ? shaders::brush_ltc_0::Vertex()
                                                                        : shaders::raster_ggx_trial_baseline::Vertex(),
                                                        vertex);
    WaitForResource(device, vertex, vertexStatus);
    const uint64 vertexReady = time::NowTicks();
    const TrialPipeline baseline =
        isBrush == true
            ? CreateTrialPipeline(device, vertex, shaders::brush_ltc_0::Fragment(), table, tableBytes)
            : CreateTrialPipeline(device, vertex, shaders::raster_ggx_trial_baseline::Fragment(), {}, TABLE_BYTES);
    const uint64 ready = time::NowTicks();
    const TrialPipeline candidate = CreateTrialPipeline(
        device,
        vertex,
        isBrush == true ? shaders::brush_ltc_1::Fragment() : shaders::raster_ggx_trial_compensated::Fragment(),
        table,
        tableBytes);
    const StaticArray<TrialPipeline, VARIANT_COUNT> pipelines{{baseline, candidate}};
    if (isBrush == true)
    {
        const uint64 candidateReady = time::NowTicks();
        WARN("Brush LTC bytes " << sizeof(fit) << ", fit / pack / upload / vertex / baseline / candidate ns "
                                << fitted - start << " / " << packed - fitted << " / " << uploaded - packed << " / "
                                << vertexReady - uploaded << " / " << ready - vertexReady << " / "
                                << candidateReady - ready);
    }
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
            const TrialTiming measured = MeasureFrame(device, surface, target, draw);
            if (sample == 0)
            {
                if (isBrush == true)
                {
                    CheckBrushPixels(device, target, fit, variant == 1);
                }
                else
                {
                    pixels[variant] = ReadTrialPixel(device, target, WIDTH_PIXELS * 3 / 4);
                }
            }
            if (sample >= WARMUP_COUNT)
            {
                frames[variant][sample - WARMUP_COUNT] = measured.FrameMilliseconds;
                passes[variant][sample - WARMUP_COUNT] = measured.PassMilliseconds;
            }
        }
    }
    for (usize variant = 0; variant < VARIANT_COUNT; ++variant)
    {
        std::sort(frames[variant].GetData(), frames[variant].GetData() + FRAME_COUNT);
        std::sort(passes[variant].GetData(), passes[variant].GetData() + FRAME_COUNT);
    }
    if (isBrush == false)
    {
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
    }
    const float64 delta = frames[1][P95_INDEX] - frames[0][P95_INDEX];
    WARN(adapter.Name << " 1920x1080 linear RGBA8 offscreen, p95 frame " << frames[0][P95_INDEX] << " -> "
                      << frames[1][P95_INDEX] << " ms, p95 raster " << passes[0][P95_INDEX] << " -> "
                      << passes[1][P95_INDEX] << " ms (0 means unavailable), overhead " << delta << " ms against "
                      << FRAME_OVERHEAD_BUDGET_MS << " ms, buffer " << tableBytes << " bytes");
}

} // namespace

TEST_CASE("Measure the rough-metal trial in an offscreen raster pass", "[.raster-ggx-trial-gpu]")
{
    MeasureTrial(false);
}

TEST_CASE("Measure the anisotropic LTC in an offscreen raster pass", "[.brush-ltc-gpu]")
{
    MeasureTrial(true);
}
