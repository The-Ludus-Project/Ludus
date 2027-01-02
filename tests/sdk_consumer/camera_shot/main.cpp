// Replay an Editor-prepared camera clip from its packaged snapshot, by playing and by seeking.
//
// <snapshot.luplay> <output directory> <milliseconds>...
// Each time is drawn twice: once by playing to it and once by seeking back from the end. The two frames must be
// identical. The frame after the clip must equal the walking view drawn before it.
#include "player_camera_shot.h"
#include "player_device.h"
#include "player_file.h"
#include "player_renderer.h"
#include "player_scene.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/rhi/device.h>

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace camera = ludus::gameplay::camera;
namespace player = ludus::first_person;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
LUDUS_DEFINE_LOG_CATEGORY(LOG_TRIAL, "CameraShotTrial");

constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 360;
constexpr float32 ASPECT = static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT);
constexpr float64 MILLISECONDS_PER_SECOND = 1000;
constexpr float64 END_SECONDS = 3600;
constexpr usize MAX_TIME_DIGITS = 7;
constexpr usize MAX_NAME_BYTES = 31;

bool TryParseMilliseconds(std::string_view text, uint64& outMilliseconds) noexcept
{
    constexpr uint64 RADIX = 10;
    uint64 value = 0;
    for (const char digit : text)
    {
        if (digit < '0' || digit > '9')
        {
            return false;
        }
        value = value * RADIX + static_cast<uint64>(digit - '0');
    }
    outMilliseconds = value;
    return text.empty() == false && text.size() <= MAX_TIME_DIGITS;
}

class Replay final
{
public:
    [[nodiscard]] bool Open(const char* path) noexcept
    {
        rhi::SurfaceHandle surface;
        if (player::ReadPlayerFile(path, player::MAX_PLAYABLE_SNAPSHOT_BYTES, mBytes) == false ||
            player::DecodePlayableSnapshot(mBytes.AsView(), mSnapshot) == false || mSnapshot.Spawns.IsEmpty() == true ||
            mSnapshot.Sequences.GetSize() != 1 || mScene.Build(mSnapshot) == false || Shots.Open(mSnapshot) == false)
        {
            LUDUS_LOG_ERROR(LOG_TRIAL, "Prepare a World with a spawn and one Interact Sequence camera clip.");
            return false;
        }
        if (rhi::CreateDevice({},
                              { .Width = WIDTH, .Height = HEIGHT },
                              player::MakePlayerDeviceDescription(),
                              mDevice,
                              surface) != rhi::DeviceStatus::Ready ||
            mRenderer.Open(mDevice) == false ||
            rhi::SetFrameTarget(mDevice, surface, { .Width = WIDTH, .Height = HEIGHT }) != rhi::DeviceStatus::Ready ||
            mRenderer.Resize(WIDTH, HEIGHT) == false)
        {
            LUDUS_LOG_ERROR(LOG_TRIAL, "Check the Vulkan device and the player's raster graph.");
            return false;
        }
        mSurface = surface;
        return true;
    }
    /// Start the clip from its own entity, as Interact in reach does.
    [[nodiscard]] bool Start() noexcept
    {
        const math::Vector3 pivot = mSnapshot.Sequences[0].PivotToWorld.Translation;
        return Shots.Start(
            {static_cast<float64>(pivot.X), static_cast<float64>(pivot.Y), static_cast<float64>(pivot.Z)},
            0);
    }
    /// Draw the shot at a simulation time, or the walking view when none plays.
    [[nodiscard]] bool Draw(float64 simulationSeconds, Array<uint8>& outPixels) noexcept
    {
        static_cast<void>(Shots.Stage(simulationSeconds, ASPECT));
        const player::PlayerSpawn& spawn = mSnapshot.Spawns[0];
        camera::CameraPose pose{ .Position = spawn.Pose.Position };
        const camera::CameraSample* shotOrNull = Shots.GetViewOrNull();
        renderer::ViewDescription view;
        view.Atmosphere = mSnapshot.Atmosphere;
        const bool hasView =
            camera::TryComputeControlOrientation(player::ComputeSpawnAim(spawn), pose.Orientation) ==
                camera::CameraStatus::Success &&
            player::TryAimPlayerView(shotOrNull != nullptr ? shotOrNull->Pose : pose,
                                     shotOrNull != nullptr ? shotOrNull->Lens.VerticalFov : mSnapshot.Scene.VerticalFov,
                                     ASPECT,
                                     view);
        const bool isDrawn = hasView == true && mRenderer.Update(mScene, view, 1) == rhi::RasterStatus::Ready &&
                             mRenderer.Present(mSurface) == rhi::RasterStatus::Ready &&
                             mRenderer.ReadTrialFrame(outPixels) == true;
        Shots.Finish(isDrawn);
        return isDrawn;
    }

