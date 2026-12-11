#pragma once

#include <ludus/foundation/base/compiler.h>

#include <ludus/network/replication/replication.hpp>

namespace ludus::network::replication
{
inline constexpr usize MAX_PAYLOAD_BYTES = MAX_MESSAGE_BYTES - MESSAGE_HEADER_BYTES;
inline constexpr uint8 FIELD_WIDTH_BITS = 32;
inline constexpr uint8 SLOT_BITS = 16;
inline constexpr uint8 TYPE_BITS = 16;
inline constexpr uint8 MASK_BITS = 8;
inline constexpr uint8 COUNT_BITS = 8;
inline constexpr usize MAX_RECORDS_PER_SNAPSHOT = 64;
using Payload = StaticArray<uint8, MAX_PAYLOAD_BYTES>;

// A scan advances at most one full revolution from an already valid cursor.
[[nodiscard]] LUDUS_INLINE constexpr usize WrapCursor(usize index, usize count) noexcept
{
    return index < count ? index : index - count;
}

struct ObjectViewKey final
{
    ReplicationId Id;
    uint32 View = 0;
};

struct StateRecord final
{
    ObjectViewKey Key;
    uint16 Type = 0;
    uint32 BaselineTick = 0;
    uint32 Mask = 0;
    ReplicationState Values{};
};

struct Feedback final
{
    ObjectViewKey Key;
    uint32 BaselineTick = 0;
    bool isRequest = false;
};

struct Update final
{
    ReplicationKind Kind = ReplicationKind::Hide;
    uint32 Tick = 0;
    usize Count = 0;
    StaticArray<StateRecord, MAX_RECORDS_PER_SNAPSHOT> Records;
};

[[nodiscard]] bool IsStateValid(const ReplicationSchema& schema, const ReplicationState& state) noexcept;
[[nodiscard]] uint32 ComputeFullMask(const ReplicationSchema& schema) noexcept;
[[nodiscard]] uint32 ComputeDifferenceMask(const ReplicationSchema& schema,
                                           const ReplicationState& baseline,
                                           const ReplicationState& state) noexcept;
[[nodiscard]] bool WriteKey(BitWriter& inoutWriter, const ObjectViewKey& key) noexcept;
[[nodiscard]] bool
WriteState(BitWriter& inoutWriter, const ReplicationSchema& schema, const StateRecord& record) noexcept;
[[nodiscard]] bool DecodeUpdate(const ReplicationRegistry& registry,
                                Channel lane,
                                uint16 kind,
                                BorrowedView<const uint8> payload,
                                Update& outUpdate,
                                usize objectCapacity = MAX_REPLICATION_OBJECTS) noexcept;
[[nodiscard]] bool DecodeFeedback(const ReplicationRegistry& registry,
                                  Channel lane,
                                  uint16 kind,
                                  BorrowedView<const uint8> payload,
                                  Feedback& outFeedback,
                                  usize objectCapacity = MAX_REPLICATION_OBJECTS) noexcept;
[[nodiscard]] bool TrySend(const ReplicationRegistry& registry,
                           const ReplicationSender& sender,
                           Channel lane,
                           ReplicationKind kind,
                           BorrowedView<const uint8> payload,
                           ReplicationTraffic& inoutTraffic) noexcept;
} // namespace ludus::network::replication
