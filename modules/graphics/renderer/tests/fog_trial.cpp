// Test-only comparison of the full-screen shaft work. Both resampling candidates write
// the same (L,T,receiver,fallback) plane as the fixed march. Charge construction and resolve.
#include "compute_buffer_probe.h"
#include "fog_trial_Build.h"
#include "fog_trial_Resolve.h"
#include "recipe_ab_timing.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/measurement.h>

#include <cmath>

namespace
{
using namespace ludus::foundation;
using namespace ludus::renderer_tests;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
using math::Vector4;
constexpr uint32 HEADER = 3;
constexpr uint32 PITCH = 8;
constexpr uint32 GROUP_SIDE = 8;
constexpr uint32 LINE_COUNT = 1024;
constexpr uint32 TIMED_FRAMES = 20;
constexpr uint32 WIDTH = 1920;
constexpr uint32 HEIGHT = 1080;
constexpr uint32 FIRST_SLICE_COUNT = 16;
constexpr uint32 SECOND_SLICE_COUNT = 32;
constexpr float32 EYE_Z = 6;
constexpr float32 FAR_Z = -3;

struct Trial final
{
    uint32 Width = WIDTH;
    uint32 Height = HEIGHT;
    float32 Eye = EYE_Z;
    float32 Receiver = FAR_Z;
    bool IsConstant = false;
};

struct Result final
{
    Array<Vector4> Words;
    uint64 P95 = 0;
    uint64 Peak = 0;
    uint64 Live = 0;
};

void RunTrial(const Trial& trial, uint32 slices, bool shouldTime, Result& outResult)
{
    rhi::Shutdown();
    const RhiSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.EnableGpuTiming = shouldTime;
    REQUIRE(rhi::CreateDevice({},
                              { .Width = HEADLESS_EXTENT_PIXELS, .Height = HEADLESS_EXTENT_PIXELS },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    const bool isRadial = slices == 1;
    const uint32 columns = (trial.Width * (isRadial == true ? 2U : 1U) + PITCH - 1) / PITCH;
    const uint32 rows = isRadial == true ? LINE_COUNT : (trial.Height + PITCH - 1) / PITCH;
    const uint32 pixels = trial.Width * trial.Height;
    const uint32 words = HEADER + pixels + columns * rows * slices;
    REQUIRE(outResult.Words.TryResize(words) == true);
    outResult.Words[0] = {static_cast<float32>(trial.Width),
                          static_cast<float32>(trial.Height),
                          trial.Eye,
                          trial.Receiver};
    outResult.Words[1] = {static_cast<float32>(slices),
                          PITCH,
                          static_cast<float32>(columns),
                          static_cast<float32>(rows)};
    outResult.Words[2] = {trial.IsConstant == true ? 1.0F : 0.0F, 0, 0, 0};
    const usize bytes = words * sizeof(Vector4);
    rhi::BufferHandle buffer;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = bytes },
                                         {reinterpret_cast<const uint8*>(outResult.Words.GetData()), bytes},
                                         buffer)) == true);
    WaitUntilReady(device, buffer);
    StaticArray<rhi::ComputeDispatch, 2> dispatches;
    usize count = 0;
    const auto add = [&](const rhi::RasterShaderDescription& shader, uint32 width, uint32 height) {
        rhi::RasterShaderHandle handle;
        rhi::BindingLayoutHandle layout;
        REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, handle)) == true);
        REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
        WaitUntilReady(device, handle);
        WaitUntilReady(device, layout);
        const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = buffer, .Size = bytes };
        rhi::BindingSetHandle bindings;
        rhi::ComputePipelineHandle pipeline;
        REQUIRE(IsAccepted(rhi::CreateBindingSet(device, layout, {&resource, 1}, bindings)) == true);
        REQUIRE(IsAccepted(rhi::CreateComputePipeline(device,
                                                      {
                                                          .Shader = handle,
                                                          .Layout = layout,
                                                      },
                                                      pipeline)) == true);
        WaitUntilReady(device, bindings);
        WaitUntilReady(device, pipeline);
        dispatches[count++] = rhi::ComputeDispatch
        {
            .Pipeline = pipeline,
            .Bindings = bindings,
            .Groups = {(width + GROUP_SIDE - 1) / GROUP_SIDE, (height + GROUP_SIDE - 1) / GROUP_SIDE, 1},
        };
    };
    if (slices > 0)
    {
        add(shaders::fog_trial_Build::Compute(), columns, rows);
    }
    add(shaders::fog_trial_Resolve::Compute(), trial.Width, trial.Height);
    StaticArray<uint64, TIMED_FRAMES> timings{};
    for (uint32 frame = 0; frame <= (shouldTime == true ? TIMED_FRAMES : 0); ++frame)
    {
        rhi::OrderedGraph graph;
        rhi::GraphVersion current;
        REQUIRE(rhi::CreateOrderedGraph(device, graph) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, current) == Status::Ready);
        for (usize i = 0; i < count; ++i)
        {
            const rhi::ComputeDispatch& dispatch = dispatches[i];
            rhi::GraphVersion next;
            REQUIRE(rhi::NextGraphVersion(device, graph, current, next) == Status::Ready);
            const rhi::GraphUse use{next,
                                    rhi::GraphAccessMode::StorageReadWrite,
                                    0,
                                    bytes,
                                    rhi::RasterVisibility::Compute};
            rhi::GraphPassDescription pass;
            pass.Name = "Fog trial";
            pass.Uses = &use;
            pass.UseCount = 1;
            pass.SideEffect = true;
            pass.Dispatch = &dispatch;
            REQUIRE(rhi::AddGraphPass(device, graph, pass) == Status::Ready);
            current = next;
        }
        rhi::GraphReport report;
        REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
        REQUIRE(rhi::SetFrameTarget(device, surface, {HEADLESS_EXTENT_PIXELS, HEADLESS_EXTENT_PIXELS, 0, 0, 0, 1}) ==
                rhi::DeviceStatus::Ready);
        if (frame != 0)
        {
            REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
        }
        rhi::SubmissionToken completion;
        REQUIRE(WaitForGpu([&] { return rhi::ExecuteOrderedGraph(device, surface, graph, completion); },
                           Status::NotReady) == Status::Ready);
        WaitUntilReady(device, completion);
        if (frame != 0)
        {
            rhi::GpuTiming timing;
            REQUIRE(rhi::GetGpuTiming(device, timing) == Status::Ready);
            REQUIRE(timing.State == rhi::GpuTimingState::Available);
            timings[frame - 1] = static_cast<uint64>(timing.DurationNanoseconds);
        }
    }
    if (shouldTime == true)
    {
        static_cast<void>(ludus::graphics::renderer::testing::GetMedian(timings.GetData(), TIMED_FRAMES));
        outResult.P95 = timings[TIMED_FRAMES - 2];
    }
    rhi::StorageUsage usage;
    REQUIRE(rhi::GetStorageUsage(device, usage) == Status::Ready);
    outResult.Live = usage.ResourceBytes;
    outResult.Peak = usage.PeakResourceBytes;
    rhi::ReadbackTicket ticket;
    const usize resultBytes = trial.Width * sizeof(Vector4);
    const usize offset = (HEADER + trial.Width * (trial.Height / 2)) * sizeof(Vector4);
    REQUIRE(IsAccepted(rhi::RequestBufferReadback(device, buffer, offset, resultBytes, ticket)) == true);
    WaitUntilReady(device, ticket);
    REQUIRE(
        rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outResult.Words.GetData()) + offset, resultBytes) ==
        Status::Ready);
    REQUIRE(rhi::Release(device, ticket) == Status::Ready);
}

