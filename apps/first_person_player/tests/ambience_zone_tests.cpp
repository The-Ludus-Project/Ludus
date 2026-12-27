// Ambience zones through the audio system that Editor Play and an exported app use. The recordings hold a constant
// level, so every change of the rendered samples is a gain change, and a step is a click.
#include "ambience_test_zones.h"
#include "ambience_trace.h"
#include "ambience_zone_playback.h"
#include "player_ambience.h"
#include "test_files.hpp"
#include "wav_fixture.h"

#include <ludus/audio/content/definitions.h>
#include <ludus/content/content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <initializer_list>
#include <string_view>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
using namespace gameplay::ambience;
using State = PlayerAmbience::State;
using ambience_test::Add;
using ambience_test::ListenAt;
using ambience_test::MakeRouteZones;
using ambience_test::MakeZone;

constexpr std::string_view REVISION = "zones";
constexpr PlayerAmbienceBinding NO_LOOP{};
constexpr PlayerAmbienceBinding WORLD_LOOP
{
    .Cue = "music/world",
    .Revision = REVISION,
    .Gain = 0.5F,
    .FadeMilliseconds = 100,
};
constexpr uint32 LOOP_FRAMES = 4096;
constexpr uint32 FRAMES_PER_TICK = audio::DEFAULT_SAMPLE_RATE / ambience_test::TICKS_PER_SECOND;
constexpr int16_t LEFT_LEVEL = 8192;
constexpr int16_t RIGHT_LEVEL = -4096;
/// Largest change between two samples of a gain change: a full-scale 50 ms ramp of three quarter-scale recordings.
constexpr float32 CLICK_STEP = 3 * 0.25F / 2400;
constexpr float64 WALK_METRES_PER_TICK = 0.1;
constexpr float64 ROUTE_END_METRES = 90;

/// A staged content directory whose cues all exist, except those without a recording.
struct Fixture final
{
    String Root;
    String Snapshot;

    explicit Fixture(std::initializer_list<std::string_view> cues, std::string_view missingCue = {})
    {
        REQUIRE(test_support::CreateScratchDirectory("ambience-zones", Root) == true);
        String directory;
        REQUIRE(Snapshot.TryAssign(Root.GetView()) == StringStatus::Ok);
        REQUIRE(Snapshot.TryAppend("/world.luplay") == StringStatus::Ok);
        REQUIRE(directory.TryAssign(Root.GetView()) == StringStatus::Ok);
        REQUIRE(directory.TryAppend("/ambience-zones") == StringStatus::Ok);
        REQUIRE(test_support::CreateDirectories(directory.GetView()) == true);
        content::Catalog catalog;
        content::Bytes bytes;
        const Array<uint8> wav =
            audio::test::MakeLrWav(audio::DEFAULT_SAMPLE_RATE, LOOP_FRAMES, LEFT_LEVEL, RIGHT_LEVEL);
        for (const std::string_view cue : cues)
        {
            const std::string_view name = cue.substr(cue.find('/') + 1);
            content::Resource track;
            content::Resource source;
            track.Type = content::Kind::Music;
            REQUIRE(track.Id.Set(cue) == true);
            String text;
            REQUIRE((text.TryAssign(name) == StringStatus::Ok && text.TryAppend(".json") == StringStatus::Ok));
            REQUIRE(track.Path.Set(text.GetView()) == true);
            REQUIRE((text.TryAssign("source/") == StringStatus::Ok && text.TryAppend(name) == StringStatus::Ok));
            REQUIRE(source.Id.Set(text.GetView()) == true);
            REQUIRE((text.TryAssign(name) == StringStatus::Ok && text.TryAppend(".wav") == StringStatus::Ok));
            REQUIRE(source.Path.Set(text.GetView()) == true);
            REQUIRE(catalog.Put(track) == content::Status::Ok);
            REQUIRE(catalog.Put(source) == content::Status::Ok);
            audio::content::Music music;
            music.Id = track.Id;
            music.Source = source.Id;
            music.Region = { .Enabled = true, .Begin = 0, .End = LOOP_FRAMES };
            REQUIRE(music.Bus.Set("music") == true);
            REQUIRE(audio::content::WriteMusic(music, bytes) == content::Status::Ok);
            REQUIRE(content::SaveFile(directory.GetView(), track.Path.View(), bytes.Data(), nullptr) ==
                    content::Status::Ok);
            if (cue != missingCue)
            {
                REQUIRE(content::SaveFile(directory.GetView(), source.Path.View(), wav, nullptr) ==
                        content::Status::Ok);
            }
        }
        REQUIRE(catalog.Write(bytes) == content::Status::Ok);
        REQUIRE(content::SaveFile(directory.GetView(), "catalog.json", bytes.Data(), nullptr) == content::Status::Ok);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
    ~Fixture()
    {
        static_cast<void>(test_support::RemoveTree(Root.GetView()));
    }
};

/// One playing session. Renders exactly the sound of each tick.
class Listening final
{
public:
    Listening(const Fixture& fixture, content::ambience::AmbienceZones&& other, PlayerAmbienceBinding loop = NO_LOOP)
        : mLoop(loop)
    {
        mZones.Zones = Move(other);
        mZones.Revision = REVISION;
        Player.SetSnapshotPath(fixture.Snapshot.GetView());
        service(0);
        REQUIRE(Player.GetState() != State::Failed);
        REQUIRE(Player.GetZonesOrNull() != nullptr);
    }

