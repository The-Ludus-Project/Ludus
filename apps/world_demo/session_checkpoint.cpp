#include "checkpoint_layout.h"
#include "internal/random_domains.h"
#include "internal/world.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/random_checkpoint.hpp>

namespace ludus::world_demo
{
namespace
{
using foundation::math::RandomCheckpointStatus;
using foundation::math::RandomEventRecord;
constexpr usize SESSION_ENVELOPE_BYTES = SESSION_CHECKPOINT_ENVELOPE_FIELDS * sizeof(uint32);
/// Sequential little-endian writer over a destination the caller has already sized.
class CheckpointWriter final
{
public:
    explicit CheckpointWriter(std::span<uint8> bytes) noexcept : mBytes(bytes) {}
    template <foundation::core::UnsignedInteger ValueType>
    void Write(ValueType value) noexcept
    {
        const bool isWritten =
            foundation::core::TryWriteLittleEndian(value, ludus::foundation::MakeBorrowedView(mBytes.subspan(mOffset)));
        LUDUS_ASSERT(isWritten == true);
        static_cast<void>(isWritten);
        mOffset += sizeof(ValueType);
    }

private:
    std::span<uint8> mBytes;
    usize mOffset = 0;
};
/// Sequential little-endian reader; a failed read consumes nothing.
class CheckpointReader final
{
public:
    explicit CheckpointReader(std::span<const uint8> bytes) noexcept : mBytes(bytes) {}
    template <foundation::core::UnsignedInteger ValueType>
    [[nodiscard]] bool TryRead(ValueType& outValue) noexcept
    {
        if (foundation::core::TryReadLittleEndian(ludus::foundation::MakeBorrowedView(mBytes.subspan(mOffset)),
                                                  outValue) == false)
        {
            return false;
        }
        mOffset += sizeof(ValueType);
        return true;
    }
    [[nodiscard]] LUDUS_INLINE usize GetRemaining() const noexcept
    {
        return mBytes.size() - mOffset;
    }

private:
    std::span<const uint8> mBytes;
    usize mOffset = 0;
};

// LWDS v2 codes 0..60 are ticks remaining on the room clock. Both sentinels omit a numeric payload.
constexpr uint8 AVAILABLE = 0xff;
constexpr uint8 DEFAULT_HARVEST_DELAY = 0xfe;
constexpr uint8 V2_DEFAULT_WAIT_TICKS = 60;
static_assert(REGROW_DELAY_TICKS == V2_DEFAULT_WAIT_TICKS);
namespace v1 = checkpoint::v1;
namespace v2 = checkpoint::v2;
namespace v3 = checkpoint::v3;
static_assert(v3::VERSION == SESSION_WEIGHTED_CHECKPOINT_VERSION);
static_assert(v3::BYTES == SESSION_WEIGHTED_OVERRIDE_BYTES);
static_assert(v3::WeightedVariant::WIDTH == sizeof(RegrowVariantId));
static_assert(v3::Scope::OFFSET == v2::Scope::OFFSET && v3::Variant::OFFSET == v2::Variant::OFFSET &&
              v3::RegrowClock::OFFSET == v2::RegrowClock::OFFSET);
static_assert(v1::BYTES == SESSION_TOMBSTONE_OVERRIDE_BYTES && v2::BYTES == SESSION_TOMBSTONE_OVERRIDE_BYTES);
static_assert(v1::Scope::OFFSET == v2::Scope::OFFSET && v1::Variant::OFFSET == v2::Variant::OFFSET);

void EncodeOverride(const Tombstone& tombstone, std::span<uint8> record) noexcept
{
    const bool isWritten = foundation::core::TryWriteLittleEndian(
        tombstone.Scope,
        foundation::MakeBorrowedView(record.subspan(v2::Scope::OFFSET, sizeof(v2::Scope::Value))));
    LUDUS_ASSERT(isWritten == true);
    static_cast<void>(isWritten);
    record[v2::Variant::OFFSET] = tombstone.Variant;
    uint8 clock = AVAILABLE;
    if (tombstone.IsHarvested == true)
    {
        clock = tombstone.RemainingRegrowTicks == V2_DEFAULT_WAIT_TICKS ? DEFAULT_HARVEST_DELAY
                                                                        : tombstone.RemainingRegrowTicks;
    }
    record[v2::RegrowClock::OFFSET] = clock;
    if (record.size() == v3::BYTES)
    {
        CheckpointWriter weighted(record.subspan(v3::RegrowContentIdentity::OFFSET));
        weighted.Write(tombstone.RegrowContentIdentity);
        for (const uint8 byte : tombstone.WeightedVariant)
        {
            weighted.Write(byte);
        }
    }
}

// Thanks to Lerner and Habermann, “Beyond Schema Evolution to Database Reorganization”, §§2.3, 3.1:
// resolve the old omitted timer under its historical meaning before constructing the new state. See
// docs/examples/world-demo.md#session-checkpoints.
RandomCheckpointStatus DecodeOverride(uint32 version,
                                      std::span<const uint8> record,
                                      const RandomEventRecord& counter,
                                      Tombstone& outTombstone,
                                      SessionCheckpointDiagnostic& inoutDiagnostic) noexcept
{
    uint64 scope = 0;
    if (foundation::core::TryReadLittleEndian(foundation::MakeBorrowedView(record.subspan(v2::Scope::OFFSET)), scope) ==
            false ||
        counter.Owner.Domain != RANDOM_DOMAIN_SCATTER_REGROW || counter.Owner.Scope != scope)
    {
        inoutDiagnostic.FieldId = v2::Scope::ID;
        return RandomCheckpointStatus::OwnerMismatch;
    }
    if (counter.NextEvent == 0)
    {
        return RandomCheckpointStatus::InvalidRecord;
    }
    bool isHarvested = false;
    uint8 remaining = 0;
    if (version == v1::VERSION)
    {
        const uint8 harvested = record[v1::Harvested::OFFSET];
        if (harvested > 1)
        {
            inoutDiagnostic.FieldId = v1::Harvested::ID;
            return RandomCheckpointStatus::InvalidRecord;
        }
        isHarvested = harvested == 1;
    }
    else
    {
        const uint8 clock = record[v2::RegrowClock::OFFSET];
        isHarvested = clock != AVAILABLE;
        if (isHarvested == true)
        {
            remaining = clock == DEFAULT_HARVEST_DELAY ? V2_DEFAULT_WAIT_TICKS : clock;
            if (remaining > V2_DEFAULT_WAIT_TICKS)
            {
                inoutDiagnostic.FieldId = v2::RegrowClock::ID;
                return RandomCheckpointStatus::InvalidRecord;
            }
        }
    }
    uint64 identity = 0;
    RegrowVariantId variantId{};
    if (version == v3::VERSION)
    {
        CheckpointReader weighted(record.subspan(v3::RegrowContentIdentity::OFFSET));
        if (weighted.TryRead(identity) == false)
        {
            inoutDiagnostic.FieldId = v3::RegrowContentIdentity::ID;
            return RandomCheckpointStatus::InvalidRecord;
        }
        for (uint8& byte : variantId)
        {
            if (weighted.TryRead(byte) == false)
            {
                inoutDiagnostic.FieldId = v3::WeightedVariant::ID;
                return RandomCheckpointStatus::InvalidRecord;
            }
        }
        const bool hasVariant = variantId != RegrowVariantId{};
        if ((identity != 0) != hasVariant || (identity != 0 && record[v3::Variant::OFFSET] != 0))
        {
            inoutDiagnostic.FieldId = v3::WeightedVariant::ID;
            return RandomCheckpointStatus::InvalidRecord;
        }
    }
    outTombstone =
    {
        .Scope = scope,
        .RegrowOrdinal = counter.NextEvent,
        .Variant = record[v2::Variant::OFFSET],
        .IsHarvested = isHarvested,
        .RemainingRegrowTicks = remaining,
        .RegrowContentIdentity = identity,
        .WeightedVariant = variantId,
    };
    return RandomCheckpointStatus::Success;
}
} // namespace
RandomCheckpointStatus Session::TrySaveCheckpoint(std::span<uint8> destination, usize& outWritten) noexcept
{
    recordTombstones();
    foundation::core::StaticArray<RandomEventRecord, MAX_SESSION_TOMBSTONES> counters{};
    bool hasWeightedTombstones = false;
    for (usize i = 0; i < mTombstoneCount; ++i)
    {
        hasWeightedTombstones |= mTombstones[i].RegrowContentIdentity != 0;
        counters[i] = RandomEventRecord
        {
            .Owner = { .Domain = RANDOM_DOMAIN_SCATTER_REGROW, .Scope = mTombstones[i].Scope },
            .NextEvent = mTombstones[i].RegrowOrdinal,
        };
    }
    const uint32 version = hasWeightedTombstones == true ? v3::VERSION : v2::VERSION;
    const usize overrideSize = hasWeightedTombstones == true ? v3::BYTES : v2::BYTES;
    const foundation::math::RandomCheckpoint random
    {
        .RootSeed = Seed.Value,
        .ContentIdentity = computeCheckpointContentIdentity(version),
        .Streams = {},
        .Events = {counters.data(), mTombstoneCount},
        .Identities = {},
    };
    usize randomBytes = 0;
    const RandomCheckpointStatus measured = foundation::math::TryMeasureRandomCheckpoint(random, randomBytes);
    if (measured != RandomCheckpointStatus::Success)
    {
        return measured;
    }
    const usize total = SESSION_ENVELOPE_BYTES + randomBytes + sizeof(uint32) + mTombstoneCount * overrideSize;
    LUDUS_ASSERT(total <= MAX_SESSION_CHECKPOINT_BYTES);
    if (destination.size() < total)
    {
        return RandomCheckpointStatus::CapacityExceeded;
    }
    CheckpointWriter envelope(destination.first(SESSION_ENVELOPE_BYTES));
    envelope.Write(SESSION_CHECKPOINT_MAGIC);
    envelope.Write(version);
    envelope.Write(static_cast<uint32>(total));
    usize written = 0;
    const RandomCheckpointStatus status =
        foundation::math::TryWriteRandomCheckpoint(random,
                                                   destination.subspan(SESSION_ENVELOPE_BYTES, randomBytes),
                                                   written);
    LUDUS_ASSERT(status == RandomCheckpointStatus::Success && written == randomBytes);
    static_cast<void>(status);
    const std::span<uint8> overrideBytes = destination.subspan(SESSION_ENVELOPE_BYTES + randomBytes);
    CheckpointWriter overrides(overrideBytes);
    overrides.Write(static_cast<uint32>(mTombstoneCount));
    for (usize i = 0; i < mTombstoneCount; ++i)
    {
        const std::span<uint8> record = overrideBytes.subspan(sizeof(uint32) + i * overrideSize, overrideSize);
        EncodeOverride(mTombstones[i], record);
    }
    outWritten = total;
    return RandomCheckpointStatus::Success;
}
RandomCheckpointStatus Session::TryRestoreCheckpoint(std::span<const uint8> source,
                                                     SessionCheckpointDiagnostic* outDiagnosticOrNull) noexcept
{
    SessionCheckpointDiagnostic localDiagnostic{};
    SessionCheckpointDiagnostic& diagnostic = outDiagnosticOrNull == nullptr ? localDiagnostic : *outDiagnosticOrNull;
    diagnostic = { .DestinationVersion = SESSION_CHECKPOINT_VERSION };
    CheckpointReader envelope(source);
    uint32 magic = 0;
    uint32 version = 0;
    uint32 total = 0;
    if (envelope.TryRead(magic) == false || magic != SESSION_CHECKPOINT_MAGIC || envelope.TryRead(version) == false)
    {
        return RandomCheckpointStatus::Malformed;
    }
    diagnostic.SourceVersion = version;
    if (version != v1::VERSION && version != v2::VERSION && version != v3::VERSION)
    {
        return RandomCheckpointStatus::UnsupportedFormat;
    }
    if (envelope.TryRead(total) == false || total < SESSION_ENVELOPE_BYTES || total > source.size() ||
        total > MAX_SESSION_CHECKPOINT_BYTES)
    {
        return RandomCheckpointStatus::Malformed;
    }
    const std::span<const uint8> body = source.subspan(SESSION_ENVELOPE_BYTES, total - SESSION_ENVELOPE_BYTES);
    foundation::core::StaticArray<RandomEventRecord, MAX_SESSION_TOMBSTONES> counters{};
    const foundation::math::RandomCheckpointStorage storage
    {
        .Streams = {},
        .Events = {counters.data(), counters.size()},
        .Identities = {},
    };
    foundation::math::RandomCheckpointContents contents;
    const RandomCheckpointStatus status =
        foundation::math::TryReadRandomCheckpoint(body, computeCheckpointContentIdentity(version), storage, contents);
    if (status != RandomCheckpointStatus::Success)
    {
        return status;
    }
    const std::span<const uint8> overrideBytes = body.subspan(contents.ByteCount);
    CheckpointReader overrides(overrideBytes);
    const usize overrideSize = version == v3::VERSION ? v3::BYTES : v2::BYTES;
    uint32 overrideCount = 0;
    if (overrides.TryRead(overrideCount) == false || overrideCount > MAX_SESSION_TOMBSTONES ||
        overrides.GetRemaining() != static_cast<usize>(overrideCount) * overrideSize)
    {
        return RandomCheckpointStatus::Malformed;
    }
    if (overrideCount != contents.EventCount)
    {
        return RandomCheckpointStatus::OwnerMismatch;
    }
    // Stage every tombstone; the reader already rejected repeated counter owners, so scopes are unique.
    foundation::core::StaticArray<Tombstone, MAX_SESSION_TOMBSTONES> staged{};
    for (usize i = 0; i < contents.EventCount; ++i)
    {
        const std::span<const uint8> record = overrideBytes.subspan(sizeof(uint32) + i * overrideSize, overrideSize);
        const RandomCheckpointStatus decoded = DecodeOverride(version, record, counters[i], staged[i], diagnostic);
        if (decoded != RandomCheckpointStatus::Success)
        {
            return decoded;
        }
    }
    // The discarded world's commands keep exactly one outcome, as on activation; refuse before changing anything.
    const usize retiring = mActive.GetRetiringCommandCount();
    if (mRetiredOutcomeCount + retiring > mRetiredOutcomes.GetSize() ||
        mActive.RetireCommands({mRetiredOutcomes.GetData() + mRetiredOutcomeCount,
                                mRetiredOutcomes.GetSize() - mRetiredOutcomeCount}) != Status::Success)
    {
        return RandomCheckpointStatus::CapacityExceeded;
    }
    mRetiredOutcomeCount += retiring;
    // Commit the reload: the restored state replaces the session's, and no stale world is recorded over it.
    for (usize i = 0; i < contents.EventCount; ++i)
    {
        mTombstones[i] = staged[i];
    }
    mTombstoneCount = contents.EventCount;
    Seed = WorldSeed{ .Value = contents.RootSeed };
    mActive = GameWorld{};
    mCandidate = GameWorld{};
    mStage = LoadStage::Empty;
    mHasObservedNextLevel = false;
    Driver.Reset();
    return RandomCheckpointStatus::Success;
}
} // namespace ludus::world_demo
