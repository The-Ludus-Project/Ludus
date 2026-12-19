#include "player_world.h"

#include "player_view.h"
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::first_person
{
using namespace foundation;
using gameplay::traversal::WalkingController;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace camera = gameplay::camera;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_WORLD, "FirstPersonWorld");

const char* DescribeCollisionRepair(WalkingController::StartStatus status) noexcept
{
    using StartStatus = WalkingController::StartStatus;
    switch (status)
    {
        case StartStatus::NoGeometry:
            return "Add Static Collider to a visible World floor and prepare the World again.";
        case StartStatus::GeometryUnavailable:
            return "Reimport the collider meshes and prepare the World again.";
        case StartStatus::GeometryTooLarge:
            return "Remove Static Collider from surfaces the player never touches and prepare the World again.";
        case StartStatus::GeometryOutOfRange:
            return "Move the collider geometry closer to the World origin and prepare the World again.";
        case StartStatus::SpawnObstructed:
            return "Place the player's eye above the floor and clear of walls, then prepare the World again.";
        case StartStatus::SpawnOutOfRange:
            return "Move the player closer to the World origin and prepare the World again.";
        case StartStatus::InvalidDimensions:
            return "Set valid standing and crouched player dimensions and prepare the World again.";
        case StartStatus::InvalidJumpSettings:
            return "Set a jump takeoff speed from 0 to 20 m/s and a ledge grace from 0 to 0.5 s, then prepare the "
                   "World again.";
        case StartStatus::Ready:
            return "";
    }
    return "";
}

/// Mount the World's cooked climate at Play's fixed tick rate and report the weather at the spawn. A World
/// without a climate needs nothing. The climate was admitted by the same loader rules as the Editor's cooker.
bool MountWeather(const PlayableSnapshot& snapshot,
                  const PlayerSpawn& spawn,
                  gameplay::weather::WeatherSimulation& outWeather) noexcept
{
    namespace weather = gameplay::weather;
    if (snapshot.Climate.IsEmpty() == true)
    {
        return true;
    }
    weather::WeatherSample sample;
    if (weather::WeatherSimulation::TryMount(snapshot.Climate,
                                             content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
                                             0,
                                             outWeather) != weather::WeatherSimulationStatus::Success ||
        outWeather.TrySample(spawn.Pose.Position.X, spawn.Pose.Position.Z, sample) !=
            weather::WeatherSimulationStatus::Success)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "Cannot mount the World climate at spawn {}. Move the spawn inside the climate domain and "
                        "prepare the World again.",
                        spawn.Entity);
        return false;
    }
    [[maybe_unused]] const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    LUDUS_LOG_INFO(LOG_WORLD,
                   "Weather at spawn: {} C, {} mm/h precipitation, {} cloud coverage.",
                   conditions.TemperatureCelsius,
                   conditions.PrecipitationMillimetresPerHour,
                   conditions.CloudCoverage);
    return true;
}

} // namespace

bool ReadPlayerFile(std::string_view path, usize limit, Array<uint8>& outBytes) noexcept
{
    const usize slash = path.rfind('/');
    const std::string_view root = slash == path.npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    if (directory.Open(root).Succeeded() == false ||
        directory.OpenRead(path.substr(slash + 1), file).Succeeded() == false || file.Size() == 0 ||
        file.Size() > limit || bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize())
    {
        return false;
    }
    outBytes = Move(bytes);
    return true;
}