    void Step(float64 x)
    {
        ++Tick;
        service(x);
    }
    void Pause(float64 x)
    {
        mIsPaused = true;
        service(x);
        mIsPaused = false;
    }
    void Restart(float64 x)
    {
        Tick = 0;
        service(x);
    }
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): where, then for how long.
    void Stay(float64 x, uint32 ticks)
    {
        for (uint32 i = 0; i < ticks; ++i)
        {
            Step(x);
        }
    }
    void WalkTo(float64 from, float64 to)
    {
        const uint32 ticks = static_cast<uint32>(math::Abs(to - from) / WALK_METRES_PER_TICK);
        for (uint32 i = 1; i <= ticks; ++i)
        {
            Step(from + (to - from) * static_cast<float64>(i) / static_cast<float64>(ticks));
        }
    }

    [[nodiscard]] const AmbienceMixer& GetMixer()
    {
        return Player.GetZonesOrNull()->GetMixer();
    }
    [[nodiscard]] usize FindCue(std::string_view cue)
    {
        for (usize i = 0; i < GetMixer().GetCues().GetSize(); ++i)
        {
            if (GetMixer().GetCues()[i].Cue.View() == cue)
            {
                return i;
            }
        }
        FAIL("cue is not mixed");
        return 0;
    }
    [[nodiscard]] AmbienceCueState GetState(std::string_view cue)
    {
        return GetMixer().GetCues()[FindCue(cue)].State;
    }
    [[nodiscard]] float64 GetGain(std::string_view cue)
    {
        return Player.GetZonesOrNull()->GetAcceptedGain(FindCue(cue));
    }
    [[nodiscard]] uint32 CountEvents(AmbienceEventKind kind, std::string_view cue)
    {
        uint32 count = 0;
        for (const AmbienceEvent& event : Trace.GetEvents())
        {
            count += event.Kind == kind && event.Cue == FindCue(cue) ? 1U : 0U;
        }
        return count;
    }
    [[nodiscard]] audio::SystemSnapshot GetAudio()
    {
        audio::SystemSnapshot snapshot;
        Player.GetSystemOrNull()->GetSystemSnapshot(snapshot);
        return snapshot;
    }
    /// The recorded walk without the audio device's part, which depends on the machine.
    [[nodiscard]] String GetDecisions()
    {
        Array<uint8> bytes;
        REQUIRE(Trace.TryWrite(*Player.GetZonesOrNull(), *Player.GetSystemOrNull(), bytes) == true);
        const std::string_view text(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
        const usize end = text.find(R"(,"audio":)");
        REQUIRE(end != std::string_view::npos);
        String decisions;
        REQUIRE(decisions.TryAssign(text.substr(0, end)) == StringStatus::Ok);
        return decisions;
    }

    PlayerAmbience Player;
    AmbienceTrace Trace;
    uint64 Tick = 0;
    float32 Peak = 0;          ///< Loudest sample of the last tick.
    float32 LargestStep = 0;   ///< Largest step in ticks whose streams were fed in time.
    uint32 MaximumStreams = 0; ///< Most stream voices in the audio system.
    uint32 AnalysedTicks = 0;  ///< Ticks whose streams were fed in time.

private:
    void service(float64 x)
    {
        Player.Service(
        {
            .Binding = mLoop,
            .ZonesOrNull = &mZones,
            .Listener = ListenAt(x),
            .Tick = Tick,
            .IsVisible = true,
            .IsPaused = mIsPaused,
            .ShouldWaitForCues = true,
            .Mode = audio::Mode::Offline,
        });
        if (Player.GetZonesOrNull() == nullptr)
        {
            return;
        }
        REQUIRE(Trace.Record(*Player.GetZonesOrNull(), ListenAt(x).PositionWorld) == true);
        // Offline rendering runs ahead of real time; let the decode worker keep up.
        threading::SleepFor(time::Milliseconds(1));
        REQUIRE(Player.GetSystemOrNull()->RenderOffline({mOutput.GetData(), mOutput.GetSize()},
                                                        audio::ChannelLayout::Stereo,
                                                        audio::BufferLayout::Interleaved,
                                                        FRAMES_PER_TICK) == audio::Status::Ok);
        analyse();
    }
    /// Starvation is the machine's part of a discontinuity and is counted by the audio system, not here.
    void analyse()
    {
        constexpr uint32 RECOVERY_TICKS = 6;
        const audio::SystemSnapshot audio = GetAudio();
        MaximumStreams = math::Max(MaximumStreams, audio.StreamVoices);
        mRecovery = audio.StreamStarvations != mStarvations ? RECOVERY_TICKS : mRecovery - math::Min(mRecovery, 1U);
        mStarvations = audio.StreamStarvations;
        Peak = 0;
        float32 largest = 0;
        for (usize i = 0; i < mOutput.GetSize(); i += 2)
        {
            largest = math::Max(largest, math::Abs(mOutput[i] - mPrevious));
            mPrevious = mOutput[i];
            Peak = math::Max(Peak, math::Abs(mOutput[i]));
        }
        if (mRecovery == 0)
        {
            LargestStep = math::Max(LargestStep, largest);
            ++AnalysedTicks;
        }
    }

    PlayerAmbienceZones mZones;
    PlayerAmbienceBinding mLoop;
    StaticArray<float32, static_cast<usize>(FRAMES_PER_TICK) * 2> mOutput{};
    float32 mPrevious = 0;
    uint64 mStarvations = 0;
    uint32 mRecovery = 0;
    bool mIsPaused = false;
};
} // namespace

