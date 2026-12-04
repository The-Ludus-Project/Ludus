#include "player_behavior.h"
#include "player_cloud_weather.h"
#include "player_device.h"
#include "player_renderer.h"
#include "player_view.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/input/keyboard.h>
#include <ludus/platform/base/window.h>

#include <mach-o/dyld.h>
#include <signal.h>

#include <ludus/foundation/strings/static_string.hpp>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace first_person;
using gameplay::traversal::WalkingController;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace camera = gameplay::camera;
LUDUS_DEFINE_LOG_CATEGORY(LOG_PLAYER, "FirstPersonPlayer");

volatile sig_atomic_t gShouldStop = 0;

// The supervisor requests a normal main-thread shutdown. The handler only latches it.
void RequestStop(int) noexcept
{
    gShouldStop = 1;
}

bool Load(std::string_view path, PlayableSnapshot& outSnapshot, PlayableSnapshotDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    const usize slash = path.rfind('/');
    const std::string_view root = slash == path.npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    if (directory.Open(root).Succeeded() == false ||
        directory.OpenRead(path.substr(slash + 1), file).Succeeded() == false || file.Size() == 0 ||
        file.Size() > MAX_PLAYABLE_SNAPSHOT_BYTES || bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize())
    {
        return false;
    }
    DecodePlayableSnapshot(bytes.AsView(), outSnapshot, outDiagnostic);
    return outDiagnostic.Status == PlayableSnapshotStatus::Ok;
}
struct Controls final
{
    input::InputSystem Actions;
    StaticArray<bool, static_cast<usize>(input::Key::Count)> IsDown{};
    bool ShouldJump = false;
    bool ShouldCapture = false;
    bool ShouldRelease = false;
};
constexpr input::ActionId INTERACT_ACTION = 0;
constexpr input::Binding INTERACT_BINDINGS[] = {
    { .Action = INTERACT_ACTION, .PhysicalKey = input::Key::KeyE },
};
void Record(void* context, const input::KeyboardRecord& record) noexcept
{
    Controls& controls = *static_cast<Controls*>(context);
    if (record.PhysicalKey == input::Key::KeyE)
    {
        static_cast<void>(controls.Actions.Ingest(record));
    }
    const usize index = static_cast<usize>(record.PhysicalKey);
    if (record.Repeat == true || index >= controls.IsDown.GetSize())
    {
        return;
    }
    const bool isPressed = record.Transition == input::KeyTransition::Down;
    controls.IsDown[index] = isPressed;
    if (isPressed == true)
    {
        controls.ShouldJump |= record.PhysicalKey == input::Key::Space;
        controls.ShouldCapture |= record.PhysicalKey == input::Key::Enter;
        controls.ShouldRelease |= record.PhysicalKey == input::Key::Escape;
    }
}
void ResetControls(void* context, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept
{
    Controls& controls = *static_cast<Controls*>(context);
    controls.Actions.RequestReset(reason, baseline);
    controls.IsDown = {};
    controls.ShouldJump = false;
    controls.ShouldCapture = false;
    controls.ShouldRelease = false;
}
// The keyboard sink borrows Controls, including on a failed frame or a cancelled launch.
struct InputAttachment final
{
    platform::Window& Window;

    ~InputAttachment() noexcept
    {
        Window.DetachKeyboardSink();
        Window.ReleaseRelativePointer();
    }
};

bool Play(const PlayableSnapshot& snapshot,
          const PlayerSpawn& spawn,
          WalkingController& inoutWalk,
          PlayerRenderer& inoutRenderer,
          platform::Window& inoutWindow,
          rhi::DeviceHandle device,
          rhi::SurfaceHandle surface,
          gameplay::weather::WeatherSimulation& inoutWeather,
          bool shouldVerifyFixture) noexcept
{
    PlayerScene scene;
    PlayerBehavior behavior;
    if (scene.Build(snapshot) == false || behavior.Open(snapshot, scene) == false ||
        inoutRenderer.Open(device) == false)
    {
        return false;
    }
    constexpr camera::CameraLookSettings LOOK_SETTINGS{};
    // Near vertical, float32 cancellation can swamp the projected forward axis.
    // Camera right is horizontal there and still gives the authored heading.
    constexpr float32 MINIMUM_HORIZONTAL_FORWARD_LENGTH = 1e-6F;
    const math::Vector3 spawnForwardWorld = math::Rotate(spawn.Pose.Orientation, {0, 0, -1});
    const float32 horizontalForwardLength =
        math::Sqrt(spawnForwardWorld.X * spawnForwardWorld.X + spawnForwardWorld.Z * spawnForwardWorld.Z);
    float32 yaw;
    if (horizontalForwardLength > MINIMUM_HORIZONTAL_FORWARD_LENGTH)
    {
        yaw = math::Atan2(-spawnForwardWorld.X, -spawnForwardWorld.Z);
    }
    else
    {
        const math::Vector3 rightWorld = math::Rotate(spawn.Pose.Orientation, {1, 0, 0});
        yaw = math::Atan2(-rightWorld.Z, rightWorld.X);
    }
    camera::CameraControlView aim{yaw,
                                  math::Clamp(math::Atan2(spawnForwardWorld.Y, horizontalForwardLength),
                                              LOOK_SETTINGS.Pitch.Minimum,
                                              LOOK_SETTINGS.Pitch.Maximum)};
    math::Vector3d eyeWorld = spawn.Pose.Position;
    Controls controls;
    if (controls.Actions.IsValid() == false ||
        controls.Actions.ReplaceBindings({INTERACT_BINDINGS}) != input::BindingStatus::Ok)
    {
        return false;
    }
    uint64 inputStep = 0;
    const InputAttachment inputAttachment{inoutWindow};
    uint32 width = 0;
    uint32 height = 0;
    uint32 frames = 0;
    bool hasPresented = false;
    uint64 previous = time::NowTicks();
    uint64 sessionStart = previous;
    const bool shouldAnimateAurora = snapshot.Atmosphere.IsEnabled == true &&
                                     snapshot.Atmosphere.Aurora.IsEnabled == true &&
                                     snapshot.Atmosphere.Aurora.EmissionPerMetre > 0 && shouldVerifyFixture == false;
    float64 auroraTimeSeconds = static_cast<float64>(snapshot.Atmosphere.Aurora.TimeSeconds);
    // A World climate drives the cloud layer and moves it with the cloud wind on Play's fixed ticks.
    PlayerCloudWeather cloudWeather;
    const bool shouldAnimateClouds = cloudWeather.Start(snapshot.Atmosphere, inoutWeather);
    bool hasReportedCloudWeather = false;
    while (gShouldStop == 0 && inoutWindow.HandleEvent({}) == true)
    {
        const platform::NativeWindowInfo native = inoutWindow.GetNativeWindowInfo();
        const uint64 now = time::NowTicks();
        constexpr float64 FIXTURE_TICK_SECONDS = 1.0 / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
        const float64 elapsed = shouldVerifyFixture == true ? FIXTURE_TICK_SECONDS
                                                            : static_cast<float64>(now - previous) /
                                                                  static_cast<float64>(time::NANOSECONDS_PER_SECOND);
        previous = now;
        if (shouldAnimateClouds == true && cloudWeather.Advance(elapsed) == false && hasReportedCloudWeather == false)
        {
            // The clouds keep their last weather; the rest of Play is unaffected.
            LUDUS_LOG_WARN(LOG_PLAYER, "The climate could not advance, so the clouds keep their last weather.");
            hasReportedCloudWeather = true;
        }
        if (native.Width == 0 || native.Height == 0)
        {
            threading::SleepFor(time::Milliseconds(1));
            continue;
        }
        const bool isResized = width != native.Width || height != native.Height;
        if (isResized == true)
        {
            width = native.Width;
            height = native.Height;
            if (rhi::SetFrameTarget(device,
                                    surface,
                                    {
                                        .Width = width,
                                        .Height = height,
                                    }) != rhi::DeviceStatus::Ready ||
                inoutRenderer.Resize(width, height) == false)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER,
                                "Cannot prepare the Metal drawable. Reopen Play in a Metal-capable window.");
                return false;
            }
        }
        if (controls.ShouldCapture == true)
        {
            if (native.System == platform::WindowSystem::Cocoa && inoutWindow.TryCaptureRelativePointer() == false)
            {
                LUDUS_LOG_INFO(LOG_PLAYER, "Focus the game window and press Enter to capture the pointer.");
            }
            controls.ShouldCapture = false;
        }
        if (controls.ShouldRelease == true)
        {
            inoutWindow.ReleaseRelativePointer();
            controls.ShouldRelease = false;
        }
        input::RelativePointerMotion motion = inoutWindow.TakeRelativePointerMotion();
        constexpr uint32 FIXTURE_WALK_FRAMES = 60;
        constexpr uint32 FIXTURE_JUMP_FRAME = 2;
        constexpr uint32 FIXTURE_LOOK_FRAME = FIXTURE_WALK_FRAMES * 2;
        constexpr uint32 FIRST_INTERACT_FRAME = 1;
        constexpr uint32 FIRST_INTERACT_RELEASE_FRAME = 4;
        constexpr uint32 SECOND_INTERACT_FRAME = 6;
        const bool shouldVerifyBehavior = shouldVerifyFixture == true && snapshot.Behaviors.IsEmpty() == false;
        const bool shouldVerifyFlicker =
            shouldVerifyFixture == true && scene.LightFlickers.IsEmpty() == false && shouldVerifyBehavior == false;
        if (shouldVerifyFixture == true && shouldVerifyFlicker == false)
        {
            controls.IsDown[static_cast<usize>(input::Key::KeyW)] = frames > 0 && frames < FIXTURE_WALK_FRAMES;
            controls.IsDown[static_cast<usize>(input::Key::KeyD)] = frames >= FIXTURE_WALK_FRAMES;
            controls.ShouldJump = frames == FIXTURE_JUMP_FRAME;
            motion.Horizontal = frames == FIXTURE_LOOK_FRAME ? 1 : 0;
            if (shouldVerifyBehavior == true)
            {
                if (frames <= SECOND_INTERACT_FRAME)
                {
                    controls.IsDown[static_cast<usize>(input::Key::KeyW)] = false;
                    controls.ShouldJump = false;
                }
                if (frames == FIRST_INTERACT_FRAME || frames == SECOND_INTERACT_FRAME || frames == FIXTURE_LOOK_FRAME ||
                    frames == FIRST_INTERACT_FRAME + 2)
                {
                    Record(&controls, { .PhysicalKey = input::Key::KeyE });
                }
                if (frames == FIRST_INTERACT_FRAME + 1)
                {
                    Record(&controls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
                }
                if (frames == FIRST_INTERACT_RELEASE_FRAME || frames == SECOND_INTERACT_FRAME + 1)
                {
                    Record(&controls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
                }
            }
        }
        const math::Vector3d priorEyeWorld = eyeWorld;
        if (camera::TryAdvanceControlView(aim,
                                          {{motion.Horizontal, motion.Vertical}, {}},
                                          LOOK_SETTINGS,
                                          elapsed,
                                          aim) != camera::CameraStatus::Success)
        {
            return false;
        }
        math::Vector3 forwardWorld;
        if (camera::TryComputeMovementForward(aim, forwardWorld) != camera::CameraStatus::Success)
        {
            return false;
        }
        const auto axis = [&](input::Key positive, input::Key negative) {
            return static_cast<float32>(controls.IsDown[static_cast<usize>(positive)]) -
                   static_cast<float32>(controls.IsDown[static_cast<usize>(negative)]);
        };
        math::Vector3 movementWorld = forwardWorld * axis(input::Key::KeyW, input::Key::KeyS) +
                                      math::Cross(forwardWorld, {0, 1, 0}) * axis(input::Key::KeyD, input::Key::KeyA);
        movementWorld = movementWorld * (spawn.Speed / math::Max(1.0F, math::Length(movementWorld)));
        eyeWorld = inoutWalk.Advance({static_cast<float64>(movementWorld.X),
                                      static_cast<float64>(movementWorld.Y),
                                      static_cast<float64>(movementWorld.Z)},
                                     elapsed,
                                     controls.ShouldJump);
        controls.ShouldJump = false;
        input::ActionState interact;
        if (controls.Actions.ConsumeStep(++inputStep) != input::StepStatus::Ok ||
            controls.Actions.GetAction(INTERACT_ACTION, interact) != input::ActionStatus::Ok)
        {
            return false;
        }
        const bool hasBehaviorChange =
            hasPresented == true && interact.Pressed == true && behavior.Interact(eyeWorld, inputStep, scene);
        const float64 sessionSeconds =
            hasPresented == true ? static_cast<float64>(now - sessionStart) / time::NANOSECONDS_PER_SECOND : 0;
        const float64 simulationSeconds = shouldVerifyFixture == true ? frames * FIXTURE_TICK_SECONDS : sessionSeconds;
        const bool hasFlickerChange = scene.SampleLightFlicker(simulationSeconds);
        if (hasBehaviorChange == true || hasFlickerChange == true || isResized == true || hasPresented == false ||
            eyeWorld != priorEyeWorld || motion.Horizontal != 0 || motion.Vertical != 0 ||
            shouldAnimateAurora == true || shouldAnimateClouds == true)
        {
            rr::ViewDescription view;
            math::Quaternion orientation;
            if (camera::TryComputeControlOrientation(aim, orientation) != camera::CameraStatus::Success)
            {
                return false;
            }
            view.CameraForward = math::Rotate(orientation, {0, 0, -1});
            view.CameraPosition = {static_cast<float32>(eyeWorld.X),
                                   static_cast<float32>(eyeWorld.Y),
                                   static_cast<float32>(eyeWorld.Z)};
            math::Matrix4 worldToView;
            math::Matrix4 viewToClip;
            constexpr float32 NEAR_METRES = 0.05F;
            constexpr float32 FAR_METRES = 10000.0F;
            if (TryBuildPlayerWorldToView(view.CameraPosition, orientation, worldToView) != math::MathStatus::Success ||
                math::TryPerspectiveReverseZ(snapshot.Scene.VerticalFov,
                                             static_cast<float32>(width) / static_cast<float32>(height),
                                             NEAR_METRES,
                                             FAR_METRES,
                                             viewToClip) != math::MathStatus::Success)
            {
                return false;
            }
            view.Depth = rr::DepthConvention::ReverseZ;
            view.WorldToClip = viewToClip * worldToView;
            view.Atmosphere = snapshot.Atmosphere;
            cloudWeather.Apply(view.Atmosphere);
            if (shouldAnimateAurora == true)
            {
                constexpr float64 LOOP_SECONDS = static_cast<float64>(rr::AuroraLayerDescription::LOOP_SECONDS);
                auroraTimeSeconds += elapsed;
                auroraTimeSeconds -= math::Floor(auroraTimeSeconds / LOOP_SECONDS) * LOOP_SECONDS;
                view.Atmosphere.Aurora.TimeSeconds = static_cast<float32>(auroraTimeSeconds);
            }
            rhi::RasterStatus updated =
                inoutRenderer.Update(scene, view, hasBehaviorChange == true || hasFlickerChange == true);
            if (hasBehaviorChange == true)
            {
                behavior.Finish(updated == rhi::RasterStatus::Ready, scene);
                if (updated != rhi::RasterStatus::Ready)
                {
                    static_cast<void>(scene.SampleLightFlicker(simulationSeconds));
                    updated = inoutRenderer.Update(scene, view, true);
                }
            }
            if (updated == rhi::RasterStatus::CapacityExceeded)
            {
                constexpr uint64 MEBIBYTE = uint64{1024} * 1024;
                LUDUS_LOG_ERROR(
                    LOG_PLAYER,
                    "The World needs more GPU memory than the player admits ({} MiB of resources, {} MiB of "
                    "host memory). Use smaller textures or split the World, then prepare it again.",
                    rr::RASTER_WORLD_RESOURCE_BYTES / MEBIBYTE,
                    uint64{rr::RASTER_WORLD_HOST_BYTES} / MEBIBYTE);
                return false;
            }
            if (updated != rhi::RasterStatus::Ready)
            {
                LUDUS_LOG_ERROR(
                    LOG_PLAYER,
                    "Raster rejected the prepared World. Check its materials and lights and prepare it again.");
                return false;
            }
        }
        const rhi::RasterStatus presented = inoutRenderer.Present(surface);
        if (presented == rhi::RasterStatus::NotReady)
        {
            threading::SleepFor(time::Milliseconds(1));
            continue;
        }
        if (presented != rhi::RasterStatus::Ready)
        {
            return false;
        }
        if (hasPresented == false)
        {
            sessionStart = time::NowTicks();
            hasPresented = true;
            if (shouldVerifyFixture == true)
            {
                controls.Actions.RequestReset(input::ResetReason::FocusEntered, { .Focused = true });
            }
            else
            {
                inoutWindow.AttachKeyboardSink({Record, ResetControls, &controls});
            }
            // The Editor's Play job reads "World ready." on stdout as the first controllable frame
            // (BUILTIN_PLAYER_READY_MARKER in scripts/python/editor_tool.py); keep the words and the Info level.
            LUDUS_LOG_TEXT(LOG_PLAYER, Info, "World ready. WASD moves and Space jumps.");
            if (native.System == platform::WindowSystem::Cocoa)
            {
                LUDUS_LOG_INFO(LOG_PLAYER, "Press Enter for mouse look and Escape to release the pointer.");
            }
        }
        if (shouldVerifyFlicker == true)
        {
            constexpr uint32 FIXTURE_DIP_FRAME = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND / 2;
            constexpr uint32 FIXTURE_RECOVERED_FRAME = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
            if (frames == 0 || frames == FIXTURE_DIP_FRAME || frames == FIXTURE_RECOVERED_FRAME)
            {
                constexpr uint32 PROBE_COLUMN_COUNT = 3;
                uint32 flickeringRgb = 0;
                uint32 steadyRgb = 0;
                if (inoutRenderer.ReadFixturePixel(width / PROBE_COLUMN_COUNT, height / 2, flickeringRgb) == false ||
                    inoutRenderer.ReadFixturePixel(width - width / PROBE_COLUMN_COUNT, height / 2, steadyRgb) == false)
                {
                    return false;
                }
                const rr::RenderGraphReport report = inoutRenderer.GetReport();
                const rr::SkyVisibilityReport shadows = inoutRenderer.GetSkyVisibility();
                LUDUS_LOG_INFO(LOG_PLAYER,
                               "Flicker sample {} rgb {} steady {} meshes {} shadow revision {} maps {}",
                               frames,
                               flickeringRgb,
                               steadyRgb,
                               report.Resources.CreatedMeshes,
                               shadows.Revision,
                               shadows.WholeWorldMaps);
            }
            if (frames == FIXTURE_RECOVERED_FRAME)
            {
                return true;
            }
        }
        else if (shouldVerifyFixture == true)
        {
            const bool shouldSampleBehavior =
                shouldVerifyBehavior == true && (frames == FIRST_INTERACT_FRAME || frames == SECOND_INTERACT_FRAME);
            if (frames == 0 || frames == FIXTURE_LOOK_FRAME || shouldSampleBehavior == true)
            {
                uint32 rgb = 0;
                const rr::RenderGraphReport report = inoutRenderer.GetReport();
                if (inoutRenderer.ReadFixturePixel(width / 2, height / 2, rgb) == false ||
                    report.UnrenderedWorldFeatures != 0)
                {
                    return false;
                }
                LUDUS_LOG_INFO(LOG_PLAYER,
                               "Fixture sample {} rgb {} textures {} shadow lights {}",
                               frames,
                               rgb,
                               report.Resources.CreatedTextures,
                               report.Resources.DirectionalShadowLights);
            }
            LUDUS_LOG_INFO(LOG_PLAYER,
                           "Fixture frame {} eye {} {} {} yaw {} pitch {}",
                           frames,
                           eyeWorld.X,
                           eyeWorld.Y,
                           eyeWorld.Z,
                           aim.Yaw,
                           aim.Pitch);
            if (frames == FIXTURE_LOOK_FRAME)
            {
                return true;
            }
        }
        if (shouldVerifyFixture == true)
        {
            ++frames;
        }
    }
    return shouldVerifyFixture == false;
}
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
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot mount the World climate at spawn {}. Move the spawn inside the climate domain and "
                        "prepare the World again.",
                        spawn.Entity);
        return false;
    }
    [[maybe_unused]] const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    LUDUS_LOG_INFO(LOG_PLAYER,
                   "Weather at spawn: {} C, {} mm/h precipitation, {} cloud coverage.",
                   conditions.TemperatureCelsius,
                   conditions.PrecipitationMillimetresPerHour,
                   conditions.CloudCoverage);
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the command line's .luplay path, then the spawn entity.
bool Run(std::string_view path,
         std::string_view entity,
         bool shouldVerifyFixture,
         bool shouldRunProjectBehavior) noexcept
{
    PlayableSnapshot snapshot;
    PlayableSnapshotDiagnostic diagnostic;
    if (Load(path, snapshot, diagnostic) == false)
    {
        if (diagnostic.Status == PlayableSnapshotStatus::UnsupportedRenderer)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "This World was prepared for the {} renderer, which the player cannot draw. Select Raster "
                            "in the Editor and prepare the World again.",
                            diagnostic.Renderer.GetView());
            return false;
        }
        LUDUS_LOG_ERROR(LOG_PLAYER, "Cannot read the cooked World. Prepare the World again and pass its .luplay file.");
        return false;
    }
    if (snapshot.Behaviors.IsEmpty() == false && shouldRunProjectBehavior == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Open this script-bound World through Editor Play, or pass --project-behavior for a World "
                        "you prepared with the paired project cooker.");
        return false;
    }
    for (const PlayerSpawn& spawn : snapshot.Spawns)
    {
        if (spawn.Entity != entity)
        {
            continue;
        }
        WalkingController walk;
        const WalkingController::StartStatus status = StartWalking(snapshot, spawn, walk);
        if (status != WalkingController::StartStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER, "Cannot start at spawn {}. {}", entity, DescribeCollisionRepair(status));
            return false;
        }
        gameplay::weather::WeatherSimulation weather;
        if (MountWeather(snapshot, spawn, weather) == false)
        {
            return false;
        }
        if (gShouldStop != 0)
        {
            return true;
        }
        platform::WindowManager manager;
        core::UniquePtr<platform::Window> window;
        constexpr uint32 WINDOW_WIDTH = 640;
        constexpr uint32 WINDOW_HEIGHT = 480;
        if (manager.Initialize({}) == false || manager.CreateWindow(
                                                   {
                                                       .Name = "Ludus First Person",
                                                       .Width = WINDOW_WIDTH,
                                                       .Height = WINDOW_HEIGHT,
                                                       .ShouldReceiveHostedRelativePointer = true,
                                                   },
                                                   window) == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER, "Could not open the game window. Start Play from a macOS desktop session.");
            return false;
        }
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        const rhi::DeviceDescription description = MakePlayerDeviceDescription();
        bool isSuccessful = false;
        if (rhi::CreateDevice({ .Name = "First Person", .Version = 1 },
                              window->GetNativeWindowInfo(),
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready)
        {
            PlayerRenderer renderer;
            isSuccessful =
                Play(snapshot, spawn, walk, renderer, *window, device, surface, weather, shouldVerifyFixture);
        }
        rhi::Shutdown();
        if (isSuccessful == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "Play could not finish. Check the Metal device and the cooked World, then try again.");
        }
        return isSuccessful;
    }
    LUDUS_LOG_ERROR(LOG_PLAYER,
                    "Spawn {} is missing. Choose an existing First Person Player and prepare the World again.",
                    entity);
    return false;
}

