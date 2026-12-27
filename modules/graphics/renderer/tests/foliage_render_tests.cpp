#include "foliage_fixture.h"
#include "foliage_rank.h"
#include "internal/readback.h"
#include "l3_scene.h"
#include "recipe_ab_timing.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_material.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstring>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/raster.h>

namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;
using namespace ludus::foundation;
namespace timing = ludus::foundation::time;
namespace threading = ludus::foundation::threading;
namespace
{
using Status = rhi::RasterStatus;

void RunGroundRoute(rr::Renderer& inoutRenderer,
                    rhi::DeviceHandle device,
                    rhi::SurfaceHandle surface,
                    rr::SceneItem (&inoutItems)[2])
{
    rr::SceneItem& barkItem = inoutItems[0];
    rr::SceneItem& leafItem = inoutItems[1];
    REQUIRE(inoutRenderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                          ludus::shaders::renderer_composite::Fragment()) == Status::Ready);
    // A flat terrain cut around a 16 m hole at (-32,-32).
    constexpr float32 EDGES[]{-128, -40, -24, 128};
    math::Vector3 terrain[16]{};
    uint32 triangles[48]{};
    usize corners = 0;
    for (uint32 z = 0; z < 4; ++z)
    {
        for (uint32 x = 0; x < 4; ++x)
        {
            const uint32 start = z * 4 + x;
            terrain[start] = {EDGES[x], 0, EDGES[z]};
            if (x < 3 && z < 3 && (x != 1 || z != 1))
            {
                for (const uint32 offset : {0U, 4U, 5U, 0U, 5U, 1U})
                {
                    triangles[corners++] = start + offset;
                }
            }
        }
    }
    rr::SceneItem ground;
    ground.SourceId = 3;
    ground.Material.Color = {0, 0, 1, 1};
    REQUIRE(inoutRenderer.CreateMesh({terrain, 16, triangles, corners}, ground.Geometry) == Status::Ready);
    const auto wait = [&](Status status, const auto& handle) {
        for (usize i = 0; i < rr::testing::RECIPE_AB_POLL_LIMIT && status == Status::Pending; ++i)
        {
            REQUIRE(rhi::PollLifetime(device) == Status::Ready);
            status = inoutRenderer.GetStatus(handle);
        }
        REQUIRE(status == Status::Ready);
    };
    rr::MaterialProgram program;
    const Status warmed = inoutRenderer.PrewarmMaterialProgram(ludus::shaders::renderer_material::Vertex(),
                                                               ludus::shaders::renderer_material::Fragment(),
                                                               program);
    wait(warmed, program);
    const uint8 maskBytes[]{0, 255, 0, 0, 0, 255, 0, 255};
    rhi::TextureHandle mask;
    REQUIRE(rhi::CreateTexture(device, {2, 1, rhi::RasterFormat::Rgba8Unorm}, {maskBytes, 8}, mask) == Status::Ready);
    const Status created = inoutRenderer.CreateMaterial(program, ludus::qa::L3Material(4, mask), leafItem.Surface);
    wait(created, leafItem.Surface);
    barkItem.Material.Color = {1, 0, 0, 1};
    leafItem.LodPixels = 8;
    constexpr usize LAYERS = 3;
    rr::Snapshot snapshots[LAYERS];
    REQUIRE(inoutRenderer.CreateSnapshot(&ground, 1, snapshots[0]) == Status::Ready);
    REQUIRE(inoutRenderer.CreateSnapshot(&barkItem, 1, snapshots[1]) == Status::Ready);
    REQUIRE(inoutRenderer.CreateSnapshot(&leafItem, 1, snapshots[2]) == Status::Ready);
    constexpr uint32 WIDTH = 1920;
    constexpr uint32 HEIGHT = 1080;
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(static_cast<usize>(WIDTH) * HEIGHT * 4) == true);
    math::Matrix4 projection;
    REQUIRE(math::TryPerspectiveReverseZ(1.0F, static_cast<float32>(WIDTH) / HEIGHT, 0.1F, 350, projection) ==
            math::MathStatus::Success);
    for (math::Vector4& column : projection.Columns)
    {
        column.Z = column.W - column.Z;
    }
    constexpr usize SAMPLES = 20;
    using Times = StaticArray<uint64, SAMPLES>;
    Times baseCpu{};
    Times baseGpu{};
    for (const bool hasPlants : {false, true})
    {
        Times cpu{};
        Times gpu{};
        Times bark{};
        Times masked{};
        usize measured = 0;
        uint64 fragments = 0;
        uint64 passing = 0;
        uint64 covered = 0;
        uint64 peakUpload = 0;
        uint32 peakBark = 0;
        uint32 peakFine = 0;
        uint32 peakCoarse = 0;
        const usize layers = hasPlants == true ? LAYERS : 1;
        rr::PreparedView previous[LAYERS];
        for (usize frame = 0; frame <= SAMPLES; ++frame)
        {
            const usize step = frame <= SAMPLES / 2 ? frame : SAMPLES - frame;
            const math::Vector3 eye{0, 1.6F, 12 - static_cast<float32>(step) * 0.5F};
            math::Matrix4 camera;
            REQUIRE(math::TryLookAt(eye, {0, 0, -32}, {0, 1, 0}, camera) == math::MathStatus::Success);
            rr::ViewDescription view;
            view.WorldToClip = projection * camera;
            view.EnableLod = true;
            view.LodWidth = WIDTH;
            view.LodHeight = HEIGHT;
            rr::PreparedView prepared[LAYERS];
            rr::ViewReport reports[LAYERS];
            REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
            const Status armed = rhi::ArmGpuPassTimings(device, true);
            REQUIRE((armed == Status::Ready || armed == Status::Unsupported));
            const uint64 begin = timing::Now().Nanoseconds;
            for (usize i = 0; i < layers; ++i)
            {
                view.PreviousFoliageView = previous[i];
                REQUIRE(inoutRenderer.PrepareView(snapshots[i], view, prepared[i], reports[i]) == Status::Ready);
            }
            REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
            rhi::RasterPassDescription pass;
            pass.DepthStore = rhi::RasterStore::Store;
            for (usize i = 0; i < layers; ++i)
            {
                rhi::GpuScopeDescription scope;
                constexpr const char* NAMES[]{"Land", "Bark", "Leaf"};
                REQUIRE(rhi::MakeGpuScope(static_cast<uint32>(i + 1), {NAMES[i], 4}, scope) == true);
                REQUIRE(rhi::BeginGpuScope(device, scope) == Status::Ready);
                REQUIRE(inoutRenderer.DrawView(prepared[i], pass) == Status::Ready);
                REQUIRE(rhi::EndGpuScope(device) == Status::Ready);
                pass.ColorLoad = rhi::RasterLoad::Load;
                pass.DepthLoad = rhi::RasterLoad::Load;
            }
            rhi::SubmissionToken completion;
            REQUIRE(rhi::EndFrame(device, completion) == Status::Ready);
            const uint64 elapsed = timing::Now().Nanoseconds - begin;
            REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}) == true);
            rhi::GpuTiming deviceTiming;
            REQUIRE(rhi::GetGpuTiming(device, deviceTiming) == Status::Ready);
            for (usize poll = 0;
                 poll < rr::testing::RECIPE_AB_POLL_LIMIT && deviceTiming.State == rhi::GpuTimingState::Pending;
                 ++poll)
            {
                threading::YieldThread();
                REQUIRE(rhi::GetGpuTiming(device, deviceTiming) == Status::Ready);
            }
            REQUIRE(deviceTiming.State == rhi::GpuTimingState::Available);
            if (frame > 0)
            {
                cpu[frame - 1] = elapsed;
                gpu[frame - 1] = static_cast<uint64>(deviceTiming.DurationNanoseconds);
            }
            if (hasPlants == true)
            {
                REQUIRE(reports[1].Draws == 1);
                REQUIRE(reports[2].Draws == 2);
                peakBark = math::Max(peakBark, reports[1].Visible);
                peakFine = math::Max(peakFine, reports[2].Visible - reports[2].LodObjects);
                peakCoarse = math::Max(peakCoarse, reports[2].LodObjects);
                peakUpload =
                    math::Max(peakUpload, static_cast<uint64>(reports[1].InstanceBytes + reports[2].InstanceBytes));
            }
            if (armed == Status::Ready)
            {
                rhi::GpuPassTimings times;
                REQUIRE(rhi::GetGpuPassTimings(device, times) == Status::Ready);
                for (usize poll = 0;
                     poll < rr::testing::RECIPE_AB_POLL_LIMIT && times.State == rhi::GpuTimingState::Pending;
                     ++poll)
                {
                    threading::YieldThread();
                    REQUIRE(rhi::GetGpuPassTimings(device, times) == Status::Ready);
                }
                REQUIRE(times.State == rhi::GpuTimingState::Available);
                REQUIRE(times.Count == layers);
                if (hasPlants == true && frame > 0)
                {
                    bark[frame - 1] = static_cast<uint64>(times.Passes[1].Timing.DurationNanoseconds);
                    masked[frame - 1] = static_cast<uint64>(times.Passes[2].Timing.DurationNanoseconds);
                    const profiling::GpuPassStatistics& statistics = times.Passes[2].Statistics;
                    if (statistics.HasFragmentInvocations == true && statistics.HasPassingSamples == true)
                    {
                        ++measured;
                        fragments += statistics.FragmentInvocations;
                        passing += statistics.PassingSamples;
                    }
                }
            }
            uint32 green = 0;
            uint32 red = 0;
            uint32 blue = 0;
            for (usize i = 0; i < pixels.GetSize(); i += 4)
            {
                red += pixels[i] == 255 ? 1U : 0U;
                green += pixels[i + 1] == 255 ? 1U : 0U;
                blue += pixels[i + 2] == 255 ? 1U : 0U;
            }
            REQUIRE(blue > 0);
            REQUIRE((green > 0) == hasPlants);
            REQUIRE((red > 0) == hasPlants);
            if (frame > 0)
            {
                covered += green;
            }
            for (usize i = 0; i < layers; ++i)
            {
                if (frame != 0)
                {
                    REQUIRE(inoutRenderer.Release(previous[i]) == Status::Ready);
                }
                previous[i] = prepared[i];
            }
        }
        for (usize i = 0; i < layers; ++i)
        {
            REQUIRE(inoutRenderer.Release(previous[i]) == Status::Ready);
        }
        if (hasPlants == false)
        {
            baseCpu = cpu;
            baseGpu = gpu;
        }
        const auto report = [](const char* name, Times values) {
            const uint64 median = rr::testing::GetMedian(values.GetData(), SAMPLES);
            WARN(name << " ns=" << median << "," << values[18]);
        };
        report("CPU", cpu);
        report("GPU", gpu);
        if (hasPlants == true)
        {
            for (usize i = 0; i < SAMPLES; ++i)
            {
                cpu[i] -= math::Min(cpu[i], baseCpu[i]);
                gpu[i] -= math::Min(gpu[i], baseGpu[i]);
            }
            report("incremental CPU", cpu);
            report("incremental GPU", gpu);
            report("bark", bark);
            report("masked", masked);
            rhi::StorageUsage usage;
            REQUIRE(rhi::GetStorageUsage(device, usage) == Status::Ready);
            WARN("ground peak bark=" << peakBark << " near=" << peakFine << " far=" << peakCoarse
                                     << " upload=" << peakUpload << " host=" << inoutRenderer.GetHostBytes()
                                     << " resources=" << usage.PeakResourceBytes);
            WARN("ground frames=" << measured << " fragments=" << fragments << " passing=" << passing
                                  << " covered=" << covered);
        }
    }
    for (rr::Snapshot& snapshot : snapshots)
    {
        REQUIRE(inoutRenderer.Release(snapshot) == Status::Ready);
    }
    REQUIRE(rhi::Destroy(device, mask) == Status::Ready);
}
} // namespace

