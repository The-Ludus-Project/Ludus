#include "conformance_mask.h"
#include "conformance_sample.h"
#include "conformance_sample_slots.h"
#include "conformance_write.h"
#include "conformance_write_slots.h"
#include "indirect_draw.h"
#include "indirect_draw_slots.h"
#include "indirect_mark.h"
#include "indirect_mark_slots.h"
#include "indirect_prepare.h"
#include "indirect_prepare_slots.h"
#include "internal/readback.h"
#include "ordered_advance.h"
#include "ordered_draw.h"
#include "ordered_prepare.h"
#include "raster.h"
#include "raster_slots.h"
#include "raster_storage_compute.h"
#include "raster_storage_sample.h"
#include "raster_storage_write.h"
#include "raster_test_readiness.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#if defined(LUDUS_TEST_METAL)
#    include "metal_pass_counters.h"
#elif defined(_WIN32)
#    include "internal/d3d12_device.h"
#    include <d3d12sdklayers.h>
#    include <string_view>
#endif

#include <cstring>
#include <initializer_list>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

// The same shader, packet authoring and complete-image oracle run on D3D12,
// Vulkan and Metal. No backend-specific expected image or rendering substitute.
using namespace ludus::foundation;
using ludus::graphics::rhi::testing::RequireReady;
namespace rhi = ludus::graphics::rhi;
namespace
{
constexpr uint32 WIDTH = 64;
constexpr uint32 HEIGHT = 48;
constexpr usize CHANNELS = 4;
constexpr usize PIXEL_BYTES = usize{WIDTH} * HEIGHT * CHANNELS;
constexpr usize VERTEX_VALUES = 20;
constexpr usize INDEX_COUNT = 6;
constexpr usize STREAM_COUNT = 2;
constexpr usize ATTRIBUTE_COUNT = 3;
constexpr usize BINDING_COUNT = 3;
constexpr usize FLOAT2_VALUES = 2;
constexpr usize SINGLE_STREAM_COUNT = 1;
struct DeviceOwner final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
#if defined(_WIN32)
    rhi::backend::d3d12::ComOwner<ID3D12InfoQueue> Messages;
#endif
    explicit DeviceOwner(bool shouldRequireCompute = false, bool shouldMeasure = false)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Required.Compute = shouldRequireCompute;
        description.EnableGpuTiming = shouldRequireCompute == true || shouldMeasure == true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface, &failure);
#if defined(LUDUS_TEST_METAL)
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("No Metal adapter on this host");
        }
#endif
        REQUIRE(status == rhi::DeviceStatus::Ready);
#if defined(_WIN32)
        ID3D12InfoQueue* messagesOrNull = nullptr;
        const HRESULT result = rhi::backend::d3d12::GetDeviceOrNull()->QueryInterface(
            IID_ID3D12InfoQueue,
            rhi::backend::d3d12::GetInterfaceOutput(messagesOrNull));
        if (SUCCEEDED(result) == true)
        {
            Messages = rhi::backend::d3d12::ComOwner<ID3D12InfoQueue>(messagesOrNull);
            Messages->ClearStoredMessages();
        }
        else
        {
            WARN("D3D12 debug layer unavailable; native image conformance still executes");
        }
#endif
    }
    void CheckDebugMessages() const
    {
#if defined(_WIN32)
        REQUIRE(rhi::backend::d3d12::WaitForQueue() == true);
        if (Messages.Get() != nullptr)
        {
            const uint64 count = Messages->GetNumStoredMessagesAllowedByRetrievalFilter();
            for (uint64 index = 0; index < count; ++index)
            {
                SIZE_T size = 0;
                REQUIRE(SUCCEEDED(Messages->GetMessage(index, nullptr, &size)) == true);
                Array<uint8> storage;
                REQUIRE(storage.TryResize(size) == true);
                D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(storage.GetData());
                REQUIRE(SUCCEEDED(Messages->GetMessage(index, message, &size)) == true);
                INFO(message->pDescription);
                CHECK(message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION);
                CHECK(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR);
            }
        }
#endif
    }
    ~DeviceOwner()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
    }
};
template <typename T, usize COUNT>
ludus::foundation::BorrowedView<const uint8> GetBytes(const StaticArray<T, COUNT>& values)
{
    return {reinterpret_cast<const uint8*>(values.GetData()), sizeof(T) * COUNT};
}
} // namespace

TEST_CASE("Layered triangles count physical raster work with and without depth",
          "[rhi][gpu][portable-raster][pass-statistics]")
{
    DeviceOwner owner(false, true);
    const rhi::RasterShaderDescription vertex = ludus::shaders::raster::Vertex();
    const rhi::RasterShaderDescription fragment = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle vertexShader;
    rhi::RasterShaderHandle fragmentShader;
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateRasterShader(owner.Device, vertex, vertexShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, fragment, fragmentShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(owner.Device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    const StaticArray<float32, CHANNELS> tint{1, 1, 1, 1};
    rhi::BufferHandle uniform;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Uniform, sizeof(tint)}, GetBytes(tint), uniform) ==
            rhi::RasterStatus::Ready);
    const StaticArray<uint8, CHANNELS> image{255, 255, 255, 255};
    rhi::TextureHandle texture;
    const rhi::RasterStatus textureStatus = rhi::CreateTexture(owner.Device,
                                                               {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                                               {{image.GetData(), image.GetSize()}, CHANNELS},
                                                               texture);
    RequireReady(owner.Device, texture, textureStatus);
    rhi::TextureViewHandle view;
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateTextureView(owner.Device, texture, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    StaticArray<rhi::RasterBindingResource, BINDING_COUNT> bindings{};
    bindings[0] = { .Binding = ludus::shaders::raster::slots::TINT, .Buffer = uniform, .Size = sizeof(tint) };
    bindings[1] = { .Binding = ludus::shaders::raster::slots::IMAGE, .Texture = view };
    bindings[2] = { .Binding = ludus::shaders::raster::slots::IMAGE_SAMPLER, .Sampler = sampler };
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {bindings.GetData(), bindings.GetSize()}, set) ==
            rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{20, false}, {8, true}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
        {{ludus::shaders::raster::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float3},
         {ludus::shaders::raster::locations::INPUT_UV, 0, 12, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::raster::locations::INPUT_OFFSET, 1, 0, rhi::RasterVertexFormat::Float2}}};

    rhi::RasterPipelineDescription description{vertexShader, fragmentShader, layout, streams, attributes};
    rhi::RasterPipelineHandle withoutDepth;
    rhi::RasterPipelineHandle withDepth;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, description, withoutDepth) == rhi::RasterStatus::Ready);
    description.Depth = true;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, description, withDepth) == rhi::RasterStatus::Ready);

    // Each oversized triangle covers all sample centers. Unique indices remove cache reuse.
    constexpr usize LAYERS = 4;
    constexpr usize CORNERS = 3;
    constexpr usize VERTICES = LAYERS * CORNERS;
    constexpr usize VALUES = 5;
    constexpr uint64 PIXELS = uint64{WIDTH} * HEIGHT;
    StaticArray<float32, VERTICES * VALUES> points{};
    StaticArray<uint16, VERTICES> indexData{};
    for (usize index = 0; index < VERTICES; ++index)
    {
        points[index * VALUES] = index % CORNERS == 2 ? 3.0F : -1.0F;
        points[index * VALUES + 1] = index % CORNERS == 1 ? 3.0F : -1.0F;
        const usize layer = index / CORNERS;
        points[index * VALUES + 2] = static_cast<float32>(1 + layer) / static_cast<float32>(LAYERS + 1);
        indexData[index] = static_cast<uint16>(index);
    }
    const StaticArray<float32, FLOAT2_VALUES> center{0, 0};
    rhi::BufferHandle vertices;
    rhi::BufferHandle instances;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(points)}, GetBytes(points), vertices) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(center)}, GetBytes(center), instances) ==
            rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Index16, sizeof(indexData)}, GetBytes(indexData), indices) ==
        rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexSlice, STREAM_COUNT> slices{
        {{vertices, 0, sizeof(points)}, {instances, 0, sizeof(center)}}};
    rhi::GpuScopeDescription scope;
    REQUIRE(rhi::MakeGpuScope(1, {"Layers", sizeof("Layers") - 1}, scope) == true);
#if defined(LUDUS_TEST_METAL)
    const rhi::testing::MetalPassCounters counters = rhi::testing::ReadMetalPassCounters(owner.Device);
#endif
    constexpr usize COVERAGE_PASSES = 2;
    for (const bool shouldMeasure : {true, false})
    {
        const rhi::RasterStatus status = rhi::ArmGpuPassTimings(owner.Device, shouldMeasure);
#if defined(LUDUS_TEST_METAL)
        const bool canTimePasses = counters.HasStageSampling == true && counters.HasTimestamps == true;
        REQUIRE(status == (canTimePasses == true ? rhi::RasterStatus::Ready : rhi::RasterStatus::Unsupported));
#endif
        if (status == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:timestamp-queries] Pass timestamps unavailable");
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginGpuScope(owner.Device, scope) == rhi::RasterStatus::Ready);
        // Overflow the native slots on the instrumented frame. The last draw must still execute.
        const usize passCount = shouldMeasure == true ? rhi::MAX_GPU_TIMED_PASSES + 1 : COVERAGE_PASSES;
        for (usize index = 0; index < passCount; ++index)
        {
            const rhi::RasterDraw
                draw{index == 0 ? withoutDepth : withDepth, set, slices, indices, 0, VERTICES, VERTICES, 1};
            rhi::RasterPassDescription pass;
            // The last measured slot rejects every sample. The surplus pass must draw white again.
            if (index == rhi::MAX_GPU_TIMED_PASSES - 1)
            {
                pass.ClearDepth = 0;
            }
            REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
        }
        REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);
        StaticArray<uint8, PIXEL_BYTES> pixels{};
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
        rhi::GpuPassTimings batch;
        REQUIRE(rhi::GetGpuPassTimings(owner.Device, batch) == rhi::RasterStatus::Ready);
        REQUIRE(batch.State == rhi::GpuTimingState::Available);
        REQUIRE(batch.Count == (shouldMeasure == true ? rhi::MAX_GPU_TIMED_PASSES : COVERAGE_PASSES));
        CHECK(batch.DroppedPasses == passCount - batch.Count);
        CHECK(pixels[0] == 255);
        if (shouldMeasure == true && (batch.HasVertexQueries == false || batch.HasFragmentQueries == false ||
                                      batch.HasOcclusionQueries == false))
        {
            WARN("[capability-unavailable:raster-pass-statistics] Checking only the counters admitted by this device");
        }
        if (shouldMeasure == false)
        {
            CHECK(batch.HasVertexQueries == false);
            CHECK(batch.HasFragmentQueries == false);
            CHECK(batch.HasOcclusionQueries == false);
        }
#if defined(LUDUS_TEST_METAL)
        if (shouldMeasure == true)
        {
            CHECK(batch.HasVertexQueries == counters.HasVertexInvocations);
            CHECK(batch.HasFragmentQueries == counters.HasFragmentInvocations);
            CHECK(batch.HasOcclusionQueries == counters.HasFragmentsPassed);
        }
#elif defined(_WIN32)
        CHECK(batch.HasVertexQueries == shouldMeasure);
        CHECK(batch.HasFragmentQueries == shouldMeasure);
        CHECK(batch.HasOcclusionQueries == shouldMeasure);
