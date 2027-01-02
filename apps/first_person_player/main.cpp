#include "ambience_trace.h"
#include "ambience_zone_playback.h"
#include "input_trial.h"
#include "player_ambience.h"
#include "player_ambience_listener.h"
#include "player_bindings.h"
#include "player_capture.h"
#include "player_device.h"
#include "player_graph_selection.h"
#include "player_pickup.h"
#include "player_prompt.h"
#include "player_render_text.h"
#include "player_renderer.h"
#include "player_route.h"
#include "player_scene.h"
#include "player_sky_control.h"
#include "player_sky_protocol.h"
#include "player_voxel_record.h"
#include "player_world.h"
#include "route_hitch.h"
#include "walk_trial.h"
#if defined(LUDUS_ROUTE_DRAWABLE_TEST)
#    include "tests/route_drawable.h"
#endif

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/hosted_capture.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/input/keyboard.h>
#include <ludus/platform/base/window.h>

#include <mach-o/dyld.h>
#include <signal.h>

#include <new>

#include <ludus/foundation/strings/static_string.hpp>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace first_person;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace camera = gameplay::camera;
LUDUS_DEFINE_LOG_CATEGORY(LOG_PLAYER, "FirstPersonPlayer");

volatile sig_atomic_t gShouldStop = 0;
/// A standalone capture launch (--capture-next-frame); unrequested otherwise.
PlayerCapture gCapture;
std::string_view gRasterTrialDirectory;
InputTrial gTrial;
#if defined(LUDUS_ROUTE_DRAWABLE_TEST)
bool shouldReadRouteDrawable = false;
#endif
constexpr std::string_view SKY_CONTROL_OPTION = "--sky-control";
std::string_view gSkyControlDirectory;
// World graph bindings (WB5): the cooked table, an explicit starting choice and the expected binding revision.
constexpr std::string_view BOUND_GRAPHS_OPTION = "--bound-graphs";
constexpr std::string_view GRAPH_OPTION = "--graph";
constexpr std::string_view CONFIGURATION_OPTION = "--configuration";
constexpr std::string_view BINDING_REVISION_OPTION = "--binding-revision";
constexpr std::string_view CHECK_BOUND_GRAPH_OPTION = "--check-bound-graph";
constexpr std::string_view PACKAGED_BOUND_GRAPHS = "/bound-graphs";
PlayerGraphSelection gGraphs;
bool shouldCheckBoundGraph = false;
// Render scripts (RS6): write each activation's values to the log, and development reports with them.
constexpr std::string_view TRACE_RENDER_LOGIC_OPTION = "--trace-render-logic";
RenderLogicTrace gRenderLogicTrace = RenderLogicTrace::Off;

// The supervisor requests a normal main-thread shutdown. The handler only latches it.
void RequestStop(int) noexcept
{
    gShouldStop = 1;
}

// Cocoa synchronizes a newly attached sink before dispatching pending activation events.
// Only a loss after the first acquisition interrupts a live trial.
enum class TrialFocus : uint8
{
    Waiting,
    Focused,
    Interrupted,
};

constexpr TrialFocus AdvanceTrialFocus(TrialFocus state, input::ResetReason reason) noexcept
{
    if (state == TrialFocus::Waiting && reason == input::ResetReason::FocusLost)
    {
        return TrialFocus::Waiting;
    }
    return state != TrialFocus::Interrupted && reason == input::ResetReason::FocusEntered ? TrialFocus::Focused
                                                                                          : TrialFocus::Interrupted;
}

static_assert(AdvanceTrialFocus(TrialFocus::Waiting, input::ResetReason::FocusLost) == TrialFocus::Waiting);
static_assert(AdvanceTrialFocus(TrialFocus::Waiting, input::ResetReason::FocusEntered) == TrialFocus::Focused);
static_assert(AdvanceTrialFocus(TrialFocus::Focused, input::ResetReason::FocusLost) == TrialFocus::Interrupted);
static_assert(AdvanceTrialFocus(TrialFocus::Interrupted, input::ResetReason::FocusEntered) == TrialFocus::Interrupted);
static_assert(AdvanceTrialFocus(TrialFocus::Waiting, input::ResetReason::Overflow) == TrialFocus::Interrupted);

struct Controls final
{
    input::InputSystem Actions;
    StaticArray<bool, static_cast<usize>(input::Key::Count)> IsDown{};
    TrialFocus Focus = TrialFocus::Waiting;
    bool ShouldJump = false;
    bool ShouldCapture = false;
    bool ShouldRelease = false;
    bool IsPointerCaptured = false;
};
constexpr input::ActionId INTERACT_ACTION = 0;
constexpr input::Binding INTERACT_BINDINGS[] = {
    { .Action = INTERACT_ACTION, .PhysicalKey = input::Key::KeyE },
    { .Action = FLASHLIGHT_ACTION, .PhysicalKey = input::Key::KeyF },
    { .Action = LANTERN_ACTION, .PhysicalKey = input::Key::KeyL },
};
void Record(void* context, const input::KeyboardRecord& record) noexcept
{
    Controls& controls = *static_cast<Controls*>(context);
    if (record.PhysicalKey == input::Key::KeyE || record.PhysicalKey == input::Key::KeyF ||
        record.PhysicalKey == input::Key::KeyL)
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
        controls.ShouldJump |= record.PhysicalKey == bindings::JUMP;
        controls.ShouldCapture |= record.PhysicalKey == bindings::CAPTURE;
        controls.ShouldRelease |= record.PhysicalKey == bindings::RELEASE;
    }
}
void ResetControls(void* context, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept
{
    Controls& controls = *static_cast<Controls*>(context);
    controls.Focus = AdvanceTrialFocus(controls.Focus, reason);
    controls.Actions.RequestReset(reason, baseline);
    controls.IsDown = {};
    controls.ShouldJump = false;
    controls.ShouldCapture = false;
    controls.ShouldRelease = false;
    // Cocoa gives the pointer back itself when the window loses focus.
    if (baseline.Focused == false)
    {
        controls.IsPointerCaptured = false;
    }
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

/// One pass of the Play loop for the editor's hosted capture bridge: requests are answered and a
/// capture is armed before the pass renders, and progress is reported after it, however it ends.
class HostedCaptureFrame final
{
public:
    HostedCaptureFrame(rhi::HostedGraphicsCapture& inoutCapture, rhi::DeviceHandle device) noexcept
        : mCapture(&inoutCapture)
    {
        mCapture->BeginFrame(device);
    }
    ~HostedCaptureFrame() noexcept
    {
        mCapture->EndFrame();
    }
    HostedCaptureFrame(const HostedCaptureFrame&) = delete;
    HostedCaptureFrame& operator=(const HostedCaptureFrame&) = delete;
    HostedCaptureFrame(HostedCaptureFrame&&) = delete;
    HostedCaptureFrame& operator=(HostedCaptureFrame&&) = delete;

private:
    rhi::HostedGraphicsCapture* mCapture;
};

/// Record the World the player renders in the editor's later captures of it.
void NameCapturedWorld(rhi::HostedGraphicsCapture& inoutCapture, const PlayerWorld& world) noexcept
{
    const std::string_view source = world.GetSource();
    if (inoutCapture.SetWorld({source.data(), source.size()}) == false)
    {
        LUDUS_LOG_WARN(LOG_PLAYER, "Captures of World {} will not name it: its path cannot be recorded.", source);
        static_cast<void>(inoutCapture.SetWorld({}));
    }
}

constexpr std::string_view WALK_OPTION = "--verify-walk";
WalkTrial gWalk;
AmbienceTrace gAmbienceTrace;
PlayerVoxelRecord gVoxelRecord;

/// Press the player's own keys, so the walk also checks the input map.
void DriveWalk(const WalkControls& walk, Controls& inoutControls, input::RelativePointerMotion& outMotion) noexcept
{
    const auto drive = [&inoutControls](input::Key key, bool isDown) {
        if (inoutControls.IsDown[static_cast<usize>(key)] != isDown)
        {
            Record(&inoutControls,
                   {
                       .Transition = isDown == true ? input::KeyTransition::Down : input::KeyTransition::Up,
                       .PhysicalKey = key,
                   });
        }
    };
    drive(bindings::FORWARD, walk.IsForwardDown);
    drive(bindings::JUMP, walk.IsJumpDown);
    drive(input::Key::KeyE, walk.IsInteractDown);
    outMotion = walk.Look;
}

/// Report a finished walk and save its path. True when the player reached the end of the plan.
[[nodiscard]] bool FinishWalk(const math::Vector3d& eyeWorld) noexcept
{
    if (gWalk.Publish(eyeWorld) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "No walk result saved. Start again with an empty writable directory.");
        return false;
    }
    const WalkOutcome outcome = gWalk.GetOutcome();
    if (outcome == WalkOutcome::Reached)
    {
        LUDUS_LOG_INFO(LOG_PLAYER, "Walk reached its destination at {} {} {}.", eyeWorld.X, eyeWorld.Y, eyeWorld.Z);
        return true;
    }
    LUDUS_LOG_ERROR(LOG_PLAYER,
                    "Walk {} at step {} of {}, eye {} {} {}. Compare the plan with the World's Static Colliders there.",
                    outcome == WalkOutcome::Stalled  ? "stalled"
                    : outcome == WalkOutcome::Missed ? "missed its destination"
                                                     : "ran out of time",
                    gWalk.GetStep(),
                    gWalk.GetStepCount(),
                    eyeWorld.X,
                    eyeWorld.Y,
                    eyeWorld.Z);
    return false;
}

/// Save what the walk was given to hear beside its path. A World without zones has nothing to save.
[[nodiscard]] bool FinishAmbience(PlayerAmbience& inoutAmbience) noexcept
{
    const AmbienceZonePlayback* zonesOrNull = inoutAmbience.GetZonesOrNull();
    const audio::AudioSystem* systemOrNull = inoutAmbience.GetSystemOrNull();
    if (zonesOrNull == nullptr || systemOrNull == nullptr)
    {
        return true;
    }
    Array<uint8> bytes;
    if (gAmbienceTrace.TryWrite(*zonesOrNull, *systemOrNull, bytes) == false ||
        gWalk.PublishRecord("ambience.json", bytes.AsView()) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "No ambience record saved. Start again with an empty writable directory.");
        return false;
    }
    return true;
}

