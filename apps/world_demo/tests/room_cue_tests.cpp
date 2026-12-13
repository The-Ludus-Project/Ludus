#include "internal/room_cues.h"
#include "internal/spawn_dust.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/pack.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::world_demo;
namespace
{
namespace audio = ludus::audio;
namespace input = ludus::input;
namespace files = ludus::foundation::filesystem;

constexpr uint32 FRAMES_PER_BLOCK = 480;
using StereoBlock = StaticArray<float32, usize{FRAMES_PER_BLOCK} * 2>;

files::ProviderHandle OpenPack(std::string_view name = "rooms.lupak")
{
    files::ProviderHandle root;
    files::ProviderHandle pack;
    REQUIRE(files::CreateDirectoryProvider(".", root).Succeeded() == true);
    REQUIRE(files::CreatePackProvider(root, name, {}, pack).Succeeded() == true);
    return pack;
}

Level ReadFixture(std::string_view mark = "room.world.json")
{
    const files::ProviderHandle pack = OpenPack();
    files::ProviderFile* fileOrNull = nullptr;
    REQUIRE(pack.Get()->OpenRead(mark, fileOrNull).Succeeded() == true);
    core::UniquePtr<files::ProviderFile> file(fileOrNull);
    StaticArray<uint8, LEVEL_TEXT_CAPACITY_BYTES> bytes;
    REQUIRE(file->Size() <= bytes.GetSize());
    const usize size = static_cast<usize>(file->Size());
    const files::ReadResult read = file->ReadAt(0, {bytes.GetData(), size});
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == size);
    Level level;
    REQUIRE(ReadLevel({reinterpret_cast<const char*>(bytes.GetData()), size}, level).Error == LevelError::None);
    return level;
}

GameWorld BuildRoom(const Level& level)
{
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    return world;
}

struct Playback final
{
    audio::AudioSystem Audio;
    RoomCues Cues;
    explicit Playback(CueOptions options) : Cues(Audio, options)
    {
        REQUIRE(Audio.Initialize({}) == audio::Status::Ok);
        REQUIRE(Cues.Prepare(*OpenPack().Get()) == true);
    }
    ~Playback()
    {
        Cues.Reset();
        (void)Audio.BeginShutdown();
    }

    // Service at 10 ms intervals on the same mixer used by the device.
    bool Render(const GameWorld& world, usize blocks)
    {
        StereoBlock output;
        bool hasSignal = false;
        for (usize i = 0; i < blocks; ++i)
        {
            REQUIRE(Audio.RenderOffline({output.GetData(), output.GetSize()},
                                        audio::ChannelLayout::Stereo,
                                        audio::BufferLayout::Interleaved,
                                        FRAMES_PER_BLOCK) == audio::Status::Ok);
            for (float32 value : output)
            {
                hasSignal = hasSignal == true || value != 0;
            }
            Cues.Update(world, CueRequest::None);
        }
        return hasSignal;
    }
};
} // namespace