    player::PlayerCameraShots Shots;

private:
    Array<uint8> mBytes;
    player::PlayableSnapshot mSnapshot;
    player::PlayerScene mScene;
    player::PlayerRenderer mRenderer;
    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
};

bool WriteFrame(filesystem::WriteDirectory& inoutDirectory, std::string_view name, const Array<uint8>& pixels) noexcept
{
    const filesystem::WriteOptions options
    {
        .MaxBytes = pixels.GetSize(),
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Condition = filesystem::WriteCondition::Any,
        .Expected = {},
    };
    return inoutDirectory.Publish(name, {pixels.GetData(), pixels.GetSize()}, options).Published;
}

int Run(int argumentCount, char** arguments) noexcept
{
    constexpr int FIRST_TIME = 3;
    filesystem::WriteDirectory output;
    Replay replay;
    if (argumentCount <= FIRST_TIME || output.Open(arguments[2]).Succeeded() == false ||
        replay.Open(arguments[1]) == false)
    {
        LUDUS_LOG_ERROR(LOG_TRIAL, "Pass <snapshot.luplay> <output directory> <milliseconds>...");
        return 1;
    }
    Array<uint8> walking;
    if (replay.Draw(0, walking) == false || WriteFrame(output, "walking.rgba", walking) == false)
    {
        return 1;
    }
    for (int index = FIRST_TIME; index < argumentCount; ++index)
    {
        uint64 milliseconds = 0;
        Array<uint8> played;
        Array<uint8> sought;
        if (TryParseMilliseconds(arguments[index], milliseconds) == false || replay.Start() == false)
        {
            return 1;
        }
        const float64 seconds = static_cast<float64>(milliseconds) / MILLISECONDS_PER_SECOND;
        if (replay.Draw(seconds, played) == false || replay.Shots.GetViewOrNull() == nullptr)
        {
            LUDUS_LOG_ERROR(LOG_TRIAL, "No shot view at {} ms.", milliseconds);
            return 1;
        }
        replay.Shots.Seek(END_SECONDS, 0);
        if (replay.Draw(0, sought) == false)
        {
            return 1;
        }
        replay.Shots.Seek(seconds - replay.Shots.GetShotSeconds(0), 0);
        if (replay.Draw(0, sought) == false || (sought == played) == false)
        {
            LUDUS_LOG_ERROR(LOG_TRIAL, "Seeking to {} ms differs from playing to it.", milliseconds);
            return 1;
        }
        StaticString<MAX_NAME_BYTES> name;
        if (name.TryAppend("shot-") != StringStatus::Ok || name.TryAppend(arguments[index]) != StringStatus::Ok ||
            name.TryAppend(".rgba") != StringStatus::Ok || WriteFrame(output, name.GetView(), played) == false)
        {
            return 1;
        }
        LUDUS_LOG_INFO(LOG_TRIAL, "{} ms: played and sought frames are identical.", milliseconds);
    }
    Array<uint8> returned;
    if (replay.Draw(END_SECONDS, returned) == false || replay.Shots.HasCompletedShot() == false ||
        (returned == walking) == false)
    {
        LUDUS_LOG_ERROR(LOG_TRIAL, "The walking view did not return after the clip.");
        return 1;
    }
    LUDUS_LOG_INFO(LOG_TRIAL, "The walking view returned unchanged after the clip.");
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    logging::LogSystem::Initialize(config);
    const int result = Run(argumentCount, arguments);
    rhi::Shutdown();
    logging::LogSystem::Shutdown();
    return result;
}
