// Priorities, overlap, silence, fades, voice pressure, missing cues and restarts of the ambience mix.
#include "ambience_test_zones.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/matchers/catch_matchers_floating_point.hpp>

namespace
{
using namespace ambience_test;
using namespace ludus::gameplay::ambience;
using Catch::Matchers::WithinAbs;

constexpr float64 TOLERANCE = 1.0e-4;
constexpr uint32 SETTLE_TICKS = 3 * TICKS_PER_SECOND;

/// Advance and report every requested start as done.
void Step(AmbienceMixer& inoutMixer, const AmbienceListener& listener, uint32 ticks = 1)
{
    for (uint32 i = 0; i < ticks; ++i)
    {
        inoutMixer.Advance(listener);
        for (usize cue = 0; cue < inoutMixer.GetCues().GetSize(); ++cue)
        {
            inoutMixer.ReportStarted(cue);
        }
    }
}

usize FindCue(const AmbienceMixer& mixer, std::string_view cue)
{
    for (usize i = 0; i < mixer.GetCues().GetSize(); ++i)
    {
        if (mixer.GetCues()[i].Cue.View() == cue)
        {
            return i;
        }
    }
    FAIL("cue is not mixed");
    return 0;
}

const AmbienceCueMix& GetCue(const AmbienceMixer& mixer, std::string_view cue)
{
    return mixer.GetCues()[FindCue(mixer, cue)];
}

uint32 CountEvents(const AmbienceMixer& mixer, AmbienceEventKind kind, std::string_view cue)
{
    uint32 count = 0;
    for (const AmbienceEvent& event : mixer.GetEvents())
    {
        count += event.Kind == kind && event.Cue == FindCue(mixer, cue) ? 1U : 0U;
    }
    return count;
}

AmbienceMixer MakeMixer(const AmbienceZones& zones, uint32 voiceLimit = MAX_AMBIENCE_ZONE_VOICES)
{
    AmbienceMixer mixer;
    REQUIRE(mixer.TryConfigure(zones, voiceLimit, TICKS_PER_SECOND) == true);
    return mixer;
}
} // namespace

TEST_CASE("Overlapping zones of one priority share instead of adding up", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("a", "music/a", 0, 10));
    Add(zones, MakeZone("b", "music/b", 0, 10));
    Add(zones, MakeZone("c", "music/b", 0, 10));
    AmbienceMixer mixer = MakeMixer(zones);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK_THAT(mixer.GetZones()[0].Share, WithinAbs(1.0 / 3, TOLERANCE));
    CHECK_THAT(GetCue(mixer, "music/a").Gain, WithinAbs(math::Sqrt(1.0 / 3), TOLERANCE));
    // Two zones with one cue share one voice and its power.
    CHECK_THAT(GetCue(mixer, "music/b").Gain, WithinAbs(math::Sqrt(2.0 / 3), TOLERANCE));
    CHECK(mixer.GetVoiceCount() == 2);
    CHECK(CountEvents(mixer, AmbienceEventKind::Start, "music/b") == 1);
}

TEST_CASE("Higher priorities cover lower ones except for their transmission", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("outside", "music/outside", 0, 10));
    AmbienceZone inside = MakeZone("inside", "", 0, 10);
    inside.IsSilence = true;
    inside.Priority = 5;
    inside.Transmission = 0.25;
    Add(zones, Move(inside));
    AmbienceMixer mixer = MakeMixer(zones);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK(mixer.GetZones()[1].Cue == AMBIENCE_NO_CUE);
    CHECK(mixer.GetZones()[1].Share == 1);
    CHECK_THAT(GetCue(mixer, "music/outside").Gain, WithinAbs(0.5, TOLERANCE));

    zones.Zones[1].Transmission = 0;
    mixer = MakeMixer(zones);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/outside").State == AmbienceCueState::Silent);
    CHECK(mixer.GetVoiceCount() == 0);
}

TEST_CASE("Disabled and unbound zones do not take part", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("heard", "music/heard", 0, 10));
    AmbienceZone unbound = MakeZone("unbound", "", 0, 10);
    unbound.Priority = 9;
    Add(zones, Move(unbound));
    AmbienceZone disabled = MakeZone("disabled", "music/off", 0, 10);
    disabled.IsEnabled = false;
    disabled.Priority = 9;
    Add(zones, Move(disabled));
    AmbienceMixer mixer = MakeMixer(zones);
    REQUIRE(mixer.GetZones().GetSize() == 1);
    CHECK(mixer.GetCues().GetSize() == 1);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/heard").Gain == 1);
}

