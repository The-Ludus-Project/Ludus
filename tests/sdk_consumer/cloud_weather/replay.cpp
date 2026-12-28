// Exercise the installed default graph, with the same mounted climate and layer projection as Play.
// Each readback is the graph's linear export. No canvas, display transform or temporal reconstruction enters it.
#include "cloud_package.h"
#include "fallback_package.h"
#include "player_cloud_weather.h"
#include "renderer_composite.h"
#include "weather_golden_corpus.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/platform/base/window.h>
#else
#    include <cstdio>
#    include <ludus/foundation/threading/thread.hpp>
#endif

namespace
{
using namespace ludus::foundation;
namespace weather = ludus::gameplay::weather;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
constexpr logging::LogCategory LOG_CLOUD{"CloudReplay"};
using Status = rhi::RasterStatus;

enum class View : uint8
{
    Clear,
    Empty,
    Below,
    AllDetail,
    Base,
    SkyOnly,
    Inside,
    Above,
    Sunset,
    Moved,
    Reversed,
    Rejected,
    Resized,
    Restored,
    RegionalBelow,
    RegionalAbove,
    RegionalMoved,
    RegionalReturned,
    GrazingClear,
    GrazingCoarse,
    GrazingBase,
    GrazingFull,
    GrazingGated,
    GrazingMoved,
    GrazingReversed,
    GrazingCoarseDetail,
    GrazingCoarseMoved,
    GrazingReveal,
    HalfClear,
    HalfGated,
    HalfReveal,
    Forward,
    ForwardClear,
    Count
};
constexpr usize COUNT = static_cast<usize>(View::Count);
constexpr StaticArray<const char*, COUNT> NAMES{{"clear.rgba",
                                                 "empty.rgba",
                                                 "below.rgba",
                                                 "full.rgba",
                                                 "base.rgba",
                                                 "sky-only.rgba",
                                                 "inside.rgba",
                                                 "above.rgba",
                                                 "sunset.rgba",
                                                 "moved.rgba",
                                                 "reversed.rgba",
                                                 "rejected.rgba",
                                                 "resized.rgba",
                                                 "restored.rgba",
                                                 "regional-below.rgba",
                                                 "regional-above.rgba",
                                                 "regional-moved.rgba",
                                                 "regional-returned.rgba",
                                                 "grazing-clear.rgba",
                                                 "grazing-16.rgba",
                                                 "grazing-base.rgba",
                                                 "grazing-full.rgba",
                                                 "grazing-gated.rgba",
                                                 "grazing-moved.rgba",
                                                 "grazing-reversed.rgba",
                                                 "grazing-16-detail.rgba",
                                                 "grazing-16-moved.rgba",
                                                 "grazing-reveal.rgba",
                                                 "half-clear.rgba",
                                                 "half-gated.rgba",
                                                 "half-reveal.rgba",
                                                 "forward.rgba",
                                                 "forward-clear.rgba"}};
#if defined(LUDUS_CLOUD_FULL_HD)
constexpr uint32 WIDTH = 1920;
constexpr uint32 HEIGHT = 1080;
#else
constexpr uint32 WIDTH = 320;
constexpr uint32 HEIGHT = 180;
#endif
// Exact binary projection of the central probe. A subpixel residual changes the direction hash.
constexpr uint32 GRAZING_WIDTH = 256;
constexpr uint32 GRAZING_HEIGHT = 128;
constexpr uint32 ROWS_PER_READ = 32;
constexpr usize CHANNELS = 4;
constexpr uint64 TIMEOUT_SECONDS = 240;
constexpr float32 SUN_LUX = 5;
constexpr float32 ABOVE_METRES = 1000;
constexpr float32 EDGE_FADE_METRES = 30000;
constexpr float32 HORIZON_SLOPE = 0.14F;
constexpr float32 VIEW_SLOPE = 0.45F;
constexpr float32 SUNSET_SLOPE = 0.04F;
constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
constexpr float32 NEAR_METRES = 1;
constexpr float32 FAR_METRES = 500000;
constexpr float32 TARGET_METRES = 1000;
struct WindCycle final
{
    math::Vector3d MovedWorld{};
    math::Vector3d ReturnedWorld{};
};
using Pixels = StaticArray<uint8, WIDTH * HEIGHT * CHANNELS>;

enum class Stage : uint8
{
    Initialize,
    Prepare,
    Submit,
    Publish,
    Render,
    Export,
    Read,
    Arm,
    Measure,
    Done,
    Failed
};
struct Replay final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::ReadbackTicket Ticket;
    renderer::RenderGraphPackage Package;
    renderer::RenderGraph Graph;
    renderer::ViewDescription Camera;
    renderer::AtmosphereDescription Sky;
    WindCycle Wind;
    renderer::SceneShaderInputs Inputs;
    renderer::RenderGraphReport Report;
    renderer::SceneShaderMaterial Backdrop;
    Pixels Clear{};
    Pixels Below{};
    Pixels PixelsRead{};
    Stage Current = Stage::Initialize;
    View Pose = View::Clear;
    uint32 Width = WIDTH;
    uint32 Height = HEIGHT;
    uint64 Revision = 0;
    uint64 Start = 0;
    uint32 Sample = 0;
    uint32 FirstRow = 0;
    bool HasPassTimings = false;
    rhi::GpuPassTimings Passes;
};
Replay gReplay;