TEST_CASE("Packed landmarks share range, direction and closed wall visibility")
{
    Level level = ReadFixture();
    GameWorld world = BuildRoom(level);
    const RoomAnswer list = QueryRoom(world, CueRequest::List);
    REQUIRE(list.Count == 2);
    CHECK(list.Labels[0].Id.View() == "exit-a");
    CHECK(list.Labels[0].DistanceSquared == 100);
    CHECK(list.Labels[1].Id.View() == "post");
    CHECK(list.Labels[1].DistanceSquared == 90);
    CHECK(list.Labels[1].Direction == CueRequest::East);
    const RoomAnswer scan = QueryRoom(world, CueRequest::East);
    REQUIRE(scan.Count == 1);
    CHECK(scan.Labels[0].Id == list.Labels[1].Id);
    CHECK(QueryRoom(world, CueRequest::North).Count == 0);
    CHECK(QueryRoom(BuildRoom(ReadFixture("far.world.json")), CueRequest::List).Count == 0);
    CHECK(QueryRoom(BuildRoom(ReadFixture("split.world.json")), CueRequest::North).Labels[0].Id.View() == "post");
    level.Entities[0].Position = {-5.1F, 0};
    world = BuildRoom(level);
    CHECK(QueryRoom(world, CueRequest::List).Count == 1);
    level = ReadFixture("tie.world.json");
    world = BuildRoom(level);
    const RoomAnswer tie = QueryRoom(world, CueRequest::List);
    REQUIRE(tie.Count == 2);
    REQUIRE(tie.Labels[0].DistanceSquared == tie.Labels[1].DistanceSquared);
    CHECK(QueryRoom(world, CueRequest::East).Labels[0].Id.View() == "exit-a");
    level = ReadFixture("corner.world.json");
    world = BuildRoom(level);
    CHECK(QueryRoom(world, CueRequest::North).Count == 0);
    CHECK(QueryRoom(world, CueRequest::East).Count == 0);
    CHECK(QueryRoom(world, CueRequest::South).Labels[0].Id.View() == "exit-a");
    REQUIRE(QueryRoom(world, CueRequest::List).Count == 1);
    level.CollisionCount = 1;
    world = BuildRoom(level);
    CHECK(QueryRoom(world, CueRequest::East).Labels[0].Id.View() == "post");
    level.Entities[0].Position = {1, 0};
    world = BuildRoom(level);
    CHECK(QueryRoom(world, CueRequest::List).Labels[1].Direction == CueRequest::East);
}

TEST_CASE("Mixed label and companion retire together, including a pending play and a new World")
{
    GameWorld world = BuildRoom(ReadFixture());
    Playback player({ .Mode = CueMode::List, .Companion = CueCompanion::Active });
    RoomCues& cues = player.Cues;
    SpawnDustDraws draws;
    cues.Update(world, CueRequest::List);
    const RoomAnswer& answer = cues.GetAnswer();
    REQUIRE(answer.Count == 2);
    CHECK(answer.Active == MAX_ROOM_LABELS);
    CHECK(player.Render(world, 50) == false);
    CHECK(player.Render(world, 45) == true);
    REQUIRE(answer.Active == 0);
    const usize rows = WriteCompanion(answer, CueCompanion::Static, draws);
    CHECK(rows > 0);
    CHECK(WriteCompanion(answer, CueCompanion::Active, draws) == rows + 1);
    CHECK(WriteCompanion(answer, CueCompanion::Off, draws) == 0);
    CHECK(player.Render(world, 150) == true);
    REQUIRE(answer.Active == 1);
    CHECK(answer.Labels[answer.Active].Object == Landmark::Post);
    cues.Update(world, CueRequest::Stop);
    CHECK(answer.Count == 0);
    CHECK(answer.Active == MAX_ROOM_LABELS);
    (void)player.Render(world, 10);
    CHECK(player.Render(world, 20) == false);
    cues.Update(world, CueRequest::Repeat);
    REQUIRE(answer.Count == 2);
    cues.Reset();
    cues.Update(world, CueRequest::Repeat);
    CHECK(player.Render(world, 100) == false);
    CHECK(answer.Count == 0);
    cues.Update(world, CueRequest::List);
    REQUIRE(player.Render(world, 90) == true);
    Level next;
    REQUIRE(ReadLevel(BuiltinLevel("second-room"), next).Error == LevelError::None);
    world = BuildRoom(next);
    cues.Update(world, CueRequest::Repeat);
    CHECK(answer.Count == 0);
    (void)player.Render(world, 10);
    CHECK(player.Render(world, 230) == false);
    cues.Update(world, CueRequest::List);
    CHECK(answer.World == world.Registry().GetWorld());
    CHECK(answer.Count == 0);
}