/// Save what the walk's voxel edits did beside its path. A plan without voxel steps has nothing to save.
[[nodiscard]] bool FinishVoxels(const PlayerVoxels& voxels) noexcept
{
    if (gVoxelRecord.IsEmpty() == true)
    {
        return true;
    }
    Array<uint8> bytes;
    if (gVoxelRecord.TryWrite(voxels, bytes) == false || gWalk.PublishRecord("voxels.json", bytes.AsView()) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "No voxel record saved. Start again with an empty writable directory.");
        return false;
    }
    return true;
}

/// Time the current view and save its last frame. After a walk plan, that view is where the walk ended.
[[nodiscard]] bool
RunRasterTrial(PlayerWorld& inoutWorld, rhi::SurfaceHandle surface, const rr::ViewDescription& view) noexcept
{
    if (inoutWorld.Renderer.MeasureRaster(surface, gRasterTrialDirectory, inoutWorld.Scene, view) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Raster trial failed. Use a visible window, an empty output directory "
                        "and a device supporting frame and pass timestamps.");
        return false;
    }
    return true;
}

constexpr uint32 SWITCH_FIXTURE_END = 12;

bool DriveSwitchFixture(Controls& inoutControls,
                        gameplay::traversal::WalkingController& inoutWalk,
                        uint32 frame) noexcept
{
    using gameplay::traversal::WalkingController;
    constexpr math::Vector3d BLOCKED_EYE_WORLD{0, 1.6, -1.25};
    constexpr math::Vector3d CLEAR_EYE_WORLD{1.5, 1.6, -1.5};
    constexpr math::Vector3d NEIGHBOR_EYE_WORLD{2.8, 1.6, -0.6};
    constexpr uint32 PREPARE_BLOCKED = 3;
    constexpr uint32 BLOCKED_PRESS = 4;
    constexpr uint32 FIRST_TOGGLE = 6;
    constexpr uint32 FOCUS_LOST = 7;
    constexpr uint32 FOCUS_RETURNED = 8;
    constexpr uint32 SECOND_TOGGLE = 10;
    constexpr uint32 PREPARE_NEIGHBOR = 11;
    switch (frame)
    {
        case 1:
        case BLOCKED_PRESS:
        case FIRST_TOGGLE:
        case SECOND_TOGGLE:
        case SWITCH_FIXTURE_END:
            Record(&inoutControls, { .PhysicalKey = input::Key::KeyE });
            break;
        case 2:
            Record(&inoutControls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
            return inoutWalk.Place(CLEAR_EYE_WORLD) == WalkingController::StartStatus::Ready;
        case PREPARE_BLOCKED:
            Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
            return inoutWalk.Place(BLOCKED_EYE_WORLD) == WalkingController::StartStatus::Ready;
        case PREPARE_NEIGHBOR:
            Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
            return inoutWalk.Place(NEIGHBOR_EYE_WORLD) == WalkingController::StartStatus::Ready;
        case FOCUS_LOST:
            ResetControls(&inoutControls, input::ResetReason::FocusLost, {});
            break;
        case FOCUS_RETURNED: {
            input::FocusBaseline baseline{ .Focused = true };
            baseline.Keys[static_cast<usize>(input::Key::KeyE)] = true;
            ResetControls(&inoutControls, input::ResetReason::FocusEntered, baseline);
            Record(&inoutControls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
            break;
        }
        default:
            Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
            if (frame == BLOCKED_PRESS + 1)
            {
                return inoutWalk.Place(CLEAR_EYE_WORLD) == WalkingController::StartStatus::Ready;
            }
            break;
    }
    return true;
}

constexpr uint32 ROUTE_FIXTURE_FIRST_DOOR = 17;
constexpr uint32 ROUTE_FIXTURE_RETURN_DOOR = 21;
constexpr uint32 ROUTE_FIXTURE_END = 30;

void DrivePickupFixture(Controls& inoutControls, uint32 frame) noexcept
{
    // Hold E while entering, leaving and re-entering reach. Then collect and step to the door.
    constexpr uint32 APPROACH = 4;
    constexpr uint32 RETREAT = 10;
    constexpr uint32 RETURN = 12;
    constexpr uint32 STOP = 16;
    constexpr uint32 COLLECT = 17;
    constexpr uint32 ENTER = 21;
    constexpr uint32 EXIT = 25;
    inoutControls.IsDown[static_cast<usize>(bindings::FORWARD)] =
        (frame >= APPROACH && frame < RETREAT) || (frame >= RETURN && frame < STOP);
    inoutControls.IsDown[static_cast<usize>(bindings::BACKWARD)] = frame >= RETREAT && frame < RETURN;
    inoutControls.IsDown[static_cast<usize>(bindings::RIGHT)] = frame > COLLECT && frame < ENTER;
    if (frame == 1 || frame == COLLECT || frame == ENTER || frame == EXIT)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyE });
    }
    if (frame == RETREAT - 1 || frame == STOP - 1 || frame == COLLECT + 1 || frame == ENTER + 1)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
    }
    if (frame == STOP || frame == ENTER - 1 || frame == EXIT - 1 || frame == EXIT + 1)
    {
        Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
    }
}

void DriveFlashlightFixture(Controls& inoutControls, uint32 frame, input::RelativePointerMotion& outMotion) noexcept
{
    DrivePickupFixture(inoutControls, frame);
    constexpr uint32 BEFORE_PICKUP = 2;
    constexpr uint32 TURN_ON = 18;
    constexpr uint32 AIM = 22;
    constexpr uint32 TURN_OFF = 23;
    constexpr uint32 RETURN_ON = 27;
    constexpr uint32 TURN_COUNTS = 100;
    outMotion = {};
    if (frame == AIM)
    {
        outMotion.Horizontal = TURN_COUNTS;
    }
    if (frame == BEFORE_PICKUP || frame == TURN_ON || frame == TURN_OFF || frame == RETURN_ON)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyF });
    }
    else if (frame == TURN_ON + 1 || frame == RETURN_ON + 1)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyF, .Repeat = true });
    }
    else if (frame == BEFORE_PICKUP + 1 || frame == TURN_ON + 2 || frame == TURN_OFF + 1)
    {
        Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyF });
    }
}

void DriveRouteFixture(Controls& inoutControls, uint32 frame) noexcept
{
    constexpr uint32 OUT_OF_RANGE_PRESS = 1;
    constexpr uint32 WALK_START = 4;
    constexpr uint32 WALK_END = 16;
    constexpr uint32 STRAFE_START = 24;
    inoutControls.IsDown[static_cast<usize>(bindings::FORWARD)] = frame >= WALK_START && frame < WALK_END;
    inoutControls.IsDown[static_cast<usize>(bindings::RIGHT)] = frame >= STRAFE_START;
    if (frame == OUT_OF_RANGE_PRESS || frame == ROUTE_FIXTURE_FIRST_DOOR || frame == ROUTE_FIXTURE_RETURN_DOOR)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyE });
    }
    if (frame == ROUTE_FIXTURE_FIRST_DOOR + 1 || frame == ROUTE_FIXTURE_FIRST_DOOR + 2)
    {
        Record(&inoutControls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
    }
    constexpr uint32 HOLD_FRAMES = 3;
    if (frame == OUT_OF_RANGE_PRESS + 1 || frame == ROUTE_FIXTURE_FIRST_DOOR + HOLD_FRAMES ||
        frame == ROUTE_FIXTURE_RETURN_DOOR + 1)
    {
        Record(&inoutControls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
    }
}

bool ReportRouteFrame(PlayerWorld& inoutWorld,
                      const platform::NativeWindowInfo& native,
                      rhi::DeviceHandle device,
                      [[maybe_unused]] uint32 frame,
                      const RouteHitchTrial* hitchTrialOrNull) noexcept
{
    if (hitchTrialOrNull != nullptr && RecordRouteHitchBoundary(frame) == false)
    {
        return false;
    }
    uint32 rgb = 0;
    if (inoutWorld.Renderer.ReadFixturePixel(native.Width / 2, native.Height / 2, rgb) == false)
    {
        return false;
    }
#if defined(LUDUS_ROUTE_DRAWABLE_TEST)
    if (shouldReadRouteDrawable == true && ReportRouteDrawable(native, frame) == false)
    {
        return false;
    }
#endif
    rhi::StorageUsage usage;
    if (rhi::GetStorageUsage(device, usage) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    LUDUS_LOG_INFO(LOG_PLAYER,
                   "Route frame {} world {} spawn {} eye {} {} {} yaw {} rgb {} window {} resources {} peak {}",
                   frame,
                   inoutWorld.GetIdentity(),
                   inoutWorld.Spawn.Entity,
                   inoutWorld.EyeWorld.X,
                   inoutWorld.EyeWorld.Y,
                   inoutWorld.EyeWorld.Z,
                   inoutWorld.Aim.Yaw,
                   rgb,
                   reinterpret_cast<usize>(native.CocoaWindow),
                   usage.ResourceBytes,
                   usage.PeakResourceBytes);
    return true;
}

/// Start a World's render logic under the identity of its activation.
[[nodiscard]] bool
ActivateRenderLogic(PlayerWorld& inoutWorld, uint64 worldGeneration, const PlayerWorld* outgoingOrNull) noexcept
{
    const RenderLogicIdentity identity
    {
        .Generation = static_cast<uint32>(worldGeneration),
        .Capture = gCapture.IsRequested() == true ? 1U : 0U,
    };
    return inoutWorld.RenderLogic.Activate(identity,
                                           outgoingOrNull != nullptr ? &outgoingOrNull->RenderLogic : nullptr,
                                           gRenderLogicTrace);
}

struct TransitionFrame final
{
    /// The World on screen. Its compatible Project render values continue in the next one.
    const PlayerWorld& Outgoing;
    uint64 Generation = 0;
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::FrameTarget Target;
    float32 FadeOpacity = 0;
};

[[nodiscard]] core::UniquePtr<PlayerWorld>
PrepareDestination(const PlayerRoute& route, WorldDestination destination, bool shouldRunProjectBehavior) noexcept
{
    String path;
    core::UniquePtr<PlayerWorld> world;
    world.Reset(new (std::nothrow) PlayerWorld);
    if (world.Get() == nullptr || route.FindSnapshot(destination.World, path) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot obtain World {}. Check the route's World entry and available memory.",
                        destination.World);
        return {};
    }
    if (world->Prepare(path.GetView(), destination.Spawn, shouldRunProjectBehavior) == false)
    {
        return {};
    }
    if (world->GetIdentity() != destination.World)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Expected World {}, but {} contains {}. Correct the World entry in the route.",
                        destination.World,
                        path.GetView(),
                        world->GetIdentity());
        return {};
    }
    return world;
}