#if defined(LUDUS_PLATFORM_WEB)
core::UniquePtr<ludus::platform::Window> gWindow;
// clang-format off
EM_JS(void, Record, (const char* name, const uint8* bytes, uint32 count), {
    globalThis.cloudFrames.push({name: UTF8ToString(name), pixels: HEAPU8.slice(bytes, bytes + count)});
});
EM_JS(void, Report, (uint32 pose, uint32 stage, uint32 status, uint32 state), {
    const output = document.querySelector("output");
    output.dataset.state = ["running", "passed", "failed"][state];
    output.textContent = output.dataset.state + " view " + pose + ", stage " + stage + ", status " + status;
});
EM_JS(void, TagSample, (const char* name, uint32 sample), {
    globalThis.cloudSample = {view: UTF8ToString(name), sample};
});
// clang-format on
#endif

// Hold all optical inputs fixed. Override only the wind, first west at 8 m/s for 100 s then east at 4 m/s
// for 200 s. The south component reverses at the same ratio. Vertical wind is normal to the tangent plane.
bool TryTraceWind(weather::WeatherSimulation& inoutSimulation, WindCycle& outWind)
{
    constexpr uint32 FIRST_PRESET = 2;
    constexpr uint32 SECOND_PRESET = 1;
    constexpr uint32 WIND = static_cast<uint32>(ludus::content::weather_format::WeatherChannelGroup::CloudWind);
    constexpr uint64 TRAVEL_TICKS = 100 * weather::testing::GOLDEN_TICKS_PER_SECOND;
    const uint64 first = inoutSimulation.GetTick() + 1;
    const uint64 reverse = first + TRAVEL_TICKS;
    const uint64 finish = reverse + 2 * TRAVEL_TICKS;
    const auto changeWind = [&](uint64 tick, uint32 preset) {
        return inoutSimulation.TrySubmit(
                   { .OverrideId = 1, .ApplyTick = tick, .PresetId = preset, .ChannelGroups = WIND }) ==
               weather::WeatherSimulationStatus::Success;
    };
    if (changeWind(first, FIRST_PRESET) == false || changeWind(reverse, SECOND_PRESET) == false)
    {
        return false;
    }
    StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events;
    math::Vector3d startWorld;
    while (inoutSimulation.GetTick() < finish)
    {
        usize count = 0;
        if (inoutSimulation.TryAdvance(1, events.AsView(), count) != weather::WeatherSimulationStatus::Success)
        {
            return false;
        }
        if (inoutSimulation.GetTick() == first)
        {
            startWorld = inoutSimulation.GetCloudDisplacementWorld();
        }
        if (inoutSimulation.GetTick() == reverse)
        {
            outWind.MovedWorld = inoutSimulation.GetCloudDisplacementWorld() - startWorld;
        }
    }
    outWind.ReturnedWorld = inoutSimulation.GetCloudDisplacementWorld() - startWorld;
    return outWind.MovedWorld.X < 0 && outWind.ReturnedWorld.X == 0 && outWind.ReturnedWorld.Z == 0;
}

bool PrepareSky(renderer::AtmosphereDescription& outSky, WindCycle& outWind)
{
    Array<uint8> bytes;
    weather::Climate climate;
    weather::WeatherSimulation simulation;
    if (weather::testing::TryCookGoldenClimate(false, 1, bytes) == false ||
        weather::TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) !=
            ludus::content::weather_format::WeatherFormatStatus::Success ||
        weather::WeatherSimulation::TryMount(climate, weather::testing::GOLDEN_TICKS_PER_SECOND, 0, simulation) !=
            weather::WeatherSimulationStatus::Success)
    {
        return false;
    }
    outSky.IsEnabled = true;
    outSky.ShouldLightScene = false;
    outSky.DirectionToSunWorld = {1, 1, 0};
    outSky.SolarIlluminance = {SUN_LUX, SUN_LUX, SUN_LUX};
    outSky.Clouds.IsEnabled = true;
    outSky.Clouds.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    outSky.Clouds.SizeZMetres = outSky.Clouds.SizeXMetres;
    outSky.Clouds.EdgeFadeMetres = EDGE_FADE_METRES;
    outSky.Clouds.Weather.IsEnabled = true;
    ludus::first_person::PlayerCloudWeather player;
    if (player.Start(outSky, simulation) == false)
    {
        return false;
    }
    player.Apply(outSky);
    if (outSky.Clouds.Weather.Map.IsEnabled == false)
    {
        return false;
    }
    // Time fixed ticks and their weather extraction separately from graphics. Keep the first tick for the replay.
    constexpr usize TICKS = 1000;
    constexpr usize P95 = TICKS * 95 / 100 - 1;
    renderer::AtmosphereDescription view = outSky;
    StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events;
    StaticArray<uint64, TICKS> elapsed{};
    for (uint64& duration : elapsed)
    {
        usize eventCount = 0;
        const uint64 start = time::NowTicks();
        if (simulation.TryAdvance(1, events.AsView(), eventCount) != weather::WeatherSimulationStatus::Success ||
            player.AdvanceTick(simulation) == false)
        {
            return false;
        }
        player.Apply(view);
        duration = time::NowTicks() - start;
    }
    Sort(elapsed.GetData(), elapsed.GetSize(), [](uint64 first, uint64 second) noexcept { return first < second; });
    LUDUS_LOG_INFO(LOG_CLOUD, "weather_ticks={} cpu_p95_ns={}", TICKS, elapsed[P95]);
    return TryTraceWind(simulation, outWind);
}

