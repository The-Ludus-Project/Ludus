#include "transparency_Build.h"
#include "transparency_Count.h"
#include "transparency_Coverage.h"
#include "transparency_Display.h"
#include "transparency_Mask.h"
#include "transparency_Object.h"
#include "transparency_Resolve.h"
#include "transparency_Sort.h"
#include "transparency_layout.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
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

#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
using Access = rhi::GraphAccessMode;
constexpr usize CHANNELS = 4;
constexpr usize VERTICES = TRIAL_VERTICES;
constexpr usize MAX_PASSES = TRIAL_MAX_PASSES;
constexpr usize MAX_USES = 4;
constexpr usize MAX_BINDINGS = 2;
constexpr usize WARMUP = 8;
constexpr usize FRAMES = TRIAL_FRAMES;
constexpr usize LAST_COMPONENT = CHANNELS - 1;
constexpr usize OUTPUT_USE = MAX_USES - 1;
constexpr usize MAX_INDICES = (TRIAL_MAX_SHEETS + 1) * VERTICES;
using Vector = StaticArray<float32, CHANNELS>;

struct Session final
{
    ~Session()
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

// Only the companion Python driver writes this local, little-endian test input.
// Validate all quantities used for indexing before creating a device.
uint32 ReadIndex(float32 value, uint32 maximum)
{
    REQUIRE(value >= 0);
    REQUIRE(value <= static_cast<float32>(maximum));
    const uint32 index = static_cast<uint32>(value);
    REQUIRE(value == static_cast<float32>(index));
    return index;
}

struct Shot final
{
    Array<Vector> Scene;
    uint32 Width;
    uint32 Height;
    uint32 Sheets;
    uint32 Cap;
    uint32 Method;
    Shot()
    {
        std::FILE* fileOrNull = std::fopen("scene.bin", "rb");
        REQUIRE(fileOrNull != nullptr);
        REQUIRE(Scene.TryResize(TRIAL_HEADER_VECTORS) == true);
        REQUIRE(std::fread(Scene.GetData(), sizeof(Vector), Scene.GetSize(), fileOrNull) == Scene.GetSize());
        Width = ReadIndex(Scene[0][0], TRIAL_WIDTH);
        Height = ReadIndex(Scene[0][1], TRIAL_HEIGHT);
        Sheets = ReadIndex(Scene[0][2], TRIAL_MAX_SHEETS);
        Cap = ReadIndex(Scene[0][LAST_COMPONENT], TRIAL_MAX_CAP);
        Method = ReadIndex(Scene[1][0], TRIAL_LAYERED);
        REQUIRE(Width > 0);
        REQUIRE(Width % TRIAL_TILE_WIDTH == 0);
        REQUIRE(Height > 0);
        REQUIRE(Cap > 0);
        if (Method == TRIAL_LAYERED)
        {
            const uint32 samples = ReadIndex(Scene[1][LAST_COMPONENT], TRIAL_SAMPLES);
            REQUIRE(samples > 0);
            REQUIRE(samples <= Cap);
        }
        if (Method == TRIAL_TAIL)
        {
            REQUIRE(Cap > TRIAL_AGGREGATE_WORDS);
        }
        if (Method == TRIAL_WEIGHTED || Method == TRIAL_MOMENTS)
        {
            REQUIRE(Cap == TRIAL_AGGREGATE_WORDS);
        }
        const usize records = usize{Sheets} * TRIAL_SHEET_VECTORS;
        REQUIRE(Scene.TryResize(TRIAL_HEADER_VECTORS + records) == true);
        REQUIRE(std::fread(Scene.GetData() + TRIAL_HEADER_VECTORS, sizeof(Vector), records, fileOrNull) == records);
        REQUIRE(std::fclose(fileOrNull) == 0);
        for (uint32 i = 0; i < Sheets; ++i)
        {
            const Vector& plane = Scene[TRIAL_HEADER_VECTORS + i * TRIAL_SHEET_VECTORS + 1];
            REQUIRE(ReadIndex(plane[LAST_COMPONENT], Sheets - 1) < Sheets);
        }
    }
};

struct Buffer final
{
    rhi::BufferHandle Handle;
    usize Size = 0;
    rhi::GraphVersion Version;
};

struct Image final
{
    rhi::TextureHandle Handle;
    rhi::GraphVersion Version;
};

struct Generation final
{
    Buffer Scene;
    Buffer Indices;
    Buffer Scratch;
    Buffer Raw;
    Image Linear;
    Image Display;
    Image Multisample;
    bool HasSamples = false;
    rhi::TextureViewHandle Samples;
    rhi::TextureViewHandle Resolve;
    rhi::TextureViewHandle View;
};

void CreateData(rhi::DeviceHandle device, Buffer& outBuffer, rhi::BufferRole role, const void* data, usize bytes)
{
    REQUIRE(data != nullptr);
    outBuffer.Size = bytes;
    const Status status =
        rhi::CreateBuffer(device, {role, bytes}, {static_cast<const uint8*>(data), bytes}, outBuffer.Handle);
    WaitForResource(device, outBuffer.Handle, status);
}

Generation CreateGeneration(rhi::DeviceHandle device, const Shot& shot)
{
    Generation result;
    CreateData(device,
               result.Scene,
               rhi::BufferRole::Storage,
               shot.Scene.GetData(),
               shot.Scene.GetSize() * sizeof(Vector));
    StaticArray<uint16, MAX_INDICES> indices{};
    for (uint16 i = 0; i < MAX_INDICES; ++i)
    {
        indices[i] = i;
    }
    CreateData(device, result.Indices, rhi::BufferRole::Index16, indices.GetData(), sizeof(indices));
    const usize pixels = usize{shot.Width} * shot.Height;
    Array<uint32> zeros;
    REQUIRE(zeros.TryResize(pixels * CHANNELS) == true);
    CreateData(device, result.Raw, rhi::BufferRole::Storage, zeros.GetData(), pixels * sizeof(Vector));
    result.HasSamples = shot.Method >= TRIAL_COVERAGE && shot.Method <= TRIAL_STRATIFIED;
    if (shot.Method != TRIAL_OBJECT && result.HasSamples == false)
    {
        REQUIRE(zeros.TryResize(pixels * (TRIAL_CONTROL_WORDS + shot.Cap)) == true);
        CreateData(device, result.Scratch, rhi::BufferRole::Storage, zeros.GetData(), zeros.GetSize() * sizeof(uint32));
    }
    const Status linear = rhi::CreateTexture(device,
                                             {shot.Width, shot.Height, rhi::RasterFormat::Rgba16Float, true},
                                             {},
                                             result.Linear.Handle);
    WaitForResource(device, result.Linear.Handle, linear);
    REQUIRE(rhi::CreateTextureView(device, result.Linear.Handle, result.View) == Status::Ready);
    if (result.HasSamples == true)
    {
        const rhi::TextureDescription description
        {
            .Width = shot.Width,
            .Height = shot.Height,
            .Format = rhi::RasterFormat::Rgba16Float,
            .Attachment = true,
            .SampleCount = TRIAL_SAMPLES,
        };
        const Status samples = rhi::CreateTexture(device, description, {}, result.Multisample.Handle);
        WaitForResource(device, result.Multisample.Handle, samples);
        const rhi::TextureViewDescription attachment{ .Attachment = true };
        REQUIRE(rhi::CreateTextureView(device, result.Multisample.Handle, attachment, result.Samples) == Status::Ready);
        REQUIRE(rhi::CreateTextureView(device, result.Linear.Handle, attachment, result.Resolve) == Status::Ready);
    }
    const Status display = rhi::CreateTexture(device,
                                              {shot.Width, shot.Height, rhi::RasterFormat::Rgba8Unorm, true},
                                              {},
                                              result.Display.Handle);
    WaitForResource(device, result.Display.Handle, display);
    return result;
}

struct Pass final
{
    const char* Name;
    rhi::RasterDraw Draw;
    bool IsObject;
    bool IsDisplay;
};

Pass MakePass(rhi::DeviceHandle device,
              const Generation& generation,
              const Shot& shot,
              const char* name,
              const rhi::RasterShaderDescription& fragment,
              bool isObject = false,
              bool isDisplay = false)
{
    REQUIRE(name != nullptr);
    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle pixel;
    const Status vertexStatus = rhi::CreateRasterShader(device, shaders::transparency_Object::Vertex(), vertex);
    WaitForResource(device, vertex, vertexStatus);
    const Status pixelStatus = rhi::CreateRasterShader(device, fragment, pixel);
    WaitForResource(device, pixel, pixelStatus);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, fragment.Bindings, layout) == Status::Ready);
    StaticArray<rhi::RasterBindingResource, MAX_BINDINGS> resources{};
    if (isDisplay == true)
    {
        resources[0] = { .Binding = TRIAL_IMAGE_SLOT, .Texture = generation.View };
        resources[1] = { .Binding = TRIAL_RAW_SLOT, .Buffer = generation.Raw.Handle, .Size = generation.Raw.Size };
    }
    else
    {
        resources[0] =
        {
            .Binding = TRIAL_SCENE_SLOT,
            .Buffer = generation.Scene.Handle,
            .Size = generation.Scene.Size,
        };
        resources[1] =
        {
            .Binding = TRIAL_SCRATCH_SLOT,
            .Buffer = generation.Scratch.Handle,
            .Size = generation.Scratch.Size,
        };
    }
    const uint32 count = VERTICES * (isObject == true ? shot.Sheets + 1 : 1);
    Pass pass{name,
              { .Vertices = {}, .Indices = generation.Indices.Handle, .IndexCount = count, .VertexCount = count },
              isObject,
              isDisplay};
    const usize bindings = isObject == true ? 1 : MAX_BINDINGS;
    REQUIRE(rhi::CreateBindingSet(device, layout, {resources.GetData(), bindings}, pass.Draw.Bindings) ==
            Status::Ready);
    rhi::RasterPipelineDescription description
    {
        .Vertex = vertex,
        .Fragment = pixel,
        .Layout = layout,
        .Streams = {},
        .Attributes = {},
        .Blend = isObject,
        .Target = isDisplay == true ? rhi::RasterTarget::Rgba8Unorm : rhi::RasterTarget::Rgba16Float,
    };
    constexpr rhi::RasterFormat LINEAR = rhi::RasterFormat::Rgba16Float;
    if (isObject == true && generation.HasSamples == true)
    {
        description.Depth = true;
        description.Blend = false;
        description.ColorFormats = {&LINEAR, 1};
        description.SampleCount = TRIAL_SAMPLES;
        description.ShouldUseAlphaToCoverage = shot.Method == TRIAL_COVERAGE;
    }
    const Status status = rhi::CreateRasterPipeline(device, description, pass.Draw.Pipeline);
    WaitForResource(device, pass.Draw.Pipeline, status);
    return pass;
}