/// Present the updated view, waiting a bounded time for a free buffer. An Editor viewport can hold every buffer for a
/// moment. A skipped frame encodes nothing, so the same view is presented again. NotReady means that the wait ended.
[[nodiscard]] rhi::RasterStatus
PresentWhenReady(PlayerRenderer& inoutRenderer, rhi::SurfaceHandle surface, float32 fadeOpacity) noexcept
{
    constexpr uint64 WAIT = time::NANOSECONDS_PER_SECOND;
    const uint64 start = time::NowTicks();
    rhi::RasterStatus presented = inoutRenderer.Present(surface, fadeOpacity);
    while (presented == rhi::RasterStatus::NotReady && time::NowTicks() - start < WAIT)
    {
        threading::SleepFor(time::Milliseconds(1));
        presented = inoutRenderer.Present(surface, fadeOpacity);
    }
    return presented;
}

[[nodiscard]] core::UniquePtr<PlayerWorld> EnterDoorway(PlayerRoute& inoutRoute,
                                                        WorldDestination destination,
                                                        const TransitionFrame& frame,
                                                        bool shouldRunProjectBehavior,
                                                        bool shouldVerifyFixture) noexcept
{
    core::UniquePtr<PlayerWorld> candidate = PrepareDestination(inoutRoute, destination, shouldRunProjectBehavior);
    // The destination starts with its own authored default graph; a rejection keeps the current World and graph.
    if (candidate.Get() == nullptr || gGraphs.Apply(*candidate, false) == false)
    {
        return {};
    }
    rr::ViewDescription view;
    if (candidate->Open(frame.Device, shouldVerifyFixture, &inoutRoute, frame.Outgoing.Flashlight.GetState()) ==
            false ||
        candidate->Renderer.Resize(frame.Target.Width, frame.Target.Height) == false ||
        candidate->BuildView(frame.Target, 0, view) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot set up the view for World {}. Check the prepared World and GPU budget.",
                        destination.World);
        return {};
    }
    static_cast<void>(candidate->Scene.SampleLightFlicker(0));
    if (ActivateRenderLogic(*candidate, frame.Generation, &frame.Outgoing) == false)
    {
        return {};
    }
    static_cast<void>(candidate->RenderLogic.BeginRender(candidate->Renderer, RENDER_LOGIC_CAMERA, {}));
    if (candidate->Renderer.Update(candidate->Scene, view, candidate->Simulation.GetGeometryRevision()) !=
        rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "The {} graph rejected World {}. Check its materials, lights, graph coverage and GPU budget, "
                        "then prepare it again.",
                        candidate->Renderer.HasCookedGraph() == true ? "bound" : "Raster",
                        destination.World);
        return {};
    }
    if (PresentWhenReady(candidate->Renderer, frame.Surface, frame.FadeOpacity) != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot present World {}. Keep the game window visible and press E to retry.",
                        destination.World);
        return {};
    }
    candidate->RenderLogic.OnPresented(candidate->Renderer);
    return candidate;
}

