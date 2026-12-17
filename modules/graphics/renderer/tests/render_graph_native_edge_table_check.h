#pragma once

// The native edge table acceptance shared by the ray suite (Metal, Vulkan) and the Direct3D 12 suite: two ordered
// scene compute passes of tests/sdk_consumer/rg2/native_edge_table share one 9,232-byte EdgesData record, which
// Direct3D 12 holds in byte-address storage because it exceeds DXIL's 2,048-byte structured element limit.
// Test-only. Each suite supplies its own headless graph fixture type (Device, Surface, Graph, Meshes, Items, Cameras
// and an RGBA8 Pixels array).

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "../shaders/renderer_gpu_preview_layout.h"

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstring>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace edge_table_format = content::render_graph_format;
/// The byte layout of the fixture's EdgesData, derived from main_shaders/edges.luslh by the std430 rules and not
/// from the cooked package, so it is an oracle independent of the cooker's reflection.
struct EdgeTableLayout final
{
    usize EdgesCount = 0;   ///< uint32 at the record start.
    usize TotalWeight = 4;  ///< float32 after it.
    usize Padding = 8;      ///< uint32x2, eight-byte aligned.
    usize Edges = 16;       ///< Edge[256] after the 16-byte header.
    usize EdgeStride = 32;  ///< Edge: two float32x4.
    usize EdgeEnd = 16;     ///< Edge.End after Edge.Begin.
    usize Weights = 8208;   ///< float32[256] after 256 edges.
    usize WeightStride = 4; ///< One float32.
};
inline constexpr usize EDGE_TABLE_RECORD_BYTES = 9232;
inline constexpr uint32 EDGE_TABLE_EDGE_COUNT = 256;
inline constexpr uint32 EDGE_TABLE_SELECTED_WEIGHT = 42;
inline constexpr uint32 EDGE_TABLE_PADDING_X = 7;
inline constexpr uint32 EDGE_TABLE_PADDING_Y = 9;
inline constexpr StaticArray<float32, 4> EDGE_TABLE_FIRST_BEGIN{{0.F, 1.F, 0.F, 0.F}};
inline constexpr StaticArray<float32, 4> EDGE_TABLE_LAST_END{{.25F, .5F, .75F, 1.F}};
using EdgeTableBytes = StaticArray<uint8, EDGE_TABLE_RECORD_BYTES>;

/// Store one 32-bit value little-endian at a byte offset of the oracle record.
template <typename Value>
void StoreEdgeTableWord(EdgeTableBytes& inoutBytes, usize offset, Value value)
{
    static_assert(sizeof(Value) == sizeof(uint32));
    REQUIRE(offset + sizeof(uint32) <= inoutBytes.GetSize());
    const uint32 word = std::bit_cast<uint32>(value);
    for (usize i = 0; i < sizeof(uint32); ++i)
    {
        inoutBytes[offset + i] = static_cast<uint8>(word >> (i * 8));
    }
}

/// The record the fixture's primary.lusl writes into zeroed storage, laid out by layout.
inline void BuildExpectedEdgeTable(const EdgeTableLayout& layout, EdgeTableBytes& outBytes)
{
    outBytes = {};
    StoreEdgeTableWord(outBytes, layout.EdgesCount, EDGE_TABLE_EDGE_COUNT);
    StoreEdgeTableWord(outBytes, layout.TotalWeight, 1.F);
    StoreEdgeTableWord(outBytes, layout.Padding, EDGE_TABLE_PADDING_X);
    StoreEdgeTableWord(outBytes, layout.Padding + sizeof(uint32), EDGE_TABLE_PADDING_Y);
    const usize lastEnd = layout.Edges + (EDGE_TABLE_EDGE_COUNT - 1) * layout.EdgeStride + layout.EdgeEnd;
    for (usize i = 0; i < EDGE_TABLE_FIRST_BEGIN.GetSize(); ++i)
    {
        StoreEdgeTableWord(outBytes, layout.Edges + i * sizeof(float32), EDGE_TABLE_FIRST_BEGIN[i]);
        StoreEdgeTableWord(outBytes, lastEnd + i * sizeof(float32), EDGE_TABLE_LAST_END[i]);
    }
    StoreEdgeTableWord(outBytes, layout.Weights + EDGE_TABLE_SELECTED_WEIGHT * layout.WeightStride, 1.F);
}