// Place the camera at the World origin to avoid subtracting nearly equal positions in the depth reconstruction.
// With layer +X pointing down World -Z, this places the eye at (-6000, base + 100, 16000) in layer metres.
bool SetGrazingView(View pose, renderer::ViewDescription& outCamera)
{
    constexpr float32 BASE_METRES = 1000;
    constexpr float32 EYE_HEIGHT_METRES = 100;
    constexpr float32 EAST_METRES = 16000;
    constexpr float32 SOUTH_METRES = 6000;
    constexpr float32 THICKNESS_METRES = 800;
    constexpr float32 EXTINCTION_PER_METRE = 0.004F;
    constexpr float32 COVERAGE = 0.1F;
    constexpr float32 DETAIL = 0.125F;
    constexpr float32 FIELD_OF_VIEW = 0.05F;
    constexpr uint32 COARSE = 16;
    constexpr uint32 FULL = 32;
    constexpr float64 WIND_METRES = 250;
    outCamera = {};
    outCamera.CameraForward = {0, 0, -1};
    outCamera.OrthographicCamera = false;
    outCamera.Depth = renderer::DepthConvention::ReverseZ;
    constexpr float32 VERTICAL_SCALE = 32;
    constexpr float32 ASPECT = static_cast<float32>(GRAZING_WIDTH) / static_cast<float32>(GRAZING_HEIGHT);
    if (math::TryPerspectiveReverseZ(FIELD_OF_VIEW, ASPECT, NEAR_METRES, FAR_METRES, outCamera.WorldToClip) !=
        math::MathStatus::Success)
    {
        return false;
    }
    outCamera.WorldToClip.Columns[0].X = VERTICAL_SCALE / ASPECT;
    outCamera.WorldToClip.Columns[1].Y = VERTICAL_SCALE;
    // The reduced viewport keeps the even full-resolution pixel centers, including the axial probe.
    const float32 stride = pose >= View::HalfClear ? 2.0F : 1.0F;
    outCamera.WorldToClip.Columns[2].X = -stride / static_cast<float32>(GRAZING_WIDTH);
    outCamera.WorldToClip.Columns[2].Y = stride / static_cast<float32>(GRAZING_HEIGHT);
    renderer::AtmosphereDescription& sky = outCamera.Atmosphere;
    sky.IsEnabled = true;
    sky.ShouldLightScene = true;
    sky.SurfaceAnchorWorld = {-EAST_METRES, -BASE_METRES - EYE_HEIGHT_METRES, -SOUTH_METRES};
    renderer::CloudLayerDescription& layer = sky.Clouds;
    layer.IsEnabled = pose != View::GrazingClear && pose != View::HalfClear;
    layer.AxisXWorld = outCamera.CameraForward;
    layer.BaseHeightMetres = BASE_METRES;
    layer.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    layer.SizeZMetres = layer.SizeXMetres;
    layer.ThicknessMetres = THICKNESS_METRES;
    layer.ExtinctionPerMetre = EXTINCTION_PER_METRE;
    layer.SingleScatteringAlbedo = 1;
    layer.Weather.IsEnabled = true;
    layer.Weather.Coverage = COVERAGE;
    layer.Weather.Type = 0;
    layer.Weather.Erosion = pose == View::GrazingBase || pose == View::GrazingCoarse ? 0 : DETAIL;
    layer.Weather.DisplacementXMetres =
        pose == View::GrazingMoved || pose == View::GrazingCoarseMoved ? WIND_METRES : 0;
    // Translate across the near edge to a gap in the same field, keeping the light, eye and layer fixed.
    constexpr float64 REVEAL_METRES = 1750;
    layer.Weather.DisplacementZMetres = pose == View::GrazingReveal || pose == View::HalfReveal ? REVEAL_METRES : 0;
    const bool isCoarse =
        pose == View::GrazingCoarse || pose == View::GrazingCoarseDetail || pose == View::GrazingCoarseMoved;
    layer.Validation.ViewSteps = isCoarse == true ? COARSE : FULL;
    layer.Validation.ConstantSkyRadiance = {0.5F, 0, 0};
    layer.Validation.ShouldEvaluateAllDetail = pose == View::GrazingFull;
    return true;
}

