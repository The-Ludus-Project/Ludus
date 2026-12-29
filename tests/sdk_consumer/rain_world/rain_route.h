#pragma once

#include "../../../apps/first_person_player/player_view.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::rain_testing
{
using namespace foundation;
namespace weather = gameplay::weather;
namespace renderer = graphics::renderer;

// One suspended cube moves 2 m through the eave, waits under cover for a second, then retraces its route.
constexpr uint64 START = 90;
constexpr uint64 ENTER = 120;
constexpr uint64 LEAVE = 180;
constexpr uint64 FINISH = 210;
constexpr uint64 LAST_TICK = 1620;
constexpr float32 CENTER_Y = 0.8F;
constexpr float32 CENTER_Z = -3;
constexpr float32 HALF_SIZE = 0.4F;
constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 360;

[[nodiscard]] constexpr float32 GetCubeX(uint64 tick) noexcept
{
    const uint64 elapsed = tick <= START || tick >= FINISH ? 0
                           : tick < ENTER                  ? tick - START
                           : tick > LEAVE                  ? FINISH - tick
                                                           : ENTER - START;
    return 1 - 2 * static_cast<float32>(elapsed) / static_cast<float32>(ENTER - START);
}

// A snapshot fixes both the camera and clock. Replay the receiver's own history without consulting a view.
[[nodiscard]] inline bool ApplyRoute(const first_person::PlayableSnapshot& snapshot,
                                     renderer::ViewDescription& inoutView,
                                     std::string_view directory) noexcept
{
    using Status = weather::WeatherSimulationStatus;
    weather::WeatherSimulation mounted;
    weather::WeatherSimulation replay;
    if (first_person::TryMountPlayableWeather(snapshot, mounted) != Status::Success || mounted.GetTick() > LAST_TICK ||
        snapshot.Spawns.GetSize() != 1)
    {
        return false;
    }
    const uint32 rate = mounted.GetClimate().GetHeader().TicksPerSecond;
    if (weather::WeatherSimulation::TryMount(mounted.GetClimate(), rate, mounted.GetSeed(), replay) != Status::Success)
    {
        return false;
    }
    uint32 film = 0;
    uint32 carriedSnow = 0;
    uint64 melted = 0;
    uint64 overflow = 0;
    weather::RainSample incoming;
    StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events;
    for (;;)
    {
        const math::Vector3d position{static_cast<float64>(GetCubeX(replay.GetTick())),
                                      static_cast<float64>(CENTER_Y),
                                      static_cast<float64>(CENTER_Z)};
        if (weather::TrySampleRain(replay, snapshot.Rain.Shelter, position, incoming) != Status::Success)
        {
            return false;
        }
        if (replay.GetTick() == mounted.GetTick())
        {
            break;
        }
        film = weather::AdvanceWetness(film, incoming.ExposedRate, rate);
        const weather::SnowBalance balance =
            weather::AdvanceSnow(carriedSnow, incoming.Exposed, { .TicksPerSecond = rate });
        carriedSnow = balance.Retained;
        melted += balance.Melted;
        overflow += balance.Overflow;
        usize count = 0;
        if (replay.TryAdvance(1, {events.GetData(), events.GetSize()}, count) != Status::Success)
        {
            return false;
        }
    }
    renderer::RainDescription& rain = inoutView.Rain;
    if (rain != first_person::MakePlayableRain(snapshot.Rain, mounted) ||
        replay.GetState().Wetness != mounted.GetState().Wetness || replay.GetState().Snow != mounted.GetState().Snow)
    {
        return false;
    }
    const math::Vector3 center{GetCubeX(mounted.GetTick()), CENTER_Y, CENTER_Z};
    constexpr float32 EXTENT = HALF_SIZE + 0.002F;
    constexpr math::Vector3 RADIUS{EXTENT, EXTENT, EXTENT};
    rain.ReceiverMinimumWorld = center - RADIUS;
    rain.ReceiverMaximumWorld = center + RADIUS;
    rain.ReceiverWetness = static_cast<float32>(film) / static_cast<float32>(weather::SATURATED_WETNESS);
    const gameplay::camera::CameraPose& pose = snapshot.Spawns[0].Pose;
    inoutView.CameraPosition = {static_cast<float32>(pose.Position.X),
                                static_cast<float32>(pose.Position.Y),
                                static_cast<float32>(pose.Position.Z)};
    inoutView.CameraForward = math::Rotate(pose.Orientation, {0, 0, -1});
    inoutView.Depth = renderer::DepthConvention::ReverseZ;
    inoutView.WorldGrid.IsVisible = false;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 10000;
    if (first_person::TryBuildPlayerWorldToView(inoutView.CameraPosition, pose.Orientation, worldToView) !=
            math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(snapshot.Scene.VerticalFov,
                                     static_cast<float32>(WIDTH) / HEIGHT,
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    inoutView.WorldToClip = viewToClip * worldToView;
    constexpr usize REPORT_BYTES = 512;
    StaticArray<uint8, REPORT_BYTES> bytes;
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    writer.Raw(R"({"tick":)");
    writer.Integer(mounted.GetTick());
    writer.Raw(R"(,"x":)");
    writer.Number(static_cast<float64>(center.X));
    writer.Raw(R"(,"outdoor":)");
    writer.Integer(incoming.OutdoorRate);
    writer.Raw(R"(,"exposure":)");
    writer.Integer(incoming.ExposedRate);
    writer.Raw(R"(,"film":)");
    writer.Integer(film);
    writer.Raw(R"(,"material":)");
    writer.Number(static_cast<float64>(rain.ReceiverWetness));
    writer.Raw(R"(,"ground":)");
    writer.Integer(mounted.GetState().Wetness);
    writer.Raw(R"(,"snowRate":)");
    writer.Integer(incoming.OutdoorSnowRate);
    writer.Raw(R"(,"exposedSnow":)");
    writer.Integer(incoming.Exposed.Snow);
    writer.Raw(R"(,"carriedSnow":)");
    writer.Integer(carriedSnow);
    writer.Raw(R"(,"melted":)");
    writer.Integer(melted);
    writer.Raw(R"(,"overflow":)");
    writer.Integer(overflow);
    writer.Raw(R"(,"snow":)");
    writer.Integer(mounted.GetState().Snow);
    writer.Raw(R"(,"cover":)");
    writer.Number(static_cast<float64>(rain.SnowCover));
    writer.Raw(R"(,"fraction":)");
    writer.Number(static_cast<float64>(rain.SnowFraction));
    writer.Raw(R"(,"stateBytes":)");
    writer.Integer(sizeof(weather::WeatherSimulationState));
    writer.Raw(R"(,"viewBytes":)");
    writer.Integer(sizeof(renderer::RainDescription));
    writer.Raw(R"(,"ribbonBytes":)");
    writer.Integer(sizeof(renderer::WorldGridLine) * renderer::MAX_RAIN_PARTICLES);
    writer.Raw(R"(,"candidates":)");
    writer.Integer(renderer::GetRainParticleCount(rain));
    writer.Raw("}");
    std::span<const uint8> report;
    filesystem::WriteDirectory destination;
    const filesystem::WriteOptions options
    {
        .MaxBytes = REPORT_BYTES,
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Condition = filesystem::WriteCondition::Missing,
        .Expected = {},
    };
    return writer.Finish(report) == parsing::ParseStatus::Ok && destination.Open(directory).Succeeded() == true &&
           destination.Publish("rain.json", report, options).Published == true;
}
} // namespace ludus::rain_testing
