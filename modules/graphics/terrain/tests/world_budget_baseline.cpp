// Open-world OW1 resident baseline (docs/architecture/world-budgets.md#measurement-procedure). Generate, cook and
// write the pinned resident World, read it back, admit it against the native desktop budget, load it into the
// static terrain renderer on a real device, walk the pinned route and evaluate every measurement against the same
// budget row that editor preview and cook admission use. Hidden cases; scripts/world-budget-baseline runs a cold
// process and then warm processes against one cache directory and collects the WB* rows they print.

#include "renderer_terrain_static.h"
#include "terrain_static_scenes.h"
#include "test_files.hpp"

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/content/world_budget/world_budget.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <cstdlib>
#include <string_view>

#if defined(LUDUS_PLATFORM_WINDOWS) == false
#    include <time.h>
#endif

using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
namespace content_terrain = ludus::content::terrain;
namespace foliage = ludus::content::foliage_cook;
namespace budget = ludus::content::world_budget;
namespace filesystem = ludus::foundation::filesystem;
namespace rhi = ludus::graphics::rhi;
namespace timing = ludus::foundation::time;

// The budget's byte model uses the renderer's vertex stride and default patch size.
static_assert(budget::DEFAULT_WORLD_TERRAIN_VERTEX_BYTES == TERRAIN_VERTEX_STRIDE_BYTES);
static_assert(budget::DEFAULT_WORLD_PATCH_CELLS == DEFAULT_TERRAIN_RENDER_PATCH_CELLS);

namespace
{
// Pinned resident recipe: docs/architecture/world-budgets.md#reference-workloads.
constexpr uint64 RESIDENT_SEED = 3453;
constexpr uint32 TERRAIN_RANDOM_DOMAIN = 1;
constexpr content_terrain::TerrainNoiseShape RESIDENT_SHAPE
{
    .MinimumElevationMetres = 0,
    .MaximumElevationMetres = 120,
    .FeatureSizeMetres = 400,
    .Roughness = 0.5,
    .Profile = content_terrain::TerrainNoiseProfile::Hills,
};
constexpr uint64 TERRAIN_REVISION = 1;
constexpr float32 HEIGHT_QUANTUM_METRES = 1.0F / 256.0F;
constexpr uint64 FOLIAGE_DOMAIN_ID = 1;
constexpr uint16 FOLIAGE_LAYER_ID = 1;
constexpr uint64 FOLIAGE_LAYER_SEED = 3453;
constexpr uint16 FOLIAGE_SLOTS_PER_CELL = 2;
constexpr float64 FOLIAGE_CELL_METRES = 2;
constexpr uint64 FOLIAGE_SPECIES_KEY = 1;

// Pinned route: along Z = 512 m from X = 64 m to 960 m, then back to 704 m, crossing every page seam both ways.
constexpr float64 ROUTE_Z_METRES = 512;
constexpr StaticArray<float64, 3> ROUTE_X_METRES{64, 960, 704};
constexpr float64 EYE_HEIGHT_METRES = 1.7;
constexpr float64 LOOK_AHEAD_METRES = 100;
constexpr float64 LOOK_DROP_METRES = 10;
constexpr float32 VERTICAL_FOV_RADIANS = 1.0471976F;
constexpr float32 NEAR_METRES = 0.1F;
constexpr float32 FAR_METRES = 3000;
constexpr float64 LOD_REFINE_PIXELS = 2;
constexpr math::Vector3 SUN_TOWARD_WORLD{0.4F, 0.8F, 0.2F};
constexpr math::Vector3 AMBIENT_COLOR{0.3F, 0.3F, 0.3F};

constexpr std::string_view MANIFEST_FILE = "resident.lutrn";
constexpr std::string_view PAGES_FILE = "resident.lutpg";
constexpr std::string_view FOLIAGE_FILE = "resident.lufol";
constexpr StaticArray<uint8, 4> GROUND_COLOR{96, 128, 64, 255};

constexpr float64 NANOSECONDS = 1.0e9;
constexpr float64 P99 = 0.99;
constexpr float64 P50 = 0.5;
/// The submission comparison draws every fourth pose of the route, once per path.
constexpr float64 COMPARISON_FRAME_STRIDE = 4;
constexpr timing::Duration DEVICE_DEADLINE = timing::Seconds(30);

/// Seconds between two monotonic timestamps.
float64 GetSeconds(timing::Timestamp start, timing::Timestamp end)
{
    timing::Duration elapsed;
    REQUIRE(timing::TryElapsed(start, end, elapsed) == timing::TimeStatus::Ok);
    return timing::ToSeconds(elapsed);
}

/// Nearest-rank percentile of samples; sorts them in place.
float64 GetPercentile(Array<float64>& inoutSamples, float64 fraction)
{
    if (inoutSamples.IsEmpty() == true)
    {
        return 0;
    }
    Sort(inoutSamples.GetData(), inoutSamples.GetSize(), [](float64 left, float64 right) { return left < right; });
    const float64 rank = math::Ceil(fraction * static_cast<float64>(inoutSamples.GetSize()));
    const usize index = rank < 1 ? 0 : static_cast<usize>(rank) - 1;
    return inoutSamples[index < inoutSamples.GetSize() ? index : inoutSamples.GetSize() - 1];
}

struct CacheFiles final
{
    String Directory;
    String Manifest;
    String Pages;
    String Foliage;
};

bool TryGetCache(CacheFiles& outFiles)
{
    const char* directoryOrNull = std::getenv("LUDUS_WORLD_BUDGET_CACHE");
    if (directoryOrNull == nullptr || directoryOrNull[0] == '\0')
    {
        return false;
    }
    CacheFiles files;
    const std::string_view directory{directoryOrNull};
    const auto join = [&directory](std::string_view name, String& outPath) {
        return outPath.TryAppend(directory) == StringStatus::Ok && outPath.TryAppend("/") == StringStatus::Ok &&
               outPath.TryAppend(name) == StringStatus::Ok;
    };
    if (files.Directory.TryAppend(directory) != StringStatus::Ok || join(MANIFEST_FILE, files.Manifest) == false ||
        join(PAGES_FILE, files.Pages) == false || join(FOLIAGE_FILE, files.Foliage) == false)
    {
        return false;
    }
    outFiles = Move(files);
    return true;
}

/// CPU seconds this thread has run. It excludes the time in which other processes hold the processor, so it separates
/// the renderer's own cost from host load. Zero on Windows, which this supplement does not cover.
float64 GetThreadSeconds()
{
#if defined(LUDUS_PLATFORM_WINDOWS)
    return 0;
#else
    timespec elapsed{};
    REQUIRE(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &elapsed) == 0);
    return static_cast<float64>(elapsed.tv_sec) + static_cast<float64>(elapsed.tv_nsec) / NANOSECONDS;
#endif
}