bool SetView(Replay& inoutReplay)
{
    renderer::ViewDescription& camera = inoutReplay.Camera;
    if (inoutReplay.Pose >= View::GrazingClear && inoutReplay.Pose <= View::HalfReveal)
    {
        return SetGrazingView(inoutReplay.Pose, camera);
    }
    camera.Atmosphere = inoutReplay.Sky;
    renderer::CloudLayerDescription& layer = camera.Atmosphere.Clouds;
    camera.CameraPosition = {0, 2, 0};
    float32 slope = VIEW_SLOPE;
    if (inoutReplay.Pose >= View::RegionalBelow && inoutReplay.Pose <= View::RegionalReturned)
    {
        // Equal cover on either side of the type transition. Keep the climate deck and the camera fixed.
        renderer::CloudWeatherMap& map = layer.Weather.Map;
        constexpr float32 HALF_COVER = 0.5F;
        for (usize i = 0; i < map.CELL_COUNT; ++i)
        {
            map.Cells[i] = { .Coverage = HALF_COVER, .Type = i % map.SIDE == 0 ? 0.0F : 1.0F };
        }
        map.CenterWorld.X = map.SpacingMetres.X * 0.5;
    }
    switch (inoutReplay.Pose)
    {
        case View::SkyOnly:
            // An over-budget consumer can suppress the layer on its view copy and retain the climate for recovery.
            LUDUS_LOG_INFO(LOG_CLOUD, "Clear sky profile omits clouds. Select the full profile to restore them.");
            layer.IsEnabled = false;
            break;
        case View::Clear:
        case View::ForwardClear:
            layer.IsEnabled = false;
            break;
        case View::Empty:
            for (renderer::CloudWeatherCell& cell : layer.Weather.Map.Cells)
            {
                cell.Coverage = 0;
            }
            break;
        case View::Base:
            layer.Weather.Erosion = 0;
            break;
        case View::AllDetail:
            layer.Validation.ShouldEvaluateAllDetail = true;
            break;
        case View::Inside:
            camera.CameraPosition.Y = layer.BaseHeightMetres + layer.ThicknessMetres * 0.5F;
            slope = 0;
            break;
        case View::Above:
        case View::RegionalAbove:
            camera.CameraPosition.Y = layer.BaseHeightMetres + layer.ThicknessMetres + ABOVE_METRES;
            slope = -VIEW_SLOPE;
            break;
        case View::Sunset:
            camera.Atmosphere.DirectionToSunWorld = {1, SUNSET_SLOPE, 0};
            slope = HORIZON_SLOPE;
            break;
        case View::Moved:
        case View::RegionalMoved:
            layer.Weather.DisplacementXMetres = inoutReplay.Wind.MovedWorld.X;
            layer.Weather.DisplacementZMetres = inoutReplay.Wind.MovedWorld.Z;
            break;
        case View::Reversed:
        case View::RegionalReturned:
            layer.Weather.DisplacementXMetres = inoutReplay.Wind.ReturnedWorld.X;
            layer.Weather.DisplacementZMetres = inoutReplay.Wind.ReturnedWorld.Z;
            break;
        case View::Rejected:
            layer.Weather.Map.Cells[0].Type = -1;
            break;
        default:
            break;
    }
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    math::Vector3 directionWorld;
    const float32 aspect = static_cast<float32>(inoutReplay.Width) / static_cast<float32>(inoutReplay.Height);
    if (math::TryNormalize(math::Vector3{0, slope, -1}, directionWorld) != math::MathStatus::Success ||
        math::TryLookAt(camera.CameraPosition,
                        camera.CameraPosition + directionWorld * TARGET_METRES,
                        {0, 1, 0},
                        worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS, aspect, NEAR_METRES, FAR_METRES, viewToClip) !=
            math::MathStatus::Success)
    {
        return false;
    }
    camera.OrthographicCamera = false;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.CameraForward = directionWorld;
    camera.WorldToClip = viewToClip * worldToView;
    return true;
}

