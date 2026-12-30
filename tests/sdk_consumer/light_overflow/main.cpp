// Draw an Editor-saved World whose lights overflow a cluster cell with the installed SDK, once with clustered lights
// and once with the full light list, and require the same pixels. See docs/architecture/renderer-systems.md.
#include "player_device.h"
#include "player_renderer.h"
#include "player_scene.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <new>
#include <string_view>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace first_person;
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;

LUDUS_DEFINE_LOG_CATEGORY(LOG_OVERFLOW, "LightOverflow");

constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 480;
constexpr usize FRAME_BYTES = static_cast<usize>(WIDTH) * HEIGHT * sizeof(uint32);
constexpr const char* CLUSTERED = "clustered";
constexpr const char* FULL_LIST = "full-list";

bool ReadFile(filesystem::Directory& inoutDirectory,
              std::string_view name,
              usize limit,
              Array<uint8>& outBytes) noexcept
{
    filesystem::File file;
    if (inoutDirectory.OpenRead(name, file).Succeeded() == false || file.Size() == 0 || file.Size() > limit ||
        outBytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "Cannot read {}.", name);
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {outBytes.GetData(), outBytes.GetSize()});
    return read.Outcome.Succeeded() == true && read.BytesRead == outBytes.GetSize();
}

/// Look down at the crowded lights over the middle of the saved World's floor.
bool TryMakeView(const PlayableSnapshot& snapshot, renderer::ViewDescription& outView) noexcept
{
    constexpr math::Vector3 EYE_WORLD{5, 4, 6};
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 1000;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    renderer::ViewDescription view;
    if (math::TryLookAt(EYE_WORLD, {}, {0, 1, 0}, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(snapshot.Scene.VerticalFov,
                                     static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success ||
        math::TryNormalize(-EYE_WORLD, view.CameraForward) != math::MathStatus::Success)
    {
        return false;
    }
    view.CameraPosition = EYE_WORLD;
    view.Depth = renderer::DepthConvention::ReverseZ;
    view.Atmosphere = snapshot.Atmosphere;
    view.WorldToClip = viewToClip * worldToView;
    outView = view;
    return true;
}

/// Draw one variant and write its frame.rgba and timings.json into an existing empty directory.
bool Draw(const PlayerScene& scene,
          const renderer::ViewDescription& view,
          BorrowedView<const uint8> package,
          rhi::DeviceHandle device,
          rhi::SurfaceHandle surface,
          std::string_view destination) noexcept
{
    PlayerRenderer player;
    core::UniquePtr<renderer::RenderGraphPackage> graph;
    graph.Reset(new (std::nothrow) renderer::RenderGraphPackage);
    if (graph.Get() == nullptr || graph->Decode(package) != renderer::RenderGraphPackageStatus::Ready ||
        player.UseCookedGraph(Move(graph)) == false)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "The cooked Raster graph does not load without a migration.");
        return false;
    }
    if (player.Open(device) == false || player.Resize(WIDTH, HEIGHT) == false)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "The Raster graph did not become ready.");
        return false;
    }
    const rhi::RasterStatus status = player.Update(scene, view, 1);
    if (status != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "Scene update failed ({}).", static_cast<uint32>(status));
        return false;
    }
    const uint32 overflowCells = player.GetReport().Resources.OverflowClusters;
    LUDUS_LOG_INFO(LOG_OVERFLOW, "{}: {} overflowing cells", destination, overflowCells);
    if (view.DirectLighting == false && overflowCells == 0)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "The World must overflow at least one cell.");
        return false;
    }
    return player.MeasureRaster(surface, destination);
}

/// Every channel of the two frames agrees within one display code, and the frame is not blank.
bool AreFramesEqual(const Array<uint8>& clustered, const Array<uint8>& fullList) noexcept
{
    if (clustered.GetSize() != FRAME_BYTES || fullList.GetSize() != FRAME_BYTES)
    {
        return false;
    }
    usize differing = 0;
    bool hasContrast = false;
    for (usize index = 0; index < FRAME_BYTES; ++index)
    {
        const int32 difference = static_cast<int32>(clustered[index]) - static_cast<int32>(fullList[index]);
        differing += difference > 1 || difference < -1 ? 1U : 0U;
        hasContrast = hasContrast == true || clustered[index] != clustered[index % sizeof(uint32)];
    }
    LUDUS_LOG_INFO(LOG_OVERFLOW, "{} of {} channels differ by more than one code", differing, FRAME_BYTES);
    return differing == 0 && hasContrast == true;
}

bool Run(const char* world, const char* packageDirectory, const char* package, const char* output) noexcept
{
    filesystem::Directory worldDirectory;
    filesystem::Directory graphDirectory;
    filesystem::Directory outputDirectory;
    Array<uint8> worldBytes;
    Array<uint8> graphBytes;
    PlayableSnapshot snapshot;
    renderer::ViewDescription view;
    PlayerScene scene;
    if (worldDirectory.Open(world).Succeeded() == false || graphDirectory.Open(packageDirectory).Succeeded() == false ||
        outputDirectory.Open(output).Succeeded() == false ||
        ReadFile(worldDirectory, "world.luplay", MAX_PLAYABLE_SNAPSHOT_BYTES, worldBytes) == false ||
        ReadFile(graphDirectory, package, content::render_graph_format::MAX_PACKAGE_BYTES, graphBytes) == false ||
        DecodePlayableSnapshot(worldBytes.AsView(), snapshot) == false || TryMakeView(snapshot, view) == false ||
        scene.Build(snapshot) == false)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "Check the Play package, cooked graph and output directory.");
        return false;
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description = MakePlayerDeviceDescription();
    description.EnableGpuTiming = true;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_OVERFLOW, "[capability-unavailable:portable-raster] No raster adapter.");
        return false;
    }
    bool isDrawn = Draw(scene, view, graphBytes.AsView(), device, surface, CLUSTERED);
    view.DirectLighting = true;
    isDrawn = isDrawn == true && Draw(scene, view, graphBytes.AsView(), device, surface, FULL_LIST) == true;
    rhi::Shutdown();
    Array<uint8> clustered;
    Array<uint8> fullList;
    return isDrawn == true && ReadFile(outputDirectory, "clustered/frame.rgba", FRAME_BYTES, clustered) == true &&
           ReadFile(outputDirectory, "full-list/frame.rgba", FRAME_BYTES, fullList) == true &&
           AreFramesEqual(clustered, fullList) == true;
}
} // namespace

int main(int argc, char** argv)
{
    // <World directory> <graph directory> <graph.lurgrt>. Run it in a directory that holds empty `clustered` and
    // `full-list` directories.
    constexpr int ARGUMENTS = 4;
    if (argc != ARGUMENTS)
    {
        return 2;
    }
    logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    logging::LogSystem::Initialize(config);
    const bool hasPassed = Run(argv[1], argv[2], argv[3], ".");
    logging::LogSystem::Shutdown();
    return hasPassed == true ? 0 : 1;
}