// Independent integration along a horizontal view ray. Project both X faces of each plate
// onto the line from the light. X is monotone here and the two plates are symmetric in Z.
float64 Integrate(const Trial& trial, uint32 x)
{
    constexpr uint32 STEPS = 32768;
    constexpr float64 EXTINCTION = 0.15;
    constexpr float64 AIR = 0.000018;
    const float64 slope = 2.0 * x / trial.Width - 1;
    const float64 scale = std::sqrt(1 + slope * slope);
    const float64 eye = static_cast<float64>(trial.Eye);
    const float64 receiver = x > trial.Width / 2 ? static_cast<float64>(trial.Receiver) : 1;
    const float64 start = math::Max(0.0, eye - 4);
    const float64 end = math::Min(eye - receiver, 4 / math::Max(std::abs(slope), 1e-12));
    const float64 step = (end - start) / STEPS;
    float64 sum = 0;
    if (start >= end)
    {
        return 0;
    }
    for (uint32 i = 0; i < STEPS; ++i)
    {
        const float64 distance = start + (i + 0.5) * step;
        const float64 dx = 4 - slope * distance;
        const float64 z = std::abs(eye - distance);
        if (trial.IsConstant == false && dx >= 1.95 && z * 1.95 <= 1.125 * dx && z * math::Min(dx, 2.05) >= 0.125 * dx)
        {
            continue;
        }
        const float64 squared = dx * dx + z * z;
        const float64 window = math::Max(0.0, 1 - squared * squared / 65536);
        const float64 incident =
            trial.IsConstant == true
                ? 1
                : window * window * std::exp(-(EXTINCTION + AIR) * std::sqrt(squared)) / math::Max(1e-4, squared);
        sum += incident * std::exp(-scale * (AIR * distance + EXTINCTION * (distance - start)));
    }
    return sum * step * scale * EXTINCTION * 0.8 * 240 / (4 * math::kPi);
}