bool Play(core::UniquePtr<PlayerWorld>& inoutActive,
          std::string_view launchPath,
          platform::Window& inoutWindow,
          rhi::DeviceHandle device,
          rhi::SurfaceHandle surface,
          rhi::HostedGraphicsCapture& inoutHostedCapture,
          PlayerRoute* routeOrNull,
          bool shouldVerifyFixture,
          bool shouldRunProjectBehavior,
          RouteHitchTrial* hitchTrialOrNull) noexcept
{
    // Route snapshots are siblings of the manifest. Keep their audio owner outside the replaceable World.
    PlayerAmbience ambience;
    ambience.SetSnapshotPath(launchPath);
    uint64 worldGeneration = 1;
    if (inoutActive->Open(device, shouldVerifyFixture, routeOrNull) == false ||
        ActivateRenderLogic(*inoutActive, worldGeneration, nullptr) == false)
    {
        return false;
    }
    inoutActive->Flashlight.Report();
    const bool isTrial = gTrial.IsEnabled();
    if (isTrial == true && (inoutActive->GetIdentity() != "response-doorway" ||
                            inoutActive->Renderer.PrepareResponseMarker(gTrial.IsLower()) == false))
    {
        LUDUS_LOG_ERROR(
            LOG_PLAYER,
            "Input trial requires the response-doorway fixture and Metal overlay. Rebuild the fixture and player.");
        return false;
    }
#if defined(LUDUS_ROUTE_DRAWABLE_TEST)
    if (shouldReadRouteDrawable == true && ObserveRouteDrawable(inoutWindow.GetNativeWindowInfo()) == false)
    {
        return false;
    }
#endif
    NameCapturedWorld(inoutHostedCapture, *inoutActive);
    inoutActive->Behavior.SetDebugTarget(inoutWindow.GetNativeWindowInfo().HostedSurfaceOrNull, worldGeneration);
    PlayerRenderText renderText;
    const bool shouldLogRenderText = gRenderLogicTrace == RenderLogicTrace::On;
    renderText.SetTarget(inoutWindow.GetNativeWindowInfo().HostedSurfaceOrNull, worldGeneration, shouldLogRenderText);
    inoutActive->RenderLogic.SetText(&renderText);
    Controls controls;
    if (controls.Actions.IsValid() == false ||
        controls.Actions.ReplaceBindings({INTERACT_BINDINGS}) != input::BindingStatus::Ok)
    {
        return false;
    }
    uint64 inputStep = 0;
    float64 simulationSeconds = 0;
    float64 stagedUtcDays = inoutActive->SkyClock.GetUtcDays(simulationSeconds);
    PlayerSkyControl skyControl;
    const bool hasSessionControls =
        gSkyControlDirectory.empty() == false &&
        (inoutActive->Snapshot.Earth.Lights.IsEmpty() == false || inoutActive->Simulation.Weather.IsMounted() == true);
    if (hasSessionControls == true && skyControl.Open(gSkyControlDirectory) == false)
    {
        LUDUS_LOG_WARN(LOG_PLAYER, "Session controls could not connect. Restart Play to reopen the controls.");
    }
    const InputAttachment inputAttachment{inoutWindow};
    uint32 width = 0;
    uint32 height = 0;
    uint32 frames = 0;
    bool hasPresented = false;
    bool hasVisibleFrame = false;
    uint64 previous = time::NowTicks();
    uint64 trialFocusStart = 0;
    uint32 firstWorldFrame = 0;
    DoorPrompt prompt = DoorPrompt::None;
    PlayerPrompt titlePrompt;
    const WorldDoorway* promptedDoorwayOrNull = nullptr;
    uint32 nextSwitchFixtureFrame = 0;
    DoorwayTransition transition;
    const bool shouldVerifyRoute = shouldVerifyFixture == true && routeOrNull != nullptr;
    while (gShouldStop == 0)
    {
        if (isTrial == true && gTrial.Pace() == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER, "Frame pacing failed. Check the system timer and restart the trial.");
            return false;
        }
        if (inoutWindow.HandleEvent({}) == false)
        {
            break;
        }
        const platform::NativeWindowInfo native = inoutWindow.GetNativeWindowInfo();
        // The window was pumped above; the editor's capture requests are answered before this pass renders.
        const HostedCaptureFrame hostedCaptureFrame{inoutHostedCapture, device};
        const uint64 now = time::NowTicks();
        constexpr float64 TICK_SECONDS = 1.0 / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
        if (isTrial == true && (native.Width < MIN_TRIAL_EXTENT || native.Height < MIN_TRIAL_EXTENT ||
                                (hasPresented == true && (width != native.Width || height != native.Height ||
                                                          controls.Focus == TrialFocus::Interrupted))))
        {
            LUDUS_LOG_ERROR(LOG_PLAYER, "Input trial interrupted. Repeat with the window focused and its size fixed.");
            return false;
        }
        if (isTrial == true && gTrial.IsScripted() == false && hasPresented == true &&
            controls.Focus == TrialFocus::Waiting)
        {
            constexpr uint64 FOCUS_TIMEOUT = 30 * time::NANOSECONDS_PER_SECOND;
            if (now - trialFocusStart >= FOCUS_TIMEOUT)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER, "No keyboard focus. Restart the trial and click the game window.");
                return false;
            }
            continue;
        }
        const float64 frameSeconds = static_cast<float64>(now - previous) / time::NANOSECONDS_PER_SECOND;
        previous = now;
        PlayerWorld& world = *inoutActive;
        const bool wasPaused = skyControl.IsPaused();
        skyControl.ReadCommand(simulationSeconds, world.SkyClock);
        const bool isPaused = skyControl.IsPaused();
        if (isPaused != wasPaused)
        {
            world.Simulation.SetPaused(isPaused);
        }
        const bool isVisible = native.Width != 0 && native.Height != 0;
        const bool shouldStep = isVisible == true && skyControl.TakeStep() == true;
        const bool shouldSimulate = isVisible == true && (isPaused == false || shouldStep == true);
        const bool isTickScripted = isTrial == true || gWalk.IsEnabled() == true;
        const float64 elapsed = shouldStep == true || shouldVerifyFixture == true || isTickScripted == true
                                    ? TICK_SECONDS
                                : shouldSimulate == true && wasPaused == false && hasPresented == true ? frameSeconds
                                                                                                       : 0;
        const uint64 previousGeometryRevision = world.Simulation.GetGeometryRevision();
        const uint64 previousVoxelRevision = world.Simulation.Voxels.GetRevision();
        const uint64 previousTick = world.Simulation.GetTick();
        // A scripted fixture presents tick zero first. Real-time frames, including hidden and paused frames,
        // go through the same bounded World driver so no presentation interval is consumed twice.
        bool hasAdvanced = true;
        if (shouldStep == true)
        {
            hasAdvanced = world.Simulation.Step();
        }
        else if (shouldVerifyFixture == true || isTickScripted == true)
        {
            if (shouldSimulate == true && (isTickScripted == true || frames > firstWorldFrame))
            {
                hasAdvanced = world.Simulation.AdvanceScriptedTick();
            }
        }
        else
        {
            hasAdvanced = world.Simulation.Advance({now}, isVisible);
        }
        if (hasAdvanced == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "Play could not finish its fixed tick. Check the climate in Environment, reduce the pool "
                            "depth or increase its surface dimensions, then prepare the World again.");
            return false;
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
                world.Renderer.Resize(width, height) == false)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER,
                                "Cannot prepare the Metal drawable. Reopen Play in a Metal-capable window.");
                return false;
            }
        }
        if (controls.ShouldCapture == true)
        {
            if (native.System == platform::WindowSystem::Cocoa)
            {
                controls.IsPointerCaptured = inoutWindow.TryCaptureRelativePointer();
                if (controls.IsPointerCaptured == false)
                {
                    LUDUS_LOG_INFO(LOG_PLAYER, "Focus the game window and press Enter to capture the pointer.");
                }
            }
            controls.ShouldCapture = false;
        }
        if (controls.ShouldRelease == true)
        {
            inoutWindow.ReleaseRelativePointer();
            controls.IsPointerCaptured = false;
            controls.ShouldRelease = false;
        }
        if (hasPresented == true)
        {
            titlePrompt.ShowControls(native, controls.IsPointerCaptured);
        }
        input::RelativePointerMotion motion = inoutWindow.TakeRelativePointerMotion();
        if (isPaused == true || wasPaused == true)
        {
            ResetControls(&controls, input::ResetReason::FocusEntered, { .Focused = true });
            motion = {};
        }
        constexpr uint32 FIXTURE_WALK_FRAMES = 60;
        constexpr uint32 FIXTURE_JUMP_FRAME = 2;
        constexpr uint32 FIXTURE_LOOK_FRAME = FIXTURE_WALK_FRAMES * 2;
        constexpr uint32 FIRST_INTERACT_FRAME = 1;
        constexpr uint32 FIRST_INTERACT_RELEASE_FRAME = 4;
        constexpr uint32 SECOND_INTERACT_FRAME = 6;
        const bool shouldVerifySwitch =
            shouldVerifyFixture == true && shouldVerifyRoute == false && world.Snapshot.Switches.IsEmpty() == false;
        const bool shouldVerifySequence =
            shouldVerifyFixture == true && shouldVerifyRoute == false && world.Snapshot.Sequences.IsEmpty() == false;
        const bool shouldVerifyBehavior = shouldVerifyFixture == true && world.Snapshot.Behaviors.IsEmpty() == false;
        const bool shouldVerifyFlicker = shouldVerifyFixture == true && shouldVerifyRoute == false &&
                                         world.Scene.LightFlickers.IsEmpty() == false && shouldVerifyBehavior == false;
        if (gWalk.IsEnabled() == true)
        {
            motion = {};
            if (hasPresented == true)
            {
                const WalkPose pose
                {
                    .EyeWorld = world.EyeWorld,
                    .Yaw = world.Aim.Yaw,
                    .SpeedMetresPerSecond = world.Spawn.Speed,
                };
                const WalkControls walk = gWalk.Sample(pose);
                DriveWalk(walk, controls, motion);
                if (gVoxelRecord.Apply(walk.Voxels,
                                       world.Simulation.GetTick(),
                                       world.Simulation.Voxels,
                                       world.Walk,
                                       world.Scene) == false)
                {
                    LUDUS_LOG_ERROR(LOG_PLAYER, "No memory to record the voxel edits. Shorten the walk plan.");
                    return false;
                }
                if (gWalk.GetOutcome() != WalkOutcome::Walking)
                {
                    const bool hasReached = FinishWalk(world.EyeWorld);
                    // No time passes, so this is the view that the last frame drew.
                    rr::ViewDescription lastView;
                    return FinishAmbience(ambience) == true && FinishVoxels(world.Simulation.Voxels) == true &&
                           (gRasterTrialDirectory.empty() == true ||
                            (world.BuildView({ .Width = width, .Height = height }, 0, lastView) == true &&
                             RunRasterTrial(world, surface, lastView) == true)) &&
                           hasReached == true;
                }
            }
        }
        else if (shouldVerifyRoute == true)
        {
            if (world.Flashlight.GetPickupOrNull() != nullptr ||
                world.Flashlight.GetState() != FlashlightState::Available)
            {
                DriveFlashlightFixture(controls, frames, motion);
            }
            else if (routeOrNull->GetPickups().IsEmpty() == false)
            {
                DrivePickupFixture(controls, frames);
            }
            else
            {
                DriveRouteFixture(controls, frames);
            }
            if (hitchTrialOrNull != nullptr)
            {
                hitchTrialOrNull->RecordProbe(frames, ROUTE_FIXTURE_FIRST_DOOR);
            }
        }
        else if (shouldVerifySwitch == true)
        {
            if (frames == nextSwitchFixtureFrame)
            {
                ++nextSwitchFixtureFrame;
                if (DriveSwitchFixture(controls, world.Walk, frames) == false)
                {
                    return false;
                }
            }
        }
        else if (shouldVerifySequence == true)
        {
            if (frames == FIRST_INTERACT_FRAME)
            {
                Record(&controls, { .PhysicalKey = input::Key::KeyE });
            }
            else if (frames == FIRST_INTERACT_FRAME + 1)
            {
                Record(&controls, { .PhysicalKey = input::Key::KeyE, .Repeat = true });
            }
            else if (frames == FIRST_INTERACT_RELEASE_FRAME)
            {
                Record(&controls, { .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE });
            }
        }
        else if (shouldVerifyFixture == true && shouldVerifyFlicker == false)
        {
            controls.IsDown[static_cast<usize>(bindings::FORWARD)] = frames > 0 && frames < FIXTURE_WALK_FRAMES;
            controls.IsDown[static_cast<usize>(bindings::RIGHT)] = frames >= FIXTURE_WALK_FRAMES;
            controls.ShouldJump = frames == FIXTURE_JUMP_FRAME;
            motion.Horizontal = frames == FIXTURE_LOOK_FRAME ? 1 : 0;
            if (shouldVerifyBehavior == true)
            {
                if (frames <= SECOND_INTERACT_FRAME)
                {
                    controls.IsDown[static_cast<usize>(bindings::FORWARD)] = false;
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
        const math::Vector3d priorEyeWorld = world.EyeWorld;
        bool hasFlashlightChange = false;
        PickupBinding* stagedPickupOrNull = nullptr;
        bool hasSequenceChange = false;
        BehaviorStage behaviorStage;
        bool hasSwitchChange = false;
        if (shouldSimulate == true)
        {
            const auto axis = [&](input::Key positive, input::Key negative) {
                return static_cast<float32>(controls.IsDown[static_cast<usize>(positive)]) -
                       static_cast<float32>(controls.IsDown[static_cast<usize>(negative)]);
            };
            TrialInput sample{motion,
                              axis(bindings::FORWARD, bindings::BACKWARD),
                              axis(bindings::RIGHT, bindings::LEFT)};
            if (isTrial == true)
            {
                sample = gTrial.Sample(sample, inputStep + 1);
                motion = sample.Look;
                controls.ShouldJump = false;
            }
            constexpr float64 SHOT_SEEK_RATE = 4;
            const bool isShotPlaying = world.CameraShots.IsPlaying();
            const float32 shotSeek = sample.Right;
            if (isShotPlaying == true)
            {
                // The player stands still behind a saved shot. Left and right scrub it instead.
                motion = {};
                sample.Forward = 0;
                sample.Right = 0;
                controls.ShouldJump = false;
            }
            if (camera::TryAdvanceControlView(world.Aim,
                                              {{motion.Horizontal, motion.Vertical}, {}},
                                              LOOK_SETTINGS,
                                              elapsed,
                                              world.Aim) != camera::CameraStatus::Success)
            {
                return false;
            }
            math::Vector3 forwardWorld;
            if (camera::TryComputeMovementForward(world.Aim, forwardWorld) != camera::CameraStatus::Success)
            {
                return false;
            }
            math::Vector3 movementWorld =
                forwardWorld * sample.Forward + math::Cross(forwardWorld, {0, 1, 0}) * sample.Right;
            movementWorld = movementWorld * (world.Spawn.Speed / math::Max(1.0F, math::Length(movementWorld)));
            world.EyeWorld = world.Walk.Advance({static_cast<float64>(movementWorld.X),
                                                 static_cast<float64>(movementWorld.Y),
                                                 static_cast<float64>(movementWorld.Z)},
                                                elapsed,
                                                controls.ShouldJump);
            if (isTrial == true &&
                gTrial.RecordPose(world.EyeWorld, world.Aim.Yaw, world.Aim.Pitch, movementWorld) == true)
            {
                world.Renderer.LightResponseMarker();
            }
            controls.ShouldJump = false;
            input::ActionState interact;
            if (controls.Actions.ConsumeStep(++inputStep) != input::StepStatus::Ok ||
                controls.Actions.GetAction(INTERACT_ACTION, interact) != input::ActionStatus::Ok)
            {
                return false;
            }
            const WorldDoorway* doorwayOrNull = routeOrNull != nullptr && hasPresented == true && isShotPlaying == false
                                                    ? routeOrNull->FindDoorway(world.GetIdentity(), world.EyeWorld)
                                                    : nullptr;
            PickupBinding* pickupOrNull = hasPresented == true && doorwayOrNull == nullptr &&
                                                  transition.IsActive() == false && isShotPlaying == false
                                              ? world.Pickups.FindReachableOrNull(world.EyeWorld, world.Walk)
                                              : nullptr;
            const SwitchProbe switchProbe =
                hasPresented == true ? world.Switches.Probe(world.EyeWorld, world.Walk) : SwitchProbe{};
            const bool hasInteractionEdge = hasPresented == true && interact.Pressed == true &&
                                            doorwayOrNull == nullptr && transition.IsActive() == false &&
                                            isShotPlaying == false;
            const bool hasUnclaimedEntityPress = hasInteractionEdge == true && pickupOrNull == nullptr;
            constexpr float64 MAX_INTERACT_REACH =
                static_cast<float64>(content::scene_format::MAX_PLAYABLE_INTERACT_REACH_METRES);
            constexpr float64 MAX_INTERACT_REACH_SQUARED = MAX_INTERACT_REACH * MAX_INTERACT_REACH;
            const float64 behaviorDistanceSquared = hasPresented == true
                                                        ? world.Behavior.GetReachableDistanceSquared(world.EyeWorld)
                                                        : MAX_INTERACT_REACH_SQUARED + 1;
            const bool isSwitchReachable =
                switchProbe.Decision == SwitchDecision::Ready && switchProbe.DistanceSquared <= behaviorDistanceSquared;
            const bool hasProjectBehavior = behaviorDistanceSquared <= MAX_INTERACT_REACH_SQUARED;
            const DoorPrompt nextPrompt = doorwayOrNull != nullptr     ? DoorPrompt::Interact
                                          : pickupOrNull != nullptr    ? DoorPrompt::Pickup
                                          : isSwitchReachable == true  ? DoorPrompt::ToggleLight
                                          : hasProjectBehavior == true ? DoorPrompt::UseBehavior
                                                                       : DoorPrompt::None;
            if (nextPrompt != prompt || doorwayOrNull != promptedDoorwayOrNull)
            {
                titlePrompt.Show(native, nextPrompt);
                if (shouldVerifyRoute == true && doorwayOrNull != nullptr)
                {
                    LUDUS_LOG_INFO(LOG_PLAYER,
                                   "Route prompt for World {} at frame {}.",
                                   doorwayOrNull->Destination.World,
                                   frames);
                }
                if (shouldVerifyRoute == true && (prompt == DoorPrompt::Pickup || nextPrompt == DoorPrompt::Pickup))
                {
                    LUDUS_LOG_INFO(LOG_PLAYER,
                                   "Pickup prompt {} at frame {}.",
                                   nextPrompt == DoorPrompt::Pickup ? "shown" : "cleared",
                                   frames);
                }
                prompt = nextPrompt;
                promptedDoorwayOrNull = doorwayOrNull;
            }
            if (hasPresented == true)
            {
                world.Switches.ObserveInput(interact, inputStep);
            }
            if (doorwayOrNull != nullptr && interact.Pressed == true && transition.IsActive() == false)
            {
                transition.Begin(*doorwayOrNull);
            }
            const WorldDestination* destinationOrNull = transition.TakeDestinationOrNull();
            if (destinationOrNull != nullptr)
            {
                const TransitionFrame frame{world,
                                            worldGeneration + 1,
                                            device,
                                            surface,
                                            { .Width = width, .Height = height },
                                            transition.GetOpacity()};
                core::UniquePtr<PlayerWorld> candidate = EnterDoorway(*routeOrNull,
                                                                      *destinationOrNull,
                                                                      frame,
                                                                      shouldRunProjectBehavior,
                                                                      shouldVerifyFixture);
                previous = time::NowTicks();
                if (candidate.Get() != nullptr)
                {
                    // The replacement has presented on the same surface. Only now retire the previous World.
                    transition.OnPresented();
                    world.Behavior.SetDebugTarget(nullptr, worldGeneration);
                    ++worldGeneration;
                    candidate->Flashlight.Report();
                    candidate->Behavior.SetDebugTarget(native.HostedSurfaceOrNull, worldGeneration);
                    world.RenderLogic.SetText(nullptr);
                    renderText.SetTarget(native.HostedSurfaceOrNull, worldGeneration, shouldLogRenderText);
                    candidate->RenderLogic.SetText(&renderText);
                    candidate->Simulation.SetPaused(isPaused);
                    ambience.OnWorldActivated();
                    inoutActive = Move(candidate);
                    gAmbienceTrace = {}; // The record covers the World that the walk ends in.
                    NameCapturedWorld(inoutHostedCapture, *inoutActive);
                    simulationSeconds = 0;
                    stagedUtcDays = inoutActive->SkyClock.GetUtcDays(simulationSeconds);
                    firstWorldFrame = frames;
                    controls.IsDown = {};
                    controls.ShouldJump = false;
                    prompt = DoorPrompt::None;
                    promptedDoorwayOrNull = nullptr;
                    titlePrompt.Show(native, DoorPrompt::None);
                    LUDUS_LOG_INFO(LOG_PLAYER,
                                   "Entered World {} at spawn {}.",
                                   inoutActive->GetIdentity(),
                                   inoutActive->Spawn.Entity);
                    if (shouldVerifyRoute == true)
                    {
                        if (ReportRouteFrame(*inoutActive, native, device, frames, hitchTrialOrNull) == false)
                        {
                            return false;
                        }
                        ++frames;
                    }
                    continue;
                }
                titlePrompt.Show(native, DoorPrompt::Repair);
            }
            simulationSeconds = static_cast<float64>(world.Simulation.GetElapsedTicks()) * TICK_SECONDS;
            if (pickupOrNull != nullptr && hasInteractionEdge == true)
            {
                stagedPickupOrNull = pickupOrNull;
                stagedPickupOrNull->SetExcluded(true, world.Scene);
                hasFlashlightChange = world.Flashlight.StagePickup(*stagedPickupOrNull, world.Scene);
            }
            if (isShotPlaying == true && interact.Pressed == true)
            {
                world.CameraShots.Stop();
            }
            else if (isShotPlaying == true)
            {
                world.CameraShots.Seek(static_cast<float64>(shotSeek) * SHOT_SEEK_RATE * elapsed, simulationSeconds);
            }
            const float64 otherDistanceSquared =
                isSwitchReachable == true ? switchProbe.DistanceSquared : behaviorDistanceSquared;
            const float64 shotDistanceSquared =
                world.CameraShots.GetReachableDistanceSquared(world.EyeWorld, otherDistanceSquared);
            const bool hasObjectInteraction =
                hasUnclaimedEntityPress == true && world.Sequences.Interact(
                {
                    .EyeWorld = world.EyeWorld,
                    .SimulationSeconds = simulationSeconds,
                    .OtherDistanceSquared = shotDistanceSquared,
                }) == true;
            const bool hasSequenceInteraction =
                hasObjectInteraction == true ||
                (hasUnclaimedEntityPress == true && shotDistanceSquared < otherDistanceSquared &&
                 world.CameraShots.Start(world.EyeWorld, simulationSeconds) == true);
            const bool hasUnclaimedPress = hasUnclaimedEntityPress == true && hasSequenceInteraction == false;
            hasSwitchChange = hasUnclaimedPress == true && (isSwitchReachable == true || hasProjectBehavior == false) &&
                              world.Switches.Stage(switchProbe, inputStep, world.Scene) == true;
            if (hasUnclaimedPress == true && isSwitchReachable == false)
            {
                behaviorStage = world.Behavior.Interact(world.EyeWorld, inputStep, world.Scene);
            }
            // Interact wins a simultaneous press. One provider transaction owns the candidate frame.
            if (hasPresented == true && interact.Pressed == false && transition.IsActive() == false)
            {
                const PlayerBehaviorBinding* carriedOrNull = world.Flashlight.GetPressedOrNull(controls.Actions);
                if (carriedOrNull != nullptr)
                {
                    behaviorStage = world.Behavior.Interact(world.EyeWorld, inputStep, world.Scene, carriedOrNull);
                    hasFlashlightChange = behaviorStage.HasLightChange;
                }
            }
            hasSequenceChange = world.Sequences.Stage(simulationSeconds, world.Scene, world.Walk);
        }
        const bool hasShotChange =
            world.CameraShots.Stage(simulationSeconds, static_cast<float32>(width) / static_cast<float32>(height));
        const bool hasInteractionLightChange =
            hasSwitchChange == true || behaviorStage.HasLightChange == true || hasFlashlightChange == true;
        const float64 utcDays = world.SkyClock.GetUtcDays(simulationSeconds);
        const bool hasSkyChange = world.Snapshot.Earth.Lights.IsEmpty() == false &&
                                  (utcDays != stagedUtcDays || behaviorStage.HasLightChange == true);
        if (hasSkyChange == true && world.SampleEarthSky(utcDays) == false)
        {
            return false;
        }
        const bool hasFlickerChange = (shouldSimulate == true || hasSkyChange == true) &&
                                      world.Scene.SampleLightFlicker(simulationSeconds) == true;
        const bool hasGeometryChange = previousGeometryRevision != world.Simulation.GetGeometryRevision();
        const bool hasBoxChange = world.Simulation.Voxels.SyncBoxes(world.Scene);
        // A voxel edit also shows or hides the items of palette materials.
        const bool hasInstanceChange = stagedPickupOrNull != nullptr || hasSequenceChange == true ||
                                       behaviorStage.HasDoorChange == true || hasBoxChange == true ||
                                       previousVoxelRevision != world.Simulation.Voxels.GetRevision();
        const bool hasCameraChange = isResized == true || hasPresented == false || hasShotChange == true ||
                                     world.EyeWorld != priorEyeWorld ||
                                     (shouldSimulate == true && (motion.Horizontal != 0 || motion.Vertical != 0));
        const bool hasLightChange =
            hasInteractionLightChange == true || hasFlickerChange == true || hasSkyChange == true ||
            (hasCameraChange == true && world.Flashlight.GetState() == FlashlightState::CarriedOn);
        const uint32 renderLogicChanges = (shouldSimulate == true ? RENDER_LOGIC_TIME : 0) |
                                          (hasCameraChange == true ? RENDER_LOGIC_CAMERA : 0) |
                                          (hasLightChange == true ? RENDER_LOGIC_LIGHTS : 0) |
                                          (hasInstanceChange == true ? RENDER_LOGIC_INSTANCES : 0) |
                                          (hasGeometryChange == true ? RENDER_LOGIC_GEOMETRY : 0);
        // Scripts see every presented frame, also one that repeats the last view.
        const bool hasRenderLogicChange = world.RenderLogic.BeginRender(
            world.Renderer,
            renderLogicChanges,
            {
                .PresentationSeconds = elapsed,
                .SimulationSeconds = static_cast<float64>(world.Simulation.GetTick() - previousTick) * TICK_SECONDS,
            });
        rr::ViewDescription view;
        if (hasRenderLogicChange == true || hasInstanceChange == true || hasInteractionLightChange == true ||
            hasFlickerChange == true || hasGeometryChange == true || isResized == true || hasPresented == false ||
            hasShotChange == true || world.EyeWorld != priorEyeWorld ||
            (shouldSimulate == true &&
             (motion.Horizontal != 0 || motion.Vertical != 0 || world.HasAnimatedAtmosphere() == true)) ||
            hasSkyChange == true)
        {
            if (world.BuildView({ .Width = width, .Height = height }, elapsed, view) == false)
            {
                return false;
            }
            const uint64 updateStart = time::NowTicks();
            rhi::RasterStatus updated = world.Renderer.Update(world.Scene,
                                                              view,
                                                              world.Simulation.GetGeometryRevision(),
                                                              hasLightChange,
                                                              hasInstanceChange);
            gVoxelRecord.RecordUpdate(static_cast<float64>(time::NowTicks() - updateStart) /
                                      static_cast<float64>(time::NANOSECONDS_PER_SECOND));
            if (behaviorStage.HasLightChange == true || behaviorStage.HasDoorChange == true)
            {
                world.Behavior.Finish(updated == rhi::RasterStatus::Ready, world.Scene, world.Walk);
            }
            if (hasFlashlightChange == true)
            {
                world.Flashlight.Finish(updated == rhi::RasterStatus::Ready, world.Scene);
            }
            if (hasSwitchChange == true)
            {
                world.Switches.Finish(updated == rhi::RasterStatus::Ready, world.Scene);
            }
            if (hasSequenceChange == true)
            {
                world.Sequences.Finish(updated == rhi::RasterStatus::Ready, world.Scene, world.Walk);
            }
            if (hasShotChange == true)
            {
                world.CameraShots.Finish(updated == rhi::RasterStatus::Ready);
                if (updated != rhi::RasterStatus::Ready &&
                    world.BuildView({ .Width = width, .Height = height }, 0, view) == false)
                {
                    return false;
                }
            }
            if (stagedPickupOrNull != nullptr)
            {
                stagedPickupOrNull->Finish(updated == rhi::RasterStatus::Ready, world.Scene);
                if (updated == rhi::RasterStatus::Ready)
                {
                    prompt = DoorPrompt::None;
                    titlePrompt.Show(native, prompt);
                    if (shouldVerifyRoute == true)
                    {
                        LUDUS_LOG_INFO(LOG_PLAYER, "Pickup prompt cleared at frame {}.", frames);
                    }
                }
            }
            if ((hasInteractionLightChange == true || hasInstanceChange == true || hasShotChange == true) &&
                updated != rhi::RasterStatus::Ready)
            {
                if (hasSkyChange == true && (world.SampleEarthSky(utcDays) == false ||
                                             world.BuildView({ .Width = width, .Height = height }, 0, view) == false))
                {
                    return false;
                }
                static_cast<void>(world.Scene.SampleLightFlicker(simulationSeconds));
                updated = world.Renderer.Update(world.Scene,
                                                view,
                                                world.Simulation.GetGeometryRevision(),
                                                hasLightChange,
                                                hasInstanceChange);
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
            stagedUtcDays = utcDays;
        }
        // A route repeats its fixed steps in every player, so a skipped frame must not step the World again.
        const rhi::RasterStatus presented = shouldVerifyRoute == true
                                                ? PresentWhenReady(world.Renderer, surface, transition.GetOpacity())
                                                : world.Renderer.Present(surface, transition.GetOpacity());
        if (isTrial == true)
        {
            if (presented != rhi::RasterStatus::Ready)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER, "Trial frame missing. Keep the window visible and repeat the trial.");
                return false;
            }
            if (gTrial.FinishFrame(time::NowTicks()) == true)
            {
                break;
            }
        }
        if (presented == rhi::RasterStatus::NotReady)
        {
            threading::SleepFor(time::Milliseconds(1));
            continue;
        }
        if (presented != rhi::RasterStatus::Ready)
        {
            return false;
        }
        if (gRasterTrialDirectory.empty() == false && gWalk.IsEnabled() == false)
        {
            return RunRasterTrial(world, surface, view);
        }
        world.RenderLogic.OnPresented(world.Renderer);
        transition.OnPresented();
        if (hasPresented == false)
        {
            previous = time::NowTicks();
            hasPresented = true;
            if (shouldVerifyFixture == true || gTrial.IsScripted() == true || gWalk.IsEnabled() == true)
            {
                controls.Actions.RequestReset(input::ResetReason::FocusEntered, { .Focused = true });
            }
            else
            {
                trialFocusStart = previous;
                inoutWindow.AttachKeyboardSink({Record, ResetControls, &controls});
            }
            // The Editor's Play job reads "World ready." on stdout as the first controllable frame
            // (BUILTIN_PLAYER_READY_MARKER in scripts/python/editor_tool.py); keep the words and the Info level.
            LUDUS_LOG_INFO(LOG_PLAYER,
                           "Starting pose at {} eye {} {} {} yaw {} pitch {}",
                           world.Spawn.Entity,
                           world.EyeWorld.X,
                           world.EyeWorld.Y,
                           world.EyeWorld.Z,
                           world.Aim.Yaw,
                           world.Aim.Pitch);
            LUDUS_LOG_TEXT(LOG_PLAYER, Info, "World ready. WASD moves and Space jumps.");
            static_cast<void>(logging::LogSystem::Flush());
            if (native.System == platform::WindowSystem::Cocoa)
            {
                LUDUS_LOG_INFO(LOG_PLAYER, "Press Enter for mouse look and Escape to release the pointer.");
            }
        }
        if ((world.HasAmbience() == true || ambience.GetSystemOrNull() != nullptr) && gShouldStop == 0)
        {
            if (native.System != platform::WindowSystem::Hosted)
            {
                hasVisibleFrame = true;
            }
            else if (hasVisibleFrame == false && gSkyControlDirectory.empty() == false)
            {
                // Successful producer submission can precede the Editor showing the frame.
                filesystem::Directory channel;
                filesystem::File receipt;
                hasVisibleFrame = channel.Open(gSkyControlDirectory).Succeeded() == true &&
                                  channel.OpenRead(sky_control::VISIBLE_FILE, receipt).Succeeded() == true;
            }
            const bool isWalk = gWalk.IsEnabled() == true;
            ambience.Service(
            {
                .Binding = world.Snapshot.Ambience,
                .ZonesOrNull = &world.Snapshot.AmbienceZones,
                .Listener = MakeAmbienceListener(world.Simulation,
                                                 world.EyeWorld,
                                                 ComputeAmbienceHour(world.Snapshot, stagedUtcDays)),
                .Tick = world.Simulation.GetElapsedTicks(),
                .IsVisible = hasVisibleFrame,
                .IsPaused = isPaused,
                .ShouldWaitForCues = isWalk,
            });
            if (shouldVerifyRoute == true)
            {
                ambience.ReportRouteLoop(frames);
            }
            AmbienceZonePlayback* zonesOrNull = ambience.GetZonesOrNull();
            if (isWalk == true && zonesOrNull != nullptr &&
                gAmbienceTrace.Record(*zonesOrNull, world.EyeWorld) == false)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER, "No memory to record the ambience. Shorten the walk and start it again.");
                return false;
            }
        }
        skyControl.Publish(time::NowTicks(),
                           {
                               .UtcDays = stagedUtcDays,
                               .Speed = world.SkyClock.GetSpeed(),
                               .SimulationSeconds = simulationSeconds,
                               .GameplayTick = world.Simulation.GetTick(),
                               .EyeWorld = world.EyeWorld,
                               .HasWeather = world.Snapshot.Climate.IsEmpty() == false,
                               .WindWorld = world.Simulation.SamplePresentedWind(world.EyeWorld),
                               .CloudDisplacementWorld = world.Simulation.Weather.GetCloudDisplacementWorld(),
                           });
        // A standalone capture covers the frame after the first playable one, then ends the session.
        const PlayerCaptureProgress capture = gCapture.Advance(device, world.GetSource());
        if (capture == PlayerCaptureProgress::Complete)
        {
            return true;
        }
        if (capture == PlayerCaptureProgress::Failed)
        {
            return false;
        }
        if (shouldVerifyRoute == true)
        {
            if (ReportRouteFrame(world, native, device, frames, hitchTrialOrNull) == false)
            {
                return false;
            }
            if (frames == ROUTE_FIXTURE_END)
            {
                return true;
            }
        }
        else if (shouldVerifySwitch == true)
        {
            if (frames == 0)
            {
                // The first presented frame shows where the saved or selected spawn started the session.
                LUDUS_LOG_INFO(LOG_PLAYER,
                               "Fixture frame {} eye {} {} {} yaw {} pitch {}",
                               frames,
                               world.EyeWorld.X,
                               world.EyeWorld.Y,
                               world.EyeWorld.Z,
                               world.Aim.Yaw,
                               world.Aim.Pitch);
            }
            if (frames == SWITCH_FIXTURE_END)
            {
#if LUDUS_COMPILED_LOG_LEVEL <= LUDUS_LOG_LEVEL_INFO
                for (const rr::DirectLight& light : world.Scene.Lights)
                {
                    LUDUS_LOG_INFO(LOG_PLAYER, "Switch fixture light {} intensity {}", light.SourceId, light.Intensity);
                }
#endif
                return true;
            }
        }
        else if (shouldVerifySequence == true)
        {
            constexpr uint32 SHOT_PROBE_FRAME = 30;
            const bool hasCompletedShot = world.CameraShots.HasCompletedShot();
            if (frames == 0 || (frames == SHOT_PROBE_FRAME && world.CameraShots.IsPlaying() == true) ||
                hasCompletedShot == true)
            {
                uint32 rgb = 0;
                if (world.Renderer.ReadFixturePixel(width / 2, height / 2, rgb) == false)
                {
                    return false;
                }
                LUDUS_LOG_INFO(LOG_PLAYER,
                               "Sequence fixture {} center RGB {}",
                               frames == 0 ? "before" : (hasCompletedShot == true ? "after" : "during"),
                               rgb);
            }
            if (world.Sequences.HasCompletedClip() == true || hasCompletedShot == true)
            {
                LUDUS_LOG_INFO(LOG_PLAYER, "Interact Sequence presented its final pose at fixture frame {}.", frames);
                return true;
            }
            constexpr uint32 SEQUENCE_FIXTURE_FRAME_LIMIT = 120;
            if (frames == SEQUENCE_FIXTURE_FRAME_LIMIT)
            {
                LUDUS_LOG_ERROR(LOG_PLAYER, "Interact Sequence did not finish. Check the fixture spawn and clip.");
                return false;
            }
        }
        else if (shouldVerifyFlicker == true)
        {
            constexpr uint32 FIXTURE_DIP_FRAME = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND / 2;
            constexpr uint32 FIXTURE_RECOVERED_FRAME = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
            if (frames == 0 || frames == FIXTURE_DIP_FRAME || frames == FIXTURE_RECOVERED_FRAME)
            {
                constexpr uint32 PROBE_COLUMN_COUNT = 3;
                uint32 flickeringRgb = 0;
                uint32 steadyRgb = 0;
                if (world.Renderer.ReadFixturePixel(width / PROBE_COLUMN_COUNT, height / 2, flickeringRgb) == false ||
                    world.Renderer.ReadFixturePixel(width - width / PROBE_COLUMN_COUNT, height / 2, steadyRgb) == false)
                {
                    return false;
                }
#if LUDUS_COMPILED_LOG_LEVEL <= LUDUS_LOG_LEVEL_INFO
                const rr::RenderGraphReport report = world.Renderer.GetReport();
                const rr::SkyVisibilityReport shadows = world.Renderer.GetSkyVisibility();
                LUDUS_LOG_INFO(LOG_PLAYER,
                               "Flicker sample {} rgb {} steady {} meshes {} shadow revision {} maps {}",
                               frames,
                               flickeringRgb,
                               steadyRgb,
                               report.Resources.CreatedMeshes,
                               shadows.Revision,
                               shadows.WholeWorldMaps);
#endif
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
                const rr::RenderGraphReport report = world.Renderer.GetReport();
                if (world.Renderer.ReadFixturePixel(width / 2, height / 2, rgb) == false ||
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
                           world.EyeWorld.X,
                           world.EyeWorld.Y,
                           world.EyeWorld.Z,
                           world.Aim.Yaw,
                           world.Aim.Pitch);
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
    if (isTrial == true && gTrial.Publish(width, height) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "No input trace saved. Start a new trial in an empty writable directory.");
        return false;
    }
    return shouldVerifyFixture == false;
}
bool RunSession(core::UniquePtr<PlayerWorld>& inoutWorld,
                std::string_view launchPath,
                PlayerRoute* routeOrNull,
                bool shouldVerifyFixture,
                bool shouldRunProjectBehavior,
                RouteHitchTrial* hitchTrialOrNull = nullptr) noexcept
{
    if (gShouldStop != 0)
    {
        return true;
    }
    platform::WindowManager manager;
    core::UniquePtr<platform::Window> window;
    constexpr uint32 WINDOW_WIDTH = 640;
    constexpr uint32 WINDOW_HEIGHT = 480;
    // Keep the measurement workload small on Retina displays. Both trial conditions use this extent.
    const uint32 divisor = gTrial.IsEnabled() == true ? 2U : 1U;
    if (manager.Initialize({}) == false || manager.CreateWindow(
                                               {
                                                   .Name = "Ludus First Person",
                                                   .Width = WINDOW_WIDTH / divisor,
                                                   .Height = WINDOW_HEIGHT / divisor,
                                                   .ShouldReceiveHostedRelativePointer = true,
                                               },
                                               window) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Could not open the game window. Start Play from a macOS desktop session.");
        return false;
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description = MakePlayerDeviceDescription();
    description.EnableGpuTiming = gRasterTrialDirectory.empty() == false;
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    bool isSuccessful = false;
    if (rhi::CreateDevice({ .Name = "First Person", .Version = 1 }, native, description, device, surface) ==
        rhi::DeviceStatus::Ready)
    {
        // In the editor's viewport the player answers the editor's frame captures. A player that cannot attach the
        // bridge still plays; the editor then reports its captures as unanswered and offers the standalone window.
        rhi::HostedGraphicsCapture hostedCapture;
        if (native.System == platform::WindowSystem::Hosted &&
            hostedCapture.Attach(native, {PLAYER_PRODUCER_NAME.data(), PLAYER_PRODUCER_NAME.size()}) == false)
        {
            LUDUS_LOG_WARN(LOG_PLAYER, "Editor frame captures are unavailable: the capture bridge could not attach.");
        }
        isSuccessful = Play(inoutWorld,
                            launchPath,
                            *window,
                            device,
                            surface,
                            hostedCapture,
                            routeOrNull,
                            shouldVerifyFixture,
                            shouldRunProjectBehavior,
                            hitchTrialOrNull);
    }
    inoutWorld.Reset();
    rhi::Shutdown();
    if (isSuccessful == false && gWalk.GetOutcome() == WalkOutcome::Walking)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Play could not finish. Check the Metal device and the cooked World, then try again.");
    }
    return isSuccessful;
}

