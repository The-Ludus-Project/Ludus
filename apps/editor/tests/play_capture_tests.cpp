#include "internal/play_capture.h"

#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

using namespace ludus::editor;

namespace
{
QString GetPackage()
{
    return QStringLiteral("c442eedec67742d0bb51894c9fe77b7e654b3fbdfe2f6ba8955e6b58ee223abe");
}

QString GetOtherPackage()
{
    return QStringLiteral("8ef61ab14c13547ad4f65c8a8d47153a1c09b29712cc2113330ddc6c32e20fd9");
}

QString GetProvider()
{
    return QStringLiteral("luau");
}

QString GetDoorAsset()
{
    return QStringLiteral("0000000000000100");
}

constexpr ludus::foundation::int64 RULE_LINE = 21;
constexpr ludus::foundation::int64 THIRD_INTERACTION = 3;

QJsonArray Event(const QString& kind, std::initializer_list<ludus::foundation::int64> values)
{
    QJsonArray event{kind};
    for (const ludus::foundation::int64 value : values)
    {
        event.append(static_cast<qint64>(value));
    }
    return event;
}

// The repaired door's `trace` reply after three debugger presses: the third opens the door.
QJsonObject MakeTrace()
{
    return {
        {QStringLiteral("version"), 1},
        {QStringLiteral("action"), QStringLiteral("trace")},
        {QStringLiteral("provider"), GetProvider()},
        {QStringLiteral("session"), QStringLiteral("0000000000000003")},
        {QStringLiteral("package"), GetPackage()},
        {QStringLiteral("execution"), QStringLiteral("0000000000000001")},
        {QStringLiteral("restored"), false},
        {QStringLiteral("pending"), false},
        {QStringLiteral("initial"),
         QJsonObject{{QStringLiteral("tick"), 0},
                     {QStringLiteral("interactions"), QJsonArray{0, 0}},
                     {QStringLiteral("applied"), QJsonArray{0, 0}}}},
        {QStringLiteral("last_frame"), 4},
        {QStringLiteral("dropped"), 0},
        {QStringLiteral("events"),
         QJsonArray{Event(QStringLiteral("interact"), {1, 1}),
                    Event(QStringLiteral("decision"), {1, 0, 1, 0, 0, 0}),
                    Event(QStringLiteral("interact"), {2, 1}),
                    Event(QStringLiteral("decision"), {2, 0, 2, 0, 0, 0}),
                    Event(QStringLiteral("interact"), {3, 1}),
                    Event(QStringLiteral("decision"), {3, 0, 3, 1, 200, 0})}},
    };
}

const PlayCaptureExpectation STATED{ .Commands = 1, .Tick = 3 };
PlayCaptureBookmark GetBookmark()
{
    return { .Interaction = THIRD_INTERACTION, .Asset = GetDoorAsset(), .Line = RULE_LINE };
}

bool HasReason(const PlayCaptureCheck& check, const QString& text)
{
    for (const QString& reason : check.Reasons)
    {
        if (reason.contains(text) == true)
        {
            return true;
        }
    }
    return false;
}
} // namespace

TEST_CASE("Play capture of three presses is complete and round-trips its file", "[editor][play-capture]")
{
    const QJsonObject trace = MakeTrace();
    REQUIRE(IsPlayTraceReply(trace) == true);
    CHECK(CountPlayInteractions(trace) == THIRD_INTERACTION);
    const QJsonObject capture = MakePlayCapture(trace, STATED, GetBookmark());
    const PlayCaptureCheck check = CheckPlayCapture(capture, GetPackage(), GetProvider());
    CHECK(check.State == PlayCaptureState::Complete);
    CHECK(check.Reasons.isEmpty() == true);
    CHECK(GetPlayCaptureBookmark(capture).Line == RULE_LINE);

    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    const QString path = GetPlayCapturePath(root.path());
    CHECK(path.startsWith(QDir(root.path()).filePath(QStringLiteral("out/"))) == true);
    QString message;
    REQUIRE(WritePlayCapture(path, capture, message) == true);
    QJsonObject read;
    REQUIRE(ReadPlayCapture(path, read, message) == true);
    CHECK(read == capture);
}

