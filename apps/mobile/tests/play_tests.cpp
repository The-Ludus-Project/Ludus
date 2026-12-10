#include "../play_session.hpp"

#include "test_files.hpp"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::mobile;
using ludus::foundation::String;
using ludus::input::ContactKind;
using ludus::input::TouchPhase;
using ludus::test_support::CreateScratchDirectory;
using ludus::test_support::RemoveTree;

class ScratchDirectory final
{
public:
    ScratchDirectory()
    {
        REQUIRE(CreateScratchDirectory("ludus-play-test", Path));
    }

    ~ScratchDirectory()
    {
        (void)RemoveTree(Path.GetView());
    }

    String Path;
};

struct ResultTrace final
{
    uint32 CollectCount = 0;
    uint32 SaveCount = 0;
    uint32 CancelCount = 0;
    uint64 Score = 0;
};
ResultTrace gTrace{};

void Record(const PlayRecord& record) noexcept
{
    const std::string_view event = record.Name;
    if (event == "collected")
    {
        gTrace.CollectCount += record.Detail;
        gTrace.Score = record.Value;
    }
    if (event == "saved")
    {
        ++gTrace.SaveCount;
    }
    if (event == "loaded")
    {
        gTrace.Score = record.Value;
    }
    if (event == "touch" && record.Detail == static_cast<uint32>(TouchPhase::Cancelled))
    {
        ++gTrace.CancelCount;
    }
}

void Touch(PlaySession& inoutGame, uint64 key, TouchPhase phase, TouchPosition positionPixel) noexcept
{
    inoutGame.Ingest(
        { .Phase = phase, .Kind = ContactKind::Finger, .NativeContactKey = key, .PositionPixel = positionPixel });
}

void Tap(PlaySession& inoutGame, uint64 key, TouchPosition positionPixel) noexcept
{
    Touch(inoutGame, key, TouchPhase::Began, positionPixel);
    Touch(inoutGame, key, TouchPhase::Ended, positionPixel);
    inoutGame.Advance(1);
}

constexpr TouchPosition MOVE_PIXEL{90, 420};
constexpr TouchPosition COLLECT_PIXEL{540, 420};
constexpr TouchPosition SAVE_PIXEL{380, 420};
constexpr PlayGeometry LANDSCAPE{640, 480, 1, 16, 24, 20, 20, 1};
constexpr uint64 WALK_TICKS = 90;
} // namespace

TEST_CASE("Packaged mobile route saves only on explicit confirmation and reloads", "[mobile][persistence]")
{
    ScratchDirectory scratch;
    const PlayRoots roots{ .SaveDirectory = scratch.Path.GetView(), .CacheDirectory = {} };
    filesystem::ProviderHandle package;
    REQUIRE(filesystem::CreateDirectoryProvider(LUDUS_TEST_PLAY_ASSETS, package).Succeeded());
    gTrace = {};
    {
        PlaySession game(Record);
        REQUIRE(game.Open(package, roots));
        game.SetGeometry(LANDSCAPE);
        REQUIRE(game.BuildFrame().DrawCount != 0);
        Touch(game, 1, TouchPhase::Began, MOVE_PIXEL);
        game.Advance(WALK_TICKS);
        Tap(game, 2, COLLECT_PIXEL);
        CHECK(gTrace.CollectCount == 1);
        game.Advance(WALK_TICKS);
        Touch(game, 2, TouchPhase::Began, COLLECT_PIXEL);
        game.Advance(1);
        game.Suspend();
        CHECK(gTrace.CancelCount == 2);
        game.SetGeometry(LANDSCAPE);
        Touch(game, 2, TouchPhase::Ended, COLLECT_PIXEL);
        game.Advance(1);
        CHECK(gTrace.CollectCount == 1);
        // An earlier Save release writes the old score even when Collect ends in the same step.
        Touch(game, 1, TouchPhase::Began, SAVE_PIXEL);
        Touch(game, 3, TouchPhase::Began, COLLECT_PIXEL);
        Touch(game, 1, TouchPhase::Ended, SAVE_PIXEL);
        Touch(game, 3, TouchPhase::Ended, COLLECT_PIXEL);
        game.Advance(1);
        REQUIRE(gTrace.SaveCount == 1);
        CHECK(gTrace.Score == 2);
        game.Suspend();
        game.SetGeometry(LANDSCAPE);
        CHECK(gTrace.Score == 2);
    }

    PlaySession relaunched(Record);
    REQUIRE(relaunched.Open(package, roots));
    CHECK(gTrace.Score == 1);
    relaunched.SetGeometry(LANDSCAPE);
    CHECK(relaunched.BuildFrame().DrawCount != 0);
}