bool CheckFrame(Replay& inoutReplay)
{
    const Pixels& pixels = inoutReplay.PixelsRead;
    const usize count = usize{inoutReplay.Width} * inoutReplay.Height * CHANNELS;
    const char* name = NAMES[static_cast<usize>(inoutReplay.Pose)];
#if defined(LUDUS_PLATFORM_WEB)
    Record(name, pixels.GetData(), static_cast<uint32>(count));
#else
    std::FILE* fileOrNull = std::fopen(name, "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const usize written = std::fwrite(pixels.GetData(), 1, count, fileOrNull);
    if (std::fclose(fileOrNull) != 0 || written != count)
    {
        return false;
    }
#endif
    if (inoutReplay.Graph.GetOutputSceneRevision() != inoutReplay.Revision)
    {
        return false;
    }
    const usize probe = (usize{inoutReplay.Width} * (inoutReplay.Height / 2) + inoutReplay.Width / 2) * CHANNELS;
    // Independent binary64 sums at the hashed sample positions. Green divides out the clear-air attenuation.
    const auto matchesProbe = [&](float64 expected) {
        constexpr float64 TOLERANCE = 0.025;
        constexpr float64 CODE_SCALE = 255;
        const float64 transmission = static_cast<float64>(pixels[probe + 1]) / inoutReplay.Clear[probe + 1];
        const float64 radiance = static_cast<float64>(pixels[probe]) / CODE_SCALE;
        LUDUS_LOG_INFO(LOG_CLOUD, "{} transmission={} radiance={}", name, transmission, radiance);
        return math::Abs(transmission - expected) < TOLERANCE && math::Abs(radiance - 0.5 * (1 - expected)) < TOLERANCE;
    };
    switch (inoutReplay.Pose)
    {
        case View::Clear:
            inoutReplay.Clear = pixels;
            return true;
        case View::SkyOnly:
            return inoutReplay.Sky.Clouds.IsEnabled == true && inoutReplay.Sky.Clouds.Weather.Map.IsEnabled == true &&
                   pixels == inoutReplay.Clear;
        case View::Empty:
            return pixels == inoutReplay.Clear;
        case View::Below:
            inoutReplay.Below = pixels;
            return pixels != inoutReplay.Clear;
        case View::RegionalBelow:
            inoutReplay.Below = pixels;
            return pixels != inoutReplay.Clear;
        case View::RegionalReturned:
        case View::AllDetail:
        case View::Reversed:
        case View::Rejected:
        case View::Restored:
            return pixels == inoutReplay.Below;
        case View::Forward:
            inoutReplay.Clear = pixels;
            return inoutReplay.Camera.Atmosphere.Clouds.Weather.Map == inoutReplay.Sky.Clouds.Weather.Map;
        case View::ForwardClear:
            return pixels == inoutReplay.Clear;
        case View::HalfClear:
        case View::GrazingClear:
            inoutReplay.Clear = pixels;
            return pixels[probe + 1] > 0;
        case View::GrazingCoarse:
        case View::GrazingCoarseDetail:
            return matchesProbe(1);
        case View::GrazingCoarseMoved:
            return matchesProbe(0.457058293);
        case View::GrazingBase:
            return matchesProbe(0.415034971);
        case View::GrazingFull:
            inoutReplay.Below = pixels;
            return matchesProbe(0.424609751);
        case View::GrazingMoved:
            return matchesProbe(0.446423249);
        case View::GrazingReveal:
        case View::HalfReveal:
            return matchesProbe(1);
        case View::HalfGated:
            return matchesProbe(0.424609751);
        case View::GrazingGated:
        case View::GrazingReversed:
            return pixels == inoutReplay.Below;
        case View::Resized:
            return pixels[count / 2 + CHANNELS - 1] != 0;
        default:
            return pixels != inoutReplay.Below;
    }
}

Status Submit(Replay& inoutReplay)
{
    renderer::RenderGraph& graph = inoutReplay.Graph;
    if (inoutReplay.Pose == View::Resized)
    {
        // Supersede an unactivated size. Neither the abandoned size nor its revision may become drawable.
        if (graph.Resize(WIDTH / 2, HEIGHT) != Status::Pending)
        {
            return Status::Failed;
        }
        inoutReplay.Width = WIDTH / 2;
        inoutReplay.Height = HEIGHT / 2;
    }
    if (inoutReplay.Pose == View::Resized || inoutReplay.Pose == View::Restored ||
        inoutReplay.Pose == View::GrazingClear || inoutReplay.Pose == View::HalfClear)
    {
        if (inoutReplay.Pose == View::HalfClear)
        {
            inoutReplay.Width = GRAZING_WIDTH / 2;
            inoutReplay.Height = GRAZING_HEIGHT / 2;
        }
        if (inoutReplay.Pose == View::GrazingClear)
        {
            inoutReplay.Width = GRAZING_WIDTH;
            inoutReplay.Height = GRAZING_HEIGHT;
        }
        if (inoutReplay.Pose == View::Restored)
        {
            inoutReplay.Width = WIDTH;
            inoutReplay.Height = HEIGHT;
        }
        if (graph.Resize(inoutReplay.Width, inoutReplay.Height) != Status::Pending ||
            graph.GetDrawableSceneRevision() != inoutReplay.Revision)
        {
            return Status::Failed;
        }
    }
    if (SetView(inoutReplay) == false)
    {
        return Status::InvalidDescription;
    }
    const uint64 requested = static_cast<uint64>(inoutReplay.Pose) + 1;
    constexpr usize CORNERS = 3;
    constexpr float32 HALF_SIZE_METRES = 4000;
    constexpr float32 DEPTH_METRES = 32000;
    const StaticArray<math::Vector3, CORNERS> positions{{{-HALF_SIZE_METRES, -HALF_SIZE_METRES, 0},
                                                         {HALF_SIZE_METRES, -HALF_SIZE_METRES, 0},
                                                         {0, HALF_SIZE_METRES, 0}}};
    const StaticArray<math::Vector3, CORNERS> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<uint32, CORNERS> indices{{0, 1, 2}};
    const uint32 slot = 0;
    renderer::RenderGraphMesh mesh;
    mesh.Geometry.Positions = positions.GetData();
    mesh.Geometry.VertexCount = CORNERS;
    mesh.Geometry.Normals = normals.GetData();
    mesh.Geometry.Indices = indices.GetData();
    mesh.Geometry.IndexCount = CORNERS;
    mesh.MaterialBindings = {&slot, 1};
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    item.MeshToWorld.Translation = {0, 0, -DEPTH_METRES};
    const usize count = inoutReplay.Pose >= View::GrazingClear ? 1 : 0;
    inoutReplay.Backdrop.BaseColor = {};
    inoutReplay.Backdrop.Emission = {0, 1, 0};
    inoutReplay.Backdrop.ShouldRegisterRasterMeshLight = false;
    inoutReplay.Inputs.Materials = {&inoutReplay.Backdrop, count};
    const Status updated = graph.Update({&mesh, count},
                                        {&item, count},
                                        {&inoutReplay.Camera, 1},
                                        requested,
                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                        inoutReplay.Report,
                                        &inoutReplay.Inputs);
    if (inoutReplay.Pose == View::Rejected)
    {
        // An asynchronous backend can validate the uniform only after preparing the scene's attachments.
        if ((updated != Status::InvalidDescription && updated != Status::Pending) ||
            graph.GetDrawableSceneRevision() != inoutReplay.Revision)
        {
            return Status::Failed;
        }
        inoutReplay.Current = updated == Status::Pending ? Stage::Publish : Stage::Render;
        return Status::Ready;
    }
    if (updated == Status::Pending && graph.GetDrawableSceneRevision() != inoutReplay.Revision)
    {
        return Status::Failed;
    }
    if (updated == Status::Ready || updated == Status::Pending)
    {
        inoutReplay.Revision = requested;
        inoutReplay.Current = Stage::Publish;
    }
    return updated;
}

void NextView(Replay& inoutReplay)
{
    inoutReplay.Start = time::NowTicks();
    inoutReplay.Sample = 0;
    inoutReplay.Pose = static_cast<View>(static_cast<usize>(inoutReplay.Pose) + 1);
    inoutReplay.Current = inoutReplay.Pose == View::Count ? Stage::Done : Stage::Submit;
    if (inoutReplay.Pose == View::Forward)
    {
        inoutReplay.Graph.Reset();
        inoutReplay.Package.Reset();
        inoutReplay.Width = WIDTH;
        inoutReplay.Height = HEIGHT;
        inoutReplay.Revision = 0;
        inoutReplay.Current = Stage::Initialize;
    }
}

Status CollectTiming(Replay& inoutReplay)
{
    constexpr uint32 SAMPLE_COUNT = 20;
    const rhi::DeviceHandle device = inoutReplay.Device;
    rhi::GpuTiming timing;
    rhi::GpuPassTimings& passes = inoutReplay.Passes;
    if (rhi::GetGpuTiming(device, timing) != Status::Ready ||
        (inoutReplay.HasPassTimings == true && rhi::GetGpuPassTimings(device, passes) != Status::Ready))
    {
        return Status::Failed;
    }
    if (timing.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending)
    {
        return Status::Pending;
    }
    rhi::AllocationTelemetry memory;
    if (timing.State != rhi::GpuTimingState::Available ||
        (inoutReplay.HasPassTimings == true && passes.State != rhi::GpuTimingState::Available) ||
        rhi::GetAllocationTelemetry(device, memory) != Status::Ready)
    {
        return Status::Failed;
    }
    const char* name = NAMES[static_cast<usize>(inoutReplay.Pose)];
    LUDUS_LOG_INFO(LOG_CLOUD,
                   "{} sample={} frame_ns={} logical={} api={} block={} physical={}",
                   name,
                   inoutReplay.Sample,
                   static_cast<uint64>(timing.DurationNanoseconds),
                   memory.LogicalBytes,
                   memory.ApiBytesAvailable == true ? memory.ApiBytes : 0,
                   memory.AllocatorBlockBytesAvailable == true ? memory.AllocatorBlockBytes : 0,
                   memory.PhysicalBytesAvailable == true ? memory.PhysicalBytes : 0);
    for (usize i = 0; i < passes.Count; ++i)
    {
        const rhi::GpuPassTiming& pass = passes.Passes[i];
        if (pass.Timing.State == rhi::GpuTimingState::Available)
        {
            LUDUS_LOG_INFO(LOG_CLOUD,
                           "{} sample={} pass={} ns={}",
                           name,
                           inoutReplay.Sample,
                           pass.InnerScope.Name.GetData(),
                           static_cast<uint64>(pass.Timing.DurationNanoseconds));
        }
    }
#if defined(LUDUS_PLATFORM_WEB)
    TagSample(name, 0);
#endif
    if (inoutReplay.Sample == SAMPLE_COUNT)
    {
        NextView(inoutReplay);
    }
    else
    {
        inoutReplay.Current = Stage::Arm;
    }
    return Status::Ready;
}

Status Advance(Replay& inoutReplay)
{
    renderer::RenderGraph& graph = inoutReplay.Graph;
    const rhi::DeviceHandle device = inoutReplay.Device;
    const uint32 width = inoutReplay.Width;
    const uint32 height = inoutReplay.Height;
    // A 32-row RGBA8 strip at 1920 pixels fits the default 256 KiB readback allocation.
    const uint32 rows = math::Min(ROWS_PER_READ, height - inoutReplay.FirstRow);
    switch (inoutReplay.Current)
    {
        case Stage::Initialize: {
            rhi::MeasurementAdapter adapter;
            const BorrowedView<const uint8> bytes =
                inoutReplay.Pose == View::Forward
                    ? BorrowedView<const uint8>{FALLBACK_PACKAGE.GetData(), FALLBACK_PACKAGE.GetSize()}
                    : BorrowedView<const uint8>{CLOUD_PACKAGE.GetData(), CLOUD_PACKAGE.GetSize()};
            if (rhi::GetMeasurementAdapter(device, adapter) != Status::Ready ||
                inoutReplay.Package.Decode(bytes) != renderer::RenderGraphPackageStatus::Ready)
            {
                return Status::InvalidDescription;
            }
            LUDUS_LOG_INFO(LOG_CLOUD,
                           "adapter={} known={} software={}",
                           static_cast<const char*>(adapter.Name),
                           adapter.SoftwareKnown,
                           adapter.Software);
            const renderer::RenderGraphPrograms programs =
                inoutReplay.Package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                ludus::shaders::renderer_composite::Fragment());
            const Status started =
                graph.Initialize(device, inoutReplay.Package.GetPlan(), programs, nullptr, width, height);
            if (started == Status::Ready || started == Status::Pending)
            {
                inoutReplay.Current = Stage::Prepare;
            }
            return started;
        }
        case Stage::Prepare:
        case Stage::Publish: {
            const Status polled = graph.Poll();
            if (inoutReplay.Pose == View::Rejected && polled != Status::Pending)
            {
                if (polled != Status::InvalidDescription || graph.GetDrawableSceneRevision() != inoutReplay.Revision)
                {
                    return Status::Failed;
                }
                inoutReplay.Current = Stage::Render;
                return Status::Ready;
            }
            if (polled != Status::Ready)
            {
                return polled;
            }
            if (inoutReplay.Current == Stage::Prepare)
            {
                inoutReplay.Current = Stage::Submit;
            }
            else
            {
                const renderer::WorldFeatureMask missing = graph.GetReport().UnrenderedWorldFeatures;
                const bool isMissingCloud =
                    (missing & renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer)) != 0;
                if (graph.GetDrawableSceneRevision() != inoutReplay.Revision || graph.HasPendingResize() == true ||
                    isMissingCloud != (inoutReplay.Pose == View::Forward) ||
                    (inoutReplay.Pose < View::Forward && missing != 0))
                {
                    return Status::Failed;
                }
                inoutReplay.Current = Stage::Render;
            }
            return Status::Ready;
        }
        case Stage::Submit:
            return Submit(inoutReplay);
        case Stage::Render: {
            if (rhi::SetFrameTarget(device, inoutReplay.Surface, { .Width = width, .Height = height }) !=
                rhi::DeviceStatus::Ready)
            {
                return Status::InvalidState;
            }
            rhi::SubmissionToken completion;
            const Status rendered = graph.Render(inoutReplay.Surface, width, height, completion);
            if (rendered == Status::Ready || rendered == Status::Pending)
            {
                inoutReplay.Current = Stage::Export;
            }
            return rendered;
        }
        case Stage::Export: {
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect;
            const Status exported = graph.GetExport(0, texture, aspect);
            if (exported != Status::Ready)
            {
                return exported;
            }
            if (aspect != rhi::TextureAspect::Color)
            {
                return Status::Failed;
            }
            if (inoutReplay.Sample > 0)
            {
                inoutReplay.Current = Stage::Measure;
                return Status::Ready;
            }
            const Status requested =
                rhi::RequestTextureReadback(device,
                                            texture,
                                            { .Y = inoutReplay.FirstRow, .Width = width, .Height = rows },
                                            usize{width} * CHANNELS,
                                            inoutReplay.Ticket);
            if (requested == Status::Ready || requested == Status::Pending)
            {
                inoutReplay.Current = Stage::Read;
            }
            return requested;
        }
        case Stage::Read: {
            const Status copied =
                rhi::CopyReadback(device,
                                  inoutReplay.Ticket,
                                  inoutReplay.PixelsRead.GetData() + usize{width} * inoutReplay.FirstRow * CHANNELS,
                                  usize{width} * rows * CHANNELS);
            if (copied != Status::Ready)
            {
                return copied;
            }
            if (rhi::Release(device, inoutReplay.Ticket) != Status::Ready)
            {
                return Status::Failed;
            }
            inoutReplay.FirstRow += rows;
            if (inoutReplay.FirstRow < height)
            {
                inoutReplay.Current = Stage::Export;
                return Status::Ready;
            }
            inoutReplay.FirstRow = 0;
            if (CheckFrame(inoutReplay) == false)
            {
                return Status::Failed;
            }
            // Only time a warmed, successfully exported view. Readback stays outside each timing interval.
            if (inoutReplay.Pose == View::Clear || inoutReplay.Pose == View::Base ||
                inoutReplay.Pose == View::AllDetail || inoutReplay.Pose == View::Below ||
                (inoutReplay.Pose >= View::GrazingCoarse && inoutReplay.Pose <= View::GrazingGated) ||
                inoutReplay.Pose == View::GrazingCoarseDetail || inoutReplay.Pose == View::GrazingReveal ||
                inoutReplay.Pose == View::HalfGated || inoutReplay.Pose == View::HalfReveal)
            {
                inoutReplay.Current = Stage::Arm;
            }
            else
            {
                NextView(inoutReplay);
            }
            return Status::Ready;
        }
        case Stage::Arm: {
            const Status timing = rhi::ArmGpuTiming(device);
            if (timing == Status::Unsupported)
            {
                LUDUS_LOG_INFO(LOG_CLOUD, "[capability-unavailable:timestamp-queries] GPU timing unavailable");
                NextView(inoutReplay);
                return Status::Ready;
            }
            if (timing != Status::Ready)
            {
                return timing;
            }
            const Status passes = rhi::ArmGpuPassTimings(device);
            if (passes != Status::Ready && passes != Status::Unsupported)
            {
                return passes;
            }
            inoutReplay.HasPassTimings = passes == Status::Ready;
            ++inoutReplay.Sample;
#if defined(LUDUS_PLATFORM_WEB)
            TagSample(NAMES[static_cast<usize>(inoutReplay.Pose)], inoutReplay.Sample);
#endif
            inoutReplay.Current = Stage::Render;
            return Status::Ready;
        }
        case Stage::Measure:
            return CollectTiming(inoutReplay);
        default:
            return Status::InvalidState;
    }
}

