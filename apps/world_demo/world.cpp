#include "internal/world.h"
#include "internal/agent_scenario.h"
#include "internal/random_domains.h"
#include "internal/room_catalog.h"
#include "internal/room_scatter.h"

#include <ludus/animation/status.hpp>
#include <ludus/content/procedural/environment/scatter.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/owned_object.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/runtime/resources/manager.h>

#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace ludus::world_demo
{
namespace
{
namespace procedural = content::procedural;
using foundation::BorrowedView;
using foundation::math::RandomAddress;
using foundation::math::RandomKey;
// The room's authored limits must stay within the kernel's and the render frame's.
static_assert(MAX_ROOM_SCATTER_CANDIDATES_PER_CELL == procedural::MAX_SCATTER_CANDIDATES_PER_CELL);
static_assert(MAX_ROOM_SCATTER_LAYERS <= procedural::MAX_SCATTER_LAYERS);
static_assert(MAX_ROOM_SCATTER_VARIANTS <= procedural::MAX_SCATTER_VARIANTS);
static_assert(sizeof(Level::Entities) / sizeof(Recipe) + MAX_WORLD_COLLISION <= procedural::MAX_SCATTER_KEEP_OUTS);
static_assert(sizeof(Level::Collision) / sizeof(Box) == MAX_WORLD_COLLISION);
/// Event of every presentation sample; cosmetic draws never advance an event.
constexpr uint32 COSMETIC_EVENT = 0;
/// Largest velocity component a movement completion may report, in world units per second.
constexpr float32 MAX_COMPLETION_VELOCITY = 32.0F;
/// Cosmetic-domain dimension of the brightness tint applied to a drawn placement.
constexpr uint16 COSMETIC_TINT_DIMENSION = 0;
/// Darkest cosmetic tint; the tint lies in [COSMETIC_TINT_FLOOR, 1].
constexpr float32 COSMETIC_TINT_FLOOR = 0.8F;
/// Rotation units per turn of a generated placement (1/65536 turns).
constexpr float64 ROTATION_UNITS_PER_TURN = 65536.0;
/// FNV-1a parameters shared with the replay hash and the scatter golden digest.
constexpr uint64 FNV_OFFSET_BASIS = 14695981039346656037ULL;
constexpr uint64 FNV_PRIME = 1099511628211ULL;
constexpr usize BITS_PER_BYTE = 8;
constexpr uint64 BYTE_MASK = 0xffu;
/// Fixed simulation step shared by water and gameplay animation, in seconds.
constexpr float64 TICK_SECONDS = 1.0 / static_cast<float64>(TICKS_PER_SECOND);
bool Finite(Vec2 value) noexcept
{
    return std::isfinite(value.X) && std::isfinite(value.Y);
}
/// Fold the low ByteCount little-endian bytes of `value` into an FNV-1a hash.
template <usize ByteCount>
void MixBytes(uint64& inoutHash, uint64 value) noexcept
{
    for (usize byte = 0; byte < ByteCount; ++byte)
    {
        inoutHash ^= (value >> (byte * BITS_PER_BYTE)) & BYTE_MASK;
        inoutHash *= FNV_PRIME;
    }
}
RegrowVariantId GetRegrowVariantId(const ScatterVariantRecipe& variant) noexcept
{
    RegrowVariantId id{};
    if (variant.Object.Value.IsNil() == false)
    {
        static_assert(sizeof(RegrowVariantId) > sizeof(variant.Object.Value.Bytes));
        usize index = 1;
        for (const uint8 byte : variant.Object.Value.Bytes)
        {
            id[index++] = byte;
        }
    }
    else
    {
        usize index = 0;
        for (const char character : variant.Id.View())
        {
            id[index++] = static_cast<uint8>(character);
        }
    }
    return id;
}

float32 Distance(Vec2 first, Vec2 second) noexcept
{
    return std::hypot(first.X - second.X, first.Y - second.Y);
}
bool Overlap(Vec2 first, Vec2 a, Vec2 second, Vec2 b) noexcept
{
    return std::abs(first.X - second.X) < a.X + b.X && std::abs(first.Y - second.Y) < a.Y + b.Y;
}
Status RunWorldTick(void* contextOrNull, TickInput input) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    return static_cast<GameWorld*>(contextOrNull)->RunTick(input);
}
} // namespace