TEST_CASE("Layout replacement cancels an old release and save failures preserve data", "[mobile][persistence]")
{
    ScratchDirectory scratch;
    const PlayRoots roots{ .SaveDirectory = scratch.Path.GetView(), .CacheDirectory = {} };
    filesystem::ProviderHandle package;
    REQUIRE(filesystem::CreateDirectoryProvider(LUDUS_TEST_PLAY_ASSETS, package).Succeeded());
    PlaySession game(Record);
    gTrace = {};
    REQUIRE(game.Open(package, roots));
    game.SetGeometry(LANDSCAPE);
    Touch(game, 1, TouchPhase::Began, MOVE_PIXEL);
    game.Advance(WALK_TICKS);
    Touch(game, 1, TouchPhase::Ended, MOVE_PIXEL);
    game.Advance(WALK_TICKS);
    Touch(game, 2, TouchPhase::Began, COLLECT_PIXEL);
    game.Advance(1);
    PlayGeometry resized = LANDSCAPE;
    resized.RightInsetPixel = 200;
    game.SetGeometry(resized);
    Touch(game, 2, TouchPhase::Ended, {365, 420});
    game.Advance(1);
    CHECK(gTrace.CollectCount == 0);
    Tap(game, 3, {365, 420});
    REQUIRE(gTrace.CollectCount == 1);

    filesystem::WriteDirectory writer;
    REQUIRE(writer.Open(scratch.Path.GetView()).Succeeded());
    constexpr ludus::foundation::uint8 UNKNOWN_SCHEMA[]{2, 0, 0, 0, 7, 0, 0, 0};
    REQUIRE(writer.Publish(PLAY_SAVE_NAME, UNKNOWN_SCHEMA).Outcome.Succeeded());
    PlayStorage storage;
    REQUIRE(storage.Mount(package, roots).Succeeded());
    uint32 score = 42;
    CHECK(storage.LoadScore(score).Code == filesystem::Status::Unsupported);
    CHECK(score == 42);

    filesystem::ProviderHandle empty;
    REQUIRE(filesystem::CreateMemoryProvider({}, empty).Succeeded());
    CHECK(storage.Mount(empty, roots).Code == filesystem::Status::NotFound);
    PlayScene scene;
    CHECK(storage.LoadScene(scene).Succeeded());
}

TEST_CASE("Mobile drag commits the same shared-prefix preview only on a valid release", "[mobile][touch]")
{
    ScratchDirectory scratch;
    const PlayRoots roots{ .SaveDirectory = scratch.Path.GetView(), .CacheDirectory = {} };
    filesystem::ProviderHandle package;
    REQUIRE(filesystem::CreateDirectoryProvider(LUDUS_TEST_PLAY_ASSETS, package).Succeeded());
    PlaySession game(Record, { .HasDrag = true });
    gTrace = {};
    REQUIRE(game.Open(package, roots));
    game.SetGeometry(LANDSCAPE);
    const TouchPosition originPixel{90, 180};
    const TouchPosition targetPixel{540, 180};
    const TouchPosition outsidePixel{440, 180};

    Touch(game, 1, TouchPhase::Began, originPixel);
    game.Advance(1);
    const ludus::foundation::usize withPreview = game.BuildFrame().DrawCount;
    Touch(game, 1, TouchPhase::Moved, targetPixel);
    game.Advance(1);
    CHECK(gTrace.CollectCount == 0);
    Touch(game, 1, TouchPhase::Ended, outsidePixel);
    game.Advance(1);
    CHECK(game.BuildFrame().DrawCount < withPreview);
    CHECK(gTrace.CollectCount == 0);

    Touch(game, 1, TouchPhase::Began, originPixel);
    Touch(game, 1, TouchPhase::Moved, targetPixel);
    game.Advance(1);
    game.Suspend();
    game.SetGeometry(LANDSCAPE);
    Touch(game, 1, TouchPhase::Ended, targetPixel);
    game.Advance(1);
    CHECK(gTrace.CollectCount == 0);

    Touch(game, 2, TouchPhase::Began, originPixel);
    Touch(game, 2, TouchPhase::Moved, targetPixel);
    Touch(game, 2, TouchPhase::Ended, targetPixel);
    game.Advance(1);
    CHECK(gTrace.CollectCount == 1);
}
