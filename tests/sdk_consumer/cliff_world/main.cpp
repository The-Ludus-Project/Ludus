#include "../rain_world/rain_route.h"
#include "player_device.h"
#include "player_renderer.h"
#include "player_scene.h"
#include "player_view.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/base/window.h>

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <string_view>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace first_person;
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;

LUDUS_DEFINE_LOG_CATEGORY(LOG_CLIFF, "CliffWorld");

/// Read a window extent from 1 to 4096.
bool TryParseExtent(std::string_view text, uint32& outExtent) noexcept
{
    constexpr uint32 MAXIMUM = 4096;
    constexpr uint32 RADIX = 10;
    uint32 value = 0;
    for (const char digit : text)
    {
        if (digit < '0' || digit > '9' || value > MAXIMUM)
        {
            return false;
        }
        value = value * RADIX + static_cast<uint32>(digit - '0');
    }
    if (value == 0 || value > MAXIMUM)
    {
        return false;
    }
    outExtent = value;
    return true;
}

bool UseRainGraph(filesystem::Directory& inoutDirectory, PlayerRenderer& inoutPlayer) noexcept
{
    filesystem::File file;
    Array<uint8> bytes;
    if (inoutDirectory.OpenRead("linear.lurgrt", file).Succeeded() == false || file.Size() == 0 ||
        file.Size() > content::render_graph_format::MAX_PACKAGE_BYTES ||
        bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    core::UniquePtr<renderer::RenderGraphPackage> package;
    package.Reset(new (std::nothrow) renderer::RenderGraphPackage);
    return read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize() && package.Get() != nullptr &&
           package->Decode(bytes.AsView()) == renderer::RenderGraphPackageStatus::Ready &&
           inoutPlayer.UseCookedGraph(Move(package)) == true;
}

bool Capture(const PlayableSnapshot& snapshot,
             filesystem::Directory* rainPackageOrNull,
             rhi::DeviceHandle device,
             rhi::SurfaceHandle surface,
             const platform::NativeWindowInfo& native,
             std::string_view destination) noexcept
{
    const gameplay::camera::CameraPose& pose = snapshot.Spawns[0].Pose;
    math::Quaternion orientation;
    if (gameplay::camera::TryComputeControlOrientation(ComputeSpawnAim(snapshot.Spawns[0]), orientation) !=
        gameplay::camera::CameraStatus::Success)
    {
        return false;
    }
    renderer::ViewDescription view;
    view.CameraPosition = {static_cast<float32>(pose.Position.X),
                           static_cast<float32>(pose.Position.Y),
                           static_cast<float32>(pose.Position.Z)};
    view.CameraForward = math::Rotate(orientation, {0, 0, -1});
    view.Depth = renderer::DepthConvention::ReverseZ;
    view.Atmosphere = snapshot.Atmosphere;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 10000;
    if (TryBuildPlayerWorldToView(view.CameraPosition, orientation, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(snapshot.Scene.VerticalFov,
                                     static_cast<float32>(native.Width) / static_cast<float32>(native.Height),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    view.WorldToClip = viewToClip * worldToView;
    PlayerScene scene;
    PlayerRenderer player;
    if (rainPackageOrNull != nullptr)
    {
        gameplay::weather::WeatherSimulation simulation;
        if (native.Width != rain_testing::WIDTH || native.Height != rain_testing::HEIGHT ||
            TryMountPlayableWeather(snapshot, simulation) != gameplay::weather::WeatherSimulationStatus::Success ||
            UseRainGraph(*rainPackageOrNull, player) == false)
        {
            LUDUS_LOG_ERROR(LOG_CLIFF, "Use the 640 by 360 rain package with its linear.lurgrt and climate.");
            return false;
        }
        // Play rebuilds the regional map and erosion from the mounted climate at the saved tick.
        PlayableClouds clouds;
        if (TrySamplePlayableClouds(simulation, clouds) == false ||
            TryApplyPlayableClouds(clouds, simulation.GetCloudDisplacementWorld(), view.Atmosphere) == false)
        {
            LUDUS_LOG_ERROR(LOG_CLIFF, "Check the saved climate and the cloud layer axes in the rain World.");
            return false;
        }
        view.Rain = MakePlayableRain(snapshot.Rain, simulation);
        if (rain_testing::ApplyRoute(snapshot, view, destination) == false)
        {
            LUDUS_LOG_ERROR(LOG_CLIFF, "Replay a rain checkpoint into a fresh output directory.");
            return false;
        }
    }
    if (scene.Build(snapshot) == false)
    {
        LUDUS_LOG_ERROR(LOG_CLIFF, "Check the packaged scene and sky.");
        return false;
    }
    if (player.Open(device) == false ||
        rhi::SetFrameTarget(device, surface, { .Width = native.Width, .Height = native.Height }) !=
            rhi::DeviceStatus::Ready ||
        player.Resize(native.Width, native.Height) == false)
    {
        LUDUS_LOG_ERROR(LOG_CLIFF, "Check the raster graph and window size.");
        return false;
    }
    const rhi::RasterStatus status = player.Update(scene, view, 1);
    if (status != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_CLIFF,
                        "Scene update failed ({}). Check the scene inputs and raster profile.",
                        static_cast<uint32>(status));
        return false;
    }
    if (player.Present(surface) != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_CLIFF, "Keep the Metal window visible.");
        return false;
    }
    return player.MeasureRaster(surface, destination, scene, view);
}
} // namespace

int main(int argc, char** argv)
{
    // <package> --raster-trial <output> [<width> <height>], in window units.
    constexpr int ARGUMENTS = 4;
    constexpr int SIZED_ARGUMENTS = 6;
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    uint32 width = 640;
    uint32 height = 480;
    const bool isRain = argc == SIZED_ARGUMENTS && std::string_view(argv[2]) == "--rain-trial";
    if ((argc != ARGUMENTS && argc != SIZED_ARGUMENTS) ||
        (argc == SIZED_ARGUMENTS &&
         (TryParseExtent(argv[4], width) == false || TryParseExtent(argv[5], height) == false)) ||
        (isRain == false && std::string_view(argv[2]) != "--raster-trial") ||
        directory.Open(argv[1]).Succeeded() == false || directory.OpenRead("world.luplay", file).Succeeded() == false ||
        file.Size() == 0 || file.Size() > MAX_PLAYABLE_SNAPSHOT_BYTES ||
        bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return 1;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    PlayableSnapshot snapshot;
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize() ||
        DecodePlayableSnapshot(bytes.AsView(), snapshot) == false || snapshot.Spawns.GetSize() != 1)
    {
        return 2;
    }
    platform::WindowManager manager;
    core::UniquePtr<platform::Window> window;
    if (manager.Initialize({}) == false ||
        manager.CreateWindow({ .Name = "Lagazuoi", .Width = width, .Height = height }, window) == false ||
        window->HandleEvent({}) == false)
    {
        return 3;
    }
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description = MakePlayerDeviceDescription();
    description.EnableGpuTiming = true;
    if (rhi::CreateDevice({}, native, description, device, surface) != rhi::DeviceStatus::Ready)
    {
        return 4;
    }
    logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    logging::LogSystem::Initialize(config);
    const bool isCaptured = Capture(snapshot, isRain == true ? &directory : nullptr, device, surface, native, argv[3]);
    rhi::Shutdown();
    logging::LogSystem::Shutdown();
    return isCaptured == true ? 0 : 5;
}
