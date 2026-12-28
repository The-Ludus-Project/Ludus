#include "internal/actor_sprites.h"
#include "internal/render_items.h"
#include "internal/world.h"
#include <catch2/catch_test_macros.hpp>
#include <cstdio>
#include <ludus/content/sprite_format/luspr.h>
#include <ludus/foundation/containers/array.hpp>
#include <string>
using namespace ludus::world_demo;
namespace sprite_atlas = ludus::content::sprite_atlas;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::time::Duration;
using ludus::foundation::time::NANOSECONDS_PER_MILLISECOND;
namespace
{
constexpr std::string_view PLAYER_COMPONENTS = R"("player":{"speed":4,"health":3,"sprite":"player"})";
constexpr std::string_view SETTINGS_END = R"("vertical_extent":14}})";

/// A small valid World whose actors and settings take extra components.
std::string MakeWorld(const std::string& playerExtra, const std::string& guardExtra, const std::string& settingsExtra)
{
    const std::string transform = R"("transform":{"x":-2,"y":0,"rotation":0,"scale_x":1,"scale_y":1},)";
    return std::string(R"({"version":1,"schema":"ludus.world-demo.v1","entities":[)") +
           R"({"id":"player-start","name":"player-start","components":{)" + transform + std::string(PLAYER_COMPONENTS) +
           playerExtra + "}}," + R"({"id":"guard-a","name":"guard-a","components":{)" +
           R"("transform":{"x":3,"y":1,"rotation":0,"scale_x":1,"scale_y":1},)" +
           R"("enemy":{"speed":2,"health":2,"sprite":"guard","target":"player-start"})" + guardExtra + "}}," +
           R"({"id":"level-settings","name":"Level settings","components":{"settings":{"id":"room","seed":"42",)" +
           R"("min_x":-8,"min_y":-5,"max_x":8,"max_y":5,"camera_x":0,"camera_y":0,)" + std::string(SETTINGS_END) +
           settingsExtra + "}]}";
}

/// SETTINGS_END closes the settings object and the components object; reopen the latter for one more component.
std::string MakeSpriteAtlasWorld(const std::string& file)
{
    std::string world = MakeWorld("", "", "");
    const size_t end = world.find(SETTINGS_END) + SETTINGS_END.size() - 1;
    return world.insert(end, R"(,"sprite_atlas":{"file":")" + file + R"("})");
}

LevelError GetLevelError(const std::string& text, Level& outLevel)
{
    return ReadLevel(text, outLevel).Error;
}

sprite_atlas::SpriteAtlasView ReadAtlas(BorrowedView<const uint8> bytes)
{
    sprite_atlas::SpriteAtlasView atlas;
    sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    REQUIRE(sprite_atlas::ReadSpriteAtlas(bytes, atlas, diagnostic) == sprite_atlas::SpriteAtlasStatus::Ok);
    return atlas;
}

Array<uint8> ReadMarkerAtlas()
{
    const std::string path = std::string(LUDUS_WORLD_SPRITE_FIXTURES) + "/marker.luspr";
    std::FILE* fileOrNull = std::fopen(path.c_str(), "rb");
    REQUIRE(fileOrNull != nullptr);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(65536) == true);
    const usize size = std::fread(bytes.GetData(), 1, bytes.GetSize(), fileOrNull);
    REQUIRE(std::fclose(fileOrNull) == 0);
    REQUIRE(bytes.TryResize(size) == true);
    return bytes;
}

RenderFrame MakeActorFrame(float32 step, SpritePose pose = {})
{
    RenderFrame frame;
    frame.Draws[0] = { .HalfExtent = {8, 8}, .Color = {1, 1, 1, 1} };
    frame.Draws[1] =
    {
        .HalfExtent = {0.4F, 0.4F},
        .Color = {1, 0.65F, 0.15F, 1},
        .Sprite = ActorSprite::Player,
        .Pose = pose,
        .Entity = { .World = 7, .Slot = 1, .Generation = 1 },
        .Step = {step, 0},
    };
    frame.Count = 2;
    return frame;
}

