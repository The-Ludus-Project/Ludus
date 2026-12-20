// Crash diagnostics postprocessor: decoding frozen evidence, allowlist, redaction and limits.
//
// Fixtures build the bytes an external crash handler copies out of a suspended process, using the published reader
// layouts. The final serialized manifest is inspected as a report recipient would see it. All data is synthetic.

#include "internal/crash_diagnostics.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/level.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string_view>

namespace
{
namespace cd = ludus::editor::crash_diagnostics;
namespace diagnostics = ludus::foundation::diagnostics;
namespace logging = ludus::foundation::logging;
using ludus::foundation::BorrowedView;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr usize RING_BYTES = logging::BREADCRUMB_SLOT_COUNT * logging::BREADCRUMB_SLOT_SIZE;
constexpr uint64 START_TICKS = 5000000000u;
constexpr uint64 START_UNIX_MICROSECONDS = 1767225600000000u;
constexpr uint64 TICKS_PER_MILLISECOND = 1000000u;
constexpr usize REPORT_CAPACITY = 2048u;

using PacketBytes = ludus::foundation::StaticArray<uint8, diagnostics::FATAL_PACKET_SIZE>;
using RingBytes = ludus::foundation::StaticArray<uint8, RING_BYTES>;
using ReportText = ludus::foundation::StaticString<REPORT_CAPACITY>;

struct Crumb
{
    uint64 Sequence = 0;
    std::string_view Category = "Editor";
    logging::LogLevel Level = logging::LogLevel::Info;
    std::string_view Message;
    uint64 Generation = 2;
};

template <typename ValueType>
void Put(BorrowedView<uint8> bytes, usize offset, ValueType value)
{
    REQUIRE(ludus::foundation::TryWriteLittleEndian(
                value,
                BorrowedView<uint8>(bytes.GetDataOrNull() + offset, sizeof(ValueType))) == true);
}

void PutText(BorrowedView<uint8> bytes, usize offset, std::string_view text)
{
    std::memcpy(bytes.GetDataOrNull() + offset, text.data(), text.size());
}

void MakePacket(PacketBytes& outPacket,
                std::string_view minimal,
                std::string_view complete,
                bool isCompleteReady,
                uint32 version = diagnostics::FATAL_PACKET_VERSION)
{
    outPacket = PacketBytes{};
    const BorrowedView<uint8> bytes(outPacket.GetData(), outPacket.GetSize());
    Put(bytes, diagnostics::FATAL_PACKET_MAGIC_OFFSET, diagnostics::FATAL_PACKET_MAGIC);
    Put(bytes, diagnostics::FATAL_PACKET_VERSION_OFFSET, version);
    if (minimal.empty() == false)
    {
        outPacket[diagnostics::FATAL_PACKET_MINIMAL_READY_OFFSET] = 1;
        Put(bytes, diagnostics::FATAL_PACKET_MINIMAL_SIZE_OFFSET, static_cast<uint32>(minimal.size()));
        PutText(bytes, diagnostics::FATAL_PACKET_MINIMAL_TEXT_OFFSET, minimal);
    }
    if (complete.empty() == false)
    {
        outPacket[diagnostics::FATAL_PACKET_COMPLETE_READY_OFFSET] = isCompleteReady == true ? 1 : 0;
        Put(bytes, diagnostics::FATAL_PACKET_COMPLETE_SIZE_OFFSET, static_cast<uint32>(complete.size()));
        PutText(bytes, diagnostics::FATAL_PACKET_COMPLETE_TEXT_OFFSET, complete);
    }
}

void MakeRing(RingBytes& outRing, BorrowedView<const Crumb> crumbs)
{
    outRing = RingBytes{};
    const BorrowedView<uint8> bytes(outRing.GetData(), outRing.GetSize());
    REQUIRE(crumbs.GetSize() <= logging::BREADCRUMB_SLOT_COUNT);
    for (usize i = 0; i < crumbs.GetSize(); ++i)
    {
        const Crumb& crumb = crumbs[i];
        const usize base = i * logging::BREADCRUMB_SLOT_SIZE;
        const std::string_view message = crumb.Message.substr(0, logging::BREADCRUMB_MESSAGE_CAPACITY);
        Put(bytes, base + logging::BREADCRUMB_GENERATION_OFFSET, crumb.Generation);
        Put(bytes, base + logging::BREADCRUMB_SEQUENCE_OFFSET, crumb.Sequence);
        Put(bytes, base + logging::BREADCRUMB_TICKS_OFFSET, START_TICKS + crumb.Sequence * TICKS_PER_MILLISECOND);
        Put(bytes, base + logging::BREADCRUMB_CATEGORY_OFFSET, logging::HashLogCategory(crumb.Category));
        outRing[base + logging::BREADCRUMB_LEVEL_OFFSET] = static_cast<uint8>(crumb.Level);
        Put(bytes, base + logging::BREADCRUMB_MESSAGE_SIZE_OFFSET, static_cast<uint16>(message.size()));
        PutText(bytes, base + logging::BREADCRUMB_MESSAGE_OFFSET, message);
    }
}

constexpr std::string_view SITE_LINE =
    "[LUDUS:REQUIRE] thread=4242 site=apps/editor/src/tool_process.cpp:321 expression=result.IsValid()";

void MakeReport(ReportText& outText, std::string_view message, std::string_view site = SITE_LINE)
{
    outText.Clear();
    REQUIRE(outText.TryAppend("[LUDUS assertion report v1] revision=0123abcd flavor=Development asserts=1 "
                              "policy-version=1 check-break=0\n") == ludus::foundation::StringStatus::Ok);
    REQUIRE(outText.TryAppend(site) == ludus::foundation::StringStatus::Ok);
    REQUIRE(outText.TryAppend("\nfunction=HandleResult\ncapture=stack-unavailable,artifact-id-unavailable; "
                              "delivery=nonblocking-best-effort\nmessage=") == ludus::foundation::StringStatus::Ok);
    REQUIRE(outText.TryAppend(message) == ludus::foundation::StringStatus::Ok);
    REQUIRE(outText.TryAppend("\n") == ludus::foundation::StringStatus::Ok);
}

cd::Locator MakeLocator()
{
    cd::Locator locator;
    locator.StartTicks = START_TICKS;
    locator.StartUnixMicroseconds = START_UNIX_MICROSECONDS;
    REQUIRE(locator.Component.TryAssign("editor") == ludus::foundation::StringStatus::Ok);
    REQUIRE(locator.Revision.TryAssign("0123abcd") == ludus::foundation::StringStatus::Ok);
    REQUIRE(locator.Flavor.TryAssign("Development") == ludus::foundation::StringStatus::Ok);
    return locator;
}

// Holds the frozen bytes the decoded views refer to, and the serialized manifest.
struct Fixture
{
    PacketBytes Packet{};
    RingBytes Ring{};
    ReportText Report;
    cd::CrashEvidence Evidence;
    ludus::foundation::StaticArray<char, cd::MAX_MANIFEST_BYTES> Manifest{};
    usize ManifestSize = 0;

