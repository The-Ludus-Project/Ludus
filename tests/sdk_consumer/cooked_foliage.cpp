// Mounts a World's cooked scene with the installed SDK and proves that its painted foliage is the set of plants the
// Editor exported: the placement count and digest of cooked_foliage/foliage.json, then one image of the mounted stands.
// The same source runs natively and in a browser. An Editor test cooks the World again and compares it with the scene
// here. See docs/architecture/foliage.md#check-a-cooked-scene-against-its-world.
#include <ludus/content/foliage_format/limits.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/runtime/resources/scene.h>

#include <cstdio>
#include <string_view>

#include "renderer_composite.h"
#include "renderer_flat.h"

#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/platform/base/window.h>
#endif

namespace
{
using namespace ludus::foundation;
namespace foliage_pages = ludus::content::foliage_pages;
namespace resources = ludus::resources;
namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;

/// Rows of 2,048 bytes meet the readback alignment without padding.
constexpr uint32 IMAGE_WIDTH = 512;
constexpr uint32 IMAGE_HEIGHT = 384;
/// The image reads back in bands of 256 KiB, the largest transfer slice.
constexpr uint32 BAND_ROWS = 128;
constexpr usize BAND_COUNT = IMAGE_HEIGHT / BAND_ROWS;
constexpr usize PIXEL_BYTES = 4;
constexpr usize ROW_BYTES = usize{IMAGE_WIDTH} * PIXEL_BYTES;
constexpr usize MAX_STAND_BYTES = usize{16} * 1024 * 1024;
constexpr math::Vector3 EYE_WORLD{0, 24, 26};
constexpr math::Vector3 TARGET_WORLD{0, 0, 2};
constexpr float32 VERTICAL_FIELD_OF_VIEW_RADIANS = 0.8F;
constexpr float32 NEAR_METRES = 0.1F;
constexpr float32 FAR_METRES = 100;
constexpr math::Vector4 GROUND_COLOR{0.42F, 0.36F, 0.26F, 1};
constexpr usize PLANT_COLOR_COUNT = 3;
/// By material, in the order the Editor cooks this World's plants: bark, needles, grass blades.
constexpr StaticArray<math::Vector4, PLANT_COLOR_COUNT> PLANT_COLORS{
    {{0.24F, 0.13F, 0.07F, 1}, {0.1F, 0.4F, 0.16F, 1}, {0.55F, 0.75F, 0.2F, 1}}};

enum class Stage : uint8
{
    Mount,
    Initialize,
    InitializeViews,
    Meshes,
    Draw,
    Read,
};

rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
rr::Renderer gRenderer;
resources::SceneDefinition gScene;
Array<SharedPtr<const rr::FoliageStand>> gStands;
Array<rr::Mesh> gMeshes;
rr::Snapshot gSnapshot;
rr::PreparedView gView;
rhi::TextureHandle gTarget;
StaticArray<rhi::ReadbackTicket, BAND_COUNT> gReadbacks{};
Stage gStage = Stage::Mount;
uint32 gPlacements = 0;
bool isDone = false;
bool hasFailed = false;

#if defined(LUDUS_PLATFORM_WEB)
constexpr const char* SCENE_PATH = "/foliage.luscn";
core::UniquePtr<ludus::platform::Window> gWindow;
// clang-format off
EM_JS(int32, ReadSelection, (), { const b = new URL(location.href).searchParams.get('backend'); return b === 'webgpu' ? 1 : b === 'webgl2' ? 2 : 0; });
EM_JS(void, ReportState, (int32 hasFailed, int32 placements, int32 backend, const char* message), {
    const node = document.querySelector('#status');
    node.dataset.placements = placements; node.dataset.backend = backend;
    node.dataset.state = hasFailed ? 'failed' : 'passed'; node.textContent = UTF8ToString(message);
});
EM_JS(void, ShowImage, (const uint8* pixels, int32 width, int32 height), {
    const bytes = new Uint8ClampedArray(HEAPU8.slice(pixels, pixels + width * height * 4));
    document.querySelector('#image').getContext('2d').putImageData(new ImageData(bytes, width, height), 0, 0);
});
// clang-format on
#else
const char* gImagePathOrNull = nullptr;
constexpr const char* SCENE_PATH = LUDUS_COOKED_FOLIAGE_SCENE;
int32 ReadSelection() noexcept
{
    return 0;
}
void ReportState(int32, int32, int32, const char*) noexcept {}
/// Write a portable pixmap for the review evidence.
void ShowImage(const uint8* pixels, int32 width, int32 height) noexcept
{
    std::FILE* fileOrNull = gImagePathOrNull == nullptr ? nullptr : std::fopen(gImagePathOrNull, "wb");
    if (fileOrNull == nullptr)
    {
        return;
    }
    static_cast<void>(std::fprintf(fileOrNull, "P6\n%d %d\n255\n", width, height));
    for (usize pixel = 0; pixel < static_cast<usize>(width) * static_cast<usize>(height); ++pixel)
    {
        static_cast<void>(std::fwrite(pixels + pixel * PIXEL_BYTES, 1, PIXEL_BYTES - 1, fileOrNull));
    }
    static_cast<void>(std::fclose(fileOrNull));
}
#endif

void Stop(const char* problemOrNull) noexcept
{
    hasFailed = problemOrNull != nullptr;
    isDone = true;
    rhi::DeviceInfo info;
    static_cast<void>(rhi::GetDeviceInfo(gDevice, info));
    const char* message = hasFailed == true ? problemOrNull : "cooked foliage matches its export manifest";
    std::printf("Cooked foliage passed %s; placements %u; %s\n",
                hasFailed == true ? "false" : "true",
                static_cast<unsigned>(gPlacements),
                message);
    ReportState(hasFailed == true ? 1 : 0,
                static_cast<int32>(gPlacements),
                static_cast<int32>(info.Startup.SelectedBackend),
                message);
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
    gRenderer.Reset();
    rhi::Shutdown();
}

[[nodiscard]] bool ReadSceneFile(Array<uint8>& outBytes) noexcept
{
    std::FILE* fileOrNull = std::fopen(SCENE_PATH, "rb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    bool isRead = std::fseek(fileOrNull, 0, SEEK_END) == 0;
    const long size = std::ftell(fileOrNull);
    isRead = isRead == true && size > 0 && std::fseek(fileOrNull, 0, SEEK_SET) == 0 &&
             outBytes.TryResize(static_cast<usize>(size), 0) == true &&
             std::fread(outBytes.GetData(), 1, outBytes.GetSize(), fileOrNull) == outBytes.GetSize();
    static_cast<void>(std::fclose(fileOrNull));
    return isRead;
}

/// Compare the page set's records after its header with the manifest, digit by digit.
[[nodiscard]] bool HasExpectedDigest(const Array<uint8>& pages) noexcept
{
    constexpr std::string_view EXPECTED{LUDUS_COOKED_FOLIAGE_SHA256};
    constexpr std::string_view DIGITS{"0123456789abcdef"};
    constexpr uint32 HIGH_DIGIT_SHIFT = 4;
    constexpr uint32 LOW_DIGIT_MASK = 0xF;
    constexpr usize HEADER_BYTES = ludus::content::foliage_format::HEADER_BYTES;
    if (pages.GetSize() < HEADER_BYTES)
    {
        return false;
    }
    const Sha256Digest digest = ComputeSha256({pages.GetData() + HEADER_BYTES, pages.GetSize() - HEADER_BYTES});
    usize digit = 0;
    for (const uint8 byte : digest.Bytes)
    {
        if (digit + 1 >= EXPECTED.size() || EXPECTED[digit] != DIGITS[byte >> HIGH_DIGIT_SHIFT] ||
            EXPECTED[digit + 1] != DIGITS[byte & LOW_DIGIT_MASK])
        {
            return false;
        }
        digit += 2;
    }
    return digit == EXPECTED.size();
}

/// Extract one stand per species variant. Every plant of the page set must reach exactly one of them.
[[nodiscard]] bool ExtractStands(const foliage_pages::FoliagePageSetView& pages) noexcept
{
    const resources::SceneFoliageSet& set = gScene.FoliageSets[0];
    if (gStands.TryResize(gScene.FoliageParts.GetSize()) == false)
    {
        return false;
    }
    uint32 extracted = 0;
    for (usize index = 0; index < gScene.FoliageParts.GetSize(); ++index)
    {
        const resources::SceneFoliagePart& part = gScene.FoliageParts[index];
        bool isShared = false;
        for (usize previous = 0; previous < index && isShared == false; ++previous)
        {
            const resources::SceneFoliagePart& other = gScene.FoliageParts[previous];
            isShared = other.SpeciesKey == part.SpeciesKey && other.Variant == part.Variant;
            if (isShared == true)
            {
                gStands[index] = gStands[previous];
            }
        }
        if (isShared == true)
        {
            continue;
        }
        const rr::FoliageExtraction extraction =
        {
            .SpeciesKey = part.SpeciesKey,
            .Variant = static_cast<uint16>(part.Variant),
            .SampleMetres = set.SampleMetres,
            .OriginWorld = set.OriginWorld,
            .MaximumBytes = MAX_STAND_BYTES,
            .MaximumPages = ludus::content::foliage_format::MAX_PAGES,
            .IsCosmetic = false,
        };
        rr::FoliageResidency residency;
        if (rr::ExtractFoliage(pages, extraction, gStands[index], residency) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        extracted += residency.Placements;
    }
    return extracted == gPlacements;
}

/// @return Null when the mounted scene carries exactly the exported plants, else the problem.
[[nodiscard]] const char* MountSceneOrNull() noexcept
{
    Array<uint8> bytes;
    if (ReadSceneFile(bytes) == false)
    {
        return "the cooked scene file cannot be read";
    }
    if (resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), gScene) != resources::Status::Ok ||
        gScene.FoliageSets.GetSize() != 1)
    {
        return "the cooked scene does not decode with one foliage set";
    }
    const resources::SceneFoliageSet& set = gScene.FoliageSets[0];
    foliage_pages::FoliagePageSetView pages;
    foliage_pages::FoliagePageDiagnostic diagnostic;
    if (foliage_pages::ReadFoliagePageSet(set.Pages.AsView(),
                                          { .DomainId = set.DomainId, .TerrainRevision = set.TerrainRevision },
                                          {},
                                          pages,
                                          diagnostic) != foliage_pages::FoliagePageStatus::Ok)
    {
        return "the foliage page set does not match its terrain";
    }
    gPlacements = pages.GetPlacementCount();
    if (gPlacements != LUDUS_COOKED_FOLIAGE_PLACEMENTS || HasExpectedDigest(set.Pages) == false)
    {
        return "the mounted plants differ from the export manifest";
    }
    return ExtractStands(pages) == true ? nullptr : "the stands do not hold every plant";
}

[[nodiscard]] bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}

