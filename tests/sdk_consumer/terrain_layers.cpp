// Installed-SDK layered terrain material on the portable raster profile. The scenes and the double-precision oracle are
// the native GPU suite's (modules/graphics/renderer/tests/terrain_layers_oracle.h): known mixes, mirrored UVs, all
// signed cliff axes, every mip, distant views and an origin rebase, each through the base-colour, normal and roughness
// debug views. The browser runs one preparation stage per animation frame, as WebGPU and WebGL 2 finish object creation
// asynchronously; terrain-layers-browser-test.mjs drives it. See
// docs/modules/graphics/terrain.md#layered-terrain-in-a-browser.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include "renderer_clustered_authored_debug.h"
#include "renderer_clustered_authored_debug_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"
#include "terrain_layers_oracle.h"

#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/foundation/base/pointer.hpp>
#    include <ludus/platform/base/window.h>
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing::terrain_layers;
constexpr logging::LogCategory LOG_TERRAIN_LAYERS{"Terrain-Layers-Fixture"};
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr usize AXES = 6;
constexpr usize LEANS = 2;
constexpr usize DISTANCES = 10;
/// Known mix, mirrored UVs, each cliff axis head-on and leaning, each fixed level, each distance, then the rebase.
constexpr usize CASE_COUNT = 2 + AXES * LEANS + LEVELS + DISTANCES + 1;
constexpr StaticArray<rr::MaterialDebugView, RGB> VIEWS{
    {rr::MaterialDebugView::BaseColor, rr::MaterialDebugView::NormalWorld, rr::MaterialDebugView::Roughness}};
static_assert(CASE_COUNT == 31); // terrain-layers-browser-test.mjs expects every case in every view.
constexpr usize ROW_BYTES = usize{WIDTH} * CHANNELS;

/// Preparation stages, one or more per frame.
enum class Stage : uint8
{
    Initialize,
    InitializeViews,
    InitializeLighting,
    CompileMaterial,
    CreateTextures,
    PreparePresentation,
    CreateFace,
    PrepareView,
    Draw,
    Read,
};

/// Why the fixture stopped; reported to the page as data-failure.
enum class Failure : uint8
{
    None,
    Device,
    Hdr,
    Scene,
    Renderer,
    Texture,
    Material,
    Rejection,
    View,
    Frame,
    Readback,
    Image,
};

struct Axis final
{
    math::Vector3d Right{};
    math::Vector3d Up{};
    math::Vector3d Normal{};
};