/// The pinned resident elevation field: one sample per lattice point of the revision domain.
struct ResidentField final
{
    content_terrain::TerrainRevisionLayout Layout{};
    content_terrain::TerrainFieldGrid Grid{};
    Array<float32> Elevations;
};

void GenerateField(const budget::WorldWorkload& workload, ResidentField& outField)
{
    const float64 pageMetres = static_cast<float64>(workload.CellsPerPage) * workload.SampleSpacingMetres;
    const uint32 pagesX = static_cast<uint32>(math::Ceil(workload.ExtentXMetres / pageMetres));
    const uint32 pagesZ = static_cast<uint32>(math::Ceil(workload.ExtentZMetres / pageMetres));
    ResidentField field;
    field.Grid =
    {
        .Columns = (pagesX * workload.CellsPerPage) + 1,
        .Rows = (pagesZ * workload.CellsPerPage) + 1,
        .SpacingXMetres = static_cast<float32>(workload.SampleSpacingMetres),
        .SpacingZMetres = static_cast<float32>(workload.SampleSpacingMetres),
    };
    REQUIRE(content_terrain::IsTerrainFieldGridValid(field.Grid) == true);
    const float64 extent =
        math::Max(static_cast<float64>(field.Grid.Columns - 1), static_cast<float64>(field.Grid.Rows - 1)) *
        workload.SampleSpacingMetres;
    REQUIRE(content_terrain::CanSampleTerrainNoise(RESIDENT_SHAPE, extent) == true);
    math::RandomKey key;
    REQUIRE(math::TryMakeRandomKey(RESIDENT_SEED, TERRAIN_RANDOM_DOMAIN, key) == math::MathStatus::Success);
    REQUIRE(field.Elevations.TryResize(content_terrain::GetTerrainSampleCount(field.Grid)) == true);
    for (uint32 row = 0; row < field.Grid.Rows; ++row)
    {
        for (uint32 column = 0; column < field.Grid.Columns; ++column)
        {
            field.Elevations[(static_cast<usize>(row) * field.Grid.Columns) + column] =
                static_cast<float32>(content_terrain::ComputeTerrainElevation(RESIDENT_SHAPE,
                                                                              key,
                                                                              column * workload.SampleSpacingMetres,
                                                                              row * workload.SampleSpacingMetres));
        }
    }
    field.Layout =
    {
        .Revision = TERRAIN_REVISION,
        .RecipeVersion = content_terrain::TERRAIN_NOISE_LAYOUT_VERSION,
        .FirstPage = {0, 0},
        .PagesX = pagesX,
        .PagesZ = pagesZ,
        .CellsPerPage = workload.CellsPerPage,
        .SpacingMetres = static_cast<float32>(workload.SampleSpacingMetres),
        .Codec =
        {
            .Encoding = content_terrain::TerrainHeightEncoding::Unsigned16,
            .OriginMetres = 0,
            .QuantumMetres = HEIGHT_QUANTUM_METRES,
        },
    };
    REQUIRE(content_terrain::TryComputeTerrainFieldDigest(field.Grid,
                                                          field.Elevations.AsView(),
                                                          field.Layout.SourceDigest) ==
            content_terrain::TerrainCookStatus::Success);
    outField = Move(field);
}

/// Cook the pinned foliage layer over the field and encode one LUFOL page set; returns the placement count.
usize CookFoliage(const budget::WorldWorkload& workload, const ResidentField& field, Array<uint8>& outBytes)
{
    Array<content_terrain::TerrainTile> tiles;
    REQUIRE(tiles.TryResize(static_cast<usize>(field.Layout.PagesX) * field.Layout.PagesZ) == true);
    for (uint32 tileRow = 0; tileRow < field.Layout.PagesZ; ++tileRow)
    {
        for (uint32 tileColumn = 0; tileColumn < field.Layout.PagesX; ++tileColumn)
        {
            const content_terrain::TerrainTileDescription description
            {
                .Revision = TERRAIN_REVISION,
                .Address = {tileColumn, tileRow},
                .CellsPerSide = field.Layout.CellsPerPage,
                .SpacingMetres = field.Layout.SpacingMetres,
                .Codec = field.Layout.Codec,
            };
            REQUIRE(content_terrain::TryCookTerrainTile(
                        description,
                        field.Grid,
                        field.Elevations.AsView(),
                        tileColumn * field.Layout.CellsPerPage,
                        tileRow * field.Layout.CellsPerPage,
                        tiles[(static_cast<usize>(tileRow) * field.Layout.PagesX) + tileColumn]) ==
                    content_terrain::TerrainTileStatus::Success);
        }
    }
    const float64 latticePerMetre =
        static_cast<float64>(ludus::content::foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE) /
        workload.SampleSpacingMetres;
    const foliage::FoliagePaletteEntry palette[] = {{ .Species = 0, .Weight = 1 }};
    foliage::FoliageCookLayer layer;
    layer.Id = FOLIAGE_LAYER_ID;
    layer.SlotsPerCell = FOLIAGE_SLOTS_PER_CELL;
    layer.CellSize = static_cast<uint32>(FOLIAGE_CELL_METRES * latticePerMetre);
    layer.Seed = FOLIAGE_LAYER_SEED;
    layer.Density = static_cast<uint32>(workload.FoliagePlacementsPerSquareMetre *
                                        static_cast<float64>(foliage::FOLIAGE_DENSITY_UNITS_PER_PLACEMENT));
    layer.Palette = palette;
    const foliage::FoliageCookLayer layers[] = {layer};
    foliage::FoliageCookSpecies species;
    species.Key = FOLIAGE_SPECIES_KEY;
    const foliage::FoliageCookSpecies speciesTable[] = {species};
    foliage::FoliageCookInput input;
    input.Domain =
    {
        .Id = FOLIAGE_DOMAIN_ID,
        .OriginX = 0,
        .OriginZ = 0,
        .PageSize = static_cast<uint32>(workload.FoliagePageMetres * latticePerMetre),
    };
    input.Terrain.Grid =
    {
        .Tiles = tiles.AsView(),
        .MinimumTile = {},
        .TileColumns = field.Layout.PagesX,
        .TileRows = field.Layout.PagesZ,
    };
    input.Layers = layers;
    input.Species = speciesTable;
    foliage::FoliageCookDiagnostic diagnostic;
    REQUIRE(foliage::ValidateFoliageCookInput(input, diagnostic) == foliage::FoliageCookStatus::Ok);
    Array<foliage::FoliagePageAddress> addresses;
    REQUIRE(foliage::TryGetFoliageTerrainPages(input, addresses, diagnostic) == foliage::FoliageCookStatus::Ok);
    foliage::FoliageCookedPages pages;
    REQUIRE(foliage::TryCookFoliagePages(input, addresses.AsView(), pages, diagnostic) ==
            foliage::FoliageCookStatus::Ok);
    REQUIRE(foliage::TryWriteFoliageCookedPageSet(input, pages, outBytes, diagnostic) ==
            foliage::FoliageCookStatus::Ok);
    return pages.GetPlacements().GetSize();
}

