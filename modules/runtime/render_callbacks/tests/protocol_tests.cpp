#include <ludus/runtime/render_callbacks/protocol.hpp>
#include <ludus/runtime/render_callbacks/value_codec.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::runtime::render_callbacks;
using ludus::foundation::float32;
using ludus::foundation::int16;
using ludus::foundation::StaticArray;
using ludus::runtime::variables::Sequence;

constexpr usize CAPACITY = 3;

/// Same shape as a generated record with a flag, a vector and a bounded array.
struct Sample final
{
    bool IsEnabled = false;
    StaticArray<float32, 2> Field1{};
    Sequence<int16, CAPACITY> Field2;

    template <typename Self, typename Codec>
    [[nodiscard]] static bool Visit(Self& inoutSelf, Codec& inoutCodec) noexcept
    {
        return inoutCodec.Transfer(inoutSelf.IsEnabled) == true && inoutCodec.Transfer(inoutSelf.Field1) == true &&
               inoutCodec.Transfer(inoutSelf.Field2) == true;
    }
};

constexpr usize SAMPLE_BYTES = 1 + 2 * sizeof(float32) + sizeof(uint32) + CAPACITY * sizeof(int16);
constexpr usize COUNT_OFFSET = 1 + 2 * sizeof(float32);
using SampleBytes = StaticArray<uint8, SAMPLE_BYTES>;

constexpr LayoutNode LAYOUT[] = {
    {LayoutKind::Record, 3},
    {LayoutKind::Boolean, 0},
    {LayoutKind::Vector, 2},
    {LayoutKind::Float32, 0},
    {LayoutKind::Array, CAPACITY},
    {LayoutKind::Int16, 0},
};

Sample MakeSample()
{
    Sample sample;
    sample.IsEnabled = true;
    sample.Field1[0] = 1.5F;
    sample.Field1[1] = -2.0F;
    sample.Field2.Count = 2;
    sample.Field2.Elements[0] = -7;
    sample.Field2.Elements[1] = 9;
    // Unused elements must not reach the packed bytes.
    sample.Field2.Elements[2] = 99;
    return sample;
}

BorrowedView<const uint8> View(const SampleBytes& bytes)
{
    return {bytes.GetData(), bytes.GetSize()};
}
} // namespace

TEST_CASE("Packed values round trip with canonical unused elements")
{
    SampleBytes bytes{};
    ValueWriter writer({bytes.GetData(), bytes.GetSize()});
    REQUIRE(writer.Transfer(MakeSample()) == true);
    REQUIRE(writer.IsComplete() == true);
    REQUIRE(IsValidValue(LAYOUT, View(bytes)) == true);
    REQUIRE(bytes[SAMPLE_BYTES - 1] == 0);

    Sample decoded;
    ValueReader reader(View(bytes));
    REQUIRE(reader.Transfer(decoded) == true);
    REQUIRE(reader.IsComplete() == true);
    REQUIRE(decoded.IsEnabled == true);
    REQUIRE(decoded.Field1[1] == -2.0F);
    REQUIRE(decoded.Field2.Count == 2);
    REQUIRE(decoded.Field2.Elements[0] == -7);
}

TEST_CASE("The host rejects malformed worker values")
{
    SampleBytes bytes{};
    ValueWriter writer({bytes.GetData(), bytes.GetSize()});
    REQUIRE(writer.Transfer(MakeSample()) == true);

    SECTION("boolean")
    {
        bytes[0] = 2;
    }
    SECTION("count above capacity")
    {
        bytes[COUNT_OFFSET] = CAPACITY + 1;
    }
    SECTION("nonzero unused element")
    {
        bytes[SAMPLE_BYTES - 1] = 1;
    }
    SECTION("nonfinite number")
    {
        ValueWriter overwrite({bytes.GetData() + 1, sizeof(uint32)});
        REQUIRE(overwrite.Transfer(uint32{0x7f800000U}) == true);
    }
    REQUIRE(IsValidValue(LAYOUT, View(bytes)) == false);
}

TEST_CASE("Values of the wrong size and incomplete layouts fail")
{
    const SampleBytes bytes{};
    REQUIRE(IsValidValue(LAYOUT, View(bytes)) == true);
    REQUIRE(IsValidValue(LAYOUT, {bytes.GetData(), SAMPLE_BYTES - 1}) == false);
    REQUIRE(IsValidValue({LAYOUT, 2}, View(bytes)) == false);
    REQUIRE(IsValidValue({}, View(bytes)) == false);
}

