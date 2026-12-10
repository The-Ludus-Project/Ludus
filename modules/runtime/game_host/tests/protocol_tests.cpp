// Play-session protocol codec acceptance (design 10, requirement L13).
//
// Exercises the bounded framing + flat-JSON codec: round-trip of typed fields,
// hex id precision, frame length-prefix encode/decode across split reads,
// rejection of oversize frames and malformed JSON, and backlog bounds. A slow
// reader scenario is modeled by feeding bytes incrementally.

#include "internal/protocol_codec.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

using namespace ludus::runtime::game_host::protocol;
using ludus::foundation::Array;

TEST_CASE("command names decode to their protocol v1 kinds", "[protocol]")
{
    struct ExpectedCommand
    {
        std::string_view Name;
        CommandKind Kind;
    };
    const ludus::foundation::StaticArray expectedCommands{
        ExpectedCommand{"Hello", CommandKind::Hello},
        ExpectedCommand{"Status", CommandKind::Status},
        ExpectedCommand{"Load", CommandKind::Load},
        ExpectedCommand{"Pause", CommandKind::Pause},
        ExpectedCommand{"Resume", CommandKind::Resume},
        ExpectedCommand{"Step", CommandKind::Step},
        ExpectedCommand{"Reload", CommandKind::Reload},
        ExpectedCommand{"ReadProperties", CommandKind::ReadProperties},
        ExpectedCommand{"ApplyEdits", CommandKind::ApplyEdits},
        ExpectedCommand{"ReloadAsset", CommandKind::ReloadAsset},
        ExpectedCommand{"Stop", CommandKind::Stop},
        ExpectedCommand{"ScriptDebug", CommandKind::ScriptDebug},
        ExpectedCommand{"AuthorizeDebugger", CommandKind::AuthorizeDebugger},
        ExpectedCommand{"SetFastForward", CommandKind::SetFastForward},
        ExpectedCommand{"Ack", CommandKind::Ack},
    };

    Message message;
    message.SetUint("protocol", 1);
    message.SetHexId("request", 1);
    message.SetHexId("session", 2);
    message.SetHexId("epoch", 1);
    for (const ExpectedCommand& expected : expectedCommands)
    {
        message.SetString("command", expected.Name);
        const DecodedCommand decoded = DecodeCommand(message, 2, 1);
        INFO(expected.Name);
        CHECK(decoded.Status == CommandStatus::Ok);
        CHECK(decoded.Kind == expected.Kind);
        CHECK(CommandKindName(expected.Kind) == expected.Name);
    }

    message.SetString("command", "Unknown");
    CHECK(DecodeCommand(message, 2, 1).Status == CommandStatus::InvalidRequest);
    const DecodedCommand wrongSession = DecodeCommand(message, 1, 1);
    CHECK(wrongSession.Status == CommandStatus::ProtocolError);
    CHECK(wrongSession.RequestId == 1);
    message.SetUint("protocol", 2);
    const DecodedCommand wrongProtocol = DecodeCommand(message, 2, 1);
    CHECK(wrongProtocol.Status == CommandStatus::ProtocolError);
    CHECK(wrongProtocol.RequestId == 0);
}

TEST_CASE("message round-trips typed fields", "[protocol]")
{
    Message m;
    m.SetString("type", "Hello");
    m.SetUint("protocol", kProtocolVersion);
    m.SetHexId("session", 0xDEADBEEF12345678ULL);
    m.SetInt("delta", -42);
    m.SetBool("paused", true);

    const std::string json = m.Serialize();
    Message parsed;
    REQUIRE(Message::Parse(json, parsed));

    std::string type;
    uint64 proto = 0;
    uint64 session = 0;
    int64 delta = 0;
    bool paused = false;
    REQUIRE(parsed.GetString("type", type));
    REQUIRE(type == "Hello");
    REQUIRE(parsed.GetUint("protocol", proto));
    REQUIRE(proto == kProtocolVersion);
    REQUIRE(parsed.GetHexId("session", session));
    REQUIRE(session == 0xDEADBEEF12345678ULL);
    REQUIRE(parsed.GetInt("delta", delta));
    REQUIRE(delta == -42);
    REQUIRE(parsed.GetBool("paused", paused));
    REQUIRE(paused == true);
}