#elif defined(LUDUS_PLATFORM_LINUX)
        rhi::MeasurementAdapter adapter;
        REQUIRE(rhi::GetMeasurementAdapter(owner.Device, adapter) == rhi::RasterStatus::Ready);
        if (std::strstr(adapter.Name, "llvmpipe") != nullptr)
        {
            CHECK(batch.HasVertexQueries == shouldMeasure);
            CHECK(batch.HasFragmentQueries == shouldMeasure);
            CHECK(batch.HasOcclusionQueries == shouldMeasure);
        }
#endif
        for (usize index = 0; index < batch.Count; ++index)
        {
            const rhi::GpuPassTiming& pass = batch.Passes[index];
            const profiling::GpuPassStatistics& counts = pass.Statistics;
            CAPTURE(index, counts.VertexInvocations, counts.FragmentInvocations, counts.PassingSamples);
            CHECK(pass.ScopePassIndex == index);
            CHECK(pass.Timing.State == rhi::GpuTimingState::Available);
            CHECK(counts.HasPassingSamples == batch.HasOcclusionQueries);
            CHECK(counts.HasVertexInvocations == batch.HasVertexQueries);
            CHECK(counts.HasFragmentInvocations == batch.HasFragmentQueries);
            const uint64 expected = index == 0 ? LAYERS * PIXELS : index == rhi::MAX_GPU_TIMED_PASSES - 1 ? 0 : PIXELS;
            if (counts.HasPassingSamples == true)
            {
                CHECK(counts.PassingSamples == expected);
            }
            if (counts.HasVertexInvocations == true)
            {
                CHECK(counts.VertexInvocations == VERTICES);
            }
            if (counts.HasFragmentInvocations == true)
            {
                // Late tests may shade every layer. Allow helper quads along clipped edges.
                constexpr uint64 HELPER_LANES_PER_EDGE_PIXEL = 4;
                constexpr uint64 HELPER_BUDGET = HELPER_LANES_PER_EDGE_PIXEL * (WIDTH + HEIGHT);
                CHECK(counts.FragmentInvocations >= expected);
                CHECK(counts.FragmentInvocations <= LAYERS * (PIXELS + HELPER_BUDGET));
            }
        }
    }
    owner.CheckDebugMessages();
}

TEST_CASE("Portable raster complete images cover depth blending indices and clipped rectangles",
          "[rhi][gpu][portable-raster]")
{
    const uint32 mode = GENERATE(0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U);
    CAPTURE(mode);
    const bool isSrgb = mode == 1;
    const bool hasBlend = mode == 2;
    const bool hasRectangles = mode == 3;
    const bool hasReverseDepth = mode == 4;
    const bool hasIndex32 = mode == 5;
    const bool hasOffscreen = mode >= 6;
    DeviceOwner owner;
    const rhi::RasterShaderDescription vertex = ludus::shaders::raster::Vertex();
    const rhi::RasterShaderDescription fragment = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle vertexShader;
    rhi::RasterShaderHandle fragmentShader;
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateRasterShader(owner.Device, vertex, vertexShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, fragment, fragmentShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(owner.Device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    const StaticArray<float32, CHANNELS> tint{1, 1, 1, 1};
    const StaticArray<float32, CHANNELS> dark{0, 0, 0, 1};
    rhi::BufferHandle uniform;
    rhi::BufferHandle darkUniform;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Uniform, sizeof(tint)}, GetBytes(tint), uniform) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Uniform, sizeof(dark)}, GetBytes(dark), darkUniform) ==
            rhi::RasterStatus::Ready);
    constexpr usize IMAGE_BYTES = 16;
    const uint8 high = isSrgb == true || hasBlend == true ? 128 : 255;
    const uint8 alpha = hasBlend == true ? 128 : 255;
    const StaticArray<uint8, IMAGE_BYTES>
        image{high, 0, 0, alpha, 0, high, 0, alpha, 0, 0, high, alpha, high, high, high, alpha};
    rhi::TextureHandle texture;
    const rhi::RasterStatus textureStatus =
        rhi::CreateTexture(owner.Device,
                           {2, 2, isSrgb == true ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm},
                           {{image.GetData(), image.GetSize()}, 8},
                           texture);
    RequireReady(owner.Device, texture, textureStatus);
    rhi::TextureViewHandle view;
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateTextureView(owner.Device, texture, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    StaticArray<rhi::RasterBindingResource, BINDING_COUNT> bindings{};
    bindings[0] = { .Binding = ludus::shaders::raster::slots::TINT, .Buffer = uniform, .Size = sizeof(tint) };
    bindings[1] = { .Binding = ludus::shaders::raster::slots::IMAGE, .Texture = view };
    bindings[2] = { .Binding = ludus::shaders::raster::slots::IMAGE_SAMPLER, .Sampler = sampler };
    rhi::BindingSetHandle set;
    rhi::BindingSetHandle darkSet;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {bindings.GetData(), bindings.GetSize()}, set) ==
            rhi::RasterStatus::Ready);
    bindings[0].Buffer = darkUniform;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {bindings.GetData(), bindings.GetSize()}, darkSet) ==
            rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{20, false}, {8, true}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
        {{ludus::shaders::raster::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float3},
         {ludus::shaders::raster::locations::INPUT_UV, 0, 12, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::raster::locations::INPUT_OFFSET, 1, 0, rhi::RasterVertexFormat::Float2}}};
    rhi::RasterPipelineDescription pipelineDescription{vertexShader,
                                                       fragmentShader,
                                                       layout,
                                                       {streams.GetData(), streams.GetSize()},
                                                       {attributes.GetData(), attributes.GetSize()},
                                                       true,
                                                       hasBlend};
    pipelineDescription.DepthCompare =
        hasReverseDepth == true ? rhi::RasterDepthCompare::Greater : rhi::RasterDepthCompare::Less;
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, pipelineDescription, pipeline) == rhi::RasterStatus::Ready);
    rhi::RasterPipelineHandle offscreenPipeline;
    rhi::TextureHandle attachment;
    rhi::TextureViewHandle attachmentView;
    rhi::BindingSetHandle compositeSet;
    if (hasOffscreen == true)
    {
        const rhi::RasterFormat format = mode == 7   ? rhi::RasterFormat::Rgba8Srgb
                                         : mode == 8 ? rhi::RasterFormat::Rgba16Float
                                                     : rhi::RasterFormat::Rgba8Unorm;
        rhi::TextureDescription attachmentDescription{WIDTH, HEIGHT, format, true};
        REQUIRE(rhi::CreateTexture(owner.Device, attachmentDescription, {}, attachment) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateTextureView(owner.Device, attachment, attachmentView) == rhi::RasterStatus::Ready);
        bindings[0].Buffer = uniform;
        bindings[1].Texture = attachmentView;
        REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {bindings.GetData(), bindings.GetSize()}, compositeSet) ==
                rhi::RasterStatus::Ready);
        pipelineDescription.Target = mode == 7   ? rhi::RasterTarget::Rgba8Srgb
                                     : mode == 8 ? rhi::RasterTarget::Rgba16Float
                                                 : rhi::RasterTarget::Rgba8Unorm;
        REQUIRE(rhi::CreateRasterPipeline(owner.Device, pipelineDescription, offscreenPipeline) ==
                rhi::RasterStatus::Ready);
    }
    const float32 nearDepth = hasReverseDepth == true ? .75F : .25F;
    const float32 farDepth = hasReverseDepth == true ? .25F : .75F;
    const float32 halfWidth = hasIndex32 == true ? .5F : 1;
    const StaticArray<float32, VERTEX_VALUES> points{-halfWidth, -1, nearDepth, 0, 1, -halfWidth, 1,  nearDepth, 0, 0,
                                                     halfWidth,  1,  nearDepth, 1, 0, halfWidth,  -1, nearDepth, 1, 1};
    const StaticArray<float32, VERTEX_VALUES> back{-1, -1, farDepth, 0, 1, -1, 1,  farDepth, 0, 0,
                                                   1,  1,  farDepth, 1, 0, 1,  -1, farDepth, 1, 1};
    // Instance stream advancement is exercised independently from the vertex stream.
    const StaticArray<float32, FLOAT2_VALUES> center{0, 0};
    const StaticArray<float32, CHANNELS> offsets{hasIndex32 == true ? -.5F : 0, 0, hasIndex32 == true ? .5F : 0, 0};
    const StaticArray<uint16, INDEX_COUNT> index16{0, 1, 2, 0, 2, 3};
    const StaticArray<uint32, INDEX_COUNT> index32{0, 1, 2, 0, 2, 3};
    rhi::BufferHandle vertices;
    rhi::BufferHandle background;
    rhi::BufferHandle instances;
    rhi::BufferHandle centerInstance;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(points)}, GetBytes(points), vertices) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(back)}, GetBytes(back), background) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(offsets)}, GetBytes(offsets), instances) ==
            rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(center)}, GetBytes(center), centerInstance) ==
        rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device,
                              {hasIndex32 == true ? rhi::BufferRole::Index32 : rhi::BufferRole::Index16,
                               hasIndex32 == true ? sizeof(index32) : sizeof(index16)},
                              hasIndex32 == true ? GetBytes(index32) : GetBytes(index16),
                              indices) == rhi::RasterStatus::Ready);
    // Detach public ownership while immutable snapshots/pipelines retain native dependencies.
    REQUIRE(rhi::Destroy(owner.Device, texture) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, uniform) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, darkUniform) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, sampler) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, vertexShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, fragmentShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, layout) == rhi::RasterStatus::Ready);
    const float64 clear = hasBlend == true ? .25 : 0;
    REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, {WIDTH, HEIGHT, clear, clear, clear, 1}) ==
            rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.ColorLoad = rhi::RasterLoad::Load;
    pass.ClearDepth = hasReverseDepth == true ? 0.0f : 1.0f;
    if (hasRectangles == true)
    {
        pass.UseViewport = true;
        pass.Viewport = {8, 6, 48, 32};
        pass.UseScissor = true;
        pass.Scissor = {20, 10, 28, 28};
    }
    const uint32 frames = hasIndex32 == true ? 42 : 1;
    for (uint32 frame = 0; frame < frames; ++frame)
    {
        if (hasIndex32 == true && frame >= 40)
        {
            const uint32 width = frame == 40 ? WIDTH + 16 : WIDTH;
            const uint32 height = frame == 40 ? HEIGHT + 8 : HEIGHT;
            REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, {width, height, clear, clear, clear, 1}) ==
                    rhi::DeviceStatus::Ready);
        }
        REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
        if (hasOffscreen == true)
        {
            pass.Color = attachment;
            pass.ColorLoad = rhi::RasterLoad::Clear;
        }
        REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
        StaticArray<rhi::RasterVertexSlice, STREAM_COUNT> slices{
            {{vertices, 0, sizeof(points)}, {instances, 0, sizeof(offsets)}}};
        rhi::RasterDraw draw{hasOffscreen == true ? offscreenPipeline : pipeline,
                             set,
                             {slices.GetData(), slices.GetSize()},
                             indices,
                             0,
                             INDEX_COUNT,
                             4,
                             1};
        draw.InstanceCount = hasIndex32 == true ? 2U : 1U;
        REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
        slices[0] = {background, 0, sizeof(back)};
        slices[1] = {centerInstance, 0, sizeof(center)};
        draw.InstanceCount = 1;
        draw.Bindings = darkSet;
        REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
        if (hasOffscreen == true)
        {
            rhi::RasterPassDescription surfacePass;
            REQUIRE(rhi::BeginRasterPass(owner.Device, surfacePass) == rhi::RasterStatus::Ready);
            slices[0] = {vertices, 0, sizeof(points)};
            draw.Pipeline = pipeline;
            draw.Bindings = compositeSet;
            REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
        }
        REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);
    }
    REQUIRE(rhi::Destroy(owner.Device, pipeline) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, darkSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, vertices) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, background) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, instances) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, centerInstance) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, indices) == rhi::RasterStatus::Ready);
    if (hasOffscreen == true)
    {
        REQUIRE(rhi::Destroy(owner.Device, compositeSet) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(owner.Device, offscreenPipeline) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(owner.Device, attachmentView) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(owner.Device, attachment) == rhi::RasterStatus::Ready);
    }
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
    const int32 expectedHigh = isSrgb == true ? 55 : hasBlend == true ? 160 : 255;
    const int32 expectedLow = hasBlend == true ? 32 : 0;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const bool isVisible = hasRectangles == false || (x >= 20 && x < 48 && y >= 10 && y < 38);
            const bool isRight = hasIndex32 == true ? x % (WIDTH / 2) >= WIDTH / 4 : x >= WIDTH / 2;
            const bool isBottom = y >= (hasRectangles == true ? 22U : HEIGHT / 2);
            const StaticArray<int32, CHANNELS> expected{
                isVisible == true && (isRight == isBottom) ? expectedHigh : expectedLow,
                isVisible == true && isRight == true ? expectedHigh : expectedLow,
                isVisible == true && isBottom == true ? expectedHigh : expectedLow,
                255};
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                const int32 difference = pixels[(usize{y} * WIDTH + x) * CHANNELS + channel] - expected[channel];
                if (difference < -1 || difference > 1)
                {
                    CAPTURE(x, y, channel, expected[channel]);
                    FAIL("Portable raster image differs by more than one UNORM byte");
                }
            }
        }
    }
    owner.CheckDebugMessages();
}