/// Read one cache file whole through FoundationFilesystem; adds its bytes to inoutReadBytes.
void ReadCacheFile(const CacheFiles& cache, std::string_view name, Array<uint8>& outBytes, uint64& inoutReadBytes)
{
    filesystem::Directory directory;
    filesystem::File file;
    REQUIRE(directory.Open({cache.Directory.GetData(), cache.Directory.GetSize()}).Succeeded() == true);
    REQUIRE(directory.OpenRead(name, file).Succeeded() == true);
    REQUIRE(outBytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult result = file.ReadAt(0, MakeSpan(outBytes));
    REQUIRE(result.Outcome.Succeeded() == true);
    REQUIRE(result.BytesRead == outBytes.GetSize());
    inoutReadBytes += result.BytesRead;
}

void PrintValue(std::string_view run, budget::WorldMetric metric, const budget::WorldMetricResult& result)
{
    const std::string_view name = budget::GetWorldMetricName(metric);
    const std::string_view evidence = budget::GetWorldEvidenceName(result.Value.Evidence);
    const char* verdict = result.Verdict == budget::WorldVerdict::Within ? "within"
                          : result.Verdict == budget::WorldVerdict::Over ? "over"
                                                                         : "unverified";
    std::printf("WBMETRIC,%.*s,%.*s,%.9g,%.*s,%.9g,%s\n",
                static_cast<int>(run.size()),
                run.data(),
                static_cast<int>(name.size()),
                name.data(),
                result.Value.Value,
                static_cast<int>(evidence.size()),
                evidence.data(),
                result.Limit,
                verdict);
}

void PrintReport(std::string_view run, const budget::WorldBudgetReport& report)
{
    for (usize index = 0; index < budget::WORLD_METRIC_COUNT; ++index)
    {
        PrintValue(run, static_cast<budget::WorldMetric>(index), report.Metrics[index]);
    }
    const std::string_view limiting = budget::GetWorldMetricName(report.LimitingMetric);
    std::printf("WBSUMMARY,%.*s,%zu,%zu,%.*s\n",
                static_cast<int>(run.size()),
                run.data(),
                report.OverCount,
                report.UnverifiedCount,
                report.OverCount == 0 ? 0 : static_cast<int>(limiting.size()),
                limiting.data());
}

void PrintReduction(const budget::WorldBudgetReduction& reduction)
{
    const char* kind = "coarser_sample_spacing";
    switch (reduction.Kind)
    {
        case budget::WorldReductionKind::CoarserSampleSpacing:
            break;
        case budget::WorldReductionKind::LowerFoliageDensity:
            kind = "lower_foliage_density";
            break;
        case budget::WorldReductionKind::SmallerResidentRadius:
            kind = "smaller_resident_radius";
            break;
        case budget::WorldReductionKind::SmallerExtent:
            kind = "smaller_extent";
            break;
    }
    const std::string_view limiting = budget::GetWorldMetricName(reduction.LimitingMetric);
    std::printf("WBREDUCTION,%s,%.*s,%.9g,%.9g,%u\n",
                kind,
                static_cast<int>(limiting.size()),
                limiting.data(),
                reduction.CurrentValue,
                reduction.ProposedValue,
                reduction.Steps);
}

/// Owns the device and every resource the run creates; releases them in order, also after a failed assertion.
struct BaselineDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    TerrainStaticRenderer Renderer;
    rhi::TextureHandle GroundTexture;
    rhi::TextureViewHandle GroundView;
    rhi::TextureHandle Attachment;
    bool IsReady = false;

    explicit BaselineDevice(uint64 resourceBytes)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.EnableGpuTiming = true;
        // Runtime admission at the device: the World's GPU budget caps every logical resource of the run.
        description.Storage.ResourceBytes = resourceBytes;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = 1920, .Height = 1080 }, description, Device, Surface, &failure);
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            return;
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
        IsReady = true;
    }
    ~BaselineDevice()
    {
        if (IsReady == true)
        {
            Renderer.Destroy(Device);
            (void)rhi::Destroy(Device, Attachment);
            (void)rhi::Destroy(Device, GroundView);
            (void)rhi::Destroy(Device, GroundTexture);
        }
        rhi::Shutdown();
    }
    BaselineDevice(const BaselineDevice&) = delete;
    BaselineDevice& operator=(const BaselineDevice&) = delete;
};

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle, rhi::RasterStatus status)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), DEVICE_DEADLINE) == timing::TimeStatus::Ok);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