TEST_CASE("hex id survives full 64-bit precision", "[protocol]")
{
    const uint64 id = 0xFFFFFFFFFFFFFFFFULL;
    Message m;
    m.SetHexId("id", id);
    Message parsed;
    REQUIRE(Message::Parse(m.Serialize(), parsed));
    uint64 out = 0;
    REQUIRE(parsed.GetHexId("id", out));
    REQUIRE(out == id);
}

TEST_CASE("type mismatch on read fails cleanly", "[protocol]")
{
    Message m;
    m.SetString("n", "notnumber");
    uint64 out = 0;
    REQUIRE_FALSE(m.GetUint("n", out));
}

TEST_CASE("malformed json is rejected", "[protocol]")
{
    Message parsed;
    REQUIRE_FALSE(Message::Parse("{\"a\":}", parsed));
    REQUIRE_FALSE(Message::Parse("not json", parsed));
    REQUIRE_FALSE(Message::Parse("{\"a\":[1,2]}", parsed)); // nested unsupported
    REQUIRE_FALSE(Message::Parse("{\"a\":null}", parsed));
    REQUIRE(Message::Parse("{}", parsed));
}

TEST_CASE("bounded property records reject nesting and invalid UTF-8", "[protocol][properties]")
{
    Message parsed;
    REQUIRE(Message::Parse(R"({"edits":[{"value":"\u00e9\ud83d\ude00","kind":4}]})", parsed));
    Array<Message> records;
    REQUIRE(parsed.GetRecords("edits", records));
    REQUIRE(records.GetSize() == 1);
    std::string value;
    REQUIRE(records[0].GetString("value", value));
    REQUIRE(value == "é😀");
    REQUIRE(parsed.HasOnly({"edits"}));
    REQUIRE_FALSE(parsed.HasOnly({"other"}));
    REQUIRE_FALSE(Message::Parse(R"({"edits":[{"bad":[{}]}]})", parsed));
    REQUIRE_FALSE(Message::Parse(R"({"edits":[{"bad":{"x":1}}]})", parsed));
    REQUIRE_FALSE(Message::Parse(R"({"edits":[{"value":"\ud800"}]})", parsed));
    REQUIRE_FALSE(Message::Parse(R"({"edits":[{"value":"\udc00"}]})", parsed));
    REQUIRE(Message::Parse(R"({"edits":[{"value":"\u0000"}]})", parsed));
    REQUIRE_FALSE(ValidUtf8(std::string("\0", 1)));
    REQUIRE_FALSE(ValidUtf8(std::string("\xc0\x80", 2)));
    REQUIRE_FALSE(ValidUtf8(std::string("\xed\xa0\x80", 3)));
    REQUIRE_FALSE(ValidUtf8(std::string("\xf4\x90\x80\x80", 4)));
    REQUIRE_FALSE(ValidUtf8(std::string("\xe2\x82", 2)));
    Array<Message> edits(kMaxPropertyBatch + 1);
    Message oversized;
    oversized.SetRecords("edits", edits);
    REQUIRE_FALSE(Message::Parse(oversized.Serialize(), parsed));
}

TEST_CASE("frame encode/decode across split reads", "[protocol]")
{
    Message m;
    m.SetString("type", "Status");
    const std::string payload = m.Serialize();

    Array<ludus::foundation::uint8> frame;
    REQUIRE(EncodeFrame(payload, frame));
    REQUIRE(frame.GetSize() == payload.size() + 4);

    // Feed the frame one byte at a time (slow reader): Next yields nothing until
    // the whole frame has arrived.
    FrameReader reader;
    std::string out;
    for (ludus::foundation::usize i = 0; i + 1 < frame.GetSize(); ++i)
    {
        reader.Append(&frame[i], 1);
        REQUIRE_FALSE(reader.Next(out));
    }
    reader.Append(&frame.GetLast(), 1);
    REQUIRE(reader.Next(out));
    REQUIRE(out == payload);
    REQUIRE_FALSE(reader.Next(out));
    REQUIRE_FALSE(reader.Failed());
}

TEST_CASE("two frames back to back decode in order", "[protocol]")
{
    Message a;
    a.SetString("type", "Pause");
    Message b;
    b.SetString("type", "Resume");
    Array<ludus::foundation::uint8> fa;
    Array<ludus::foundation::uint8> fb;
    REQUIRE(EncodeFrame(a.Serialize(), fa));
    REQUIRE(EncodeFrame(b.Serialize(), fb));

    FrameReader reader;
    reader.Append(fa.GetData(), fa.GetSize());
    reader.Append(fb.GetData(), fb.GetSize());
    std::string out;
    REQUIRE(reader.Next(out));
    REQUIRE(out == a.Serialize());
    REQUIRE(reader.Next(out));
    REQUIRE(out == b.Serialize());
    REQUIRE_FALSE(reader.Next(out));
}