    void DecodeAssertion(std::string_view message)
    {
        MakeReport(Report, message);
        MakePacket(Packet, SITE_LINE, Report.GetView(), true);
        cd::DecodeFatalPacket(BorrowedView<const uint8>(Packet.GetData(), Packet.GetSize()), Evidence.Assertion);
    }
    void DecodeOrdinaryCrash()
    {
        MakePacket(Packet, {}, {}, false);
        cd::DecodeFatalPacket(BorrowedView<const uint8>(Packet.GetData(), Packet.GetSize()), Evidence.Assertion);
    }
    void DecodeCrumbs(BorrowedView<const Crumb> crumbs)
    {
        MakeRing(Ring, crumbs);
        cd::DecodeBreadcrumbs(BorrowedView<const uint8>(Ring.GetData(), Ring.GetSize()), Evidence.Breadcrumbs);
    }
    std::string_view Write()
    {
        Evidence.HasLocator = true;
        Evidence.ProcessLocator = MakeLocator();
        REQUIRE(cd::WriteManifest(Evidence, Manifest, ManifestSize) == true);
        REQUIRE(ManifestSize <= cd::MAX_MANIFEST_BYTES);
        return {Manifest.GetData(), ManifestSize};
    }
};

bool Contains(std::string_view text, std::string_view part)
{
    return text.find(part) != std::string_view::npos;
}

LUDUS_DEFINE_LOG_CATEGORY(LOG_TEST_OPERATION, "Editor.Operation");

// Text that must never reach a recipient in the inference fixture: a synthetic private project label and workspace.
constexpr usize PRIVATE_FRAGMENT_COUNT = 6;
constexpr ludus::foundation::StaticArray<std::string_view, PRIVATE_FRAGMENT_COUNT> PRIVATE_FRAGMENTS{
    "Kestrel",
    "kestrel",
    "Vale",
    "synthetic-researcher",
    "Studio",
    "/Users",
};
} // namespace