/// The ground texture and the frame's color and depth target.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the row's frame size.
void PrepareTarget(BaselineDevice& inoutDevice, uint32 width, uint32 height)
{
    WaitReady(inoutDevice.Device,
              inoutDevice.GroundTexture,
              rhi::CreateTexture(inoutDevice.Device,
                                 {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                 {{GROUND_COLOR.GetData(), GROUND_COLOR.GetSize()}, GROUND_COLOR.GetSize()},
                                 inoutDevice.GroundTexture));
    REQUIRE(rhi::CreateTextureView(inoutDevice.Device, inoutDevice.GroundTexture, inoutDevice.GroundView) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateTexture(inoutDevice.Device,
                               {width, height, rhi::RasterFormat::Rgba8Unorm, true},
                               {},
                               inoutDevice.Attachment) == rhi::RasterStatus::Ready);
}

TerrainStaticRendererDescription GetRendererDescription()
{
    return
    {
        .VertexShader = ludus::shaders::renderer_terrain_static::Vertex(),
        .FragmentShader = ludus::shaders::renderer_terrain_static::Fragment(),
        .Target = rhi::RasterTarget::Rgba8Unorm,
        .DepthCompare = rhi::RasterDepthCompare::Greater,
    };
}

/// Camera pose along the pinned route at a distance travelled; the eye follows the recipe's ground height.
struct RoutePose final
{
    float64 X = 0;
    float64 DirectionX = 1;
};

float64 GetRouteLength()
{
    float64 length = 0;
    for (usize index = 1; index < ROUTE_X_METRES.GetSize(); ++index)
    {
        length += math::Abs(ROUTE_X_METRES[index] - ROUTE_X_METRES[index - 1]);
    }
    return length;
}

RoutePose GetRoutePose(float64 distance)
{
    for (usize index = 1; index < ROUTE_X_METRES.GetSize(); ++index)
    {
        const float64 start = ROUTE_X_METRES[index - 1];
        const float64 span = ROUTE_X_METRES[index] - start;
        const float64 direction = span < 0 ? -1.0 : 1.0;
        if (distance <= math::Abs(span) || index + 1 == ROUTE_X_METRES.GetSize())
        {
            return { .X = start + (direction * math::Min(distance, math::Abs(span))), .DirectionX = direction };
        }
        distance -= math::Abs(span);
    }
    return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): route distance and the row's frame size.
TerrainView MakeView(const math::RandomKey& key, float64 distance, uint32 width, uint32 height)
{
    const RoutePose pose = GetRoutePose(distance);
    const float64 ground = content_terrain::ComputeTerrainElevation(RESIDENT_SHAPE, key, pose.X, ROUTE_Z_METRES);
    const math::Vector3 eye{static_cast<float32>(pose.X),
                            static_cast<float32>(ground + EYE_HEIGHT_METRES),
                            static_cast<float32>(ROUTE_Z_METRES)};
    const math::Vector3 target{static_cast<float32>(pose.X + (pose.DirectionX * LOOK_AHEAD_METRES)),
                               static_cast<float32>(ground + EYE_HEIGHT_METRES - LOOK_DROP_METRES),
                               static_cast<float32>(ROUTE_Z_METRES)};
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt(eye, target, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(VERTICAL_FOV_RADIANS,
                                         static_cast<float32>(width) / static_cast<float32>(height),
                                         NEAR_METRES,
                                         FAR_METRES,
                                         projection) == math::MathStatus::Success);
    math::Vector3 sun;
    REQUIRE(math::TryNormalize(SUN_TOWARD_WORLD, sun) == math::MathStatus::Success);
    TerrainView terrainView;
    terrainView.AnchorToClip = projection * view;
    terrainView.SunDirectionWorld = sun;
    terrainView.SunColor = {1, 1, 1};
    terrainView.AmbientColor = AMBIENT_COLOR;
    terrainView.Lod.HeightPixels = height;
    terrainView.Lod.RefinePixels = LOD_REFINE_PIXELS;
    return terrainView;
}

/// Terrain CPU seconds of one frame, without the frame slot wait or submission.
struct TerrainFrameSeconds final
{
    /// TrySetView and Poll: per-view detail selection and publication.
    float64 Selection = 0;
    /// Record: draw recording.
    float64 Record = 0;
    /// Both, in the thread's own CPU time.
    float64 Thread = 0;
};

/// What records the published cut.
enum class Recording : uint8
{
    /// TerrainStaticRenderer::Record.
    Renderer,
    /// One direct draw per patch, the submission that grouped draws replaced.
    Patches,
};

/// One frame of one renderer: view, publication, recording and submission.
TerrainFrameSeconds RecordFrame(BaselineDevice& inoutDevice,
                                TerrainStaticRenderer& inoutRenderer,
                                const TerrainView& view,
                                uint32 width,
                                uint32 height,
                                Recording recording = Recording::Renderer)
{
    const float64 selectionThreadStart = GetThreadSeconds();
    const timing::Timestamp start = timing::Now();
    REQUIRE(inoutRenderer.TrySetView(inoutDevice.Device, view) == TerrainRenderStatus::Success);
    const TerrainRenderStatus polled = inoutRenderer.Poll(inoutDevice.Device);
    REQUIRE((polled == TerrainRenderStatus::Success || polled == TerrainRenderStatus::NotReady) == true);
    const float64 selectionSeconds = GetSeconds(start, timing::Now());
    float64 threadSeconds = GetThreadSeconds() - selectionThreadStart;
    REQUIRE(rhi::SetFrameTarget(inoutDevice.Device, inoutDevice.Surface, {width, height, 0, 0, 0, 1}) ==
            rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(inoutDevice.Device, inoutDevice.Surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = inoutDevice.Attachment;
    pass.ColorLoad = rhi::RasterLoad::Clear;
    pass.ClearDepth = 0;
    REQUIRE(rhi::BeginRasterPass(inoutDevice.Device, pass) == rhi::RasterStatus::Ready);
    const float64 recordThreadStart = GetThreadSeconds();
    const timing::Timestamp recordStart = timing::Now();
    const TerrainRenderStatus recorded =
        recording == Recording::Patches ? testing::TerrainCutReplay::RecordPatches(inoutDevice.Device, inoutRenderer)
                                        : inoutRenderer.Record(inoutDevice.Device);
    const float64 recordSeconds = GetSeconds(recordStart, timing::Now());
    threadSeconds += GetThreadSeconds() - recordThreadStart;
    REQUIRE(recorded == TerrainRenderStatus::Success);
    REQUIRE(rhi::EndFrame(inoutDevice.Device) == rhi::DeviceStatus::Ready);
    return { .Selection = selectionSeconds, .Record = recordSeconds, .Thread = threadSeconds };
}

void PollUntilPublished(BaselineDevice& inoutDevice, TerrainStaticRenderer& inoutRenderer)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), DEVICE_DEADLINE) == timing::TimeStatus::Ok);
    TerrainRenderStatus status = inoutRenderer.Poll(inoutDevice.Device);
    while (status == TerrainRenderStatus::NotReady && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = inoutRenderer.Poll(inoutDevice.Device);
    }
    REQUIRE(status == TerrainRenderStatus::Success);
}