constexpr StaticArray<Axis, AXES> CLIFF_AXES{{
    {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
    {{0, 0, 1}, {0, 1, 0}, {-1, 0, 0}},
    {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
    {{1, 0, 0}, {0, 0, 1}, {0, -1, 0}},
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
    {{-1, 0, 0}, {0, 1, 0}, {0, 0, -1}},
}};

rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
rr::Renderer gRenderer;
rr::MaterialProgram gProgram;
rr::LightClusterDescription gCluster;
rr::Presentation gPresentation;
rhi::TextureHandle gMaps[ATLASES + 1]{};
rhi::TextureHandle gTarget;
rhi::TextureHandle gOutput;
rhi::ReadbackTicket gReadback;
rr::Mesh gMesh;
rr::MaterialVersion gMaterial;
rr::Snapshot gSnapshot;
rr::PreparedView gView;
Terrain gTerrain;
Face gFace;
Stage gStage = Stage::Initialize;
usize gCase = 0;
usize gViewIndex = 0;
usize gCompared = 0;
StaticArray<int32, RGB> gLargest{};
Status gLastStatus = Status::Ready;
bool isDone = false;
bool hasFailed = false;

#if defined(LUDUS_PLATFORM_WEB)
ludus::foundation::core::UniquePtr<ludus::platform::Window> gWindow;
// Application conformance reporting, outside the engine API.
// clang-format off
EM_JS(int32, ReadSelection, (), { const b = new URL(location.href).searchParams.get('backend'); return b === 'webgpu' ? 1 : b === 'webgl2' ? 2 : 0; });
EM_JS(void, ReportState, (int32 state, int32 stage, int32 caseIndex, int32 viewIndex, int32 failure, int32 status, int32 backend), {
    const n = document.getElementById('status');
    n.dataset.state = state === 2 ? 'failed' : state === 1 ? 'passed' : 'running';
    n.dataset.stage = stage; n.dataset.case = caseIndex; n.dataset.view = viewIndex;
    n.dataset.failure = failure; n.dataset.status = status; n.dataset.backend = backend;
    n.textContent = n.dataset.state + ' stage=' + stage + ' case=' + caseIndex + ' view=' + viewIndex;
});
EM_JS(void, ReportImages, (int32 compared, int32 color, int32 normal, int32 roughness), {
    const n = document.getElementById('status');
    n.dataset.compared = compared; n.dataset.color = color; n.dataset.normal = normal; n.dataset.roughness = roughness;
});
// clang-format on
#else
int32 ReadSelection() noexcept
{
    return 0;
}
void ReportState(int32, int32, int32, int32, int32, int32, int32) noexcept {}
void ReportImages(int32, int32, int32, int32) noexcept {}
#endif

void Report(int32 state, Failure failure) noexcept
{
    rhi::DeviceInfo info;
    const bool isReady = rhi::GetDeviceInfo(gDevice, info) == rhi::DeviceStatus::Ready;
    ReportImages(static_cast<int32>(gCompared), gLargest[0], gLargest[1], gLargest[2]);
    ReportState(state,
                static_cast<int32>(gStage),
                static_cast<int32>(gCase),
                static_cast<int32>(gViewIndex),
                static_cast<int32>(failure),
                static_cast<int32>(gLastStatus),
                isReady == true ? static_cast<int32>(info.Startup.SelectedBackend) : -1);
}

void Stop(Failure failure) noexcept
{
    hasFailed = failure != Failure::None;
    isDone = true;
    LUDUS_LOG_INFO(LOG_TERRAIN_LAYERS,
                   "Layered terrain passed {}; stage {}; case {}; view {}; failure {}; status {}; images {}; largest "
                   "difference: color {}, normal {}, roughness {}",
                   hasFailed == false,
                   static_cast<int32>(gStage),
                   gCase,
                   gViewIndex,
                   static_cast<int32>(failure),
                   static_cast<int32>(gLastStatus),
                   gCompared,
                   gLargest[0],
                   gLargest[1],
                   gLargest[2]);
    Report(hasFailed == true ? 2 : 1, failure);
    gRenderer.Reset();
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
}

/// Ready: continue. Pending or NotReady: wait for the next frame. Anything else stops the fixture.
[[nodiscard]] bool IsReady(Status status, Failure failure) noexcept
{
    gLastStatus = status;
    if (status == Status::Pending || status == Status::NotReady)
    {
        return false;
    }
    if (status != Status::Ready)
    {
        Stop(failure);
        return false;
    }
    return true;
}

/// Accepts a creation call that may finish later. Anything but Ready or Pending stops the fixture.
[[nodiscard]] bool IsAccepted(Status status, Failure failure) noexcept
{
    gLastStatus = status;
    if (status != Status::Ready && status != Status::Pending)
    {
        Stop(failure);
        return false;
    }
    return true;
}

/// Selects the face and the terrain state of one case.
void SelectCase(usize index) noexcept
{
    gFace = {};
    gTerrain.Lod = 0;
    gTerrain.OriginWorld = {};
    if (index == 0)
    {
        return;
    }
    if (index == 1)
    {
        gFace.IsUvMirrored = true;
        return;
    }
    index -= 2;
    if (index < AXES * LEANS)
    {
        const Axis& axis = CLIFF_AXES[index / LEANS];
        const bool isLeaning = index % LEANS == 1;
        gFace.Right = axis.Right;
        gFace.Up = axis.Up;
        gFace.Center = {0.3, -0.2, 0.7};
        // A leaning normal blends all three planes.
        gFace.Normal = isLeaning == true ? Normalized(axis.Normal + axis.Right * 0.7 + axis.Up * 0.55) : axis.Normal;
        return;
    }
    index -= AXES * LEANS;
    if (index < LEVELS)
    {
        gTerrain.Lod = static_cast<float32>(index);
        return;
    }
    index -= LEVELS;
    if (index < DISTANCES)
    {
        // The footprint selects the level, from one texel per pixel to past the last filtered level.
        gTerrain.Lod = -1;
        gFace.HalfWidth = 0.25 * math::Pow(2.7, static_cast<float64>(index));
        return;
    }
    // The ground after the World origin moves by the offset the material carries.
    gTerrain.OriginWorld = {17.25, -3.5, 40.75};
    gFace.Center = gFace.Center - gTerrain.OriginWorld;
}

[[nodiscard]] bool TryCreateMap(const Array<uint8>& bytes,
                                uint32 width,
                                uint32 height,
                                rhi::RasterFormat textureFormat,
                                uint32 levels,
                                rhi::TextureHandle& outTexture) noexcept
{
    rr::Rgba8MipChain chain;
    gLastStatus = rr::BuildRgba8MipChain(
        {bytes.GetData(), bytes.GetSize(), usize{width} * CHANNELS, width, height, textureFormat},
        levels,
        chain);
    if (gLastStatus != Status::Ready)
    {
        Stop(Failure::Texture);
        return false;
    }
    rhi::TextureDescription description{width, height, textureFormat};
    description.MipLevels = chain.LevelCount;
    return IsAccepted(
        rhi::CreateTexture(
            gDevice,
            description,
            {{chain.Bytes.GetData(), chain.Bytes.GetSize()}, 0, {chain.Mips.GetData(), chain.Mips.GetSize()}},
            outTexture),
        Failure::Texture);
}

[[nodiscard]] bool TryCreateTextures() noexcept
{
    if (TryMakeTerrain(false, gTerrain) == false)
    {
        Stop(Failure::Scene);
        return false;
    }
    const uint32 atlasHeight = format::GetTerrainAtlasHeight(LAYERS);
    const uint32 levels = rr::CountRgba8MipLevels(format::TERRAIN_LAYER_ATLAS_WIDTH, atlasHeight);
    for (usize atlas = 0; atlas < ATLASES; ++atlas)
    {
        Array<uint8> bytes;
        if (TryBuildAtlas(gTerrain, atlas, bytes) == false)
        {
            Stop(Failure::Scene);
            return false;
        }
        if (TryCreateMap(bytes,
                         format::TERRAIN_LAYER_ATLAS_WIDTH,
                         atlasHeight,
                         atlas == 0 ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm,
                         levels,
                         gMaps[atlas]) == false)
        {
            return false;
        }
    }
    return TryCreateMap(gTerrain.Control,
                        format::GetTerrainControlWidth(DIMENSIONS),
                        format::GetTerrainControlHeight(DIMENSIONS),
                        rhi::RasterFormat::Rgba8Unorm,
                        1,
                        gMaps[ATLASES]) == true &&
           IsAccepted(rhi::CreateTexture(gDevice, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba16Float, true}, {}, gTarget),
                      Failure::Texture) == true &&
           IsAccepted(rhi::CreateTexture(gDevice, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba8Unorm, true}, {}, gOutput),
                      Failure::Texture) == true;
}

