#include "internal/scatter_generation_session.h"

#include "internal/world.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::editor
{
namespace
{
namespace procedural = content::procedural;
using foundation::BorrowedView;
using foundation::usize;
using procedural::GenerationStatus;
/// Product cache budget of one session. A refused write only costs a later cache miss, never a result.
/// Most cached layer products, far above the products of many edits to every room's layers.
constexpr usize SESSION_CACHE_ENTRIES = 1024;
/// Most cached product bytes: 16 MiB of 24-byte placement records.
constexpr usize SESSION_CACHE_BYTES = usize{1} << 24U; // ludus-style: magic-number 2^24 bytes is the 16 MiB budget
constexpr procedural::GenerationCacheLimits SESSION_CACHE_LIMITS{SESSION_CACHE_ENTRIES, SESSION_CACHE_BYTES};
/// Trace records of one stage: every layer of every room.
constexpr usize SESSION_TRACE_CAPACITY = MAX_SCATTER_SESSION_ROOMS * world_demo::MAX_ROOM_SCATTER_LAYERS;

[[nodiscard]] bool AreEqual(const procedural::ScatterPlacement& a, const procedural::ScatterPlacement& b) noexcept
{
    return a.Identity == b.Identity && a.LatticeX == b.LatticeX && a.LatticeY == b.LatticeY && a.Variant == b.Variant &&
           a.Rotation == b.Rotation && a.Scale == b.Scale;
}

/// A manifest's placements of one room: its layers are contiguous, in scope order.
[[nodiscard]] BorrowedView<const procedural::ScatterPlacement>
GetRoomPlacements(const procedural::ScatterManifest& manifest, foundation::uint16 room) noexcept
{
    usize first = manifest.Placements.GetSize();
    usize end = first;
    for (const procedural::ScatterManifestLayer& layer : manifest.Layers)
    {
        if (layer.Room != room)
        {
            continue;
        }
        first = first < layer.FirstPlacement ? first : layer.FirstPlacement;
        end = layer.FirstPlacement + layer.PlacementCount;
    }
    return first >= end ? BorrowedView<const procedural::ScatterPlacement>{}
                        : BorrowedView<const procedural::ScatterPlacement>(&manifest.Placements[first], end - first);
}

/// Whether a manifest has any layer of a room.
[[nodiscard]] bool HasRoom(const procedural::ScatterManifest& manifest, foundation::uint16 room) noexcept
{
    for (const procedural::ScatterManifestLayer& layer : manifest.Layers)
    {
        if (layer.Room == room)
        {
            return true;
        }
    }
    return false;
}

/// Saved override order: layer ID, then canonical identity order.
struct OverrideOrder final
{
    [[nodiscard]] bool operator()(const procedural::ScatterPlacement& a,
                                  const procedural::ScatterPlacement& b) const noexcept
    {
        if (a.Identity.Layer != b.Identity.Layer)
        {
            return a.Identity.Layer < b.Identity.Layer;
        }
        if (a.Identity.CellY != b.Identity.CellY)
        {
            return a.Identity.CellY < b.Identity.CellY;
        }
        if (a.Identity.CellX != b.Identity.CellX)
        {
            return a.Identity.CellX < b.Identity.CellX;
        }
        return a.Identity.Candidate < b.Identity.Candidate;
    }
};
} // namespace

ScatterGenerationSession::ScatterGenerationSession() noexcept
    : mStore(SESSION_CACHE_LIMITS), mCoordinator(mStore), mTrace(SESSION_TRACE_CAPACITY)
{
}

bool ScatterGenerationSession::TrySetRooms(BorrowedView<const world_demo::Level> levels, usize& outFailedLevel) noexcept
{
    // Validate every level first, so a failure leaves the rooms unchanged.
    usize order[MAX_SCATTER_SESSION_ROOMS] = {};
    foundation::uint16 rooms[MAX_SCATTER_SESSION_ROOMS] = {};
    usize count = 0;
    for (usize index = 0; index < levels.GetSize(); ++index)
    {
        if (levels[index].HasScatter == false)
        {
            continue;
        }
        world_demo::RoomScatterRecipe check;
        if (world_demo::TryBuildRoomScatterRecipe(levels[index], check) != gameplay::world::Status::Success ||
            count == MAX_SCATTER_SESSION_ROOMS)
        {
            outFailedLevel = index;
            return false;
        }
        // Insert in ascending room order; a repeated room is a failure.
        usize position = count;
        for (usize prior = 0; prior < count; ++prior)
        {
            if (rooms[prior] == check.Recipe.Room)
            {
                outFailedLevel = index;
                return false;
            }
            if (rooms[prior] > check.Recipe.Room && position == count)
            {
                position = prior;
            }
        }
        for (usize later = count; later > position; --later)
        {
            rooms[later] = rooms[later - 1];
            order[later] = order[later - 1];
        }
        rooms[position] = check.Recipe.Room;
        order[position] = index;
        ++count;
    }
    // The saved records supply every room's overrides; reserve them before changing anything.
    usize overrideCount = 0;
    for (usize index = 0; index < count; ++index)
    {
        const world_demo::Level& level = levels[order[index]];
        overrideCount += level.HasScatterGeneration == true ? level.ScatterGeneration.OverrideCount : 0;
    }
    foundation::Array<procedural::ScatterPlacement> overrides;
    if (overrides.TryEnsureCapacity(overrideCount) == false)
    {
        outFailedLevel = count == 0 ? 0 : order[0];
        return false;
    }
    for (usize index = 0; index < count; ++index)
    {
        mLevels[index] = levels[order[index]];
        // The level was built above, so this cannot fail.
        [[maybe_unused]] const gameplay::world::Status status =
            world_demo::TryBuildRoomScatterRecipe(mLevels[index], mRooms[index]);
        LUDUS_ASSERT(status == gameplay::world::Status::Success);
        const world_demo::RoomScatterGeneration& record = mLevels[index].ScatterGeneration;
        for (usize i = 0; mLevels[index].HasScatterGeneration == true && i < record.OverrideCount; ++i)
        {
            // Capacity was reserved above, so this append cannot allocate.
            static_cast<void>(
                overrides.TryAdd(world_demo::BindRoomScatterPlacement(record.Overrides[i], mRooms[index].Recipe.Room)));
        }
    }
    mRoomCount = count;
    mOverrides = foundation::Move(overrides);
    syncSaved();
    return true;
}

bool ScatterGenerationSession::tryComputeRoomInput(usize index, procedural::GenerationDigest& outDigest) const noexcept
{
    procedural::ScatterGenerationInput room = mInput;
    room.Scopes = BorrowedView<const procedural::ScatterScope>(&mScopes[index], 1);
    return procedural::TryComputeScatterInputDigest(room, outDigest) == GenerationStatus::Success;
}

void ScatterGenerationSession::recordAcceptedInputs() noexcept
{
    mAcceptedInputCount = 0;
    for (usize index = 0; index < mRoomCount; ++index)
    {
        AcceptedInput& accepted = mAcceptedInputs[mAcceptedInputCount];
        accepted.Room = mRooms[index].Recipe.Room;
        if (tryComputeRoomInput(index, accepted.Input) == true)
        {
            ++mAcceptedInputCount;
        }
    }
}

const procedural::GenerationDigest*
ScatterGenerationSession::findAcceptedInputOrNull(foundation::uint16 room) const noexcept
{
    for (usize index = 0; index < mAcceptedInputCount; ++index)
    {
        if (mAcceptedInputs[index].Room == room)
        {
            return &mAcceptedInputs[index].Input;
        }
    }
    return nullptr;
}

bool ScatterGenerationSession::matchesSaved(usize index, const procedural::ScatterManifest& manifest) const noexcept
{
    const world_demo::RoomScatterGeneration& record = mLevels[index].ScatterGeneration;
    const foundation::uint16 room = mRooms[index].Recipe.Room;
    const BorrowedView<const procedural::ScatterPlacement> placements = GetRoomPlacements(manifest, room);
    procedural::GenerationDigest digest;
    if (placements.GetSize() != record.PlacementCount ||
        procedural::TryComputeScatterScopeDigest(manifest, room, digest) != GenerationStatus::Success ||
        digest != record.Digest)
    {
        return false;
    }
    for (usize i = 0; i < record.PlacementCount; ++i)
    {
        if (AreEqual(placements[i], world_demo::BindRoomScatterPlacement(record.Placements[i], room)) == false)
        {
            return false;
        }
    }
    return true;
}

void ScatterGenerationSession::syncSaved() noexcept
{
    bool isRestoreNeeded = false;
    for (usize index = 0; index < mRoomCount; ++index)
    {
        const world_demo::Level& level = mLevels[index];
        const bool hasSaved = level.HasScatterGeneration == true && level.ScatterGeneration.HasAccepted == true;
        isRestoreNeeded = isRestoreNeeded == true || (hasSaved == true && matchesSaved(index, GetAccepted()) == false);
    }
    const bool hasInput = tryBuildInput() == GenerationStatus::Success;
    if (isRestoreNeeded == true && hasInput == true && HasPendingCandidate() == false)
    {
        // Regenerate the saved rooms from their recipes and overrides; publish only an exact reproduction, so the
        // accepted state is never a placement list the kernel would not produce.
        procedural::GenerationTrace trace(SESSION_TRACE_CAPACITY);
        procedural::ScatterCandidate restored;
        bool isReproduced = mCoordinator.TryStage(mInput, trace, restored) == GenerationStatus::Success;
        for (usize index = 0; index < mRoomCount && isReproduced == true; ++index)
        {
            const world_demo::RoomScatterGeneration& record = mLevels[index].ScatterGeneration;
            procedural::GenerationDigest input;
            if (mLevels[index].HasScatterGeneration == true && record.HasAccepted == true)
            {
                isReproduced = tryComputeRoomInput(index, input) == true && input == record.Input &&
                               matchesSaved(index, restored.Manifest) == true;
            }
        }
        if (isReproduced == true && mCoordinator.TryPublish(mInput, restored) == GenerationStatus::Success)
        {
            recordAcceptedInputs();
        }
    }
    for (usize index = 0; index < mRoomCount; ++index)
    {
        const world_demo::Level& level = mLevels[index];
        SavedScatterState& state = mSavedStates[index];
        if (level.HasScatterGeneration == false || level.ScatterGeneration.HasAccepted == false)
        {
            state = SavedScatterState::None;
            continue;
        }
        foundation::StaticArray<foundation::uint8, world_demo::MAX_ROOM_PLACEMENTS> layers{};
        if (world_demo::ValidateRoomAcceptedScatter(
                level,
                mRooms[index],
                BorrowedView<foundation::uint8>(layers.GetData(), layers.GetSize())) !=
            gameplay::world::Status::Success)
        {
            state = SavedScatterState::Unloadable;
            continue;
        }
        if (matchesSaved(index, GetAccepted()) == false)
        {
            state = SavedScatterState::OutOfDate;
            continue;
        }
        procedural::GenerationDigest input;
        state = hasInput == true && tryComputeRoomInput(index, input) == true && input == level.ScatterGeneration.Input
                    ? SavedScatterState::Current
                    : SavedScatterState::Unpublished;
    }
}

SavedScatterState ScatterGenerationSession::GetSavedState(usize index) const noexcept
{
    LUDUS_ASSERT(index < mRoomCount);
    return mSavedStates[index];
}

bool ScatterGenerationSession::GetRoomRecord(usize index, world_demo::RoomScatterGeneration& outRecord) const noexcept
{
    LUDUS_ASSERT(index < mRoomCount);
    const foundation::uint16 room = mRooms[index].Recipe.Room;
    world_demo::RoomScatterGeneration record;
    for (const procedural::ScatterPlacement& placement : mOverrides)
    {
        if (placement.Identity.Room != room)
        {
            continue;
        }
        if (record.OverrideCount == world_demo::MAX_ROOM_SCATTER_OVERRIDES)
        {
            return false;
        }
        record.Overrides[record.OverrideCount++] = world_demo::BindRoomScatterPlacement(placement, 0);
    }
    foundation::Sort(record.Overrides, record.OverrideCount, OverrideOrder{});
    const procedural::GenerationDigest* inputOrNull = findAcceptedInputOrNull(room);
    if (HasRoom(GetAccepted(), room) == true && inputOrNull != nullptr)
    {
        const BorrowedView<const procedural::ScatterPlacement> placements = GetRoomPlacements(GetAccepted(), room);
        if (placements.GetSize() > world_demo::MAX_ROOM_PLACEMENTS ||
            procedural::TryComputeScatterScopeDigest(GetAccepted(), room, record.Digest) != GenerationStatus::Success)
        {
            return false;
        }
        record.HasAccepted = true;
        record.Input = *inputOrNull;
        record.PlacementCount = placements.GetSize();
        for (usize i = 0; i < placements.GetSize(); ++i)
        {
            record.Placements[i] = world_demo::BindRoomScatterPlacement(placements[i], 0);
        }
    }
    outRecord = record;
    return true;
}

const procedural::ScatterRecipe& ScatterGenerationSession::GetRecipe(usize index) const noexcept
{
    LUDUS_ASSERT(index < mRoomCount);
    return mRooms[index].Recipe;
}

const world_demo::Level& ScatterGenerationSession::GetLevel(usize index) const noexcept
{
    LUDUS_ASSERT(index < mRoomCount);
    return mLevels[index];
}

usize ScatterGenerationSession::findRoomIndex(foundation::uint16 room) const noexcept
{
    for (usize index = 0; index < mRoomCount; ++index)
    {
        if (mRooms[index].Recipe.Room == room)
        {
            return index;
        }
    }
    return mRoomCount;
}

const procedural::ScatterLayer* ScatterGenerationSession::FindLayerOrNull(foundation::uint16 room,
                                                                          foundation::uint8 layer) const noexcept
{
    const usize index = findRoomIndex(room);
    if (index == mRoomCount)
    {
        return nullptr;
    }
    for (const procedural::ScatterLayer& candidate : mRooms[index].Recipe.Layers)
    {
        if (candidate.Id == layer)
        {
            return &candidate;
        }
    }
    return nullptr;
}

bool ScatterGenerationSession::TrySetOverride(const procedural::ScatterPlacement& placement) noexcept
{
    if (findRoomIndex(placement.Identity.Room) == mRoomCount)
    {
        return false;
    }
    usize roomOverrides = 0;
    for (procedural::ScatterPlacement& existing : mOverrides)
    {
        if (existing.Identity == placement.Identity)
        {
            existing = placement;
            return true;
        }
        roomOverrides += existing.Identity.Room == placement.Identity.Room ? 1 : 0;
    }
    if (roomOverrides == world_demo::MAX_ROOM_SCATTER_OVERRIDES)
    {
        return false;
    }
    return mOverrides.TryAdd(placement);
}

bool ScatterGenerationSession::RemoveOverride(procedural::ScatterIdentity identity) noexcept
{
    for (usize index = 0; index < mOverrides.GetSize(); ++index)
    {
        if (mOverrides[index].Identity == identity)
        {
            mOverrides.RemoveAt(index);
            return true;
        }
    }
    return false;
}

const procedural::ScatterPlacement*
ScatterGenerationSession::FindOverrideOrNull(procedural::ScatterIdentity identity) const noexcept
{
    for (const procedural::ScatterPlacement& existing : mOverrides)
    {
        if (existing.Identity == identity)
        {
            return &existing;
        }
    }
    return nullptr;
}

GenerationStatus ScatterGenerationSession::tryBuildInput() noexcept
{
    if (mRoomCount == 0)
    {
        return GenerationStatus::InvalidInput;
    }
    for (usize index = 0; index < mRoomCount; ++index)
    {
        foundation::Array<procedural::ScatterPlacement>& locks = mScopeLocks[index];
        locks.Clear();
        for (const procedural::ScatterPlacement& placement : mOverrides)
        {
            if (placement.Identity.Room == mRooms[index].Recipe.Room && locks.TryAdd(placement) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
        }
        mScopes[index] =
        {
            .Recipe = mRooms[index].Recipe,
            .Locks = BorrowedView<const procedural::ScatterPlacement>(locks.GetData(), locks.GetSize()),
        };
    }
    mInput =
    {
        .WorldSeed = world_demo::WorldSeed{}.Value,
        .Domains = world_demo::WORLD_SCATTER_DOMAINS,
        .Scopes = BorrowedView<const procedural::ScatterScope>(mScopes, mRoomCount),
    };
    return GenerationStatus::Success;
}

GenerationStatus ScatterGenerationSession::Stage() noexcept
{
    mOverrideConflicts.Clear();
    mChanges.Clear();
    mQuality.Clear();
    mTrace.Clear();
    const GenerationStatus input = tryBuildInput();
    if (input != GenerationStatus::Success)
    {
        mCoordinator.Reject(mCandidate);
        return input;
    }
    const GenerationStatus status = mCoordinator.TryStage(mInput, mTrace, mCandidate);
    if (HasPendingCandidate() == true &&
        procedural::TryCompareScatterManifests(GetAccepted(), mCandidate.Manifest, mInput, mChanges) !=
            GenerationStatus::Success)
    {
        // The comparison only explains the candidate; without it the candidate is still pending.
        mChanges.Clear();
    }
    if (HasPendingCandidate() == true && procedural::TryCompareScatterQuality(mCoordinator.GetAcceptedEvidence(),
                                                                              mCandidate.Evidence.AsView(),
                                                                              mChanges.AsView(),
                                                                              mQuality) != GenerationStatus::Success)
    {
        // Like the changes, quality only explains the candidate.
        mQuality.Clear();
    }
    return status;
}

GenerationStatus ScatterGenerationSession::Publish() noexcept
{
    mOverrideConflicts.Clear();
    if (HasPendingCandidate() == false)
    {
        return GenerationStatus::NotReady;
    }
    const GenerationStatus input = tryBuildInput();
    if (input != GenerationStatus::Success)
    {
        return input;
    }
    const GenerationStatus status = mCoordinator.TryPublish(mInput, mCandidate);
    if (status == GenerationStatus::Success)
    {
        mChanges.Clear();
        mQuality.Clear();
        recordAcceptedInputs();
    }
    else if (status == GenerationStatus::StaleCandidate &&
             procedural::TryFindScatterOverrideConflicts(mCandidate, mInput, mOverrideConflicts) !=
                 GenerationStatus::Success)
    {
        mOverrideConflicts.Clear();
    }
    return status;
}

GenerationStatus ScatterGenerationSession::RetryWithAuthoredValues() noexcept
{
    const GenerationStatus status = Stage();
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    return Publish();
}

void ScatterGenerationSession::Reject() noexcept
{
    mCoordinator.Reject(mCandidate);
    mChanges.Clear();
    mQuality.Clear();
    mOverrideConflicts.Clear();
}

bool ScatterGenerationSession::HasPendingCandidate() const noexcept
{
    return mCandidate.Status == GenerationStatus::Success || mCandidate.Status == GenerationStatus::ConstraintFailed;
}
} // namespace ludus::editor