TEST_CASE("Portable line fill draws triangle edges and leaves interiors clear", "[rhi][gpu][portable-raster]")
{
    DeviceOwner owner;
    rhi::RasterCapabilities capabilities;
    REQUIRE(rhi::GetRasterCapabilities(owner.Device, capabilities) == rhi::RasterStatus::Ready);
    if (capabilities.HasLineFill == false)
    {
        SKIP("Device did not enable line fill");
    }
    const rhi::RasterShaderDescription vertex = ludus::shaders::raster::Vertex();
    const rhi::RasterShaderDescription fragment = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle vertexShader;
    rhi::RasterShaderHandle fragmentShader;
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateRasterShader(owner.Device, vertex, vertexShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, fragment, fragmentShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(owner.Device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    const StaticArray<float32, CHANNELS> tint{1, 1, 1, 1};
    rhi::BufferHandle uniform;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Uniform, sizeof(tint)}, GetBytes(tint), uniform) ==
            rhi::RasterStatus::Ready);
    constexpr usize TEXEL_BYTES = 4;
    const StaticArray<uint8, TEXEL_BYTES> white{255, 255, 255, 255};
    rhi::TextureHandle texture;
    RequireReady(owner.Device,
                 texture,
                 rhi::CreateTexture(owner.Device,
                                    {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                    {{white.GetData(), white.GetSize()}, 4},
                                    texture));
    rhi::TextureViewHandle view;
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateTextureView(owner.Device, texture, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    StaticArray<rhi::RasterBindingResource, BINDING_COUNT> bindings{};
    bindings[0] = { .Binding = ludus::shaders::raster::slots::TINT, .Buffer = uniform, .Size = sizeof(tint) };
    bindings[1] = { .Binding = ludus::shaders::raster::slots::IMAGE, .Texture = view };
    bindings[2] = { .Binding = ludus::shaders::raster::slots::IMAGE_SAMPLER, .Sampler = sampler };
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {bindings.GetData(), bindings.GetSize()}, set) ==
            rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{20, false}, {8, true}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
        {{ludus::shaders::raster::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float3},
         {ludus::shaders::raster::locations::INPUT_UV, 0, 12, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::raster::locations::INPUT_OFFSET, 1, 0, rhi::RasterVertexFormat::Float2}}};
    rhi::RasterPipelineDescription description{vertexShader,
                                               fragmentShader,
                                               layout,
                                               {streams.GetData(), streams.GetSize()},
                                               {attributes.GetData(), attributes.GetSize()},
                                               true};
    description.FillMode = rhi::RasterFillMode::Lines;
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, description, pipeline) == rhi::RasterStatus::Ready);
    // A quad spanning the middle half of the target in each axis, split along its rising diagonal.
    constexpr float32 HALF = .5F;
    constexpr float32 DEPTH = .5F;
    const StaticArray<float32, VERTEX_VALUES> points{-HALF, -HALF, DEPTH, 0, 1, -HALF, HALF,  DEPTH, 0, 0,
                                                     HALF,  HALF,  DEPTH, 1, 0, HALF,  -HALF, DEPTH, 1, 1};
    const StaticArray<float32, FLOAT2_VALUES> center{0, 0};
    const StaticArray<uint16, INDEX_COUNT> indices16{0, 1, 2, 0, 2, 3};
    rhi::BufferHandle vertices;
    rhi::BufferHandle instance;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(points)}, GetBytes(points), vertices) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(center)}, GetBytes(center), instance) ==
            rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Index16, sizeof(indices16)}, GetBytes(indices16), indices) ==
        rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, {WIDTH, HEIGHT, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.ColorLoad = rhi::RasterLoad::Load;
    REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexSlice, STREAM_COUNT> slices{
        {{vertices, 0, sizeof(points)}, {instance, 0, sizeof(center)}}};
    const rhi::RasterDraw draw{pipeline, set, {slices.GetData(), slices.GetSize()}, indices, 0, INDEX_COUNT, 4, 1};
    REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
    const auto isLit = [&pixels](uint32 x, uint32 y) { return pixels[(usize{y} * WIDTH + x) * CHANNELS] > 127; };
    // Rasterization rules differ by a pixel between APIs, so each edge is searched within that tolerance.
    constexpr uint32 TOLERANCE = 1;
    const auto hasLitColumn = [&isLit](uint32 column, uint32 y) {
        return isLit(column - TOLERANCE, y) == true || isLit(column, y) == true || isLit(column + TOLERANCE, y) == true;
    };
    const auto hasLitRow = [&isLit](uint32 x, uint32 row) {
        return isLit(x, row - TOLERANCE) == true || isLit(x, row) == true || isLit(x, row + TOLERANCE) == true;
    };
    const uint32 left = WIDTH / 4;
    const uint32 right = WIDTH - WIDTH / 4;
    const uint32 top = HEIGHT / 4;
    const uint32 bottom = HEIGHT - HEIGHT / 4;
    CHECK(hasLitColumn(left, HEIGHT / 2) == true);
    CHECK(hasLitColumn(right, HEIGHT / 2) == true);
    CHECK(hasLitRow(WIDTH / 2 - WIDTH / 8, top) == true);
    CHECK(hasLitRow(WIDTH / 2 - WIDTH / 8, bottom) == true);
    // The shared diagonal passes through the centre; points well off it and the border stay clear.
    CHECK(hasLitColumn(WIDTH / 2, HEIGHT / 2) == true);
    CHECK(isLit(left + WIDTH / 16, bottom - HEIGHT / 16) == false);
    CHECK(isLit(right - WIDTH / 16, top + HEIGHT / 16) == false);
    usize litCount = 0;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            litCount += isLit(x, y) == true ? 1U : 0U;
        }
    }
    // Five one-pixel edges cover far less than the filled quad's quarter of the target.
    const usize filledCount = usize{WIDTH / 2} * (HEIGHT / 2);
    CHECK(litCount > 0);
    CHECK(litCount * 2 < filledCount);
    REQUIRE(rhi::Destroy(owner.Device, pipeline) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, vertices) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, instance) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, indices) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, sampler) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, texture) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, uniform) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, vertexShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, fragmentShader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, layout) == rhi::RasterStatus::Ready);
    owner.CheckDebugMessages();
}
TEST_CASE("Portable attachment passes preserve MRT stencil and selected mip contents", "[rhi][gpu][portable-raster]")
{
    const bool hasStencil = GENERATE(false, true);
    DeviceOwner owner;
    constexpr usize TARGETS = 2;
    constexpr usize MESH_VALUES = 16;
    constexpr usize MESH_ATTRIBUTES = 2;
    const rhi::RasterShaderDescription writer = ludus::shaders::conformance_write::Fragment();
    const rhi::RasterShaderDescription masking = ludus::shaders::conformance_mask::Fragment();
    const rhi::RasterShaderDescription sampling = ludus::shaders::conformance_sample::Fragment();
    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    rhi::RasterShaderHandle maskFragment;
    rhi::RasterShaderHandle sampleFragment;
    rhi::BindingLayoutHandle emptyLayout;
    rhi::BindingLayoutHandle sampleLayout;
    REQUIRE(rhi::CreateRasterShader(owner.Device, ludus::shaders::conformance_write::Vertex(), vertex) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, writer, fragment) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, masking, maskFragment) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(owner.Device, sampling, sampleFragment) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(owner.Device, {}, emptyLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(owner.Device, sampling.Bindings, sampleLayout) == rhi::RasterStatus::Ready);
    rhi::BindingSetHandle emptySet;
    REQUIRE(rhi::CreateBindingSet(owner.Device, emptyLayout, {}, emptySet) == rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexStream, SINGLE_STREAM_COUNT> streams{{{16, false}}};
    const StaticArray<rhi::RasterVertexAttribute, MESH_ATTRIBUTES> attributes{
        {{ludus::shaders::conformance_write::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::conformance_write::locations::INPUT_UV, 0, 8, rhi::RasterVertexFormat::Float2}}};
    const StaticArray<rhi::RasterFormat, TARGETS> formats{rhi::RasterFormat::Rgba8Unorm, rhi::RasterFormat::Rgba8Unorm};
    rhi::RasterPipelineDescription pipelineDescription{vertex,
                                                       fragment,
                                                       emptyLayout,
                                                       {streams.GetData(), streams.GetSize()},
                                                       {attributes.GetData(), attributes.GetSize()}};
    pipelineDescription.ColorFormats = {formats.GetData(), formats.GetSize()};
    pipelineDescription.Stencil = hasStencil;
    pipelineDescription.StencilReference = 7;
    pipelineDescription.StencilFront.Pass = rhi::RasterStencilOperation::Replace;
    pipelineDescription.StencilBack.Pass = rhi::RasterStencilOperation::Zero;
    rhi::RasterPipelineHandle pipeline;
    rhi::RasterPipelineHandle maskPipeline;
    rhi::RasterPipelineHandle samplePipeline;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, pipelineDescription, pipeline) == rhi::RasterStatus::Ready);
    pipelineDescription.Fragment = maskFragment;
    pipelineDescription.StencilFront.Compare = rhi::RasterStencilCompare::Equal;
    pipelineDescription.StencilBack.Compare = rhi::RasterStencilCompare::Equal;
    pipelineDescription.StencilFront.Pass = rhi::RasterStencilOperation::Keep;
    pipelineDescription.StencilWriteMask = 0;
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, pipelineDescription, maskPipeline) == rhi::RasterStatus::Ready);
    pipelineDescription = {vertex,
                           sampleFragment,
                           sampleLayout,
                           {streams.GetData(), streams.GetSize()},
                           {attributes.GetData(), attributes.GetSize()}};
    REQUIRE(rhi::CreateRasterPipeline(owner.Device, pipelineDescription, samplePipeline) == rhi::RasterStatus::Ready);
    const StaticArray<float32, MESH_VALUES> mesh{-1, -1, 0, 1, -1, 1, 0, 0, 1, 1, 1, 0, 1, -1, 1, 1};
    // Counter-clockwise in canonical clip coordinates; front/back stencil must agree across APIs.
    const StaticArray<uint16, INDEX_COUNT> indexData{0, 2, 1, 0, 3, 2};
    rhi::BufferHandle vertices;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Vertex, sizeof(mesh)}, GetBytes(mesh), vertices) ==
            rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(owner.Device, {rhi::BufferRole::Index16, sizeof(indexData)}, GetBytes(indexData), indices) ==
        rhi::RasterStatus::Ready);
    StaticArray<rhi::TextureHandle, TARGETS> textures{};
    StaticArray<rhi::TextureViewHandle, TARGETS> attachments{};
    StaticArray<rhi::TextureViewHandle, TARGETS> sampled{};
    StaticArray<rhi::BindingSetHandle, TARGETS> sets{};
    StaticArray<rhi::RasterColorAttachment, TARGETS> colors{};
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    constexpr uint32 SELECTED_MIP = 1;
    constexpr uint32 ATTACHMENT_EXTENT = 16;
    for (usize target = 0; target < TARGETS; ++target)
    {
        rhi::TextureDescription description{ATTACHMENT_EXTENT, ATTACHMENT_EXTENT, rhi::RasterFormat::Rgba8Unorm, true};
        description.MipLevels = 2;
        description.Stencil = hasStencil == true && target == 0;
        REQUIRE(rhi::CreateTexture(owner.Device, description, {}, textures[target]) == rhi::RasterStatus::Ready);
        const rhi::TextureViewDescription view{ .BaseMip = SELECTED_MIP, .MipCount = 1, .Attachment = true };
        REQUIRE(rhi::CreateTextureView(owner.Device, textures[target], view, attachments[target]) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateTextureView(owner.Device,
                                       textures[target],
                                       { .BaseMip = SELECTED_MIP, .MipCount = 1 },
                                       sampled[target]) == rhi::RasterStatus::Ready);
        const StaticArray<rhi::RasterBindingResource, TARGETS> resources{
            {{ .Binding = ludus::shaders::conformance_sample::slots::COLOR_IMAGE, .Texture = sampled[target] },
             { .Binding = ludus::shaders::conformance_sample::slots::COLOR_SAMPLER, .Sampler = sampler }}};
        REQUIRE(rhi::CreateBindingSet(owner.Device,
                                      sampleLayout,
                                      {resources.GetData(), resources.GetSize()},
                                      sets[target]) == rhi::RasterStatus::Ready);
        colors[target].View = attachments[target];
    }
    const StaticArray<rhi::RasterVertexSlice, SINGLE_STREAM_COUNT> slices{{{vertices, 0, sizeof(mesh)}}};
    rhi::RasterDraw draw{pipeline, emptySet, {slices.GetData(), slices.GetSize()}, indices, 0, INDEX_COUNT, 4, 1};
    REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Colors = colors.GetData();
    pass.ColorCount = TARGETS;
    pass.StencilStore = rhi::RasterStore::Store;
    REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
    if (hasStencil == true)
    {
        for (rhi::RasterColorAttachment& color : colors)
        {
            color.Load = rhi::RasterLoad::Load;
        }
        pass.StencilLoad = rhi::RasterLoad::Load;
        pass.StencilReadOnly = true;
        pass.UseScissor = true;
        pass.Scissor = {0, 0, 4, 8};
        draw.Pipeline = maskPipeline;
        REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
    }
    for (usize target = 0; target < TARGETS; ++target)
    {
        rhi::RasterPassDescription surface;
        surface.ColorLoad = rhi::RasterLoad::Load;
        surface.UseViewport = true;
        surface.Viewport = {static_cast<uint32>(target) * (WIDTH / 2), 0, WIDTH / 2, HEIGHT};
        surface.UseScissor = true;
        surface.Scissor = surface.Viewport;
        REQUIRE(rhi::BeginRasterPass(owner.Device, surface) == rhi::RasterStatus::Ready);
        draw.Pipeline = samplePipeline;
        draw.Bindings = sets[target];
        REQUIRE(rhi::DrawIndexed(owner.Device, draw) == rhi::RasterStatus::Ready);
    }
    REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const bool isSecond = x >= WIDTH / 2;
            const bool isRight = x % (WIDTH / 2) >= WIDTH / 4;
            const bool isBottom = y >= HEIGHT / 2;
            const bool isMasked = hasStencil == true && isRight == false;
            const StaticArray<uint8, CHANNELS> expected{
                static_cast<uint8>(isSecond == false && (isMasked == true || isRight == true) ? 255 : 0),
                static_cast<uint8>(isMasked == true || (isSecond == true && isBottom == true) ? 255 : 0),
                static_cast<uint8>(
                    isMasked == true ? (isSecond == true ? 255 : 0)
                                     : (isSecond == true ? (isRight == true ? 255 : 0) : (isBottom == true ? 255 : 0))),
                255};
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                if (pixels[(usize{y} * WIDTH + x) * CHANNELS + channel] != expected[channel])
                {
                    CAPTURE(x, y, channel, hasStencil);
                    FAIL("MRT/stencil image differs from the shared oracle");
                }
            }
        }
    }
    owner.CheckDebugMessages();
}

