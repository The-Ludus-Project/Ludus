// RG4b pass merging: the cooked rg2_merge pair (an opaque pass that clears, then a transparent pass that loads
// the same color and depth and discards depth at the end) must render identical bytes in Direct, the serial
// OrderedGraph control and the MergedOrderedGraph candidate, through frames in flight, delayed consumers and
// resized reloads. The rg2_merge_split control samples the opaque color between two opaque passes, and must keep
// its boundary and name the read that forces it; Transparent draws are admitted only in all-raster graphs, so its
// second pass is an opaque Load pass with its own technique. See "Qualify pass merging (RG4b)" in
// docs/development/render-graph-pass-scheduling.md.

#include "../src/internal/render_graph_ordered.h"
#include "render_graph_gpu_fixture.h"
#include "render_graph_ordered_fixture.h"
#include "render_graph_scratch.h"
#include "renderer_composite.h"
#include "rg2_merge.h"
#include "rg2_merge_split.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

#include <new>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
namespace shaders = ludus::shaders;
namespace format = ludus::content::render_graph_format;
namespace scratch = ludus::render_graph_scratch;
namespace
{
constexpr usize MODE_COUNT = 3;
constexpr StaticArray<renderer::RenderGraphExecution, MODE_COUNT> MODES{
    {renderer::RenderGraphExecution::Direct,
     renderer::RenderGraphExecution::OrderedGraph,
     renderer::RenderGraphExecution::MergedOrderedGraph}};
constexpr usize SERIAL = 1;
constexpr usize MERGED = 2;
/// Opaque item, a transparent pane partly behind it and one in front of it, all on the fixture's triangle.
constexpr usize ITEM_COUNT = 3;
constexpr float32 PANE_OFFSET_X = .3F;
constexpr float32 PANE_OFFSET_Z = .25F;
constexpr float32 PANE_ALPHA = .5F;
/// Draws of that scene: the opaque item, then both panes, which share its mesh, as one instanced draw.
constexpr uint32 DRAW_COUNT = 2;
/// Renders submitted back to back without waiting, so each may find its predecessor in flight.
constexpr usize IN_FLIGHT_RENDERS = 8;
/// Bytes of one 96 x 64 RGBA8 color or Depth32 attachment.
constexpr uint64 ATTACHMENT_BYTES = uint64{WIDTH} * HEIGHT * TEXEL_BYTES;
/// The opaque scene item and two transparent panes, one behind it and one in front of it.
struct MergeScene final
{
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> Items{};
    explicit MergeScene(const renderer::RenderGraphItem& base, float32 backPaneZ = PANE_OFFSET_Z)
    {
        Items[0] = base;
        Items[0].Material.Color = {1, 0, 0, 1};
        Items[1] = base;
        Items[1].SourceId = 2;
        Items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
        Items[1].Material.Color = {0, PANE_ALPHA, 0, PANE_ALPHA};
        Items[1].MeshToWorld.Translation.X = PANE_OFFSET_X;
        Items[1].MeshToWorld.Translation.Z = backPaneZ;
        Items[2] = base;
        Items[2].SourceId = 3;
        Items[2].Coverage = renderer::RenderGraphMaterial::Transparent;
        Items[2].Material.Color = {0, 0, PANE_ALPHA, PANE_ALPHA};
        Items[2].MeshToWorld.Translation.X = -PANE_OFFSET_X;
        Items[2].MeshToWorld.Translation.Z = -PANE_OFFSET_Z;
    }
};
void Initialize(GraphGpuFixture& inoutFixture,
                const renderer::RenderGraphPlan& plan,
                const renderer::RenderGraphPrograms& programs)
{
    REQUIRE(inoutFixture.Graph.Initialize(inoutFixture.Device, plan, programs) == rhi::RasterStatus::Ready);
}
void Update(GraphGpuFixture& inoutFixture, BorrowedView<const renderer::RenderGraphItem> items, uint64 revision)
{
    renderer::RenderGraphReport report;
    REQUIRE(inoutFixture.Graph.Update({inoutFixture.Meshes.GetData(), inoutFixture.Meshes.GetSize()},
                                      items,
                                      {inoutFixture.Cameras.GetData(), inoutFixture.Cameras.GetSize()},
                                      revision,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report) == rhi::RasterStatus::Ready);
}
/// Render one frame in the selected mode and read the export of one logical resource.
void RenderExport(GraphGpuFixture& inoutFixture,
                  renderer::RenderGraphExecution execution,
                  uint32 resource,
                  Array<uint8>& outPixels)
{
    REQUIRE(inoutFixture.Graph.SetExecution(execution) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(inoutFixture.Graph.Render(inoutFixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    ReadExport(inoutFixture.Device, inoutFixture.Graph, WIDTH, HEIGHT, outPixels, resource);
}
renderer::RenderGraphPrograms MakeMergePrograms()
{
    return packages::rg2_merge::MakePrograms(shaders::renderer_composite::Vertex(),
                                             shaders::renderer_composite::Fragment());
}
} // namespace
TEST_CASE("RG4b merged pass pair matches the serial control and reports one physical pass",
          "[render-graph][gpu][ordered-graph][merge]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPlan plan = packages::rg2_merge::MakePlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    const uint32 color = plan.Passes[1].Color;
    REQUIRE(plan.Passes[0].Color == color);
    REQUIRE(static_cast<rhi::RasterStore>(plan.Passes[1].DepthStore) == rhi::RasterStore::Discard);
    Initialize(fixture, plan, MakeMergePrograms());
    const MergeScene scene{fixture.Items[0]};
    Update(fixture, {scene.Items.GetData(), scene.Items.GetSize()}, 1);
    StaticArray<Array<uint8>, MODE_COUNT> exports{};
    StaticArray<renderer::RenderGraphExecutionReport, MODE_COUNT> reports{};
    for (usize mode = 0; mode < MODE_COUNT; ++mode)
    {
        RenderExport(fixture, MODES[mode], color, exports[mode]);
        reports[mode] = fixture.Graph.GetExecutionReport();
    }
    CHECK(CountMismatches(exports[0], exports[SERIAL]) == 0);
    CHECK(CountMismatches(exports[0], exports[MERGED]) == 0);
    // Depth use: the second pass tests the depth the first stored. Moving the back pane in front of the opaque
    // item changes the overlap, so loaded depth, not draw order alone, decides those pixels.
    const MergeScene inFront{fixture.Items[0], -PANE_OFFSET_Z};
    Update(fixture, {inFront.Items.GetData(), inFront.Items.GetSize()}, 2);
    Array<uint8> uncovered;
    RenderExport(fixture, renderer::RenderGraphExecution::Direct, color, uncovered);
    CHECK(CountMismatches(exports[0], uncovered) > 0);
    // The serial control keeps two physical passes and marks the pair as a merge candidate.
    const renderer::RenderGraphExecutionReport& serial = reports[SERIAL];
    CHECK(serial.Execution == renderer::RenderGraphExecution::OrderedGraph);
    CHECK(serial.Result == rhi::RasterStatus::Ready);
    CHECK(serial.RasterPasses == 2);
    CHECK(serial.MergedPasses == 0);
    CHECK(serial.DrawCount == DRAW_COUNT);
    CHECK(serial.GraphPasses[0] == 0);
    CHECK(serial.GraphPasses[1] == 1);
    CHECK(serial.Boundaries[0] == renderer::RenderGraphPassBoundary::Cleared);
    CHECK(serial.Boundaries[1] == renderer::RenderGraphPassBoundary::MergingDisabled);
    CHECK(serial.BoundaryOperation[1] == 0);
    CHECK(serial.BoundaryResource[1] == color);
    CHECK(serial.BoundaryVersion[1] == 1);
    CHECK(serial.PhysicalPassOf[0] == 0);
    CHECK(serial.PhysicalPassOf[1] == 1);
    CHECK(serial.PhysicalPasses[0].DepthStore == rhi::RasterStore::Store);
    CHECK(serial.PhysicalPasses[0].IsExported == false);
    CHECK(serial.PhysicalPasses[1].ColorLoad == rhi::RasterLoad::Load);
    CHECK(serial.PhysicalPasses[1].DepthStore == rhi::RasterStore::Discard);
    CHECK(serial.PhysicalPasses[1].IsExported == true);
    // Pass 1 loads color and depth; pass 0 stores both, pass 1 stores color only.
    CHECK(serial.PlannedLoadBytes == 2 * ATTACHMENT_BYTES);
    CHECK(serial.PlannedStoreBytes == 3 * ATTACHMENT_BYTES);
    CHECK(serial.PlannedSampledBytes == 0);
    // The candidate keeps the first pass's clears and the last pass's stores, so the final depth Discard ends it.
    const renderer::RenderGraphExecutionReport& merged = reports[MERGED];
    CHECK(merged.Execution == renderer::RenderGraphExecution::MergedOrderedGraph);
    CHECK(merged.Result == rhi::RasterStatus::Ready);
    CHECK(merged.RasterPasses == 1);
    CHECK(merged.MergedPasses == 1);
    CHECK(merged.Boundaries[0] == renderer::RenderGraphPassBoundary::Cleared);
    CHECK(merged.Boundaries[1] == renderer::RenderGraphPassBoundary::Merged);
    CHECK(merged.PhysicalPassOf[1] == 0);
    const renderer::RenderGraphPhysicalPass& group = merged.PhysicalPasses[0];
    CHECK(group.FirstPass == 0);
    CHECK(group.LastPass == 1);
    CHECK(group.Backing == plan.Resources[color].Backing);
    CHECK(group.ColorLoad == rhi::RasterLoad::Clear);
    CHECK(group.DepthLoad == rhi::RasterLoad::Clear);
    CHECK(group.ColorStore == rhi::RasterStore::Store);
    CHECK(group.DepthStore == rhi::RasterStore::Discard);
    CHECK(group.IsExported == true);
    CHECK(group.SampledBy == format::ABSENT);
    CHECK(merged.PlannedLoadBytes == 0);
    CHECK(merged.PlannedStoreBytes == ATTACHMENT_BYTES);
    // Both lowerings join the shared backing's lifetime to the cooked passes and keep their own names.
    for (usize mode = SERIAL; mode < MODE_COUNT; ++mode)
    {
        CHECK(reports[mode].FirstPass[color] == 0);
        CHECK(reports[mode].LastPass[color] == 1);
        CHECK(reports[mode].PassNames[0][0] != '\0');
        CHECK(reports[mode].PassNames[1][0] != '\0');
    }
}
TEST_CASE("Removing and restoring a loaded pane updates physical lifetimes and preserves the export",
          "[render-graph][gpu][ordered-graph][merge][scene-participation]")
{
    GraphGpuFixture fixture;
    renderer::RenderGraphPlan plan = packages::rg2_merge::MakePlan();
    Array<format::Pass> passes;
    REQUIRE(passes.TryAddRange(plan.Passes) == true);
    REQUIRE(passes.GetSize() == 2);
    // Unlike the merge cost fixture, the empty pane is an identity on both attachments.
    passes[1].DepthStore = format::Store::Store;
    plan.Passes = passes.AsView();
    const uint32 color = passes[1].Color;
    Initialize(fixture, plan, MakeMergePrograms());
    const MergeScene scene{fixture.Items[0]};
    uint64 revision = 0;
    Array<uint8> previous;
    for (const usize count : {ITEM_COUNT, usize{1}, ITEM_COUNT, usize{0}})
    {
        CAPTURE(count);
        Update(fixture, {scene.Items.GetData(), count}, ++revision);
        Array<uint8> expected;
        REQUIRE(fixture.Graph.SetEmptyPassPruning(false) == rhi::RasterStatus::Ready);
        RenderExport(fixture, renderer::RenderGraphExecution::Direct, color, expected);
        if (previous.IsEmpty() == false)
        {
            CHECK(CountMismatches(previous, expected) > 0);
        }
        REQUIRE(fixture.Graph.SetEmptyPassPruning(true) == rhi::RasterStatus::Ready);
        for (const renderer::RenderGraphExecution mode : MODES)
        {
            Array<uint8> actual;
            RenderExport(fixture, mode, color, actual);
            if (count == 0)
            {
                // CountMismatches requires drawn coverage. Removing every member must instead restore
                // the clear value to every pixel, including the footprint of the previous panes.
                REQUIRE(expected.GetSize() == ATTACHMENT_BYTES);
                REQUIRE(actual.GetSize() == expected.GetSize());
                usize mismatches = 0;
                for (usize index = 0; index < expected.GetSize(); ++index)
                {
                    const uint8 clear = expected[index % TEXEL_BYTES];
                    mismatches += expected[index] != clear || actual[index] != clear ? 1U : 0U;
                }
                CHECK(mismatches == 0);
            }
            else
            {
                CHECK(CountMismatches(expected, actual) == 0);
            }
            const renderer::SceneParticipationReport activity =
                fixture.Graph.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
            const bool shouldSkip = count < ITEM_COUNT;
            CHECK(activity.SkippedPasses == (shouldSkip == true ? 1U : 0U));
            CHECK(activity.Passes[0].Activity == renderer::ScenePassActivity::Encoded);
            if (mode != renderer::RenderGraphExecution::Direct)
            {
                const renderer::RenderGraphExecutionReport report = fixture.Graph.GetExecutionReport();
                CHECK(report.GraphPasses[1] == (shouldSkip == true ? format::ABSENT : 1U));
                CHECK(report.LastPass[color] == (shouldSkip == true ? 0U : 1U));
                REQUIRE(report.RasterPasses != 0);
                CHECK(report.PhysicalPasses[report.RasterPasses - 1].IsExported == true);
            }
        }
        previous = Move(expected);
    }
}

TEST_CASE("Pruned writes keep cooked versions in boundary diagnostics", "[ordered-graph][scene-participation]")
{
    // Exercise lowering independently of which draw selections the mixed raster/upscale profile admits.
    constexpr usize COOKED_COUNT = 4;
    constexpr usize RETAINED_COUNT = 3;
    constexpr uint32 OVERLAY = 3;
    StaticArray<format::Pass, COOKED_COUNT> plan{};
    for (format::Pass& operation : plan)
    {
        operation.Depth = format::ABSENT;
        operation.SourceColor = format::ABSENT;
    }
    plan[0].Color = 0;
    plan[1].Color = 0;
    plan[1].ColorLoad = format::Load::Load;
    plan[2].Color = 1;
    plan[2].SourceColor = 0;
    plan[2].Program = format::Technique::BilinearUpscale;
    plan[OVERLAY].Color = 0;
    plan[OVERLAY].ColorLoad = format::Load::Load;
    StaticArray<renderer::internal::OrderedPass, RETAINED_COUNT> retained{};
    retained[0].Cooked = 0;
    retained[0].Backing = 0;
    retained[1].Cooked = 2;
    retained[1].Backing = 1;
    retained[1].SourceBacking = 0;
    retained[1].IsUpscale = true;
    retained[2].Cooked = OVERLAY;
    retained[2].Backing = 0;
    retained[2].Attachment.ColorLoad = rhi::RasterLoad::Load;
    renderer::internal::OrderedLoweringInputs inputs;
    inputs.Plan = {plan.GetData(), COOKED_COUNT};
    inputs.Passes = {retained.GetData(), RETAINED_COUNT};
    StaticArray<uint32, format::MAX_PASSES> groups{};
    groups[1] = 1;
    groups[2] = 2;
    renderer::RenderGraphExecutionReport report;
    renderer::internal::ExplainBoundaries(inputs, groups, report);
    CHECK(report.Boundaries[OVERLAY] == renderer::RenderGraphPassBoundary::InterveningRead);
    CHECK(report.BoundaryOperation[OVERLAY] == 2);
    CHECK(report.BoundaryResource[OVERLAY] == 0);
    CHECK(report.BoundaryVersion[OVERLAY] == 2);

    // Without the reader the report names the surviving predecessor and its actual write.
    retained[1] = retained[2];
    inputs.Passes = {retained.GetData(), 2};
    renderer::internal::ExplainBoundaries(inputs, groups, report);
    CHECK(report.BoundaryOperation[OVERLAY] == 0);
    CHECK(report.BoundaryVersion[OVERLAY] == 1);
}

TEST_CASE("RG4b control keeps the boundary that an intervening sampled read requires",
          "[render-graph][gpu][ordered-graph][merge]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPlan plan = packages::rg2_merge_split::MakePlan();
    REQUIRE(plan.Passes.GetSize() == 3);
    REQUIRE(plan.Passes[1].Program == format::Technique::BilinearUpscale);
    const uint32 color = plan.Passes[2].Color;
    const uint32 destination = plan.Passes[1].Color;
    REQUIRE(plan.Passes[1].SourceColor == color);
    Initialize(fixture,
               plan,
               packages::rg2_merge_split::MakePrograms(shaders::renderer_composite::Vertex(),
                                                       shaders::renderer_composite::Fragment()));
    // The opaque item alone: both opaque passes draw it, the second testing the depth the first stored.
    Update(fixture, {fixture.Items.GetData(), 1}, 1);
    StaticArray<Array<uint8>, MODE_COUNT> overlay{};
    StaticArray<Array<uint8>, MODE_COUNT> upscaled{};
    for (usize mode = 0; mode < MODE_COUNT; ++mode)
    {
        RenderExport(fixture, MODES[mode], color, overlay[mode]);
        ReadExport(fixture.Device, fixture.Graph, WIDTH, HEIGHT, upscaled[mode], destination);
        if (mode == 0)
        {
            continue;
        }
        CHECK(CountMismatches(overlay[0], overlay[mode]) == 0);
        CHECK(CountMismatches(upscaled[0], upscaled[mode]) == 0);
        const renderer::RenderGraphExecutionReport report = fixture.Graph.GetExecutionReport();
        CHECK(report.Result == rhi::RasterStatus::Ready);
        // Merging changes nothing: the overlay pass loads what the upscale sampled, so it is not adjacent.
        CHECK(report.RasterPasses == 3);
        CHECK(report.MergedPasses == 0);
        CHECK(report.Boundaries[1] == renderer::RenderGraphPassBoundary::Cleared);
        CHECK(report.Boundaries[2] == renderer::RenderGraphPassBoundary::InterveningRead);
        CHECK(report.BoundaryOperation[2] == 1);
        CHECK(report.BoundaryResource[2] == color);
        CHECK(report.BoundaryVersion[2] == 1);
        CHECK(report.PhysicalPasses[0].SampledBy == 1);
        CHECK(report.PhysicalPasses[0].IsExported == false);
        CHECK(report.PhysicalPasses[1].IsUpscale == true);
        CHECK(report.PhysicalPasses[1].IsExported == true);
        CHECK(report.PhysicalPasses[2].IsExported == true);
        CHECK(report.PlannedSampledBytes == ATTACHMENT_BYTES);
        // The opaque color's lifetime extends over the read to the overlay pass.
        CHECK(report.FirstPass[color] == 0);
        CHECK(report.LastPass[color] == 2);
    }
    // The loaded image survives the second pass: the drawn center keeps the opaque item's red.
    const usize center = (usize{HEIGHT / 2} * WIDTH + WIDTH / 2) * TEXEL_BYTES;
    CHECK(overlay[0][center] > 0);
    CHECK(overlay[0][center + 1] == 0);
}
TEST_CASE("RG4b merged exports serve same-frame and delayed consumers through frames in flight",
          "[render-graph][gpu][ordered-graph][merge]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPlan plan = packages::rg2_merge::MakePlan();
    const uint32 color = plan.Passes[1].Color;
    Initialize(fixture, plan, MakeMergePrograms());
    const MergeScene scene{fixture.Items[0]};
    Update(fixture, {scene.Items.GetData(), scene.Items.GetSize()}, 1);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Depth;
    REQUIRE(fixture.Graph.GetExportAllocation(color, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Color);
    renderer::Renderer compositor;
    const renderer::RenderGraphPrograms programs = MakeMergePrograms();
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    StaticArray<StaticArray<uint8, PIXEL_BYTES>, MODE_COUNT> sameFrame{};
    StaticArray<StaticArray<uint8, PIXEL_BYTES>, MODE_COUNT> delayed{};
    StaticArray<Array<uint8>, MODE_COUNT> inFlight{};
    for (usize mode = 0; mode < MODE_COUNT; ++mode)
    {
        REQUIRE(fixture.Graph.SetExecution(MODES[mode]) == rhi::RasterStatus::Ready);
        // Same-frame consumer: the compositor samples the export after the graph writes it in one frame.
        const uint64 start = time::NowTicks();
        rhi::RasterStatus prepared = fixture.Graph.PrepareEncoding();
        while (prepared == rhi::RasterStatus::NotReady)
        {
            REQUIRE(HasTimedOut(start) == false);
            static_cast<void>(rhi::PollLifetime(fixture.Device));
            prepared = fixture.Graph.PrepareEncoding();
        }
        REQUIRE(prepared == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        REQUIRE(IsAccepted(fixture.Graph.ConfirmSubmission(completion)) == true);
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(sameFrame[mode])) == true);
        // Delayed consumer: a later frame samples the completed export, and the next graph frame overwrites it only
        // after that read, ordered by the shared RHI ledger without a host wait for the consumer.
        rhi::TextureHandle completed;
        while (fixture.Graph.GetExport(color, completed, aspect) != rhi::RasterStatus::Ready)
        {
            REQUIRE(HasTimedOut(start) == false);
            static_cast<void>(rhi::PollLifetime(fixture.Device));
        }
        REQUIRE(completed == texture);
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken consumed;
        REQUIRE(rhi::EndFrame(fixture.Device, consumed) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(delayed[mode])) == true);
        // Frames in flight: a frame whose predecessor is still in flight is refused before recording.
        usize rendered = 0;
        for (usize frame = 0; frame < IN_FLIGHT_RENDERS; ++frame)
        {
            rhi::SubmissionToken next;
            const rhi::RasterStatus status = fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, next);
            REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::NotReady));
            rendered += status == rhi::RasterStatus::Ready ? 1U : 0U;
        }
        CHECK(rendered > 0);
        ReadExport(fixture.Device, fixture.Graph, WIDTH, HEIGHT, inFlight[mode], color);
    }
    for (usize mode = 1; mode < MODE_COUNT; ++mode)
    {
        usize sameFrameMismatches = 0;
        usize delayedMismatches = 0;
        for (usize i = 0; i < PIXEL_BYTES; ++i)
        {
            sameFrameMismatches += sameFrame[0][i] != sameFrame[mode][i] ? 1U : 0U;
            delayedMismatches += delayed[0][i] != delayed[mode][i] ? 1U : 0U;
        }
        CHECK(sameFrameMismatches == 0);
        CHECK(delayedMismatches == 0);
        CHECK(CountMismatches(inFlight[0], inFlight[mode]) == 0);
    }
    REQUIRE(compositor.Release(presentation) == rhi::RasterStatus::Ready);
}
TEST_CASE("RG4b merged pair follows resized reloads retired with frames in flight",
          "[render-graph][gpu][ordered-graph][merge]")
{
    GraphGpuFixture fixture;
    const MergeScene scene{fixture.Items[0]};
    const uint32 color = packages::rg2_merge::MakePlan().Passes[1].Color;
    filesystem::Directory directory;
    REQUIRE(directory.Open(LUDUS_RG3_MERGE_DIRECTORY).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead("rg2_merge.lurgrt", file).Succeeded() == true);
    Array<uint8> cooked;
    REQUIRE(cooked.TryResize(static_cast<usize>(file.Size())) == true);
    REQUIRE(file.ReadAt(0, MakeSpan(cooked)).BytesRead == cooked.GetSize());
    // Alternate two extents; each resize is a reload of a generation with the other extent.
    constexpr usize STEP_COUNT = 4;
    StaticArray<StaticArray<Array<uint8>, STEP_COUNT>, MODE_COUNT> exports{};
    for (usize mode = 0; mode < MODE_COUNT; ++mode)
    {
        renderer::RenderGraphActivation activation;
        REQUIRE(activation.Initialize(fixture.Device,
                                      {packages::rg2_merge::INTERFACE_IDENTITY.GetData(),
                                       packages::rg2_merge::INTERFACE_IDENTITY.GetSize()},
                                      shaders::renderer_composite::Vertex(),
                                      shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
        // The activation applies the mode to each generation it activates, as the Editor and SDK hosts select it.
        REQUIRE(activation.SetExecution(MODES[mode]) == rhi::RasterStatus::Ready);
        REQUIRE(activation.GetExecution() == MODES[mode]);
        uint64 revision = 0;
        for (usize step = 0; step < STEP_COUNT; ++step)
        {
            const uint32 width = step % 2 == 0 ? WIDTH : HEIGHT;
            const uint32 height = step % 2 == 0 ? HEIGHT : WIDTH;
            Array<uint8> bytes;
            REQUIRE(scratch::WriteScratchGeneration({cooked.GetData(), cooked.GetSize()}, {0, width, height}, bytes) ==
                    true);
            renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
            core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
            REQUIRE(package.Get() != nullptr);
            REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
            const uint64 serial = activation.GetReport().CandidateGeneration + 1;
            REQUIRE(IsAccepted(activation.Stage(Move(package))) == true);
            uint64 updated = 0;
            const uint64 start = time::NowTicks();
            renderer::RenderGraph* activeOrNull = nullptr;
            while (activeOrNull == nullptr || activeOrNull->GetDrawableSceneRevision() == 0 ||
                   activation.GetReport().ActiveGeneration != serial)
            {
                REQUIRE(HasTimedOut(start) == false);
                static_cast<void>(rhi::PollLifetime(fixture.Device));
                static_cast<void>(activation.Poll());
                const renderer::RenderGraphActivationReport report = activation.GetReport();
                REQUIRE(report.Candidate != renderer::RenderGraphCandidateState::Failed);
                activeOrNull = activation.GetActiveOrNull();
                const bool isActive = report.ActiveGeneration == serial && activeOrNull != nullptr;
                if ((report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate ||
                     (isActive == true && activeOrNull->GetDrawableSceneRevision() == 0)) &&
                    updated != serial)
                {
                    renderer::RenderGraphReport coverage;
                    const rhi::RasterStatus status =
                        activation.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                          {scene.Items.GetData(), scene.Items.GetSize()},
                                          {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                          ++revision,
                                          renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                          coverage);
                    REQUIRE((IsAccepted(status) == true || status == rhi::RasterStatus::NotReady));
                    updated = IsAccepted(status) == true ? serial : updated;
                }
            }
            // A replacement with another CPU interface must leave the accepted generation drawable,
            // even when a previous generation still has a frame in flight.
            bytes[format::HEADER_FIELD_COUNT * sizeof(uint32)] ^= 1;
            renderer::RenderGraphPackage* incompatibleOrNull = new (std::nothrow) renderer::RenderGraphPackage;
            core::UniquePtr<renderer::RenderGraphPackage> incompatible{incompatibleOrNull};
            REQUIRE(incompatible.Get() != nullptr);
            REQUIRE(incompatible->Decode({bytes.GetData(), bytes.GetSize()}) ==
                    renderer::RenderGraphPackageStatus::Ready);
            REQUIRE(activation.Stage(Move(incompatible)) == rhi::RasterStatus::Unsupported);
            CHECK(activation.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
            REQUIRE(activation.GetReport().ActiveGeneration == serial);
            REQUIRE(activation.GetActiveOrNull() == activeOrNull);
            renderer::RenderGraph& graph = *activeOrNull;
            rhi::SubmissionToken completion;
            REQUIRE(graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
            // Without a wait, the next reload retires this generation while its frame may be in flight.
            if (step + 1 == STEP_COUNT || step % 2 == 0)
            {
                ReadExport(fixture.Device, graph, width, height, exports[mode][step], color);
            }
            if (MODES[mode] != renderer::RenderGraphExecution::Direct)
            {
                const renderer::RenderGraphExecutionReport lowering = graph.GetExecutionReport();
                CHECK(lowering.Execution == MODES[mode]);
                CHECK(lowering.Result == rhi::RasterStatus::Ready);
                CHECK(lowering.RasterPasses == (mode == MERGED ? 1U : 2U));
                CHECK(lowering.PlannedStoreBytes == uint64{width} * height * TEXEL_BYTES * (mode == MERGED ? 1U : 3U));
            }
        }
    }
    for (usize step = 0; step < STEP_COUNT; ++step)
    {
        if (exports[0][step].IsEmpty() == false)
        {
            CHECK(CountMismatches(exports[0][step], exports[SERIAL][step]) == 0);
            CHECK(CountMismatches(exports[0][step], exports[MERGED][step]) == 0);
        }
    }
}