TEST_CASE("Play capture is marked incomplete until its missing inputs are supplied", "[editor][play-capture]")
{
    QJsonObject trace = MakeTrace();
    trace.insert(QStringLiteral("pending"), true);
    trace.insert(QStringLiteral("dropped"), 2);
    const PlayCaptureCheck paused = CheckPlayCapture(MakePlayCapture(trace, {}, {}), GetPackage(), GetProvider());
    CHECK(paused.State == PlayCaptureState::Incomplete);
    CHECK(HasReason(paused, QStringLiteral("stopped in the debugger")) == true);
    CHECK(HasReason(paused, QStringLiteral("were not recorded")) == true);
    CHECK(HasReason(paused, QStringLiteral("expected command count")) == true);
    CHECK(HasReason(paused, QStringLiteral("rule or line")) == true);

    QJsonObject restored = MakeTrace();
    restored.insert(QStringLiteral("restored"), true);
    CHECK(HasReason(CheckPlayCapture(MakePlayCapture(restored, STATED, GetBookmark()), GetPackage(), GetProvider()),
                    QStringLiteral("restored checkpoint")) == true);

    const PlayCaptureBookmark beyond
    {
        .Interaction = THIRD_INTERACTION + 1,
        .Asset = GetDoorAsset(),
        .Line = RULE_LINE,
    };
    CHECK(HasReason(CheckPlayCapture(MakePlayCapture(MakeTrace(), STATED, beyond), GetPackage(), GetProvider()),
                    QStringLiteral("does not contain")) == true);

    // Supplying the expectation and bookmark to a full capture of the same run completes it.
    CHECK(CheckPlayCapture(MakePlayCapture(MakeTrace(), STATED, GetBookmark()), GetPackage(), GetProvider()).State ==
          PlayCaptureState::Complete);
}

TEST_CASE("Bookmark replay refuses to substitute an unlocked first door", "[editor][play-capture]")
{
    QJsonObject trace = MakeTrace();
    for (const ludus::foundation::int64 held : {5, 6, 7})
    {
        QJsonArray events = MakeTrace().value(QStringLiteral("events")).toArray();
        events.replace(2, Event(QStringLiteral("edge"), {2, held}));
        trace.insert(QStringLiteral("events"), events);
        const QJsonObject capture = MakePlayCapture(trace, STATED, GetBookmark());
        CHECK(CheckPlayCapture(capture, GetPackage(), GetProvider()).State == PlayCaptureState::Complete);
        CHECK(GetBookmarkReplayError(capture).contains(QStringLiteral("press 2")) == true);
    }

    // Modifier changes while holding interact do not affect the original press or a debugger press.
    trace.insert(QStringLiteral("events"),
                 QJsonArray{Event(QStringLiteral("edge"), {1, 4}),
                            Event(QStringLiteral("edge"), {2, 7}),
                            Event(QStringLiteral("edge"), {3, 1}),
                            Event(QStringLiteral("interact"), {3, 1}),
                            Event(QStringLiteral("edge"), {4, 4})});
    CHECK(CountPlayInteractions(trace) == THIRD_INTERACTION);
    CHECK(GetBookmarkReplayError(trace).isEmpty() == true);
}

TEST_CASE("Play capture of another package or provider requires a fresh capture", "[editor][play-capture]")
{
    const QJsonObject capture = MakePlayCapture(MakeTrace(), STATED, GetBookmark());
    const PlayCaptureCheck package = CheckPlayCapture(capture, GetOtherPackage(), GetProvider());
    CHECK(package.State == PlayCaptureState::Mismatch);
    CHECK(HasReason(package, QStringLiteral("Capture Play again")) == true);
    CHECK(CheckPlayCapture(capture, GetPackage(), QStringLiteral("native")).State == PlayCaptureState::Mismatch);

    // A mismatch is reported even when inputs are also missing: no repair makes it evidence.
    QJsonObject trace = MakeTrace();
    trace.insert(QStringLiteral("pending"), true);
    CHECK(CheckPlayCapture(MakePlayCapture(trace, {}, {}), GetOtherPackage(), GetProvider()).State ==
          PlayCaptureState::Mismatch);
}

