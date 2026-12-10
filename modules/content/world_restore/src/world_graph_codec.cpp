#include <ludus/content/world_restore/world_graph.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>

#include <cstring>
#include <string_view>

namespace ludus::content::world_restore
{
using namespace foundation;
using namespace foundation::identity;

namespace
{
// LWGR v1. All words are little-endian; UUID bytes stay in canonical order.
constexpr uint32 MAGIC = 0x5247574c;
constexpr uint32 VERSION = 1;
constexpr usize WORD_BYTES = sizeof(uint32);
constexpr usize HEADER_WORDS = 4; // magic, wire version, schema version, record count
constexpr usize RECORD_WORDS = 6; // ID, type, parent, input, value, name length
constexpr usize HEADER_BYTES = HEADER_WORDS * WORD_BYTES + 2 * UUID_BYTE_COUNT;
constexpr usize RECORD_BYTES = RECORD_WORDS * WORD_BYTES + 2 * UUID_BYTE_COUNT + MAX_WORLD_GRAPH_NAME_BYTES;

// The caller checks exact framing before visiting any record. The cursor then only
// advances by fields of the fixed header and record layouts.
class Reader final
{
public:
    explicit Reader(BorrowedView<const uint8> bytes) noexcept : mNext(bytes.GetDataOrNull()) {}

    [[nodiscard]] uint32 ReadWord() noexcept
    {
        uint32 result = 0;
        [[maybe_unused]] const bool isRead = TryReadLittleEndian({mNext, WORD_BYTES}, result);
        LUDUS_ASSERT(isRead == true);
        mNext += WORD_BYTES;
        return result;
    }

    [[nodiscard]] Uuid ReadUuid() noexcept
    {
        Uuid uuid;
        std::memcpy(uuid.Bytes, mNext, UUID_BYTE_COUNT);
        mNext += UUID_BYTE_COUNT;
        return uuid;
    }

    [[nodiscard]] bool ReadName(WorldGraphName& outName) noexcept
    {
        const uint32 size = ReadWord();
        if (size > MAX_WORLD_GRAPH_NAME_BYTES)
        {
            return false;
        }
        for (usize index = size; index < MAX_WORLD_GRAPH_NAME_BYTES; ++index)
        {
            if (mNext[index] != 0)
            {
                return false;
            }
        }
        const StringStatus status = outName.TryAssign(std::string_view{reinterpret_cast<const char*>(mNext), size});
        mNext += MAX_WORLD_GRAPH_NAME_BYTES;
        return status == StringStatus::Ok;
    }

private:
    const uint8* mNext;
};

class Writer final
{
public:
    explicit Writer(BorrowedView<uint8> bytes) noexcept : mNext(bytes.GetDataOrNull()) {}

    void WriteWord(uint32 value) noexcept
    {
        [[maybe_unused]] const bool isWritten = TryWriteLittleEndian(value, {mNext, WORD_BYTES});
        LUDUS_ASSERT(isWritten == true);
        mNext += WORD_BYTES;
    }

    void WriteUuid(const Uuid& uuid) noexcept
    {
        std::memcpy(mNext, uuid.Bytes, UUID_BYTE_COUNT);
        mNext += UUID_BYTE_COUNT;
    }