TickCallback MakeWorldTickCallback(GameWorld& inoutWorld) noexcept
{
    return { .Run = RunWorldTick, .ContextOrNull = &inoutWorld };
}
Status GameWorld::Prepare(const Level& level,
                          uint32 capacity,
                          WorldSeed worldSeed,
                          foundation::BorrowedView<const Tombstone> tombstones) noexcept
{
    if (ValidateLevel(level) != LevelError::None || capacity < level.EntityCount || capacity > MAX_WORLD_ENTITIES)
    {
        return Status::InvalidConfiguration;
    }
    auto status = mRegistry.TryInitialize(capacity);
    if (status != Status::Success)
    {
        return status;
    }
    status = mTransforms.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mMotion.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mColliders.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mVisuals.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mHealth.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mPlayers.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mEnemies.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mExits.TryInitialize(mRegistry);
    if (status != Status::Success)
    {
        return status;
    }
    status = mWater.Prepare(level);
    if (status != Status::Success)
    {
        return status;
    }
    const animation::AnimationStatus poseStatus = mPlayerRig.Prepare(mPlayerPose);
    if (poseStatus != animation::AnimationStatus::Success)
    {
        return poseStatus == animation::AnimationStatus::OutOfMemory ? Status::AllocationFailure
                                                                     : Status::InvalidConfiguration;
    }
    mPlayerWater = {};
    mLevel = level;
    foundation::Sort(mLevel.Entities, mLevel.EntityCount, [](const Recipe& first, const Recipe& second) {
        return first.Id.View() < second.Id.View();
    });
    return prepareScatter(worldSeed, tombstones);
}
Status GameWorld::prepareScatter(WorldSeed worldSeed, foundation::BorrowedView<const Tombstone> tombstones) noexcept
{
    // Headless room scatter (docs/architecture/procedural-content-generation.md#p0-room-scoped-scatter): the
    // recipe borrows this frame's arrays, the kernel writes every layer into one scratch allocation, and only
    // the accepted placements are kept. Nothing here runs again on the tick or extraction path.
    mWorldSeed = worldSeed;
    mPlacements.Clear();
    mPlacementStates.Clear();
    mPlacementDigest = 0;
    mRegrowExhaustions = 0;
    mRegrowContentIdentity = 0;
    mHasHarvestableLayer = false;
    mHarvestableLayer = 0;
    mRoom = 0;
    if (mLevel.HasScatter == false)
    {
        const uint16 room =
            FindRoom(ROOM_CATALOG, sizeof(ROOM_CATALOG) / sizeof(RoomCatalogEntry), mLevel.Document, mLevel.Id.View());
        for (const Tombstone& tombstone : tombstones)
        {
            if (tombstone.RegrowContentIdentity != 0 && procedural::UnpackScatterScope(tombstone.Scope).Room == room)
            {
                return Status::InvalidConfiguration;
            }
        }
        return Status::Success;
    }
    const RoomScatter& scatter = mLevel.Scatter;
    procedural::ScatterKeys keys;
    RandomKey cosmeticKey;
    RandomKey regrowKey;
    if (procedural::TryMakeScatterKeys(worldSeed.Value, WORLD_SCATTER_DOMAINS, keys) !=
            procedural::ScatterStatus::Success ||
        foundation::math::TryMakeRandomKey(worldSeed.Value, RANDOM_DOMAIN_SCATTER_COSMETIC, cosmeticKey) !=
            foundation::math::MathStatus::Success ||
        foundation::math::TryMakeRandomKey(worldSeed.Value, RANDOM_DOMAIN_SCATTER_REGROW, regrowKey) !=
            foundation::math::MathStatus::Success)
    {
        return Status::InvalidConfiguration;
    }
    // The Editor's staged generation session builds the same recipe (internal/room_scatter.h).
    RoomScatterRecipe roomRecipe;
    if (TryBuildRoomScatterRecipe(mLevel, roomRecipe) != Status::Success)
    {
        return Status::InvalidConfiguration;
    }
    const procedural::ScatterRecipe& recipe = roomRecipe.Recipe;
    const uint16 room = recipe.Room;
    // A World that saves an accepted manifest is placed exactly as accepted; the kernel never runs for it
    // (docs/architecture/procedural-content-generation.md#p1-staged-scatter-generation).
    const bool isAccepted = mLevel.HasScatterGeneration == true && mLevel.ScatterGeneration.HasAccepted == true;
    foundation::Array<procedural::ScatterPlacement> scratch;
    foundation::StaticArray<uint8, MAX_ROOM_PLACEMENTS> acceptedLayers{};
    usize candidateOffsets[MAX_ROOM_SCATTER_LAYERS + 1] = {};
    usize accepted[MAX_ROOM_SCATTER_LAYERS] = {};
    usize total = 0;
    if (isAccepted == true)
    {
        const RoomScatterGeneration& record = mLevel.ScatterGeneration;
        if (ValidateRoomAcceptedScatter(mLevel,
                                        roomRecipe,
                                        BorrowedView<uint8>(acceptedLayers.GetData(), acceptedLayers.GetSize())) !=
            Status::Success)
        {
            return Status::InvalidConfiguration;
        }
        if (scratch.TryResize(record.PlacementCount) == false)
        {
            return Status::AllocationFailure;
        }
        for (usize i = 0; i < record.PlacementCount; ++i)
        {
            scratch[i] = BindRoomScatterPlacement(record.Placements[i], room);
        }
        total = record.PlacementCount;
    }
    else
    {
        procedural::ScatterCellRange cells[MAX_ROOM_SCATTER_LAYERS] = {};
        for (usize index = 0; index < scatter.LayerCount; ++index)
        {
            usize count = 0;
            if (procedural::TryGetScatterCells(recipe, index, cells[index]) != procedural::ScatterStatus::Success ||
                procedural::TryCountScatterCandidates(recipe, index, cells[index], count) !=
                    procedural::ScatterStatus::Success)
            {
                return Status::InvalidConfiguration;
            }
            candidateOffsets[index + 1] = candidateOffsets[index] + count;
            if (candidateOffsets[index + 1] > MAX_ROOM_SCATTER_CANDIDATES)
            {
                return Status::CapacityExceeded;
            }
        }
        if (scratch.TryResize(candidateOffsets[scatter.LayerCount]) == false)
        {
            return Status::AllocationFailure;
        }
        for (usize index = 0; index < scatter.LayerCount; ++index)
        {
            const BorrowedView<procedural::ScatterPlacement> storage(scratch.GetData() + candidateOffsets[index],
                                                                     candidateOffsets[index + 1] -
                                                                         candidateOffsets[index]);
            if (procedural::TryGenerateScatter(recipe, keys, index, cells[index], storage, accepted[index]) !=
                procedural::ScatterStatus::Success)
            {
                return Status::InvalidConfiguration;
            }
            total += accepted[index];
        }
    }
    if (total > MAX_ROOM_PLACEMENTS)
    {
        return Status::CapacityExceeded;
    }
    if (mPlacements.TryEnsureCapacity(total) == false)
    {
        return Status::AllocationFailure;
    }
    uint64 digest = FNV_OFFSET_BASIS;
    // Saved placements are one run in layer order; generated ones are each layer's run in its scratch range.
    const usize runCount = isAccepted == true ? 1 : scatter.LayerCount;
    for (usize run = 0; run < runCount; ++run)
    {
        const usize first = isAccepted == true ? 0 : candidateOffsets[run];
        const usize count = isAccepted == true ? total : accepted[run];
        for (usize i = 0; i < count; ++i)
        {
            const procedural::ScatterPlacement& generated = scratch[first + i];
            const Placement placement
            {
                .Scope = procedural::PackScatterScope(generated.Identity),
                .LatticeX = generated.LatticeX,
                .LatticeY = generated.LatticeY,
                .Rotation = generated.Rotation,
                .Scale = generated.Scale,
                .Layer = isAccepted == true ? acceptedLayers[i] : static_cast<uint8>(run),
                .Variant = static_cast<uint8>(generated.Variant),
            };
            // Capacity was reserved above, so this append cannot allocate.
            if (mPlacements.TryAdd(placement) == false)
            {
                return Status::AllocationFailure;
            }
            MixBytes<sizeof(uint64)>(digest, placement.Scope);
            MixBytes<sizeof(int32)>(digest, static_cast<uint32>(placement.LatticeX));
            MixBytes<sizeof(int32)>(digest, static_cast<uint32>(placement.LatticeY));
            MixBytes<sizeof(uint32)>(digest, generated.Variant);
            MixBytes<sizeof(uint16)>(digest, placement.Rotation);
            MixBytes<sizeof(uint16)>(digest, placement.Scale);
        }
    }
    mPlacementDigest = digest;
    mCosmeticKey = cosmeticKey.Value;
    mRegrowKey = regrowKey;
    mRoom = room;
    // The sole harvestable layer owns its prepared bound and, if authored, its ordered weighted table.
    for (usize index = 0; index < scatter.LayerCount; ++index)
    {
        if (scatter.Layers[index].IsHarvestable == true)
        {
            mHasHarvestableLayer = true;
            mHarvestableLayer = static_cast<uint8>(index);
            const ScatterLayerRecipe& layer = scatter.Layers[index];
            bool hasWeights = false;
            uint64 identity = FNV_OFFSET_BASIS;
            MixBytes<sizeof(WEIGHTED_REGROW_POLICY_VERSION)>(identity, WEIGHTED_REGROW_POLICY_VERSION);
            MixBytes<sizeof(layer.Layer)>(identity, layer.Layer);
            for (usize variant = 0; variant < layer.VariantCount; ++variant)
            {
                const ScatterVariantRecipe& recipeVariant = layer.Variants[variant];
                hasWeights |= recipeVariant.HasRegrowWeight;
                mRegrowWeights[variant] = recipeVariant.RegrowWeight;
                mRegrowVariantIds[variant] = GetRegrowVariantId(recipeVariant);
                for (const uint8 byte : mRegrowVariantIds[variant])
                {
                    MixBytes<sizeof(byte)>(identity, byte);
                }
                MixBytes<sizeof(recipeVariant.RegrowWeight)>(identity, recipeVariant.RegrowWeight);
            }
            uint32 bound = static_cast<uint32>(layer.VariantCount);
            if (hasWeights == true)
            {
                mRegrowContentIdentity = identity == 0 ? 1 : identity;
                if (foundation::math::TryGetWeightTotal({mRegrowWeights.GetData(), layer.VariantCount}, bound) !=
                    foundation::math::MathStatus::Success)
                {
                    return Status::InvalidConfiguration;
                }
            }
            if (foundation::math::TryPrepareBound32(bound, mRegrowVariantBound) !=
                foundation::math::MathStatus::Success)
            {
                return Status::InvalidConfiguration;
            }
            break;
        }
    }
    // Per-placement harvest/regrow state: base variant, ordinal 1, not harvested. Capacity reserved so the
    // appends below cannot allocate; this is the only placement-state allocation.
    if (mPlacementStates.TryEnsureCapacity(mPlacements.GetSize()) == false)
    {
        return Status::AllocationFailure;
    }
    for (const Placement& placement : GetPlacements())
    {
        const PlacementState state{ .Variant = placement.Variant };
        if (mPlacementStates.TryAdd(state) == false)
        {
            return Status::AllocationFailure;
        }
    }
    // Reapply session tombstones by packed scope. A tombstone for another room never matches a placement here,
    // because the room ordinal is part of the scope. Nothing is a random draw.
    for (const Tombstone& tombstone : tombstones)
    {
        if (procedural::UnpackScatterScope(tombstone.Scope).Room != room)
        {
            continue;
        }
        if (tryApplyTombstone(tombstone) == false)
        {
            mPlacements.Clear();
            mPlacementStates.Clear();
            mPlacementDigest = 0;
            return Status::InvalidConfiguration;
        }
    }
    return Status::Success;
}
bool GameWorld::tryApplyTombstone(const Tombstone& tombstone) noexcept
{
    for (usize index = 0; index < mPlacements.GetSize(); ++index)
    {
        const Placement& placement = mPlacements[index];
        if (placement.Scope != tombstone.Scope)
        {
            continue;
        }
        const ScatterLayerRecipe& layer = mLevel.Scatter.Layers[placement.Layer];
        const uint64 identity = layer.IsHarvestable == true ? mRegrowContentIdentity : 0;
        if (tombstone.RegrowContentIdentity != identity || tombstone.RegrowOrdinal == 0 ||
            tombstone.RemainingRegrowTicks > REGROW_DELAY_TICKS ||
            (tombstone.IsHarvested == false && tombstone.RemainingRegrowTicks != 0))
        {
            return false;
        }
        usize variant = tombstone.Variant;
        if (identity != 0)
        {
            variant = 0;
            while (variant < layer.VariantCount && mRegrowVariantIds[variant] != tombstone.WeightedVariant)
            {
                ++variant;
            }
        }
        if (variant >= layer.VariantCount)
        {
            return false;
        }
        mPlacementStates[index] =
        {
            .Variant = static_cast<uint8>(variant),
            .RegrowOrdinal = tombstone.RegrowOrdinal,
            .IsHarvested = tombstone.IsHarvested,
            .RegrowAtTick = tombstone.RemainingRegrowTicks,
        };
        return true;
    }
    return tombstone.RegrowContentIdentity == 0;
}
Status GameWorld::Spawn(const Recipe& recipe, EntityId& output) noexcept
{
    auto status = mRegistry.TryCreate(output);
    if (status != Status::Success)
    {
        return status;
    }
    status =
        mTransforms.TryInsert(mRegistry, output, {recipe.Position, recipe.Position, recipe.Rotation, recipe.Scale});
    if (status != Status::Success)
    {
        return status;
    }
    const Vec2 extent{recipe.HalfExtent.X * recipe.Scale.X, recipe.HalfExtent.Y * recipe.Scale.Y};
    status = mColliders.TryInsert(mRegistry, output, {extent});
    if (status != Status::Success)
    {
        return status;
    }
    Visual visual{ .HalfExtent = extent, .Pose = recipe.Pose };
    if (recipe.Type != Kind::Exit)
    {
        visual.Sprite = recipe.Sprite.View() == "guard" ? ActorSprite::Guard : ActorSprite::Player;
    }
    visual.Color[3] = 1;
    if (recipe.Type == Kind::Player)
    {
        visual.Color[0] = 1;
        visual.Color[1] = 0.65F;
        visual.Color[2] = 0.15F;
    }
    else if (recipe.Type == Kind::Enemy)
    {
        visual.Color[0] = 0.9F;
        visual.Color[1] = 0.15F;
        visual.Color[2] = 0.2F;
    }
    else
    {
        visual.Color[0] = 0.2F;
        visual.Color[1] = 0.9F;
        visual.Color[2] = 0.5F;
    }
    status = mVisuals.TryInsert(mRegistry, output, visual);
    if (status != Status::Success)
    {
        return status;
    }
    if (recipe.Type == Kind::Exit)
    {
        return mExits.TryInsert(mRegistry, output, {recipe.NextLevel});
    }
    status = mMotion.TryInsert(mRegistry, output, { .Speed = recipe.Speed });
    if (status != Status::Success)
    {
        return status;
    }
    status = mHealth.TryInsert(mRegistry, output, {recipe.Health});
    if (status != Status::Success)
    {
        return status;
    }
    if (recipe.Type == Kind::Player)
    {
        mPlayer = output;
        return mPlayers.TryInsert(mRegistry, output, {});
    }
    return mEnemies.TryInsert(mRegistry, output, {mPlayer});
}
Status GameWorld::BuildNext() noexcept
{
    if (mPhase != Phase::Construction || mRegistry.GetWorld() == 0 || IsBuilt())
    {
        return Status::InvalidPhase;
    }
    auto status = Spawn(mLevel.Entities[mBuilt], mAuthored[mBuilt]);
    if (status != Status::Success)
    {
        return status;
    }
    ++mBuilt;
    if (IsBuilt())
    {
        for (usize index = 0; index < mBuilt; ++index)
        {
            if (auto* enemy = mEnemies.Find(mAuthored[index]))
            {
                enemy->Target = FindAuthored(mLevel.Entities[index].Target.View());
            }
        }
        mRegistry.SetStructuralPhase(false);
        mPhase = Phase::Idle;
    }
    return Status::Success;
}
EntityId GameWorld::FindAuthored(std::string_view id) const noexcept
{
    for (usize index = 0; index < mBuilt; ++index)
    {
        if (mLevel.Entities[index].Id.View() == id)
        {
            return mAuthored[index];
        }
    }
    return {};
}
Status GameWorld::QueueDestroy(EntityId entity) noexcept
{
    if (mPhase != Phase::Gameplay && mPhase != Phase::BeginTick && mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    if (mRegistry.IsAlive(entity) == false)
    {
        return Status::InvalidEntity;
    }
    if (mRegistry.IsActive(entity) == false)
    {
        return Status::Success;
    }
    if (mCommandCount == 32)
    {
        return Status::CapacityExceeded;
    }
    mCommands[mCommandCount++] = { .Kind = CommandKind::Destroy, .Entity = entity };
    const Status status = mRegistry.MarkPendingDestroy(entity);
    if (status == Status::Success)
    {
        // Pending destruction immediately removes the entity's activity, including commands its scopes guard.
        (void)mCommandScopes.CancelOwnedBy(entity);
    }
    return status;
}
Status GameWorld::PostDamage(EntityId target, DamageCommand command, CancellationToken scope, uint64& outToken) noexcept
{
    if (IsBuilt() == false || mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    if (target.World != mRegistry.GetWorld() || mRegistry.IsActive(target) == false)
    {
        return Status::InvalidEntity;
    }
    if (command.Amount == 0 || command.Amount > MAX_DAMAGE_AMOUNT)
    {
        return Status::InvalidConfiguration;
    }
    if (scope != CancellationToken{} && mCommandScopes.IsOpen(scope) == false)
    {
        return Status::InvalidConfiguration;
    }
    // Each admitted command reserves its eventual outcome slot until the outcome is consumed.
    if (GetRetiringCommandCount() >= MAX_ADDRESSED_COMMANDS)
    {
        return Status::CapacityExceeded;
    }
    return mDamageMailbox.Admit(target, scope, MessageProducer::Session, mTick, command, outToken);
}
Status GameWorld::OpenCommandScope(EntityId owner, CancellationToken& outToken) noexcept
{
    if (IsBuilt() == false || mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    if (owner != EntityId{} && mRegistry.IsActive(owner) == false)
    {
        return Status::InvalidEntity;
    }
    return mCommandScopes.Open(owner, outToken);
}
bool GameWorld::CancelCommandScope(CancellationToken token) noexcept
{
    return mCommandScopes.Cancel(token);
}
Status GameWorld::CloseCommandScope(CancellationToken token) noexcept
{
    return mCommandScopes.Close(token);
}
Status GameWorld::RetireCommands(foundation::BorrowedView<CommandOutcome> outOutcomes) noexcept
{
    if (outOutcomes.GetSize() < GetRetiringCommandCount())
    {
        return Status::CapacityExceeded;
    }
    usize count = 0;
    for (usize index = 0; index < mCommandOutcomeCount; ++index)
    {
        outOutcomes[count++] = mCommandOutcomes[index];
    }
    // A captured batch survives only a faulted tick, whose staged outcomes were never published.
    for (const DamageMailbox::Message& message : mDamageMailbox.GetCaptured())
    {
        outOutcomes[count++] =
        {
            .Token = message.Token,
            .Target = message.Target,
            .Result = CommandResult::Superseded,
            .Tick = mTick,
        };
    }
    for (const DamageMailbox::Message& message : mDamageMailbox.GetPending())
    {
        outOutcomes[count++] =
        {
            .Token = message.Token,
            .Target = message.Target,
            .Result = CommandResult::Superseded,
            .Tick = mTick,
        };
    }
    mCommandOutcomeCount = 0;
    mStagedCommandOutcomeCount = 0;
    mDamageMailbox.Clear();
    return Status::Success;
}
Status GameWorld::deliverCommands() noexcept
{
    mStagedCommandOutcomeCount = 0;
    for (const DamageMailbox::Message& message : mDamageMailbox.GetCaptured())
    {
        CommandResult result = CommandResult::Applied;
        if (mCommandScopes.IsCancelled(message.Scope) == true)
        {
            result = CommandResult::Cancelled;
        }
        else if (mRegistry.IsActive(message.Target) == false)
        {
            result = CommandResult::StaleTarget;
        }
        else if (mHealth.Find(message.Target) == nullptr)
        {
            result = CommandResult::MissingCapability;
        }
        else
        {
            // Damage queues destruction at zero health; a destroyed target takes no further hits.
            for (uint32 hit = 0; hit < message.Value.Amount && mRegistry.IsActive(message.Target) == true; ++hit)
            {
                const Status status = Damage(message.Target);
                if (status != Status::Success)
                {
                    return status;
                }
            }
        }
        mStagedCommandOutcomes[mStagedCommandOutcomeCount++] =
        {
            .Token = message.Token,
            .Target = message.Target,
            .Result = result,
            .Tick = mTick + 1,
        };
    }
    return Status::Success;
}
void GameWorld::publishCommandOutcomes() noexcept
{
    // Admission reserved a slot per command, so the staged batch always fits beside unconsumed outcomes.
    LUDUS_ASSERT(mCommandOutcomeCount + mStagedCommandOutcomeCount <= MAX_ADDRESSED_COMMANDS);
    for (usize index = 0; index < mStagedCommandOutcomeCount; ++index)
    {
        mCommandOutcomes[mCommandOutcomeCount++] = mStagedCommandOutcomes[index];
    }
    mStagedCommandOutcomeCount = 0;
    mDamageMailbox.ReleaseCaptured();
}
Status GameWorld::QueueSpawn(Recipe recipe, uint64& request) noexcept
{
    if (mPhase != Phase::Gameplay && mPhase != Phase::BeginTick && mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    // This game's runtime recipe is an additional guard targeting the existing
    // player. No cross-reference to another queued spawn is supported.
    if (recipe.Type != Kind::Enemy || mRegistry.IsActive(mPlayer) == false)
    {
        return Status::InvalidConfiguration;
    }
    Level validation = mLevel;
    if (validation.EntityCount == 32)
    {
        return Status::CapacityExceeded;
    }
    validation.Entities[validation.EntityCount++] = recipe;
    if (ValidateLevel(validation) != LevelError::None)
    {
        return Status::InvalidConfiguration;
    }
    if (mCommandCount == 32)
    {
        return Status::CapacityExceeded;
    }
    if (mNextRequest == std::numeric_limits<uint64>::max())
    {
        return Status::IdentityExhausted;
    }
    request = mNextRequest++;
    mCommands[mCommandCount++] = { .Kind = CommandKind::Spawn, .Spawn = recipe, .Request = request };
    return Status::Success;
}
Status GameWorld::BeginRequest(EntityId entity, Completion& ticket) noexcept
{
    if (mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    auto* motion = mMotion.Find(entity);
    if (mRegistry.IsActive(entity) == false || motion == nullptr)
    {
        return Status::InvalidEntity;
    }
    if (mNextRequest == std::numeric_limits<uint64>::max() || motion->Revision == std::numeric_limits<uint64>::max())
    {
        return Status::IdentityExhausted;
    }
    RequestLease* lease = nullptr;
    for (auto& entry : mRequests)
    {
        if (entry.Id == 0)
        {
            lease = &entry;
            break;
        }
    }
    if (lease == nullptr)
    {
        return Status::CapacityExceeded;
    }
    const auto request = mNextRequest++;
    *lease =
    {
        .Id = request,
        .Entity = entity,
        .Revision = motion->Revision + 1,
        .CreationSequence = mRegistry.GetCreationSequence(entity),
    };
    motion->PendingRequest = request;
    ++motion->Revision;
    ticket = { .Entity = entity, .Request = request, .Revision = motion->Revision };
    return Status::Success;
}
Status GameWorld::SubmitCompletion(Completion completion) noexcept
{
    // Main-thread mailbox entry. A worker must hand an owned result to its own
    // synchronized transport; it may never call this or retain pool borrows.
    if (mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    if (completion.Entity.World != mRegistry.GetWorld())
    {
        ++mStaleCompletions;
        return Status::InvalidEntity;
    }
    if (completion.State != CompletionState::Ready && completion.State != CompletionState::Cancelled &&
        completion.State != CompletionState::Failed)
    {
        return Status::InvalidConfiguration;
    }
    if (Finite(completion.Velocity) == false || std::abs(completion.Velocity.X) > MAX_COMPLETION_VELOCITY ||
        std::abs(completion.Velocity.Y) > MAX_COMPLETION_VELOCITY)
    {
        return Status::InvalidConfiguration;
    }
    RequestLease* lease = nullptr;
    for (auto& entry : mRequests)
    {
        if (entry.Id == completion.Request && entry.Id != 0)
        {
            lease = &entry;
            break;
        }
    }
    if (lease == nullptr || lease->Completed)
    {
        return Status::InvalidConfiguration;
    }
    if (lease->Entity != completion.Entity || lease->Revision != completion.Revision)
    {
        ++mStaleCompletions;
        return Status::InvalidEntity;
    }
    if (mCompletionCount == 16)
    {
        return Status::CapacityExceeded;
    }
    lease->Completed = true;
    mCompletions[mCompletionCount++] = completion;
    return Status::Success;
}
void GameWorld::Intent(TickInput input) noexcept
{
    LUDUS_PROFILE_SCOPE(WorldIntent);
    // Reads active identities, targets and positions. Writes velocities and AI
    // phase/deadline only; structural effects are recorded by Gameplay.
    if (auto* motion = mMotion.Find(mPlayer); motion != nullptr && mRegistry.IsActive(mPlayer))
    {
        if (motion->Override == false)
        {
            motion->Velocity = {foundation::math::Clamp(input.Axis.X, -1.0F, 1.0F) * motion->Speed,
                                foundation::math::Clamp(input.Axis.Y, -1.0F, 1.0F) * motion->Speed};
        }
    }
    const auto owners = mEnemies.GetOwners();
    for (usize index = 0; index < owners.GetSize(); ++index)
    {
        const auto entity = owners[index];
        if (mRegistry.IsActive(entity) == false)
        {
            continue;
        }
        auto& enemy = mEnemies.GetValues()[index];
        auto* motion = mMotion.Find(entity);
        if (mRegistry.IsActive(enemy.Target) == false)
        {
            motion->Velocity = {};
            enemy.Phase = ActionPhase::SelectTarget;
            continue;
        }
        if (motion->Override)
        {
            continue;
        }
        const auto* target = mTransforms.Find(enemy.Target);
        const auto* transform = mTransforms.Find(entity);
        const float32 distance = Distance(target->Current, transform->Current);
        if (mTick + 1 < enemy.WakeTick)
        {
            enemy.Phase = ActionPhase::Recover;
            motion->Velocity = {};
        }
        else if (distance < 0.9F)
        {
            enemy.Phase = ActionPhase::Attack;
            motion->Velocity = {};
        }
        else
        {
            enemy.Phase = ActionPhase::Approach;
            motion->Velocity = {(target->Current.X - transform->Current.X) / distance * motion->Speed,
                                (target->Current.Y - transform->Current.Y) / distance * motion->Speed};
        }
    }
}
void GameWorld::MoveAndCollide() noexcept
{
    LUDUS_PROFILE_SCOPE(WorldMotion);
    // Axis-separated swept box motion against static authored boxes; no gravity.
    // Authoritative positions are never interpolated or written by rendering.
    const auto owners = mMotion.GetOwners();
    for (usize index = 0; index < owners.GetSize(); ++index)
    {
        const auto entity = owners[index];
        if (mRegistry.IsActive(entity) == false)
        {
            continue;
        }
        auto* transform = mTransforms.Find(entity);
        const auto half = mColliders.Find(entity)->HalfExtent;
        const auto velocity = mMotion.GetValues()[index].Velocity;
        for (usize axis = 0; axis < 2; ++axis)
        {
            Vec2 proposed = transform->Current;
            const float32 movement = (axis == 0 ? velocity.X : velocity.Y) / static_cast<float32>(TICKS_PER_SECOND);
            float32& position = axis == 0 ? proposed.X : proposed.Y;
            position += movement;
            for (usize boxIndex = 0; boxIndex < mLevel.CollisionCount; ++boxIndex)
            {
                const auto& box = mLevel.Collision[boxIndex];
                const float32 old = axis == 0 ? transform->Current.X : transform->Current.Y;
                const float32 size = axis == 0 ? half.X : half.Y;
                const float32 center = axis == 0 ? box.Center.X : box.Center.Y;
                const float32 extent = axis == 0 ? box.HalfExtent.X : box.HalfExtent.Y;
                const bool otherOverlap = axis == 0 ? std::abs(proposed.Y - box.Center.Y) < half.Y + box.HalfExtent.Y
                                                    : std::abs(proposed.X - box.Center.X) < half.X + box.HalfExtent.X;
                if (otherOverlap && movement > 0 && old + size <= center - extent && position + size > center - extent)
                {
                    position = center - extent - size;
                }
                if (otherOverlap && movement < 0 && old - size >= center + extent && position - size < center + extent)
                {
                    position = center + extent + size;
                }
            }
            position = foundation::math::Clamp(position,
                                               (axis == 0 ? mLevel.Minimum.X + half.X : mLevel.Minimum.Y + half.Y),
                                               (axis == 0 ? mLevel.Maximum.X - half.X : mLevel.Maximum.Y - half.Y));
            transform->Current = proposed;
        }
    }
    mContactCount = 0;
    for (auto entity : mExits.GetOwners())
    {
        if (mRegistry.IsActive(entity) == false)
        {
            continue;
        }
        auto* exit = mExits.Find(entity);
        const bool touching = mRegistry.IsActive(mPlayer) && Overlap(mTransforms.Find(entity)->Current,
                                                                     mColliders.Find(entity)->HalfExtent,
                                                                     mTransforms.Find(mPlayer)->Current,
                                                                     mColliders.Find(mPlayer)->HalfExtent);
        if (touching || exit->Touching)
        {
            auto first = entity;
            auto second = mPlayer;
            if (mRegistry.GetCreationSequence(first) > mRegistry.GetCreationSequence(second))
            {
                std::swap(first, second);
            }
            mContacts[mContactCount++] = {first,
                                          second,
                                          touching ? (exit->Touching ? ContactPhase::Stay : ContactPhase::Enter)
                                                   : ContactPhase::Exit};
        }
        exit->Touching = touching;
    }
    foundation::Sort(mContacts, mContactCount, [&](const ContactEvent& first, const ContactEvent& second) {
        const auto a = mRegistry.GetCreationSequence(first.First);
        const auto b = mRegistry.GetCreationSequence(second.First);
        return a != b ? a < b
                      : mRegistry.GetCreationSequence(first.Second) < mRegistry.GetCreationSequence(second.Second);
    });
}
Status GameWorld::advanceWater(WaterTickProgress& outProgress) noexcept
{
    LUDUS_PROFILE_SCOPE(WorldWater);
    outProgress = {};
    // Tick-owned forcing: each active body drags a wake along its committed displacement over this tick, in Motion
    // pool order. Frame time, interpolation and presentation never force the water.
    const foundation::BorrowedView<const EntityId> owners = mMotion.GetOwners();
    for (usize index = 0; index < owners.GetSize(); ++index)
    {
        const EntityId entity = owners[index];
        if (mRegistry.IsActive(entity) == false)
        {
            continue;
        }
        const Transform* transform = mTransforms.Find(entity);
        const Status status = mWater.AddWake(transform->Previous, transform->Current, outProgress);
        if (status != Status::Success)
        {
            return status;
        }
    }
    return mWater.Advance(TICK_SECONDS, outProgress);
}
void GameWorld::stageEvent(EventKind kind, Vec2 anchorWorld, EntityId target) noexcept
{
    if (mStagedCount == PRESENTATION_CAPACITY)
    {
        ++mDroppedPresentation;
        return;
    }
    mStaged[mStagedCount] =
        {mRegistry.GetWorld(), mTick + 1, static_cast<uint64>(mStagedCount), kind, anchorWorld, target};
    ++mStagedCount;
}
Status GameWorld::Damage(EntityId entity) noexcept
{
    auto* health = mHealth.Find(entity);
    if (mRegistry.IsActive(entity) == false || health == nullptr || health->Current == 0)
    {
        return Status::Success;
    }
    --health->Current;
    const Vec2 position = mTransforms.Find(entity)->Current;
    stageEvent(EventKind::Damage, position, entity);
    if (health->Current == 0)
    {
        const auto status = QueueDestroy(entity);
        if (status != Status::Success)
        {
            return status;
        }
        stageEvent(EventKind::Death, position);
    }
    return Status::Success;
}
Status GameWorld::applyGameplay(TickInput input, const PlayerPose& pose, Name& inoutNextLevel) noexcept
{
    LUDUS_PROFILE_SCOPE(WorldGameplay);
    // Damage order is player intent, then stable enemy creation sequence, then addressed
    // commands, then exit triggers. Pending destruction immediately excludes later interactions.
    if (mRegistry.IsActive(mPlayer))
    {
        auto* player = mPlayers.Find(mPlayer);
        if (input.IsPressed == true && input.IsCancelled == false && mTick + 1 >= player->AttackReady)
        {
            if (mTick > std::numeric_limits<uint64>::max() - 31)
            {
                return Status::IdentityExhausted;
            }
            player->AttackReady = mTick + 31;
            // The attack is radial about the post-collision player position.
            const float32 reach = pose.Reach;
            EntityId enemies[64] = {};
            usize count = 0;
            for (auto entity : mEnemies.GetOwners())
            {
                enemies[count++] = entity;
            }
            foundation::Sort(enemies, count, [&](EntityId first, EntityId second) {
                return mRegistry.GetCreationSequence(first) < mRegistry.GetCreationSequence(second);
            });
            for (usize index = 0; index < count; ++index)
            {
                if (mRegistry.IsActive(enemies[index]) == true &&
                    Distance(mTransforms.Find(mPlayer)->Current, mTransforms.Find(enemies[index])->Current) < reach)
                {
                    const auto status = Damage(enemies[index]);
                    if (status != Status::Success)
                    {
                        return status;
                    }
                }
            }
        }
    }
    EntityId enemies[64] = {};
    usize count = 0;
    for (auto entity : mEnemies.GetOwners())
    {
        enemies[count++] = entity;
    }
    foundation::Sort(enemies, count, [&](EntityId first, EntityId second) {
        return mRegistry.GetCreationSequence(first) < mRegistry.GetCreationSequence(second);
    });
    for (usize index = 0; index < count; ++index)
    {
        if (mRegistry.IsActive(enemies[index]) == false)
        {
            continue;
        }
        auto* enemy = mEnemies.Find(enemies[index]);
        if (enemy->Phase == ActionPhase::Attack && mRegistry.IsActive(enemy->Target))
        {
            if (mTick > std::numeric_limits<uint64>::max() - 31)
            {
                return Status::IdentityExhausted;
            }
            enemy->WakeTick = mTick + 31;
            enemy->Phase = ActionPhase::Recover;
            const auto status = Damage(enemy->Target);
            if (status != Status::Success)
            {
                return status;
            }
        }
    }
    // Addressed commands captured at BeginTick resolve after combat, so a target or scope owner that combat
    // destroyed this tick rejects its command instead of being resurrected.
    const Status commandStatus = deliverCommands();
    if (commandStatus != Status::Success)
    {
        return commandStatus;
    }
    for (const auto& contact : GetContacts())
    {
        if (contact.Kind != ContactPhase::Enter || mRegistry.IsActive(contact.First) == false ||
            mRegistry.IsActive(contact.Second) == false)
        {
            continue;
        }
        const auto entity = mExits.Find(contact.First) != nullptr ? contact.First : contact.Second;
        auto* exit = mExits.Find(entity);
        if (exit != nullptr && exit->Entered == false)
        {
            exit->Entered = true;
            if (inoutNextLevel.View().empty() == true)
            {
                inoutNextLevel = exit->NextLevel;
            }
            stageEvent(EventKind::Exit, mTransforms.Find(entity)->Current);
        }
    }
    // Decide harvests and due regrows from authoritative state; Commit applies them.
    harvestAndSchedule();
    return Status::Success;
}
void GameWorld::harvestAndSchedule() noexcept
{
    // Decide harvests and due regrows from authoritative state only; the mutation happens in Commit.
    // Reads the player's committed position and each placement's lattice position and drawn extent. It never
    // reads interpolation, a camera or a cosmetic sample, so rendering cannot harvest a placement.
    mPendingHarvestCount = 0;
    mPendingRegrowCount = 0;
    if (mHasHarvestableLayer == false || mPlacements.GetSize() == 0)
    {
        return;
    }
    const bool isPlayerActive = mRegistry.IsActive(mPlayer);
    const Vec2 playerPosition = isPlayerActive == true ? mTransforms.Find(mPlayer)->Current : Vec2{};
    const Vec2 playerHalf = isPlayerActive == true ? mColliders.Find(mPlayer)->HalfExtent : Vec2{};
    const float32 units = static_cast<float32>(mLevel.Scatter.UnitsPerMetre);
    const uint64 committingTick = mTick + 1;
    for (usize index = 0; index < mPlacements.GetSize(); ++index)
    {
        const Placement& placement = mPlacements[index];
        PlacementState& state = mPlacementStates[index];
        if (placement.Layer != mHarvestableLayer)
        {
            continue;
        }
        if (state.IsHarvested == true)
        {
            if (committingTick >= state.RegrowAtTick)
            {
                mPendingRegrows[mPendingRegrowCount++] = index;
            }
            continue;
        }
        if (isPlayerActive == false)
        {
            continue;
        }
        const ScatterVariantRecipe& variant = mLevel.Scatter.Layers[placement.Layer].Variants[state.Variant];
        const float32 scale = static_cast<float32>(placement.Scale) / static_cast<float32>(SCATTER_SCALE_UNIT);
        const Vec2 placementPosition{static_cast<float32>(placement.LatticeX) / units,
                                     static_cast<float32>(placement.LatticeY) / units};
        const Vec2 placementHalf{variant.HalfExtent.X * scale, variant.HalfExtent.Y * scale};
        if (Overlap(playerPosition, playerHalf, placementPosition, placementHalf) == true)
        {
            mPendingHarvests[mPendingHarvestCount++] = index;
        }
    }
}
void GameWorld::commitHarvestAndRegrow() noexcept
{
    // Apply the harvests and regrows decided in Gameplay, in ascending placement index. This is the only place
    // a regrow ordinal advances (docs/architecture/randomness.md#milestone-1-procedural-placement).
    const uint64 committedTick = mTick + 1;
    for (usize i = 0; i < mPendingHarvestCount; ++i)
    {
        PlacementState& state = mPlacementStates[mPendingHarvests[i]];
        state.IsHarvested = true;
        state.RegrowAtTick = committedTick + REGROW_DELAY_TICKS;
    }
    for (usize i = 0; i < mPendingRegrowCount; ++i)
    {
        PlacementState& state = mPlacementStates[mPendingRegrows[i]];
        if (state.IsHarvested == false)
        {
            continue;
        }
        // An ordinal that would pass UINT32_MAX fails the regrow; the placement stays harvested, unchanged.
        if (state.RegrowOrdinal == std::numeric_limits<uint32>::max())
        {
            ++mRegrowExhaustions;
            continue;
        }
        const uint64 scope = mPlacements[mPendingRegrows[i]].Scope;
        const uint16 dimension =
            mRegrowContentIdentity == 0 ? REGROW_VARIANT_DIMENSION : WEIGHTED_REGROW_VARIANT_DIMENSION;
        uint32 ticket = 0;
        if (foundation::math::TrySampleBounded(mRegrowKey,
                                               RandomAddress{scope, state.RegrowOrdinal, dimension},
                                               mRegrowVariantBound,
                                               ticket) != foundation::math::MathStatus::Success)
        {
            // Sampler exhaustion (65536 rejections) leaves the placement harvested and every output unchanged.
            continue;
        }
        usize variant = ticket;
        if (mRegrowContentIdentity != 0 &&
            foundation::math::TrySelectWeightedIndex(
                {mRegrowWeights.GetData(), mLevel.Scatter.Layers[mHarvestableLayer].VariantCount},
                ticket,
                variant) != foundation::math::MathStatus::Success)
        {
            continue;
        }
        state.Variant = static_cast<uint8>(variant);
        state.IsHarvested = false;
        state.RegrowAtTick = 0;
        ++state.RegrowOrdinal;
    }
}
Status GameWorld::Commit() noexcept
{
    LUDUS_PROFILE_SCOPE(WorldCommit);
    usize creates = 0;
    usize releases = 0;
    for (usize index = 0; index < mCommandCount; ++index)
    {
        if (mCommands[index].Kind == CommandKind::Spawn)
        {
            ++creates;
        }
        else
        {
            ++releases;
        }
    }
    auto status = mRegistry.CheckStructuralBudget(creates, releases);
    if (status != Status::Success)
    {
        return status;
    }
    mRegistry.SetStructuralPhase(true);
    for (usize index = 0; index < mCommandCount; ++index)
    {
        const auto& command = mCommands[index];
        if (command.Kind == CommandKind::Spawn)
        {
            EntityId entity;
            status = Spawn(command.Spawn, entity);
            if (status != Status::Success)
            {
                mRegistry.SetStructuralPhase(false);
                return status;
            }
            mOutcomes[mOutcomeCount++] = {command.Request, entity};
            stageEvent(EventKind::Spawn, command.Spawn.Position);
        }
        else
        {
            const auto entity = command.Entity;
            if (entity == mPlayer)
            {
                for (auto& exit : mExits.GetValues())
                {
                    exit.Touching = false;
                }
            }
            const auto remove = [&]<typename T>(gameplay::world::ComponentPool<T>& pool) {
                if (pool.Find(entity) != nullptr)
                {
                    return pool.TryRemove(mRegistry, entity);
                }
                return Status::Success;
            };
            status = remove(mTransforms);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mMotion);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mColliders);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mVisuals);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mHealth);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mPlayers);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mEnemies);
            if (status != Status::Success)
            {
                return status;
            }
            status = remove(mExits);
            if (status != Status::Success)
            {
                return status;
            }
            status = mRegistry.TryRelease(entity);
            if (status != Status::Success)
            {
                return status;
            }
        }
    }
    mRegistry.SetStructuralPhase(false);
    mCommandCount = 0;
    // Harvest tombstones and regrow ordinals are world mutations applied in the Commit phase, after the
    // structural commands and only when the tick commits.
    commitHarvestAndRegrow();
    return Status::Success;
}
Status GameWorld::RunTick(TickInput input, AgentScenario* scenarioOrNull) noexcept
{
    LUDUS_PROFILE_SCOPE(WorldTick);
    if (IsBuilt() == false || mPhase != Phase::Idle)
    {
        return Status::InvalidPhase;
    }
    if (Finite({input.Axis.X, input.Axis.Y}) == false)
    {
        mPhase = Phase::Faulted;
        return Status::InvalidConfiguration;
    }
    if (mTick == std::numeric_limits<uint64>::max())
    {
        mPhase = Phase::Faulted;
        return Status::IdentityExhausted;
    }
    if (scenarioOrNull != nullptr)
    {
        const Status agentStatus = scenarioOrNull->RunTick(*this);
        if (agentStatus != Status::Success)
        {
            mPhase = Phase::Faulted;
            return agentStatus;
        }
    }
    auto& trace = mTrace[mTraceNext];
    trace = { .Tick = mTick + 1, .Input = input, .Completions = mCompletionCount };
    mTraceNext = (mTraceNext + 1) % 64;
    mTraceCount = foundation::math::Min(mTraceCount + 1, static_cast<usize>(64));
    mPhase = Phase::BeginTick;
    mStagedCount = 0;
    mOutcomeCount = 0;
    for (auto& motion : mMotion.GetValues())
    {
        motion.Override = false;
    }
    // Capture the addressed commands admitted before this tick; later admissions wait for the next tick.
    mStagedCommandOutcomeCount = 0;
    if (mDamageMailbox.Capture() != Status::Success)
    {
        mPhase = Phase::Faulted;
        trace.LastPhase = Phase::BeginTick;
        trace.Result = Status::InvalidPhase;
        return Status::InvalidPhase;
    }
    const auto completionCount = mCompletionCount;
    mCompletionCount = 0;
    foundation::Sort(mCompletions, completionCount, [](const Completion& first, const Completion& second) {
        return first.Request < second.Request;
    });
    for (usize index = 0; index < completionCount; ++index)
    {
        const auto& result = mCompletions[index];
        for (auto& lease : mRequests)
        {
            if (lease.Id == result.Request)
            {
                lease = {};
                break;
            }
        }
        auto* motion = mMotion.Find(result.Entity);
        if (mRegistry.IsActive(result.Entity) == false || motion == nullptr || result.Request == 0 ||
            motion->PendingRequest != result.Request || motion->Revision != result.Revision)
        {
            ++mStaleCompletions;
            continue;
        }
        motion->PendingRequest = 0;
        if (result.State == CompletionState::Ready)
        {
            motion->Velocity = result.Velocity;
            motion->Override = true;
        }
    }
    for (auto& transform : mTransforms.GetValues())
    {
        transform.Previous = transform.Current;
    }
    mPhase = Phase::Intent;
    Intent(input);
    mPhase = Phase::Motion;
    MoveAndCollide();
    // A water advance the per-tick work bound left incomplete faults the tick here: the field keeps its completed
    // substeps for diagnosis and is never advanced again, so Gameplay never reads a partially advanced tick.
    Status status = advanceWater(trace.Water);
    // Required session outcomes are owned tick-local values until commit succeeds.
    Name nextLevel = mNextLevel;
    PlayerPose pose = mPlayerPose;
    if (status == Status::Success && mRegistry.IsActive(mPlayer) == true)
    {
        mPhase = Phase::PlayerPose;
        pose.Tick = trace.Tick;
        trace.PoseResult = mPlayerRig.Advance(TICK_SECONDS, pose);
        if (trace.PoseResult != animation::AnimationStatus::Success)
        {
            status = Status::InvalidConfiguration;
        }
    }
    WaterSample playerWater;
    if (status == Status::Success)
    {
        mPhase = Phase::Gameplay;
        // Gameplay reads the water this tick's Motion advanced; the sample publishes only with the committed tick.
        if (mRegistry.IsActive(mPlayer) == true)
        {
            playerWater = mWater.Sample(mTransforms.Find(mPlayer)->Current);
        }
        status = applyGameplay(input, pose, nextLevel);
    }
    trace.Commands = mCommandCount;
    if (status == Status::Success)
    {
        mPhase = Phase::Commit;
        status = Commit();
    }
    trace.LastPhase = mPhase;
    trace.Result = status;
    trace.Contacts = mContactCount;
    trace.Presentation = mStagedCount;
    if (status != Status::Success)
    {
        mStagedCount = 0;
        mRegistry.SetStructuralPhase(false);
        mPhase = Phase::Faulted;
        return status;
    }
    mNextLevel = nextLevel;
    if (trace.PoseResult == animation::AnimationStatus::Success)
    {
        mPlayerRig.Publish(pose);
    }
    mPlayerPose = pose;
    mPlayerWater = playerWater;
    publishCommandOutcomes();
    // Optional cosmetics may be dropped, required level outcome lives in state.
    for (usize index = 0; index < mStagedCount; ++index)
    {
        if (mOutboxCount == PRESENTATION_CAPACITY)
        {
            ++mDroppedPresentation;
        }
        else
        {
            mOutbox[mOutboxCount++] = mStaged[index];
        }
    }
    ++mTick;
    mPhase = Phase::Idle;
    return Status::Success;
}
namespace
{
namespace camera = gameplay::camera;

camera::CameraRigDefinition MakeCameraRig(const Level& level, bool shouldFollowPlayer) noexcept
{
    return
    {
        .Recipe = shouldFollowPlayer == true ? camera::CameraRecipe::OrthographicFollow : camera::CameraRecipe::Fixed,
        .Pose = { .Position = {static_cast<float64>(level.Camera.X), static_cast<float64>(level.Camera.Y), 1.0} },
        .Lens =
        {
            .VerticalSpan = level.VerticalExtent,
            .MinimumVisibleWidth = level.Maximum.X - level.Minimum.X,
        },
        .Damping = { .PivotSmoothTimeSeconds = FOLLOW_SMOOTH_TIME_SECONDS },
    };
}
} // namespace