bool Run(std::string_view path,
         std::string_view spawnKey,
         bool shouldVerifyFixture,
         bool shouldRunProjectBehavior) noexcept
{
    core::UniquePtr<PlayerWorld> world;
    world.Reset(new (std::nothrow) PlayerWorld);
    if (world.Get() == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Cannot allocate the player World. Close other apps and restart Play.");
        return false;
    }
    if (world->Prepare(path, spawnKey, shouldRunProjectBehavior) == false)
    {
        return false;
    }
    if (shouldCheckBoundGraph == true)
    {
        return gGraphs.Check(*world);
    }
    return gGraphs.Apply(*world, true) == true &&
           RunSession(world, path, nullptr, shouldVerifyFixture, shouldRunProjectBehavior);
}

bool RunRoute(std::string_view manifest,
              bool shouldVerifyFixture,
              bool shouldRunProjectBehavior,
              RouteHitchTrial* hitchTrialOrNull = nullptr) noexcept
{
    PlayerRoute route;
    if (route.Load(manifest) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Cannot read route {}. Check the World and spawn keys, snapshot names, and doorway reach. "
                        "For a fade, provide out and in opacity arrays in [0,1] ending at 1 and 0 respectively.",
                        manifest);
        return false;
    }
    core::UniquePtr<PlayerWorld> world = PrepareDestination(route, route.GetStart(), shouldRunProjectBehavior);
    if (world.Get() == nullptr)
    {
        return false;
    }
    if (shouldCheckBoundGraph == true)
    {
        return gGraphs.Check(*world);
    }
    return gGraphs.Apply(*world, true) == true &&
           RunSession(world, manifest, &route, shouldVerifyFixture, shouldRunProjectBehavior, hitchTrialOrNull);
}

