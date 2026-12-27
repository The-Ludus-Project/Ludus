#include "foliage_cook_golden.h"
#include "foliage_rank.h"
#include "internal/readback.h"
#include "l3_scene.h"
#include "recipe_ab_timing.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_material.h"
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/measurement.h>

namespace
{
using namespace ludus::foundation;
namespace cook = ludus::content::foliage_cook;
namespace golden = cook::golden;
namespace pages = ludus::content::foliage_pages;
namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;
using rr::testing::RankMethod;
using Status = rhi::RasterStatus;
constexpr uint32 WIDTH = 320;
constexpr uint32 HEIGHT = 180;
constexpr usize POSES = 22;
constexpr usize REGIONS = 3;
constexpr usize SIDE = 32;
constexpr usize SLOTS = 4;
constexpr usize CAPACITY = SIDE * SIDE * SLOTS;
constexpr float32 PAGE = 4;

SharedPtr<const rr::FoliageStand> CookGrass(Array<uint8>& outBytes)
{
    golden::GoldenCook fixture;
    REQUIRE(golden::TryInitializeGoldenCook(fixture, [](int64, int64) noexcept { return int64{1000}; }) == true);
    fixture.Domain.OriginX = 0;
    fixture.Domain.OriginZ = 0;
    fixture.SuppressionCount = 0;
    fixture.LayerCount = 1;
    fixture.Layers[0] = fixture.Layers[2];
    cook::FoliageCookLayer& grass = fixture.Layers[0];
    grass.Stratum = 0;
    grass.Height = {};
    grass.Wetness = {};
    grass.IsWetnessRequired = false;
    grass.Palette = {&fixture.GrassPalette[1], 1};
    grass.Masks = {fixture.ShrubMasks.GetData(), 1};
    fixture.Species[golden::GRASS_SPECIES].VariantCount = 1;
    fixture.Species[golden::GRASS_SPECIES].ExclusionRadii = {};
    for (usize i = 0; i < fixture.MaskValues.GetSize(); ++i)
    {
        const usize column = i % (SIDE + 1);
        fixture.MaskValues[i] = static_cast<uint16>((column + 4) * 65535 / (SIDE + 4));
    }
    cook::FoliageCookDiagnostic diagnostic;
    const cook::FoliageCookStatus cooked = golden::TryCookAll(fixture.MakeInput(), outBytes, diagnostic);
    REQUIRE(cooked == cook::FoliageCookStatus::Ok);
    pages::FoliagePageSetView view;
    pages::FoliagePageDiagnostic details;
    REQUIRE(pages::ReadFoliagePageSet(outBytes.AsView(),
                                      {golden::DOMAIN_ID, golden::TERRAIN_REVISION},
                                      {},
                                      view,
                                      details) == pages::FoliagePageStatus::Ok);
    SharedPtr<const rr::FoliageStand> stand;
    rr::FoliageResidency residency;
    const rr::FoliageExtraction extraction
    {
        .SpeciesKey = fixture.Species[golden::GRASS_SPECIES].Key,
        .SampleMetres = golden::SPACING_METRES,
        .MaximumBytes = usize{1024} * 1024,
        .MaximumPages = 16,
        .IsCosmetic = true,
    };
    REQUIRE(rr::ExtractFoliage(view, extraction, stand, residency) == Status::Ready);
    REQUIRE(residency.Placements > 500);
    for (const rr::FoliageStand::Root& root : stand->Roots)
    {
        REQUIRE(golden::IsHoleCell(root.CellX, root.CellZ) == false);
        CHECK(math::Abs(root.Transform.Translation.Y) < 0.001F);
    }
    return stand;
}

void MeasureSpread(const rr::FoliageStand& stand, RankMethod method)
{
    for (const uint32 denominator : {2U, 4U, 8U})
    {
        const float32 keep = 1.0F / static_cast<float32>(denominator);
        float32 variance = 0;
        float32 gap = 0;
        uint32 border = 0;
        uint32 keptBorder = 0;
        uint32 total[2]{};
        uint32 kept[2]{};
        for (const rr::FoliageStand::Run& run : stand.Runs)
        {
            uint32 eligible[4]{};
            uint32 retained[4]{};
            const usize end = run.First + run.Count;
            for (usize i = run.First; i < end; ++i)
            {
                const rr::FoliageStand::Root& root = stand.Roots[i];
                const math::Vector3 point = root.Transform.Translation;
                const float32 x =
                    point.X -
                    static_cast<float32>(math::Floor(static_cast<float64>(point.X) / static_cast<float64>(PAGE))) *
                        PAGE;
                const float32 z =
                    point.Z -
                    static_cast<float32>(math::Floor(static_cast<float64>(point.Z) / static_cast<float64>(PAGE))) *
                        PAGE;
                const usize window = (x >= 2 ? 1U : 0U) + (z >= 2 ? 2U : 0U);
                const bool isBorder = math::Min(math::Min(x, z), PAGE - math::Max(x, z)) < 0.25F;
                const usize half = x >= PAGE / 2 ? 1U : 0U;
                ++eligible[window];
                ++total[half];
                border += isBorder == true ? 1U : 0U;
                if (root.Rank < keep)
                {
                    ++retained[window];
                    ++kept[half];
                    keptBorder += isBorder == true ? 1U : 0U;
                    continue;
                }
                float32 nearest = 2 * PAGE * PAGE;
                for (usize j = run.First; j < end; ++j)
                {
                    if (stand.Roots[j].Rank < keep)
                    {
                        nearest = math::Min(nearest,
                                            rr::testing::MeasureDistanceSquared(point,
                                                                                stand.Roots[j].Transform.Translation,
                                                                                PAGE,
                                                                                false));
                    }
                }
                gap = math::Max(gap, math::Sqrt(nearest));
            }
            for (usize i = 0; i < 4; ++i)
            {
                const float32 error = static_cast<float32>(retained[i]) - keep * static_cast<float32>(eligible[i]);
                variance += error * error;
            }
        }
        const float32 bias = static_cast<float32>(kept[1]) / static_cast<float32>(total[1]) -
                             static_cast<float32>(kept[0]) / static_cast<float32>(total[0]);
        WARN("grass rank=" << static_cast<uint32>(method) << " denominator=" << denominator
                           << " variance=" << variance / 64 << " gap=" << gap << " relativeBorder="
                           << static_cast<float32>(keptBorder) / (keep * static_cast<float32>(border))
                           << " gradient=" << bias);
    }
}

struct GrassFrame final
{
    StaticArray<bool, CAPACITY> Visible{};
    StaticArray<uint32, REGIONS> Covered{};
};
using Sweep = StaticArray<GrassFrame, POSES>;

usize GetKeyIndex(const rr::FoliageKey& key)
{
    REQUIRE(key.Domain == golden::DOMAIN_ID);
    REQUIRE(key.Layer == golden::GRASS_LAYER);
    REQUIRE(key.Slot < SLOTS);
    const usize index = static_cast<usize>((key.CellZ + 16) * 32 + key.CellX + 16) * SLOTS + key.Slot;
    REQUIRE(index < CAPACITY);
    return index;
}

// Reproject the flat cooked terrain under the current pixel into the previous frame.
// Ignore sky, holes and parts of the stand newly revealed at the viewport edge.
uint32 MeasureCommonTerrainJump(const math::Matrix4& worldToClip,
                                math::Vector3 eye,
                                const Array<uint8>& pixels,
                                const math::Matrix4& priorWorldToClip,
                                const Array<uint8>& priorPixels)
{
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(worldToClip, clipToWorld) == math::MathStatus::Success);
    StaticArray<int32, REGIONS> change{};
    StaticArray<uint32, REGIONS> samples{};
    constexpr float32 HALF_EXTENT = SIDE * golden::SPACING_METRES / 2;
    for (usize y = HEIGHT / 2; y < HEIGHT; ++y)
    {
        for (usize x = 0; x < WIDTH; ++x)
        {
            const float32 u = 2 * (static_cast<float32>(x) + 0.5F) / WIDTH - 1;
            const float32 v = 1 - 2 * (static_cast<float32>(y) + 0.5F) / HEIGHT;
            const math::Vector4 point = clipToWorld * math::Vector4{u, v, 0.5F, 1};
            const math::Vector3 ray = math::Vector3{point.X, point.Y, point.Z} - eye * point.W;
            if (ray.Y >= 0)
            {
                continue;
            }
            const math::Vector3 ground = eye + ray * (-eye.Y / ray.Y);
            if (math::Abs(ground.X) >= HALF_EXTENT || math::Abs(ground.Z) >= HALF_EXTENT ||
                golden::IsHoleCell(static_cast<int64>(math::Floor(static_cast<float64>(ground.X) /
                                                                  static_cast<float64>(golden::SPACING_METRES))),
                                   static_cast<int64>(math::Floor(static_cast<float64>(ground.Z) /
                                                                  static_cast<float64>(golden::SPACING_METRES)))) ==
                    true)
            {
                continue;
            }
            const math::Vector4 prior = priorWorldToClip * math::Vector4{ground.X, 0, ground.Z, 1};
            if (prior.W <= 0 || math::Abs(prior.X) >= prior.W || math::Abs(prior.Y) >= prior.W)
            {
                continue;
            }
            const usize oldX = static_cast<usize>((1 + prior.X / prior.W) * (WIDTH * 0.5F));
            const usize oldY = static_cast<usize>((1 - prior.Y / prior.W) * (HEIGHT * 0.5F));
            if (oldX < WIDTH && oldY < HEIGHT)
            {
                const usize region = x * REGIONS / WIDTH;
                ++samples[region];
                change[region] += pixels[(y * WIDTH + x) * 4 + 1] == 255 ? 1 : 0;
                change[region] -= priorPixels[(oldY * WIDTH + oldX) * 4 + 1] == 255 ? 1 : 0;
            }
        }
    }
    uint32 worst = 0;
    for (usize i = 0; i < REGIONS; ++i)
    {
        REQUIRE(samples[i] > 0);
        const uint32 delta = static_cast<uint32>(change[i] < 0 ? -change[i] : change[i]);
        worst = math::Max(worst, delta * 10000 / samples[i]);
    }
    return worst;
}

