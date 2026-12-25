// The forest, water and interior route walked in both directions.
#include "ambience_test_zones.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/ambience/ambience_route.h>

namespace
{
using namespace ambience_test;
using namespace ludus::gameplay::ambience;

constexpr StaticArray<math::Vector3d, 3> ROUTE{
    math::Vector3d{0, 0, 0},
    math::Vector3d{60, 0, 0},
    math::Vector3d{90, 0, 0},
};

AmbienceRouteTrace Trace(const AmbienceZones& zones, const AmbienceRouteOptions& options = {})
{
    AmbienceRouteTrace trace;
    REQUIRE(TryTraceAmbienceRoute(zones, {ROUTE.GetData(), ROUTE.GetSize()}, options, trace) ==
            AmbienceRouteStatus::Success);
    return trace;
}

std::string_view GetName(const AmbienceRouteTrace& trace, uint32 cue)
{
    return cue == AMBIENCE_NO_CUE ? std::string_view{"silence"} : trace.Cues[cue].View();
}
} // namespace

TEST_CASE("A route crosses forest, water and interior in both directions", "[gameplay][ambience]")
{
    const AmbienceRouteTrace trace = Trace(MakeRouteZones());
    CHECK(trace.LengthMetres == 90);
    CHECK(GetName(trace, trace.Forward.Samples.GetFirst().DominantCue) == "music/forest");
    CHECK(GetName(trace, trace.Forward.Samples.GetLast().DominantCue) == "music/room");
    CHECK(GetName(trace, trace.Reverse.Samples.GetLast().DominantCue) == "music/forest");
    REQUIRE(trace.Forward.Transitions.GetSize() == trace.Reverse.Transitions.GetSize());
    const usize count = trace.Forward.Transitions.GetSize();
    REQUIRE(count >= 2);
    CHECK(GetName(trace, trace.Forward.Transitions[0].FromCue) == "music/forest");
    CHECK(GetName(trace, trace.Forward.Transitions[0].ToCue) == "music/river");
    for (usize i = 0; i < count; ++i)
    {
        const AmbienceTransition& forward = trace.Forward.Transitions[i];
        const AmbienceTransition& reverse = trace.Reverse.Transitions[count - 1 - i];
        INFO("transition " << i << " at " << forward.CrossoverMetres << " m and " << reverse.CrossoverMetres << " m");
        CHECK(forward.FromCue == reverse.ToCue);
        CHECK(forward.ToCue == reverse.FromCue);
        CHECK(forward.StartMetres <= forward.CrossoverMetres);
        CHECK(forward.EndMetres >= forward.CrossoverMetres);
        CHECK(forward.GetLengthMetres() > 0);
        CHECK(math::Abs(forward.CrossoverMetres - reverse.CrossoverMetres) < 3);
    }
}

TEST_CASE("Walking back neither starts a held loop again nor leaves one running", "[gameplay][ambience]")
{
    const AmbienceRouteTrace trace = Trace(MakeRouteZones());
    CHECK(trace.MaximumVoices <= MAX_AMBIENCE_ZONE_VOICES);
    for (usize cue = 0; cue < trace.Cues.GetSize(); ++cue)
    {
        int32 voices = 0;
        for (const AmbienceRouteLeg* const leg : {&trace.Forward, &trace.Reverse})
        {
            for (const AmbienceEvent& event : leg->Events)
            {
                if (event.Cue != cue)
                {
                    continue;
                }
                voices += event.Kind == AmbienceEventKind::Start ? 1 : 0;
                voices -= event.Kind == AmbienceEventKind::Stop ? 1 : 0;
                CHECK(voices >= 0);
                CHECK(voices <= 1);
            }
        }
    }
    CHECK(trace.Reverse.Samples.GetLast().VoiceCount == 1);
}

TEST_CASE("The same route always gives the same trace", "[gameplay][ambience]")
{
    const AmbienceRouteTrace first = Trace(MakeRouteZones());
    const AmbienceRouteTrace second = Trace(MakeRouteZones());
    CHECK(first.Forward.Gains == second.Forward.Gains);
    CHECK(first.Reverse.Gains == second.Reverse.Gains);
    CHECK(first.Forward.Events == second.Forward.Events);
}

TEST_CASE("Slow fades show as a difference between the directions", "[gameplay][ambience]")
{
    AmbienceZones zones = MakeRouteZones();
    const float64 quick = Trace(zones).MaximumDirectionDifference;
    for (AmbienceZone& zone : zones.Zones)
    {
        zone.FadeMilliseconds = 20000;
    }
    CHECK(Trace(zones).MaximumDirectionDifference > quick);
}

TEST_CASE("Unusable routes are refused", "[gameplay][ambience]")
{
    const AmbienceZones zones = MakeRouteZones();
    AmbienceRouteTrace trace;
    CHECK(TryTraceAmbienceRoute(zones, {ROUTE.GetData(), 1}, {}, trace) == AmbienceRouteStatus::InvalidRoute);
    const StaticArray<math::Vector3d, 2> still{};
    CHECK(TryTraceAmbienceRoute(zones, {still.GetData(), 2}, {}, trace) == AmbienceRouteStatus::InvalidRoute);
    CHECK(TryTraceAmbienceRoute(zones, {ROUTE.GetData(), ROUTE.GetSize()}, { .SpeedMetresPerSecond = 0 }, trace) ==
          AmbienceRouteStatus::InvalidOptions);
    CHECK(TryTraceAmbienceRoute(zones, {ROUTE.GetData(), ROUTE.GetSize()}, { .SpeedMetresPerSecond = 0.001 }, trace) ==
          AmbienceRouteStatus::TooLong);
    CHECK(trace.Cues.IsEmpty() == true);
}