bool GameWorld::Extract(float32 alpha,
                        RenderFrame& outFrame,
                        bool shouldFollowPlayer,
                        uint64 presentationSequence) const noexcept
{
    LUDUS_PROFILE_SCOPE(WorldExtract);
    RenderFrame candidate{ .Tick = mTick };
    camera::CameraTargetSample player;
    camera::CameraTargetSample* targetOrNull = shouldFollowPlayer == true ? &player : nullptr;
    if (extractDraws(alpha, candidate, targetOrNull) == false)
    {
        return false;
    }
    const camera::CameraUpdateContext context
    {
        .PreviousTick = mTick == 0 ? 0 : mTick - 1,
        .CurrentTick = mTick,
        .RenderAlpha = alpha,
        .PresentationSequence = presentationSequence,
        .DiscontinuityRevision = mRegistry.GetWorld(),
    };
    if (camera::TryEvaluateCamera(MakeCameraRig(mLevel, shouldFollowPlayer),
                                  context,
                                  targetOrNull,
                                  candidate.Camera,
                                  &candidate.CameraTrace) != camera::CameraStatus::Success)
    {
        return false;
    }
    outFrame = candidate;
    return true;
}

bool GameWorld::ExtractPresentation(const TickDriver& driver,
                                    uint64 presentationSequence,
                                    bool shouldFollowPlayer,
                                    camera::CameraDirector& inoutDirector,
                                    RenderFrame& outFrame,
                                    const RoomShotSample* shotOrNull) const noexcept
{
    LUDUS_PROFILE_SCOPE(WorldExtract);
    const float32 alpha = driver.GetAlpha();
    RenderFrame candidate{ .Tick = mTick };
    camera::CameraTargetSample player;
    const Vec2* positionOrNull = shotOrNull == nullptr ? nullptr : &shotOrNull->PlayerPositionWorld;
    if ((shotOrNull != nullptr && shouldFollowPlayer == true) ||
        extractDraws(alpha, candidate, shouldFollowPlayer == true ? &player : nullptr, positionOrNull) == false)
    {
        return false;
    }
    // Repeating an identical request keeps its selection and spring history.
    const camera::CameraRigRequest request
    {
        .Definition = shotOrNull == nullptr ? MakeCameraRig(mLevel, shouldFollowPlayer) : shotOrNull->Camera,
        .BindingId = shouldFollowPlayer == true ? player.BindingId : 0,
    };
    if (inoutDirector.SetBaseRig(request) != camera::CameraStatus::Success)
    {
        return false;
    }
    const foundation::time::FrameSample& sample = driver.GetFrameSample();
    const camera::CameraSample& previous = inoutDirector.GetPublished();
    // Resume has no elapsed time. Pause entry and single-step inspect the exact completed pose once.
    const bool shouldInspectTick =
        driver.GetMode() == TickMode::Paused && (previous.RenderAlpha != alpha || previous.CurrentTick != mTick);
    if (sample.IsBaseline == true || shouldInspectTick == true)
    {
        inoutDirector.RequestCut();
    }
    const camera::CameraFrameInput input
    {
        .PreviousTick = mTick == 0 ? 0 : mTick - 1,
        .CurrentTick = mTick,
        .RenderAlpha = alpha,
        .PresentationSequence = presentationSequence,
        .WorldRevision = mRegistry.GetWorld(),
        .DeltaSeconds = foundation::time::ToSeconds(sample.Elapsed),
        .Targets = {&player, shouldFollowPlayer == true ? 1U : 0U},
    };
    camera::CameraDirectorTrace trace;
    if (inoutDirector.TryUpdate(input, candidate.Camera, &trace) != camera::CameraStatus::Success)
    {
        return false;
    }
    candidate.CameraTrace = trace.Incoming;
    candidate.CameraTrace.Published = candidate.Camera;
    outFrame = candidate;
    return true;
}

