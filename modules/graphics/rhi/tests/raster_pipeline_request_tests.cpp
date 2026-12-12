#include "conformance_mask.h"
#include "conformance_mask_slots.h"
#include "raster_test_readiness.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/pipeline_preparation.h>
#include <ludus/graphics/rhi/ray.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace
{
constexpr uint32 EXTENT = 8;
constexpr usize COLOR_COUNT = 2;
constexpr usize CHANNEL_COUNT = 4;
constexpr usize PIXEL_BYTES = EXTENT * EXTENT * CHANNEL_COUNT;
constexpr usize ROW_BYTES = EXTENT * CHANNEL_COUNT;
constexpr usize VERTEX_VALUE_COUNT = 16;
constexpr usize VERTEX_COUNT = 4;
constexpr usize INDEX_COUNT = 6;
constexpr usize STREAM_COUNT = 1;
constexpr usize ATTRIBUTE_COUNT = 2;
constexpr usize VERTEX_COMPONENT_COUNT = 4;
constexpr usize VERTEX_STRIDE_BYTES = VERTEX_COMPONENT_COUNT * sizeof(float32);
constexpr usize UV_OFFSET_BYTES = 2 * sizeof(float32);
constexpr usize GRAPH_USE_COUNT = 2 + COLOR_COUNT;
constexpr uint8 MAX_CHANNEL_CODE = 255;

template <typename T, usize COUNT>
BorrowedView<const uint8> GetRequestFixtureBytes(const StaticArray<T, COUNT>& values)
{
    return {reinterpret_cast<const uint8*>(values.GetData()), sizeof(T) * COUNT};
}

struct RequestFrame final
{
    rhi::OrderedGraph Graph;
    StaticArray<rhi::TextureHandle, COLOR_COUNT> Textures{};
};

struct RequestFixture final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::RasterShaderHandle Vertex;
    rhi::RasterShaderHandle Fragment;
    rhi::BindingLayoutHandle Layout;
    rhi::BindingSetHandle Bindings;
    rhi::BufferHandle Vertices;
    rhi::BufferHandle Indices;

    RequestFixture()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, Device, Surface, &failure);
#if defined(LUDUS_TEST_METAL)
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("No Metal adapter on this host");
        }
