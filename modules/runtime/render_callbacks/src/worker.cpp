#include <ludus/runtime/render_callbacks/protocol.hpp>

#include <ludus/foundation/base/byte_order.hpp>

#if defined(LUDUS_PLATFORM_WINDOWS)
#    include <fcntl.h>
#    include <io.h>
#else
#    include <cerrno>
#    include <unistd.h>
#endif

namespace ludus::runtime::render_callbacks
{
namespace
{
constexpr int EXIT_ORDERLY = 0;
constexpr int EXIT_PIPE_FAILED = 3;
constexpr int EXIT_PROTOCOL_FAILED = 4;
constexpr int INPUT_DESCRIPTOR = 0;
constexpr int OUTPUT_DESCRIPTOR = 1;
constexpr int ERROR_DESCRIPTOR = 2;

/// Blocking reads and writes on the two protocol descriptors.
#if defined(LUDUS_PLATFORM_WINDOWS)
int ReadSome(int descriptor, uint8* outBytes, usize size) noexcept
{
    return ::_read(descriptor, outBytes, static_cast<unsigned int>(size));
}

int WriteSome(int descriptor, const uint8* bytes, usize size) noexcept
{
    return ::_write(descriptor, bytes, static_cast<unsigned int>(size));
}

/// Keep the pipe on a private descriptor and send project output to stderr.
int ClaimOutput() noexcept
{
    const int descriptor = ::_dup(OUTPUT_DESCRIPTOR);
    if (descriptor < 0 || ::_dup2(ERROR_DESCRIPTOR, OUTPUT_DESCRIPTOR) != 0 ||
        ::_setmode(INPUT_DESCRIPTOR, _O_BINARY) < 0 || ::_setmode(descriptor, _O_BINARY) < 0)
    {
        return -1;
    }
    return descriptor;
}

void ArmOrphanLimit(bool) noexcept {}
#else
/// A worker stuck in project code cannot see its host exit, because it reads the pipe only between
/// evaluations. SIGALRM ends it. The host's own deadline is shorter and acts first.
constexpr unsigned int ORPHAN_LIMIT_SECONDS = 600;

int ReadSome(int descriptor, uint8* outBytes, usize size) noexcept
{
    ssize_t count = -1;
    do
    {
        count = ::read(descriptor, outBytes, size);
    } while (count < 0 && errno == EINTR);
    return static_cast<int>(count);
}

int WriteSome(int descriptor, const uint8* bytes, usize size) noexcept
{
    ssize_t count = -1;
    do
    {
        count = ::write(descriptor, bytes, size);
    } while (count < 0 && errno == EINTR);
    return static_cast<int>(count);
}

int ClaimOutput() noexcept
{
    const int descriptor = ::dup(OUTPUT_DESCRIPTOR);
    return descriptor < 0 || ::dup2(ERROR_DESCRIPTOR, OUTPUT_DESCRIPTOR) < 0 ? -1 : descriptor;
}

void ArmOrphanLimit(bool isArmed) noexcept
{
    (void)::alarm(isArmed == true ? ORPHAN_LIMIT_SECONDS : 0);
}
#endif

/// Fill the whole view. outIsClosed distinguishes an orderly close before the first byte.
bool ReadAll(BorrowedView<uint8> outBytes, bool& outIsClosed) noexcept
{
    outIsClosed = false;
    usize offset = 0;
    while (offset < outBytes.GetSize())
    {
        const int count = ReadSome(INPUT_DESCRIPTOR, outBytes.GetDataOrNull() + offset, outBytes.GetSize() - offset);
        if (count <= 0)
        {
            outIsClosed = count == 0 && offset == 0;
            return false;
        }
        offset += static_cast<usize>(count);
    }
    return true;
}

/// Sends frames on the claimed descriptor. A trace record leaves immediately.
class Channel final : public TraceSink
{
public:
    explicit Channel(int descriptor) noexcept : mDescriptor(descriptor) {}

    /// Payload storage behind the header of the next frame.
    [[nodiscard]] BorrowedView<uint8> GetPayload() noexcept
    {
        return {mFrame.GetData() + FRAME_HEADER_BYTES, MAX_FRAME_PAYLOAD_BYTES};
    }

    void Send(FrameKind kind, uint32 operation, uint64 run, usize payloadBytes) noexcept
    {
        const FrameHeader header
        {
            .Kind = kind,
            .Operation = operation,
            .PayloadBytes = static_cast<uint32>(payloadBytes),
            .Run = run,
        };
        if (mHasFailed == true || WriteFrameHeader(header, {mFrame.GetData(), FRAME_HEADER_BYTES}) == false)
        {
            mHasFailed = true;
            return;
        }
        const usize size = FRAME_HEADER_BYTES + payloadBytes;
        usize offset = 0;
        while (offset < size)
        {
            const int count = WriteSome(mDescriptor, mFrame.GetData() + offset, size - offset);
            if (count <= 0)
            {
                mHasFailed = true;
                return;
            }
            offset += static_cast<usize>(count);
        }
    }

