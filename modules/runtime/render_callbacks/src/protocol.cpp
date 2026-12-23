#include <ludus/runtime/render_callbacks/protocol.hpp>

#include <ludus/foundation/base/byte_order.hpp>

#include <bit>

namespace ludus::runtime::render_callbacks
{
namespace
{
constexpr usize WORD_BYTES = sizeof(uint32);
/// 64-bit fields of an encoded Event.
constexpr usize EVENT_IDENTITIES = 3;
/// 32-bit fields of a frame header.
constexpr usize HEADER_WORDS = 5;
/// Outcome, line, message size and path size.
constexpr usize STATUS_PREFIX_BYTES = 4 * WORD_BYTES;
/// Value bits, value flag, line, label size and path size.
constexpr usize TRACE_PREFIX_BYTES = sizeof(uint64) + 4 * WORD_BYTES;
static_assert(STATUS_PREFIX_BYTES + MAX_MESSAGE_BYTES + MAX_SOURCE_PATH_BYTES + MAX_VALUE_BYTES <=
              MAX_FRAME_PAYLOAD_BYTES);
static_assert(TRACE_PREFIX_BYTES + MAX_MESSAGE_BYTES + MAX_SOURCE_PATH_BYTES <= MAX_FRAME_PAYLOAD_BYTES);
static_assert(EVENT_BYTES + 2 * MAX_VALUE_BYTES <= MAX_FRAME_PAYLOAD_BYTES);
static_assert(EVENT_BYTES == WORD_BYTES + EVENT_IDENTITIES * sizeof(uint64));
static_assert(FRAME_HEADER_BYTES == HEADER_WORDS * WORD_BYTES + sizeof(uint64));

/// Appends little-endian fields until storage runs out.
class FieldWriter final
{
public:
    explicit FieldWriter(BorrowedView<uint8> bytes) noexcept : mBytes(bytes), mHasFailed(bytes.IsValid() == false) {}

    template <typename Word>
    void Add(Word value) noexcept
    {
        if (mHasFailed == true || mBytes.GetSize() - mOffset < sizeof(Word))
        {
            mHasFailed = true;
            return;
        }
        (void)foundation::TryWriteLittleEndian(value, {mBytes.GetDataOrNull() + mOffset, sizeof(Word)});
        mOffset += sizeof(Word);
    }

    void AddText(std::string_view text) noexcept
    {
        if (mHasFailed == true || mBytes.GetSize() - mOffset < text.size())
        {
            mHasFailed = true;
            return;
        }
        for (const char character : text)
        {
            mBytes[mOffset++] = static_cast<uint8>(character);
        }
    }

    /// Written bytes, zero after a failure.
    [[nodiscard]] usize GetSize() const noexcept
    {
        return mHasFailed == true ? 0 : mOffset;
    }

private:
    BorrowedView<uint8> mBytes;
    usize mOffset = 0;
    bool mHasFailed;
};

/// Consumes little-endian fields until the bytes run out.
class FieldReader final
{
public:
    explicit FieldReader(BorrowedView<const uint8> bytes) noexcept : mBytes(bytes), mHasFailed(bytes.IsValid() == false)
    {
    }

    template <typename Word>
    [[nodiscard]] Word Take() noexcept
    {
        Word value{};
        if (mHasFailed == true || mBytes.GetSize() - mOffset < sizeof(Word))
        {
            mHasFailed = true;
            return value;
        }
        (void)foundation::TryReadLittleEndian(BorrowedView<const uint8>{mBytes.GetDataOrNull() + mOffset, sizeof(Word)},
                                              value);
        mOffset += sizeof(Word);
        return value;
    }

    template <usize Capacity>
    void TakeText(usize size, foundation::StaticString<Capacity>& outText) noexcept
    {
        if (mHasFailed == true || size > Capacity || mBytes.GetSize() - mOffset < size)
        {
            mHasFailed = true;
            return;
        }
        if (size != 0)
        {
            // Bytes and characters share a representation; the host validates UTF-8 when it displays them.
            (void)outText.TryAssign({reinterpret_cast<const char*>(mBytes.GetDataOrNull() + mOffset), size});
        }
        mOffset += size;
    }

    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }

private:
    BorrowedView<const uint8> mBytes;
    usize mOffset = 0;
    bool mHasFailed;
};
} // namespace

