#include "internal/actor_sprites.h"
#include "actor_atlas_data.h"
#include <ludus/content/sprite_format/limits.h>
namespace ludus::world_demo
{
namespace
{
namespace sprite_atlas = content::sprite_atlas;
static_assert(MAX_SPRITE_POSE_FRAME + 1 == content::sprite_format::MAX_FRAMES);
static_assert(MAX_ACTOR_SPRITES <= graphics::sprites::MAX_SPRITES);
/// Clips every actor atlas has: a room entered through an exit may use either.
constexpr ActorSprite REQUIRED_CLIPS[]{ActorSprite::Player, ActorSprite::Guard};

/// Append text, cutting it at the message's capacity.
void AppendText(LevelSpriteMessage& inoutMessage, std::string_view text) noexcept
{
    const usize available = MAX_LEVEL_SPRITE_MESSAGE_BYTES - inoutMessage.GetView().size();
    (void)inoutMessage.TryAppend(text.substr(0, text.size() < available ? text.size() : available));
}
} // namespace

std::string_view GetSpriteClipName(ActorSprite sprite) noexcept
{
    switch (sprite)
    {
        case ActorSprite::None:
            return {};
        case ActorSprite::Player:
            return "player";
        case ActorSprite::Guard:
            return "guard";
    }
    return {};
}

foundation::BorrowedView<const uint8> GetBuiltinSpriteAtlas() noexcept
{
    return {ACTOR_ATLAS_BYTES, sizeof(ACTOR_ATLAS_BYTES)};
}

bool TryReadLevelSprites(const Level& level,
                         foundation::BorrowedView<const uint8> bytes,
                         sprite_atlas::SpriteAtlasView& outAtlas,
                         LevelSpriteMessage& outMessage) noexcept
{
    const std::string_view file =
        level.SpriteAtlas.View().empty() == true ? std::string_view("built-in atlas") : level.SpriteAtlas.View();
    sprite_atlas::SpriteAtlasView atlas;
    sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    sprite_atlas::SpriteMessage detail;
    if (sprite_atlas::ReadSpriteAtlas(bytes, atlas, diagnostic) != sprite_atlas::SpriteAtlasStatus::Ok)
    {
        sprite_atlas::DescribeSpriteAtlasProblem(diagnostic, detail);
        outMessage = {};
        AppendText(outMessage, file);
        AppendText(outMessage, ": ");
        AppendText(outMessage, detail.GetView());
        return false;
    }
    for (const ActorSprite sprite : REQUIRED_CLIPS)
    {
        sprite_atlas::SpriteClip clip;
        if (atlas.TryFindClip(GetSpriteClipName(sprite), clip) != sprite_atlas::SpriteAtlasStatus::Ok)
        {
            outMessage = {};
            AppendText(outMessage, file);
            AppendText(outMessage, ": the sprite atlas has no \"");
            AppendText(outMessage, GetSpriteClipName(sprite));
            AppendText(outMessage, "\" clip. Add it to the sheet's recipe and cook the atlas again.");
            return false;
        }
    }
    for (usize i = 0; i < level.EntityCount; ++i)
    {
        const Recipe& recipe = level.Entities[i];
        sprite_atlas::SpriteFrame frame;
        if (recipe.Pose.IsPinned == true &&
            atlas.TryGetFrame(recipe.Pose.Frame, frame, diagnostic) != sprite_atlas::SpriteAtlasStatus::Ok)
        {
            sprite_atlas::DescribeSpriteAtlasProblem(diagnostic, detail);
            outMessage = {};
            AppendText(outMessage, recipe.Id.View());
            AppendText(outMessage, " / Sprite pose / Frame: ");
            AppendText(outMessage, detail.GetView());
            return false;
        }
    }
    outAtlas = atlas;
    return true;
}

void DescribeUnreadableSpriteAtlas(const SpriteAtlasPath& path, LevelSpriteMessage& outMessage) noexcept
{
    outMessage = {};
    AppendText(outMessage, "Sprite atlas \"");
    AppendText(outMessage, path.View());
    AppendText(outMessage,
               "\" is missing, unreadable or too large. Cook it beside the World file with ludus-cook sprites, or "
               "remove the Sprite atlas component from Level settings to use the built-in atlas.");
}

bool AreSpritePosesInAtlas(const RenderFrame& frame, const sprite_atlas::SpriteAtlasView& atlas) noexcept
{
    for (usize i = 0; i < frame.Count; ++i)
    {
        const SpritePose& pose = frame.Draws[i].Pose;
        if (pose.IsPinned == true && pose.Frame >= atlas.GetInfo().FrameCount)
        {
            return false;
        }
    }
    return true;
}

SpriteAnimator::Clock SpriteAnimator::findClock(EntityId entity) const noexcept
{
    for (usize i = 0; i < mCount; ++i)
    {
        if (mClocks[i].Entity == entity)
        {
            return mClocks[i];
        }
    }
    return { .Entity = entity };
}

void SpriteAnimator::Advance(const RenderFrame& frame, foundation::time::Duration elapsed) noexcept
{
    foundation::StaticArray<Clock, MAX_ACTOR_SPRITES> clocks{};
    usize count = 0;
    for (usize i = 0; i < frame.Count && count < MAX_ACTOR_SPRITES; ++i)
    {
        const Draw& draw = frame.Draws[i];
        if (draw.Sprite == ActorSprite::None)
        {
            continue;
        }
        Clock clock = findClock(draw.Entity);
        const bool isMoving = draw.Step.X != 0 || draw.Step.Y != 0;
        clock.ElapsedNanoseconds = isMoving == true ? clock.ElapsedNanoseconds + elapsed.Nanoseconds : 0;
        if (draw.Step.X != 0)
        {
            clock.IsMirrored = draw.Step.X < 0;
        }
        clocks[count++] = clock;
    }
    mClocks = clocks;
    mCount = count;
}

usize SpriteAnimator::WriteSprites(const RenderFrame& frame,
                                   const sprite_atlas::SpriteAtlasView& atlas,
                                   ActorSprites& outSprites) const noexcept
{
    usize count = 0;
    for (usize i = 0; i < frame.Count && count < MAX_ACTOR_SPRITES; ++i)
    {
        const Draw& draw = frame.Draws[i];
        sprite_atlas::SpriteClip clip;
        if (draw.Sprite == ActorSprite::None ||
            atlas.TryFindClip(GetSpriteClipName(draw.Sprite), clip) != sprite_atlas::SpriteAtlasStatus::Ok)
        {
            continue;
        }
        const Clock clock = findClock(draw.Entity);
        const bool isPinned = draw.Pose.IsPinned == true && draw.Pose.Frame < atlas.GetInfo().FrameCount;
        outSprites[count++] =
        {
            .PositionWorld = {draw.Position.X, draw.Position.Y, 0},
            .HeightWorld = draw.HalfExtent.Y * 2,
            .Frame = isPinned == true ? draw.Pose.Frame : sprite_atlas::GetClipFrame(clip, clock.ElapsedNanoseconds),
            .IsMirrored = isPinned == true ? draw.Pose.IsMirrored : clock.IsMirrored,
            .Tint = {draw.Color[0], draw.Color[1], draw.Color[2], 1},
            .Layer = draw.Sprite == ActorSprite::Player ? PLAYER_SPRITE_LAYER : GUARD_SPRITE_LAYER,
            .Order = static_cast<int32>(i),
        };
    }
    return count;
}

void SpriteAnimator::Reset() noexcept
{
    mClocks = {};
    mCount = 0;
}
} // namespace ludus::world_demo