/// A profile that cannot blend layers must refuse the material instead of drawing another one.
[[nodiscard]] bool IsUnsupportedMaterialRejected() noexcept
{
    rr::LitMaterialDescription description = MakeMaterial(gTerrain, gMaps, gCluster, rr::MaterialDebugView::None);
    description.Surface.Alpha = rr::MaterialAlpha::Masked;
    rr::MaterialVersion material;
    rr::LightSelection selected;
    gLastStatus = gRenderer.CreateLitMaterial(gProgram, description, material, selected);
    return gLastStatus == Status::Unsupported;
}

[[nodiscard]] bool TryCreateFace() noexcept
{
    const FaceMesh vertices = MakeFaceMesh(gFace);
    rr::MeshDescription geometry{vertices.Positions.GetData(),
                                 vertices.Positions.GetSize(),
                                 vertices.Indices.GetData(),
                                 vertices.Indices.GetSize()};
    geometry.Normals = vertices.Normals.GetData();
    geometry.Texcoords = vertices.Uvs.GetData();
    rr::LightSelection selected;
    return IsAccepted(gRenderer.CreateMesh(geometry, gMesh), Failure::View) == true &&
           IsAccepted(gRenderer.CreateLitMaterial(gProgram,
                                                  MakeMaterial(gTerrain, gMaps, gCluster, VIEWS[gViewIndex]),
                                                  gMaterial,
                                                  selected),
                      Failure::Material) == true;
}

[[nodiscard]] bool TryPrepareView() noexcept
{
    rr::SceneItem item;
    item.Geometry = gMesh;
    item.Surface = gMaterial;
    item.SourceId = 1;
    rr::ViewReport report;
    return IsAccepted(gRenderer.CreateSnapshot(&item, 1, gSnapshot), Failure::View) == true &&
           IsAccepted(gRenderer.PrepareView(gSnapshot, MakeFaceView(gFace), gView, report), Failure::View) == true;
}