void ImportImage(rhi::DeviceHandle device, rhi::OrderedGraph graph, Image& inoutImage, rhi::RasterTextureUse use)
{
    rhi::RasterTextureState state;
    REQUIRE(rhi::GetTextureState(device, inoutImage.Handle, state) == Status::Ready);
    inoutImage.Version = {};
    REQUIRE(rhi::ImportGraphTexture(device, graph, inoutImage.Handle, state, use, inoutImage.Version) == Status::Ready);
}

rhi::GraphVersion Advance(rhi::DeviceHandle device, rhi::OrderedGraph graph, rhi::GraphVersion& inoutVersion)
{
    rhi::GraphVersion next;
    REQUIRE(rhi::NextGraphVersion(device, graph, inoutVersion, next) == Status::Ready);
    inoutVersion = next;
    return next;
}

void AddPass(rhi::DeviceHandle device, rhi::OrderedGraph graph, Generation& inoutGeneration, const Pass& pass)
{
    constexpr rhi::RasterVisibility FRAGMENT = rhi::RasterVisibility::Fragment;
    Image& target = pass.IsDisplay == true ? inoutGeneration.Display : inoutGeneration.Linear;
    const Buffer& scene = inoutGeneration.Scene;
    Buffer& output = pass.IsDisplay == true ? inoutGeneration.Raw : inoutGeneration.Scratch;
    StaticArray<rhi::GraphUse, MAX_USES> uses;
    uses[0] = {inoutGeneration.Indices.Version, Access::Index, 0, pass.Draw.IndexCount * sizeof(uint16)};
    uses[1] = pass.IsDisplay == true ? rhi::GraphUse{inoutGeneration.Linear.Version, Access::Sampled, 0, 0, FRAGMENT}
                                     : rhi::GraphUse{scene.Version, Access::StorageRead, 0, scene.Size, FRAGMENT};
    uses[2] = { .Resource = Advance(device, graph, target.Version), .Access = Access::ColorWrite };
    if (pass.IsObject == false)
    {
        uses[OUTPUT_USE] = {Advance(device, graph, output.Version), Access::StorageReadWrite, 0, output.Size, FRAGMENT};
    }
    rhi::GraphPassDescription description
    {
        .Name = pass.Name,
        .Attachment = { .Color = target.Handle },
        .Uses = uses.GetData(),
        .UseCount = pass.IsObject == true ? MAX_USES - 1 : MAX_USES,
        .Draws = &pass.Draw,
        .DrawCount = 1,
        .SideEffect = true,
    };
    const rhi::RasterColorAttachment color{ .View = inoutGeneration.Samples, .Resolve = inoutGeneration.Resolve };
    if (pass.IsObject == true && inoutGeneration.HasSamples == true)
    {
        uses[OUTPUT_USE] =
        {
            .Resource = Advance(device, graph, inoutGeneration.Multisample.Version),
            .Access = Access::ColorWrite,
        };
        description.Attachment = { .Colors = &color, .ColorCount = 1 };
        description.UseCount = MAX_USES;
    }
    REQUIRE(rhi::AddGraphPass(device, graph, description) == Status::Ready);
}