TEST_CASE("Play capture rejects malformed trace replies and oversized files", "[editor][play-capture]")
{
    QJsonObject trace = MakeTrace();
    QJsonArray events = trace.value(QStringLiteral("events")).toArray();
    events.append(QJsonArray{QStringLiteral("decision"), 1});
    trace.insert(QStringLiteral("events"), events);
    CHECK(IsPlayTraceReply(trace) == false);

    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    const QString path = QDir(root.path()).filePath(QStringLiteral("large.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(QByteArray(MAX_PLAY_CAPTURE_BYTES + 1, ' ')) == MAX_PLAY_CAPTURE_BYTES + 1);
    file.close();
    QJsonObject read{{QStringLiteral("kept"), true}};
    QString message;
    CHECK(ReadPlayCapture(path, read, message) == false);
    CHECK(message.contains(QStringLiteral("capture Play again")) == true);
    CHECK(read.value(QStringLiteral("kept")).toBool() == true);
}

TEST_CASE("Rule activity separates no input, no request, admitted and rejected door commands", "[editor][play-capture]")
{
    const PlayRuleActivity repaired = SummarizePlayTrace(MakeTrace());
    CHECK(repaired.Execution == QStringLiteral("0000000000000001"));
    CHECK(repaired.FreshInputs == THIRD_INTERACTION);
    CHECK(repaired.Evaluations == THIRD_INTERACTION);
    CHECK(repaired.WithoutRequest == 2);
    CHECK(repaired.AdmittedCommands == 1);
    CHECK(repaired.RejectedRequests == 0);
    CHECK(DescribePlayRuleActivity(repaired).contains(QStringLiteral("1 door commands admitted")) == true);

    // A press on the locked second door: the rule requests the command and the receiver rejects it.
    constexpr ludus::foundation::int64 DOOR_OPERATION = 200;
    constexpr ludus::foundation::int64 MISSING_CAPABILITY = 5;
    constexpr ludus::foundation::int64 LOCKED_SECOND_DOOR = 7;
    QJsonObject locked = MakeTrace();
    locked.insert(QStringLiteral("events"),
                  QJsonArray{Event(QStringLiteral("edge"), {4, LOCKED_SECOND_DOOR}),
                             Event(QStringLiteral("decision"), {1, 1, 3, 0, DOOR_OPERATION, MISSING_CAPABILITY})});
    const PlayRuleActivity rejected = SummarizePlayTrace(locked);
    CHECK(rejected.FreshInputs == 1);
    CHECK(rejected.RejectedRequests == 1);
    CHECK(rejected.AdmittedCommands == 0);

    // No fresh input: nothing was evaluated.
    QJsonObject idle = MakeTrace();
    idle.insert(QStringLiteral("events"), QJsonArray{Event(QStringLiteral("edge"), {4, 2})});
    const PlayRuleActivity none = SummarizePlayTrace(idle);
    CHECK(none.FreshInputs == 0);
    CHECK(none.Evaluations == 0);

    QJsonObject partial = MakeTrace();
    partial.insert(QStringLiteral("dropped"), 3);
    partial.insert(QStringLiteral("restored"), true);
    partial.insert(QStringLiteral("pending"), true);
    const QString text = DescribePlayRuleActivity(SummarizePlayTrace(partial));
    CHECK(text.contains(QStringLiteral("Truncated: 3")) == true);
    CHECK(text.contains(QStringLiteral("earlier inputs are missing")) == true);
    CHECK(text.contains(QStringLiteral("not yet counted")) == true);
}