TEST_CASE("Portable surface graph preparation precedes frame acquisition", "[rhi][gpu][portable-raster]")
{
    DeviceOwner owner;
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(owner.Device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphPassDescription pass;
    pass.Name = "surface clear before acquisition";
    pass.Attachment.Clear[0] = 1;
    pass.Attachment.Clear[2] = 1;
    REQUIRE(rhi::AddGraphPass(owner.Device, graph, pass) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(owner.Device, graph, report) == rhi::RasterStatus::Ready);
    CHECK(report.LivePasses == 1);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::SetFrameTarget(owner.Device,
                                owner.Surface,
                                { .Width = WIDTH, .Height = HEIGHT, .ShouldPresentToSurface = false }) ==
            rhi::DeviceStatus::Ready);
    CHECK(rhi::ExecuteOrderedGraph(owner.Device, owner.Surface, graph, completion) == rhi::RasterStatus::InvalidState);
    CHECK(completion.IsNull() == true);
    REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginRasterPass(owner.Device, {}) == rhi::RasterStatus::InvalidState);
    REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, { .Width = WIDTH, .Height = HEIGHT }) ==
            rhi::DeviceStatus::Ready);
    REQUIRE(rhi::ExecuteOrderedGraph(owner.Device, owner.Surface, graph, completion) == rhi::RasterStatus::Ready);
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
    REQUIRE(rhi::GetStatus(owner.Device, completion) == rhi::RasterStatus::Ready);
    const StaticArray<uint8, CHANNELS> expected{255, 0, 255, 255};
    for (usize index = 0; index < PIXEL_BYTES; ++index)
    {
        if (pixels[index] != expected[index % CHANNELS])
        {
            CAPTURE(index);
            FAIL("Surface graph did not publish its authored clear");
        }
    }
    owner.CheckDebugMessages();
}