uint32 RunGrassSweep(rr::Renderer& inoutRenderer,
                     rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     const rr::SceneItem& grass,
                     RankMethod method,
                     bool isGrazing,
                     bool isThinned,
                     bool hasLod,
                     Sweep& inoutControl)
{
    rr::Snapshot snapshot;
    REQUIRE(inoutRenderer.CreateSnapshot(&grass, 1, snapshot) == Status::Ready);
    rr::ViewDescription view;
    view.LodWidth = WIDTH;
    view.LodHeight = HEIGHT;
    view.EnableLod = hasLod;
    view.FoliageDensityPixels = isThinned == true ? 12.0F : 0;
    math::Matrix4 projection;
    REQUIRE(math::TryPerspectiveReverseZ(1.0F, static_cast<float32>(WIDTH) / HEIGHT, 0.1F, 50, projection) ==
            math::MathStatus::Success);
    for (math::Vector4& column : projection.Columns)
    {
        column.Z = column.W - column.Z;
    }
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(static_cast<usize>(WIDTH) * HEIGHT * 4) == true);
    Array<rr::FoliageKey> keys;
    REQUIRE(keys.TryResize(CAPACITY) == true);
    rr::ViewReport report;
    report.FoliageKeysOrNull = keys.GetData();
    report.DetailCapacity = keys.GetSize();
    GrassFrame previous;
    math::Matrix4 priorWorldToClip;
    Array<uint8> priorPixels;
    REQUIRE(priorPixels.TryResize(pixels.GetSize()) == true);
    uint32 terrainJump = 0;
    uint32 changes = 0;
    uint32 worstJump = 0;
    StaticArray<uint32, REGIONS> errors{};
    StaticArray<uint64, POSES - 2> durations{};
    StaticArray<uint64, POSES - 2> deviceTimes{};
    uint32 coarse = 0;
    constexpr char SCOPE_NAME[] = "Masked foliage";
    rhi::GpuScopeDescription scope;
    REQUIRE(rhi::MakeGpuScope(1, {SCOPE_NAME, sizeof(SCOPE_NAME) - 1}, scope) == true);
    uint64 fragments = 0;
    uint64 passing = 0;
    uint64 covered = 0;
    usize measured = 0;
    usize timed = 0;
    StaticArray<uint64, POSES - 2> passTimes{};
    for (usize pose = 0; pose < POSES; ++pose)
    {
        const usize step = pose == 0 ? 0 : pose <= 11 ? pose - 1 : POSES - 1 - pose;
        const math::Vector3 eye{0, isGrazing == true ? 0.25F : 1.6F, 11 - static_cast<float32>(step) * 0.1F};
        math::Matrix4 camera;
        REQUIRE(math::TryLookAt(eye, {0, 0.1F, 0}, {0, 1, 0}, camera) == math::MathStatus::Success);
        view.WorldToClip = projection * camera;
        rr::PreparedView prepared;
        REQUIRE(rhi::ArmGpuTiming(device) == Status::Ready);
        const Status armed = rhi::ArmGpuPassTimings(device, true);
        REQUIRE((armed == Status::Ready || armed == Status::Unsupported));
        const uint64 begin = time::NowTicks();
        REQUIRE(inoutRenderer.PrepareView(snapshot, view, prepared, report) == Status::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginGpuScope(device, scope) == Status::Ready);
        REQUIRE(inoutRenderer.DrawView(prepared, {}) == Status::Ready);
        REQUIRE(rhi::EndGpuScope(device) == Status::Ready);
        REQUIRE(rhi::EndFrame(device, completion) == Status::Ready);
        const uint64 elapsed = time::NowTicks() - begin;
        REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}) == true);
        rhi::GpuTiming gpu;
        REQUIRE(rhi::GetGpuTiming(device, gpu) == Status::Ready);
        for (usize poll = 0; poll < rr::testing::RECIPE_AB_POLL_LIMIT && gpu.State == rhi::GpuTimingState::Pending;
             ++poll)
        {
            threading::YieldThread();
            REQUIRE(rhi::GetGpuTiming(device, gpu) == Status::Ready);
        }
        REQUIRE(gpu.State == rhi::GpuTimingState::Available);
        if (armed == Status::Ready)
        {
            rhi::GpuPassTimings passes;
            REQUIRE(rhi::GetGpuPassTimings(device, passes) == Status::Ready);
            for (usize poll = 0;
                 poll < rr::testing::RECIPE_AB_POLL_LIMIT && passes.State == rhi::GpuTimingState::Pending;
                 ++poll)
            {
                threading::YieldThread();
                REQUIRE(rhi::GetGpuPassTimings(device, passes) == Status::Ready);
            }
            REQUIRE(passes.State == rhi::GpuTimingState::Available);
            REQUIRE(passes.Count == 1);
            if (pose >= 2 && passes.Passes[0].Timing.State == rhi::GpuTimingState::Available)
            {
                passTimes[timed++] = static_cast<uint64>(passes.Passes[0].Timing.DurationNanoseconds);
            }
            const profiling::GpuPassStatistics& stats = passes.Passes[0].Statistics;
            if (pose >= 2 && stats.HasFragmentInvocations == true && stats.HasPassingSamples == true)
            {
                ++measured;
                fragments += stats.FragmentInvocations;
                passing += stats.PassingSamples;
                for (usize i = 1; i < pixels.GetSize(); i += 4)
                {
                    covered += pixels[i] == 255 ? 1U : 0U;
                }
            }
        }
        if (pose >= 2)
        {
            durations[pose - 2] = elapsed;
            deviceTimes[pose - 2] = static_cast<uint64>(gpu.DurationNanoseconds);
        }
        if (pose != 0)
        {
            REQUIRE(inoutRenderer.Release(view.PreviousFoliageView) == Status::Ready);
        }
        view.PreviousFoliageView = prepared;
        coarse += report.LodObjects;
        GrassFrame frame;
        for (usize i = 0; i < report.Visible; ++i)
        {
            const usize index = GetKeyIndex(keys[i]);
            REQUIRE(frame.Visible[index] == false);
            frame.Visible[index] = true;
            if (isThinned == true)
            {
                REQUIRE(inoutControl[pose].Visible[index] == true);
            }
        }
        for (usize y = HEIGHT / 2; y < HEIGHT; ++y)
        {
            for (usize x = 0; x < WIDTH; ++x)
            {
                if (pixels[(y * WIDTH + x) * 4 + 1] == 255)
                {
                    ++frame.Covered[x * REGIONS / WIDTH];
                }
            }
        }
        REQUIRE(frame.Covered[1] > 0);
        if (isThinned == false)
        {
            inoutControl[pose] = frame;
        }
        for (usize i = 0; i < REGIONS; ++i)
        {
            const uint32 now = frame.Covered[i];
            const uint32 full = inoutControl[pose].Covered[i];
            errors[i] = math::Max(errors[i], math::Max(full, now) - math::Min(full, now));
            if (pose > 0)
            {
                const uint32 prior = previous.Covered[i];
                worstJump = math::Max(worstJump, math::Max(prior, now) - math::Min(prior, now));
            }
        }
        if (pose > 0)
        {
            terrainJump =
                math::Max(terrainJump,
                          MeasureCommonTerrainJump(view.WorldToClip, eye, pixels, priorWorldToClip, priorPixels));
            for (usize i = 0; i < CAPACITY; ++i)
            {
                changes += frame.Visible[i] != previous.Visible[i] ? 1U : 0U;
            }
        }
        if (pose == 1)
        {
            CHECK(terrainJump == 0);
            CHECK(worstJump == 0);
            CHECK(changes == 0);
        }
        priorWorldToClip = view.WorldToClip;
        std::memcpy(priorPixels.GetData(), pixels.GetData(), pixels.GetSize());
        previous = frame;
    }
    if (hasLod == true)
    {
        CHECK(coarse > 0);
    }
    const uint64 cpu = rr::testing::GetMedian(durations.GetData(), durations.GetSize());
    const uint64 gpu = rr::testing::GetMedian(deviceTimes.GetData(), deviceTimes.GetSize());
    if (timed == passTimes.GetSize())
    {
        const uint64 median = rr::testing::GetMedian(passTimes.GetData(), timed);
        WARN("masked pass ns=" << median << "," << passTimes[18] << " counter frames=" << measured
                               << " fragments=" << fragments << " passing=" << passing << " covered=" << covered);
    }
    WARN("sweep rank=" << static_cast<uint32>(method) << " grazing=" << isGrazing << " thin=" << isThinned
                       << " lod=" << hasLod << " errors=" << errors[0] << "," << errors[1] << "," << errors[2]
                       << " terrainBps=" << terrainJump << " jump=" << worstJump << " changes=" << changes
                       << " cpu=" << cpu << "," << durations[18] << " gpu=" << gpu << "," << deviceTimes[18]);
    REQUIRE(inoutRenderer.Release(view.PreviousFoliageView) == Status::Ready);
    REQUIRE(inoutRenderer.Release(snapshot) == Status::Ready);
    return terrainJump;
}
} // namespace