bool GameWorld::extractDraws(float32 alpha,
                             RenderFrame& inoutFrame,
                             camera::CameraTargetSample* outPlayerOrNull,
                             const Vec2* playerPositionWorldOrNull) const noexcept
{
    if (IsBuilt() == false || mPhase != Phase::Idle || foundation::math::IsFinite(alpha) == false || alpha < 0 ||
        alpha > 1)
    {
        return false;
    }
    bool hasPlayer = false;
    const auto add = [&](Draw draw) {
        if (inoutFrame.Count == MAX_RENDER_DRAWS)
        {
            return false;
        }
        inoutFrame.Draws[inoutFrame.Count++] = draw;
        return true;
    };
    // The floor is a draw under everything else, so every renderer shows the same room, whatever it clears to.
    Draw floor
    {
        .Position = {(mLevel.Minimum.X + mLevel.Maximum.X) * 0.5F, (mLevel.Minimum.Y + mLevel.Maximum.Y) * 0.5F},
        .HalfExtent = {(mLevel.Maximum.X - mLevel.Minimum.X) * 0.5F, (mLevel.Maximum.Y - mLevel.Minimum.Y) * 0.5F},
    };
    for (usize channel = 0; channel < DRAW_COLOR_CHANNELS; ++channel)
    {
        floor.Color[channel] = ROOM_FLOOR_COLOR[channel];
    }
    if (add(floor) == false)
    {
        return false;
    }
    for (usize index = 0; index < mLevel.CollisionCount; ++index)
    {
        if (add(
        {
            .Position = mLevel.Collision[index].Center,
            .HalfExtent = mLevel.Collision[index].HalfExtent,
            .Color = {0.2F, 0.25F, 0.35F, 1},
        }) == false)
        {
            return false;
        }
    }
    // Placements draw behind entities. The cosmetic tint is the only draw-time sample: it reads the
    // presentation-only cosmetic domain at event zero and never enters simulation state or the replay hash.
    const float32 units = static_cast<float32>(mLevel.Scatter.UnitsPerMetre);
    const RandomKey cosmeticKey{mCosmeticKey};
    for (usize placementIndex = 0; placementIndex < mPlacements.GetSize(); ++placementIndex)
    {
        const Placement& placement = mPlacements[placementIndex];
        const PlacementState& state = mPlacementStates[placementIndex];
        // A harvested placement is suppressed until it regrows; a regrown one draws its current variant.
        if (state.IsHarvested == true)
        {
            continue;
        }
        const ScatterVariantRecipe& variant = mLevel.Scatter.Layers[placement.Layer].Variants[state.Variant];
        const float32 scale = static_cast<float32>(placement.Scale) / static_cast<float32>(SCATTER_SCALE_UNIT);
        const float32 tint =
            COSMETIC_TINT_FLOOR +
            (1.0F - COSMETIC_TINT_FLOOR) * foundation::math::SampleFloat01(
                                               cosmeticKey,
                                               RandomAddress{placement.Scope, COSMETIC_EVENT, COSMETIC_TINT_DIMENSION});
        Draw draw
        {
            .Position = {static_cast<float32>(placement.LatticeX) / units,
                         static_cast<float32>(placement.LatticeY) / units},
            .HalfExtent = {variant.HalfExtent.X * scale, variant.HalfExtent.Y * scale},
            .Rotation = static_cast<float32>(static_cast<float64>(placement.Rotation) *
                                             (2.0 * foundation::math::kPi / ROTATION_UNITS_PER_TURN)),
            .Color = {variant.Color[0] * tint, variant.Color[1] * tint, variant.Color[2] * tint, 1},
        };
        if (add(draw) == false)
        {
            return false;
        }
    }
    EntityId entities[MAX_WORLD_ENTITIES] = {};
    usize count = 0;
    for (const EntityId entity : mVisuals.GetOwners())
    {
        if (mRegistry.IsActive(entity) == true)
        {
            entities[count++] = entity;
        }
    }
    foundation::Sort(entities, count, [&](EntityId first, EntityId second) {
        return mRegistry.GetCreationSequence(first) < mRegistry.GetCreationSequence(second);
    });
    for (usize index = 0; index < count; ++index)
    {
        const Transform* transformOrNull = mTransforms.Find(entities[index]);
        if (transformOrNull == nullptr)
        {
            return false;
        }
        const Transform& transform = *transformOrNull;
        const Visual* visual = mVisuals.Find(entities[index]);
        LUDUS_ASSERT(visual != nullptr);
        const bool isPlayer = entities[index] == mPlayer;
        hasPlayer = hasPlayer == true || isPlayer == true;
        const Vec2 position = isPlayer == true && playerPositionWorldOrNull != nullptr
                                  ? *playerPositionWorldOrNull
                                  : Vec2{transform.Previous.X + (transform.Current.X - transform.Previous.X) * alpha,
                                         transform.Previous.Y + (transform.Current.Y - transform.Previous.Y) * alpha};
        if (outPlayerOrNull != nullptr && isPlayer == true)
        {
            // Bind the active entity by full identity and reuse the exact rounded XY submitted for drawing.
            outPlayerOrNull->Position = {static_cast<float64>(position.X), static_cast<float64>(position.Y), 0};
            outPlayerOrNull->BindingId = mRegistry.GetCreationSequence(mPlayer);
        }
        Draw draw
        {
            .Position = position,
            .HalfExtent = visual->HalfExtent,
            .Rotation = transform.Rotation,
            .Sprite = visual->Sprite,
            .Pose = visual->Pose,
            .Entity = entities[index],
            .Step = {transform.Current.X - transform.Previous.X, transform.Current.Y - transform.Previous.Y},
        };
        for (usize channel = 0; channel < DRAW_COLOR_CHANNELS; ++channel)
        {
            draw.Color[channel] = visual->Color[channel];
        }
        if (add(draw) == false)
        {
            return false;
        }
    }
    return hasPlayer == true || (outPlayerOrNull == nullptr && playerPositionWorldOrNull == nullptr);
}
// Thanks to Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash",
// "FNV-1a alternate algorithm" and "Parameters of the FNV-1/FNV-1a hash":
// https://www.isthe.com/chongo/tech/comp/fnv/ . Adopt the XOR/multiply sequence
// and published constants for a non-cryptographic hash; collisions remain possible.
uint64 GameWorld::GetReplayHash() const noexcept
{
    // Hash only a completed boundary; queued work belongs to the next tick.
    if (mPhase != Phase::Idle || mCommandCount != 0 || mCompletionCount != 0 || mDamageMailbox.GetOccupancy() != 0)
    {
        return 0;
    }
    uint64 hash = FNV_OFFSET_BASIS;
    const auto mix = [&](uint64 value) { MixBytes<sizeof(uint64)>(hash, value); };
    const auto number = [&](float32 value) { mix(std::bit_cast<uint32>(value)); };
    const auto wide = [&](float64 value) { mix(std::bit_cast<uint64>(value)); };
    mix(mTick);
    mix(mLevel.Seed);
    mix(mWorldSeed.Value);
    mix(mRoom);
    mix(mNextRequest);
    mix(mRegistry.GetCapacity());
    mix(mRegistry.GetAvailable());
    // Open command scopes decide future command outcomes, so they are part of the canonical boundary.
    mix(mCommandScopes.GetOpenCount());
    RequestLease requests[16] = {};
    usize requestCount = 0;
    for (const auto& request : mRequests)
    {
        if (request.Id != 0)
        {
            requests[requestCount++] = request;
        }
    }
    foundation::Sort(requests, requestCount, [](const RequestLease& first, const RequestLease& second) {
        return first.Id < second.Id;
    });
    mix(requestCount);
    for (usize index = 0; index < requestCount; ++index)
    {
        const auto& request = requests[index];
        mix(request.Id);
        mix(request.Revision);
        mix(request.CreationSequence);
    }
    const auto name = [&](const Name& value) {
        mix(value.View().size());
        for (const char ch : value.View())
        {
            mix(static_cast<uint8>(ch));
        }
    };
    const auto pair = [&](Vec2 value) {
        number(value.X);
        number(value.Y);
    };
    name(mLevel.Id);
    pair(mLevel.Minimum);
    pair(mLevel.Maximum);
    pair(mLevel.Camera);
    number(mLevel.VerticalExtent);
    mix(mLevel.CollisionCount);
    for (usize index = 0; index < mLevel.CollisionCount; ++index)
    {
        const auto& box = mLevel.Collision[index];
        name(box.Id);
        pair(box.Center);
        pair(box.HalfExtent);
    }
    mix(mLevel.EntityCount);
    for (usize index = 0; index < mLevel.EntityCount; ++index)
    {
        const auto& recipe = mLevel.Entities[index];
        name(recipe.Id);
        mix(static_cast<uint64>(recipe.Type));
        pair(recipe.Position);
        number(recipe.Rotation);
        pair(recipe.Scale);
        number(recipe.Speed);
        mix(recipe.Health);
        name(recipe.Sprite);
        name(recipe.Target);
        pair(recipe.HalfExtent);
        name(recipe.NextLevel);
    }
    // Scatter content and the accepted placements are simulation state; cosmetic tints are not.
    mix(mLevel.HasScatter == true ? uint64{1} : uint64{0});
    if (mLevel.HasScatter == true)
    {
        const RoomScatter& scatter = mLevel.Scatter;
        name(scatter.Id);
        mix(scatter.UnitsPerMetre);
        pair(scatter.Minimum);
        pair(scatter.Maximum);
        number(scatter.KeepOutMargin);
        mix(scatter.LayerCount);
        for (usize index = 0; index < scatter.LayerCount; ++index)
        {
            const ScatterLayerRecipe& layer = scatter.Layers[index];
            name(layer.Id);
            mix(layer.Layer);
            mix(layer.CellSize);
            mix(layer.Candidates);
            mix(layer.MinimumScale);
            mix(layer.MaximumScale);
            mix(layer.IsHarvestable == true ? uint64{1} : uint64{0});
            mix(layer.VariantCount);
            for (usize variant = 0; variant < layer.VariantCount; ++variant)
            {
                const ScatterVariantRecipe& recipe = layer.Variants[variant];
                name(recipe.Id);
                mix(recipe.ExclusionRadius);
                pair(recipe.HalfExtent);
                for (const float32 channel : recipe.Color)
                {
                    number(channel);
                }
            }
        }
    }
    if (mRegrowContentIdentity != 0)
    {
        mix(mRegrowContentIdentity);
    }
    mix(mPlacements.GetSize());
    for (usize placementIndex = 0; placementIndex < mPlacements.GetSize(); ++placementIndex)
    {
        const Placement& placement = mPlacements[placementIndex];
        mix(placement.Scope);
        mix(static_cast<uint32>(placement.LatticeX));
        mix(static_cast<uint32>(placement.LatticeY));
        mix(placement.Rotation);
        mix(placement.Scale);
        mix(placement.Layer);
        mix(placement.Variant);
        // Harvest and regrow are simulation state and enter the replay hash; cosmetic tints do not.
        const PlacementState& state = mPlacementStates[placementIndex];
        mix(state.IsHarvested == true ? uint64{1} : uint64{0});
        mix(state.RegrowOrdinal);
        mix(state.Variant);
        mix(state.RegrowAtTick);
    }
    mix(mRegrowExhaustions);
    name(mNextLevel);
    EntityId entities[MAX_WORLD_ENTITIES] = {};
    usize count = 0;
    for (auto entity : mTransforms.GetOwners())
    {
        entities[count++] = entity;
    }
    foundation::Sort(entities, count, [&](EntityId first, EntityId second) {
        return mRegistry.GetCreationSequence(first) < mRegistry.GetCreationSequence(second);
    });
    mix(count);
    for (usize index = 0; index < count; ++index)
    {
        const auto entity = entities[index];
        mix(mRegistry.GetCreationSequence(entity));
        mix(mRegistry.IsActive(entity));
        const auto* transform = mTransforms.Find(entity);
        number(transform->Current.X);
        number(transform->Current.Y);
        number(transform->Rotation);
        number(transform->Scale.X);
        number(transform->Scale.Y);
        if (const auto* motion = mMotion.Find(entity))
        {
            mix(1);
            number(motion->Velocity.X);
            number(motion->Velocity.Y);
            number(motion->Speed);
            mix(motion->Revision);
            mix(motion->PendingRequest);
            mix(motion->Override);
        }
        else
        {
            mix(0);
        }
        if (const auto* collider = mColliders.Find(entity))
        {
            mix(1);
            pair(collider->HalfExtent);
        }
        else
        {
            mix(0);
        }
        if (const auto* health = mHealth.Find(entity))
        {
            mix(health->Current);
        }
        else
        {
            mix(0);
        }
        if (const auto* player = mPlayers.Find(entity))
        {
            mix(1);
            mix(player->AttackReady);
        }
        else
        {
            mix(0);
        }
        if (const auto* enemy = mEnemies.Find(entity))
        {
            mix(1);
            mix(mRegistry.GetCreationSequence(enemy->Target));
            mix(enemy->WakeTick);
            mix(static_cast<uint64>(enemy->Phase));
        }
        else
        {
            mix(0);
        }
        if (const auto* exit = mExits.Find(entity))
        {
            mix(1);
            mix(exit->Entered);
            mix(exit->Touching);
            for (char ch : exit->NextLevel.View())
            {
                mix(static_cast<uint8>(ch));
            }
        }
        else
        {
            mix(0);
        }
    }
    mix(mPlayerPose.Tick);
    wide(mPlayerPose.Playback.GetTimeSeconds());
    mix(static_cast<uint64>(mPlayerPose.Playback.GetCycle()));
    number(mPlayerPose.TipComponent.X);
    number(mPlayerPose.TipComponent.Y);
    number(mPlayerPose.TipComponent.Z);
    // The water is simulation state Gameplay reads, so equal boundaries need equal fields and equal published reads.
    mix(mWater.GetWidth());
    mix(mWater.GetHeight());
    const physics::fluid::Field& water = mWater.GetField();
    for (usize y = 0; y < mWater.GetHeight(); ++y)
    {
        for (usize x = 0; x < mWater.GetWidth(); ++x)
        {
            const physics::fluid::CellState cell = water.GetCell(x, y);
            wide(cell.Height);
            wide(cell.Foam);
            wide(cell.DisplacementX);
            wide(cell.DisplacementY);
        }
    }
    mix(mPlayerWater.IsWet == true ? uint64{1} : uint64{0});
    wide(mPlayerWater.Height);
    wide(mPlayerWater.VelocityX);
    wide(mPlayerWater.VelocityY);
    return hash;
}
LevelResult Session::RequestLoad(std::string_view source) noexcept
{
    if (mTransition == std::numeric_limits<uint64>::max())
    {
        return {LevelError::Capacity, 0};
    }
    ++mTransition;
    discardCandidate(LoadStage::Failed);
    const LevelResult result = ReadLevel(source, mDefinition);
    if (result.Error == LevelError::None)
    {
        mStage = LoadStage::Preparing;
    }
    return result;
}
resources::Snapshot Session::InspectLevelResources() const noexcept
{
    return mResourcesOrNull.Get() == nullptr ? resources::Snapshot{} : mResourcesOrNull->Inspect();
}
resources::Status Session::beginLevelAcquisition() noexcept
{
    if (mResourcesOrNull.Get() == nullptr)
    {
        if (foundation::TryCreateOwned(foundation::GetSystemAllocationDomain(), mResourcesOrNull) !=
                foundation::OwnershipStatus::Ok ||
            mResourcesOrNull->Initialize() == false)
        {
            mResourcesOrNull.Reset();
            return resources::Status::OutOfMemory;
        }
    }
    return mResourcesOrNull->Begin(mDefinition);
}
Status Session::prepareCandidate() noexcept
{
    const Level* definitionOrNull = nullptr;
    const resources::Status result = mResourcesOrNull->Poll(definitionOrNull);
    if (result == resources::Status::Pending)
    {
        return Status::Success;
    }
    if (result != resources::Status::Ok || definitionOrNull == nullptr)
    {
        return Status::InvalidConfiguration;
    }
    const Status status = mCandidate.Prepare(*definitionOrNull,
                                             MAX_WORLD_ENTITIES,
                                             Seed,
                                             foundation::BorrowedView<const Tombstone>(mTombstones, mTombstoneCount));
    if (status == Status::Success)
    {
        mStage = LoadStage::Building;
    }
    return status;
}
Status Session::PollLoad() noexcept
{
    const resources::Status admission =
        mStage == LoadStage::Preparing ? beginLevelAcquisition() : resources::Status::Ok;
    if (mResourcesOrNull.Get() != nullptr)
    {
        mResourcesOrNull->Service(mFlow.GetState() != FlowState::Boot);
    }
    // A cancelled operation can occupy the last slot until its next retirement pass.
    if (admission == resources::Status::QueueFull)
    {
        return Status::Success;
    }
    Status status = Status::Success;
    if (admission != resources::Status::Ok)
    {
        status = admission == resources::Status::OutOfMemory ? Status::AllocationFailure : Status::InvalidConfiguration;
    }
    else if (mStage == LoadStage::Preparing)
    {
        status = prepareCandidate();
    }
    else if (mStage == LoadStage::Building)
    {
        status = mCandidate.BuildNext();
        if (status == Status::Success && mCandidate.IsBuilt() == true)
        {
            mStage = LoadStage::Ready;
        }
    }
    if (status != Status::Success)
    {
        discardCandidate(LoadStage::Failed);
    }
    return status;
}
bool GameWorld::tryCaptureTombstone(usize index, Tombstone& outTombstone) const noexcept
{
    const Placement& placement = mPlacements[index];
    const PlacementState& state = mPlacementStates[index];
    if (state.IsHarvested == false && state.RegrowOrdinal == 1 && state.Variant == placement.Variant)
    {
        return false;
    }
    const uint64 remaining = state.IsHarvested == true && state.RegrowAtTick > mTick ? state.RegrowAtTick - mTick : 0;
    LUDUS_ASSERT(remaining <= REGROW_DELAY_TICKS);
    const uint64 identity = placement.Layer == mHarvestableLayer ? mRegrowContentIdentity : 0;
    outTombstone =
    {
        .Scope = placement.Scope,
        .RegrowOrdinal = state.RegrowOrdinal,
        .Variant = identity == 0 ? state.Variant : uint8{0},
        .IsHarvested = state.IsHarvested,
        .RemainingRegrowTicks = static_cast<uint8>(remaining),
        .RegrowContentIdentity = identity,
        .WeightedVariant = identity == 0 ? RegrowVariantId{} : mRegrowVariantIds[state.Variant],
    };
    return true;
}
void Session::recordTombstones() noexcept
{
    // Snapshot the outgoing active world's mutations by scope.
    for (usize index = 0; index < mActive.GetPlacements().size(); ++index)
    {
        Tombstone tombstone;
        if (mActive.tryCaptureTombstone(index, tombstone) == false)
        {
            continue;
        }
        usize slot = mTombstoneCount;
        for (usize existing = 0; existing < mTombstoneCount; ++existing)
        {
            if (mTombstones[existing].Scope == tombstone.Scope)
            {
                slot = existing;
                break;
            }
        }
        if (slot == mTombstoneCount)
        {
            if (mTombstoneCount == sizeof(mTombstones) / sizeof(mTombstones[0]))
            {
                continue;
            }
            ++mTombstoneCount;
        }
        mTombstones[slot] = tombstone;
    }
}
bool Session::preflightActivation() noexcept
{
    if (mStage != LoadStage::Ready ||
        mRetiredOutcomeCount + mActive.GetRetiringCommandCount() > mRetiredOutcomes.GetSize())
    {
        return false;
    }
    // A same-room replacement may have prepared from an older snapshot while the active room kept ticking.
    // Transfer the latest weighted owner state before publishing or retiring any active commands.
    if (mActive.mRegrowContentIdentity != 0 || mCandidate.mRegrowContentIdentity != 0)
    {
        const Level& definition = mCandidate.mLevel;
        const uint16 targetRoom = FindRoom(ROOM_CATALOG,
                                           sizeof(ROOM_CATALOG) / sizeof(RoomCatalogEntry),
                                           definition.Document,
                                           definition.Id.View());
        if (mActive.GetRoom() == targetRoom)
        {
            for (usize index = 0; index < mActive.GetPlacements().size(); ++index)
            {
                Tombstone tombstone;
                if (mActive.tryCaptureTombstone(index, tombstone) == true &&
                    mCandidate.tryApplyTombstone(tombstone) == false)
                {
                    discardCandidate(LoadStage::Failed);
                    return false;
                }
            }
        }
    }
    return true;
}
bool Session::Activate() noexcept
{
    return preflightActivation() == true && activateCandidate() == true;
}
bool Session::activateCandidate() noexcept
{
    // All world checks, including command capacity, precede the binding switch.
    if (mResourcesOrNull->Commit() == false)
    {
        discardCandidate(LoadStage::Failed);
        return false;
    }
    // The replaced world's commands keep exactly one outcome: unconsumed ones move here, unresolved ones supersede.
    const usize retiring = mActive.GetRetiringCommandCount();
    LUDUS_REQUIRE(mActive.RetireCommands({mRetiredOutcomes.GetData() + mRetiredOutcomeCount,
                                          mRetiredOutcomes.GetSize() - mRetiredOutcomeCount}) == Status::Success);
    mRetiredOutcomeCount += retiring;
    recordTombstones();
    mActive = Move(mCandidate);
    mStage = LoadStage::Empty;
    mHasObservedNextLevel = false;
    Driver.Reset();
    return true;
}
void Session::discardCandidate(LoadStage stage) noexcept
{
    mCandidate = GameWorld{};
    if (mResourcesOrNull.Get() != nullptr)
    {
        mResourcesOrNull->Cancel();
    }
    mStage = stage;
}
void Session::CancelLoad() noexcept
{
    discardCandidate(LoadStage::Cancelled);
}
void Session::Shutdown() noexcept
{
    if (mStage == LoadStage::Preparing || mStage == LoadStage::Building || mStage == LoadStage::Ready)
    {
        CancelLoad();
    }
    mResourcesOrNull.Reset();
}
Status Session::ProcessFlowBoundary() noexcept
{
    const Status status = mFlow.BeginBoundary();
    if (status != Status::Success)
    {
        return status;
    }
    observeFlow();
    FlowTransition transition;
    if (mFlow.SelectTransition(transition) == true)
    {
        if (preflightTransition(transition) == true &&
            (transition.Kind != FlowRequestKind::CandidateReady || activateCandidate() == true))
        {
            executeTransition(transition);
            mFlow.ApplyTransition(transition);
        }
        else
        {
            mFlow.RejectTransition(transition);
        }
    }
    mFlow.EndBoundary();
    return Status::Success;
}
void Session::observeFlow() noexcept
{
    const FlowState state = mFlow.GetState();
    if (state == FlowState::Preparing)
    {
        if (mStage == LoadStage::Ready)
        {
            (void)mFlow.Observe({ .Kind = FlowRequestKind::CandidateReady });
        }
        else if (mStage != LoadStage::Preparing && mStage != LoadStage::Building)
        {
            // Failed, cancelled outside the flow, or consumed by a direct Activate: no candidate remains.
            (void)mFlow.Observe({ .Kind = FlowRequestKind::CandidateFailed });
        }
        return;
    }
    if (IsSessionState(state) == false)
    {
        return;
    }
    if (Driver.GetMode() == TickMode::Faulted || mActive.GetPhase() == Phase::Faulted)
    {
        (void)mFlow.Observe({ .Kind = FlowRequestKind::Fault });
        return;
    }
    // The world records its level outcome; the session chooses the flow action at this completed boundary.
    if (state == FlowState::Playing && mHasObservedNextLevel == false && mActive.GetNextLevel().View().empty() == false)
    {
        mHasObservedNextLevel = true;
        (void)mFlow.Observe(
        {
            .Kind = FlowRequestKind::Load,
            .Level = { .Source = LevelSource::Builtin, .Builtin = mActive.GetNextLevel() },
        });
    }
}
bool Session::preflightLoad(const LevelReference& level) noexcept
{
    const std::string_view source =
        level.Source == LevelSource::Provided ? mProvidedLevel : BuiltinLevel(level.Builtin.View());
    if (source.empty() == true || mTransition == std::numeric_limits<uint64>::max())
    {
        return false;
    }
    // ReadLevel leaves the staged definition unchanged on failure, and nothing live has been touched.
    if (ReadLevel(source, mStagedDefinition).Error != LevelError::None)
    {
        return false;
    }
    return mFlowScopes.Open({}, mPreflightScope) == Status::Success;
}
bool Session::preflightTransition(const FlowTransition& transition) noexcept
{
    if (transition.To == FlowState::Preparing)
    {
        return preflightLoad(transition.Level);
    }
    if (transition.Kind == FlowRequestKind::CandidateReady)
    {
        return preflightActivation();
    }
    return true;
}
void Session::startStagedLoad() noexcept
{
    ++mTransition;
    mCandidate = GameWorld{};
    mDefinition = mStagedDefinition;
    mStage = LoadStage::Preparing;
    mLoadScope = mPreflightScope;
    mPreflightScope = {};
}
void Session::executeTransition(const FlowTransition& transition) noexcept
{
    // Exit leaf to the common ancestor.
    if (transition.From == FlowState::Preparing)
    {
        // Preparing owns its load: any exit other than activation or failure cancels it exactly once.
        const bool isLoadFinished =
            transition.Kind == FlowRequestKind::CandidateReady || transition.Kind == FlowRequestKind::CandidateFailed;
        if (isLoadFinished == false && mFlowScopes.Cancel(mLoadScope) == true)
        {
            CancelLoad();
            ++mCancelledLoads;
        }
        (void)mFlowScopes.Close(mLoadScope);
        mLoadScope = {};
    }
    if (IsSessionState(transition.From) == true && IsSessionState(transition.To) == false)
    {
        // Session superstate exit: hold the retained world and drop its frame debt.
        Driver.SetMode(TickMode::Paused);
    }
    // The transition's own action.
    if (transition.To == FlowState::Shutdown)
    {
        Shutdown();
    }
    if (transition.To == FlowState::Preparing)
    {
        startStagedLoad();
    }
    // Enter ancestor to leaf. The Session superstate has no entry action; leaves apply their policy.
    enterFlowState(transition.To);
}
void Session::enterFlowState(FlowState state) noexcept
{
    switch (world_demo::GetFlowPolicy(state).Simulation)
    {
        case SimulationPolicy::Running:
            Driver.SetMode(TickMode::Playing);
            break;
        case SimulationPolicy::Held:
            Driver.SetMode(TickMode::Paused);
            break;
        case SimulationPolicy::Stopped:
            Driver.SetMode(state == FlowState::Faulted ? TickMode::Faulted : TickMode::Paused);
            break;
    }
}
Status Session::StepFlow() noexcept
{
    if (world_demo::GetFlowPolicy(mFlow.GetState()).CanStep == false)
    {
        return Status::InvalidPhase;
    }
    return Driver.Step(MakeWorldTickCallback(mActive));
}
uint64 Session::computeCheckpointContentIdentity(uint32 version) noexcept
{
    uint64 hash = FNV_OFFSET_BASIS;
    MixBytes<sizeof(uint64)>(hash, version);
    MixBytes<sizeof(uint64)>(hash, procedural::SCATTER_LAYOUT_VERSION);
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_REGROW);
    MixBytes<sizeof(uint64)>(hash, REGROW_VARIANT_DIMENSION);
    if (version == SESSION_WEIGHTED_CHECKPOINT_VERSION)
    {
        MixBytes<sizeof(uint64)>(hash, WEIGHTED_REGROW_POLICY_VERSION);
        MixBytes<sizeof(uint64)>(hash, WEIGHTED_REGROW_VARIANT_DIMENSION);
        MixBytes<sizeof(uint64)>(hash, foundation::math::INTEGER_WEIGHTED_SELECTION_VERSION);
    }
    // These domain IDs and their order are part of the published LWDS v1-v3 identity.
    // New random domains leave this sequence intact. A format migration can version it.
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_PLACEMENT);
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_VARIANT);
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_TRANSFORM);
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_REGROW);
    MixBytes<sizeof(uint64)>(hash, RANDOM_DOMAIN_SCATTER_COSMETIC);
    for (const RoomCatalogEntry& room : ROOM_CATALOG)
    {
        MixBytes<sizeof(uint64)>(hash, room.Room);
    }
    return hash;
}
} // namespace ludus::world_demo