uint32 GetFrame(const SpriteAnimator& animator, const RenderFrame& frame, const sprite_atlas::SpriteAtlasView& atlas)
{
    ActorSprites sprites;
    REQUIRE(animator.WriteSprites(frame, atlas, sprites) == 1);
    return sprites[0].Frame;
}

GameWorld BuildWorld(const std::string& text)
{
    Level level;
    REQUIRE(GetLevelError(text, level) == LevelError::None);
    GameWorld world;
    Status status = world.Prepare(level, MAX_WORLD_ENTITIES, WorldSeed{});
    while (status == Status::Success && world.IsBuilt() == false)
    {
        status = world.BuildNext();
    }
    REQUIRE(status == Status::Success);
    return world;
}
} // namespace

TEST_CASE("A moving actor's clip crosses the sheet's row and loops on the presentation clock", "[world-demo][sprites]")
{
    const Array<uint8> marker = ReadMarkerAtlas();
    const sprite_atlas::SpriteAtlasView atlas = ReadAtlas({marker.GetData(), marker.GetSize()});
    SpriteAnimator animator;
    const RenderFrame right = MakeActorFrame(0.05F);
    animator.Advance(right, {});
    CHECK(GetFrame(animator, right, atlas) == 0);
    // 100 ms per frame: slot 2 ends the first row, slot 3 starts the second and slot 0 follows slot 5.
    const uint32 expected[]{1, 2, 3, 4, 5, 0, 1};
    for (const uint32 slot : expected)
    {
        animator.Advance(right, Duration{50 * NANOSECONDS_PER_MILLISECOND});
        animator.Advance(right, Duration{50 * NANOSECONDS_PER_MILLISECOND});
        CHECK(GetFrame(animator, right, atlas) == slot);
    }
    // A paused game accepts no presentation time.
    animator.Advance(right, {});
    CHECK(GetFrame(animator, right, atlas) == 1);

    // Moving left mirrors the actor, and standing keeps the direction and shows the first frame.
    ActorSprites sprites;
    const RenderFrame left = MakeActorFrame(-0.05F);
    animator.Advance(left, Duration{10 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(animator.WriteSprites(left, atlas, sprites) == 1);
    CHECK(sprites[0].IsMirrored == true);
    CHECK(sprites[0].Frame == 1);
    const RenderFrame standing = MakeActorFrame(0);
    animator.Advance(standing, Duration{10 * NANOSECONDS_PER_MILLISECOND});
    REQUIRE(animator.WriteSprites(standing, atlas, sprites) == 1);
    CHECK(sprites[0].IsMirrored == true);
    CHECK(sprites[0].Frame == 0);
    CHECK(sprites[0].Layer == PLAYER_SPRITE_LAYER);
    CHECK(sprites[0].HeightWorld == 0.8F);
    CHECK(sprites[0].Tint.Y == 0.65F);
}

TEST_CASE("A pinned pose ignores the clock and one outside the atlas falls back to the clip", "[world-demo][sprites]")
{
    const sprite_atlas::SpriteAtlasView atlas = ReadAtlas(GetBuiltinSpriteAtlas());
    SpriteAnimator animator;
    const RenderFrame pinned = MakeActorFrame(0.05F, { .IsPinned = true, .Frame = 3, .IsMirrored = true });
    animator.Advance(pinned, {});
    animator.Advance(pinned, Duration{250 * NANOSECONDS_PER_MILLISECOND});
    ActorSprites sprites;
    REQUIRE(animator.WriteSprites(pinned, atlas, sprites) == 1);
    CHECK(sprites[0].Frame == 3);
    CHECK(sprites[0].IsMirrored == true);
    CHECK(AreSpritePosesInAtlas(pinned, atlas) == true);

    // Only a room entered through an exit gets here: its own atlas would have been checked.
    const RenderFrame outside = MakeActorFrame(0.05F, { .IsPinned = true, .Frame = 6, .IsMirrored = true });
    CHECK(AreSpritePosesInAtlas(outside, atlas) == false);
    REQUIRE(animator.WriteSprites(outside, atlas, sprites) == 1);
    CHECK(sprites[0].Frame == 2);
    CHECK(sprites[0].IsMirrored == false);
    CHECK(animator.WriteSprites(outside, {}, sprites) == 0);
}

TEST_CASE("World sprites are checked against their atlas with an actor-named repair", "[world-demo][sprites]")
{
    const auto check = [](const std::string& world, BorrowedView<const uint8> bytes) {
        Level level;
        REQUIRE(GetLevelError(world, level) == LevelError::None);
        sprite_atlas::SpriteAtlasView atlas;
        LevelSpriteMessage message;
        return TryReadLevelSprites(level, bytes, atlas, message) == true ? std::string()
                                                                         : std::string(message.GetView());
    };
    const BorrowedView<const uint8> builtin = GetBuiltinSpriteAtlas();
    CHECK(check(MakeWorld("", "", ""), builtin).empty());
    CHECK(check(MakeWorld(R"(,"sprite_pose":{"frame":5,"mirrored":true})", "", ""), builtin).empty());
    // Zero-based slot 6 of a six-frame sheet, which a repeating sampler would silently wrap to slot 0.
    const std::string outside = check(MakeWorld("", R"(,"sprite_pose":{"frame":6,"mirrored":false})", ""), builtin);
    CHECK(outside.starts_with("guard-a / Sprite pose / Frame: ") == true);
    CHECK(outside.find("6") != std::string::npos);

    // An oversized page and a truncated file name the World's file.
    Array<uint8> bytes = ReadMarkerAtlas();
    const std::string custom = MakeSpriteAtlasWorld("art/marker.luspr");
    CHECK(check(custom, {bytes.GetData(), bytes.GetSize()}).empty());
    CHECK(check(custom, {bytes.GetData(), bytes.GetSize() / 2}).starts_with("art/marker.luspr: ") == true);

    LevelSpriteMessage missing;
    Level level;
    REQUIRE(GetLevelError(custom, level) == LevelError::None);
    DescribeUnreadableSpriteAtlas(level.SpriteAtlas, missing);
    CHECK(missing.GetView().find("art/marker.luspr") != std::string_view::npos);
    CHECK(missing.GetView().find("ludus-cook sprites") != std::string_view::npos);
}

TEST_CASE("The World reader accepts sprite components and rejects unsafe or malformed ones", "[world-demo][sprites]")
{
    Level level;
    REQUIRE(GetLevelError(MakeWorld(R"(,"sprite_pose":{"frame":4,"mirrored":true})", "", ""), level) ==
            LevelError::None);
    for (usize i = 0; i < level.EntityCount; ++i)
    {
        const bool isPlayer = level.Entities[i].Id.View() == "player-start";
        CHECK(level.Entities[i].Pose.IsPinned == isPlayer);
        CHECK(level.Entities[i].Pose.Frame == (isPlayer == true ? 4U : 0U));
    }
    for (const char* pose : {R"({"frame":-1,"mirrored":true})",
                             R"({"frame":1024,"mirrored":true})",
                             R"({"frame":1.5,"mirrored":true})",
                             R"({"frame":1})",
                             R"({"frame":1,"mirrored":1})",
                             R"({"frame":1,"mirrored":false,"extra":0})"})
    {
        INFO(pose);
        CHECK(GetLevelError(MakeWorld(std::string(R"(,"sprite_pose":)") + pose, "", ""), level) ==
              LevelError::InvalidValue);
    }
    CHECK(GetLevelError(MakeSpriteAtlasWorld("sprites/actor.luspr"), level) == LevelError::None);
    CHECK(level.SpriteAtlas.View() == "sprites/actor.luspr");
    for (const std::string& path : {std::string(),
                                    std::string("/etc/atlas.luspr"),
                                    std::string("../atlas.luspr"),
                                    std::string("art/../../atlas.luspr"),
                                    std::string("art//atlas.luspr"),
                                    std::string("./atlas.luspr"),
                                    std::string("C:/atlas.luspr"),
                                    std::string("art\\\\atlas.luspr"),
                                    std::string("art/"),
                                    std::string(SPRITE_ATLAS_PATH_CAPACITY_BYTES, 'a')})
    {
        INFO(path);
        CHECK(GetLevelError(MakeSpriteAtlasWorld(path), level) == LevelError::InvalidValue);
    }
}

TEST_CASE("Gameplay is identical whatever sprites a World shows", "[world-demo][sprites]")
{
    GameWorld plain = BuildWorld(MakeWorld("", "", ""));
    GameWorld posed = BuildWorld(MakeWorld(R"(,"sprite_pose":{"frame":2,"mirrored":false})",
                                           R"(,"sprite_pose":{"frame":3,"mirrored":true})",
                                           ""));
    GameWorld atlas = BuildWorld(MakeSpriteAtlasWorld("art/marker.luspr"));
    SpriteAnimator animator;
    const sprite_atlas::SpriteAtlasView builtin = ReadAtlas(GetBuiltinSpriteAtlas());
    bool hasDifferentFrame = false;
    for (usize tick = 0; tick < 180; ++tick)
    {
        const TickInput input{ .Axis = {tick < 90 ? 1.0F : -1.0F, 0.25F}, .IsPressed = tick % 30 == 0 };
        REQUIRE(plain.RunTick(input) == Status::Success);
        REQUIRE(posed.RunTick(input) == Status::Success);
        REQUIRE(atlas.RunTick(input) == Status::Success);
        RenderFrame plainFrame;
        RenderFrame posedFrame;
        REQUIRE(plain.Extract(0.5F, plainFrame));
        REQUIRE(posed.Extract(0.5F, posedFrame));
        // Animate one world only, at an irregular presentation rate.
        animator.Advance(plainFrame, Duration{(tick % 7) * 5 * NANOSECONDS_PER_MILLISECOND});
        ActorSprites plainSprites;
        ActorSprites posedSprites;
        const usize count = animator.WriteSprites(plainFrame, builtin, plainSprites);
        REQUIRE(SpriteAnimator().WriteSprites(posedFrame, builtin, posedSprites) == count);
        for (usize i = 0; i < count; ++i)
        {
            hasDifferentFrame = hasDifferentFrame || plainSprites[i].Frame != posedSprites[i].Frame;
            CHECK(plainSprites[i].PositionWorld.X == posedSprites[i].PositionWorld.X);
        }
        REQUIRE(plain.GetReplayHash() == posed.GetReplayHash());
        REQUIRE(plain.GetReplayHash() == atlas.GetReplayHash());
    }
    CHECK(hasDifferentFrame == true);
}

TEST_CASE("Omitting actor quads keeps every other item's identity and depth", "[world-demo][sprites]")
{
    const GameWorld world = BuildWorld(MakeWorld("", "", ""));
    RenderFrame frame;
    REQUIRE(world.Extract(0, frame));
    FrameItems all;
    FrameItems rest;
    usize allCount = 0;
    usize restCount = 0;
    REQUIRE(TryBuildFrameItems(frame, {}, all, allCount) == ludus::graphics::rhi::RasterStatus::Ready);
    REQUIRE(TryBuildFrameItems(frame, {}, rest, restCount, {}, ActorItems::Omitted) ==
            ludus::graphics::rhi::RasterStatus::Ready);
    REQUIRE(restCount + 2 == allCount);
    usize next = 0;
    for (usize i = 0; i < allCount; ++i)
    {
        if (frame.Draws[i].Sprite == ActorSprite::None)
        {
            CHECK(rest[next].SourceId == all[i].SourceId);
            CHECK(rest[next].Transform.Translation.Z == all[i].Transform.Translation.Z);
            ++next;
        }
    }
    CHECK(next == restCount);
}
