#pragma once
// Atlas-backed sprites of the World demo's actors, shared by the player and the Editor's World viewport.
//
// Everything here is presentation state. The simulation, checkpoints and the replay hash never read it, so two runs
// that show different frames play identically. See docs/architecture/renderer-systems.md#atlas-backed-sprites.
#include "level.h"
#include "world.h"
#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/sprites/sprites.hpp>
#include <string_view>
namespace ludus::world_demo
{
/// Painter layer of guards. Every enemy is drawn before any player.
inline constexpr int32 GUARD_SPRITE_LAYER = 0;
/// Painter layer of the player, which covers the guards.
inline constexpr int32 PLAYER_SPRITE_LAYER = 1;
/// Most sprites one frame draws: every active entity.
inline constexpr usize MAX_ACTOR_SPRITES = MAX_WORLD_ENTITIES;
/// Longest message about a World's sprites, in bytes.
inline constexpr usize MAX_LEVEL_SPRITE_MESSAGE_BYTES = 511;
/// Bounded message about a World's sprites.
using LevelSpriteMessage = foundation::StaticString<MAX_LEVEL_SPRITE_MESSAGE_BYTES>;
/// Sprites of one frame.
using ActorSprites = foundation::StaticArray<graphics::sprites::WorldSprite, MAX_ACTOR_SPRITES>;

/// Clip an actor plays: "player" or "guard"; empty for ActorSprite::None.
[[nodiscard]] std::string_view GetSpriteClipName(ActorSprite sprite) noexcept;
/// Bytes of the atlas cooked from sprites/actor.png. Static storage.
[[nodiscard]] foundation::BorrowedView<const uint8> GetBuiltinSpriteAtlas() noexcept;
/// @brief Validate atlas bytes and everything a World asks of them: both actor clips and every pinned frame.
/// @param level Validated World.
/// @param bytes Complete atlas file, or GetBuiltinSpriteAtlas; the view borrows it.
/// @param outAtlas Written only on success.
/// @param outMessage Written only on failure: the file or actor, what is wrong and the repair.
[[nodiscard]] bool TryReadLevelSprites(const Level& level,
                                       foundation::BorrowedView<const uint8> bytes,
                                       content::sprite_atlas::SpriteAtlasView& outAtlas,
                                       LevelSpriteMessage& outMessage) noexcept;
/// @brief Explain that a World's atlas file could not be read, and how to repair it.
void DescribeUnreadableSpriteAtlas(const SpriteAtlasPath& path, LevelSpriteMessage& outMessage) noexcept;
/// Whether an atlas has every frame the extraction's actors pin. A room entered through an exit keeps the atlas its run
/// started with, so its poses can miss there although the room is valid by itself.
[[nodiscard]] bool AreSpritePosesInAtlas(const RenderFrame& frame,
                                         const content::sprite_atlas::SpriteAtlasView& atlas) noexcept;

/// Chooses each actor's frame from the presentation clock.
///
/// A moving actor plays its clip; a standing one shows the clip's first frame, and an authored pose stays pinned. An
/// actor faces the direction of its last horizontal step. Clocks are keyed by full entity identity, so a reused slot
/// starts again. One owner thread; no allocation.
class SpriteAnimator final
{
public:
    /// @brief Advance the clocks for one presented extraction, in the presentation phase of the frame.
    /// @param frame Extraction about to be drawn; actors it no longer has are forgotten.
    /// @param elapsed Presentation time accepted for this frame: zero while paused and for the first frame.
    void Advance(const RenderFrame& frame, foundation::time::Duration elapsed) noexcept;
    /// @brief Place one sprite per actor of the extraction.
    /// @param frame Extraction passed to the latest Advance. An actor without a clock shows its first frame.
    /// @param atlas Atlas accepted by TryReadLevelSprites. A pose it does not have falls back to the clip.
    /// @param outSprites Overwritten from the start.
    /// @return Number of sprites written; zero for an invalid atlas.
    [[nodiscard]] usize WriteSprites(const RenderFrame& frame,
                                     const content::sprite_atlas::SpriteAtlasView& atlas,
                                     ActorSprites& outSprites) const noexcept;
    /// Forget every actor, for a replaced room.
    void Reset() noexcept;

private:
    struct Clock final
    {
        EntityId Entity{};
        uint64 ElapsedNanoseconds = 0;
        bool IsMirrored = false;
    };
    [[nodiscard]] Clock findClock(EntityId entity) const noexcept;

    foundation::StaticArray<Clock, MAX_ACTOR_SPRITES> mClocks{};
    usize mCount = 0;
};
} // namespace ludus::world_demo