TEST_CASE("A forest, water and interior walk sounds the same in every host and never clicks",
          "[world][ambience][ambience-walk]")
{
    const Fixture fixture({"music/forest", "music/river", "music/room"});
    StaticArray<String, 2> decisions;
    for (String& decision : decisions)
    {
        Listening listening(fixture, MakeRouteZones());
        listening.WalkTo(0, ROUTE_END_METRES);
        CHECK(listening.GetState("music/room") == AmbienceCueState::Playing);
        CHECK(listening.GetGain("music/room") > 0.4);
        CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/forest") == 1);
        CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/river") == 1);
        listening.WalkTo(ROUTE_END_METRES, 0);
        CHECK(listening.GetState("music/forest") == AmbienceCueState::Playing);
        // The forest was silent for longer than the hold, so its loop starts a second time, and only once.
        CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/forest") == 2);
        CHECK(listening.CountEvents(AmbienceEventKind::Stop, "music/forest") == 1);
        CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/room") == 1);
        CHECK(listening.GetAudio().EofEvents == 0);
        CHECK(listening.MaximumStreams <= MAX_AMBIENCE_ZONE_VOICES);
        CHECK(listening.AnalysedTicks > listening.Tick / 2);
        CHECK(listening.LargestStep > 0);
        CHECK(listening.LargestStep < CLICK_STEP);
        decision = listening.GetDecisions();
    }
    CHECK(decisions[0].GetView() == decisions[1].GetView());
}

TEST_CASE("Pausing silences zones without starting their loops again", "[world][ambience]")
{
    const Fixture fixture({"music/forest", "music/river", "music/room"});
    Listening listening(fixture, MakeRouteZones());
    constexpr uint32 SETTLE_TICKS = 120;
    constexpr uint32 PAUSED_FRAMES = 30;
    listening.Stay(0, SETTLE_TICKS);
    CHECK(listening.Peak > 0.2F);
    const uint64 tick = listening.GetMixer().GetTick();
    for (uint32 i = 0; i < PAUSED_FRAMES; ++i)
    {
        listening.Pause(0);
    }
    CHECK(listening.Peak == 0);
    CHECK(listening.GetMixer().GetTick() == tick);
    CHECK(listening.GetAudio().StreamVoices == 1);
    listening.Stay(0, PAUSED_FRAMES);
    CHECK(listening.Peak > 0.2F);
    CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/forest") == 1);
    CHECK(listening.LargestStep < CLICK_STEP);
}

TEST_CASE("Restarting a session leaves no loop behind", "[world][ambience]")
{
    const Fixture fixture({"music/forest", "music/river", "music/room"});
    Listening listening(fixture, MakeRouteZones());
    constexpr uint32 SETTLE_TICKS = 90;
    for (uint32 run = 1; run <= 3; ++run)
    {
        listening.Stay(0, SETTLE_TICKS);
        CHECK(listening.GetState("music/forest") == AmbienceCueState::Playing);
        CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/forest") == run);
        CHECK(listening.GetAudio().StreamVoices == 1);
        listening.Restart(0);
        CHECK(listening.CountEvents(AmbienceEventKind::Stop, "music/forest") == run);
    }
}