TEST_CASE("Portable ordered compute dispatches feed indirect raster and transfer readback",
          "[rhi][gpu][ordered-compute]")
{
    DeviceOwner owner(true);
    const rhi::DeviceHandle device = owner.Device;
    REQUIRE(rhi::SetFrameTarget(device,
                                owner.Surface,
                                { .Width = WIDTH, .Height = HEIGHT, .ShouldPresentToSurface = false }) ==
            rhi::DeviceStatus::Ready);

    rhi::ComputeCapabilities capabilities;
    REQUIRE(rhi::GetComputeCapabilities(device, capabilities) == rhi::RasterStatus::Ready);
    const usize counterOffset = capabilities.StorageOffsetAlignment;
    Array<uint8> initialCounter;
    REQUIRE(initialCounter.TryResize(counterOffset + sizeof(uint32)) == true);
    rhi::BufferHandle counter;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Storage, initialCounter.GetSize()},
                              {initialCounter.GetData(), initialCounter.GetSize()},
                              counter) == rhi::RasterStatus::Ready);
    constexpr uint32 COUNTER_SEED = 40;
    rhi::TransferTicket update;
    REQUIRE(rhi::RequestBufferUpdate(device,
                                     counter,
                                     counterOffset,
                                     reinterpret_cast<const uint8*>(&COUNTER_SEED),
                                     sizeof(COUNTER_SEED),
                                     update) == rhi::RasterStatus::Pending);
    RequireReady(device, update);
    REQUIRE(rhi::Release(device, update) == rhi::RasterStatus::Ready);

    constexpr uint32 TRIANGLE_INDEX_COUNT = 3;
    constexpr usize TRIANGLE_COORDINATES = TRIANGLE_INDEX_COUNT * FLOAT2_VALUES;
    const StaticArray<float32, TRIANGLE_COORDINATES> initialVertices{};
    const rhi::IndexedIndirectArguments initialArguments{};
    const StaticArray<uint32, TRIANGLE_INDEX_COUNT> initialIndices{0, 1, 2};
    rhi::BufferHandle vertices;
    rhi::BufferHandle arguments;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::StorageVertex, sizeof(initialVertices)},
                              GetBytes(initialVertices),
                              vertices) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::StorageIndirect, sizeof(initialArguments)},
                              {reinterpret_cast<const uint8*>(&initialArguments), sizeof(initialArguments)},
                              arguments) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Index32, sizeof(initialIndices)},
                              GetBytes(initialIndices),
                              indices) == rhi::RasterStatus::Ready);

    const auto makeDispatch = [&](const rhi::RasterShaderDescription& description,
                                  ludus::foundation::BorrowedView<const rhi::RasterBindingResource> resources) {
        rhi::RasterShaderHandle shader;
        rhi::BindingLayoutHandle layout;
        rhi::ComputeDispatch dispatch;
        REQUIRE(rhi::CreateRasterShader(device, description, shader) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingLayout(device, description.Bindings, layout) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingSet(device, layout, resources, dispatch.Bindings) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, dispatch.Pipeline) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, shader) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
        return dispatch;
    };
    const rhi::RasterShaderDescription advanceShader = ludus::shaders::ordered_advance::Compute();
    const rhi::RasterShaderDescription prepareShader = ludus::shaders::ordered_prepare::Compute();
    const rhi::RasterBindingResource counterBinding{advanceShader.Bindings[0].Binding,
                                                    counter,
                                                    counterOffset,
                                                    sizeof(uint32)};
    const StaticArray<rhi::RasterBindingResource, BINDING_COUNT> prepareBindings{{
        {prepareShader.Bindings[0].Binding, counter, counterOffset, sizeof(uint32)},
        {prepareShader.Bindings[1].Binding, vertices, 0, sizeof(initialVertices)},
        {prepareShader.Bindings[2].Binding, arguments, 0, sizeof(initialArguments)},
    }};
    rhi::ComputeDispatch advance = makeDispatch(advanceShader, {&counterBinding, 1});
    rhi::ComputeDispatch prepare = makeDispatch(prepareShader, {prepareBindings.GetData(), prepareBindings.GetSize()});

    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    rhi::BindingLayoutHandle rasterLayout;
    rhi::BindingSetHandle rasterSet;
    rhi::RasterPipelineHandle rasterPipeline;
    REQUIRE(rhi::CreateRasterShader(device, ludus::shaders::ordered_draw::Vertex(), vertex) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(device, ludus::shaders::ordered_draw::Fragment(), fragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device, {}, rasterLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, rasterLayout, {}, rasterSet) == rhi::RasterStatus::Ready);
    constexpr usize COORDINATE_STRIDE = sizeof(float32) * FLOAT2_VALUES;
    const rhi::RasterVertexStream stream{COORDINATE_STRIDE, false};
    const rhi::RasterVertexAttribute attribute{0, 0, 0, rhi::RasterVertexFormat::Float2};
    REQUIRE(rhi::CreateRasterPipeline(device,
                                      {vertex,
                                       fragment,
                                       rasterLayout,
                                       {&stream, 1},
                                       {&attribute, 1},
                                       false,
                                       false,
                                       rhi::RasterTarget::Rgba8Unorm},
                                      rasterPipeline) == rhi::RasterStatus::Ready);
    rhi::TextureHandle target;
    REQUIRE(rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, target) ==
            rhi::RasterStatus::Ready);
    rhi::RasterTextureState targetState;
    REQUIRE(rhi::GetTextureState(device, target, targetState) == rhi::RasterStatus::Ready);

    rhi::OrderedGraph graph;
    rhi::GraphVersion counterInput;
    rhi::GraphVersion vertexInput;
    rhi::GraphVersion indirectInput;
    rhi::GraphVersion indexInput;
    rhi::GraphVersion targetInput;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, counter, counterInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, vertices, vertexInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, arguments, indirectInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, indices, indexInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphTexture(device,
                                    graph,
                                    target,
                                    targetState,
                                    rhi::RasterTextureUse::ColorAttachment,
                                    targetInput) == rhi::RasterStatus::Ready);
    constexpr usize ADVANCE_PASS_COUNT = 2;
    for (usize pass = 0; pass < ADVANCE_PASS_COUNT; ++pass)
    {
        rhi::GraphVersion next;
        REQUIRE(rhi::NextGraphVersion(device, graph, counterInput, next) == rhi::RasterStatus::Ready);
        const rhi::GraphUse use{next,
                                rhi::GraphAccessMode::StorageReadWrite,
                                counterOffset,
                                sizeof(uint32),
                                rhi::RasterVisibility::Compute};
        REQUIRE(rhi::AddGraphPass(device,
                                  graph,
                                  {
                                      .Name = "advance counter",
                                      .Attachment = {},
                                      .Uses = &use,
                                      .UseCount = 1,
                                      .Dispatch = &advance,
                                  }) == rhi::RasterStatus::Ready);
        counterInput = next;
    }

    rhi::GraphVersion vertexOutput;
    rhi::GraphVersion indirectOutput;
    REQUIRE(rhi::NextGraphVersion(device, graph, vertexInput, vertexOutput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, indirectInput, indirectOutput) == rhi::RasterStatus::Ready);
    const StaticArray<rhi::GraphUse, BINDING_COUNT> prepareUses{{
        {counterInput,
         rhi::GraphAccessMode::StorageRead,
         counterOffset,
         sizeof(uint32),
         rhi::RasterVisibility::Compute},
        {vertexOutput,
         rhi::GraphAccessMode::StorageReadWrite,
         0,
         sizeof(initialVertices),
         rhi::RasterVisibility::Compute},
        {indirectOutput,
         rhi::GraphAccessMode::StorageReadWrite,
         0,
         sizeof(initialArguments),
         rhi::RasterVisibility::Compute},
    }};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "prepare indirect draw",
                                  .Attachment = {},
                                  .Uses = prepareUses.GetData(),
                                  .UseCount = prepareUses.GetSize(),
                                  .Dispatch = &prepare,
                              }) == rhi::RasterStatus::Ready);

    rhi::GraphVersion targetOutput;
    REQUIRE(rhi::NextGraphVersion(device, graph, targetInput, targetOutput) == rhi::RasterStatus::Ready);
    constexpr usize DRAW_USE_COUNT = 4;
    const StaticArray<rhi::GraphUse, DRAW_USE_COUNT> drawUses{{
        {vertexOutput, rhi::GraphAccessMode::Vertex, 0, sizeof(initialVertices)},
        {indirectOutput, rhi::GraphAccessMode::Indirect, 0, sizeof(initialArguments)},
        {indexInput, rhi::GraphAccessMode::Index, 0, sizeof(initialIndices)},
        {targetOutput, rhi::GraphAccessMode::ColorWrite},
    }};
    const rhi::RasterVertexSlice slice{vertices, 0, sizeof(initialVertices)};
    const rhi::RasterDraw draw
    {
        .Pipeline = rasterPipeline,
        .Bindings = rasterSet,
        .Vertices = {&slice, 1},
        .Indices = indices,
        .IndexCount = TRIANGLE_INDEX_COUNT,
        .VertexCount = TRIANGLE_INDEX_COUNT,
        .InstanceCount = 1,
        .Indirect = arguments,
    };
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "draw generated triangle",
                                  .Attachment = { .Color = target },
                                  .Uses = drawUses.GetData(),
                                  .UseCount = drawUses.GetSize(),
                                  .Draws = &draw,
                                  .DrawCount = 1,
                              }) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, targetOutput, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == rhi::RasterStatus::Ready);
    REQUIRE(report.ComputePasses == ADVANCE_PASS_COUNT + 1);
    REQUIRE(report.RasterPasses == 1);

    REQUIRE(rhi::Destroy(device, advance.Pipeline) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, advance.Bindings) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, prepare.Pipeline) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, prepare.Bindings) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
#if defined(_WIN32)
    REQUIRE(rhi::ArmGpuPassTimings(device) == rhi::RasterStatus::Ready);
#endif
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, completion) == rhi::RasterStatus::Ready);

    rhi::ReadbackTicket counterReadback;
    REQUIRE(rhi::RequestBufferReadback(device, counter, counterOffset, sizeof(uint32), counterReadback) ==
            rhi::RasterStatus::Pending);
    REQUIRE(rhi::Destroy(device, counter) == rhi::RasterStatus::Ready);
    RequireReady(device, counterReadback);
    uint32 actualCounter = 0;
    REQUIRE(
        rhi::CopyReadback(device, counterReadback, reinterpret_cast<uint8*>(&actualCounter), sizeof(actualCounter)) ==
        rhi::RasterStatus::Ready);
    CHECK(actualCounter == COUNTER_SEED + ADVANCE_PASS_COUNT);
    REQUIRE(rhi::Release(device, counterReadback) == rhi::RasterStatus::Ready);

    constexpr usize ROW_BYTES = WIDTH * CHANNELS;
    rhi::ReadbackTicket imageReadback;
    REQUIRE(rhi::RequestTextureReadback(device, target, {0, 0, 0, WIDTH, HEIGHT}, ROW_BYTES, imageReadback) ==
            rhi::RasterStatus::Pending);
    RequireReady(device, imageReadback);
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::CopyReadback(device, imageReadback, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
    const StaticArray<uint8, CHANNELS> expected{0, 255, 0, 255};
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        if (pixels[index] != expected[index % CHANNELS])
        {
            CAPTURE(index);
            FAIL("Indirect triangle did not cover the offscreen image");
        }
    }
    REQUIRE(rhi::Release(device, imageReadback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetStatus(device, completion) == rhi::RasterStatus::Ready);
#if defined(_WIN32)
    rhi::GpuPassTimings timings;
    REQUIRE(rhi::GetGpuPassTimings(device, timings) == rhi::RasterStatus::Ready);
    REQUIRE(timings.State == rhi::GpuTimingState::Available);
    REQUIRE(timings.Count == report.ComputePasses + report.RasterPasses);
    CHECK(timings.DroppedPasses == 0);
    for (usize index = 0; index < timings.Count; ++index)
    {
        const rhi::GpuPassTiming& timing = timings.Passes[index];
        CHECK(timing.Timing.State == rhi::GpuTimingState::Available);
        CHECK(timing.Timing.DurationNanoseconds >= 0);
        const bool isCompute = index < report.ComputePasses;
        CHECK(timing.Kind == (isCompute == true ? rhi::GpuPassKind::Compute : rhi::GpuPassKind::Raster));
        const char* expectedName = index < ADVANCE_PASS_COUNT ? "advance counter"
                                   : isCompute == true        ? "prepare indirect draw"
                                                              : "draw generated triangle";
        CHECK(std::string_view(timing.Scope.Name.GetData()) == expectedName);
    }
#endif
    owner.CheckDebugMessages();
}