TEST_CASE("oversize frame length is a protocol failure", "[protocol]")
{
    // Hand-craft a length prefix exceeding the control-frame bound.
    Array<ludus::foundation::uint8> bad = {0xFF, 0xFF, 0xFF, 0x7F}; // ~2 GiB
    FrameReader reader;
    reader.Append(bad.GetData(), bad.GetSize());
    std::string out;
    REQUIRE_FALSE(reader.Next(out));
    REQUIRE(reader.Failed());
}

TEST_CASE("payload above frame bound cannot be encoded", "[protocol]")
{
    const std::string huge(kMaxControlFrameBytes + 1, 'x');
    Array<ludus::foundation::uint8> frame;
    REQUIRE_FALSE(EncodeFrame(huge, frame));
}

TEST_CASE("integer bounds and JSON ambiguity are rejected", "[protocol]")
{
    Message parsed;
    uint64 unsignedValue = 0;
    int64 signedValue = 0;
    REQUIRE(Message::Parse("{\"n\":18446744073709551615}", parsed));
    REQUIRE(parsed.GetUint("n", unsignedValue));
    REQUIRE(unsignedValue == ~uint64{0});
    REQUIRE(Message::Parse("{\"n\":18446744073709551616}", parsed));
    REQUIRE_FALSE(parsed.GetUint("n", unsignedValue));
    REQUIRE(Message::Parse("{\"n\":-9223372036854775808}", parsed));
    REQUIRE(parsed.GetInt("n", signedValue));
    REQUIRE(signedValue == -int64{9223372036854775807} - 1);
    REQUIRE(Message::Parse("{\"n\":9223372036854775808}", parsed));
    REQUIRE_FALSE(parsed.GetInt("n", signedValue));
    REQUIRE(Message::Parse("{\"n\":-9223372036854775809}", parsed));
    REQUIRE_FALSE(parsed.GetInt("n", signedValue));
    REQUIRE_FALSE(Message::Parse("{\"n\":01}", parsed));
    REQUIRE_FALSE(Message::Parse("{\"n\":1,\"n\":2}", parsed));
    REQUIRE_FALSE(Message::Parse("{\"n\":\"a\nb\"}", parsed));
}
TEST_CASE("field update and control escaping round trip", "[protocol]")
{
    Message value;
    value.SetUint("n", 1);
    value.SetUint("n", 2);
    value.SetString("text", std::string_view("a\0b", 3));
    Message parsed;
    REQUIRE(Message::Parse(value.Serialize(), parsed));
    uint64 n = 0;
    std::string text;
    REQUIRE(parsed.GetUint("n", n));
    REQUIRE(n == 2);
    REQUIRE(parsed.GetString("text", text));
    REQUIRE(text == std::string("a\0b", 3));
}

TEST_CASE("frame prefixes retain their explicit little endian byte format", "[protocol][primitive]")
{
    Array<ludus::foundation::uint8> frame;
    REQUIRE(EncodeFrame("A", frame));
    REQUIRE(frame == Array<ludus::foundation::uint8>{1, 0, 0, 0, 'A'});
}

TEST_CASE("queue size overflow is rejected before accessing incoming bytes", "[protocol][primitive]")
{
    FrameReader reader;
    const ludus::foundation::uint8 byte = 0;
    reader.Append(&byte, 1);
    reader.Append(&byte, ~usize{0});
    REQUIRE(reader.Failed());
    std::string out = "unchanged";
    REQUIRE_FALSE(reader.Next(out));
    REQUIRE(out == "unchanged");
}

TEST_CASE("queue size admits its exact limit and rejects one extra byte", "[protocol][primitive]")
{
    FrameReader reader;
    const Array<ludus::foundation::uint8> bytes(kMaxCommandQueueBytes, 0);
    reader.Append(bytes.GetData(), bytes.GetSize());
    REQUIRE_FALSE(reader.Failed());
    reader.Append(bytes.GetData(), 1);
    REQUIRE(reader.Failed());
}
