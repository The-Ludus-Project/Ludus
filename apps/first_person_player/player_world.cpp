#include "player_world.h"

#include <ludus/gameplay/playable_world/playable_rain.h>

#include "player_file.h"
#include "player_view.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>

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
        case StartStatus::BodyObstructed:
            return "Move the player away from the surfaces that change and apply the change again.";
        case StartStatus::Ready:
            return "";
    }
    return "";
}

/// Mount the World's cooked climate in the weather Play starts in and report it at the spawn. A World without a
/// climate needs nothing. The climate was admitted by the same loader rules as the Editor's cooker.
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
    weather::WindSample wind;
    if (TryMountPlayableWeather(snapshot, outWeather) != weather::WeatherSimulationStatus::Success ||
        outWeather.TrySample(spawn.Pose.Position.X, spawn.Pose.Position.Z, sample) !=
            weather::WeatherSimulationStatus::Success ||
        outWeather.TrySampleWind(spawn.Pose.Position, wind) != weather::WeatherSimulationStatus::Success)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "Cannot mount the World climate at spawn {}. Move the spawn inside the climate domain and "
                        "prepare the World again.",
                        spawn.Entity);
        return false;
    }
    [[maybe_unused]] const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    [[maybe_unused]] const math::Vector3d windWorld = weather::ConvertWindVelocity(wind.Velocity);
    LUDUS_LOG_INFO(LOG_WORLD,
                   "Weather at spawn at tick {}: {} C, {} mm/h precipitation, {} cloud coverage, wind ({}, {}, {}) "
                   "m/s.",
                   outWeather.GetTick(),
                   conditions.TemperatureCelsius,
                   conditions.PrecipitationMillimetresPerHour,
                   conditions.CloudCoverage,
                   windWorld.X,
                   windWorld.Y,
                   windWorld.Z);
    return true;
}

} // namespace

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
    if (diagnostic.Status == PlayableSnapshotStatus::MissingBehaviorPackage)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "{} has an Interact Behavior but no cooked script package. Extract the full Release archive "
                        "again, or prepare the World from a project with ludus.scripts.json.",
                        path);
        return false;
    }
    if (diagnostic.Status != PlayableSnapshotStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_WORLD, "Cannot read the cooked World {}. Prepare the World again.", path);
        return false;
    }
    const foundation::parsing::JsonValue sceneBytes = Snapshot.Manifest.Root().Get("sceneBytes");
    if (sceneBytes.Valid() == true && sceneBytes.Null() == false && Snapshot.Lighting.Charts.IsEmpty() == true &&
        Snapshot.VoxelGrids.IsEmpty() == true)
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
    Array<gameplay::traversal::StaticColliderInstance> voxelColliders;
    if (Simulation.Voxels.TryInitialize(Snapshot.VoxelGrids, GetFirstFreeColliderGroup(Snapshot)) == false)
    {
        LUDUS_LOG_ERROR(LOG_WORLD,
                        "Cannot collide with a Voxel Grid of {}. {}",
                        path,
                        gameplay::voxel::DescribeVoxelSimulationFailure(Simulation.Voxels.GetFailure()));
        return false;
    }
    if (Simulation.Voxels.TryAppendColliders(voxelColliders) == false)
    {
        LUDUS_LOG_ERROR(LOG_WORLD, "Not enough memory for the Voxel Grids of {}. Close other applications.", path);
        return false;
    }
    for (const PlayerSpawn& spawn : Snapshot.Spawns)
    {
        if (spawn.Entity == spawnKey)
        {
            Spawn = spawn;
            const WalkingController::StartStatus status = StartWalking(Snapshot, Spawn, Walk, voxelColliders.AsView());
            Simulation.Voxels.ReleaseColliders();
            if (status != WalkingController::StartStatus::Ready)
            {
                LUDUS_LOG_ERROR(LOG_WORLD, "Cannot start at spawn {}. {}", spawnKey, DescribeCollisionRepair(status));
                return false;
            }
            return MountWeather(Snapshot, Spawn, Simulation.Weather);
        }
    }
    LUDUS_LOG_ERROR(LOG_WORLD,
                    "Spawn {} is missing. Choose an existing First Person Player and prepare the World again.",
                    spawnKey);
    return false;
}

bool PlayerWorld::HasAmbience() const noexcept
{
    return Snapshot.Ambience.Cue.empty() == false || Snapshot.AmbienceZones.Zones.Zones.IsEmpty() == false;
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

bool PlayerWorld::Open(rhi::DeviceHandle device,
                       bool shouldVerifyFixture,
                       PlayerRoute* routeOrNull,
                       FlashlightState previous) noexcept
{
    if (Scene.Build(Snapshot) == false || Simulation.Fluids.Open(Snapshot, Scene.Meshes, Scene.Items) == false ||
        Simulation.Voxels.Open(Snapshot.VoxelGrids.AsView(), Scene) == false ||
        Behavior.Open(Snapshot, Scene) == false || Sequences.Open(Snapshot, Scene) == false ||
        Switches.Open(Snapshot, Scene) == false || Flashlight.Open(Snapshot, Spawn, previous, Scene) == false ||
        Pickups.Open(routeOrNull != nullptr ? routeOrNull->GetPickups() : BorrowedView<WorldPickup>{},
                     Snapshot,
                     Scene,
                     Flashlight.GetPickupOrNull()) == false ||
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
    return Simulation.Start(Snapshot.Atmosphere);
}

bool PlayerWorld::HasAnimatedAtmosphere() const noexcept
{
    return Simulation.Weather.IsMounted() == true || mShouldAnimateAurora == true;
}

bool PlayerWorld::SampleEarthSky(float64 utcDays) noexcept
{
    return Scene.SampleEarthSky(Snapshot.Earth, utcDays, mAtmosphere);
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
    Flashlight.Mount(view.CameraPosition, orientation, Scene);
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
    view.Rain = MakePlayableRain(Snapshot.Rain, Simulation.Weather);
    view.ShouldRenderRasterWater = Scene.HasProceduralWater;
    Simulation.Clouds.Apply(view.Atmosphere);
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
