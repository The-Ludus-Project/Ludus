#pragma once

#include "player_ambience.h"
#include "player_behavior.h"
#include "player_cloud_weather.h"
#include "player_fluid_surface.h"
#include "player_pickup.h"
#include "player_render_results.h"
#include "player_renderer.h"
#include "player_route.h"
#include "player_sequence.h"
#include "player_sky_clock.h"
#include "player_switch.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/rhi/device.h>

#include <string_view>

namespace ludus::first_person
{
[[nodiscard]] bool
ReadPlayerFile(std::string_view path, foundation::usize limit, foundation::Array<foundation::uint8>& outBytes) noexcept;

inline constexpr gameplay::camera::CameraLookSettings LOOK_SETTINGS{};

// A World owns its immutable snapshot and all borrowers, including its distinct presentation lease.
// The session retains this owner until a replacement has successfully presented.
class PlayerWorld final
{
public:
    [[nodiscard]] bool
    Prepare(std::string_view path, std::string_view spawnKey, bool shouldRunProjectBehavior) noexcept;
    [[nodiscard]] bool
    Open(graphics::rhi::DeviceHandle device, bool shouldVerifyFixture, PlayerRoute* routeOrNull) noexcept;
    [[nodiscard]] std::string_view GetIdentity() const noexcept;
    /// The World's project-relative path as the editor prepared it; empty for a snapshot without one.
    [[nodiscard]] std::string_view GetSource() const noexcept;
    [[nodiscard]] bool HasAnimatedAtmosphere() const noexcept;
    [[nodiscard]] bool SampleEarthSky(foundation::float64 utcDays) noexcept;
    void AdvanceWeather(foundation::float64 elapsed) noexcept;
    [[nodiscard]] bool BuildView(const graphics::rhi::FrameTarget& target,
                                 foundation::float64 elapsed,
                                 graphics::renderer::ViewDescription& outView) noexcept;

    PlayableSnapshot Snapshot;
    PlayerSkyClock SkyClock;
    PlayerSpawn Spawn;
    gameplay::traversal::WalkingController Walk;
    gameplay::weather::WeatherSimulation Weather;
    PlayerFluidSurfaces Fluids;
    PlayerScene Scene;
    PlayerBehavior Behavior;
    PlayerSequences Sequences;
    PlayerSwitches Switches;
    PlayerPickups Pickups;
    PlayerRenderer Renderer;
    /// Scripts and callbacks of the World's bound graph. Reads Renderer's graph.
    PlayerRenderResults RenderLogic;
    PlayerAmbience Ambience;
    gameplay::camera::CameraControlView Aim;
    foundation::math::Vector3d EyeWorld;

private:
    PlayerCloudWeather mCloudWeather;
    graphics::renderer::AtmosphereDescription mAtmosphere;
    foundation::float64 mAuroraTimeSeconds = 0;
    bool mShouldAnimateAurora = false;
    bool mShouldAnimateClouds = false;
    bool mHasReportedCloudWeather = false;
};
} // namespace ludus::first_person