TEST_CASE("A jump fades over the zone's time and never steps", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("a", "music/a", 0, 10));
    AmbienceMixer mixer = MakeMixer(zones);
    Step(mixer, ListenAt(5));
    CHECK(GetCue(mixer, "music/a").Gain == 0);
    float64 previousLevel = 0;
    uint32 ticks = 0;
    while (GetCue(mixer, "music/a").Gain < 1 && ticks < 2 * TICKS_PER_SECOND)
    {
        Step(mixer, ListenAt(5));
        const float64 level = mixer.GetZones()[0].Level;
        CHECK(level - previousLevel <= (1.0 / TICKS_PER_SECOND) + 1.0e-5);
        previousLevel = level;
        ++ticks;
    }
    CHECK(ticks >= TICKS_PER_SECOND);
    CHECK(ticks <= TICKS_PER_SECOND + 1);
}

TEST_CASE("Turning back within the hold continues the loop", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("a", "music/a", 0, 10));
    AmbienceMixer mixer = MakeMixer(zones);
    for (uint32 crossing = 0; crossing < 10; ++crossing)
    {
        Step(mixer, ListenAt(5), SETTLE_TICKS);
        Step(mixer, ListenAt(50), SETTLE_TICKS);
    }
    CHECK(CountEvents(mixer, AmbienceEventKind::Start, "music/a") == 1);
    CHECK(CountEvents(mixer, AmbienceEventKind::Restore, "music/a") == 9);
    CHECK(CountEvents(mixer, AmbienceEventKind::Stop, "music/a") == 0);
    Step(mixer, ListenAt(50), (AMBIENCE_IDLE_HOLD_SECONDS + 1) * TICKS_PER_SECOND);
    CHECK(CountEvents(mixer, AmbienceEventKind::Stop, "music/a") == 1);
    CHECK(mixer.GetVoiceCount() == 0);
}

TEST_CASE("Voice pressure keeps the loudest cues and does not trade voices back and forth", "[gameplay][ambience]")
{
    AmbienceZones zones;
    AmbienceZone quiet = MakeZone("quiet", "music/a-quiet", 0, 20);
    quiet.Gain = 0.4;
    Add(zones, Move(quiet));
    AmbienceZone loud = MakeZone("loud", "music/b-loud", 0, 20);
    loud.Gain = 0.8;
    Add(zones, Move(loud));
    AmbienceZone rival = MakeZone("rival", "music/c-rival", 10, 20);
    rival.Gain = 0.45;
    Add(zones, Move(rival));
    AmbienceMixer mixer = MakeMixer(zones, 2);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/a-quiet").State == AmbienceCueState::Playing);
    // The rival is louder, but not by enough to take a sounding voice.
    Step(mixer, ListenAt(15), SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/a-quiet").State == AmbienceCueState::Playing);
    CHECK(GetCue(mixer, "music/c-rival").State == AmbienceCueState::Waiting);
    CHECK(GetCue(mixer, "music/c-rival").Gain == 0);
    CHECK(CountEvents(mixer, AmbienceEventKind::Deny, "music/c-rival") == 1);
    CHECK(mixer.GetVoiceCount() == 2);

    zones.Zones[2].Gain = 1;
    mixer = MakeMixer(zones, 2);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        Step(mixer, ListenAt(15));
        CHECK(mixer.GetVoiceCount() <= 2);
    }
    CHECK(GetCue(mixer, "music/c-rival").State == AmbienceCueState::Playing);
    CHECK(GetCue(mixer, "music/a-quiet").State == AmbienceCueState::Waiting);
    CHECK(CountEvents(mixer, AmbienceEventKind::Start, "music/c-rival") == 1);
    CHECK(CountEvents(mixer, AmbienceEventKind::Stop, "music/a-quiet") == 1);
}

TEST_CASE("An unavailable cue frees its voice and is reported once", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("a", "music/a", 0, 10));
    Add(zones, MakeZone("b", "music/b", 0, 10));
    AmbienceMixer mixer = MakeMixer(zones, 1);
    mixer.Advance(ListenAt(5));
    const usize missing = FindCue(mixer, "music/a");
    REQUIRE(mixer.GetCues()[missing].State == AmbienceCueState::Starting);
    mixer.ReportUnavailable(missing);
    mixer.ReportUnavailable(missing);
    Step(mixer, ListenAt(5), SETTLE_TICKS);
    CHECK(mixer.GetCues()[missing].State == AmbienceCueState::Unavailable);
    CHECK(mixer.GetCues()[missing].Gain == 0);
    CHECK(mixer.GetCues()[missing].TargetGain > 0);
    CHECK(CountEvents(mixer, AmbienceEventKind::Unavailable, "music/a") == 1);
    CHECK(CountEvents(mixer, AmbienceEventKind::Start, "music/a") == 1);
    CHECK(GetCue(mixer, "music/b").State == AmbienceCueState::Playing);
}

