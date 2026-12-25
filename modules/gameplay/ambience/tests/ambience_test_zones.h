#pragma once

// Zones along World X for the mixer and route tests: forest, a river with its shore, and a hut.

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/gameplay/ambience/ambience_mixer.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ambience_test
{
using namespace ludus::foundation;
using namespace ludus::content::ambience;

inline constexpr uint32 TICKS_PER_SECOND = 60;
inline constexpr float64 HALF_DEPTH_METRES = 50;
inline constexpr float64 HEIGHT_METRES = 10;

/// A box from minimumX to maximumX that covers the whole route's height and depth.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the zone and its cue, then from and to.
inline AmbienceZone MakeZone(std::string_view zoneId, std::string_view cue, float64 minimumX, float64 maximumX)
{
    AmbienceZone zone;
    REQUIRE(zone.Id.TryAssign(zoneId) == StringStatus::Ok);
    REQUIRE(zone.Name.TryAssign(zoneId) == StringStatus::Ok);
    REQUIRE(zone.Cue.Set(cue) == true);
    zone.FadeMilliseconds = 1000;
    zone.Box =
    {
        .MinimumWorld = {minimumX, -HEIGHT_METRES, -HALF_DEPTH_METRES},
        .MaximumWorld = {maximumX, HEIGHT_METRES, HALF_DEPTH_METRES},
        .FadeMetres = 0,
    };
    return zone;
}

inline void Add(AmbienceZones& inoutZones, AmbienceZone&& other)
{
    REQUIRE(inoutZones.Zones.TryAdd(Move(other)) == true);
}

/// Forest from 0 to 40 m, a river heard around 60 m, and a hut from 80 to 100 m with a room tone.
inline AmbienceZones MakeRouteZones()
{
    AmbienceZones zones;
    AmbienceZone forest = MakeZone("biome.forest", "music/forest", -100, 40);
    forest.Box.FadeMetres = 20;
    Add(zones, Move(forest));
    AmbienceZone water = MakeZone("water", "music/river", 55, 65);
    water.Box.FadeMetres = 15;
    water.Priority = 10;
    water.Transmission = 0.5;
    Add(zones, Move(water));
    AmbienceZone hut = MakeZone("author.1", "music/room", 80, 100);
    hut.Box.FadeMetres = 2;
    hut.Priority = 50;
    hut.Gain = 0.5;
    Add(zones, Move(hut));
    return zones;
}

inline ludus::gameplay::ambience::AmbienceListener ListenAt(float64 x)
{
    return { .PositionWorld = {x, 0, 0} };
}
} // namespace ambience_test