    /// Name the evaluation that later trace records belong to.
    void Begin(const FrameHeader& request) noexcept
    {
        mOperation = request.Operation;
        mRun = request.Run;
    }

    void Write(const TraceRecord& record) noexcept override
    {
        const usize size = WriteTraceRecord(record, GetPayload());
        if (size != 0)
        {
            Send(FrameKind::TraceRecord, mOperation, mRun, size);
        }
    }

    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

private:
    foundation::StaticArray<uint8, FRAME_HEADER_BYTES + MAX_FRAME_PAYLOAD_BYTES> mFrame{};
    int mDescriptor;
    uint32 mOperation = 0;
    uint64 mRun = 0;
    bool mHasFailed = false;
};

/// Static storage keeps the frames off a small thread stack. One worker runs per process.
struct Buffers final
{
    foundation::StaticArray<uint8, MAX_FRAME_PAYLOAD_BYTES> Request{};
    foundation::StaticArray<uint8, MAX_VALUE_BYTES> Outputs{};
};

void SendHello(const Registry& registry, Channel& inoutChannel) noexcept
{
    const BorrowedView<uint8> payload = inoutChannel.GetPayload();
    for (usize index = 0; index < DIGEST_BYTES; ++index)
    {
        payload[index] = static_cast<uint8>(registry.Digest[index]);
    }
    (void)foundation::TryWriteLittleEndian(static_cast<uint32>(registry.Entries.GetSize()),
                                           {payload.GetDataOrNull() + DIGEST_BYTES, sizeof(uint32)});
    inoutChannel.Send(FrameKind::Hello, 0, 0, DIGEST_BYTES + sizeof(uint32));
}

void Answer(const Registry& registry,
            const FrameHeader& header,
            BorrowedView<const uint8> payload,
            Buffers& inoutBuffers,
            Channel& inoutChannel) noexcept
{
    inoutChannel.Begin(header);
    Event event;
    Status status = Fail(Outcome::Failed, "The host sent a malformed event. Restart the preview.");
    usize outputBytes = 0;
    if (ReadEvent(payload, event) == true)
    {
        event.Run = header.Run;
        outputBytes =
            header.Operation < registry.Entries.GetSize() ? registry.Entries[header.Operation].OutputBytes : 0;
        if (outputBytes <= MAX_VALUE_BYTES)
        {
            Trace trace(inoutChannel);
            ArmOrphanLimit(true);
            status = Evaluate(registry,
                              header.Operation,
                              event,
                              {payload.GetDataOrNull() + EVENT_BYTES, payload.GetSize() - EVENT_BYTES},
                              {inoutBuffers.Outputs.GetData(), outputBytes},
                              trace);
            ArmOrphanLimit(false);
            if (trace.GetDroppedCount() != 0)
            {
                TraceRecord record;
                (void)record.Label.TryAssign("Dropped trace records");
                record.Value = trace.GetDroppedCount();
                record.HasValue = true;
                inoutChannel.Write(record);
            }
        }
    }
    const BorrowedView<uint8> reply = inoutChannel.GetPayload();
    usize size = WriteStatus(status, reply);
    if (status.Code == Outcome::Ready)
    {
        for (usize index = 0; index < outputBytes; ++index)
        {
            reply[size + index] = inoutBuffers.Outputs[index];
        }
        size += outputBytes;
    }
    inoutChannel.Send(FrameKind::Result, header.Operation, header.Run, size);
}
} // namespace

int RunWorker(const Registry& registry) noexcept
{
    const int descriptor = ClaimOutput();
    if (descriptor < 0)
    {
        return EXIT_PIPE_FAILED;
    }
    static Buffers buffers;
    static Channel channel(descriptor);
    SendHello(registry, channel);
    while (channel.HasFailed() == false)
    {
        foundation::StaticArray<uint8, FRAME_HEADER_BYTES> bytes{};
        bool isClosed = false;
        if (ReadAll({bytes.GetData(), bytes.GetSize()}, isClosed) == false)
        {
            return isClosed == true ? EXIT_ORDERLY : EXIT_PIPE_FAILED;
        }
        FrameHeader header;
        if (ReadFrameHeader({bytes.GetData(), bytes.GetSize()}, header) != HeaderStatus::Ready ||
            header.Kind != FrameKind::Evaluate || header.PayloadBytes < EVENT_BYTES)
        {
            return EXIT_PROTOCOL_FAILED;
        }
        if (ReadAll({buffers.Request.GetData(), header.PayloadBytes}, isClosed) == false)
        {
            return EXIT_PIPE_FAILED;
        }
        Answer(registry, header, {buffers.Request.GetData(), header.PayloadBytes}, buffers, channel);
    }
    return EXIT_PIPE_FAILED;
}
} // namespace ludus::runtime::render_callbacks