TEST_CASE("Direct foliage scales to 250000 placements without replicating geometry", "[.][renderer][foliage-stress]")
{
    namespace pages = ludus::content::foliage_pages;
    constexpr uint32 COUNT = 250000;
    const int32 route = GENERATE(0, 1, 2);
    const bool isGround = route == 2;
    const int32 halfWidth = isGround == true ? 256 : 250;
    constexpr uint32 PAGE_COUNT = 64;
    constexpr int32 SIDE = 64;
    constexpr int32 CELL_SIZE = 128;
    constexpr int64 PAGE_WIDTH = static_cast<int64>(SIDE) * CELL_SIZE;
    constexpr pages::FoliageLayer LAYERS[]{{1, 1, CELL_SIZE}};
    constexpr pages::FoliageSpecies SPECIES[]{{7, 1, 1}, {8, 1, 1}};
    const bool isMixed = route != 0;
    StaticArray<pages::FoliagePage, PAGE_COUNT> directory{};
    Array<pages::FoliagePlacement> roots;
    REQUIRE(roots.TryEnsureCapacity(COUNT) == true);
    usize index = 0;
    for (int32 row = -4; row < 4; ++row)
    {
        for (int32 column = -4; column < 4; ++column)
        {
            pages::FoliagePage& page = directory[index++];
            page.PageX = column;
            page.PageZ = row;
            page.FirstPlacement = static_cast<uint32>(roots.GetSize());
            const int64 minimumX = column * PAGE_WIDTH;
            const int64 minimumZ = row * PAGE_WIDTH;
            page.Bounds = {minimumX, minimumZ, minimumX + PAGE_WIDTH, minimumZ + PAGE_WIDTH, 0, 0};
            for (int32 z = math::Max(row * SIDE, -halfWidth); z < math::Min((row + 1) * SIDE, halfWidth); ++z)
            {
                for (int32 x = math::Max(column * SIDE, -halfWidth); x < math::Min((column + 1) * SIDE, halfWidth); ++x)
                {
                    // Two intersecting paths, a terrain hole and a rectangular exclusion.
                    if (isGround == true &&
                        ((x >= -4 && x < 4) || (z >= -4 && z < 4) || (x >= -80 && x < -48 && z >= -80 && z < -48) ||
                         (x >= 16 && x < 60 && z >= -120 && z < -52)))
                    {
                        continue;
                    }
                    pages::FoliagePlacement placement;
                    placement.Layer = 1;
                    placement.CellX = x;
                    placement.CellZ = z;
                    placement.Scale = 4096;
                    placement.Species = isMixed == true && (x + z) % 2 != 0 ? 1 : 0;
                    roots.Add(placement);
                    ++page.PlacementCount;
                }
            }
        }
    }
    REQUIRE(roots.GetSize() == COUNT);
    pages::FoliagePageSetDescription scene;
    scene.Header = { .GeneratorVersion = 1, .PageSize = SIDE * CELL_SIZE, .DomainId = 11 };
    scene.Layers = LAYERS;
    scene.Species = SPECIES;
    scene.Pages = {directory.GetData(), directory.GetSize()};
    scene.Placements = roots.AsView();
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
    rhi::StartupInfo failure;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1920, .Height = 1080 }, description, device, surface, &failure);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device,
                                ludus::shaders::renderer_flat::Vertex(),
                                ludus::shaders::renderer_flat::Fragment()) == rhi::RasterStatus::Ready);
    using RasterResult = rhi::RasterStatus;
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(usize{1920} * 1080 * 4) == true);
    Array<uint8> control;
    REQUIRE(control.TryResize(pixels.GetSize()) == true);
    const auto measureStorage = [&]() {
        rhi::StorageUsage usage;
        REQUIRE(rhi::GetStorageUsage(device, usage) == RasterResult::Ready);
        return usage;
    };
    const uint64 initialBytes = measureStorage().ResourceBytes;
    const math::Vector3 finePositions[]{{-.1F, -.1F, .5F}, {.1F, -.1F, .5F}, {0, .1F, .5F}};
    const uint32 indices[]{0, 1, 2};
    rr::Mesh fine;
    if (isGround == false)
    {
        REQUIRE(renderer.CreateMesh({finePositions, 3, indices, 3}, fine) == RasterResult::Ready);
    }
    const usize parts = isMixed == true ? 2 : 1;
    rr::SceneItem items[2];
    const math::Vector3 positions[]{{-.05F, -.05F, .5F}, {.05F, -.05F, .5F}, {0, .05F, .5F}};
    rr::Mesh coarse;
    if (isMixed == true && isGround == false)
    {
        REQUIRE(renderer.CreateMesh({positions, 3, indices, 3}, coarse) == RasterResult::Ready);
        items[1].LodGeometry = coarse;
        items[1].LodPixels = 2;
    }
    const uint64 meshBytes = measureStorage().ResourceBytes - initialBytes;
    REQUIRE((meshBytes > 0) == (isGround == false));
    for (usize part = 0; part < parts; ++part)
    {
        items[part].Geometry = fine;
        items[part].SourceId = part + 1;
        items[part].Material.Color = {0, 1, 0, 1};
        items[part].FoliageOrNull = rr::testing::MakeFoliageStand(scene,
                                                                  {
                                                                      .SpeciesKey = SPECIES[part].Key,
                                                                      .MaximumBytes = 32000000,
                                                                      .MaximumPages = PAGE_COUNT,
                                                                      .IsCosmetic = true,
                                                                  });
    }
    if (isGround == true)
    {
        const math::Vector3 leaves[]{{-.1F, 0, 0}, {.1F, 0, 0}, {.1F, .4F, 0}, {-.1F, .4F, 0}};
        const math::Vector3 blade[]{{-.1F, 0, 0}, {.1F, 0, 0}, {0, .4F, 0}};
        const math::Vector2 uv[]{{0, 1}, {1, 1}, {1, 0}, {0, 0}};
        const uint32 corners[]{0, 1, 2, 0, 2, 3};
        REQUIRE(renderer.CreateMesh({leaves, 4, corners, 6, uv}, items[1].Geometry) == RasterResult::Ready);
        REQUIRE(renderer.CreateMesh({blade, 3, corners, 3, uv}, items[1].LodGeometry) == RasterResult::Ready);
        items[0].Geometry = items[1].LodGeometry;
        RunGroundRoute(renderer, device, surface, items);
        // Edit four pages while retaining the previous snapshot. F1 replaces the whole stand.
        rr::Snapshot retained;
        REQUIRE(renderer.CreateSnapshot(items, parts, retained) == RasterResult::Ready);
        for (const usize page : {27U, 28U, 35U, 36U})
        {
            const pages::FoliagePage& entry = directory[page];
            for (uint32 i = 0; i < entry.PlacementCount; ++i)
            {
                roots[entry.FirstPlacement + i].Yaw = 8192;
            }
        }
        const uint64 start = timing::Now().Nanoseconds;
        for (usize part = 0; part < parts; ++part)
        {
            const SharedPtr<const rr::FoliageStand> revised =
                rr::testing::MakeFoliageStand(scene,
                                              {
                                                  .SpeciesKey = SPECIES[part].Key,
                                                  .MaximumBytes = 32000000,
                                                  .MaximumPages = PAGE_COUNT,
                                                  .IsCosmetic = true,
                                              });
            const rr::FoliageStand& old = *items[part].FoliageOrNull;
            REQUIRE(revised->Roots.GetSize() == old.Roots.GetSize());
            usize modified = 0;
            for (usize i = 0; i < old.Roots.GetSize(); ++i)
            {
                const rr::FoliageStand::Root& a = old.Roots[i];
                const rr::FoliageStand::Root& b = revised->Roots[i];
                REQUIRE(a.Transform.Translation == b.Transform.Translation);
                REQUIRE(a.Rank == b.Rank);
                modified += a.Transform != b.Transform ? 1U : 0U;
            }
            REQUIRE(modified > 0);
            REQUIRE(modified < old.Roots.GetSize());
            items[part].FoliageOrNull = revised;
        }
        rr::Snapshot candidate;
        REQUIRE(renderer.CreateSnapshot(items, parts, candidate) == RasterResult::Ready);
        WARN("four dirty pages, full rebuild and validation ns=" << timing::Now().Nanoseconds - start);
        REQUIRE(renderer.Release(candidate) == RasterResult::Ready);
        REQUIRE(renderer.Release(retained) == RasterResult::Ready);
        return;
    }
    rr::Snapshot snapshot;
    REQUIRE(renderer.CreateSnapshot(items, parts, snapshot) == RasterResult::Ready);
    if (isMixed == false)
    {
        rr::testing::MeasureRankCost(*items[0].FoliageOrNull);
    }
    CHECK(measureStorage().ResourceBytes == initialBytes + meshBytes);
    rr::ViewDescription camera;
    camera.EnableLod = isMixed;
    camera.LodWidth = 1920;
    camera.LodHeight = 1080;
    camera.WorldToClip.Columns[0].X = 1.0F / 128;
    camera.WorldToClip.Columns[1].Y = 1.0F / 128;
    camera.WorldToClip.Columns[2].Y = 0.75F / 128;
    camera.WorldToClip.Columns[2].Z = 1.0F / 256;
    camera.WorldToClip.Columns[3].Z = 0.5F;
    for (const bool isEdge : {false, true})
    {
        camera.WorldToClip.Columns[3].X = isEdge == true ? 1.85F : 0;
        uint32 fineCount = 0;
        for (const bool whole : {false, true})
        {
            camera.ShouldSubmitWholePages = whole;
            constexpr usize SAMPLES = 20;
            StaticArray<uint64, SAMPLES> durations{};
            StaticArray<uint64, SAMPLES> deviceTimes{};
            rr::ViewReport report;
            for (usize sample = 0; sample <= SAMPLES; ++sample)
            {
                rr::PreparedView view;
                REQUIRE(rhi::ArmGpuTiming(device) == RasterResult::Ready);
                const uint64 start = timing::Now().Nanoseconds;
                REQUIRE(renderer.PrepareView(snapshot, camera, view, report) == RasterResult::Ready);
                rhi::SubmissionToken completion;
                REQUIRE(renderer.Submit(view, surface, completion) == RasterResult::Ready);
                const uint64 elapsed = timing::Now().Nanoseconds - start;
                REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}) == true);
                rhi::GpuTiming gpu;
                REQUIRE(rhi::GetGpuTiming(device, gpu) == RasterResult::Ready);
                for (usize poll = 0;
                     poll < rr::testing::RECIPE_AB_POLL_LIMIT && gpu.State == rhi::GpuTimingState::Pending;
                     ++poll)
                {
                    threading::YieldThread();
                    REQUIRE(rhi::GetGpuTiming(device, gpu) == RasterResult::Ready);
                }
                REQUIRE(gpu.State == rhi::GpuTimingState::Available);
                if (sample != 0)
                {
                    durations[sample - 1] = elapsed;
                    deviceTimes[sample - 1] = static_cast<uint64>(gpu.DurationNanoseconds);
                }
                REQUIRE(renderer.Release(view) == RasterResult::Ready);
            }
            usize covered = 0;
            for (usize channel = 1; channel < pixels.GetSize(); channel += 4)
            {
                covered += pixels[channel] == 255 ? 1U : 0U;
            }
            REQUIRE(covered > 0);
            if (whole == true)
            {
                CHECK(std::memcmp(control.GetData(), pixels.GetData(), pixels.GetSize()) == 0);
            }
            else
            {
                std::memcpy(control.GetData(), pixels.GetData(), pixels.GetSize());
            }
            CHECK(report.Submitted == COUNT);
            CHECK(report.Draws == parts);
            CHECK(report.InstanceBytes == static_cast<usize>(report.Visible) * 192);
            if (isEdge == false)
            {
                CHECK(report.Visible == COUNT);
                CHECK(report.LodObjects == (isMixed == true ? COUNT / 2 : 0));
            }
            else if (whole == false)
            {
                fineCount = report.Visible;
                CHECK(fineCount > 0);
                CHECK(fineCount < COUNT);
            }
            else
            {
                CHECK(report.Visible > fineCount);
            }
            const uint64 cpuMedian = rr::testing::GetMedian(durations.GetData(), SAMPLES);
            const uint64 gpuMedian = rr::testing::GetMedian(deviceTimes.GetData(), SAMPLES);
            WARN("Foliage CPU prepare+submit and device frame ns, mixed="
                 << isMixed << " edge=" << isEdge << " whole=" << whole << " p50=" << cpuMedian
                 << " p95=" << durations[18] << " gpu50=" << gpuMedian << " gpu95=" << deviceTimes[18]
                 << " draws=" << report.Draws << " submitted=" << report.Visible << " upload=" << report.InstanceBytes
                 << " host=" << renderer.GetHostBytes() << " mesh=" << meshBytes << " covered=" << covered
                 << " peakResources=" << measureStorage().PeakResourceBytes);
        }
    }
}