using Samples = StaticArray<float64, MAX_PASSES + 1>;
using Passes = StaticArray<Pass, MAX_PASSES>;

Samples Measure(rhi::DeviceHandle device,
                rhi::SurfaceHandle surface,
                Generation& inoutGeneration,
                const Passes& passes,
                usize count)
{
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == Status::Ready);
    for (Buffer* buffer :
         {&inoutGeneration.Scene, &inoutGeneration.Indices, &inoutGeneration.Raw, &inoutGeneration.Scratch})
    {
        if (buffer->Size > 0)
        {
            buffer->Version = {};
            REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer->Handle, buffer->Version) == Status::Ready);
        }
    }
    ImportImage(device, graph, inoutGeneration.Linear, rhi::RasterTextureUse::SampledFragment);
    if (inoutGeneration.HasSamples == true)
    {
        ImportImage(device, graph, inoutGeneration.Multisample, rhi::RasterTextureUse::ColorAttachment);
    }
    ImportImage(device, graph, inoutGeneration.Display, rhi::RasterTextureUse::ColorAttachment);
    for (usize i = 0; i < count; ++i)
    {
        CAPTURE(passes[i].Name);
        AddPass(device, graph, inoutGeneration, passes[i]);
    }
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
    REQUIRE(report.LivePasses == count);
    REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
    REQUIRE(rhi::ArmGpuPassTimings(device) == Status::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::ExecuteOrderedGraph(device, surface, graph, completion) == Status::Ready);
    WaitForResource(device, completion, rhi::GetStatus(device, completion));
    rhi::GpuTiming frame;
    rhi::GpuPassTimings timings;
    REQUIRE(rhi::GetGpuTiming(device, frame) == Status::Ready);
    REQUIRE(frame.State == rhi::GpuTimingState::Available);
    REQUIRE(rhi::GetGpuPassTimings(device, timings) == Status::Ready);
    REQUIRE(timings.State == rhi::GpuTimingState::Available);
    REQUIRE(timings.Count == count);
    Samples samples{};
    samples[0] = frame.DurationNanoseconds;
    for (usize i = 0; i < count; ++i)
    {
        REQUIRE(timings.Passes[i].Timing.State == rhi::GpuTimingState::Available);
        samples[i + 1] = timings.Passes[i].Timing.DurationNanoseconds;
    }
    return samples;
}