TEST_CASE("A start that never arrives stays silent and can be withdrawn", "[gameplay][ambience]")
{
    AmbienceZones zones;
    Add(zones, MakeZone("a", "music/a", 0, 10));
    AmbienceMixer mixer = MakeMixer(zones);
    for (uint32 i = 0; i < SETTLE_TICKS; ++i)
    {
        mixer.Advance(ListenAt(5));
    }
    CHECK(GetCue(mixer, "music/a").State == AmbienceCueState::Starting);
    CHECK(GetCue(mixer, "music/a").Gain == 0);
    mixer.Advance(ListenAt(50));
    CHECK(mixer.GetVoiceCount() == 0);
    CHECK(CountEvents(mixer, AmbienceEventKind::Stop, "music/a") == 1);
}

TEST_CASE("A restart stops every voice and repeats the same session", "[gameplay][ambience]")
{
    const AmbienceZones zones = MakeRouteZones();
    AmbienceMixer mixer = MakeMixer(zones);
    Step(mixer, ListenAt(50), SETTLE_TICKS);
    Array<AmbienceEvent> first;
    REQUIRE(first.TryAddRange(mixer.GetEvents()) == true);
    const float64 gain = GetCue(mixer, "music/river").Gain;
    const uint32 voices = mixer.GetVoiceCount();
    REQUIRE(voices > 0);
    mixer.ClearEvents();
    mixer.Reset();
    CHECK(mixer.GetVoiceCount() == 0);
    CHECK(mixer.GetTick() == 0);
    REQUIRE(mixer.GetEvents().GetSize() == voices);
    CHECK(mixer.GetEvents()[0].Kind == AmbienceEventKind::Stop);
    mixer.ClearEvents();
    Step(mixer, ListenAt(50), SETTLE_TICKS);
    REQUIRE(mixer.GetEvents().GetSize() == first.GetSize());
    for (usize i = 0; i < first.GetSize(); ++i)
    {
        CHECK(mixer.GetEvents()[i] == first[i]);
    }
    CHECK(GetCue(mixer, "music/river").Gain == gain);
}

TEST_CASE("Time and weather change the mix without moving", "[gameplay][ambience]")
{
    AmbienceZones zones;
    AmbienceZone day = MakeZone("day", "music/birds", 0, 10);
    day.Hours = { .IsEnabled = true, .StartHour = 6, .EndHour = 18, .FadeHours = 1 };
    Add(zones, Move(day));
    AmbienceZone night = MakeZone("night", "music/crickets", 0, 10);
    night.Hours = { .IsEnabled = true, .StartHour = 18, .EndHour = 6, .FadeHours = 1 };
    Add(zones, Move(night));
    AmbienceZone rain = MakeZone("rain", "music/rain", 0, 10);
    rain.Priority = 1;
    rain.Weather = { .IsEnabled = true, .From = 0, .To = 1 };
    Add(zones, Move(rain));
    AmbienceMixer mixer = MakeMixer(zones);
    AmbienceListener listener = ListenAt(5);
    Step(mixer, listener, SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/birds").Gain == 1);
    CHECK(GetCue(mixer, "music/crickets").State == AmbienceCueState::Silent);
    listener.Conditions.SolarHour = 18;
    Step(mixer, listener, SETTLE_TICKS);
    CHECK_THAT(GetCue(mixer, "music/birds").Gain, WithinAbs(math::Sqrt(0.5), TOLERANCE));
    CHECK_THAT(GetCue(mixer, "music/crickets").Gain, WithinAbs(math::Sqrt(0.5), TOLERANCE));
    listener.Conditions.Precipitation = 1;
    Step(mixer, listener, SETTLE_TICKS);
    CHECK(GetCue(mixer, "music/rain").Gain == 1);
    CHECK(GetCue(mixer, "music/birds").TargetGain == 0);
}

TEST_CASE("The mixer rejects unusable settings and keeps its zones", "[gameplay][ambience]")
{
    AmbienceZones zones = MakeRouteZones();
    AmbienceMixer mixer = MakeMixer(zones);
    CHECK(mixer.TryConfigure(zones, 0, TICKS_PER_SECOND) == false);
    CHECK(mixer.TryConfigure(zones, MAX_AMBIENCE_ZONE_VOICES + 1, TICKS_PER_SECOND) == false);
    CHECK(mixer.TryConfigure(zones, 1, 0) == false);
    zones.Zones[0].Gain = 2;
    CHECK(mixer.TryConfigure(zones, 1, TICKS_PER_SECOND) == false);
    CHECK(mixer.GetCues().GetSize() == 3);
}