/// Draws the prepared view, encodes it once into the 8-bit output and requests its bytes. False waits or stops.
[[nodiscard]] bool TryDraw() noexcept
{
    const rhi::DeviceStatus begin = rhi::BeginFrame(gDevice, gSurface);
    if (begin == rhi::DeviceStatus::Skipped)
    {
        return false;
    }
    if (begin != rhi::DeviceStatus::Ready)
    {
        Stop(Failure::Frame);
        return false;
    }
    rhi::RasterPassDescription scenePass;
    scenePass.Color = gTarget;
    rhi::RasterPassDescription outputPass;
    outputPass.Color = gOutput;
    outputPass.ColorLoad = rhi::RasterLoad::Clear;
    const Status drawn = gRenderer.DrawView(gView, scenePass);
    const Status presented = gRenderer.DrawLightingPresentation(gPresentation, outputPass);
    const rhi::DeviceStatus ended = rhi::EndFrame(gDevice);
    gLastStatus = drawn != Status::Ready ? drawn : presented;
    if (gLastStatus != Status::Ready || ended != rhi::DeviceStatus::Ready)
    {
        Stop(Failure::Frame);
        return false;
    }
    gLastStatus = rhi::RequestTextureReadback(gDevice, gOutput, {0, 0, 0, WIDTH, HEIGHT}, ROW_BYTES, gReadback);
    if (gLastStatus != Status::Pending)
    {
        Stop(Failure::Readback);
        return false;
    }
    return true;
}

/// Compares the image, then releases the view and selects the next one.
void FinishImage() noexcept
{
    Array<uint8> image;
    if (image.TryResize(IMAGE_BYTES) == false ||
        rhi::CopyReadback(gDevice, gReadback, image.GetData(), image.GetSize()) != Status::Ready ||
        rhi::Release(gDevice, gReadback) != Status::Ready)
    {
        Stop(Failure::Readback);
        return;
    }
    const rr::MaterialDebugView view = VIEWS[gViewIndex];
    const FaceComparison comparison = CompareFace(gTerrain, gFace, view, image);
    gLargest[gViewIndex] = math::Max(gLargest[gViewIndex], comparison.Largest);
    if (comparison.Largest > GetTolerance(view) || comparison.HasVariation == false)
    {
        Stop(Failure::Image);
        return;
    }
    ++gCompared;
    if (gRenderer.Release(gView) != Status::Ready || gRenderer.Release(gSnapshot) != Status::Ready ||
        gRenderer.Release(gMaterial) != Status::Ready || gRenderer.Release(gMesh) != Status::Ready)
    {
        Stop(Failure::View);
        return;
    }
    ++gViewIndex;
    if (gViewIndex == VIEWS.GetSize())
    {
        gViewIndex = 0;
        ++gCase;
    }
    if (gCase == CASE_COUNT)
    {
        Stop(Failure::None);
        return;
    }
    gStage = Stage::CreateFace;
}

/// Runs the renderer's own asynchronous setup. Returns false while it waits or after it stopped.
[[nodiscard]] bool TryAdvanceSetup() noexcept
{
    if (gStage == Stage::Initialize)
    {
        // A browser canvas has no extent until the first target is set, and frames are skipped without one.
        if (rhi::SetFrameTarget(gDevice, gSurface, {WIDTH, HEIGHT, 0, 0, 0, 1}) != rhi::DeviceStatus::Ready)
        {
            Stop(Failure::Frame);
            return false;
        }
        rhi::RasterCapabilities capabilities;
        if (rhi::GetRasterCapabilities(gDevice, capabilities) != Status::Ready || capabilities.HdrColor == false)
        {
            Stop(Failure::Hdr);
            return false;
        }
        if (IsAccepted(
                gRenderer.Initialize(gDevice, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()),
                Failure::Renderer) == false)
        {
            return false;
        }
        gStage = Stage::InitializeViews;
    }
    if (gStage == Stage::InitializeViews)
    {
        if (IsReady(gRenderer.Poll(), Failure::Renderer) == false ||
            IsAccepted(gRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                                 shaders::renderer_composite::Fragment()),
                       Failure::Renderer) == false)
        {
            return false;
        }
        gStage = Stage::InitializeLighting;
    }
    if (gStage == Stage::InitializeLighting)
    {
        if (IsReady(gRenderer.PollViews(), Failure::Renderer) == false ||
            IsAccepted(gRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                                    shaders::renderer_output::Fragment(),
                                                    shaders::renderer_shadow::Fragment()),
                       Failure::Renderer) == false)
        {
            return false;
        }
        gStage = Stage::CompileMaterial;
    }
    if (gStage == Stage::CompileMaterial)
    {
        if (IsReady(gRenderer.PollLighting(), Failure::Renderer) == false ||
            IsAccepted(gRenderer.PrewarmLitProgram(shaders::renderer_clustered_authored_debug::Vertex(),
                                                   shaders::renderer_clustered_authored_debug::Fragment(),
                                                   shaders::renderer_clustered_authored_debug_shadow::Fragment(),
                                                   gProgram),
                       Failure::Material) == false)
        {
            return false;
        }
        gStage = Stage::CreateTextures;
    }
    if (gStage == Stage::CreateTextures)
    {
        if (IsReady(gRenderer.GetStatus(gProgram), Failure::Material) == false || TryCreateTextures() == false)
        {
            return false;
        }
        gStage = Stage::PreparePresentation;
    }
    return true;
}