/// Run the resident workload once. A cold run generates, cooks and writes the cache first.
void RunResidentBaseline(const budget::WorldWorkload& workload, bool isCold)
{
    const std::string_view run = isCold == true ? "cold" : "warm";
    const budget::WorldBudget& row = budget::GetNativeDesktopWorldBudget(budget::WorldScale::Resident);
    budget::WorldValues measured{};
    const auto record = [&measured](budget::WorldMetric metric, float64 value) {
        measured[static_cast<usize>(metric)] = { .Value = value, .Evidence = budget::WorldEvidence::Measured };
    };

    // Preview and cook admission: the same estimate the editor shows, before any work.
    budget::WorldValues estimate{};
    budget::WorldBudgetReport estimateReport;
    REQUIRE(budget::CheckWorldBudget(workload, row, estimate, estimateReport) == budget::WorldBudgetStatus::Success);
    PrintReport("estimate", estimateReport);
    if (estimateReport.OverCount != 0)
    {
        budget::WorldBudgetReduction reduction;
        REQUIRE(budget::TryFindWorldBudgetReduction(workload, row, reduction) == budget::WorldBudgetStatus::Success);
        PrintReduction(reduction);
        std::printf("WBADMISSION,rejected\n");
        return;
    }
    std::printf("WBADMISSION,admitted\n");
    CacheFiles cache;
    if (TryGetCache(cache) == false)
    {
        SKIP("set LUDUS_WORLD_BUDGET_CACHE to the baseline cache directory");
    }

    const timing::Timestamp opened = timing::Now();
    usize placements = 0;
    float64 terrainCookSeconds = 0;
    float64 foliageCookSeconds = 0;
    if (isCold == true)
    {
        ResidentField field;
        GenerateField(workload, field);
        content_terrain::TerrainCookedRevision revision;
        REQUIRE(
            content_terrain::TryCookTerrainRevision(field.Layout, field.Grid, field.Elevations.AsView(), revision) ==
            content_terrain::TerrainCookStatus::Success);
        const timing::Timestamp terrainCooked = timing::Now();
        Array<uint8> foliageBytes;
        placements = CookFoliage(workload, field, foliageBytes);
        const timing::Timestamp foliageCooked = timing::Now();
        REQUIRE(ludus::test_support::CreateDirectories({cache.Directory.GetData(), cache.Directory.GetSize()}) == true);
        REQUIRE(ludus::test_support::WriteFile({cache.Manifest.GetData(), cache.Manifest.GetSize()},
                                               MakeSpan(revision.GetManifestBytes())) == true);
        REQUIRE(ludus::test_support::WriteFile({cache.Pages.GetData(), cache.Pages.GetSize()},
                                               MakeSpan(revision.GetPagePackBytes())) == true);
        REQUIRE(ludus::test_support::WriteFile({cache.Foliage.GetData(), cache.Foliage.GetSize()},
                                               MakeSpan(foliageBytes.AsView())) == true);
        const timing::Timestamp written = timing::Now();
        terrainCookSeconds = GetSeconds(opened, terrainCooked);
        foliageCookSeconds = GetSeconds(terrainCooked, foliageCooked);
        record(budget::WorldMetric::Generation, GetSeconds(opened, written));
    }

    // Read the cooked products: everything before first control.
    const timing::Timestamp readStart = timing::Now();
    uint64 readBytes = 0;
    Array<uint8> manifestBytes;
    Array<uint8> pageBytes;
    Array<uint8> foliageBytes;
    ReadCacheFile(cache, MANIFEST_FILE, manifestBytes, readBytes);
    ReadCacheFile(cache, PAGES_FILE, pageBytes, readBytes);
    ReadCacheFile(cache, FOLIAGE_FILE, foliageBytes, readBytes);
    content_terrain::TerrainManifest manifest;
    REQUIRE(content_terrain::TryReadTerrainManifest(manifestBytes.AsView(), manifest) ==
            content_terrain::TerrainCookStatus::Success);
    const timing::Timestamp readEnd = timing::Now();
    record(budget::WorldMetric::ReadBytesBeforeControl, static_cast<float64>(readBytes));

    // Runtime admission at the device and at the renderer: a resident replacement holds two revisions, so the
    // candidate may use half of the GPU budget.
    const float64 gpuLimit = row.Limits[static_cast<usize>(budget::WorldMetric::PeakGpuBytes)];
    BaselineDevice device(static_cast<uint64>(gpuLimit));
    if (device.IsReady == false)
    {
        SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");
    }
    rhi::MeasurementAdapter adapter;
    if (rhi::GetMeasurementAdapter(device.Device, adapter) == rhi::RasterStatus::Ready)
    {
        std::printf("WBADAPTER,%s\n", adapter.Name);
    }
    const uint32 width = row.Width;
    const uint32 height = row.Height;
    PrepareTarget(device, width, height);
    REQUIRE(device.Renderer.TryCreate(device.Device, GetRendererDescription()) == TerrainRenderStatus::Success);
    const timing::Timestamp started = timing::Now();

    const TerrainMaterialTexture material
    {
        .MaterialId = 1,
        .Albedo = device.GroundView,
        .RepeatMetres = 1,
    };
    TerrainRevisionInput input;
    input.ManifestBytes = manifestBytes.AsView();
    input.PagePackBytes = pageBytes.AsView();
    input.Mesh.CellsPerPatch = workload.CellsPerPatch;
    input.Materials = {&material, 1};
    input.ShouldSelectDetail = true;
    input.MaximumGpuBytes = static_cast<usize>(gpuLimit / 2);
    REQUIRE(device.Renderer.TryLoadRevision(device.Device, input) == TerrainRenderStatus::Success);
    math::RandomKey key;
    REQUIRE(math::TryMakeRandomKey(RESIDENT_SEED, TERRAIN_RANDOM_DOMAIN, key) == math::MathStatus::Success);
    REQUIRE(device.Renderer.TrySetView(device.Device, MakeView(key, 0, width, height)) == TerrainRenderStatus::Success);
    PollUntilPublished(device, device.Renderer);
    const timing::Timestamp loaded = timing::Now();

    // Ground under the spawn point: decode its page as the physical query would.
    const RoutePose spawn = GetRoutePose(0);
    const float64 pageMetres = static_cast<float64>(workload.CellsPerPage) * workload.SampleSpacingMetres;
    const usize spawnPage = (static_cast<usize>(ROUTE_Z_METRES / pageMetres) * manifest.GetLayout().PagesX) +
                            static_cast<usize>(spawn.X / pageMetres);
    const content_terrain::TerrainPageRecord& spawnRecord = manifest.GetPageRecords()[spawnPage];
    content_terrain::TerrainPage page;
    REQUIRE(content_terrain::TryReadTerrainPage(manifest,
                                                spawnPage,
                                                {pageBytes.GetData() + spawnRecord.ByteOffset, spawnRecord.ByteSize},
                                                page) == content_terrain::TerrainCookStatus::Success);
    float64 groundMetres = 0;
    REQUIRE(content_terrain::TryGetTerrainPageHeight(page, 0, 0, groundMetres) ==
            content_terrain::TerrainCookStatus::Success);
    (void)RecordFrame(device, device.Renderer, MakeView(key, 0, width, height), width, height);
    const timing::Timestamp controllable = timing::Now();
    record(isCold == true ? budget::WorldMetric::ColdTimeToFirstControl : budget::WorldMetric::WarmTimeToFirstControl,
           GetSeconds(opened, controllable));

    // The pinned route at the workload's speed, one fixed step per frame.
    const float64 step = workload.TravelSpeedMetresPerSecond / row.FrameRateHertz;
    const float64 routeLength = GetRouteLength();
    const usize frames = static_cast<usize>(math::Ceil(routeLength / step)) + 1;
    Array<float64> cpuFrames;
    Array<float64> gpuFrames;
    Array<float64> terrainFrames;
    Array<float64> selectionFrames;
    Array<float64> recordFrames;
    Array<float64> threadFrames;
    REQUIRE(cpuFrames.TryEnsureCapacity(frames) == true);
    REQUIRE(gpuFrames.TryEnsureCapacity(frames) == true);
    REQUIRE(terrainFrames.TryEnsureCapacity(frames) == true);
    REQUIRE(selectionFrames.TryEnsureCapacity(frames) == true);
    REQUIRE(recordFrames.TryEnsureCapacity(frames) == true);
    REQUIRE(threadFrames.TryEnsureCapacity(frames) == true);
    const float64 framePeriod = 1 / row.FrameRateHertz;
    const float64 stallSeconds = budget::STALL_FRAME_PERIODS * framePeriod;
    float64 worst = 0;
    usize stalls = 0;
    // The probe keeps one sample per device: read the frame it last completed before arming the next, so GPU times
    // are a sample of the route's frames rather than every frame.
    bool isProbeArmed = false;
    const auto collectGpu = [&device, &gpuFrames, &worst, &stalls, &isProbeArmed, stallSeconds]() {
        rhi::GpuTiming gpu;
        if (isProbeArmed == true && rhi::GetGpuTiming(device.Device, gpu) == rhi::RasterStatus::Ready &&
            gpu.State == rhi::GpuTimingState::Available)
        {
            const float64 gpuSeconds = gpu.DurationNanoseconds / NANOSECONDS;
            REQUIRE(gpuFrames.TryAdd(gpuSeconds) == true);
            worst = math::Max(worst, gpuSeconds);
            stalls += gpuSeconds > stallSeconds ? 1 : 0;
            isProbeArmed = false;
        }
    };
    for (usize frame = 0; frame < frames; ++frame)
    {
        const timing::Timestamp frameStart = timing::Now();
        collectGpu();
        if (isProbeArmed == false)
        {
            isProbeArmed = rhi::ArmGpuTiming(device.Device) == rhi::RasterStatus::Ready;
        }
        const TerrainFrameSeconds terrainSeconds =
            RecordFrame(device,
                        device.Renderer,
                        MakeView(key, math::Min(routeLength, static_cast<float64>(frame) * step), width, height),
                        width,
                        height);
        const float64 cpuSeconds = GetSeconds(frameStart, timing::Now());
        REQUIRE(terrainFrames.TryAdd(terrainSeconds.Selection + terrainSeconds.Record) == true);
        REQUIRE(selectionFrames.TryAdd(terrainSeconds.Selection) == true);
        REQUIRE(recordFrames.TryAdd(terrainSeconds.Record) == true);
        REQUIRE(threadFrames.TryAdd(terrainSeconds.Thread) == true);
        REQUIRE(cpuFrames.TryAdd(cpuSeconds) == true);
        worst = math::Max(worst, cpuSeconds);
        stalls += cpuSeconds > stallSeconds ? 1 : 0;
    }
    timing::Deadline gpuDeadline;
    REQUIRE(gpuDeadline.Arm(timing::Now(), DEVICE_DEADLINE) == timing::TimeStatus::Ok);
    rhi::GpuTiming last;
    while (rhi::GetGpuTiming(device.Device, last) == rhi::RasterStatus::Ready &&
           (last.State == rhi::GpuTimingState::Armed || last.State == rhi::GpuTimingState::Pending) &&
           gpuDeadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
    }
    collectGpu();

    // Replace the revision whole, as a recook or reload does, so the peak includes the candidate.
    REQUIRE(device.Renderer.TryLoadRevision(device.Device, input) == TerrainRenderStatus::Success);
    PollUntilPublished(device, device.Renderer);
    (void)RecordFrame(device, device.Renderer, MakeView(key, routeLength, width, height), width, height);
    rhi::StorageUsage usage;
    REQUIRE(rhi::GetStorageUsage(device.Device, usage) == rhi::RasterStatus::Ready);
    // Staging: the upload ring's native backing, outside the logical resource bytes.
    rhi::UploadRingUsage ring;
    REQUIRE(rhi::GetUploadRingUsage(device.Device, ring) == rhi::RasterStatus::Ready);
    CHECK(static_cast<float64>(ring.CapacityBytes) == row.Calibration.StagingBytes);
    const uint64 stagingBytes =
        ring.BackingScope == rhi::UploadRingBackingScope::Unavailable ? ring.CapacityBytes : ring.BackingBytes;
    const TerrainRenderStatistics statistics = device.Renderer.GetStatistics();

    record(budget::WorldMetric::PeakGpuBytes, static_cast<float64>(usage.PeakResourceBytes + stagingBytes));
    record(budget::WorldMetric::PeakCpuBytes,
           static_cast<float64>(GetAllocationStatistics(GetContainerAllocationDomain()).PeakRequestedBytes));
    record(budget::WorldMetric::ReadBytesPerMetre, 0);
    record(budget::WorldMetric::FrameCpuP99, GetPercentile(cpuFrames, P99));
    record(budget::WorldMetric::FrameGpuP99, GetPercentile(gpuFrames, P99));
    record(budget::WorldMetric::WorstFrame, worst);
    record(budget::WorldMetric::StallFrames, static_cast<float64>(stalls));
    record(budget::WorldMetric::TerrainCpuP99, GetPercentile(terrainFrames, P99));
    // Terrain is the only GPU work of the frame.
    record(budget::WorldMetric::TerrainGpuP99, measured[static_cast<usize>(budget::WorldMetric::FrameGpuP99)].Value);

    budget::WorldBudgetReport report;
    REQUIRE(budget::EvaluateWorldBudget(measured, row, report) == budget::WorldBudgetStatus::Success);
    PrintReport(run, report);
    // Medians and the terrain split tell host contention apart from the renderer's own cost.
    const float64 cpuMedian = GetPercentile(cpuFrames, P50);
    const float64 terrainMedian = GetPercentile(terrainFrames, P50);
    const float64 selectionP99 = GetPercentile(selectionFrames, P99);
    const float64 selectionMedian = GetPercentile(selectionFrames, P50);
    const float64 recordP99 = GetPercentile(recordFrames, P99);
    const float64 recordMedian = GetPercentile(recordFrames, P50);
    const float64 threadP99 = GetPercentile(threadFrames, P99);
    const float64 threadMedian = GetPercentile(threadFrames, P50);
    std::printf(
        "WBRUN,%.*s,frames=%zu,gpu_samples=%zu,route_metres=%.9g,vertex_bytes=%zu,index_bytes=%zu,"
        "triangles=%zu,draws=%zu,draw_bytes=%zu,pages=%zu,placements=%zu,process_peak_resource_bytes=%llu,frame_cpu_"
        "p50=%.9g,"
        "terrain_cpu_p50=%.9g,terrain_selection_p50=%.9g,terrain_selection_p99=%.9g,"
        "terrain_record_p50=%.9g,terrain_record_p99=%.9g,terrain_thread_p50=%.9g,terrain_thread_p99=%.9g,staging_"
        "backing_bytes=%llu,staging_peak_occupied_bytes=%zu\n",
        static_cast<int>(run.size()),
        run.data(),
        frames,
        gpuFrames.GetSize(),
        routeLength,
        statistics.VertexBytes,
        statistics.IndexBytes,
        statistics.Lod.Triangles,
        statistics.Draws,
        statistics.DrawBytes,
        statistics.Pages,
        placements,
        static_cast<unsigned long long>(usage.PeakResourceBytes),
        cpuMedian,
        terrainMedian,
        selectionMedian,
        selectionP99,
        recordMedian,
        recordP99,
        threadMedian,
        threadP99,
        static_cast<unsigned long long>(stagingBytes),
        ring.PeakOccupiedBytes);
    const float64 samples = (static_cast<float64>(manifest.GetLayout().PagesX * workload.CellsPerPage) + 1) *
                            (static_cast<float64>(manifest.GetLayout().PagesZ * workload.CellsPerPage) + 1);
    std::printf("WBCALIBRATION,%.*s,cook_samples_per_second=%.9g,foliage_placements_per_second=%.9g,"
                "read_bytes_per_second=%.9g,prepare_bytes_per_second=%.9g,startup_seconds=%.9g\n",
                static_cast<int>(run.size()),
                run.data(),
                terrainCookSeconds > 0 ? samples / terrainCookSeconds : 0,
                foliageCookSeconds > 0 ? static_cast<float64>(placements) / foliageCookSeconds : 0,
                static_cast<float64>(readBytes) / GetSeconds(readStart, readEnd),
                static_cast<float64>(statistics.VertexBytes) / GetSeconds(started, loaded),
                GetSeconds(readEnd, started));
    std::fflush(stdout);
    CHECK(groundMetres >= RESIDENT_SHAPE.MinimumElevationMetres);
}

