#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/network/core/wire.h>

namespace ludus::network
{
enum class InspectionEvent : uint8
{
    Active,
    Closed,
    Received,
    Sent,
};

enum class CompatibilityField : uint8
{
    None,
    ProtocolVersion,
    SchemaFingerprint,
    ContentFingerprint,
    MessageBytes,
};

enum class SessionEnd : uint8;

struct InspectionRecord final
{
    foundation::time::Timestamp Time;
    MessageHeader Header;
    uint64 Generation = 0;
    usize Bytes = 0;
    InspectionEvent Event = InspectionEvent::Active;
    SessionEnd End{};
    CompatibilityField Field = CompatibilityField::None;
};

inline constexpr usize SESSION_INSPECTION_CAPACITY = 64;

// Optional per-session metadata. The owner can read or reset it between pumps.
// There is no handshake body, application payload, peer identity or credential storage.
class SessionInspector final
{
public:
    void Record(const InspectionRecord& record) noexcept;
    [[nodiscard]] bool Read(usize index, InspectionRecord& outRecord) const noexcept;
    [[nodiscard]] usize GetCount() const noexcept;
    [[nodiscard]] uint64 GetOverwrittenCount() const noexcept;
    void Reset() noexcept;

private:
    foundation::StaticArray<InspectionRecord, SESSION_INSPECTION_CAPACITY> mRecords{};
    usize mHead = 0;
    usize mCount = 0;
    uint64 mOverwritten = 0;
};
} // namespace ludus::network