TEST_CASE("A missing recording silences only its zone", "[world][ambience]")
{
    const Fixture fixture({"music/forest", "music/river", "music/room"}, "music/river");
    Listening listening(fixture, MakeRouteZones());
    listening.WalkTo(0, ROUTE_END_METRES);
    CHECK(listening.GetState("music/river") == AmbienceCueState::Unavailable);
    CHECK(listening.CountEvents(AmbienceEventKind::Unavailable, "music/river") == 1);
    CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/river") <= 1);
    CHECK(listening.GetState("music/room") == AmbienceCueState::Playing);
    CHECK(listening.Player.GetState() == State::Playing);
}

TEST_CASE("The World loop and the zones stay within the stream voices", "[world][ambience]")
{
    const Fixture fixture({"music/a", "music/b", "music/c", "music/d", "music/world"});
    content::ambience::AmbienceZones zones;
    // Four loops ask for three voices. The quietest one waits.
    Add(zones, MakeZone("a", "music/a", -10, 10));
    Add(zones, MakeZone("b", "music/b", -10, 10));
    Add(zones, MakeZone("c", "music/c", -10, 10));
    content::ambience::AmbienceZone quiet = MakeZone("d", "music/d", -10, 10);
    quiet.Gain = 0.25;
    Add(zones, Move(quiet));
    Listening listening(fixture, Move(zones), WORLD_LOOP);
    constexpr uint32 SETTLE_TICKS = 240;
    listening.Stay(0, SETTLE_TICKS);
    CHECK(listening.GetState("music/a") == AmbienceCueState::Playing);
    CHECK(listening.GetState("music/d") == AmbienceCueState::Waiting);
    CHECK(listening.CountEvents(AmbienceEventKind::Deny, "music/d") == 1);
    CHECK(listening.CountEvents(AmbienceEventKind::Start, "music/a") == 1);
    CHECK(listening.Trace.GetMaximumVoiceCount() == MAX_AMBIENCE_ZONE_VOICES);
    CHECK(listening.GetAudio().StreamVoices == MAX_AMBIENCE_ZONE_VOICES + 1);
    CHECK(listening.MaximumStreams == MAX_AMBIENCE_ZONE_VOICES + 1);
}

TEST_CASE("A session loop follows the player but the zones belong to each visit", "[world][ambience]")
{
    const Fixture fixture({"music/world", "music/forest", "music/river"});
    PlayerAmbienceBinding session = WORLD_LOOP;
    session.IsSessionScoped = true;
    content::ambience::AmbienceZones forest;
    Add(forest, MakeZone("forest", "music/forest", -10, 10));
    Listening listening(fixture, Move(forest), session);
    listening.Stay(0, 120);
    REQUIRE(listening.GetAudio().StreamVoices == 2);
    PlayerAmbience& player = listening.Player;
    audio::AudioSystem* systemOrNull = player.GetSystemOrNull();
    REQUIRE(systemOrNull != nullptr);
    player.OnWorldActivated();
    CHECK(player.GetZonesOrNull() == nullptr);
    PlayerAmbienceZones river;
    river.Revision = REVISION;
    Add(river.Zones, MakeZone("river", "music/river", -10, 10));
    Add(river.Zones, MakeZone("bed", "music/world", -10, 10));
    player.Service(
    {
        .Binding = NO_LOOP,
        .ZonesOrNull = &river,
        .IsVisible = true,
        .Mode = audio::Mode::Offline,
    });
    REQUIRE(player.GetSystemOrNull() == systemOrNull);
    REQUIRE(player.GetZonesOrNull() != nullptr);
    REQUIRE(listening.GetMixer().GetCues().GetSize() == 1);
    CHECK(listening.GetMixer().GetCues()[0].Cue.View() == "music/river");
    CHECK(river.Zones.Zones[1].IsEnabled == true);
}

TEST_CASE("Zones outlive a World loop that cannot play", "[world][ambience]")
{
    const Fixture fixture({"music/forest", "music/river", "music/room", "music/world"}, "music/world");
    Listening listening(fixture, MakeRouteZones(), WORLD_LOOP);
    constexpr uint32 SETTLE_TICKS = 90;
    listening.Stay(0, SETTLE_TICKS);
    CHECK(listening.Player.GetState() == State::Playing);
    CHECK(listening.GetState("music/forest") == AmbienceCueState::Playing);
}
} // namespace ludus::first_person