[[nodiscard]] bool AreTexturesReady() noexcept
{
    for (const rhi::TextureHandle map : gMaps)
    {
        if (IsReady(rhi::GetStatus(gDevice, map), Failure::Texture) == false)
        {
            return false;
        }
    }
    return IsReady(rhi::GetStatus(gDevice, gTarget), Failure::Texture) == true &&
           IsReady(rhi::GetStatus(gDevice, gOutput), Failure::Texture) == true;
}

void Advance() noexcept
{
    if (TryAdvanceSetup() == false)
    {
        return;
    }
    if (gStage == Stage::PreparePresentation)
    {
        if (AreTexturesReady() == false)
        {
            return;
        }
        if (IsUnsupportedMaterialRejected() == false)
        {
            Stop(Failure::Rejection);
            return;
        }
        rr::ViewMapping mapping;
        gLastStatus = rr::ResolveViewMapping({static_cast<float32>(WIDTH), static_cast<float32>(HEIGHT)},
                                             {0, 0, WIDTH, HEIGHT},
                                             WIDTH,
                                             HEIGHT,
                                             mapping);
        // Debug views undo this curve, so the captured bytes are the authored display values.
        rr::LightingOutput output;
        output.Curve = rr::ToneCurve::PbrNeutral;
        output.Encode = true;
        if (gLastStatus != Status::Ready ||
            IsAccepted(gRenderer.PrepareLightingPresentation(gTarget, mapping, output, gPresentation),
                       Failure::Renderer) == false)
        {
            if (isDone == false)
            {
                Stop(Failure::Renderer);
            }
            return;
        }
        gStage = Stage::CreateFace;
    }
    if (gStage == Stage::CreateFace)
    {
        SelectCase(gCase);
        if (TryCreateFace() == false)
        {
            return;
        }
        gStage = Stage::PrepareView;
    }
    if (gStage == Stage::PrepareView)
    {
        if (IsReady(gRenderer.GetStatus(gPresentation), Failure::Renderer) == false ||
            IsReady(gRenderer.GetStatus(gMesh), Failure::View) == false ||
            IsReady(gRenderer.GetStatus(gMaterial), Failure::Material) == false || TryPrepareView() == false)
        {
            return;
        }
        gStage = Stage::Draw;
    }
    if (gStage == Stage::Draw)
    {
        if (IsReady(gRenderer.GetStatus(gView), Failure::View) == false || TryDraw() == false)
        {
            return;
        }
        gStage = Stage::Read;
    }
    if (gStage == Stage::Read && IsReady(rhi::PollLifetime(gDevice), Failure::Readback) == true &&
        IsReady(rhi::GetStatus(gDevice, gReadback), Failure::Readback) == true)
    {
        FinishImage();
    }
}

void Tick() noexcept
{
    if (isDone == true)
    {
        return;
    }
    rhi::DeviceInfo info;
    const rhi::DeviceStatus device = rhi::GetDeviceInfo(gDevice, info);
    if (device == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready)
    {
        Stop(Failure::Device);
        return;
    }
    Advance();
    if (isDone == false)
    {
        Report(0, Failure::None);
    }
}
} // namespace

int main()
{
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    rhi::WindowInfo window;
    window.Width = WIDTH;
    window.Height = HEIGHT;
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
#endif
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.RequiredProfile.Raster.MinBindings = rr::CLUSTERED_AUTHORED_BINDING_COUNT;
    const int32 selection = ReadSelection();
    description.Selection = selection == 1   ? rhi::BackendSelection::WebGPU
                            : selection == 2 ? rhi::BackendSelection::WebGL2
                                             : rhi::BackendSelection::Auto;
    const rhi::DeviceStatus created = rhi::CreateDevice({}, window, description, gDevice, gSurface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        Stop(Failure::Device);
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    // A stall deadline: it rearms whenever an image completes, so the CPU oracle cannot trip it.
    constexpr uint64 STALL_NANOSECONDS = 60 * time::NANOSECONDS_PER_SECOND;
    uint64 progressed = time::NowTicks();
    usize compared = 0;
    while (isDone == false && time::NowTicks() - progressed < STALL_NANOSECONDS)
    {
        Tick();
        if (gCompared != compared)
        {
            compared = gCompared;
            progressed = time::NowTicks();
        }
    }
    if (isDone == false)
    {
        Stop(Failure::Frame);
    }
#endif
    return hasFailed == true ? 1 : 0;
}