void WriteBytes(const char* path, const void* data, usize size)
{
    REQUIRE(path != nullptr);
    REQUIRE(data != nullptr);
    std::FILE* fileOrNull = std::fopen(path, "wb");
    REQUIRE(fileOrNull != nullptr);
    REQUIRE(std::fwrite(data, 1, size, fileOrNull) == size);
    REQUIRE(std::fclose(fileOrNull) == 0);
}

void SaveReadback(rhi::DeviceHandle device,
                  rhi::ReadbackTicket& inoutTicket,
                  Status status,
                  usize size,
                  const char* path)
{
    REQUIRE(path != nullptr);
    WaitForResource(device, inoutTicket, status);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(size) == true);
    REQUIRE(rhi::CopyReadback(device, inoutTicket, bytes.GetData(), size) == Status::Ready);
    REQUIRE(rhi::Release(device, inoutTicket) == Status::Ready);
    WriteBytes(path, bytes.GetData(), size);
}

void SaveBuffer(rhi::DeviceHandle device, const Buffer& buffer, const char* path)
{
    REQUIRE(path != nullptr);
    rhi::ReadbackTicket ticket;
    const Status status = rhi::RequestBufferReadback(device, buffer.Handle, 0, buffer.Size, ticket);
    SaveReadback(device, ticket, status, buffer.Size, path);
}
} // namespace