// R12a: one kernel writes indexed commands with FirstIndex/BaseVertex/FirstInstance, a
// stride-separated zero-instance command, a non-indexed command and two dispatch argument
// records. Indirect dispatches mark groups; the raster pass consumes every command without a
// CPU readback of the arguments. The image must match the direct-draw oracle: green left
// half, blue right half. A wrong stride, ignored offset or executed empty command shows red
// or black pixels; a wrong dispatch count shows in the marks.
TEST_CASE("Portable byte-addressed storage layouts bind one buffer for a writer and a reader",
          "[rhi][gpu][ordered-compute]")
{
    // A record above the Direct3D 12 structured stride limit is declared byte-addressed. Direct3D 12
    // creates raw views for it; Vulkan and Metal bind the same buffer range as for a structured record.
    DeviceOwner owner(true);
    const rhi::DeviceHandle device = owner.Device;
    constexpr usize OVERSIZED_RECORD_BYTES = 9232;
    constexpr uint32 STORAGE_BINDING = 0;
    rhi::RasterBinding write
    {
        .Binding = STORAGE_BINDING,
        .Kind = rhi::RasterBindingKind::StorageReadWrite,
        .Visibility = rhi::RasterVisibility::Compute,
        .MinSize = OVERSIZED_RECORD_BYTES,
        .IsByteAddressed = true,
    };
    rhi::RasterBinding read = write;
    read.Kind = rhi::RasterBindingKind::StorageRead;
    rhi::BindingLayoutHandle writeLayout;
    rhi::BindingLayoutHandle readLayout;
    REQUIRE(rhi::CreateBindingLayout(device, {&write, 1}, writeLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device, {&read, 1}, readLayout) == rhi::RasterStatus::Ready);
    const StaticArray<uint8, OVERSIZED_RECORD_BYTES> bytes{};
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Storage, bytes.GetSize()}, GetBytes(bytes), buffer) ==
            rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{STORAGE_BINDING, buffer, 0, bytes.GetSize()};
    rhi::BindingSetHandle writeSet;
    rhi::BindingSetHandle readSet;
    REQUIRE(rhi::CreateBindingSet(device, writeLayout, {&resource, 1}, writeSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, readLayout, {&resource, 1}, readSet) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, writeSet) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, readSet) == rhi::RasterStatus::Ready);
    // Only storage buffers have a byte-addressed declaration.
    write.Kind = rhi::RasterBindingKind::UniformBuffer;
    rhi::BindingLayoutHandle rejected;
    CHECK(rhi::CreateBindingLayout(device, {&write, 1}, rejected) == rhi::RasterStatus::InvalidDescription);
    CHECK(rhi::GetStatus(device, rejected) == rhi::RasterStatus::InvalidHandle);
    REQUIRE(rhi::Destroy(device, readSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, writeSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, readLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, writeLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    owner.CheckDebugMessages();
}

TEST_CASE("Portable R12a indirect commands honor offsets, counts, strides and dispatch arguments",
          "[rhi][gpu][indirect]")
{
    DeviceOwner owner(true);
    const rhi::DeviceHandle device = owner.Device;
#if defined(_WIN32)
    REQUIRE(rhi::SetFrameTarget(device,
                                owner.Surface,
                                { .Width = WIDTH, .Height = HEIGHT, .ShouldPresentToSurface = false }) ==
            rhi::DeviceStatus::Ready);
#endif
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
    const rhi::IndirectCapabilities& indirect = info.Profile.Indirect;
    REQUIRE(indirect.ArgumentAlignment == sizeof(uint32));
    REQUIRE(indirect.MaxCommandsPerDraw >= 2);
    if (indirect.HasNonIndexedDraws == false || indirect.HasDrawOffsets == false ||
        indirect.HasFirstInstance == false || indirect.HasIndirectDispatch == false)
    {
        SKIP("The enabled device profile does not admit every R12a indirect operation");
    }

    // Byte layout written by indirect_commands.lusl.
    constexpr usize ARGUMENT_BYTES = 112;
    constexpr usize INDEXED_STRIDE = 40;
    constexpr uint32 INDEXED_COMMANDS = 2;
    constexpr usize NON_INDEXED_OFFSET = 64;
    constexpr usize DISPATCH_OFFSET = 80;
    constexpr usize EMPTY_DISPATCH_OFFSET = 96;
    constexpr usize DRAW_ARGUMENT_SPAN = NON_INDEXED_OFFSET + sizeof(rhi::DrawIndirectArguments);
    constexpr uint32 MARK_COUNT = 4;
    constexpr uint32 MARKED_GROUPS = 3;
    constexpr uint32 MARK_BASE = 100;
    constexpr usize MARK_BYTES = MARK_COUNT * sizeof(uint32);

    // Positions: 0..3 off-image (reached only if BaseVertex were ignored), 4..7 left quad,
    // 8..13 right quad as two non-indexed triangles, 14..17 a red full-image quad.
    constexpr float32 OFF = 4;
    constexpr usize POSITION_VALUES = 36;
    const StaticArray<float32, POSITION_VALUES> positionValues{
        OFF, OFF, OFF, OFF, OFF, OFF, OFF, OFF,             // off-image
        -1,  -1,  0,   -1,  0,   1,   -1,  1,               // left quad
        0,   -1,  1,   -1,  1,   1,   0,   -1,  1, 1, 0, 1, // right triangles
        -1,  -1,  1,   -1,  1,   1,   -1,  1,               // full image
    };
    constexpr uint32 VERTEX_COUNT = POSITION_VALUES / FLOAT2_VALUES;
    constexpr usize COLOR_VALUES = 12;
    const StaticArray<float32, COLOR_VALUES> colorValues{1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
    constexpr uint32 INSTANCE_COUNT = COLOR_VALUES / CHANNELS;
    // The first three indices are skipped by FirstIndex.
    constexpr usize INDEX_VALUES = 9;
    const StaticArray<uint32, INDEX_VALUES> indexValues{0, 0, 0, 0, 1, 2, 0, 2, 3};

    Array<uint8> zeroArguments;
    REQUIRE(zeroArguments.TryResize(ARGUMENT_BYTES) == true);
    const StaticArray<uint32, MARK_COUNT> zeroMarks{};
    rhi::BufferHandle arguments;
    rhi::BufferHandle marks;
    rhi::BufferHandle emptyMarks;
    rhi::BufferHandle positions;
    rhi::BufferHandle colors;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::StorageIndirect, ARGUMENT_BYTES},
                              {zeroArguments.GetData(), zeroArguments.GetSize()},
                              arguments) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Storage, MARK_BYTES}, GetBytes(zeroMarks), marks) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Storage, MARK_BYTES}, GetBytes(zeroMarks), emptyMarks) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Vertex, sizeof(positionValues)},
                              GetBytes(positionValues),
                              positions) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Vertex, sizeof(colorValues)}, GetBytes(colorValues), colors) ==
            rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(device, {rhi::BufferRole::Index32, sizeof(indexValues)}, GetBytes(indexValues), indices) ==
        rhi::RasterStatus::Ready);

    const auto makeDispatch = [&](const rhi::RasterShaderDescription& description,
                                  uint32 slot,
                                  rhi::BufferHandle buffer,
                                  usize size) {
        rhi::RasterShaderHandle shader;
        rhi::BindingLayoutHandle layout;
        rhi::ComputeDispatch dispatch;
        REQUIRE(description.Bindings.GetSize() == 1);
        const rhi::RasterBindingResource resource{slot, buffer, 0, size};
        REQUIRE(rhi::CreateRasterShader(device, description, shader) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingLayout(device, description.Bindings, layout) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingSet(device, layout, {&resource, 1}, dispatch.Bindings) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, dispatch.Pipeline) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, shader) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
        return dispatch;
    };
    const rhi::ComputeDispatch prepare = makeDispatch(ludus::shaders::indirect_prepare::Compute(),
                                                      ludus::shaders::indirect_prepare::slots::ARGUMENTS,
                                                      arguments,
                                                      ARGUMENT_BYTES);
    rhi::ComputeDispatch mark = makeDispatch(ludus::shaders::indirect_mark::Compute(),
                                             ludus::shaders::indirect_mark::slots::MARKS,
                                             marks,
                                             MARK_BYTES);
    rhi::ComputeDispatch emptyMark = makeDispatch(ludus::shaders::indirect_mark::Compute(),
                                                  ludus::shaders::indirect_mark::slots::MARKS,
                                                  emptyMarks,
                                                  MARK_BYTES);
    for (rhi::ComputeDispatch* dispatch : {&mark, &emptyMark})
    {
        dispatch->Groups[0] = MARK_COUNT;
        dispatch->Indirect = arguments;
    }
    mark.IndirectOffset = DISPATCH_OFFSET;
    emptyMark.IndirectOffset = EMPTY_DISPATCH_OFFSET;

    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    rhi::BindingLayoutHandle rasterLayout;
    rhi::BindingSetHandle rasterSet;
    rhi::RasterPipelineHandle rasterPipeline;
    REQUIRE(rhi::CreateRasterShader(device, ludus::shaders::indirect_draw::Vertex(), vertex) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(device, ludus::shaders::indirect_draw::Fragment(), fragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device, {}, rasterLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, rasterLayout, {}, rasterSet) == rhi::RasterStatus::Ready);
    constexpr uint32 POSITION_STRIDE = sizeof(float32) * FLOAT2_VALUES;
    constexpr uint32 COLOR_STRIDE = sizeof(float32) * CHANNELS;
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{POSITION_STRIDE, false}, {COLOR_STRIDE, true}}};
    const StaticArray<rhi::RasterVertexAttribute, STREAM_COUNT> attributes{
        {{ludus::shaders::indirect_draw::locations::INPUT_POSITION_CLIP, 0, 0, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::indirect_draw::locations::INPUT_COLOR, 1, 0, rhi::RasterVertexFormat::Float4}}};
    REQUIRE(rhi::CreateRasterPipeline(device,
                                      {vertex,
                                       fragment,
                                       rasterLayout,
                                       {streams.GetData(), streams.GetSize()},
                                       {attributes.GetData(), attributes.GetSize()},
                                       false,
                                       false,
                                       rhi::RasterTarget::Rgba8Unorm},
                                      rasterPipeline) == rhi::RasterStatus::Ready);
    rhi::TextureHandle target;
    REQUIRE(rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, target) ==
            rhi::RasterStatus::Ready);
    rhi::RasterTextureState targetState;
    REQUIRE(rhi::GetTextureState(device, target, targetState) == rhi::RasterStatus::Ready);

    rhi::OrderedGraph graph;
    rhi::GraphVersion argumentsInput;
    rhi::GraphVersion marksInput;
    rhi::GraphVersion emptyMarksInput;
    rhi::GraphVersion positionsInput;
    rhi::GraphVersion colorsInput;
    rhi::GraphVersion indicesInput;
    rhi::GraphVersion targetInput;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, arguments, argumentsInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, marks, marksInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, emptyMarks, emptyMarksInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, positions, positionsInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, colors, colorsInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, indices, indicesInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphTexture(device,
                                    graph,
                                    target,
                                    targetState,
                                    rhi::RasterTextureUse::ColorAttachment,
                                    targetInput) == rhi::RasterStatus::Ready);

    rhi::GraphVersion argumentsOutput;
    REQUIRE(rhi::NextGraphVersion(device, graph, argumentsInput, argumentsOutput) == rhi::RasterStatus::Ready);
    const rhi::GraphUse prepareUse{argumentsOutput,
                                   rhi::GraphAccessMode::StorageReadWrite,
                                   0,
                                   ARGUMENT_BYTES,
                                   rhi::RasterVisibility::Compute};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "write indirect commands",
                                  .Attachment = {},
                                  .Uses = &prepareUse,
                                  .UseCount = 1,
                                  .Dispatch = &prepare,
                              }) == rhi::RasterStatus::Ready);
    rhi::GraphVersion marksOutput;
    rhi::GraphVersion emptyMarksOutput;
    REQUIRE(rhi::NextGraphVersion(device, graph, marksInput, marksOutput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, emptyMarksInput, emptyMarksOutput) == rhi::RasterStatus::Ready);
    const StaticArray<rhi::GraphUse, 2> markUses{{
        {marksOutput, rhi::GraphAccessMode::StorageReadWrite, 0, MARK_BYTES, rhi::RasterVisibility::Compute},
        {argumentsOutput, rhi::GraphAccessMode::Indirect, DISPATCH_OFFSET, sizeof(rhi::DispatchIndirectArguments)},
    }};
    const StaticArray<rhi::GraphUse, 2> emptyMarkUses{{
        {emptyMarksOutput, rhi::GraphAccessMode::StorageReadWrite, 0, MARK_BYTES, rhi::RasterVisibility::Compute},
        {argumentsOutput,
         rhi::GraphAccessMode::Indirect,
         EMPTY_DISPATCH_OFFSET,
         sizeof(rhi::DispatchIndirectArguments)},
    }};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "indirect dispatch",
                                  .Attachment = {},
                                  .Uses = markUses.GetData(),
                                  .UseCount = markUses.GetSize(),
                                  .Dispatch = &mark,
                              }) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "empty indirect dispatch",
                                  .Attachment = {},
                                  .Uses = emptyMarkUses.GetData(),
                                  .UseCount = emptyMarkUses.GetSize(),
                                  .Dispatch = &emptyMark,
                              }) == rhi::RasterStatus::Ready);

    rhi::GraphVersion targetOutput;
    REQUIRE(rhi::NextGraphVersion(device, graph, targetInput, targetOutput) == rhi::RasterStatus::Ready);
    constexpr usize DRAW_USE_COUNT = 5;
    const StaticArray<rhi::GraphUse, DRAW_USE_COUNT> drawUses{{
        {positionsInput, rhi::GraphAccessMode::Vertex, 0, sizeof(positionValues)},
        {colorsInput, rhi::GraphAccessMode::Vertex, 0, sizeof(colorValues)},
        {indicesInput, rhi::GraphAccessMode::Index, 0, sizeof(indexValues)},
        // One declaration covers both packets: indexed commands at 0 and 40, non-indexed at 64.
        {argumentsOutput, rhi::GraphAccessMode::Indirect, 0, DRAW_ARGUMENT_SPAN},
        {targetOutput, rhi::GraphAccessMode::ColorWrite},
    }};
    const StaticArray<rhi::RasterVertexSlice, STREAM_COUNT> slices{{
        {positions, 0, sizeof(positionValues)},
        {colors, 0, sizeof(colorValues)},
    }};
    const rhi::RasterDraw indexedDraw
    {
        .Pipeline = rasterPipeline,
        .Bindings = rasterSet,
        .Vertices = {slices.GetData(), slices.GetSize()},
        .Indices = indices,
        .IndexCount = static_cast<uint32>(INDEX_VALUES),
        .VertexCount = VERTEX_COUNT,
        .InstanceCount = INSTANCE_COUNT,
        .Indirect = arguments,
        .IndirectCount = INDEXED_COMMANDS,
        .IndirectStride = INDEXED_STRIDE,
    };
    rhi::RasterDraw nonIndexedDraw = indexedDraw;
    nonIndexedDraw.Indices = {};
    nonIndexedDraw.IndexCount = 0;
    nonIndexedDraw.IndirectOffset = NON_INDEXED_OFFSET;
    nonIndexedDraw.IndirectCount = 1;
    nonIndexedDraw.IndirectStride = 0;
    const StaticArray<rhi::RasterDraw, 2> draws{{indexedDraw, nonIndexedDraw}};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "draw indirect commands",
                                  .Attachment = { .Color = target },
                                  .Uses = drawUses.GetData(),
                                  .UseCount = drawUses.GetSize(),
                                  .Draws = draws.GetData(),
                                  .DrawCount = draws.GetSize(),
                              }) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, targetOutput, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, marksOutput, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, emptyMarksOutput, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == rhi::RasterStatus::Ready);
    REQUIRE(report.ComputePasses == 3);
    REQUIRE(report.RasterPasses == 1);
    REQUIRE(report.DrawCount == draws.GetSize());

    // The compiled graph retains every pipeline and binding snapshot through submission.
    const StaticArray<rhi::ComputeDispatch, 3> owners{{prepare, mark, emptyMark}};
    for (rhi::ComputeDispatch owned : owners)
    {
        REQUIRE(rhi::Destroy(device, owned.Pipeline) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, owned.Bindings) == rhi::RasterStatus::Ready);
    }
    rhi::SubmissionToken completion;
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, completion) == rhi::RasterStatus::Ready);

    for (const bool isEmpty : {false, true})
    {
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestBufferReadback(device, isEmpty == true ? emptyMarks : marks, 0, MARK_BYTES, ticket) ==
                rhi::RasterStatus::Pending);
        RequireReady(device, ticket);
        StaticArray<uint32, MARK_COUNT> actual{};
        REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(actual.GetData()), MARK_BYTES) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
        for (uint32 group = 0; group < MARK_COUNT; ++group)
        {
            CAPTURE(isEmpty, group);
            const uint32 expected = isEmpty == false && group < MARKED_GROUPS ? MARK_BASE + group : 0;
            CHECK(actual[group] == expected);
        }
    }

    constexpr usize ROW_BYTES = WIDTH * CHANNELS;
    rhi::ReadbackTicket imageReadback;
    REQUIRE(rhi::RequestTextureReadback(device, target, {0, 0, 0, WIDTH, HEIGHT}, ROW_BYTES, imageReadback) ==
            rhi::RasterStatus::Pending);
    RequireReady(device, imageReadback);
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    REQUIRE(rhi::CopyReadback(device, imageReadback, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, imageReadback) == rhi::RasterStatus::Ready);
    const StaticArray<uint8, CHANNELS> left{0, 255, 0, 255};
    const StaticArray<uint8, CHANNELS> right{0, 0, 255, 255};
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const usize column = (index / CHANNELS) % WIDTH;
        const StaticArray<uint8, CHANNELS>& expected = column < WIDTH / 2 ? left : right;
        if (pixels[index] != expected[index % CHANNELS])
        {
            CAPTURE(index, column);
            FAIL("R12a indirect image differs from the direct-draw oracle");
        }
    }
    REQUIRE(rhi::GetStatus(device, completion) == rhi::RasterStatus::Ready);
    owner.CheckDebugMessages();
}