TEST_CASE("Locator encoding round-trips and rejects other layouts", "[editor][crash]")
{
    cd::Locator locator = MakeLocator();
    locator.FatalPacketAddress = 0x1000u;
    locator.FatalPacketSize = diagnostics::FATAL_PACKET_SIZE;
    locator.BreadcrumbAddress = 0x2000u;
    locator.BreadcrumbSize = RING_BYTES;
    locator.IsSourceModified = true;
    cd::LocatorBytes bytes{};
    cd::EncodeLocator(locator, bytes);
    cd::Locator decoded;
    REQUIRE(cd::DecodeLocator(BorrowedView<const uint8>(bytes.GetData(), bytes.GetSize()), decoded) == true);
    CHECK(decoded.FatalPacketAddress == locator.FatalPacketAddress);
    CHECK(decoded.BreadcrumbSize == RING_BYTES);
    CHECK(decoded.StartUnixMicroseconds == START_UNIX_MICROSECONDS);
    CHECK(decoded.IsSourceModified == true);
    CHECK(decoded.Revision.GetView() == "0123abcd");

    cd::Locator unchanged;
    CHECK(cd::DecodeLocator(BorrowedView<const uint8>(bytes.GetData(), bytes.GetSize() - 1), unchanged) == false);
    bytes[0] = static_cast<uint8>(bytes[0] ^ 1u);
    CHECK(cd::DecodeLocator(BorrowedView<const uint8>(bytes.GetData(), bytes.GetSize()), unchanged) == false);
    CHECK(unchanged.FatalPacketAddress == 0);
}

TEST_CASE("A controlled assertion keeps kind, expression, site, message and build identity", "[editor][crash]")
{
    Fixture fixture;
    fixture.DecodeAssertion("result handle was released twice");
    const Crumb crumbs[] = {
    {
        .Sequence = 10,
        .Category = "Editor",
        .Level = logging::LogLevel::Warning,
        .Message = "could not persist removed recent project",
    }};
    fixture.DecodeCrumbs(crumbs);
    const std::string_view manifest = fixture.Write();

    CHECK(fixture.Evidence.Assertion.State == cd::EvidenceState::Available);
    CHECK(Contains(manifest, R"("format":"ludus.crash-diagnostics","version":1)"));
    CHECK(Contains(manifest, R"("build":{"state":"available","component":"editor","revision":"0123abcd")"));
    CHECK(Contains(manifest,
                   R"("assertion":{"state":"available","kind":"REQUIRE","thread":4242,)"
                   R"("file":"apps/editor/src/tool_process.cpp","line":321,)"
                   R"json("expression":"result.IsValid()","function":"HandleResult",)json"
                   R"("message":"result handle was released twice","truncated":[],"redactions":0})"));
    CHECK(Contains(manifest, R"("level":"warning","category":"Editor","text":"omitted")"));
    CHECK(Contains(manifest, R"("unix_ms":1767225600010)"));
}