TEST_CASE("Measure Crossing Sheets on native raster", "[.transparency]")
{
    const Shot shot;
    const Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.EnableGpuTiming = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = shot.Width, .Height = shot.Height }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] Crossing Sheets requires a native raster device");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
    if (info.Profile.RasterStorage.HasFragmentStorageWrites == false ||
        info.Profile.RasterStorage.MaxFragmentStorageBuffers < MAX_BINDINGS)
    {
        SKIP("[capability-unavailable:portable-raster] Crossing Sheets requires R12b fragment writes and two buffers");
    }
    const rhi::FormatCapabilities& format = info.Profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba16Float)];
    if (format.Uses.Blendable == false || format.Uses.Sampled == false || format.Uses.ColorAttachment == false)
    {
        SKIP("[capability-unavailable:rgba16float-color-attachment] Need blendable and sampled RGBA16F");
    }
    if (shot.Method >= TRIAL_COVERAGE && shot.Method <= TRIAL_STRATIFIED && (format.SampleCounts & TRIAL_SAMPLES) == 0)
    {
        SKIP("[capability-unavailable:rgba16float-color-attachment] Need four samples and resolve");
    }
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == Status::Ready);
    REQUIRE(adapter.SoftwareKnown == true);
    REQUIRE(adapter.Software == false);
    WriteBytes("adapter.bin", adapter.Name, sizeof(adapter.Name));
    // Keep the previous generation alive across replacement preparation and recording.
    const Generation previous = CreateGeneration(device, shot);
    Generation generation = CreateGeneration(device, shot);
    REQUIRE(previous.Raw.Size == generation.Raw.Size);
    Passes passes{};
    usize count = 0;
    if (generation.HasSamples == true)
    {
        const rhi::RasterShaderDescription fragment = shot.Method == TRIAL_COVERAGE
                                                          ? shaders::transparency_Coverage::Fragment()
                                                          : shaders::transparency_Mask::Fragment();
        passes[count++] = MakePass(device, generation, shot, "coverage", fragment, true);
    }
    else if (shot.Method == TRIAL_OBJECT)
    {
        passes[count++] = MakePass(device, generation, shot, "object", shaders::transparency_Object::Fragment(), true);
    }
    else
    {
        if (shot.Method == TRIAL_POOL || shot.Method == TRIAL_VARIABLE)
        {
            passes[count++] = MakePass(device, generation, shot, "count", shaders::transparency_Count::Fragment());
        }
        passes[count++] = MakePass(device, generation, shot, "build", shaders::transparency_Build::Fragment());
        if (shot.Method == TRIAL_POOL)
        {
            passes[count++] = MakePass(device, generation, shot, "sort", shaders::transparency_Sort::Fragment());
        }
        passes[count++] = MakePass(device, generation, shot, "resolve", shaders::transparency_Resolve::Fragment());
    }
    passes[count++] =
        MakePass(device, generation, shot, "display", shaders::transparency_Display::Fragment(), false, true);
    StaticArray<Samples, FRAMES> measurements{};
    for (usize i = 0; i < WARMUP + FRAMES; ++i)
    {
        const Samples sample = Measure(device, surface, generation, passes, count);
        if (i >= WARMUP)
        {
            measurements[i - WARMUP] = sample;
        }
    }
    rhi::AllocationTelemetry memory;
    REQUIRE(rhi::GetAllocationTelemetry(device, memory) == Status::Ready);
    REQUIRE(memory.ApiBytesAvailable == true);
    WriteBytes("peak.bin", &memory.PeakObservedApiBytes, sizeof(memory.PeakObservedApiBytes));
    WriteBytes("times.bin", measurements.GetData(), sizeof(measurements));
    SaveBuffer(device, generation.Raw, "raw.bin");
    if (generation.Scratch.Size > 0)
    {
        SaveBuffer(device, generation.Scratch, "scratch.bin");
    }
    rhi::ReadbackTicket ticket;
    const usize pitch = shot.Width * CHANNELS;
    const Status status = rhi::RequestTextureReadback(device,
                                                      generation.Display.Handle,
                                                      { .Width = shot.Width, .Height = shot.Height },
                                                      pitch,
                                                      ticket);
    SaveReadback(device, ticket, status, pitch * shot.Height, "display.bin");
}