namespace
{
constexpr usize STORAGE_LAYOUT_CAPACITY = 4;
// Vertex and fragment reflection share one group-zero layout; binding numbers are distinct.
usize MergeStageBindings(const rhi::RasterShaderDescription& vertex,
                         const rhi::RasterShaderDescription& fragment,
                         StaticArray<rhi::RasterBinding, STORAGE_LAYOUT_CAPACITY>& outBindings)
{
    usize count = 0;
    for (const rhi::RasterShaderDescription* stage : {&vertex, &fragment})
    {
        for (usize i = 0; i < stage->Bindings.GetSize(); ++i)
        {
            REQUIRE(count < outBindings.GetSize());
            outBindings[count++] = stage->Bindings[i];
        }
    }
    return count;
}
void RequireReadback(rhi::DeviceHandle device, rhi::ReadbackTicket ticket, uint8* outBytes, usize size)
{
    RequireReady(device, ticket);
    REQUIRE(rhi::CopyReadback(device, ticket, outBytes, size) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
}
void RequireUniformPixels(const StaticArray<uint8, PIXEL_BYTES>& pixels,
                          const StaticArray<uint8, CHANNELS>& expected,
                          const char* failure)
{
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        if (pixels[index] != expected[index % CHANNELS])
        {
            CAPTURE(index, failure);
            FAIL("R12b storage image differs from the shared oracle");
        }
    }
}
} // namespace