bool RunPackagedWorld(bool shouldVerifyFixture) noexcept
{
    // Finder launches the executable without arguments. Resolve the sealed resources
    // from the executable location so the app can start from any working directory.
    constexpr usize MAX_BUNDLE_PATH_BYTES = 4096;
    char executablePath[MAX_BUNDLE_PATH_BYTES]{};
    uint32 executableCapacity = MAX_BUNDLE_PATH_BYTES;
    if (_NSGetExecutablePath(executablePath, &executableCapacity) != 0)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Move the extracted app to a shorter path and open it again.");
        return false;
    }
    constexpr std::string_view EXECUTABLE_SUFFIX = ".app/Contents/MacOS/ludus_first_person_player";
    const std::string_view executable(executablePath);
    StaticString<MAX_BUNDLE_PATH_BYTES> resources;
    filesystem::Directory directory;
    filesystem::File spawn;
    if (executable.ends_with(EXECUTABLE_SUFFIX) == false ||
        resources.TryAssign(executable.substr(0, executable.size() - EXECUTABLE_SUFFIX.size())) != StringStatus::Ok ||
        resources.TryAppend(".app/Contents/Resources") != StringStatus::Ok ||
        directory.Open(resources.GetView()).Succeeded() == false ||
        directory.OpenRead("spawn.txt", spawn).Succeeded() == false || spawn.Size() == 0 ||
        spawn.Size() > content::scene_format::MAX_PLAYABLE_SPAWN_KEY_BYTES ||
        resources.TryAppend("/world.luplay") != StringStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot find the packaged World and spawn. Extract the full Release archive again.");
        return false;
    }
    uint8 spawnBytes[content::scene_format::MAX_PLAYABLE_SPAWN_KEY_BYTES]{};
    const usize spawnSize = static_cast<usize>(spawn.Size());
    const filesystem::ReadResult read = spawn.ReadAt(0, {spawnBytes, spawnSize});
    if (read.Outcome.Succeeded() == false || read.BytesRead != spawnSize)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Cannot read the packaged spawn. Extract the full Release archive again.");
        return false;
    }
    const std::string_view spawnKey(reinterpret_cast<const char*>(spawnBytes), spawnSize);
    return Run(resources.GetView(), spawnKey, shouldVerifyFixture, true);
}
} // namespace
int main(int argc, char** argv)
{
    struct sigaction stopAction{};
    stopAction.sa_handler = RequestStop;
    if (sigemptyset(&stopAction.sa_mask) != 0 || sigaction(SIGTERM, &stopAction, nullptr) != 0)
    {
        return 1;
    }
    logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    logging::LogSystem::Initialize(config);
    constexpr int REQUIRED_ARGUMENTS = 3;
    const std::string_view option = argc == REQUIRED_ARGUMENTS + 1 ? argv[REQUIRED_ARGUMENTS] : "";
    const bool shouldVerifyFixture = option == "--verify-fixture";
    const bool shouldRunProjectBehavior = option == "--project-behavior" || shouldVerifyFixture == true;
    bool isSuccessful = false;
    if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--verify-fixture"))
    {
        isSuccessful = RunPackagedWorld(argc == 2);
    }
    else if (argc == REQUIRED_ARGUMENTS || shouldRunProjectBehavior == true)
    {
        isSuccessful = Run(argv[1], argv[2], shouldVerifyFixture, shouldRunProjectBehavior);
    }
    else
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Usage: ludus_first_person_player <world.luplay> <spawn-entity> [--project-behavior]");
    }
    logging::LogSystem::Shutdown();
    return isSuccessful == true ? 0 : 1;
}