TEST_CASE("Masked foliage picks the same placement as individual draws on either side of a seam",
          "[renderer][gpu][foliage]")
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
    rhi::StartupInfo failure;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 96, .Height = 64 }, description, device, surface, &failure);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(device,
                                ludus::shaders::renderer_flat::Vertex(),
                                ludus::shaders::renderer_flat::Fragment()) == Status::Ready);
    REQUIRE(renderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                     ludus::shaders::renderer_composite::Fragment()) == Status::Ready);
    rr::MaterialProgram program;
    const auto wait = [&](Status status, const auto& handle) {
        for (usize i = 0; i < rr::testing::RECIPE_AB_POLL_LIMIT && status == Status::Pending; ++i)
        {
            REQUIRE(rhi::PollLifetime(device) == Status::Ready);
            status = renderer.GetStatus(handle);
        }
        REQUIRE(status == Status::Ready);
    };
    const Status warmed = renderer.PrewarmMaterialProgram(ludus::shaders::renderer_material::Vertex(),
                                                          ludus::shaders::renderer_material::Fragment(),
                                                          program);
    wait(warmed, program);
    const uint8 maskBytes[]{0, 0, 0, 0, 0, 0, 0, 255};
    rhi::TextureHandle mask;
    REQUIRE(rhi::CreateTexture(device, {2, 1, rhi::RasterFormat::Rgba8Unorm}, {maskBytes, 8}, mask) == Status::Ready);
    rr::MaterialVersion material;
    const Status created = renderer.CreateMaterial(program, ludus::qa::L3Material(4, mask), material);
    wait(created, material);
    constexpr usize VERTICES = 4;
    const math::Vector3 positions[]{{-.2F, -.2F, .5F}, {.2F, -.2F, .5F}, {.2F, .2F, .5F}, {-.2F, .2F, .5F}};
    const math::Vector2 uv[]{{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rr::Mesh mesh;
    REQUIRE(renderer.CreateMesh({positions, VERTICES, indices, 6, uv}, mesh) == Status::Ready);
    constexpr usize COUNT = 5;
    constexpr usize BYTES = usize{96} * 64 * 4;
    StaticArray<uint8, BYTES> control{};
    for (const bool isReference : {true, false})
    {
        rr::SceneItem items[COUNT];
        constexpr int32 CELLS[]{-2, -1, 0, 1, 4};
        for (usize i = 0; i < COUNT; ++i)
        {
            items[i].Geometry = mesh;
            items[i].Surface = material;
            items[i].SourceId = i + 1;
            items[i].Transform.Translation.X = static_cast<float32>(CELLS[i]) * .5F;
        }
        if (isReference == false)
        {
            items[0].FoliageOrNull = rr::testing::MakeSeamStand();
            items[0].Transform = {};
        }
        rr::Snapshot snapshot;
        REQUIRE(renderer.CreateSnapshot(items, isReference == true ? COUNT : 1, snapshot) == Status::Ready);
        rr::ViewDescription camera;
        camera.Reference = isReference;
        camera.ShouldEncodePicking = true;
        rr::ViewReport report;
        rr::FoliageKey keys[COUNT]{};
        report.FoliageKeysOrNull = keys;
        report.DetailCapacity = COUNT;
        rr::PreparedView view;
        REQUIRE(renderer.PrepareView(snapshot, camera, view, report) == Status::Ready);
        REQUIRE(report.Draws == (isReference == true ? COUNT : 1));
        REQUIRE(rhi::SetFrameTarget(device, surface, {96, 64, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(renderer.Submit(view, surface, completion) == Status::Ready);
        StaticArray<uint8, BYTES> pixels{};
        REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetData(), BYTES}) == true);
        for (usize i = 0; i < 4; ++i)
        {
            constexpr usize ROW = 32;
            constexpr usize PROBE_OFFSET = usize{4} * 4;
            const usize center = (ROW * 96 + i * 24) * 4;
            const uint8 pick = pixels[center + PROBE_OFFSET];
            REQUIRE(pick == i + 1);
            if (i > 0)
            {
                CHECK(pixels[center - PROBE_OFFSET] == 0);
            }
            if (isReference == false)
            {
                CHECK(keys[pick - 1] == rr::FoliageKey{11, CELLS[i], 0, 1, 0});
            }
        }
        if (isReference == true)
        {
            control = pixels;
        }
        else
        {
            CHECK(pixels == control);
        }
        REQUIRE(renderer.Release(view) == Status::Ready);
        REQUIRE(renderer.Release(snapshot) == Status::Ready);
    }
    REQUIRE(rhi::Destroy(device, mask) == Status::Ready);
}