/// Terrain CPU cost of one submission path along the route.
struct SubmissionCost final
{
    const char* Name = "";
    Array<float64> Total;
    Array<float64> Selection;
    Array<float64> Record;
    Array<float64> Thread;
    usize MaximumPatches = 0;
    usize MaximumDraws = 0;
    usize MaximumDrawBytes = 0;
};

/// Draw the cached resident route once per submission path, alternating the paths at every pose, so that other load on
/// the host reaches all of them alike.
void RunSubmissionComparison(const budget::WorldWorkload& workload)
{
    CacheFiles cache;
    if (TryGetCache(cache) == false)
    {
        SKIP("set LUDUS_WORLD_BUDGET_CACHE to the cache of a cold baseline run");
    }
    uint64 readBytes = 0;
    Array<uint8> manifestBytes;
    Array<uint8> pageBytes;
    ReadCacheFile(cache, MANIFEST_FILE, manifestBytes, readBytes);
    ReadCacheFile(cache, PAGES_FILE, pageBytes, readBytes);
    const budget::WorldBudget& row = budget::GetNativeDesktopWorldBudget(budget::WorldScale::Resident);
    const float64 gpuLimit = row.Limits[static_cast<usize>(budget::WorldMetric::PeakGpuBytes)];
    // The fallback renderer releases its resources before the device does.
    struct FallbackRenderer final
    {
        BaselineDevice& Owner;
        TerrainStaticRenderer Renderer;
        ~FallbackRenderer()
        {
            Renderer.Destroy(Owner.Device);
        }
    };
    BaselineDevice device(static_cast<uint64>(gpuLimit));
    if (device.IsReady == false)
    {
        SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");
    }
    FallbackRenderer fallback{ .Owner = device, .Renderer = {} };
    PrepareTarget(device, row.Width, row.Height);
    const TerrainMaterialTexture material{ .MaterialId = 1, .Albedo = device.GroundView, .RepeatMetres = 1 };
    TerrainRevisionInput input;
    input.ManifestBytes = manifestBytes.AsView();
    input.PagePackBytes = pageBytes.AsView();
    input.Mesh.CellsPerPatch = workload.CellsPerPatch;
    input.Materials = {&material, 1};
    input.ShouldSelectDetail = true;
    math::RandomKey key;
    REQUIRE(math::TryMakeRandomKey(RESIDENT_SEED, TERRAIN_RANDOM_DOMAIN, key) == math::MathStatus::Success);
    const auto load = [&](TerrainStaticRenderer& inoutRenderer) {
        REQUIRE(inoutRenderer.TryLoadRevision(device.Device, input) == TerrainRenderStatus::Success);
        REQUIRE(inoutRenderer.TrySetView(device.Device, MakeView(key, 0, row.Width, row.Height)) ==
                TerrainRenderStatus::Success);
        PollUntilPublished(device, inoutRenderer);
    };
    REQUIRE(device.Renderer.TryCreate(device.Device, GetRendererDescription()) == TerrainRenderStatus::Success);
    REQUIRE(fallback.Renderer.TryCreate(device.Device, GetRendererDescription()) == TerrainRenderStatus::Success);
    testing::TerrainCutReplay::DisableCommands(fallback.Renderer);
    load(device.Renderer);
    load(fallback.Renderer);

    constexpr usize PATHS = 3;
    StaticArray<SubmissionCost, PATHS> costs;
    costs[0].Name = "renderer";
    costs[1].Name = "fallback";
    costs[2].Name = "patches";
    const float64 routeLength = GetRouteLength();
    const float64 step = COMPARISON_FRAME_STRIDE * workload.TravelSpeedMetresPerSecond / row.FrameRateHertz;
    const usize poses = static_cast<usize>(math::Ceil(routeLength / step)) + 1;
    for (usize pose = 0; pose < poses; ++pose)
    {
        const TerrainView view =
            MakeView(key, math::Min(routeLength, static_cast<float64>(pose) * step), row.Width, row.Height);
        for (usize turn = 0; turn < PATHS; ++turn)
        {
            const usize path = (pose + turn) % PATHS;
            TerrainStaticRenderer& renderer = path == 1 ? fallback.Renderer : device.Renderer;
            const TerrainFrameSeconds seconds = RecordFrame(device,
                                                            renderer,
                                                            view,
                                                            row.Width,
                                                            row.Height,
                                                            path == 2 ? Recording::Patches : Recording::Renderer);
            SubmissionCost& cost = costs[path];
            REQUIRE(cost.Total.TryAdd(seconds.Selection + seconds.Record) == true);
            REQUIRE(cost.Selection.TryAdd(seconds.Selection) == true);
            REQUIRE(cost.Record.TryAdd(seconds.Record) == true);
            REQUIRE(cost.Thread.TryAdd(seconds.Thread) == true);
            const TerrainRenderStatistics statistics = renderer.GetStatistics();
            cost.MaximumPatches = math::Max(cost.MaximumPatches, statistics.Patches);
            cost.MaximumDraws = math::Max(cost.MaximumDraws, path == 2 ? statistics.Patches : statistics.Draws);
            cost.MaximumDrawBytes = math::Max(cost.MaximumDrawBytes, path == 2 ? 0 : statistics.DrawBytes);
        }
    }
    for (SubmissionCost& cost : costs)
    {
        const float64 totalP99 = GetPercentile(cost.Total, P99);
        const float64 selectionP99 = GetPercentile(cost.Selection, P99);
        const float64 recordP99 = GetPercentile(cost.Record, P99);
        const float64 threadP99 = GetPercentile(cost.Thread, P99);
        std::printf("WBSUBMISSION,%s,frames=%zu,maximum_patches=%zu,maximum_draws=%zu,maximum_draw_bytes=%zu,"
                    "terrain_cpu_p50=%.9g,terrain_cpu_p99=%.9g,terrain_selection_p50=%.9g,terrain_selection_p99=%.9g,"
                    "terrain_record_p50=%.9g,terrain_record_p99=%.9g,"
                    "terrain_thread_p50=%.9g,terrain_thread_p99=%.9g\n",
                    cost.Name,
                    cost.Total.GetSize(),
                    cost.MaximumPatches,
                    cost.MaximumDraws,
                    cost.MaximumDrawBytes,
                    GetPercentile(cost.Total, P50),
                    totalP99,
                    GetPercentile(cost.Selection, P50),
                    selectionP99,
                    GetPercentile(cost.Record, P50),
                    recordP99,
                    GetPercentile(cost.Thread, P50),
                    threadP99);
    }
    std::fflush(stdout);
    CHECK(costs[0].MaximumDraws < costs[2].MaximumDraws);
    CHECK(costs[1].MaximumDraws < costs[2].MaximumDraws);
}
} // namespace

