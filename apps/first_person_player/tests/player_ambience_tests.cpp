#include "player_ambience.h"
#include "test_files.hpp"
#include "wav_fixture.h"

#include <ludus/audio/content/definitions.h>
#include <ludus/content/content.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
using State = PlayerAmbience::State;
constexpr PlayerAmbienceBinding BINDING
{
    .Cue = "music/room",
    .Revision = "test",
    .Gain = 0.5F,
    .FadeMilliseconds = 10,
};
constexpr uint32 LOOP_FRAMES = 1024;
constexpr uint32 BLOCK_FRAMES = 128;

struct Fixture final
{
    String Root;
    String Snapshot;
    String Directory;

    Fixture()
    {
        REQUIRE(test_support::CreateScratchDirectory("ambience", Root) == true);
        REQUIRE(Snapshot.TryAssign(Root.GetView()) == StringStatus::Ok);
        REQUIRE(Snapshot.TryAppend("/world.luplay") == StringStatus::Ok);
        REQUIRE(Directory.TryAssign(Root.GetView()) == StringStatus::Ok);
        REQUIRE(Directory.TryAppend("/ambience-test") == StringStatus::Ok);
        REQUIRE(test_support::CreateDirectories(Directory.GetView()) == true);
        content::Resource source;
        content::Resource track;
        track.Type = content::Kind::Music;
        REQUIRE(track.Id.Set(BINDING.Cue) == true);
        REQUIRE(track.Path.Set("track.json") == true);
        REQUIRE(source.Id.Set("source/room") == true);
        REQUIRE(source.Path.Set("room.wav") == true);
        content::Catalog catalog;
        REQUIRE(catalog.Put(track) == content::Status::Ok);
        REQUIRE(catalog.Put(source) == content::Status::Ok);
        content::Bytes bytes;
        REQUIRE(catalog.Write(bytes) == content::Status::Ok);
        REQUIRE(content::SaveFile(Directory.GetView(), "catalog.json", bytes.Data(), nullptr) == content::Status::Ok);
        audio::content::Music music;
        music.Id = track.Id;
        music.Source = source.Id;
        music.Region = { .Enabled = true, .Begin = 0, .End = LOOP_FRAMES };
        music.Gain = 0.5F;
        REQUIRE(music.Bus.Set("music") == true);
        REQUIRE(audio::content::WriteMusic(music, bytes) == content::Status::Ok);
        REQUIRE(content::SaveFile(Directory.GetView(), track.Path.View(), bytes.Data(), nullptr) ==
                content::Status::Ok);
    }

    ~Fixture()
    {
        static_cast<void>(test_support::RemoveTree(Root.GetView()));
    }

    void AddSource() const
    {
        const Array<uint8> wav = audio::test::MakeLrWav(audio::DEFAULT_SAMPLE_RATE, LOOP_FRAMES, 16384, -8192);
        REQUIRE(content::SaveFile(Directory.GetView(), "room.wav", wav, nullptr) == content::Status::Ok);
    }
};

void WaitForStream(PlayerAmbience& inoutPlayer)
{
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 start = time::NowTicks();
    while (inoutPlayer.GetState() == State::Preparing && time::NowTicks() - start < TIMEOUT)
    {
        threading::SleepFor(time::Milliseconds(1));
        inoutPlayer.Service(BINDING, true);
    }
    REQUIRE(inoutPlayer.GetState() != State::Preparing);
}
} // namespace

TEST_CASE("Silent and cancelled Worlds never start audio", "[world][ambience]")
{
    PlayerAmbience silent;
    silent.Service({}, true);
    CHECK(silent.GetState() == State::Silent);
    CHECK(silent.GetSystemOrNull() == nullptr);
    PlayerAmbience cancelled;
    cancelled.Service(BINDING, false);
    CHECK(cancelled.GetState() == State::Waiting);
    CHECK(cancelled.GetSystemOrNull() == nullptr);
}

TEST_CASE("World ambience handles missing sources and quit during acquisition", "[world][ambience]")
{
    Fixture fixture;
    PlayerAmbience missing;
    missing.SetSnapshotPath(fixture.Snapshot.GetView());
    missing.Service(BINDING, true, audio::Mode::Offline);
    WaitForStream(missing);
    REQUIRE(missing.GetState() == State::Failed);
    fixture.AddSource();
    missing.Service(BINDING, true, audio::Mode::Offline);
    CHECK(missing.GetSystemOrNull() == nullptr);
    PlayerAmbience quitting;
    quitting.SetSnapshotPath(fixture.Snapshot.GetView());
    quitting.Service(BINDING, true, audio::Mode::Offline);
    REQUIRE(quitting.GetState() == State::Preparing);
}

