#include "internal/readback.h"
#include "renderer_flat.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/world_cell_cook/world_cell_cook.h>
#include <ludus/graphics/renderer/static_cluster_view.hpp>
#include <ludus/graphics/rhi/measurement.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace cells = ludus::content::world_cells;
namespace cook = ludus::content::world_cell_cook;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
using State = rr::ClusterAssetState;

constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 320;
constexpr usize CHANNELS = 4;
constexpr usize COUNT = 8;
constexpr float32 FAR_DISTANCE = 2.5F;
constexpr float32 NEAR_DISTANCE = 1;
constexpr float32 BAND_DISTANCE = 2;
constexpr float64 TARGET_PIXELS = 2;
constexpr float64 ERROR_METRES = 0.0125;
constexpr usize SAMPLES = 15;
using Bindings = StaticArray<rr::StaticClusterBinding, COUNT>;
using Items = StaticArray<rr::SceneItem, COUNT>;

struct Device final
{
    rhi::DeviceHandle Handle;
    rhi::SurfaceHandle Surface;
    ~Device()
    {
        rhi::Shutdown();
    }
};

template <typename Poll>
void WaitFor(const Device& device, const Poll& poll)
{
    const uint64 start = time::NowTicks();
    Status status = poll();
    while (status == Status::Pending && time::NowTicks() - start < 15 * time::NANOSECONDS_PER_SECOND)
    {
        threading::YieldThread();
        REQUIRE(rhi::PollLifetime(device.Handle) == Status::Ready);
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

float32 GetX(usize index)
{
    return static_cast<float32>(index) * 0.5F - 1.75F;
}

struct CookTimes final
{
    uint64 CellTicks = 0;
    uint64 ClusterTicks = 0;
};

cells::StaticClusterTree BuildGrove(CookTimes& outTimes)
{
    constexpr StaticArray<std::string_view, COUNT>
        NAMES{"fir-a", "fir-b", "fir-c", "fir-d", "fir-e", "fir-f", "fir-g", "fir-h"};
    StaticArray<cook::WorldCellObjectInput, COUNT> objects{};
    StaticArray<cells::StaticScenery, COUNT> scenery{};
    for (uint32 i = 0; i < COUNT; ++i)
    {
        const float64 x = static_cast<float64>(GetX(i));
        objects[i].Id = NAMES[i];
        objects[i].Pivot = {x, 0, 0};
        objects[i].Minimum = {x - 0.22, -0.5, 0};
        objects[i].Maximum = {x + 0.22, 0.5, 0};
        scenery[i] = {i, i + 1, ERROR_METRES};
    }
    cook::RegularGridPartition partition;
    REQUIRE(cook::RegularGridPartition::TryCreate({1, 1}, partition) == true);
    Array<uint8> bytes;
    cook::WorldCellCookReport report;
    const uint64 start = time::NowTicks();
    const cook::WorldCellCookStatus cooked =
        cook::CookWorldCells({ .WorldId = "grove", .Objects = objects, .Assets = {} }, partition, {}, bytes, report);
    outTimes.CellTicks = time::NowTicks() - start;
    REQUIRE(cooked == cook::WorldCellCookStatus::Ok);
    cells::WorldCellManifestView manifest;
    cells::WorldCellDiagnostic diagnostic;
    REQUIRE(cells::ReadWorldCellManifest(bytes, bytes.GetSize(), manifest, diagnostic) == cells::WorldCellStatus::Ok);
    cells::StaticClusterTree tree;
    uint32 rebuilt = 0;
    const uint64 clusterStart = time::NowTicks();
    const cells::WorldCellStatus status = tree.Cook(manifest, scenery, rebuilt);
    outTimes.ClusterTicks = time::NowTicks() - clusterStart;
    REQUIRE(status == cells::WorldCellStatus::Ok);
    REQUIRE(rebuilt == 7);
    return tree;
}

// The full meshes bend their outer bough tips by at most 12.5 mm. All share one straight-sided LOD.
rr::Mesh CreateFir(const Device& device, rr::Renderer& inoutRenderer, float32 bend)
{
    constexpr usize STRAIGHT_VERTICES = 13;
    constexpr usize CURVED_VERTICES = STRAIGHT_VERTICES + 6;
    constexpr usize STRAIGHT_INDICES = 15;
    constexpr usize CURVED_INDICES = 33;
    const StaticArray<math::Vector3, CURVED_VERTICES> positions{{{-0.02F, -0.5F, 0},
                                                                 {0.02F, -0.5F, 0},
                                                                 {0.02F, -0.16F, 0},
                                                                 {-0.02F, -0.16F, 0},
                                                                 {-0.2F, -0.31F, 0},
                                                                 {0.2F, -0.31F, 0},
                                                                 {0, 0.12F, 0},
                                                                 {-0.16F, -0.09F, 0},
                                                                 {0.16F, -0.09F, 0},
                                                                 {0, 0.31F, 0},
                                                                 {-0.115F, 0.13F, 0},
                                                                 {0.115F, 0.13F, 0},
                                                                 {0, 0.5F, 0},
                                                                 {-0.1F + bend, -0.095F, 0},
                                                                 {0.1F + bend, -0.095F, 0},
                                                                 {-0.08F + bend, 0.11F, 0},
                                                                 {0.08F + bend, 0.11F, 0},
                                                                 {-0.0575F + bend, 0.315F, 0},
                                                                 {0.0575F + bend, 0.315F, 0}}};
    constexpr StaticArray<uint32, STRAIGHT_INDICES> STRAIGHT{0, 1, 2, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    constexpr StaticArray<uint32, CURVED_INDICES> CURVED{0,  1, 2,  0,  2,  3,  4, 5,  14, 4,  14, 13, 13, 14, 6,  7, 8,
                                                         16, 7, 16, 15, 15, 16, 9, 10, 11, 18, 10, 18, 17, 17, 18, 12};
    rr::Mesh mesh;
    const rr::MeshDescription description{positions.GetData(),
                                          bend == 0 ? STRAIGHT_VERTICES : CURVED_VERTICES,
                                          bend == 0 ? STRAIGHT.GetData() : CURVED.GetData(),
                                          bend == 0 ? STRAIGHT_INDICES : CURVED_INDICES};
    const Status status = inoutRenderer.CreateMesh(description, mesh);
    REQUIRE((status == Status::Ready || status == Status::Pending));
    WaitFor(device, [&] { return inoutRenderer.GetStatus(mesh); });
    return mesh;
}

rr::ViewDescription MakeCamera(float32 distance)
{
    rr::ViewDescription view;
    view.EnableLod = true;
    view.LodWidth = WIDTH;
    view.LodHeight = HEIGHT;
    view.CameraPosition.Z = distance;
    constexpr float32 NEAR_PLANE = 0.1F;
    constexpr float32 FAR_PLANE = 10;
    constexpr float32 DEPTH_SCALE = FAR_PLANE / (FAR_PLANE - NEAR_PLANE);
    view.WorldToClip = {{{0.5F, 0, 0, 0},
                         {0, 1, 0, 0},
                         {0, 0, -DEPTH_SCALE, -1},
                         {0, 0, (distance - NEAR_PLANE) * DEPTH_SCALE, distance}}};
    return view;
}

struct Camera final
{
    rr::StaticClusterView Selection;
    rr::Snapshot Snapshot;
    rr::StaticClusterReport Report;
};

uint32 Draw(const Device& device, rr::Renderer& inoutRenderer, rr::Snapshot snapshot, const rr::ViewDescription& camera)
{
    rr::PreparedView prepared;
    rr::ViewReport report;
    REQUIRE(inoutRenderer.PrepareView(snapshot, camera, prepared, report) == Status::Ready);
    REQUIRE(report.Submitted == COUNT);
    REQUIRE(report.Visible == COUNT);
    uint32 mask = 0;
    for (usize i = 0; i < report.Reported; ++i)
    {
        REQUIRE(report.SourceIds[i] >= 1);
        REQUIRE(report.SourceIds[i] <= COUNT);
        mask |= 1U << (report.SourceIds[i] - 1);
    }
    REQUIRE(mask == (1U << COUNT) - 1);
    rhi::SubmissionToken completion;
    REQUIRE(inoutRenderer.Submit(prepared, device.Surface, completion) == Status::Ready);
    REQUIRE(inoutRenderer.Release(prepared) == Status::Ready);
    WaitFor(device, [&] { return rhi::GetStatus(device.Handle, completion); });
    return report.Draws;
}

void CheckHandoff(const Device& device,
                  rr::Renderer& inoutRenderer,
                  const cells::StaticClusterTree& tree,
                  Bindings& inoutBindings)
{
    Camera first;
    Camera second;
    const auto visit = [&](Camera& inoutCamera, float32 distance, Status expected, uint32 draws) {
        CAPTURE(distance, draws);
        const rr::ViewDescription view = MakeCamera(distance);
        REQUIRE(inoutCamera.Selection.Publish(inoutRenderer,
                                              tree,
                                              inoutBindings,
                                              view,
                                              TARGET_PIXELS,
                                              inoutCamera.Snapshot,
                                              inoutCamera.Report) == expected);
        CHECK(Draw(device, inoutRenderer, inoutCamera.Snapshot, view) == draws);
    };
    visit(first, FAR_DISTANCE, Status::Ready, 1);
    visit(second, NEAR_DISTANCE, Status::Ready, COUNT);
    // At 2 m the outer cells project to 1.985 px, inside the 1.8..2.2 px band.
    // Inner cells project to 1.485 px. On retreat only those four instances merge.
    constexpr uint32 MIXED_DRAWS = 4 + 1;
    for (usize pass = 0; pass < 2; ++pass)
    {
        Camera& approaching = pass == 0 ? first : second;
        Camera& departing = pass == 0 ? second : first;
        visit(approaching, BAND_DISTANCE, Status::Ready, 1);
        visit(departing, BAND_DISTANCE, Status::Ready, MIXED_DRAWS);
        CHECK(departing.Report.Details == 4);
        CHECK(departing.Report.Clusters == 2);
        rr::StaticClusterBinding& late = inoutBindings[COUNT - 1];
        late.Detail = State::Pending;
        visit(approaching, NEAR_DISTANCE, Status::NotReady, 1);
        CHECK(approaching.Report.BlockedSource == COUNT);
        late.Detail = State::Failed;
        visit(approaching, NEAR_DISTANCE, Status::Failed, 1);
        late.Detail = State::Ready;
        visit(approaching, BAND_DISTANCE, Status::Ready, 1);
        visit(approaching, NEAR_DISTANCE, Status::Ready, COUNT);
        late.Coarse = State::Pending;
        visit(departing, FAR_DISTANCE, Status::NotReady, MIXED_DRAWS);
        CHECK(departing.Report.IsCoarseBlocked == true);
        late.Coarse = State::Failed;
        visit(departing, FAR_DISTANCE, Status::Failed, MIXED_DRAWS);
        late.Coarse = State::Ready;
        visit(departing, BAND_DISTANCE, Status::Ready, MIXED_DRAWS);
        CHECK(departing.Report.Details == 4);
        CHECK(departing.Report.Clusters == 2);
        visit(departing, FAR_DISTANCE, Status::Ready, 1);
        CHECK(departing.Report.Clusters == 1);
    }
    // Only the rightmost cell crosses the split threshold in this off-axis view.
    rr::ViewDescription offset = MakeCamera(BAND_DISTANCE);
    offset.CameraPosition.X = -0.6F;
    offset.WorldToClip.Columns[3].X = 0.3F;
    REQUIRE(first.Selection
                .Publish(inoutRenderer, tree, inoutBindings, offset, TARGET_PIXELS, first.Snapshot, first.Report) ==
            Status::Ready);
    CHECK(first.Report.Details == 2);
    CHECK(first.Report.Clusters == 2);
    CHECK(Draw(device, inoutRenderer, first.Snapshot, offset) == 3);
    visit(first, FAR_DISTANCE, Status::Ready, 1);
    rr::ViewDescription invalid = MakeCamera(NEAR_DISTANCE);
    invalid.WorldToClip = {};
    CHECK(first.Selection
              .Publish(inoutRenderer, tree, inoutBindings, invalid, TARGET_PIXELS, first.Snapshot, first.Report) ==
          Status::InvalidDescription);
    CHECK(Draw(device, inoutRenderer, first.Snapshot, MakeCamera(NEAR_DISTANCE)) == 1);
    const rr::Mesh saved = inoutBindings[0].Item.Geometry;
    inoutBindings[0].Item.Geometry = {};
    visit(first, NEAR_DISTANCE, Status::InvalidHandle, 1);
    inoutBindings[0].Item.Geometry = saved;
    rr::SceneItem actor = inoutBindings[0].Item;
    actor.LodGeometry = {};
    // Even a duplicate in the ordinary scene rejects the entire replacement.
    const rr::ViewDescription nearView = MakeCamera(NEAR_DISTANCE);
    CHECK(first.Selection.Publish(inoutRenderer,
                                  tree,
                                  inoutBindings,
                                  nearView,
                                  TARGET_PIXELS,
                                  first.Snapshot,
                                  first.Report,
                                  {&actor, 1}) == Status::InvalidDescription);
    CHECK(Draw(device, inoutRenderer, first.Snapshot, nearView) == 1);
    actor.SourceId = COUNT + 1;
    REQUIRE(first.Selection.Publish(inoutRenderer,
                                    tree,
                                    inoutBindings,
                                    nearView,
                                    TARGET_PIXELS,
                                    first.Snapshot,
                                    first.Report,
                                    {&actor, 1}) == Status::Ready);
    rr::PreparedView prepared;
    rr::ViewReport report;
    REQUIRE(inoutRenderer.PrepareView(first.Snapshot, nearView, prepared, report) == Status::Ready);
    CHECK(report.Submitted == COUNT + 1);
    REQUIRE(inoutRenderer.Release(prepared) == Status::Ready);
    REQUIRE(inoutRenderer.Release(first.Snapshot) == Status::Ready);
    REQUIRE(inoutRenderer.Release(second.Snapshot) == Status::Ready);
}

using Pixels = Array<uint8>;
Pixels Capture(const Device& device,
               rr::Renderer& inoutRenderer,
               const cells::StaticClusterTree& tree,
               const Bindings& bindings,
               const Items& items,
               float32 distance,
               bool isGrouped)
{
    const rr::ViewDescription view = MakeCamera(distance);
    Camera camera;
    constexpr usize MIDDLE = SAMPLES / 2;
    StaticArray<uint64, SAMPLES> measurements{};
    uint32 draws = 0;
    for (usize sample = 0; sample <= SAMPLES; ++sample)
    {
        const uint64 start = time::NowTicks();
        if (isGrouped == true)
        {
            REQUIRE(camera.Selection
                        .Publish(inoutRenderer, tree, bindings, view, TARGET_PIXELS, camera.Snapshot, camera.Report) ==
                    Status::Ready);
        }
        else
        {
            const Status status = sample == 0 ? inoutRenderer.CreateSnapshot(items.GetData(), COUNT, camera.Snapshot)
                                              : inoutRenderer.ReplaceSnapshot(items.GetData(), COUNT, camera.Snapshot);
            REQUIRE(status == Status::Ready);
        }
        draws = Draw(device, inoutRenderer, camera.Snapshot, view);
        if (sample > 0)
        {
            measurements[sample - 1] = time::NowTicks() - start;
        }
    }
    Sort(measurements.GetData(), SAMPLES, [](uint64 a, uint64 b) { return a < b; });
    CHECK(draws == (isGrouped == true && distance == FAR_DISTANCE ? 1 : COUNT));
    CHECK(camera.Report.ErrorPixels <= TARGET_PIXELS);
    const usize selectionBytes = camera.Selection.GetStorageBytes();
    const uint64 medianNanoseconds = measurements[MIDDLE];
    WARN("distance=" << distance << " grouped=" << isGrouped << " draws=" << draws
                     << " errorPx=" << camera.Report.ErrorPixels << " medianNs=" << medianNanoseconds
                     << " selectionBytes=" << selectionBytes);
    Pixels pixels;
    pixels.Resize(usize{WIDTH} * HEIGHT * CHANNELS);
    REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}) == true);
    REQUIRE(inoutRenderer.Release(camera.Snapshot) == Status::Ready);
    return pixels;
}