// R12b: target-reflected raster storage. The vertex stage reads positions from storage, the
// fragment stage writes a coverage buffer and a write-only storage texture, compute writes a
// second storage texture, and a later pass samples the fragment-written texture. Every write
// is declared in the ordered graph; readbacks check the complete results on each backend.
TEST_CASE("Portable raster storage buffers and textures follow declared graph writes", "[rhi][gpu][raster-storage]")
{
    DeviceOwner owner(true);
    const rhi::DeviceHandle device = owner.Device;
#if defined(_WIN32)
    REQUIRE(rhi::SetFrameTarget(device,
                                owner.Surface,
                                { .Width = WIDTH, .Height = HEIGHT, .ShouldPresentToSurface = false }) ==
            rhi::DeviceStatus::Ready);
#endif
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
    const rhi::RasterStorageCapabilities& storage = info.Profile.RasterStorage;
    if (storage.HasFragmentStorageWrites == false || storage.MaxFragmentStorageTextures == 0 ||
        storage.MaxVertexStorageBuffers == 0 || storage.MaxComputeStorageTextures == 0)
    {
        SKIP("The enabled device profile does not admit R12b raster storage");
    }
    REQUIRE(info.Profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba8Unorm)].Uses.Storage == true);

    constexpr usize TRIANGLE_COORDINATES = 6;
    constexpr float32 OVERSCAN_EDGE = 3;
    const StaticArray<float32, TRIANGLE_COORDINATES> positionValues{-1, -1, -1, OVERSCAN_EDGE, OVERSCAN_EDGE, -1};
    constexpr uint32 TRIANGLE_INDEX_COUNT = 3;
    const StaticArray<uint32, TRIANGLE_INDEX_COUNT> indexValues{0, 1, 2};
    constexpr usize COVERAGE_BYTES = usize{WIDTH} * HEIGHT * sizeof(uint32);
    Array<uint8> zeroCoverage;
    REQUIRE(zeroCoverage.TryResize(COVERAGE_BYTES) == true);
    Array<uint8> zeroPixels;
    REQUIRE(zeroPixels.TryResize(PIXEL_BYTES) == true);
    rhi::BufferHandle positions;
    rhi::BufferHandle coverage;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Storage, sizeof(positionValues)},
                              GetBytes(positionValues),
                              positions) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device,
                              {rhi::BufferRole::Storage, COVERAGE_BYTES},
                              {zeroCoverage.GetData(), zeroCoverage.GetSize()},
                              coverage) == rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CreateBuffer(device, {rhi::BufferRole::Index32, sizeof(indexValues)}, GetBytes(indexValues), indices) ==
        rhi::RasterStatus::Ready);

    constexpr usize ROW_BYTES = usize{WIDTH} * CHANNELS;
    const rhi::TextureUpload zeroUpload{{zeroPixels.GetData(), zeroPixels.GetSize()}, ROW_BYTES};
    rhi::TextureHandle fragmentImage;
    rhi::TextureHandle computeImage;
    const rhi::TextureDescription storageImage{ .Width = WIDTH, .Height = HEIGHT, .IsStorage = true };
    RequireReady(device, fragmentImage, rhi::CreateTexture(device, storageImage, zeroUpload, fragmentImage));
    RequireReady(device, computeImage, rhi::CreateTexture(device, storageImage, zeroUpload, computeImage));
    rhi::TextureViewHandle fragmentStorageView;
    rhi::TextureViewHandle fragmentSampledView;
    rhi::TextureViewHandle computeStorageView;
    REQUIRE(rhi::CreateTextureView(device, fragmentImage, { .IsStorage = true }, fragmentStorageView) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateTextureView(device, fragmentImage, fragmentSampledView) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateTextureView(device, computeImage, { .IsStorage = true }, computeStorageView) ==
            rhi::RasterStatus::Ready);
    rhi::BindingSetHandle rejected;

    // Shared reflection drives every layout; no backend-specific binding table is authored here.
    const rhi::RasterShaderDescription writeVertex = ludus::shaders::raster_storage_write::Vertex();
    const rhi::RasterShaderDescription writeFragment = ludus::shaders::raster_storage_write::Fragment();
    const rhi::RasterShaderDescription sampleVertex = ludus::shaders::raster_storage_sample::Vertex();
    const rhi::RasterShaderDescription sampleFragment = ludus::shaders::raster_storage_sample::Fragment();
    const rhi::RasterShaderDescription computeShader = ludus::shaders::raster_storage_compute::Compute();
    const auto makePipeline = [&](const rhi::RasterShaderDescription& vertexDescription,
                                  const rhi::RasterShaderDescription& fragmentDescription,
                                  rhi::BindingLayoutHandle& outLayout) {
        // Elements use their default member initializers; the check misreports them as zero enums.
        // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
        StaticArray<rhi::RasterBinding, STORAGE_LAYOUT_CAPACITY> bindings{};
        const usize count = MergeStageBindings(vertexDescription, fragmentDescription, bindings);
        rhi::RasterShaderHandle vertex;
        rhi::RasterShaderHandle fragment;
        RequireReady(device, vertex, rhi::CreateRasterShader(device, vertexDescription, vertex));
        RequireReady(device, fragment, rhi::CreateRasterShader(device, fragmentDescription, fragment));
        REQUIRE(rhi::CreateBindingLayout(device, {bindings.GetData(), count}, outLayout) == rhi::RasterStatus::Ready);
        rhi::RasterPipelineHandle pipeline;
        RequireReady(device,
                     pipeline,
                     rhi::CreateRasterPipeline(device,
                                               {
                                                   .Vertex = vertex,
                                                   .Fragment = fragment,
                                                   .Layout = outLayout,
                                                   .Streams = {},
                                                   .Attributes = {},
                                                   .Target = rhi::RasterTarget::Rgba8Unorm,
                                               },
                                               pipeline));
        REQUIRE(rhi::Destroy(device, vertex) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, fragment) == rhi::RasterStatus::Ready);
        return pipeline;
    };
    rhi::BindingLayoutHandle writeLayout;
    rhi::BindingLayoutHandle sampleLayout;
    const rhi::RasterPipelineHandle writePipeline = makePipeline(writeVertex, writeFragment, writeLayout);
    const rhi::RasterPipelineHandle samplePipeline = makePipeline(sampleVertex, sampleFragment, sampleLayout);
    constexpr usize WRITE_BINDING_COUNT = 3;
    const StaticArray<rhi::RasterBindingResource, WRITE_BINDING_COUNT> writeResources{{
        { .Binding = writeVertex.Bindings[0].Binding, .Buffer = positions, .Size = sizeof(positionValues) },
        { .Binding = writeFragment.Bindings[0].Binding, .Buffer = coverage, .Size = COVERAGE_BYTES },
        { .Binding = writeFragment.Bindings[1].Binding, .Texture = fragmentStorageView },
    }};
    rhi::BindingSetHandle writeSet;
    REQUIRE(
        rhi::CreateBindingSet(device, writeLayout, {writeResources.GetData(), writeResources.GetSize()}, writeSet) ==
        rhi::RasterStatus::Ready);
    // A sampled view cannot satisfy a storage binding, and the storage view cannot be sampled.
    StaticArray<rhi::RasterBindingResource, WRITE_BINDING_COUNT> wrongResources = writeResources;
    wrongResources[2].Texture = fragmentSampledView;
    CHECK(rhi::CreateBindingSet(device, writeLayout, {wrongResources.GetData(), wrongResources.GetSize()}, rejected) ==
          rhi::RasterStatus::InvalidDescription);
    constexpr usize SAMPLE_BINDING_COUNT = 2;
    StaticArray<rhi::RasterBindingResource, SAMPLE_BINDING_COUNT> sampleResources{{
        { .Binding = sampleVertex.Bindings[0].Binding, .Buffer = positions, .Size = sizeof(positionValues) },
        { .Binding = sampleFragment.Bindings[0].Binding, .Texture = fragmentStorageView },
    }};
    CHECK(
        rhi::CreateBindingSet(device, sampleLayout, {sampleResources.GetData(), sampleResources.GetSize()}, rejected) ==
        rhi::RasterStatus::InvalidDescription);
    sampleResources[1].Texture = fragmentSampledView;
    rhi::BindingSetHandle sampleSet;
    REQUIRE(rhi::CreateBindingSet(device,
                                  sampleLayout,
                                  {sampleResources.GetData(), sampleResources.GetSize()},
                                  sampleSet) == rhi::RasterStatus::Ready);

    rhi::RasterShaderHandle compute;
    rhi::BindingLayoutHandle computeLayout;
    rhi::ComputeDispatch dispatch;
    RequireReady(device, compute, rhi::CreateRasterShader(device, computeShader, compute));
    REQUIRE(rhi::CreateBindingLayout(device, computeShader.Bindings, computeLayout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource computeResource
    {
        .Binding = computeShader.Bindings[0].Binding,
        .Texture = computeStorageView,
    };
    REQUIRE(rhi::CreateBindingSet(device, computeLayout, {&computeResource, 1}, dispatch.Bindings) ==
            rhi::RasterStatus::Ready);
    RequireReady(device,
                 dispatch.Pipeline,
                 rhi::CreateComputePipeline(device, {compute, computeLayout}, dispatch.Pipeline));
    constexpr uint32 GROUP_EXTENT = 8;
    dispatch.Groups[0] = WIDTH / GROUP_EXTENT;
    dispatch.Groups[1] = HEIGHT / GROUP_EXTENT;

    rhi::TextureHandle writeTarget;
    rhi::TextureHandle sampleTarget;
    REQUIRE(rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, writeTarget) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, sampleTarget) ==
            rhi::RasterStatus::Ready);

    const rhi::RasterDraw writeDraw
    {
        .Pipeline = writePipeline,
        .Bindings = writeSet,
        .Vertices = {},
        .Indices = indices,
        .IndexCount = TRIANGLE_INDEX_COUNT,
        .VertexCount = TRIANGLE_INDEX_COUNT,
        .InstanceCount = 1,
    };
    rhi::RasterDraw sampleDraw = writeDraw;
    sampleDraw.Pipeline = samplePipeline;
    sampleDraw.Bindings = sampleSet;

    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    const auto importTexture = [&](rhi::TextureHandle texture, rhi::RasterTextureUse finalUse) {
        rhi::RasterTextureState state;
        REQUIRE(rhi::GetTextureState(device, texture, state) == rhi::RasterStatus::Ready);
        rhi::GraphVersion version;
        REQUIRE(rhi::ImportGraphTexture(device, graph, texture, state, finalUse, version) == rhi::RasterStatus::Ready);
        return version;
    };
    const auto nextVersion = [&](rhi::GraphVersion version) {
        rhi::GraphVersion next;
        REQUIRE(rhi::NextGraphVersion(device, graph, version, next) == rhi::RasterStatus::Ready);
        return next;
    };
    rhi::GraphVersion positionInput;
    rhi::GraphVersion coverageInput;
    rhi::GraphVersion indexInput;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, positions, positionInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, coverage, coverageInput) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, indices, indexInput) == rhi::RasterStatus::Ready);
    const rhi::GraphVersion fragmentImageInput = importTexture(fragmentImage, rhi::RasterTextureUse::SampledBoth);
    const rhi::GraphVersion computeImageInput = importTexture(computeImage, rhi::RasterTextureUse::SampledBoth);
    const rhi::GraphVersion writeTargetInput = importTexture(writeTarget, rhi::RasterTextureUse::ColorAttachment);
    const rhi::GraphVersion sampleTargetInput = importTexture(sampleTarget, rhi::RasterTextureUse::ColorAttachment);
    const rhi::GraphVersion coverageOutput = nextVersion(coverageInput);
    const rhi::GraphVersion fragmentImageOutput = nextVersion(fragmentImageInput);
    const rhi::GraphVersion computeImageOutput = nextVersion(computeImageInput);
    const rhi::GraphVersion writeTargetOutput = nextVersion(writeTargetInput);
    const rhi::GraphVersion sampleTargetOutput = nextVersion(sampleTargetInput);

    constexpr usize WRITE_USE_COUNT = 5;
    StaticArray<rhi::GraphUse, WRITE_USE_COUNT> writeUses{{
        {positionInput, rhi::GraphAccessMode::StorageRead, 0, sizeof(positionValues), rhi::RasterVisibility::Vertex},
        {coverageOutput, rhi::GraphAccessMode::StorageReadWrite, 0, COVERAGE_BYTES, rhi::RasterVisibility::Fragment},
        {
            .Resource = fragmentImageOutput,
            .Access = rhi::GraphAccessMode::StorageTextureWrite,
            .Visibility = rhi::RasterVisibility::Fragment,
        },
        {indexInput, rhi::GraphAccessMode::Index, 0, sizeof(indexValues)},
        { .Resource = writeTargetOutput, .Access = rhi::GraphAccessMode::ColorWrite },
    }};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "fragment storage writes",
                                  .Attachment = { .Color = writeTarget },
                                  .Uses = writeUses.GetData(),
                                  .UseCount = writeUses.GetSize(),
                                  .Draws = &writeDraw,
                                  .DrawCount = 1,
                              }) == rhi::RasterStatus::Ready);
    const rhi::GraphUse computeUse
    {
        .Resource = computeImageOutput,
        .Access = rhi::GraphAccessMode::StorageTextureWrite,
        .Visibility = rhi::RasterVisibility::Compute,
    };
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "compute storage texture",
                                  .Attachment = {},
                                  .Uses = &computeUse,
                                  .UseCount = 1,
                                  .Dispatch = &dispatch,
                              }) == rhi::RasterStatus::Ready);
    constexpr usize SAMPLE_USE_COUNT = 4;
    const StaticArray<rhi::GraphUse, SAMPLE_USE_COUNT> sampleUses{{
        {positionInput, rhi::GraphAccessMode::StorageRead, 0, sizeof(positionValues), rhi::RasterVisibility::Vertex},
        {
            .Resource = fragmentImageOutput,
            .Access = rhi::GraphAccessMode::Sampled,
            .Visibility = rhi::RasterVisibility::Fragment,
        },
        {indexInput, rhi::GraphAccessMode::Index, 0, sizeof(indexValues)},
        { .Resource = sampleTargetOutput, .Access = rhi::GraphAccessMode::ColorWrite },
    }};
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "sample storage texture",
                                  .Attachment = { .Color = sampleTarget },
                                  .Uses = sampleUses.GetData(),
                                  .UseCount = sampleUses.GetSize(),
                                  .Draws = &sampleDraw,
                                  .DrawCount = 1,
                              }) == rhi::RasterStatus::Ready);
    for (const rhi::GraphVersion root : {coverageOutput, computeImageOutput, sampleTargetOutput})
    {
        REQUIRE(rhi::AddGraphRoot(device, graph, root, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    }
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == rhi::RasterStatus::Ready);
    CHECK(report.ComputePasses == 1);
    CHECK(report.RasterPasses == 2);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, completion) == rhi::RasterStatus::Ready);

    rhi::RasterTextureState finalState;
    REQUIRE(rhi::GetTextureState(device, fragmentImage, finalState) == rhi::RasterStatus::Ready);
    CHECK(finalState.Use == rhi::RasterTextureUse::SampledBoth);
    rhi::ReadbackTicket coverageReadback;
    REQUIRE(rhi::RequestBufferReadback(device, coverage, 0, COVERAGE_BYTES, coverageReadback) ==
            rhi::RasterStatus::Pending);
    Array<uint8> coverageBytes;
    REQUIRE(coverageBytes.TryResize(COVERAGE_BYTES) == true);
    RequireReadback(device, coverageReadback, coverageBytes.GetData(), coverageBytes.GetSize());
    constexpr uint32 COVERAGE_MARK = 7;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        uint32 value = 0;
        std::memcpy(&value, coverageBytes.GetData() + pixel * sizeof(uint32), sizeof(value));
        if (value != COVERAGE_MARK)
        {
            CAPTURE(pixel, value);
            FAIL("Fragment storage buffer writes did not cover every pixel");
        }
    }
    const auto readImage = [&](rhi::TextureHandle texture, StaticArray<uint8, PIXEL_BYTES>& outPixels) {
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestTextureReadback(device, texture, {0, 0, 0, WIDTH, HEIGHT}, ROW_BYTES, ticket) ==
                rhi::RasterStatus::Pending);
        RequireReadback(device, ticket, outPixels.GetData(), outPixels.GetSize());
    };
    StaticArray<uint8, PIXEL_BYTES> pixels{};
    readImage(fragmentImage, pixels);
    RequireUniformPixels(pixels, {255, 0, 0, 255}, "fragment storage texture");
    readImage(computeImage, pixels);
    RequireUniformPixels(pixels, {0, 0, 255, 255}, "compute storage texture");
    readImage(sampleTarget, pixels);
    RequireUniformPixels(pixels, {255, 0, 0, 255}, "sampled after fragment storage write");
    readImage(writeTarget, pixels);
    RequireUniformPixels(pixels, {0, 255, 0, 255}, "color output beside storage writes");
    REQUIRE(rhi::GetStatus(device, completion) == rhi::RasterStatus::Ready);

    // Direct draws have no declared versions, so writable raster bindings reject before encoding.
    REQUIRE(rhi::BeginFrame(device, owner.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginRasterPass(device, { .Color = writeTarget, .ColorLoad = rhi::RasterLoad::Load }) ==
            rhi::RasterStatus::Ready);
    CHECK(rhi::DrawIndexed(device, writeDraw) == rhi::RasterStatus::InvalidDescription);
    REQUIRE(rhi::DrawIndexed(device, sampleDraw) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    owner.CheckDebugMessages();
}