/// Initialize the cooked edge-table graph on inoutFixture with plan, then poll to an outcome.
template <typename Fixture>
rhi::RasterStatus
InitializeEdgeTableGraph(Fixture& inoutFixture, const RenderGraphPlan& plan, const RenderGraphPrograms& programs)
{
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus status = inoutFixture.Graph.Initialize(inoutFixture.Device, plan, programs);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        status = inoutFixture.Graph.Poll();
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    RenderGraphReport report;
    status = inoutFixture.Graph.Update({inoutFixture.Meshes.GetData(), inoutFixture.Meshes.GetSize()},
                                       {inoutFixture.Items.GetData(), inoutFixture.Items.GetSize()},
                                       {inoutFixture.Cameras.GetData(), inoutFixture.Cameras.GetSize()},
                                       1,
                                       RenderGraphCoveragePolicy::RejectIncomplete,
                                       report);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        status = inoutFixture.Graph.Poll();
    }
    return status;
}

/// Wait for one rendered frame, then copy the exported color into inoutFixture.Pixels and the shared record into
/// outRecord.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): frame extent, then two resource indices
template <typename Fixture>
void ReadEdgeTableFrame(Fixture& inoutFixture,
                        uint32 width,
                        uint32 height,
                        uint32 exportResource,
                        uint32 recordResource,
                        EdgeTableBytes& outRecord)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    rhi::SubmissionToken completion;
    REQUIRE(inoutFixture.Graph.Render(inoutFixture.Surface, width, height, completion) == rhi::RasterStatus::Ready);
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus result = rhi::GetStatus(inoutFixture.Device, completion);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        result = rhi::GetStatus(inoutFixture.Device, completion);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(inoutFixture.Graph.GetExport(exportResource, texture, aspect) == rhi::RasterStatus::Ready);
    rhi::ReadbackTicket pixels;
    result = rhi::RequestTextureReadback(inoutFixture.Device,
                                         texture,
                                         {0, 0, 0, width, height},
                                         static_cast<usize>(width) * 4,
                                         pixels);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        result = rhi::GetStatus(inoutFixture.Device, pixels);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CopyReadback(inoutFixture.Device, pixels, inoutFixture.Pixels.GetData(), inoutFixture.Pixels.GetSize()) ==
        rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(inoutFixture.Device, pixels) == rhi::RasterStatus::Ready);
    // The graph owns the record allocation; reading it back between frames borrows it without a copy of its own.
    rhi::BufferHandle record;
    usize recordBytes = 0;
    REQUIRE(inoutFixture.Graph.GetPersistentBuffer(recordResource, record, recordBytes) == rhi::RasterStatus::Ready);
    REQUIRE(recordBytes == EDGE_TABLE_RECORD_BYTES);
    rhi::ReadbackTicket bytes;
    result = rhi::RequestBufferReadback(inoutFixture.Device, record, 0, EDGE_TABLE_RECORD_BYTES, bytes);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        result = rhi::GetStatus(inoutFixture.Device, bytes);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(inoutFixture.Device, bytes, outRecord.GetData(), outRecord.GetSize()) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(inoutFixture.Device, bytes) == rhi::RasterStatus::Ready);
}

/// The record binding (GraphBuffer1) of one ordered compute stage; fails the test when the stage lacks it.
inline const rhi::RasterBinding& GetEdgeTableBinding(const rhi::RasterShaderDescription& stage)
{
    const rhi::RasterBinding* bindingOrNull = nullptr;
    for (const rhi::RasterBinding& binding : stage.Bindings)
    {
        bindingOrNull = binding.Binding == LUDUS_GRAPH_BUFFER1_BINDING ? &binding : bindingOrNull;
    }
    REQUIRE(bindingOrNull != nullptr);
    return *bindingOrNull;
}