void Compare(const Pixels& control, const Pixels& grouped, float32 distance)
{
    usize changed = 0;
    usize foreground = 0;
    for (usize i = 0; i < control.GetSize(); i += CHANNELS)
    {
        if (std::memcmp(&control[i], &grouped[i], CHANNELS) != 0)
        {
            ++changed;
        }
        if (std::memcmp(&control[i], control.GetData(), CHANNELS) != 0)
        {
            ++foreground;
        }
    }
    WARN("distance=" << distance << " changedPixels=" << changed << " foreground=" << foreground);
    REQUIRE(foreground > 1000);
    if (distance == NEAR_DISTANCE)
    {
        CHECK(changed == 0);
    }
    else
    {
        CHECK(changed > 0);
        CHECK(changed * 10 < foreground);
    }
}
} // namespace

TEST_CASE("Static clusters publish complete views across a delayed split and merge", "[renderer][gpu][hlod]")
{
    Device device;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                        {
                                                            .Width = WIDTH,
                                                            .Height = HEIGHT,
                                                        },
                                                        description,
                                                        device.Handle,
                                                        device.Surface,
                                                        &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] Attach a raster adapter to compare static clusters.");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    const Status initialized = renderer.Initialize(device.Handle,
                                                   ludus::shaders::renderer_flat::Vertex(),
                                                   ludus::shaders::renderer_flat::Fragment(),
                                                   { .Meshes = COUNT + 1 });
    REQUIRE((initialized == Status::Ready || initialized == Status::Pending));
    WaitFor(device, [&] { return renderer.Poll(); });

    CookTimes times;
    const cells::StaticClusterTree tree = BuildGrove(times);
    Items items{};
    Bindings bindings{};
    rhi::StorageUsage base;
    REQUIRE(rhi::GetStorageUsage(device.Handle, base) == Status::Ready);
    for (usize i = 0; i < COUNT; ++i)
    {
        rr::SceneItem& item = items[i];
        item.Geometry = CreateFir(device, renderer, (static_cast<float32>(i) - 3.5F) * 0.0035F);
        item.SourceId = i + 1;
        item.Transform.Translation.X = GetX(i);
        item.Transform.Columns[1].Y = 1 - static_cast<float32>(i % 3) * 0.125F;
        item.Material.Color = {0.1F + 0.04F * static_cast<float32>(i), 0.6F, 0.32F, 1};
    }
    rhi::StorageUsage detail;
    REQUIRE(rhi::GetStorageUsage(device.Handle, detail) == Status::Ready);
    rr::Mesh coarse = CreateFir(device, renderer, 0);
    for (usize i = 0; i < COUNT; ++i)
    {
        bindings[i] = {items[i], State::Ready, State::Ready};
        bindings[i].Item.LodGeometry = coarse;
    }
    rhi::StorageUsage both;
    REQUIRE(rhi::GetStorageUsage(device.Handle, both) == Status::Ready);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device.Handle, adapter) == Status::Ready);
    WARN(adapter.Name << " cellNs=" << times.CellTicks << " clusterNs=" << times.ClusterTicks << " treeBytes="
                      << tree.GetStorageBytes() << " detailBytes=" << detail.ResourceBytes - base.ResourceBytes
                      << " coarseBytes=" << both.ResourceBytes - detail.ResourceBytes);
    CheckHandoff(device, renderer, tree, bindings);
    const char* pathOrNull = std::getenv("LUDUS_CLUSTER_CAPTURE");
    for (const float32 distance : {NEAR_DISTANCE, FAR_DISTANCE})
    {
        const Pixels control = Capture(device, renderer, tree, bindings, items, distance, false);
        const Pixels grouped = Capture(device, renderer, tree, bindings, items, distance, true);
        Compare(control, grouped, distance);
        if (pathOrNull != nullptr)
        {
            std::FILE* fileOrNull = std::fopen(pathOrNull, distance == NEAR_DISTANCE ? "wb" : "ab");
            REQUIRE(fileOrNull != nullptr);
            CHECK(std::fwrite(control.GetData(), 1, control.GetSize(), fileOrNull) == control.GetSize());
            CHECK(std::fwrite(grouped.GetData(), 1, grouped.GetSize(), fileOrNull) == grouped.GetSize());
            CHECK(std::fclose(fileOrNull) == 0);
        }
    }
    REQUIRE(renderer.Release(coarse) == Status::Ready);
    for (rr::SceneItem& item : items)
    {
        REQUIRE(renderer.Release(item.Geometry) == Status::Ready);
    }
}