#endif
        REQUIRE(status == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::CreateRasterShader(Device, ludus::shaders::conformance_mask::Vertex(), Vertex) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateRasterShader(Device, ludus::shaders::conformance_mask::Fragment(), Fragment) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingLayout(Device, {}, Layout) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateBindingSet(Device, Layout, {}, Bindings) == rhi::RasterStatus::Ready);
        const StaticArray<float32, VERTEX_VALUE_COUNT> mesh{-1, -1, 0, 1, -1, 1, 0, 0, 1, 1, 1, 0, 1, -1, 1, 1};
        const StaticArray<uint16, INDEX_COUNT> indices{0, 2, 1, 0, 3, 2};
        const rhi::RasterStatus vertexStatus =
            rhi::CreateBuffer(Device, {rhi::BufferRole::Vertex, sizeof(mesh)}, GetRequestFixtureBytes(mesh), Vertices);
        rhi::testing::RequireReady(Device, Vertices, vertexStatus);
        const rhi::RasterStatus indexStatus = rhi::CreateBuffer(Device,
                                                                {rhi::BufferRole::Index16, sizeof(indices)},
                                                                GetRequestFixtureBytes(indices),
                                                                Indices);
        rhi::testing::RequireReady(Device, Indices, indexStatus);
    }

    ~RequestFixture()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
    }

    void BuildFrame(rhi::RasterPipelineHandle pipeline,
                    const StaticArray<rhi::RasterFormat, COLOR_COUNT>& formats,
                    RequestFrame& outFrame)
    {
        REQUIRE(rhi::CreateOrderedGraph(Device, outFrame.Graph) == rhi::RasterStatus::Ready);
        StaticArray<rhi::GraphUse, GRAPH_USE_COUNT> uses{};
        rhi::GraphVersion vertices;
        rhi::GraphVersion indices;
        REQUIRE(rhi::ImportGraphBuffer(Device, outFrame.Graph, Vertices, vertices) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::ImportGraphBuffer(Device, outFrame.Graph, Indices, indices) == rhi::RasterStatus::Ready);
        uses[0] = {vertices, rhi::GraphAccessMode::Vertex, 0, VERTEX_VALUE_COUNT * sizeof(float32)};
        uses[1] = {indices, rhi::GraphAccessMode::Index, 0, INDEX_COUNT * sizeof(uint16)};
        StaticArray<rhi::RasterColorAttachment, COLOR_COUNT> colors{};
        for (usize i = 0; i < COLOR_COUNT; ++i)
        {
            rhi::GraphVersion initial;
            REQUIRE(rhi::CreateTexture(Device, {EXTENT, EXTENT, formats[i], true}, {}, outFrame.Textures[i]) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rhi::CreateTextureView(Device, outFrame.Textures[i], { .Attachment = true }, colors[i].View) ==
                    rhi::RasterStatus::Ready);
            rhi::RasterTextureState state;
            REQUIRE(rhi::GetTextureState(Device, outFrame.Textures[i], state) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::ImportGraphTexture(Device,
                                            outFrame.Graph,
                                            outFrame.Textures[i],
                                            state,
                                            rhi::RasterTextureUse::SampledFragment,
                                            initial) == rhi::RasterStatus::Ready);
            rhi::GraphVersion output;
            REQUIRE(rhi::NextGraphVersion(Device, outFrame.Graph, initial, output) == rhi::RasterStatus::Ready);
            uses[2 + i] = {output, rhi::GraphAccessMode::ColorWrite};
            REQUIRE(rhi::AddGraphRoot(Device, outFrame.Graph, output, rhi::GraphRoot::Readback) ==
                    rhi::RasterStatus::Ready);
        }
        const StaticArray<rhi::RasterVertexSlice, STREAM_COUNT> slices{
            {{Vertices, 0, VERTEX_VALUE_COUNT * sizeof(float32)}}};
        const rhi::RasterDraw
            draw{pipeline, Bindings, {slices.GetData(), slices.GetSize()}, Indices, 0, INDEX_COUNT, VERTEX_COUNT, 1};
        rhi::GraphPassDescription pass;
        pass.Name = "retained incompatible pipeline";
        pass.Attachment.Colors = colors.GetData();
        pass.Attachment.ColorCount = colors.GetSize();
        pass.Uses = uses.GetData();
        pass.UseCount = uses.GetSize();
        pass.Draws = &draw;
        pass.DrawCount = 1;
        REQUIRE(rhi::AddGraphPass(Device, outFrame.Graph, pass) == rhi::RasterStatus::Ready);
        rhi::GraphReport report;
        REQUIRE(rhi::CompileOrderedGraph(Device, outFrame.Graph, report) == rhi::RasterStatus::Ready);
        REQUIRE(report.DrawCount == 1);
    }

    void ExecuteFrame(RequestFrame& inoutFrame, const StaticArray<rhi::RasterFormat, COLOR_COUNT>& formats)
    {
        rhi::SubmissionToken completion;
        REQUIRE(rhi::ExecuteOrderedGraph(Device, Surface, inoutFrame.Graph, completion) == rhi::RasterStatus::Ready);
        for (usize target = 0; target < COLOR_COUNT; ++target)
        {
            // Unorm moves between both shader output locations when the request order reverses.
            // This shared control also runs on D3D12, whose raw sRGB readback is not admitted.
            if (formats[target] != rhi::RasterFormat::Rgba8Unorm)
            {
                continue;
            }
            rhi::ReadbackTicket readback;
            REQUIRE(rhi::RequestTextureReadback(Device,
                                                inoutFrame.Textures[target],
                                                {0, 0, 0, EXTENT, EXTENT},
                                                ROW_BYTES,
                                                readback) == rhi::RasterStatus::Pending);
            rhi::testing::RequireReady(Device, readback);
            StaticArray<uint8, PIXEL_BYTES> pixels{};
            REQUIRE(rhi::CopyReadback(Device, readback, pixels.GetData(), pixels.GetSize()) ==
                    rhi::RasterStatus::Ready);
            const StaticArray<uint8, CHANNEL_COUNT> expected{target == 0 ? MAX_CHANNEL_CODE : uint8{0},
                                                             MAX_CHANNEL_CODE,
                                                             target == 0 ? uint8{0} : MAX_CHANNEL_CODE,
                                                             MAX_CHANNEL_CODE};
            for (usize i = 0; i < pixels.GetSize(); ++i)
            {
                if (pixels[i] != expected[i % CHANNEL_COUNT])
                {
                    CAPTURE(target, i, pixels[i], expected[i % CHANNEL_COUNT]);
                    FAIL("Retained pipeline draw differs from the independent constant-color oracle");
                }
            }
            REQUIRE(rhi::Release(Device, readback) == rhi::RasterStatus::Ready);
        }
        REQUIRE(rhi::GetStatus(Device, completion) == rhi::RasterStatus::Ready);
    }
};
} // namespace