bool PlayerWorld::Prepare(std::string_view path, std::string_view spawnKey, bool shouldRunProjectBehavior) noexcept
{
    PlayableSnapshotDiagnostic diagnostic;
    {
        Array<uint8> bytes;
        if (ReadPlayerFile(path, MAX_PLAYABLE_SNAPSHOT_BYTES, bytes) == true)
        {
            DecodePlayableSnapshot(bytes.AsView(), Snapshot, diagnostic);
        }
    }
    if (diagnostic.Status == PlayableSnapshotStatus::UnsupportedRenderer)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "This World was prepared for the {} renderer, which the player cannot draw. Select Raster "
                        "in the Editor and prepare the World again.",
                        diagnostic.Renderer.GetView());
        return false;
    }
    if (diagnostic.Status != PlayableSnapshotStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_WORLD, "Cannot read the cooked World {}. Prepare the World again.", path);
        return false;
    }
    if (Snapshot.Ambience.Cue.empty() == false)
    {
        Ambience.SetSnapshotPath(path);
    }
    const foundation::parsing::JsonValue sceneBytes = Snapshot.Manifest.Root().Get("sceneBytes");
    if (sceneBytes.Valid() == true && sceneBytes.Null() == false && Snapshot.Lighting.Charts.IsEmpty() == true)
    {
        LUDUS_LOG_WARN(LOG_WORLD,
                       "Using realtime lighting for {}. Check that the cooked bake matches this World and its "
                       "static participants, then prepare and package it again.",
                       path);
    }
    if (Snapshot.Behaviors.IsEmpty() == false && shouldRunProjectBehavior == false)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "Open this script-bound World through Editor Play, or pass --project-behavior for a World "
                        "you prepared with the paired project cooker.");
        return false;
    }
    for (const PlayerSpawn& spawn : Snapshot.Spawns)
    {
        if (spawn.Entity == spawnKey)
        {
            Spawn = spawn;
            const WalkingController::StartStatus status = StartWalking(Snapshot, Spawn, Walk);
            if (status != WalkingController::StartStatus::Ready)
            {
                LUDUS_LOG_ERROR(LOG_WORLD, "Cannot start at spawn {}. {}", spawnKey, DescribeCollisionRepair(status));
                return false;
            }
            return MountWeather(Snapshot, Spawn, Weather);
        }
    }
    LUDUS_LOG_ERROR(LOG_WORLD,
                    "Spawn {} is missing. Choose an existing First Person Player and prepare the World again.",
                    spawnKey);
    return false;
}

std::string_view PlayerWorld::GetIdentity() const noexcept
{
    std::string_view world;
    static_cast<void>(Snapshot.Manifest.Root().Get("world").String(world));
    return world;
}

std::string_view PlayerWorld::GetSource() const noexcept
{
    std::string_view source;
    static_cast<void>(Snapshot.Manifest.Root().Get("source").String(source));
    return source;
}

bool PlayerWorld::Open(rhi::DeviceHandle device, bool shouldVerifyFixture, PlayerRoute* routeOrNull) noexcept
{
    if (Scene.Build(Snapshot) == false || Fluids.Open(Snapshot, Scene.Meshes, Scene.Items) == false ||
        Behavior.Open(Snapshot, Scene) == false || Sequences.Open(Snapshot, Scene) == false ||
        Switches.Open(Snapshot, Scene) == false ||
        (routeOrNull != nullptr && Pickups.Open(routeOrNull->GetPickups(), Snapshot, Scene) == false) ||
        Renderer.Open(device) == false)
    {
        return false;
    }
    // Near vertical, float32 cancellation can swamp the projected forward axis.
    // Camera right is horizontal there and still gives the authored heading.
    constexpr float32 MINIMUM_HORIZONTAL_FORWARD_LENGTH = 1e-6F;
    const math::Vector3 spawnForwardWorld = math::Rotate(Spawn.Pose.Orientation, {0, 0, -1});
    const float32 horizontalForwardLength =
        math::Sqrt(spawnForwardWorld.X * spawnForwardWorld.X + spawnForwardWorld.Z * spawnForwardWorld.Z);
    float32 yaw;
    if (horizontalForwardLength > MINIMUM_HORIZONTAL_FORWARD_LENGTH)
    {
        yaw = math::Atan2(-spawnForwardWorld.X, -spawnForwardWorld.Z);
    }
    else
    {
        const math::Vector3 rightWorld = math::Rotate(Spawn.Pose.Orientation, {1, 0, 0});
        yaw = math::Atan2(-rightWorld.Z, rightWorld.X);
    }
    Aim = {yaw,
           math::Clamp(math::Atan2(spawnForwardWorld.Y, horizontalForwardLength),
                       LOOK_SETTINGS.Pitch.Minimum,
                       LOOK_SETTINGS.Pitch.Maximum)};
    EyeWorld = Spawn.Pose.Position;

    mAtmosphere = Snapshot.Atmosphere;
    SkyClock.Start(
    {
        .UtcDays = Snapshot.Earth.StartingUtcDays,
        .DayLengthSeconds = Snapshot.Earth.DayLengthSeconds,
    });
    if (SampleEarthSky(Snapshot.Earth.StartingUtcDays) == false)
    {
        return false;
    }
    mShouldAnimateAurora = Snapshot.Atmosphere.IsEnabled == true && Snapshot.Atmosphere.Aurora.IsEnabled == true &&
                           Snapshot.Atmosphere.Aurora.EmissionPerMetre > 0 && shouldVerifyFixture == false;
    mAuroraTimeSeconds = static_cast<float64>(Snapshot.Atmosphere.Aurora.TimeSeconds);
    mShouldAnimateClouds = mCloudWeather.Start(Snapshot.Atmosphere, Weather);
    return true;
}