HeaderStatus ReadFrameHeader(BorrowedView<const uint8> bytes, FrameHeader& outHeader) noexcept
{
    FieldReader reader(bytes);
    const uint32 magic = reader.Take<uint32>();
    const uint32 version = reader.Take<uint32>();
    if (reader.HasFailed() == false && (magic != PROTOCOL_MAGIC || version != PROTOCOL_VERSION))
    {
        return HeaderStatus::Invalid;
    }
    const uint32 kind = reader.Take<uint32>();
    const uint32 operation = reader.Take<uint32>();
    const uint32 payload = reader.Take<uint32>();
    const uint64 run = reader.Take<uint64>();
    if (reader.HasFailed() == true)
    {
        return HeaderStatus::Incomplete;
    }
    if (kind >= FRAME_KIND_COUNT || payload > MAX_FRAME_PAYLOAD_BYTES)
    {
        return HeaderStatus::Invalid;
    }
    outHeader = { .Kind = static_cast<FrameKind>(kind), .Operation = operation, .PayloadBytes = payload, .Run = run };
    return HeaderStatus::Ready;
}

bool WriteFrameHeader(const FrameHeader& header, BorrowedView<uint8> outBytes) noexcept
{
    if (header.PayloadBytes > MAX_FRAME_PAYLOAD_BYTES)
    {
        return false;
    }
    FieldWriter writer(outBytes);
    writer.Add(PROTOCOL_MAGIC);
    writer.Add(PROTOCOL_VERSION);
    writer.Add(static_cast<uint32>(header.Kind));
    writer.Add(header.Operation);
    writer.Add(header.PayloadBytes);
    writer.Add(header.Run);
    return writer.GetSize() == FRAME_HEADER_BYTES;
}

bool WriteEvent(const Event& event, BorrowedView<uint8> outBytes) noexcept
{
    FieldWriter writer(outBytes);
    writer.Add(static_cast<uint32>(event.Why));
    writer.Add(event.Frame);
    writer.Add(event.View);
    writer.Add(event.Render);
    return writer.GetSize() == EVENT_BYTES;
}

bool ReadEvent(BorrowedView<const uint8> bytes, Event& outEvent) noexcept
{
    FieldReader reader(bytes);
    const uint32 reason = reader.Take<uint32>();
    Event event;
    event.Frame = reader.Take<uint64>();
    event.View = reader.Take<uint64>();
    event.Render = reader.Take<uint64>();
    if (reader.HasFailed() == true || reason >= variables::REASON_COUNT)
    {
        return false;
    }
    event.Why = static_cast<variables::Reason>(reason);
    outEvent = event;
    return true;
}

usize WriteStatus(const Status& status, BorrowedView<uint8> outBytes) noexcept
{
    FieldWriter writer(outBytes);
    writer.Add(static_cast<uint32>(status.Code));
    writer.Add(status.Line);
    writer.Add(static_cast<uint32>(status.Message.GetSize()));
    writer.Add(static_cast<uint32>(status.File.GetSize()));
    writer.AddText(status.Message.GetView());
    writer.AddText(status.File.GetView());
    return writer.GetSize();
}

usize ReadStatus(BorrowedView<const uint8> bytes, Status& outStatus) noexcept
{
    FieldReader reader(bytes);
    const uint32 code = reader.Take<uint32>();
    Status status;
    status.Line = reader.Take<uint32>();
    const usize messageBytes = reader.Take<uint32>();
    const usize pathBytes = reader.Take<uint32>();
    reader.TakeText(messageBytes, status.Message);
    reader.TakeText(pathBytes, status.File);
    if (reader.HasFailed() == true || code >= OUTCOME_COUNT)
    {
        return 0;
    }
    status.Code = static_cast<Outcome>(code);
    outStatus = status;
    return reader.GetOffset();
}

usize WriteTraceRecord(const TraceRecord& record, BorrowedView<uint8> outBytes) noexcept
{
    FieldWriter writer(outBytes);
    writer.Add(std::bit_cast<uint64>(record.Value));
    writer.Add(uint32{record.HasValue == true ? 1U : 0U});
    writer.Add(record.Line);
    writer.Add(static_cast<uint32>(record.Label.GetSize()));
    writer.Add(static_cast<uint32>(record.File.GetSize()));
    writer.AddText(record.Label.GetView());
    writer.AddText(record.File.GetView());
    return writer.GetSize();
}

bool ReadTraceRecord(BorrowedView<const uint8> bytes, TraceRecord& outRecord) noexcept
{
    FieldReader reader(bytes);
    TraceRecord record;
    record.Value = std::bit_cast<float64>(reader.Take<uint64>());
    const uint32 flag = reader.Take<uint32>();
    record.Line = reader.Take<uint32>();
    const usize labelBytes = reader.Take<uint32>();
    const usize pathBytes = reader.Take<uint32>();
    reader.TakeText(labelBytes, record.Label);
    reader.TakeText(pathBytes, record.File);
    if (reader.HasFailed() == true || flag > 1 || reader.GetOffset() != bytes.GetSize())
    {
        return false;
    }
    record.HasValue = flag == 1;
    outRecord = record;
    return true;
}
} // namespace ludus::runtime::render_callbacks