TEST_CASE("Resident terrain submission cost of grouped, fallback and per-patch draws", "[.world-budget-submission]")
{
    RunSubmissionComparison(budget::GetReferenceWorldWorkload(budget::WorldScale::Resident));
}

TEST_CASE("Resident World baseline from an empty cache", "[.world-budget-cold]")
{
    RunResidentBaseline(budget::GetReferenceWorldWorkload(budget::WorldScale::Resident), true);
}

TEST_CASE("Resident World baseline from a cooked cache", "[.world-budget-warm]")
{
    RunResidentBaseline(budget::GetReferenceWorldWorkload(budget::WorldScale::Resident), false);
}

TEST_CASE("An over-budget resident spacing is rejected before loading and names its reduction", "[.world-budget-over]")
{
    budget::WorldWorkload workload = budget::GetReferenceWorldWorkload(budget::WorldScale::Resident);
    workload.SampleSpacingMetres = 0.25;
    RunResidentBaseline(workload, true);

    // The renderer enforces the same allotment on the cooked candidate itself.
    ResidentField field;
    GenerateField(workload, field);
    content_terrain::TerrainCookedRevision revision;
    REQUIRE(content_terrain::TryCookTerrainRevision(field.Layout, field.Grid, field.Elevations.AsView(), revision) ==
            content_terrain::TerrainCookStatus::Success);
    const budget::WorldBudget& row = budget::GetNativeDesktopWorldBudget(budget::WorldScale::Resident);
    const float64 gpuLimit = row.Limits[static_cast<usize>(budget::WorldMetric::PeakGpuBytes)];
    BaselineDevice device(static_cast<uint64>(gpuLimit));
    if (device.IsReady == false)
    {
        SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");
    }
    PrepareTarget(device, row.Width, row.Height);
    REQUIRE(device.Renderer.TryCreate(device.Device, GetRendererDescription()) == TerrainRenderStatus::Success);
    const TerrainMaterialTexture material{ .MaterialId = 1, .Albedo = device.GroundView, .RepeatMetres = 1 };
    TerrainRevisionInput input;
    input.ManifestBytes = revision.GetManifestBytes();
    input.PagePackBytes = revision.GetPagePackBytes();
    input.Mesh.CellsPerPatch = workload.CellsPerPatch;
    input.Materials = {&material, 1};
    input.MaximumGpuBytes = static_cast<usize>(gpuLimit / 2);
    CHECK(device.Renderer.TryLoadRevision(device.Device, input) == TerrainRenderStatus::CapacityExceeded);
    CHECK(device.Renderer.GetStatistics().Pages == 0);
    std::printf("WBRENDERER,over,capacity_exceeded\n");
}