bool PlayerWorld::HasAnimatedAtmosphere() const noexcept
{
    return mShouldAnimateClouds == true || mShouldAnimateAurora == true;
}

bool PlayerWorld::SampleEarthSky(float64 utcDays) noexcept
{
    return Scene.SampleEarthSky(Snapshot.Earth, utcDays, mAtmosphere);
}

void PlayerWorld::AdvanceWeather(float64 elapsed) noexcept
{
    if (mShouldAnimateClouds == true && mCloudWeather.Advance(elapsed) == false && mHasReportedCloudWeather == false)
    {
        LUDUS_LOG_WARN(LOG_WORLD, "The climate could not advance, so the clouds keep their last weather.");
        mHasReportedCloudWeather = true;
    }
}

bool PlayerWorld::BuildView(const rhi::FrameTarget& target, float64 elapsed, rr::ViewDescription& outView) noexcept
{
    rr::ViewDescription view;
    math::Quaternion orientation;
    if (camera::TryComputeControlOrientation(Aim, orientation) != camera::CameraStatus::Success)
    {
        return false;
    }
    view.CameraForward = math::Rotate(orientation, {0, 0, -1});
    view.CameraPosition = {static_cast<float32>(EyeWorld.X),
                           static_cast<float32>(EyeWorld.Y),
                           static_cast<float32>(EyeWorld.Z)};
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 10000.0F;
    if (TryBuildPlayerWorldToView(view.CameraPosition, orientation, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(Snapshot.Scene.VerticalFov,
                                     static_cast<float32>(target.Width) / static_cast<float32>(target.Height),
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    view.Depth = rr::DepthConvention::ReverseZ;
    view.WorldToClip = viewToClip * worldToView;
    view.Atmosphere = mAtmosphere;
    view.ShouldRenderRasterWater = Scene.HasProceduralWater;
    mCloudWeather.Apply(view.Atmosphere);
    if (mShouldAnimateAurora == true)
    {
        constexpr float64 LOOP_SECONDS = static_cast<float64>(rr::AuroraLayerDescription::LOOP_SECONDS);
        mAuroraTimeSeconds += elapsed;
        mAuroraTimeSeconds -= math::Floor(mAuroraTimeSeconds / LOOP_SECONDS) * LOOP_SECONDS;
        view.Atmosphere.Aurora.TimeSeconds = static_cast<float32>(mAuroraTimeSeconds);
    }
    outView = view;
    return true;
}
} // namespace ludus::first_person