TEST_CASE("Portable incompatible pipeline requests retain accepted draws in both orders",
          "[rhi][gpu][portable-raster][pipeline-request]")
{
    const bool isReversed = GENERATE(false, true);
    CAPTURE(isReversed);
    INFO("Compatibility field: ordered ColorFormats");
    RequestFixture fixture;
    const rhi::DeviceHandle device = fixture.Device;
    const StaticArray<rhi::RasterFormat, COLOR_COUNT> formats{rhi::RasterFormat::Rgba8Unorm,
                                                              rhi::RasterFormat::Rgba8Srgb};
    const StaticArray<rhi::RasterFormat, COLOR_COUNT> reversedFormats{formats[1], formats[0]};
    const StaticArray<rhi::RasterFormat, COLOR_COUNT>& firstFormats = isReversed == true ? reversedFormats : formats;
    const StaticArray<rhi::RasterFormat, COLOR_COUNT>& secondFormats = isReversed == true ? formats : reversedFormats;
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{VERTEX_STRIDE_BYTES, false}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
        {{ludus::shaders::conformance_mask::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float2},
         {ludus::shaders::conformance_mask::locations::INPUT_UV, 0, UV_OFFSET_BYTES, rhi::RasterVertexFormat::Float2}}};
    rhi::RasterPipelineDescription description{fixture.Vertex,
                                               fixture.Fragment,
                                               fixture.Layout,
                                               {streams.GetData(), streams.GetSize()},
                                               {attributes.GetData(), attributes.GetSize()}};
    description.ColorFormats = {firstFormats.GetData(), firstFormats.GetSize()};
    constexpr char FIRST_NAME[] = "Fixture/First";
    constexpr char SECOND_NAME[] = "Fixture/Second";
    constexpr char ALIAS_NAME[] = "Fixture/Alias";
    description.DebugName = {FIRST_NAME, sizeof(FIRST_NAME) - 1};
    rhi::PipelineRequest first;
    REQUIRE(rhi::RequestPipeline(device, description, first) == rhi::RasterStatus::Pending);
    rhi::testing::RequireReady(device, first);
    description.ColorFormats = {secondFormats.GetData(), secondFormats.GetSize()};
    description.DebugName = {SECOND_NAME, sizeof(SECOND_NAME) - 1};
    rhi::PipelineRequest second;
    const rhi::RasterStatus secondStatus = rhi::RequestPipeline(device, description, second);
    REQUIRE((secondStatus == rhi::RasterStatus::Pending || secondStatus == rhi::RasterStatus::Ready));
    rhi::testing::RequireReady(device, second, secondStatus);
    rhi::PipelineRequest duplicate;
    const StaticArray<char, rhi::GPU_SCOPE_NAME_BYTES> oversized{};
    description.DebugName = {oversized.GetData(), oversized.GetSize()};
    CHECK(rhi::RequestPipeline(device, description, duplicate) == rhi::RasterStatus::InvalidDescription);
    rhi::RasterPipelineHandle rejected;
    CHECK(rhi::CreateRasterPipeline(device, description, rejected) == rhi::RasterStatus::InvalidDescription);
    rhi::ShaderDescription ray;
    ray.Stage = rhi::ShaderStage::Compute;
    ray.DebugName = description.DebugName;
    rhi::RayQueryProgram rejectedRay;
    CHECK(rhi::CreateRayQueryProgram(device, ray, rejectedRay) == rhi::RasterStatus::InvalidDescription);
    description.DebugName = {ALIAS_NAME, sizeof(ALIAS_NAME) - 1};
    REQUIRE(rhi::RequestPipeline(device, description, duplicate) == rhi::RasterStatus::Ready);
    rhi::PipelinePreparationReport report;
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    REQUIRE(report.NativeCreations == 2);
    REQUIRE(report.SharedRequests == 1);
    REQUIRE(report.ResidentPipelines == 2);
    rhi::RasterPipelineHandle firstPipeline;
    REQUIRE(rhi::GetRequestedPipeline(device, first, firstPipeline) == rhi::RasterStatus::Ready);
    RequestFrame firstFrame;
    fixture.BuildFrame(firstPipeline, firstFormats, firstFrame);
    REQUIRE(rhi::Release(device, first) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, firstPipeline) == rhi::RasterStatus::InvalidHandle);
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.ResidentPipelines == 2);
    REQUIRE(rhi::GetStatus(device, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetStatus(device, duplicate) == rhi::RasterStatus::Ready);
    rhi::PipelinePreparation preparation;
    REQUIRE(rhi::GetPipelinePreparation(device, duplicate, preparation) == rhi::RasterStatus::Ready);
    CHECK(preparation.Requests == 1);
    CHECK(preparation.IsShared == true);
    rhi::RasterPipelineHandle secondPipeline;
    REQUIRE(rhi::GetRequestedPipeline(device, duplicate, secondPipeline) == rhi::RasterStatus::Ready);
    RequestFrame secondFrame;
    fixture.BuildFrame(secondPipeline, secondFormats, secondFrame);
    REQUIRE(rhi::Release(device, duplicate) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, secondPipeline) == rhi::RasterStatus::InvalidHandle);
    fixture.ExecuteFrame(firstFrame, firstFormats);
    fixture.ExecuteFrame(secondFrame, secondFormats);
    REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.ResidentPipelines == 0);
    CHECK(report.NativeCreations == 2);
    CHECK(report.FailedPreparations == 0);
}