/// Render the native edge-table graph and require: both passes bind one graph allocation, the reader samples
/// weight 42 and reads the first edge (every pixel green), the GPU record matches the CPU oracle byte for byte, a
/// shifted oracle offset does not, and an allocation one word shorter than the record fails before any dispatch.
/// @param plan Decoded plan of the rg2_native_edge_table package for the suite's profile.
/// @param programs Its programs, with the suite's composite stages.
/// @param width Fixture surface width in pixels; height likewise. Fixture(fixtureArguments...) opens a device.
template <typename Fixture, typename... FixtureArguments>
void CheckNativeEdgeTable(const RenderGraphPlan& plan,
                          const RenderGraphPrograms& programs,
                          uint32 width,
                          uint32 height,
                          const FixtureArguments&... fixtureArguments)
{
    uint32 exportResource = edge_table_format::ABSENT;
    for (uint32 index = 0; index < plan.Resources.GetSize(); ++index)
    {
        exportResource = plan.Resources[index].IsExported == 1 ? index : exportResource;
    }
    usize rayPassCount = 0;
    uint32 recordResource = edge_table_format::ABSENT;
    for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        if (plan.Passes[pass].Program != edge_table_format::Technique::RayTracing)
        {
            continue;
        }
        // The writer and the reader name the same persistent resource: one allocation backs both views.
        REQUIRE(plan.Passes[pass].Buffer1 != edge_table_format::ABSENT);
        REQUIRE((recordResource == edge_table_format::ABSENT || recordResource == plan.Passes[pass].Buffer1) == true);
        recordResource = plan.Passes[pass].Buffer1;
        ++rayPassCount;
    }
    REQUIRE(rayPassCount == 2);
    REQUIRE(exportResource != edge_table_format::ABSENT);
    REQUIRE(plan.Resources[recordResource].Width == EDGE_TABLE_RECORD_BYTES);
    // The writer binds the record writable and the reader read-only, each with the record stride as its minimum
    // size and as byte-address storage, which Direct3D 12 needs past 2,048 bytes and other backends ignore.
    const rhi::RasterBinding& writer = GetEdgeTableBinding(programs.RayCompute);
    const rhi::RasterBinding& reader = GetEdgeTableBinding(programs.RecordReadCompute);
    CHECK(writer.Kind == rhi::RasterBindingKind::StorageReadWrite);
    CHECK(reader.Kind == rhi::RasterBindingKind::StorageRead);
    CHECK(writer.MinSize == EDGE_TABLE_RECORD_BYTES);
    CHECK(reader.MinSize == EDGE_TABLE_RECORD_BYTES);
    CHECK(writer.IsByteAddressed == true);
    CHECK(reader.IsByteAddressed == true);
    {
        Fixture fixture(fixtureArguments...);
        fixture.Cameras[0].OrthographicCamera = true;
        REQUIRE(InitializeEdgeTableGraph(fixture, plan, programs) == rhi::RasterStatus::Ready);
        EdgeTableBytes record{};
        ReadEdgeTableFrame(fixture, width, height, exportResource, recordResource, record);
        // ToneMap exposure 1 encodes a linear 1 as Reinhard 0.5, which is sRGB byte 188; red marks a failed check.
        constexpr uint8 TONE_MAPPED_ONE = 188;
        usize mismatchCount = 0;
        for (usize pixel = 0; pixel < static_cast<usize>(width) * height; ++pixel)
        {
            const bool isGreen = fixture.Pixels[pixel * 4] == 0 && fixture.Pixels[pixel * 4 + 1] == TONE_MAPPED_ONE &&
                                 fixture.Pixels[pixel * 4 + 2] == 0;
            mismatchCount += isGreen == true ? 0 : 1;
        }
        CAPTURE(fixture.Pixels[0], fixture.Pixels[1], fixture.Pixels[2]);
        CHECK(mismatchCount == 0);
        EdgeTableBytes expected{};
        BuildExpectedEdgeTable({}, expected);
        CHECK(std::memcmp(record.GetData(), expected.GetData(), EDGE_TABLE_RECORD_BYTES) == 0);
        // The comparison is sensitive to the layout: a weight table one word later is a different record.
        EdgeTableLayout shifted;
        shifted.Weights += shifted.WeightStride;
        BuildExpectedEdgeTable(shifted, expected);
        CHECK(std::memcmp(record.GetData(), expected.GetData(), EDGE_TABLE_RECORD_BYTES) != 0);
    }
    // One word short of a whole record: the binding's minimum size, the record stride, rejects the allocation
    // before the graph dispatches either pass.
    Array<edge_table_format::Resource> resources;
    REQUIRE(resources.TryResize(plan.Resources.GetSize()) == true);
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        resources[i] = plan.Resources[i];
    }
    resources[recordResource].Width -= sizeof(uint32);
    RenderGraphPlan shortened = plan;
    shortened.Resources = {resources.GetData(), resources.GetSize()};
    Fixture fixture(fixtureArguments...);
    fixture.Cameras[0].OrthographicCamera = true;
    const rhi::RasterStatus status = InitializeEdgeTableGraph(fixture, shortened, programs);
    CAPTURE(status);
    CHECK(status != rhi::RasterStatus::Ready);
}
} // namespace ludus::graphics::renderer::testing