// Manifest, site and trace path, in the order of the --world-route ... --verify-route-hitch arguments.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool RunRouteHitch(std::string_view manifest, std::string_view siteName, std::string_view tracePath) noexcept
{
    RouteHitchSite site = RouteHitchSite::Control;
    if (ParseRouteHitchSite(siteName, site) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Choose control, idle, or doorway for the route hitch trial.");
        return false;
    }
    if (BeginRouteHitchCapture() == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Route hitch capture requires a profiling-enabled player build.");
        return false;
    }
    RouteHitchTrial trial(site);
    const bool didComplete = RunRoute(manifest, true, true, &trial);
    if (FinishRouteHitchCapture(didComplete, tracePath) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Route hitch trace unavailable. Complete the route and choose a writable trace path.");
        return false;
    }
    return true;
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
    // A project with graph bindings ships its cooked choices in Resources/bound-graphs; others play Engine Raster.
    static StaticString<MAX_BUNDLE_PATH_BYTES> boundGraphs;
    filesystem::Directory graphs;
    const std::string_view resourceDirectory =
        resources.GetView().substr(0, resources.GetView().size() - std::string_view{"/world.luplay"}.size());
    if (boundGraphs.TryAssign(resourceDirectory) != StringStatus::Ok ||
        boundGraphs.TryAppend(PACKAGED_BOUND_GRAPHS) != StringStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER, "Move the extracted app to a shorter path and open it again.");
        return false;
    }
    PlayerGraphRequest request;
    if (graphs.Open(boundGraphs.GetView()).Succeeded() == true)
    {
        request.Directory = boundGraphs.GetView();
    }
    return gGraphs.Open(request) == true && Run(resources.GetView(), spawnKey, shouldVerifyFixture, true);
}
/// Remove the graph options from the arguments, keeping the others in order. False for an option without a value.
[[nodiscard]] bool TakeGraphOptions(int& inoutCount, char** arguments, PlayerGraphRequest& outRequest) noexcept
{
    PlayerGraphRequest request;
    int kept = 1;
    for (int i = 1; i < inoutCount; ++i)
    {
        const std::string_view argument(arguments[i]);
        if (argument == CHECK_BOUND_GRAPH_OPTION)
        {
            shouldCheckBoundGraph = true;
            continue;
        }
        if (argument == TRACE_RENDER_LOGIC_OPTION)
        {
            gRenderLogicTrace = RenderLogicTrace::On;
            continue;
        }
        std::string_view* valueOrNull = argument == BOUND_GRAPHS_OPTION       ? &request.Directory
                                        : argument == GRAPH_OPTION            ? &request.Graph
                                        : argument == CONFIGURATION_OPTION    ? &request.Configuration
                                        : argument == BINDING_REVISION_OPTION ? &request.Revision
                                                                              : nullptr;
        if (valueOrNull == nullptr)
        {
            arguments[kept] = arguments[i];
            ++kept;
            continue;
        }
        if (i + 1 >= inoutCount || std::string_view(arguments[i + 1]).empty() == true)
        {
            return false;
        }
        ++i;
        *valueOrNull = arguments[i];
    }
    arguments[kept] = nullptr;
    inoutCount = kept;
    outRequest = request;
    return true;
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
    PlayerGraphRequest graphRequest;
    if (TakeGraphOptions(argc, argv, graphRequest) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Pass a value after {}, {}, {} and {}.",
                        BOUND_GRAPHS_OPTION,
                        GRAPH_OPTION,
                        CONFIGURATION_OPTION,
                        BINDING_REVISION_OPTION);
        logging::LogSystem::Shutdown();
        return 1;
    }
    // A capture request follows the player's own arguments, as for capture-aware SDK applications.
    const int originalCount = argc;
    constexpr int TRIAL_ARGUMENTS = 2;
    constexpr int REQUIRED_ARGUMENTS = 3;
    constexpr int WALK_OPTION_ARGUMENTS = 3;
    const bool hasWalkBeforeTrial =
        argc > WALK_OPTION_ARGUMENTS + TRIAL_ARGUMENTS &&
        std::string_view(argv[argc - TRIAL_ARGUMENTS - WALK_OPTION_ARGUMENTS]) == WALK_OPTION;
    if ((argc == 1 + TRIAL_ARGUMENTS || argc == REQUIRED_ARGUMENTS + TRIAL_ARGUMENTS || hasWalkBeforeTrial == true) &&
        std::string_view(argv[argc - TRIAL_ARGUMENTS]) == "--raster-trial")
    {
        gRasterTrialDirectory = argv[argc - 1];
        if (gRasterTrialDirectory.empty() == true)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER, "Pass an empty directory path to --raster-trial.");
            logging::LogSystem::Shutdown();
            return 1;
        }
        argc -= TRIAL_ARGUMENTS;
    }
    constexpr int CAPTURE_OPTION_ARGUMENTS = 2;
    if (argc > CAPTURE_OPTION_ARGUMENTS &&
        std::string_view(argv[argc - CAPTURE_OPTION_ARGUMENTS]) == CAPTURE_NEXT_FRAME_OPTION)
    {
        if (gCapture.Configure(argv[argc - 1]) == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "{} needs an existing capture directory of at most {} bytes.",
                            CAPTURE_NEXT_FRAME_OPTION,
                            MAX_CAPTURE_DIRECTORY_BYTES);
            logging::LogSystem::Shutdown();
            return 1;
        }
        argc -= CAPTURE_OPTION_ARGUMENTS;
    }
    constexpr int SKY_OPTION_ARGUMENTS = 2;
    if (argc > SKY_OPTION_ARGUMENTS && std::string_view(argv[argc - SKY_OPTION_ARGUMENTS]) == SKY_CONTROL_OPTION)
    {
        gSkyControlDirectory = argv[argc - 1];
        argc -= SKY_OPTION_ARGUMENTS;
    }
    if (argc > WALK_OPTION_ARGUMENTS && std::string_view(argv[argc - WALK_OPTION_ARGUMENTS]) == WALK_OPTION)
    {
        if (gWalk.Open(argv[argc - 2], argv[argc - 1]) == false)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "Use {} <plan.json> <existing empty directory>. A plan has 1 to {} steps in at most {} "
                            "bytes; docs/architecture/playable-world-workflow.md lists them.",
                            WALK_OPTION,
                            WalkTrial::MAX_STEPS,
                            WalkTrial::MAX_PLAN_BYTES);
            logging::LogSystem::Shutdown();
            return 1;
        }
        argc -= WALK_OPTION_ARGUMENTS;
    }
    const std::string_view option = argc == REQUIRED_ARGUMENTS + 1 ? argv[REQUIRED_ARGUMENTS] : "";
    const bool shouldVerifyFixture = option == "--verify-fixture";
    const bool shouldRunProjectBehavior = option == "--project-behavior" || shouldVerifyFixture == true;
    bool isSuccessful = false;
    constexpr int ROUTE_HITCH_ARGUMENT_COUNT = REQUIRED_ARGUMENTS + 3;
    constexpr int TRIAL_MODE = REQUIRED_ARGUMENTS + 1;
    constexpr int TRIAL_DELAY = TRIAL_MODE + 1;
    constexpr int TRIAL_LOCATION = TRIAL_DELAY + 1;
    constexpr int TRIAL_DIRECTORY = TRIAL_LOCATION + 1;
    if (argc == TRIAL_DIRECTORY + 1 && std::string_view(argv[REQUIRED_ARGUMENTS]) == "--input-trial" &&
        argc == originalCount)
    {
        if (gTrial.Configure(argv[TRIAL_MODE], argv[TRIAL_DELAY], argv[TRIAL_LOCATION], argv[TRIAL_DIRECTORY]) == true)
        {
            isSuccessful = Run(argv[1], argv[2], false, false);
        }
        else
        {
            LUDUS_LOG_ERROR(LOG_PLAYER,
                            "Use --input-trial <script|walk|turn|route|agent-aim|agent-route> <0-30 ticks> "
                            "<upper|lower> <empty directory>.");
        }
    }