TEST_CASE("A native fault outside the assertion path marks assertion context unavailable", "[editor][crash]")
{
    Fixture fixture;
    fixture.DecodeOrdinaryCrash();
    const Crumb crumbs[] = {
        { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=build attempt=2 phase=started" },
        { .Sequence = 2, .Category = "Editor.Operation", .Message = "operation=build attempt=2 phase=progress" },
    };
    fixture.DecodeCrumbs(crumbs);
    const std::string_view manifest = fixture.Write();

    CHECK(Contains(manifest, R"("assertion":{"state":"unavailable","reason":"no-assertion"})"));
    CHECK(Contains(manifest, R"("breadcrumbs":{"state":"available","retained":2,)"));
    CHECK(Contains(manifest, R"("category":"Editor.Operation","operation":"build","attempt":2,"phase":"progress")"));
    CHECK(Contains(manifest,
                   R"("attribution":{"state":"unavailable","phases":[],"other_attempts":[],)"
                   R"("missing":["assertion"]})"));
}

TEST_CASE("An interrupted assertion keeps its committed site", "[editor][crash]")
{
    Fixture fixture;
    MakeReport(fixture.Report, "never committed");
    MakePacket(fixture.Packet, SITE_LINE, fixture.Report.GetView(), false);
    cd::DecodeFatalPacket(BorrowedView<const uint8>(fixture.Packet.GetData(), fixture.Packet.GetSize()),
                          fixture.Evidence.Assertion);
    fixture.DecodeCrumbs({});
    const std::string_view manifest = fixture.Write();

    CHECK(fixture.Evidence.Assertion.State == cd::EvidenceState::Partial);
    CHECK(Contains(manifest, R"("assertion":{"state":"partial","reason":"interrupted","kind":"REQUIRE")"));
    CHECK(Contains(manifest, R"json("expression":"result.IsValid()")json"));
    CHECK(Contains(manifest, "never committed") == false);
    CHECK(Contains(manifest, R"("breadcrumbs":{"state":"empty")"));
}

TEST_CASE("Missing and malformed evidence is reported, never guessed", "[editor][crash]")
{
    cd::AssertionRecord record;
    cd::DecodeFatalPacket({}, record);
    CHECK(record.State == cd::EvidenceState::Unavailable);
    CHECK(record.Reason == "uncaptured");

    PacketBytes packet{};
    MakePacket(packet, SITE_LINE, {}, false, diagnostics::FATAL_PACKET_VERSION + 1);
    cd::DecodeFatalPacket(BorrowedView<const uint8>(packet.GetData(), packet.GetSize()), record);
    CHECK(record.Reason == "layout-mismatch");

    MakePacket(packet, SITE_LINE, {}, false);
    const BorrowedView<uint8> bytes(packet.GetData(), packet.GetSize());
    Put(bytes, diagnostics::FATAL_PACKET_MINIMAL_SIZE_OFFSET, static_cast<uint32>(diagnostics::FATAL_PACKET_SIZE));
    cd::DecodeFatalPacket(BorrowedView<const uint8>(packet.GetData(), packet.GetSize()), record);
    CHECK(record.Reason == "layout-mismatch");

    MakePacket(packet, "garbage site line", {}, false);
    cd::DecodeFatalPacket(BorrowedView<const uint8>(packet.GetData(), packet.GetSize()), record);
    CHECK(record.Reason == "unreadable");

    cd::BreadcrumbWindow window;
    cd::DecodeBreadcrumbs({}, window);
    CHECK(window.Reason == "uncaptured");
    RingBytes ring{};
    cd::DecodeBreadcrumbs(BorrowedView<const uint8>(ring.GetData(), RING_BYTES - 1), window);
    CHECK(window.Reason == "layout-mismatch");

    cd::CrashEvidence evidence;
    ludus::foundation::StaticArray<char, cd::MAX_MANIFEST_BYTES - 1> tooSmall{};
    usize size = 0;
    CHECK(cd::WriteManifest(evidence, tooSmall, size) == false);
}

TEST_CASE("Interrupted breadcrumb writes are skipped and counted", "[editor][crash]")
{
    Fixture fixture;
    fixture.DecodeOrdinaryCrash();
    const Crumb crumbs[] = {
        { .Sequence = 1, .Message = "first" },
        { .Sequence = 2, .Message = "torn", .Generation = 3 },
        { .Sequence = 3, .Message = "third" },
    };
    fixture.DecodeCrumbs(crumbs);
    const std::string_view manifest = fixture.Write();
    CHECK(Contains(manifest,
                   R"("breadcrumbs":{"state":"partial","reason":"interrupted","retained":2,)"
                   R"("omitted_by_limit":0,"omitted_by_size":0,"interrupted":1,"omitted_text":2)"));
}

TEST_CASE("Oversized, invalid and sensitive input stays bounded and redacted", "[editor][crash]")
{
    Fixture fixture;
    ludus::foundation::StaticString<REPORT_CAPACITY> message;
    REQUIRE(message.TryAppend("bad byte \xFF path=/home/someone/project/scene.json url https://host.example/x "
                              "mail someone@example.org quoted \"Private Name\" ") ==
            ludus::foundation::StringStatus::Ok);
    constexpr usize FILLER_BYTES = 1200;
    for (usize i = 0; i < FILLER_BYTES; ++i)
    {
        REQUIRE(message.TryAppend("x") == ludus::foundation::StringStatus::Ok);
    }
    fixture.DecodeAssertion(message.GetView());
    fixture.DecodeCrumbs({});
    const std::string_view manifest = fixture.Write();

    CHECK(Contains(manifest,
                   "bad byte \xEF\xBF\xBD"
                   R"( path=<path> url <url> mail <email> quoted \"<redacted>\" xxx)"));
    CHECK(Contains(manifest, R"("truncated":["message"],"redactions":4)"));
    CHECK(Contains(manifest, "someone") == false);
    CHECK(Contains(manifest, "Private Name") == false);
    const usize messageStart = manifest.find(R"("message":")");
    const usize messageEnd = manifest.find(R"(","truncated")");
    REQUIRE(messageStart != std::string_view::npos);
    REQUIRE(messageEnd != std::string_view::npos);
    // The JSON form adds the key and two escaped quotes to at most MAX_MESSAGE_BYTES of message.
    constexpr usize JSON_OVERHEAD_BYTES = 32;
    CHECK(messageEnd - messageStart <= cd::MAX_MESSAGE_BYTES + JSON_OVERHEAD_BYTES);

    // An absolute source path from a build without prefix mapping keeps only its file name.
    MakeReport(fixture.Report,
               "m",
               "[LUDUS:FATAL] thread=1 site=/Users/someone/Ludus/apps/x.cpp:7 expression=<unconditional>");
    MakePacket(fixture.Packet,
               "[LUDUS:FATAL] thread=1 site=/Users/someone/Ludus/apps/x.cpp:7 expression=<unconditional>",
               fixture.Report.GetView(),
               true);
    cd::DecodeFatalPacket(BorrowedView<const uint8>(fixture.Packet.GetData(), fixture.Packet.GetSize()),
                          fixture.Evidence.Assertion);
    const std::string_view reduced = fixture.Write();
    CHECK(Contains(reduced, R"("kind":"FATAL","thread":1,"file":"x.cpp","line":7,"expression":"<unconditional>")"));
    CHECK(Contains(reduced, "someone") == false);
}

TEST_CASE("The newest breadcrumbs are retained and older ones counted", "[editor][crash]")
{
    Fixture fixture;
    fixture.DecodeOrdinaryCrash();
    constexpr usize CRUMB_COUNT = cd::MAX_BREADCRUMBS + 8;
    ludus::foundation::StaticArray<Crumb, CRUMB_COUNT> crumbs{};
    for (usize i = 0; i < CRUMB_COUNT; ++i)
    {
        // Slot order differs from sequence order, as in a wrapped ring.
        crumbs[i].Sequence = (i * 7u) % CRUMB_COUNT + 1u;
        crumbs[i].Message = "x";
    }
    fixture.DecodeCrumbs(crumbs);
    REQUIRE(fixture.Evidence.Breadcrumbs.Count == cd::MAX_BREADCRUMBS);
    CHECK(fixture.Evidence.Breadcrumbs.Records[0].Sequence == CRUMB_COUNT - cd::MAX_BREADCRUMBS + 1);
    CHECK(fixture.Evidence.Breadcrumbs.Records[cd::MAX_BREADCRUMBS - 1].Sequence == CRUMB_COUNT);
    const std::string_view manifest = fixture.Write();
    CHECK(Contains(manifest, R"("state":"partial","reason":"count-limit","retained":32,"omitted_by_limit":8)"));
}

// Issue 2103: what a recipient can infer from combined crash diagnostics.
TEST_CASE("Combined records cannot reconstruct private project context", "[editor][crash][privacy]")
{
    Fixture fixture;
    // No single record holds the label "Kestrel Vale" or the workspace path; together they would.
    fixture.DecodeAssertion("operation=build attempt=3 lost output for 'Vale' in /Users/synthetic-researcher/Studio");
    const Crumb crumbs[] = {
        {
            .Sequence = 1,
            .Category = "Editor.Operation",
            .Message = "operation=build attempt=3 phase=started: Kestrel",
        },
        {
            .Sequence = 2,
            .Category = "Editor",
            .Level = logging::LogLevel::Warning,
            .Message = "workspace /Users/synthetic-researcher/Stu",
        },
        {
            .Sequence = 3,
            .Category = "Editor",
            .Level = logging::LogLevel::Warning,
            .Message = "dio/kestrel-vale opened",
        },
        { .Sequence = 4, .Category = "Editor.Operation", .Message = "operation=build attempt=3 phase=progress" },
    };
    fixture.DecodeCrumbs(crumbs);
    const std::string_view manifest = fixture.Write();

    for (const std::string_view& fragment : PRIVATE_FRAGMENTS)
    {
        INFO(fragment);
        CHECK(Contains(manifest, fragment) == false);
    }
    // The operation, failure site and build identity that the report exists for survive.
    CHECK(Contains(manifest, R"("revision":"0123abcd")"));
    CHECK(Contains(manifest, R"("file":"apps/editor/src/tool_process.cpp","line":321)"));
    CHECK(Contains(manifest, R"("message":"operation=build attempt=3 lost output for '<redacted>' in <path>")"));
    CHECK(Contains(manifest, R"("operation":"build","attempt":3,"phase":"started","text":"omitted")"));
    CHECK(Contains(manifest,
                   R"("attribution":{"state":"available","operation":"build","attempt":3,)"
                   R"("phases":["started","progress"])"));

    // Control: an ordinary crash with the same operation keeps useful breadcrumbs.
    Fixture control;
    control.DecodeOrdinaryCrash();
    const Crumb ordinary[] = {
        { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=build attempt=3 phase=started" },
        { .Sequence = 2, .Category = "Editor.Operation", .Message = "operation=build attempt=3 phase=failed" },
    };
    control.DecodeCrumbs(ordinary);
    const std::string_view controlManifest = control.Write();
    CHECK(Contains(controlManifest, R"("operation":"build","attempt":3,"phase":"failed","text":"none")"));
    CHECK(Contains(controlManifest, R"("omitted_text":0)"));
}

// Issue 2103: breadcrumb attribution when two attempts of one operation overlap.
TEST_CASE("Interleaved attempts attribute the assertion to the asserted attempt", "[editor][crash][attribution]")
{
    Fixture fixture;
    fixture.DecodeAssertion("operation=build attempt=8 result arrived after cancellation");
    const Crumb crumbs[] = {
        { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=build attempt=7 phase=started" },
        { .Sequence = 2, .Category = "Editor.Operation", .Message = "operation=build attempt=8 phase=started" },
        {
            .Sequence = 3,
            .Category = "Editor.Operation",
            .Message = "operation=build attempt=7 phase=progress Compiling shaders",
        },
        {
            .Sequence = 4,
            .Category = "Editor.Operation",
            .Message = "operation=build attempt=8 phase=progress Compiling shaders",
        },
        { .Sequence = 5, .Category = "Editor.Operation", .Message = "operation=build attempt=7 phase=finished" },
    };
    fixture.DecodeCrumbs(crumbs);
    const std::string_view manifest = fixture.Write();
    CHECK(Contains(manifest,
                   R"("attribution":{"state":"available","operation":"build","attempt":8,)"
                   R"("phases":["started","progress"],"other_attempts":[7],"missing":[]})"));
    // The same rendered status text appears in both attempts; only structured fields distinguish them.
    CHECK(Contains(manifest, "Compiling shaders") == false);
    CHECK(Contains(manifest, R"("attempt":7,"phase":"finished")"));

    // Control: the retained window no longer contains the asserted attempt.
    Fixture truncated;
    truncated.DecodeAssertion("operation=build attempt=8 result arrived after cancellation");
    constexpr usize LATER_RECORDS = cd::MAX_BREADCRUMBS;
    ludus::foundation::StaticArray<Crumb, LATER_RECORDS + 2> window{};
    window[0] = { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=build attempt=8 phase=started" };
    window[1] =
    {
        .Sequence = 2,
        .Category = "Editor.Operation",
        .Message = "operation=build attempt=8 phase=progress",
    };
    for (usize i = 0; i < LATER_RECORDS; ++i)
    {
        window[i + 2] =
        {
            .Sequence = 3 + i,
            .Category = "Editor.Operation",
            .Message = "operation=build attempt=7 phase=progress",
        };
    }
    truncated.DecodeCrumbs(window);
    const std::string_view truncatedManifest = truncated.Write();
    CHECK(Contains(truncatedManifest, R"("assertion":{"state":"available","kind":"REQUIRE")"));
    CHECK(Contains(truncatedManifest, R"("omitted_by_limit":2)"));
    CHECK(Contains(truncatedManifest,
                   R"("attribution":{"state":"unavailable","operation":"build","attempt":8,)"
                   R"("phases":[],"other_attempts":[7],"missing":["attempt-breadcrumbs"]})"));
}

// Issue 2103: what the bounded evidence answers for triage.
TEST_CASE("A capped report shows that the reproduction phase is missing", "[editor][crash][triage]")
{
    // Known sequence: attempt 5 of project_check started, made progress and asserted. The subsystem comes from the
    // assertion site; the phase to reproduce from the earliest retained phase of the asserted attempt.
    Fixture ordinary;
    ordinary.DecodeAssertion("operation=project_check attempt=5 descriptor changed during validation");
    const Crumb history[] = {
        { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=project_check attempt=5 phase=started" },
        {
            .Sequence = 2,
            .Category = "Editor.Operation",
            .Message = "operation=project_check attempt=5 phase=progress",
        },
    };
    ordinary.DecodeCrumbs(history);
    const std::string_view complete = ordinary.Write();
    CHECK(Contains(complete, R"("file":"apps/editor/src/tool_process.cpp")"));
    CHECK(Contains(complete, R"("phases":["started","progress"],"other_attempts":[],"missing":[]})"));

    Fixture capped;
    capped.DecodeAssertion("operation=project_check attempt=5 descriptor changed during validation");
    constexpr usize PROGRESS_RECORDS = cd::MAX_BREADCRUMBS;
    ludus::foundation::StaticArray<Crumb, PROGRESS_RECORDS + 1> crowded{};
    crowded[0] = history[0];
    for (usize i = 0; i < PROGRESS_RECORDS; ++i)
    {
        crowded[i + 1] =
        {
            .Sequence = 2 + i,
            .Category = "Editor.Operation",
            .Message = "operation=project_check attempt=5 phase=progress",
        };
    }
    capped.DecodeCrumbs(crowded);
    const std::string_view reduced = capped.Write();
    CHECK(Contains(reduced, R"("assertion":{"state":"available","kind":"REQUIRE")"));
    CHECK(Contains(reduced, R"("revision":"0123abcd")"));
    CHECK(Contains(reduced, R"("state":"partial","reason":"count-limit","retained":32,"omitted_by_limit":1)"));
    CHECK(Contains(reduced,
                   R"("attribution":{"state":"partial","operation":"project_check","attempt":5,)"
                   R"("phases":["progress"],"other_attempts":[],"missing":["attempt-start"]})"));
}

TEST_CASE("Operation records accept only allowlisted operations", "[editor][crash]")
{
    cd::OperationRecordText text;
    REQUIRE(cd::FormatOperationRecord("build_generation", 12, cd::OperationPhase::Cancelled, text) == true);
    CHECK(text.GetView() == "operation=build_generation attempt=12 phase=cancelled");
    CHECK(cd::FormatOperationRecord("kestrel_vale", 1, cd::OperationPhase::Started, text) == false);
    CHECK(text.GetView().empty() == true);
}

TEST_CASE("The Sentry event carries assertion context and breadcrumbs", "[editor][crash]")
{
    Fixture fixture;
    fixture.DecodeAssertion("operation=build attempt=8 lost");
    const Crumb crumbs[] = {
        { .Sequence = 1, .Category = "Editor.Operation", .Message = "operation=build attempt=8 phase=started" }};
    fixture.DecodeCrumbs(crumbs);
    fixture.Evidence.HasLocator = true;
    fixture.Evidence.ProcessLocator = MakeLocator();
    ludus::foundation::StaticArray<uint8, cd::MAX_EVENT_BYTES> event{};
    usize size = 0;
    REQUIRE(cd::WriteSentryEvent(fixture.Evidence, event, size) == true);
    const std::string_view bytes(reinterpret_cast<const char*>(event.GetData()), size);
    constexpr uint8 FIX_MAP_OF_THREE = 0x83u;
    CHECK(event[0] == FIX_MAP_OF_THREE);
    CHECK(Contains(bytes, "ludus_assertion"));
    CHECK(Contains(bytes, "result.IsValid()"));
    CHECK(Contains(bytes, "Editor.Operation"));
    CHECK(Contains(bytes, "started"));
}

TEST_CASE("The Sentry event keeps the reporting process's release, environment and tags", "[editor][crash]")
{
    // Sentry ignores the `sentry` annotation once a __sentry-event attachment exists, so the event must carry it.
    cd::EventIdentity identity;
    REQUIRE(cd::ParseEventIdentity(
                R"json({"release":"ludus-editor@0123abcd","environment":"lab","extra":{"user":"x"},)json"
                R"json("fingerprint":["forged"],)json"
                R"json("tags":{"component":"editor","revision":"0123abcd","count":3,"ludus.assertion":"forged"}})json",
                identity) == true);
    CHECK(identity.Release.GetView() == "ludus-editor@0123abcd");
    CHECK(identity.Environment.GetView() == "lab");
    REQUIRE(identity.TagCount == 2);
    CHECK(identity.Tags[0].Key.GetView() == "component");
    CHECK(identity.Tags[1].Value.GetView() == "0123abcd");

    Fixture fixture;
    fixture.DecodeAssertion("lost");
    fixture.Evidence.Identity = identity;
    ludus::foundation::StaticArray<uint8, cd::MAX_EVENT_BYTES> event{};
    usize size = 0;
    REQUIRE(cd::WriteSentryEvent(fixture.Evidence, event, size) == true);
    const std::string_view bytes(reinterpret_cast<const char*>(event.GetData()), size);
    constexpr uint8 FIX_MAP_OF_FIVE = 0x85u;
    CHECK(event[0] == FIX_MAP_OF_FIVE);
    CHECK(Contains(bytes, "ludus-editor@0123abcd"));
    CHECK(Contains(bytes, "environment"));
    CHECK(Contains(bytes, "component"));
    CHECK(Contains(bytes, "fingerprint") == false);
    CHECK(Contains(bytes, "forged") == false);
    CHECK(Contains(bytes, "user") == false);
}

TEST_CASE("Unusable event annotations leave the identity empty", "[editor][crash]")
{
    cd::EventIdentity identity;
    CHECK(cd::ParseEventIdentity("not json", identity) == false);
    CHECK(cd::ParseEventIdentity(R"json(["release"])json", identity) == false);
    CHECK(identity.Release.GetView().empty() == true);
    CHECK(identity.TagCount == 0);

    // An over-long release is dropped whole rather than truncated into a different release.
    ludus::foundation::StaticString<cd::MAX_EVENT_ANNOTATION_BYTES> annotation;
    REQUIRE(annotation.TryAppend(R"json({"release":")json") == ludus::foundation::StringStatus::Ok);
    for (usize i = 0; i <= cd::MAX_EVENT_IDENTITY_BYTES; ++i)
    {
        REQUIRE(annotation.TryAppend("r") == ludus::foundation::StringStatus::Ok);
    }
    REQUIRE(annotation.TryAppend(R"json(","environment":"lab"})json") == ludus::foundation::StringStatus::Ok);
    REQUIRE(cd::ParseEventIdentity(annotation.GetView(), identity) == true);
    CHECK(identity.Release.GetView().empty() == true);
    CHECK(identity.Environment.GetView() == "lab");

    // Without an identity, the event keeps its original three fields.
    Fixture fixture;
    fixture.DecodeAssertion("lost");
    ludus::foundation::StaticArray<uint8, cd::MAX_EVENT_BYTES> event{};
    usize size = 0;
    REQUIRE(cd::WriteSentryEvent(fixture.Evidence, event, size) == true);
    constexpr uint8 FIX_MAP_OF_THREE = 0x83u;
    CHECK(event[0] == FIX_MAP_OF_THREE);
}

TEST_CASE("Live fatal packet and breadcrumb ring match the published reader layouts", "[editor][crash]")
{
    const diagnostics::FatalPacketStorage packet = diagnostics::GetFatalPacketStorage();
    REQUIRE(packet.Size == diagnostics::FATAL_PACKET_SIZE);
    PacketBytes packetCopy{};
    std::memcpy(packetCopy.GetData(), packet.Address, packet.Size);
    cd::AssertionRecord record;
    cd::DecodeFatalPacket(BorrowedView<const uint8>(packetCopy.GetData(), packetCopy.GetSize()), record);
    CHECK(record.Reason == "no-assertion");

    logging::LogConfig config;
    config.EnableFile = false;
    config.EnableConsole = false;
    config.EnableDebugger = false;
    config.BreadcrumbLevel = logging::LogLevel::Info;
    REQUIRE(logging::LogSystem::Initialize(config).Status == logging::LogStatus::Ok);
    cd::OperationRecordText text;
    REQUIRE(cd::FormatOperationRecord("package", 41, cd::OperationPhase::Started, text) == true);
    LUDUS_LOG_TEXT(LOG_TEST_OPERATION, Info, text.GetView());
    REQUIRE(logging::LogSystem::Shutdown() == logging::LogStatus::Ok);

    const logging::BreadcrumbStorage storage = logging::GetBreadcrumbStorage();
    REQUIRE(storage.Size == RING_BYTES);
    static RingBytes ringCopy{};
    std::memcpy(ringCopy.GetData(), storage.Address, storage.Size);
    cd::BreadcrumbWindow window;
    cd::DecodeBreadcrumbs(BorrowedView<const uint8>(ringCopy.GetData(), ringCopy.GetSize()), window);
    REQUIRE(window.Count >= 1);
    const cd::BreadcrumbRecord& newest = window.Records[window.Count - 1];
    CHECK(newest.Message == "operation=package attempt=41 phase=started");
    CHECK(newest.CategoryId == logging::HashLogCategory("Editor.Operation"));
    CHECK(newest.Level == static_cast<uint8>(logging::LogLevel::Info));
}