TEST_CASE("The writer rejects nonfinite numbers and excess elements")
{
    SampleBytes bytes{};
    Sample sample = MakeSample();
    SECTION("nonfinite")
    {
        sample.Field1[0] = std::numeric_limits<float32>::quiet_NaN();
    }
    SECTION("count")
    {
        sample.Field2.Count = CAPACITY + 1;
    }
    ValueWriter writer({bytes.GetData(), bytes.GetSize()});
    REQUIRE(writer.Transfer(sample) == false);
    REQUIRE(writer.IsComplete() == false);
}

TEST_CASE("Frame headers reject foreign and oversized frames")
{
    StaticArray<uint8, FRAME_HEADER_BYTES> bytes{};
    const BorrowedView<uint8> storage{bytes.GetData(), bytes.GetSize()};
    const FrameHeader header = { .Kind = FrameKind::Result, .Operation = 3, .PayloadBytes = 12, .Run = 77 };
    REQUIRE(WriteFrameHeader(header, storage) == true);

    FrameHeader decoded;
    REQUIRE(ReadFrameHeader(storage, decoded) == HeaderStatus::Ready);
    REQUIRE(decoded.Kind == FrameKind::Result);
    REQUIRE(decoded.Operation == 3);
    REQUIRE(decoded.PayloadBytes == 12);
    REQUIRE(decoded.Run == 77);
    REQUIRE(ReadFrameHeader({bytes.GetData(), FRAME_HEADER_BYTES - 1}, decoded) == HeaderStatus::Incomplete);

    bytes[0] = 0;
    REQUIRE(ReadFrameHeader(storage, decoded) == HeaderStatus::Invalid);
    const FrameHeader oversized = { .PayloadBytes = static_cast<uint32>(MAX_FRAME_PAYLOAD_BYTES + 1) };
    REQUIRE(WriteFrameHeader(oversized, storage) == false);
}

TEST_CASE("Events, statuses and traces round trip")
{
    StaticArray<uint8, MAX_FRAME_PAYLOAD_BYTES> bytes{};
    const BorrowedView<uint8> storage{bytes.GetData(), bytes.GetSize()};

    const Event event = { .Why = ludus::runtime::variables::Reason::Render, .Frame = 4, .View = 1, .Render = 2 };
    Event decodedEvent;
    REQUIRE(WriteEvent(event, storage) == true);
    REQUIRE(ReadEvent(storage, decodedEvent) == true);
    REQUIRE(decodedEvent.Why == event.Why);
    REQUIRE(decodedEvent.Render == 2);

    const Status status = Fail(Outcome::Unresolved, "Add samples.", "callback.cpp", 41);
    const usize statusBytes = WriteStatus(status, storage);
    REQUIRE(statusBytes != 0);
    Status decodedStatus;
    REQUIRE(ReadStatus({bytes.GetData(), statusBytes}, decodedStatus) == statusBytes);
    REQUIRE(decodedStatus.Code == Outcome::Unresolved);
    REQUIRE(decodedStatus.Message.GetView() == "Add samples.");
    REQUIRE(decodedStatus.File.GetView() == "callback.cpp");
    REQUIRE(decodedStatus.Line == 41);
    REQUIRE(ReadStatus({bytes.GetData(), statusBytes - 1}, decodedStatus) == 0);

    TraceRecord record;
    REQUIRE(record.Label.TryAssign("residual") == ludus::foundation::StringStatus::Ok);
    record.Value = 0.25;
    record.HasValue = true;
    record.Line = 9;
    const usize traceBytes = WriteTraceRecord(record, storage);
    TraceRecord decodedRecord;
    REQUIRE(ReadTraceRecord({bytes.GetData(), traceBytes}, decodedRecord) == true);
    REQUIRE(decodedRecord.Label.GetView() == "residual");
    REQUIRE(decodedRecord.Value == 0.25);
    REQUIRE(ReadTraceRecord({bytes.GetData(), traceBytes + 1}, decodedRecord) == false);
}

TEST_CASE("A failure records its caller and never reports Ready")
{
    const uint32 line = static_cast<uint32>(__LINE__) + 1;
    const Status status = Fail(Outcome::Ready, "Broken.");
    REQUIRE(status.Code == Outcome::Failed);
    REQUIRE(status.Line == line);
    REQUIRE(status.File.GetView().ends_with("protocol_tests.cpp") == true);
}