#if defined(LUDUS_ROUTE_DRAWABLE_TEST)
    else if (option == "--verify-route-fade" && std::string_view(argv[1]) == "--world-route")
    {
        shouldReadRouteDrawable = true;
        isSuccessful = RunRoute(argv[2], true, true);
    }
#endif
    else if (argc == ROUTE_HITCH_ARGUMENT_COUNT && std::string_view(argv[1]) == "--world-route" &&
             std::string_view(argv[REQUIRED_ARGUMENTS]) == "--verify-route-hitch")
    {
        isSuccessful = RunRouteHitch(argv[2], argv[REQUIRED_ARGUMENTS + 1], argv[REQUIRED_ARGUMENTS + 2]);
    }
    else if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--verify-fixture"))
    {
        // The packaged app reads its own Resources/bound-graphs; explicit graph options do not apply.
        isSuccessful = graphRequest.Directory.empty() == true && graphRequest.Graph.empty() == true &&
                       graphRequest.Configuration.empty() == true && RunPackagedWorld(argc == 2);
    }
    else if ((argc == REQUIRED_ARGUMENTS || shouldRunProjectBehavior == true) &&
             std::string_view(argv[1]) == "--world-route")
    {
        isSuccessful =
            gGraphs.Open(graphRequest) == true && RunRoute(argv[2], shouldVerifyFixture, shouldRunProjectBehavior);
    }
    else if (argc == REQUIRED_ARGUMENTS || shouldRunProjectBehavior == true)
    {
        isSuccessful =
            gGraphs.Open(graphRequest) == true && Run(argv[1], argv[2], shouldVerifyFixture, shouldRunProjectBehavior);
    }
    else
    {
        LUDUS_LOG_ERROR(LOG_PLAYER,
                        "Usage: ludus_first_person_player <world.luplay> <spawn-entity> or --world-route <route.json> "
                        "[--project-behavior]. For a route trace use --world-route <route.json> "
                        "--verify-route-hitch <control|idle|doorway> <trace.json>. Add --capture-next-frame "
                        "<directory> to capture one frame and exit. Add --bound-graphs <cooked generation> "
                        "[--graph <key>] [--configuration <id>] [--binding-revision <sha256|legacy>] to draw each "
                        "World with its bound render graph, and --check-bound-graph to check the starting World's "
                        "choice and exit. Add --verify-walk <plan.json> <empty directory> to walk a planned route. "
                        "Add --trace-render-logic to log the values of its render scripts.");
    }
    logging::LogSystem::Shutdown();
    return isSuccessful == true ? 0 : 1;
}