/// @return Whether to continue this tick. A failure stops the program.
[[nodiscard]] bool IsReady(rhi::RasterStatus status, const char* problem) noexcept
{
    if (status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::NotReady)
    {
        return false;
    }
    if (status != rhi::RasterStatus::Ready)
    {
        Stop(problem);
        return false;
    }
    return true;
}

[[nodiscard]] bool CreateMeshes() noexcept
{
    for (const resources::SceneMesh& source : gScene.Meshes)
    {
        rr::MeshDescription description;
        description.Positions = source.Positions.GetData();
        description.VertexCount = source.Positions.GetSize();
        description.Indices = source.Indices.GetData();
        description.IndexCount = source.Indices.GetSize();
        rr::Mesh mesh;
        if (IsAccepted(gRenderer.CreateMesh(description, mesh)) == false || gMeshes.TryAdd(mesh) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool PrepareView() noexcept
{
    Array<rr::SceneItem> items;
    for (const resources::SceneObject& object : gScene.Objects)
    {
        rr::SceneItem item;
        item.Geometry = gMeshes[object.Mesh];
        item.Transform = object.Transform;
        item.Material.Color = GROUND_COLOR;
        item.SourceId = items.GetSize() + 1;
        if (items.TryAdd(item) == false)
        {
            return false;
        }
    }
    for (usize index = 0; index < gScene.FoliageParts.GetSize(); ++index)
    {
        rr::SceneItem item;
        item.Geometry = gMeshes[gScene.FoliageParts[index].Mesh];
        item.Material.Color = PLANT_COLORS[(gScene.FoliageParts[index].Material - gScene.FoliageParts[0].Material) %
                                           PLANT_COLORS.GetSize()];
        item.SourceId = items.GetSize() + 1;
        item.FoliageOrNull = gStands[index];
        if (items.TryAdd(item) == false)
        {
            return false;
        }
    }
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    rr::ViewDescription camera;
    camera.Depth = rr::DepthConvention::ReverseZ;
    camera.CameraPosition = EYE_WORLD;
    rr::ViewReport report;
    if (math::TryLookAt(EYE_WORLD, TARGET_WORLD, {0, 1, 0}, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(VERTICAL_FIELD_OF_VIEW_RADIANS,
                                     static_cast<float32>(IMAGE_WIDTH) / static_cast<float32>(IMAGE_HEIGHT),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    camera.WorldToClip = viewToClip * worldToView;
    return gRenderer.CreateSnapshot(items.GetData(), items.GetSize(), gSnapshot) == rhi::RasterStatus::Ready &&
           IsAccepted(gRenderer.PrepareView(gSnapshot, camera, gView, report)) == true;
}

void Draw() noexcept
{
    if (IsReady(gRenderer.GetStatus(gView), "the view cannot be prepared") == false ||
        IsReady(rhi::GetStatus(gDevice, gTarget), "the image target cannot be created") == false)
    {
        return;
    }
    if (rhi::SetFrameTarget(gDevice, gSurface, {IMAGE_WIDTH, IMAGE_HEIGHT, 0, 0, 0, 1}) != rhi::DeviceStatus::Ready)
    {
        Stop("the frame target is unavailable");
        return;
    }
    const rhi::DeviceStatus begun = rhi::BeginFrame(gDevice, gSurface);
    if (begun == rhi::DeviceStatus::Skipped)
    {
        return;
    }
    if (begun != rhi::DeviceStatus::Ready)
    {
        Stop("the frame cannot begin");
        return;
    }
    const rhi::RasterStatus drawn = gRenderer.DrawView(gView, { .Color = gTarget, .ClearDepth = 0 });
    if (rhi::EndFrame(gDevice) != rhi::DeviceStatus::Ready || drawn != rhi::RasterStatus::Ready)
    {
        Stop("the mounted scene cannot be drawn");
        return;
    }
    for (usize band = 0; band < BAND_COUNT; ++band)
    {
        const uint32 firstRow = static_cast<uint32>(band) * BAND_ROWS;
        if (rhi::RequestTextureReadback(gDevice,
                                        gTarget,
                                        {0, 0, firstRow, IMAGE_WIDTH, BAND_ROWS},
                                        ROW_BYTES,
                                        gReadbacks[band]) != rhi::RasterStatus::Pending)
        {
            Stop("the image cannot be read back");
            return;
        }
    }
    gStage = Stage::Read;
}

void ReadImage() noexcept
{
    for (const rhi::ReadbackTicket& readback : gReadbacks)
    {
        if (IsReady(rhi::GetStatus(gDevice, readback), "the image cannot be read back") == false)
        {
            return;
        }
    }
    constexpr usize BAND_BYTES = ROW_BYTES * BAND_ROWS;
    Array<uint8> pixels;
    bool isCopied = pixels.TryResize(ROW_BYTES * IMAGE_HEIGHT, 0);
    for (usize band = 0; band < BAND_COUNT && isCopied == true; ++band)
    {
        isCopied = rhi::CopyReadback(gDevice, gReadbacks[band], pixels.GetData() + band * BAND_BYTES, BAND_BYTES) ==
                   rhi::RasterStatus::Ready;
    }
    if (isCopied == false)
    {
        Stop("the image cannot be copied");
        return;
    }
    ShowImage(pixels.GetData(), static_cast<int32>(IMAGE_WIDTH), static_cast<int32>(IMAGE_HEIGHT));
    usize greenPixels = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); pixel += PIXEL_BYTES)
    {
        greenPixels += pixels[pixel + 1] > pixels[pixel] && pixels[pixel + 1] > pixels[pixel + 2] ? 1U : 0U;
    }
    Stop(greenPixels == 0 ? "no plant is visible" : nullptr);
}

void Tick() noexcept
{
    rhi::DeviceInfo info;
    if (isDone == true)
    {
        return;
    }
    const rhi::DeviceStatus device = rhi::GetDeviceInfo(gDevice, info);
    if (device == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready)
    {
        Stop("the device is unavailable");
        return;
    }
    if (gStage == Stage::Mount)
    {
        const char* problemOrNull = MountSceneOrNull();
        rr::Limits limits;
        limits.Meshes = static_cast<uint32>(gScene.Meshes.GetSize());
        if (problemOrNull != nullptr ||
            IsAccepted(gRenderer.Initialize(gDevice,
                                            ludus::shaders::renderer_flat::Vertex(),
                                            ludus::shaders::renderer_flat::Fragment(),
                                            limits)) == false ||
            IsAccepted(rhi::CreateTexture(gDevice,
                                          {IMAGE_WIDTH, IMAGE_HEIGHT, rhi::RasterFormat::Rgba8Unorm, true},
                                          {},
                                          gTarget)) == false)
        {
            Stop(problemOrNull != nullptr ? problemOrNull : "the renderer cannot start");
            return;
        }
        gStage = Stage::Initialize;
    }
    if (gStage == Stage::Initialize)
    {
        if (IsReady(gRenderer.Poll(), "the renderer cannot start") == false)
        {
            return;
        }
        if (IsAccepted(gRenderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                                 ludus::shaders::renderer_composite::Fragment())) == false)
        {
            Stop("offscreen views are unavailable");
            return;
        }
        gStage = Stage::InitializeViews;
    }
    if (gStage == Stage::InitializeViews)
    {
        if (IsReady(gRenderer.PollViews(), "offscreen views are unavailable") == false)
        {
            return;
        }
        if (CreateMeshes() == false)
        {
            Stop("a cooked mesh is refused");
            return;
        }
        gStage = Stage::Meshes;
    }
    if (gStage == Stage::Meshes)
    {
        for (const rr::Mesh& mesh : gMeshes)
        {
            if (IsReady(gRenderer.GetStatus(mesh), "a cooked mesh cannot be uploaded") == false)
            {
                return;
            }
        }
        if (PrepareView() == false)
        {
            Stop("the view cannot be prepared");
            return;
        }
        gStage = Stage::Draw;
    }
    if (gStage == Stage::Draw)
    {
        Draw();
    }
    else if (gStage == Stage::Read)
    {
        ReadImage();
    }
}
} // namespace

/// @param values An optional path receives the native image as a portable pixmap. The browser page shows the image.
int main([[maybe_unused]] int count, [[maybe_unused]] char** values)
{
    rhi::WindowInfo window;
    window.Width = IMAGE_WIDTH;
    window.Height = IMAGE_HEIGHT;
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.Width = IMAGE_WIDTH;
    settings.Height = IMAGE_HEIGHT;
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
    const int32 selection = ReadSelection();
    description.Selection = selection == 1   ? rhi::BackendSelection::WebGPU
                            : selection == 2 ? rhi::BackendSelection::WebGL2
                                             : rhi::BackendSelection::Auto;
    const rhi::DeviceStatus created = rhi::CreateDevice({}, window, description, gDevice, gSurface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        Stop("the device is unavailable");
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    gImagePathOrNull = count > 1 ? values[1] : nullptr;
    constexpr uint64 NATIVE_DEADLINE_SECONDS = 60;
    const uint64 started = time::NowTicks();
    while (isDone == false && time::NowTicks() - started < NATIVE_DEADLINE_SECONDS * time::NANOSECONDS_PER_SECOND)
    {
        Tick();
    }
    if (isDone == false)
    {
        Stop("the scene did not draw in time");
    }
#endif
    return hasFailed == true ? 1 : 0;
}