TEST_CASE("Each presented World fades up one stereo stream and loops across restart", "[world][ambience]")
{
    Fixture fixture;
    fixture.AddSource();
    for (uint32 run = 0; run < 2; ++run)
    {
        PlayerAmbience player;
        player.SetSnapshotPath(fixture.Snapshot.GetView());
        player.Service(BINDING, false, audio::Mode::Offline);
        REQUIRE(player.GetSystemOrNull() == nullptr);
        player.Service(BINDING, true, audio::Mode::Offline);
        WaitForStream(player);
        REQUIRE(player.GetState() == State::Playing);
        audio::AudioSystem* systemOrNull = player.GetSystemOrNull();
        REQUIRE(systemOrNull != nullptr);
        StaticArray<float32, static_cast<usize>(BLOCK_FRAMES) * 2> output{};
        for (uint32 frame = 0; frame < LOOP_FRAMES * 3; frame += BLOCK_FRAMES)
        {
            REQUIRE(systemOrNull->RenderOffline({output.GetData(), output.GetSize()},
                                                audio::ChannelLayout::Stereo,
                                                audio::BufferLayout::Interleaved,
                                                BLOCK_FRAMES) == audio::Status::Ok);
            player.Service(BINDING, true, audio::Mode::Offline);
            REQUIRE(player.GetState() == State::Playing);
            if (frame == 0)
            {
                // The mixer advances the linear ramp before emitting each sample.
                CHECK(output[0] < 0.001F);
                CHECK(output[output.GetSize() - 2] > 0.03F);
                CHECK(output[output.GetSize() - 2] < 0.04F);
            }
            if (frame >= LOOP_FRAMES)
            {
                CHECK(output[0] > 0.12F);
                CHECK(output[0] < 0.13F);
                CHECK(output[1] < -0.06F);
                CHECK(output[1] > -0.07F);
            }
            threading::SleepFor(time::Milliseconds(1));
        }
        audio::SystemSnapshot snapshot;
        systemOrNull->GetSystemSnapshot(snapshot);
        CHECK(snapshot.StreamVoices == 1);
        CHECK(snapshot.AcceptedCommands == 2); // One play and one gain ramp.
        CHECK(snapshot.EofEvents == 0);
    }
}
TEST_CASE("Native ambience renders a stereo tone across multiple loops", "[world][ambience][.device]")
{
    Fixture fixture;
    const Array<uint8> wav = audio::test::MakeSineWav(audio::DEFAULT_SAMPLE_RATE, 2, LOOP_FRAMES, 375, 0.2);
    REQUIRE(content::SaveFile(fixture.Directory.GetView(), "room.wav", wav, nullptr) == content::Status::Ok);
    PlayerAmbience player;
    player.SetSnapshotPath(fixture.Snapshot.GetView());
    player.Service(BINDING, true);
    REQUIRE(player.GetState() == State::Preparing);
    WaitForStream(player);
    REQUIRE(player.GetState() == State::Playing);
    audio::AudioSystem* systemOrNull = player.GetSystemOrNull();
    REQUIRE(systemOrNull != nullptr);
    bool hasStereoAfterLoop = false;
    for (uint32 i = 0; i < 100; ++i)
    {
        threading::SleepFor(time::Milliseconds(10));
        player.Service(BINDING, true);
        REQUIRE(player.GetState() == State::Playing);
        audio::SystemSnapshot snapshot;
        systemOrNull->GetSystemSnapshot(snapshot);
        audio::BusMeter meter;
        if (snapshot.RenderFrame > static_cast<uint64>(LOOP_FRAMES) * 2 &&
            systemOrNull->GetBusMeter(0, meter) == audio::Status::Ok && meter.PostPeakL > 0.01F &&
            meter.PostPeakR > 0.01F)
        {
            hasStereoAfterLoop = true;
        }
    }
    CHECK(hasStereoAfterLoop == true);
}
} // namespace ludus::first_person
