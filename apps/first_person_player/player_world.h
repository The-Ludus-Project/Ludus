#pragma once

#include "player_behavior.h"
#include "player_failure.h"
#include "player_flashlight.h"
#include "player_pickup.h"
#include "player_render_results.h"
#include "player_renderer.h"
#include "player_route.h"
#include "player_scene.h"
#include "player_sequence.h"
#include "player_simulation.h"
#include "player_sky_clock.h"
#include "player_switch.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/graphics/rhi/device.h>

#include <string_view>

namespace ludus::first_person
{
// A World owns its immutable snapshot and all borrowers, including its distinct presentation lease.
// The session retains this owner until a replacement has successfully presented.
class PlayerWorld final
{
public:
    [[nodiscard]] bool
    Prepare(std::string_view path, std::string_view spawnKey, bool shouldRunProjectBehavior) noexcept;
    /// Why the last Prepare returned false.
    [[nodiscard]] LUDUS_INLINE PlayerFailure GetPrepareFailure() const noexcept
    {
        return mPrepareFailure;
    }
    [[nodiscard]] bool Open(graphics::rhi::DeviceHandle device,
                            bool shouldVerifyFixture,
                            PlayerRoute* routeOrNull,
                            FlashlightState previous = FlashlightState::Available) noexcept;
    [[nodiscard]] std::string_view GetIdentity() const noexcept;
    /// The World's project-relative path as the editor prepared it; empty for a snapshot without one.
    [[nodiscard]] std::string_view GetSource() const noexcept;
    [[nodiscard]] bool HasAnimatedAtmosphere() const noexcept;
    /// Whether the World has a loop or zones to play.
    [[nodiscard]] bool HasAmbience() const noexcept;
    [[nodiscard]] bool SampleEarthSky(foundation::float64 utcDays) noexcept;
    [[nodiscard]] bool BuildView(const graphics::rhi::FrameTarget& target,
                                 foundation::float64 elapsed,
                                 graphics::renderer::ViewDescription& outView) noexcept;

    PlayableSnapshot Snapshot;
    PlayerSkyClock SkyClock;
    PlayerSpawn Spawn;
    gameplay::traversal::WalkingController Walk;
    PlayerSimulation Simulation;
    PlayerScene Scene;
    PlayerBehavior Behavior;
    PlayerSequences Sequences;
    PlayerSwitches Switches;
    PlayerFlashlight Flashlight;
    PlayerPickups Pickups;
    PlayerRenderer Renderer;
    /// Scripts and callbacks of the World's bound graph. Reads Renderer's graph.
    PlayerRenderResults RenderLogic;
    gameplay::camera::CameraControlView Aim;
    foundation::math::Vector3d EyeWorld;

private:
    graphics::renderer::AtmosphereDescription mAtmosphere;
    foundation::float64 mAuroraTimeSeconds = 0;
    bool mShouldAnimateAurora = false;
    PlayerFailure mPrepareFailure = PlayerFailure::Files;
};
} // namespace ludus::first_person