Vector4 GetProbe(const Trial& trial, const Result& result, uint32 x)
{
    return result.Words[HEADER + trial.Width * (trial.Height / 2) + x];
}
} // namespace

TEST_CASE("Compare epipolar and coarse fog resolves on matched finite shaft rays", "[.benchmark][fog-resampling]")
{
    constexpr uint32 SMALL_WIDTH = 384;
    constexpr uint32 SMALL_HEIGHT = 216;
    constexpr uint32 PROJECTED_LIGHT_X = WIDTH / 2 + WIDTH / 3;
    constexpr uint32 CENTRE = WIDTH / 2;
    constexpr uint32 LIGHT_OFFSET = 16;
    for (const uint32 slices : {0U, 1U, FIRST_SLICE_COUNT, SECOND_SLICE_COUNT})
    {
        const Trial trial;
        Result result;
        RunTrial(trial, slices, true, result);
        WARN("slices " << slices << " p95 " << result.P95 << " live " << result.Live << " peak " << result.Peak);
        for (const uint32 x : {CENTRE,
                               CENTRE + 1,
                               CENTRE + 2,
                               CENTRE + WIDTH / 8,
                               CENTRE + WIDTH / 8 + 3,
                               PROJECTED_LIGHT_X - LIGHT_OFFSET,
                               PROJECTED_LIGHT_X - 1,
                               PROJECTED_LIGHT_X})
        {
            const Vector4 probe = GetProbe(trial, result, x);
            const float64 expected = Integrate(trial, x);
            const float64 observed = static_cast<float64>(probe.X);
            WARN("x " << x << " L " << observed << " oracle " << expected << " T " << probe.Y << " fallback "
                      << probe.W);
            REQUIRE(std::isfinite(observed) == true);
            REQUIRE(probe.Y >= 0);
            REQUIRE(probe.Y <= 1);
            if (slices <= 1 && x <= CENTRE + 2)
            {
                REQUIRE(std::abs(observed - expected) <= 0.025);
            }
            if (slices == 1 && x == PROJECTED_LIGHT_X)
            {
                REQUIRE(probe.W == 1);
            }
        }
        for (const float32 receiver : {-2.99F, -3.01F})
        {
            for (const bool isConstant : {false, true})
            {
                const Trial resized{SMALL_WIDTH, SMALL_HEIGHT, EYE_Z, receiver, isConstant};
                RunTrial(resized, slices, false, result);
                const uint32 x = SMALL_WIDTH / 2 + 1;
                const float64 expected = Integrate(resized, x);
                const float64 observed = static_cast<float64>(GetProbe(resized, result, x).X);
                WARN("depth " << receiver << " constant " << isConstant << " L " << observed << " oracle " << expected);
                REQUIRE(std::abs(observed - expected) < (isConstant == true ? 0.005 : 0.05));
            }
        }
        const Trial cut{SMALL_WIDTH, SMALL_HEIGHT, 0, FAR_Z};
        RunTrial(cut, slices, false, result);
        if (slices == 1)
        {
            REQUIRE(GetProbe(cut, result, SMALL_WIDTH / 2 + 1).W == 1);
        }
        const Trial window{SMALL_WIDTH, SMALL_HEIGHT, 8, FAR_Z};
        RunTrial(window, slices, false, result);
        const uint32 outside = SMALL_WIDTH / 2 + 1;
        const float64 exterior = static_cast<float64>(GetProbe(window, result, outside).X);
        const float64 oracle = Integrate(window, outside);
        WARN("window L " << exterior << " oracle " << oracle);
        CHECK(std::abs(exterior - oracle) <= 0.05);
    }
}