void Tick()
{
    rhi::DeviceInfo info;
    const rhi::DeviceStatus started = rhi::GetDeviceInfo(gReplay.Device, info);
    Status status = Status::Pending;
    if (started == rhi::DeviceStatus::Ready)
    {
        status = rhi::PollLifetime(gReplay.Device);
        if (status == Status::Ready || status == Status::Pending || status == Status::NotReady)
        {
            status = Advance(gReplay);
        }
    }
    else if (started != rhi::DeviceStatus::Pending)
    {
        status = Status::DeviceLost;
    }
    const bool hasFailed = (status != Status::Ready && status != Status::Pending && status != Status::NotReady) ||
                           time::NowTicks() - gReplay.Start > TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
#if defined(LUDUS_PLATFORM_WEB)
    Report(static_cast<uint32>(gReplay.Pose),
           static_cast<uint32>(gReplay.Current),
           static_cast<uint32>(status),
           hasFailed == true                ? 2
           : gReplay.Current == Stage::Done ? 1
                                            : 0);
#endif
    if (hasFailed == true || gReplay.Current == Stage::Done)
    {
        if (hasFailed == true)
        {
            LUDUS_LOG_ERROR(LOG_CLOUD,
                            "Failed view={} stage={} status={}",
                            static_cast<uint32>(gReplay.Pose),
                            static_cast<uint32>(gReplay.Current),
                            static_cast<uint32>(status));
            gReplay.Current = Stage::Failed;
        }
#if defined(LUDUS_PLATFORM_WEB)
        emscripten_cancel_main_loop();
#endif
        gReplay.Graph.Reset();
        rhi::Shutdown();
        static_cast<void>(logging::LogSystem::Shutdown());
    }
}
} // namespace

int main()
{
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    if (PrepareSky(gReplay.Sky, gReplay.Wind) == false)
    {
        LUDUS_LOG_ERROR(LOG_CLOUD, "Could not mount the regional weather fixture");
        return 1;
    }
    rhi::WindowInfo window;
    window.Width = WIDTH;
    window.Height = HEIGHT;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.Width = WIDTH;
    settings.Height = HEIGHT;
    settings.CanvasSelector = "#canvas";
    settings.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(settings, gWindow) == false)
    {
        return 1;
    }
    window = gWindow->GetNativeWindowInfo();
    description.Selection = rhi::BackendSelection::WebGPU;
#endif
    const rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, gReplay.Device, gReplay.Surface);
    if (started != rhi::DeviceStatus::Ready && started != rhi::DeviceStatus::Pending)
    {
        return 1;
    }
    gReplay.Start = time::NowTicks();
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    while (gReplay.Current != Stage::Failed && gReplay.Current != Stage::Done)
    {
        Tick();
        threading::YieldThread();
    }
#endif
    return gReplay.Current == Stage::Failed ? 1 + static_cast<int>(gReplay.Pose) : 0;
}