TEST_CASE("Empty feedback is optional, edge-triggered and cannot interrupt a label")
{
    const GameWorld world = BuildRoom(ReadFixture());
    input::KeyboardSnapshot keyboard;
    keyboard.Down[input::KeyIndex(input::Key::ArrowRight)] = true;
    CHECK(ReadCueRequest(keyboard) == CueRequest::None);
    keyboard.Pressed[input::KeyIndex(input::Key::ArrowRight)] = true;
    CHECK(ReadCueRequest(keyboard) == CueRequest::East);
    keyboard.Pressed[input::KeyIndex(input::Key::KeyX)] = true;
    CHECK(ReadCueRequest(keyboard) == CueRequest::Stop);
    for (bool hasTone : {false, true})
    {
        Playback player({ .Mode = CueMode::Scan, .HasEmptyTone = hasTone });
        player.Cues.Update(world, CueRequest::North);
        CHECK(player.Render(world, 20) == hasTone);
        CHECK(player.Render(world, 10) == false);
        player.Cues.Update(world, CueRequest::East);
        CHECK(player.Render(world, 85) == true);
        player.Cues.Update(world, CueRequest::West);
        CHECK(player.Cues.GetAnswer().Active == 0);
    }
}

TEST_CASE("Room sound timing leaves the speech schedule fixed")
{
    const GameWorld world = BuildRoom(ReadFixture());
    for (RoomSound sound : {RoomSound::Quiet, RoomSound::LongGap, RoomSound::ShortGap, RoomSound::Overlap})
    {
        Playback player({ .Mode = CueMode::Scan, .Sound = sound });
        player.Cues.Update(world, CueRequest::East);
        CHECK(player.Render(world, 9) == false);
        CHECK(player.Render(world, 17) == (sound == RoomSound::LongGap));
        CHECK(player.Render(world, 13) == false);
        CHECK(player.Render(world, 17) == (sound == RoomSound::ShortGap));
        CHECK(player.Render(world, 4) == false);
        CHECK(player.Render(world, 20) == true);
        CHECK(player.Cues.GetAnswer().Active == 0);
    }
}

TEST_CASE("A fresh scan uses the completed tick without changing movement or replay")
{
    const Level level = ReadFixture();
    GameWorld world = BuildRoom(level);
    GameWorld control = BuildRoom(level);
    Playback player({ .Mode = CueMode::Both });
    player.Cues.Update(world, CueRequest::List);
    REQUIRE(player.Render(world, 95) == true);
    REQUIRE(player.Cues.GetAnswer().Active == 0);
    player.Cues.Update(world, CueRequest::Stop);
    player.Cues.Update(world, CueRequest::East);
    REQUIRE(player.Cues.GetAnswer().Labels[0].Object == Landmark::Post);
    for (usize tick = 1; tick <= 150; ++tick)
    {
        const TickInput input{ .Axis = {1, 0} };
        REQUIRE(world.RunTick(input) == Status::Success);
        REQUIRE(control.RunTick(input) == Status::Success);
        player.Cues.Update(world, tick == 1 ? CueRequest::Stop : CueRequest::None);
        if (tick == 105)
        {
            player.Cues.Update(world, CueRequest::Repeat);
            CHECK(player.Cues.GetAnswer().Tick == tick);
            const Transform* playerOrNull = world.Transforms().Find(world.FindAuthored("player-start"));
            REQUIRE(playerOrNull != nullptr);
            CHECK(player.Cues.GetAnswer().OriginWorld.X == playerOrNull->Current.X);
            CHECK(player.Cues.GetAnswer().Labels[0].Id.View() == "exit-a");
            player.Cues.Update(world, CueRequest::North);
            CHECK(player.Cues.GetAnswer().Labels[0].Id.View() == "post");
        }
        (void)player.Render(world, 2);
        REQUIRE(world.GetReplayHash() != 0);
        REQUIRE(world.GetReplayHash() == control.GetReplayHash());
    }
    CHECK(world.GetNextLevel().View() == "second-room");
    REQUIRE(player.Cues.GetAnswer().Active == 0);
    player.Cues.Reset();
    (void)player.Render(world, 10);
    CHECK(player.Render(world, 50) == false);
}