    void WriteName(const WorldGraphName& name) noexcept
    {
        WriteWord(static_cast<uint32>(name.GetSize()));
        std::memcpy(mNext, name.GetData(), name.GetSize());
        std::memset(mNext + name.GetSize(), 0, MAX_WORLD_GRAPH_NAME_BYTES - name.GetSize());
        mNext += MAX_WORLD_GRAPH_NAME_BYTES;
    }

private:
    uint8* mNext;
};

[[nodiscard]] bool ReadRecord(Reader& inoutReader, WorldGraphRecord& outRecord) noexcept
{
    outRecord.Id = WorldGraphRecordId{inoutReader.ReadWord()};
    outRecord.Object = SourceObjectId{inoutReader.ReadUuid()};
    outRecord.Type = WorldGraphTypeId{inoutReader.ReadWord()};
    outRecord.Parent = WorldGraphRecordId{inoutReader.ReadWord()};
    outRecord.Input = WorldGraphRecordId{inoutReader.ReadWord()};
    outRecord.Resource = AssetId{inoutReader.ReadUuid()};
    outRecord.Value = inoutReader.ReadWord();
    return inoutReader.ReadName(outRecord.Name);
}

void WriteRecord(Writer& inoutWriter, const WorldGraphRecord& record) noexcept
{
    inoutWriter.WriteWord(record.Id.Value);
    inoutWriter.WriteUuid(record.Object.Value);
    inoutWriter.WriteWord(record.Type.Value);
    inoutWriter.WriteWord(record.Parent.Value);
    inoutWriter.WriteWord(record.Input.Value);
    inoutWriter.WriteUuid(record.Resource.Value);
    inoutWriter.WriteWord(record.Value);
    inoutWriter.WriteName(record.Name);
}
} // namespace

WorldGraphStatus TryLoadWorldGraph(BorrowedView<const uint8> bytes,
                                   const WorldGraphSchema& schema,
                                   const WorldGraphResourceSource& resources,
                                   WorldGraph& inoutGraph,
                                   WorldGraphError& outError) noexcept
{
    outError = {};
    if (bytes.IsValid() == false || bytes.GetSize() < HEADER_BYTES)
    {
        return WorldGraphStatus::Malformed;
    }
    Reader reader(bytes);
    if (reader.ReadWord() != MAGIC)
    {
        return WorldGraphStatus::Malformed;
    }
    if (reader.ReadWord() != VERSION)
    {
        return WorldGraphStatus::UnsupportedVersion;
    }
    if (reader.ReadUuid() != schema.Id)
    {
        return WorldGraphStatus::InvalidSchema;
    }
    const InstanceId instance{reader.ReadUuid()};
    if (reader.ReadWord() != schema.Version)
    {
        return WorldGraphStatus::UnsupportedVersion;
    }
    const uint32 count = reader.ReadWord();
    if (count > MAX_WORLD_GRAPH_RECORDS)
    {
        return WorldGraphStatus::LimitExceeded;
    }
    if (bytes.GetSize() != HEADER_BYTES + count * RECORD_BYTES)
    {
        return WorldGraphStatus::Malformed;
    }
    Array<WorldGraphRecord> records;
    if (records.TryResize(count) == false)
    {
        return WorldGraphStatus::AllocationFailure;
    }
    for (WorldGraphRecord& record : records)
    {
        if (ReadRecord(reader, record) == false)
        {
            outError = {record.Id, record.Object, WorldGraphField::Name};
            return WorldGraphStatus::Malformed;
        }
    }
    return TryBuildWorldGraph(schema, instance, records, resources, inoutGraph, outError);
}

WorldGraphStatus TrySaveWorldGraph(const WorldGraph& graph, Bytes& outBytes) noexcept
{
    if (graph.mInstance.IsNil() == true)
    {
        return WorldGraphStatus::NoWorld;
    }
    const BorrowedView<const WorldGraphNode> nodes = graph.GetNodes();
    Bytes bytes;
    if (bytes.Resize(HEADER_BYTES + nodes.GetSize() * RECORD_BYTES) == false)
    {
        return WorldGraphStatus::AllocationFailure;
    }
    Writer writer(MakeBorrowedView(bytes.Data()));
    writer.WriteWord(MAGIC);
    writer.WriteWord(VERSION);
    writer.WriteUuid(graph.mSchema);
    writer.WriteUuid(graph.mInstance.Value);
    writer.WriteWord(graph.mSchemaVersion);
    writer.WriteWord(static_cast<uint32>(nodes.GetSize()));
    for (const WorldGraphNode& node : nodes)
    {
        WriteRecord(writer, node.Record);
    }
    outBytes = Move(bytes);
    return WorldGraphStatus::Success;
}
} // namespace ludus::content::world_restore
