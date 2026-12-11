#include "internal/replication_wire.hpp"

#include <ludus/foundation/containers/static_bit_set.hpp>

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/hash/hash.hpp>

namespace ludus::network
{
namespace
{
constexpr uint16 MAX_KIND = 0xffff;
constexpr uint8 BYTE_BITS = 8;
constexpr uint8 FINGERPRINT_WORD_BITS = 16;
constexpr uint16 REPLICATION_WIRE_VERSION = 1;
constexpr usize REGISTRY_HEADER_BYTES = sizeof(uint16) + sizeof(uint16) + sizeof(uint16);
constexpr usize SCHEMA_DESCRIPTOR_BYTES = sizeof(uint16) + sizeof(uint16) + sizeof(uint8) + MAX_REPLICATION_FIELDS;
constexpr usize SCHEMA_FINGERPRINT_BYTES = REGISTRY_HEADER_BYTES + MAX_REPLICATION_SCHEMAS * SCHEMA_DESCRIPTOR_BYTES;

using foundation::MakeSpan;
using foundation::TableHash64;

bool WriteFingerprintHeader(BitWriter& inoutWriter, uint16 firstKind, uint16 schemaCount) noexcept
{
    return inoutWriter.WriteBits(REPLICATION_WIRE_VERSION, FINGERPRINT_WORD_BITS) == WireStatus::Ok &&
           inoutWriter.WriteBits(firstKind, FINGERPRINT_WORD_BITS) == WireStatus::Ok &&
           inoutWriter.WriteBits(schemaCount, FINGERPRINT_WORD_BITS) == WireStatus::Ok;
}

bool WriteFingerprintSchema(BitWriter& inoutWriter, const ReplicationSchema& schema) noexcept
{
    if (inoutWriter.WriteBits(schema.Type, FINGERPRINT_WORD_BITS) != WireStatus::Ok ||
        inoutWriter.WriteBits(schema.Version, FINGERPRINT_WORD_BITS) != WireStatus::Ok ||
        inoutWriter.WriteBits(schema.FieldCount, BYTE_BITS) != WireStatus::Ok)
    {
        return false;
    }
    for (usize field = 0; field < MAX_REPLICATION_FIELDS; ++field)
    {
        const uint8 bits = schema.FieldBits[field];
        const bool isUsed = field < schema.FieldCount;
        if ((isUsed == true ? bits == 0 || bits > replication::FIELD_WIDTH_BITS : bits != 0) ||
            inoutWriter.WriteBits(bits, BYTE_BITS) != WireStatus::Ok)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool ReplicationRegistry::Initialize(uint16 firstKind, BorrowedView<const ReplicationSchema> schemas) noexcept
{
    if (firstKind == 0 || firstKind > MAX_KIND - static_cast<uint16>(ReplicationKind::Request) ||
        schemas.IsValid() == false || schemas.IsEmpty() == true || schemas.GetSize() > MAX_REPLICATION_SCHEMAS)
    {
        return false;
    }
    StaticArray<uint8, SCHEMA_FINGERPRINT_BYTES> bytes{};
    BitWriter writer{MakeSpan(bytes)};
    if (WriteFingerprintHeader(writer, firstKind, static_cast<uint16>(schemas.GetSize())) == false)
    {
        return false;
    }

    uint16 previousType = 0;
    for (const ReplicationSchema& schema : schemas)
    {
        if (schema.Type <= previousType || schema.Version == 0 || schema.FieldCount == 0 ||
            schema.FieldCount > MAX_REPLICATION_FIELDS || WriteFingerprintSchema(writer, schema) == false)
        {
            return false;
        }
        previousType = schema.Type;
    }
    const uint64 fingerprint = TableHash64(MakeSpan(BorrowedView<const uint8>{bytes.GetData(), writer.GetByteCount()}));
    for (usize index = 0; index < schemas.GetSize(); ++index)
    {
        mSchemas[index] = schemas[index];
    }
    mSchemaCount = schemas.GetSize();
    mFirstKind = firstKind;
    mFingerprint = fingerprint == 0 ? 1 : fingerprint;
    return true;
}

uint64 ReplicationRegistry::GetFingerprint() const noexcept
{
    return mFingerprint;
}

const ReplicationSchema* ReplicationRegistry::FindSchemaOrNull(uint16 type) const noexcept
{
    for (usize index = 0; index < mSchemaCount; ++index)
    {
        if (mSchemas[index].Type == type)
        {
            return &mSchemas[index];
        }
    }
    return nullptr;
}

uint16 ReplicationRegistry::GetKind(ReplicationKind kind) const noexcept
{
    const uint16 offset = static_cast<uint16>(kind);
    if (mFirstKind == 0 || offset > static_cast<uint16>(ReplicationKind::Request))
    {
        return 0;
    }
    return static_cast<uint16>(mFirstKind + offset);
}

namespace replication
{
namespace
{
static_assert(MAX_CONFIGURED_REPLICATION_OBJECTS <= (usize{1} << SLOT_BITS));
static_assert(MAX_REPLICATION_FIELDS <= MASK_BITS);
static_assert(MAX_RECORDS_PER_SNAPSHOT < (usize{1} << COUNT_BITS));

bool IsPayloadValid(BorrowedView<const uint8> payload) noexcept
{
    return payload.IsValid() == true && payload.IsEmpty() == false && payload.GetSize() <= MAX_PAYLOAD_BYTES;
}

bool IsAtEnd(BitReader& inoutReader, BorrowedView<const uint8> payload) noexcept
{
    return inoutReader.AlignToByte() == WireStatus::Ok && inoutReader.GetBitCount() == payload.GetSize() * BYTE_BITS;
}

bool ReadKey(BitReader& inoutReader, usize objectCapacity, ObjectViewKey& outKey) noexcept
{
    uint32 slot = 0;
    if (inoutReader.ReadBits(SLOT_BITS, slot) != WireStatus::Ok || slot >= objectCapacity ||
        inoutReader.ReadBits(FIELD_WIDTH_BITS, outKey.Id.Generation) != WireStatus::Ok || outKey.Id.Generation == 0 ||
        inoutReader.ReadBits(FIELD_WIDTH_BITS, outKey.View) != WireStatus::Ok || outKey.View == 0)
    {
        return false;
    }
    outKey.Id.Slot = static_cast<uint16>(slot);
    return true;
}

bool ReadType(BitReader& inoutReader, const ReplicationRegistry& registry, uint16& outType) noexcept
{
    uint32 type = 0;
    if (inoutReader.ReadBits(TYPE_BITS, type) != WireStatus::Ok ||
        registry.FindSchemaOrNull(static_cast<uint16>(type)) == nullptr)
    {
        return false;
    }
    outType = static_cast<uint16>(type);
    return true;
}

bool ReadState(BitReader& inoutReader,
               const ReplicationRegistry& registry,
               usize objectCapacity,
               StateRecord& outRecord) noexcept
{
    if (ReadKey(inoutReader, objectCapacity, outRecord.Key) == false ||
        ReadType(inoutReader, registry, outRecord.Type) == false ||
        inoutReader.ReadBits(FIELD_WIDTH_BITS, outRecord.BaselineTick) != WireStatus::Ok ||
        outRecord.BaselineTick < outRecord.Key.View ||
        inoutReader.ReadBits(MASK_BITS, outRecord.Mask) != WireStatus::Ok)
    {
        return false;
    }
    const ReplicationSchema* schemaOrNull = registry.FindSchemaOrNull(outRecord.Type);
    if (schemaOrNull == nullptr || (outRecord.Mask & ~ComputeFullMask(*schemaOrNull)) != 0)
    {
        return false;
    }
    for (usize field = 0; field < schemaOrNull->FieldCount; ++field)
    {
        if ((outRecord.Mask & (uint32{1} << field)) != 0 &&
            inoutReader.ReadBits(schemaOrNull->FieldBits[field], outRecord.Values[field]) != WireStatus::Ok)
        {
            return false;
        }
    }
    return true;
}

bool DecodeLifecycle(const ReplicationRegistry& registry,
                     ReplicationKind kind,
                     BitReader& inoutReader,
                     usize objectCapacity,
                     Update& outUpdate) noexcept
{
    StateRecord& record = outUpdate.Records[0];
    return ReadKey(inoutReader, objectCapacity, record.Key) == true &&
           (kind == ReplicationKind::Hide || ReadType(inoutReader, registry, record.Type) == true);
}

bool DecodeStateBatch(const ReplicationRegistry& registry,
                      ReplicationKind kind,
                      BitReader& inoutReader,
                      usize objectCapacity,
                      Update& outUpdate) noexcept
{
    uint32 count = 1;
    if (inoutReader.ReadBits(FIELD_WIDTH_BITS, outUpdate.Tick) != WireStatus::Ok ||
        (kind == ReplicationKind::Snapshot && inoutReader.ReadBits(COUNT_BITS, count) != WireStatus::Ok) ||
        count == 0 || count > MAX_RECORDS_PER_SNAPSHOT)
    {
        return false;
    }
    foundation::StaticBitSet<MAX_CONFIGURED_REPLICATION_OBJECTS> slots{};
    outUpdate.Count = count;
    for (usize index = 0; index < count; ++index)
    {
        StateRecord& record = outUpdate.Records[index];
        if (ReadState(inoutReader, registry, objectCapacity, record) == false)
        {
            return false;
        }
        if (slots.IsSet(record.Key.Id.Slot) == true)
        {
            return false;
        }
        slots.Set(record.Key.Id.Slot);
        if (kind == ReplicationKind::Keyframe)
        {
            const ReplicationSchema* schemaOrNull = registry.FindSchemaOrNull(record.Type);
            return schemaOrNull != nullptr && outUpdate.Tick == record.BaselineTick &&
                   record.Mask == ComputeFullMask(*schemaOrNull);
        }
        if (outUpdate.Tick <= record.BaselineTick)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool IsStateValid(const ReplicationSchema& schema, const ReplicationState& state) noexcept
{
    for (usize field = 0; field < MAX_REPLICATION_FIELDS; ++field)
    {
        const uint8 bits = schema.FieldBits[field];
        if (bits < FIELD_WIDTH_BITS && state[field] >= (uint32{1} << bits))
        {
            return false;
        }
    }
    return true;
}

uint32 ComputeFullMask(const ReplicationSchema& schema) noexcept
{
    return (uint32{1} << schema.FieldCount) - 1;
}

uint32 ComputeDifferenceMask(const ReplicationSchema& schema,
                             const ReplicationState& baseline,
                             const ReplicationState& state) noexcept
{
    uint32 mask = 0;
    for (usize field = 0; field < schema.FieldCount; ++field)
    {
        if (baseline[field] != state[field])
        {
            mask |= uint32{1} << field;
        }
    }
    return mask;
}

bool WriteKey(BitWriter& inoutWriter, const ObjectViewKey& key) noexcept
{
    return inoutWriter.WriteBits(key.Id.Slot, SLOT_BITS) == WireStatus::Ok &&
           inoutWriter.WriteBits(key.Id.Generation, FIELD_WIDTH_BITS) == WireStatus::Ok &&
           inoutWriter.WriteBits(key.View, FIELD_WIDTH_BITS) == WireStatus::Ok;
}

bool WriteState(BitWriter& inoutWriter, const ReplicationSchema& schema, const StateRecord& record) noexcept
{
    if (WriteKey(inoutWriter, record.Key) == false || inoutWriter.WriteBits(record.Type, TYPE_BITS) != WireStatus::Ok ||
        inoutWriter.WriteBits(record.BaselineTick, FIELD_WIDTH_BITS) != WireStatus::Ok ||
        inoutWriter.WriteBits(record.Mask, MASK_BITS) != WireStatus::Ok)
    {
        return false;
    }
    for (usize field = 0; field < schema.FieldCount; ++field)
    {
        if ((record.Mask & (uint32{1} << field)) != 0 &&
            inoutWriter.WriteBits(record.Values[field], schema.FieldBits[field]) != WireStatus::Ok)
        {
            return false;
        }
    }
    return true;
}

bool DecodeUpdate(const ReplicationRegistry& registry,
                  Channel lane,
                  uint16 kind,
                  BorrowedView<const uint8> payload,
                  Update& outUpdate,
                  usize objectCapacity) noexcept
{
    const uint16 first = registry.GetKind(ReplicationKind::Spawn);
    if (first == 0 || kind < first || kind > registry.GetKind(ReplicationKind::Snapshot) ||
        IsPayloadValid(payload) == false || objectCapacity > MAX_CONFIGURED_REPLICATION_OBJECTS)
    {
        return false;
    }
    const ReplicationKind role = static_cast<ReplicationKind>(kind - first);
    if (lane != (role == ReplicationKind::Snapshot ? Channel::Snapshot : Channel::Control))
    {
        return false;
    }
    BitReader reader{MakeSpan(payload)};
    outUpdate.Kind = role;
    outUpdate.Count = 1;
    const bool isValid = role == ReplicationKind::Spawn || role == ReplicationKind::Hide
                             ? DecodeLifecycle(registry, role, reader, objectCapacity, outUpdate)
                             : DecodeStateBatch(registry, role, reader, objectCapacity, outUpdate);
    return isValid == true && IsAtEnd(reader, payload) == true;
}

bool DecodeFeedback(const ReplicationRegistry& registry,
                    Channel lane,
                    uint16 kind,
                    BorrowedView<const uint8> payload,
                    Feedback& outFeedback,
                    usize objectCapacity) noexcept
{
    if (lane != Channel::Control || kind == 0 || IsPayloadValid(payload) == false ||
        objectCapacity > MAX_CONFIGURED_REPLICATION_OBJECTS ||
        (kind != registry.GetKind(ReplicationKind::Acknowledge) && kind != registry.GetKind(ReplicationKind::Request)))
    {
        return false;
    }
    outFeedback.isRequest = kind == registry.GetKind(ReplicationKind::Request);
    BitReader reader{MakeSpan(payload)};
    return ReadKey(reader, objectCapacity, outFeedback.Key) == true &&
           reader.ReadBits(FIELD_WIDTH_BITS, outFeedback.BaselineTick) == WireStatus::Ok &&
           ((outFeedback.isRequest == true && outFeedback.BaselineTick == 0) ||
            outFeedback.BaselineTick >= outFeedback.Key.View) &&
           IsAtEnd(reader, payload) == true;
}

bool TrySend(const ReplicationRegistry& registry,
             const ReplicationSender& sender,
             Channel lane,
             ReplicationKind kind,
             BorrowedView<const uint8> payload,
             ReplicationTraffic& inoutTraffic) noexcept
{
    const uint16 messageKind = registry.GetKind(kind);
    if (messageKind == 0 || sender.SendOrNull == nullptr ||
        sender.SendOrNull(sender.ContextOrNull, lane, messageKind, payload) == false)
    {
        return false;
    }
    ++inoutTraffic.Messages;
    inoutTraffic.Bytes += MESSAGE_HEADER_BYTES + payload.GetSize();
    return true;
}
} // namespace replication
} // namespace ludus::network