TEST_CASE("Grass density and authored LOD across a cooked clearing and seam", "[.][renderer][foliage-sweep]")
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
    description.EnableGpuTiming = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &failure);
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
    const uint8 maskBytes[]{0, 255, 0, 0, 0, 255, 0, 255};
    rhi::TextureHandle mask;
    REQUIRE(rhi::CreateTexture(device, {2, 1, rhi::RasterFormat::Rgba8Unorm}, {maskBytes, 8}, mask) == Status::Ready);
    rr::MaterialVersion material;
    const Status created = renderer.CreateMaterial(program, ludus::qa::L3Material(4, mask), material);
    wait(created, material);
    const math::Vector3 nearMesh[]{{-.1F, 0, 0}, {.1F, 0, 0}, {.1F, .4F, 0}, {-.1F, .4F, 0}};
    const math::Vector3 farMesh[]{{-.1F, 0, 0}, {.1F, 0, 0}, {0, .4F, 0}};
    const math::Vector2 uv[]{{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    const uint32 indices[]{0, 1, 2, 0, 2, 3};
    rr::SceneItem grass;
    grass.Surface = material;
    grass.SourceId = 1;
    grass.LodPixels = 7;
    REQUIRE(renderer.CreateMesh({nearMesh, 4, indices, 6, uv}, grass.Geometry) == Status::Ready);
    REQUIRE(renderer.CreateMesh({farMesh, 3, indices, 3, uv}, grass.LodGeometry) == Status::Ready);
    Array<uint8> bytes;
    const SharedPtr<const rr::FoliageStand> source = CookGrass(bytes);
    Array<uint8> original;
    REQUIRE(original.TryAddRange(bytes.AsView()) == true);
    for (const RankMethod method : {RankMethod::Random, RankMethod::Spread, RankMethod::Unwrapped})
    {
        grass.FoliageOrNull = rr::testing::MakeRankedStand(*source, method);
        MeasureSpread(*grass.FoliageOrNull, method);
        for (const bool isGrazing : {false, true})
        {
            Sweep control{};
            const uint32 full =
                RunGrassSweep(renderer, device, surface, grass, method, isGrazing, false, false, control);
            // Allow half a percentage point of extra local change over the moving full-density control.
            constexpr uint32 MAX_EXTRA_BASIS_POINTS = 50;
            for (const bool hasLod : {false, true})
            {
                const uint32 jump =
                    RunGrassSweep(renderer, device, surface, grass, method, isGrazing, true, hasLod, control);
                if (method == RankMethod::Random)
                {
                    CHECK(jump <= full + MAX_EXTRA_BASIS_POINTS);
                }
            }
        }
    }
    CHECK(std::memcmp(bytes.GetData(), original.GetData(), bytes.GetSize()) == 0);
    REQUIRE(rhi::Destroy(device, mask) == Status::Ready);
}