TEST_CASE("The spoken phrase matches the object and bearing shown for the packed room")
{
    // Compare actual stereo samples with an independent read of each expected packaged label.
    struct ExpectedPhrase final
    {
        std::string_view Id;
        std::string_view Path;
    };
    const auto checkPhrase = [](std::string_view mark, CueRequest request, ExpectedPhrase phrase) {
        const GameWorld world = BuildRoom(ReadFixture(mark));
        Playback player({ .Mode = CueMode::Scan, .Companion = CueCompanion::Active });
        player.Cues.Update(world, request);
        const RoomAnswer& answer = player.Cues.GetAnswer();
        REQUIRE(answer.Count == 1);
        CHECK(answer.Labels[0].Id.View() == phrase.Id);
        CHECK(answer.Labels[0].Direction == request);
        REQUIRE(player.Render(world, 60) == false);

        const files::ProviderHandle pack = OpenPack();
        files::ProviderFile* fileOrNull = nullptr;
        REQUIRE(pack.Get()->OpenRead(phrase.Path, fileOrNull).Succeeded() == true);
        core::UniquePtr<files::ProviderFile> file(fileOrNull);
        Array<uint8> bytes;
        REQUIRE(bytes.TryResize(static_cast<usize>(file->Size())) == true);
        REQUIRE(file->ReadAt(0, {bytes.GetData(), bytes.GetSize()}).BytesRead == bytes.GetSize());
        audio::AudioSystem reference;
        REQUIRE(reference.Initialize({}) == audio::Status::Ok);
        audio::ClipHandle clip;
        REQUIRE(reference.PrepareClip({bytes.GetData(), bytes.GetSize()}, {}, clip) == audio::Status::Ok);
        audio::VoiceHandle voice;
        REQUIRE(reference.PlayClip({ .Clip = clip }, voice) == audio::Status::Ok);
        StereoBlock actual;
        StereoBlock expected;
        bool hasSpeech = false;
        for (usize block = 0; block < 180; ++block)
        {
            REQUIRE(player.Audio.RenderOffline({actual.GetData(), actual.GetSize()},
                                               audio::ChannelLayout::Stereo,
                                               audio::BufferLayout::Interleaved,
                                               FRAMES_PER_BLOCK) == audio::Status::Ok);
            REQUIRE(reference.RenderOffline({expected.GetData(), expected.GetSize()},
                                            audio::ChannelLayout::Stereo,
                                            audio::BufferLayout::Interleaved,
                                            FRAMES_PER_BLOCK) == audio::Status::Ok);
            player.Cues.Update(world, CueRequest::None);
            reference.Service();
            for (usize i = 0; i < actual.GetSize(); ++i)
            {
                if (actual[i] != expected[i])
                {
                    FAIL("Wrong packaged phrase for this object and bearing");
                }
                hasSpeech = hasSpeech == true || actual[i] != 0;
            }
        }
        CHECK(hasSpeech == true);
        CHECK(answer.Active == MAX_ROOM_LABELS);
        REQUIRE(reference.BeginShutdown() == audio::Status::Ok);
    };
    checkPhrase("room.world.json", CueRequest::East, { .Id = "post", .Path = "post-east.wav" });
    checkPhrase("split.world.json", CueRequest::East, { .Id = "exit-a", .Path = "exit-east.wav" });
    checkPhrase("split.world.json", CueRequest::North, { .Id = "post", .Path = "post-north.wav" });
    checkPhrase("corner.world.json", CueRequest::South, { .Id = "exit-a", .Path = "exit-south.wav" });
}

TEST_CASE("Unavailable output and a missing packaged clip leave the World playable")
{
    GameWorld world = BuildRoom(ReadFixture());
    audio::AudioSystem system;
    RoomCues cues(system, { .Mode = CueMode::List });
    CHECK(cues.Prepare(*OpenPack().Get()) == false);
    REQUIRE(system.Initialize({}) == audio::Status::Ok);
    CHECK(cues.Prepare(*OpenPack("missing.lupak").Get()) == false);
    cues.Update(world, CueRequest::List);
    CHECK(cues.IsAvailable() == false);
    CHECK(world.RunTick({ .Axis = {1, 0} }) == Status::Success);
    REQUIRE(system.BeginShutdown() == audio::Status::Ok);
}
