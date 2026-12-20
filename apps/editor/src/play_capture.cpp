#include "internal/play_capture.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

namespace ludus::editor
{
namespace
{
const QString FORMAT = QStringLiteral("ludus.play-capture");
constexpr foundation::int32 FORMAT_VERSION = 1;
// HeldActions interact bit (examples/scripted-game/src/door_input.h).
constexpr foundation::int64 INTERACT_ACTION = 4;
// Entry layouts of the trace reply: kind, then these values.
constexpr qsizetype EDGE_FIELDS = 3;
constexpr qsizetype DECISION_FIELDS = 7;
// Positions of a decision entry's door, applied count, request operation and status.
constexpr qsizetype DECISION_DOOR = 2;
constexpr qsizetype DECISION_APPLIED = 4;
constexpr qsizetype DECISION_REQUEST = 5;
constexpr qsizetype DECISION_STATUS = 6;
// Leading hexadecimal digits of a package key that a message shows.
constexpr qsizetype SHOWN_PACKAGE_DIGITS = 12;

bool IsTraceEvent(const QJsonValue& value)
{
    const QJsonArray event = value.toArray();
    const QString kind = event.at(0).toString();
    const qsizetype fields = kind == QStringLiteral("decision") ? DECISION_FIELDS : EDGE_FIELDS;
    if (kind != QStringLiteral("edge") && kind != QStringLiteral("interact") && kind != QStringLiteral("decision"))
    {
        return false;
    }
    if (event.size() != fields)
    {
        return false;
    }
    for (qsizetype i = 1; i < event.size(); ++i)
    {
        if (event.at(i).isDouble() == false || event.at(i).toDouble() < 0)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool IsPlayTraceReply(const QJsonObject& reply)
{
    const QJsonValue initial = reply.value(QStringLiteral("initial"));
    const QJsonArray events = reply.value(QStringLiteral("events")).toArray();
    if (reply.value(QStringLiteral("version")).toInt() != 1 ||
        reply.value(QStringLiteral("action")).toString() != QStringLiteral("trace") ||
        reply.value(QStringLiteral("provider")).isString() == false ||
        reply.value(QStringLiteral("package")).isString() == false ||
        reply.value(QStringLiteral("session")).isString() == false ||
        reply.value(QStringLiteral("execution")).isString() == false ||
        reply.value(QStringLiteral("restored")).isBool() == false ||
        reply.value(QStringLiteral("pending")).isBool() == false || initial.isObject() == false ||
        reply.value(QStringLiteral("dropped")).isDouble() == false ||
        reply.value(QStringLiteral("last_frame")).isDouble() == false ||
        reply.value(QStringLiteral("events")).isArray() == false || events.size() > MAX_PLAY_TRACE_EVENTS)
    {
        return false;
    }
    for (const QJsonValue event : events)
    {
        if (IsTraceEvent(event) == false)
        {
            return false;
        }
    }
    return true;
}

namespace
{
// Thanks to Ricardo Sisnett, "Bots at Work: Lessons on Deploying ML Bots in Your Game",
// GDC 2023, slides 38–46, https://media.gdcvault.com/gdc2023/Slides/Bots_at_Work_Ricardo_Sisnett.pdf#page=45
// for separating player actions from key polling. Check the action at the press edge before
// substituting Script Debug's single unlocked door interaction.
struct PlayInteractions
{
    foundation::int64 Count = 0;
    foundation::int64 FirstUnsupportedPress = 0;
};

PlayInteractions InspectPlayInteractions(const QJsonObject& traceOrCapture)
{
    foundation::int64 held = 0;
    PlayInteractions result;
    for (const QJsonValue value : traceOrCapture.value(QStringLiteral("events")).toArray())
    {
        const QJsonArray event = value.toArray();
        const QString kind = event.at(0).toString();
        if (kind == QStringLiteral("interact"))
        {
            ++result.Count;
        }
        else if (kind == QStringLiteral("edge"))
        {
            const foundation::int64 next = event.at(2).toInteger();
            if ((next & INTERACT_ACTION) != 0 && (held & INTERACT_ACTION) == 0)
            {
                ++result.Count;
                if (next != INTERACT_ACTION && result.FirstUnsupportedPress == 0)
                {
                    result.FirstUnsupportedPress = result.Count;
                }
            }
            held = next;
        }
    }
    return result;
}

} // namespace

foundation::int64 CountPlayInteractions(const QJsonObject& traceOrCapture)
{
    return InspectPlayInteractions(traceOrCapture).Count;
}

QString GetBookmarkReplayError(const QJsonObject& capture)
{
    const foundation::int64 press = InspectPlayInteractions(capture).FirstUnsupportedPress;
    if (press == 0)
    {
        return {};
    }
    return QStringLiteral("Cannot replay press %1 with a lock or second door selected. Script Debug only "
                          "supports the unlocked first door. Capture a new run using Space alone or Interact.")
        .arg(press);
}

PlayRuleActivity SummarizePlayTrace(const QJsonObject& trace)
{
    PlayRuleActivity activity
    {
        .Execution = trace.value(QStringLiteral("execution")).toString(),
        .FreshInputs = CountPlayInteractions(trace),
        .DroppedEntries = trace.value(QStringLiteral("dropped")).toInteger(),
        .IsRestored = trace.value(QStringLiteral("restored")).toBool(),
        .IsPending = trace.value(QStringLiteral("pending")).toBool(),
    };
    // Applied door commands per door, starting from the trace's initial state.
    QJsonArray applied = trace.value(QStringLiteral("initial")).toObject().value(QStringLiteral("applied")).toArray();
    for (const QJsonValue value : trace.value(QStringLiteral("events")).toArray())
    {
        const QJsonArray event = value.toArray();
        if (event.at(0).toString() != QStringLiteral("decision"))
        {
            continue;
        }
        ++activity.Evaluations;
        const qsizetype door = event.at(DECISION_DOOR).toInteger();
        const foundation::int64 count = event.at(DECISION_APPLIED).toInteger();
        const bool isAdmitted = door >= 0 && door < applied.size() && count > applied.at(door).toInteger();
        if (door >= 0 && door < applied.size())
        {
            applied.replace(door, static_cast<qint64>(count));
        }
        if (event.at(DECISION_REQUEST).toInteger() == 0)
        {
            ++activity.WithoutRequest;
        }
        else if (isAdmitted == true)
        {
            ++activity.AdmittedCommands;
        }
        else if (event.at(DECISION_STATUS).toInteger() != 0)
        {
            ++activity.RejectedRequests;
        }
    }
    return activity;
}

QString DescribePlayRuleActivity(const PlayRuleActivity& activity)
{
    QString text = QStringLiteral("Execution %1: %2 fresh inputs, %3 rule evaluations (%4 without a door request), "
                                  "%5 door commands admitted, %6 door requests rejected.")
                       .arg(activity.Execution)
                       .arg(activity.FreshInputs)
                       .arg(activity.Evaluations)
                       .arg(activity.WithoutRequest)
                       .arg(activity.AdmittedCommands)
                       .arg(activity.RejectedRequests);
    if (activity.DroppedEntries != 0)
    {
        text += QStringLiteral(" Truncated: %1 later entries were not recorded.").arg(activity.DroppedEntries);
    }
    if (activity.IsRestored == true)
    {
        text += QStringLiteral(" Restored from a checkpoint: earlier inputs are missing.");
    }
    if (activity.IsPending == true)
    {
        text += QStringLiteral(" One invocation is stopped in the debugger and not yet counted.");
    }
    return text;
}

QJsonObject MakePlayCapture(const QJsonObject& trace,
                            const PlayCaptureExpectation& expectation,
                            const PlayCaptureBookmark& bookmark)
{
    QJsonObject initial = trace.value(QStringLiteral("initial")).toObject();
    initial.insert(QStringLiteral("restored"), trace.value(QStringLiteral("restored")));
    QJsonObject capture{
        {QStringLiteral("format"), FORMAT},
        {QStringLiteral("version"), FORMAT_VERSION},
        {QStringLiteral("provider"), trace.value(QStringLiteral("provider"))},
        {QStringLiteral("package"), trace.value(QStringLiteral("package"))},
        {QStringLiteral("session"), trace.value(QStringLiteral("session"))},
        {QStringLiteral("execution"), trace.value(QStringLiteral("execution"))},
        {QStringLiteral("initial"), initial},
        {QStringLiteral("pending"), trace.value(QStringLiteral("pending"))},
        {QStringLiteral("dropped"), trace.value(QStringLiteral("dropped"))},
        {QStringLiteral("last_frame"), trace.value(QStringLiteral("last_frame"))},
        {QStringLiteral("events"), trace.value(QStringLiteral("events"))},
    };
    capture.insert(QStringLiteral("expected"),
                   expectation.Commands < 0 || expectation.Tick < 0
                       ? QJsonValue()
                       : QJsonValue(QJsonObject{{QStringLiteral("commands"), static_cast<qint64>(expectation.Commands)},
                                                {QStringLiteral("tick"), static_cast<qint64>(expectation.Tick)}}));
    capture.insert(
        QStringLiteral("bookmark"),
        bookmark.Interaction < 1 || bookmark.Line < 1 || bookmark.Asset.isEmpty() == true
            ? QJsonValue()
            : QJsonValue(QJsonObject{{QStringLiteral("interaction"), static_cast<qint64>(bookmark.Interaction)},
                                     {QStringLiteral("asset"), bookmark.Asset},
                                     {QStringLiteral("line"), static_cast<qint64>(bookmark.Line)}}));
    return capture;
}

PlayCaptureCheck CheckPlayCapture(const QJsonObject& capture, const QString& package, const QString& provider)
{
    if (capture.value(QStringLiteral("format")).toString() != FORMAT ||
        capture.value(QStringLiteral("version")).toInt() != FORMAT_VERSION)
    {
        return
        {
            .State = PlayCaptureState::Incomplete,
            .Reasons = {QStringLiteral("The file is not a version 1 Play capture. Capture Play again.")},
        };
    }
    const QString capturedProvider = capture.value(QStringLiteral("provider")).toString();
    const QString capturedPackage = capture.value(QStringLiteral("package")).toString();
    if (capturedProvider != provider || capturedPackage != package)
    {
        return
        {
            .State = PlayCaptureState::Mismatch,
            .Reasons = {QStringLiteral("Captured %1 package %2, but Play runs %3 package %4. Capture Play again.")
                            .arg(capturedProvider,
                                 capturedPackage.left(SHOWN_PACKAGE_DIGITS),
                                 provider,
                                 package.left(SHOWN_PACKAGE_DIGITS))},
        };
    }
    QStringList reasons;
    const foundation::int64 dropped = capture.value(QStringLiteral("dropped")).toInteger();
    if (dropped != 0)
    {
        reasons.append(QStringLiteral("%1 trace entries past %2 were not recorded; capture a shorter run.")
                           .arg(dropped)
                           .arg(MAX_PLAY_TRACE_EVENTS));
    }
    if (capture.value(QStringLiteral("pending")).toBool() == true)
    {
        reasons.append(QStringLiteral("An invocation was stopped in the debugger; continue it, then capture."));
    }
    if (capture.value(QStringLiteral("initial")).toObject().value(QStringLiteral("restored")).toBool() == true)
    {
        reasons.append(QStringLiteral("The run starts from a restored checkpoint; restart behavior, then capture."));
    }
    bool hasDecision = false;
    for (const QJsonValue value : capture.value(QStringLiteral("events")).toArray())
    {
        const QJsonArray event = value.toArray();
        if (event.at(0).toString() == QStringLiteral("interact") && event.at(2).toInteger() != 1)
        {
            reasons.append(QStringLiteral("An interaction applied more than one press; capture single presses."));
            break;
        }
        hasDecision = hasDecision || event.at(0).toString() == QStringLiteral("decision");
    }
    if (hasDecision == false)
    {
        reasons.append(QStringLiteral("No door decision was recorded; interact, then capture."));
    }
    if (capture.value(QStringLiteral("expected")).isObject() == false)
    {
        reasons.append(QStringLiteral("State the expected command count and tick, then capture."));
    }
    const PlayCaptureBookmark bookmark = GetPlayCaptureBookmark(capture);
    if (bookmark.Interaction < 1 || bookmark.Line < 1)
    {
        reasons.append(QStringLiteral("Select the rule or line to stop at, then capture."));
    }
    else if (bookmark.Interaction > CountPlayInteractions(capture))
    {
        reasons.append(QStringLiteral("The bookmark names an interaction the capture does not contain."));
    }
    return
    {
        .State = reasons.isEmpty() == true ? PlayCaptureState::Complete : PlayCaptureState::Incomplete,
        .Reasons = reasons,
    };
}

PlayCaptureBookmark GetPlayCaptureBookmark(const QJsonObject& capture)
{
    const QJsonObject bookmark = capture.value(QStringLiteral("bookmark")).toObject();
    return
    {
        .Interaction = bookmark.value(QStringLiteral("interaction")).toInteger(),
        .Asset = bookmark.value(QStringLiteral("asset")).toString(),
        .Line = bookmark.value(QStringLiteral("line")).toInteger(),
    };
}

QString GetPlayCapturePath(const QString& root)
{
    return QDir(root).filePath(QStringLiteral("out/play-captures/play-capture.json"));
}

bool WritePlayCapture(const QString& path, const QJsonObject& capture, QString& outMessage)
{
    const QByteArray bytes = QJsonDocument(capture).toJson(QJsonDocument::Indented);
    if (bytes.size() > MAX_PLAY_CAPTURE_BYTES)
    {
        outMessage = QStringLiteral("The capture exceeds %1 bytes; capture a shorter run.").arg(MAX_PLAY_CAPTURE_BYTES);
        return false;
    }
    if (QDir().mkpath(QFileInfo(path).absolutePath()) == false)
    {
        outMessage = QStringLiteral("Could not create %1.").arg(QFileInfo(path).absolutePath());
        return false;
    }
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outMessage = QStringLiteral("Could not write %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool ReadPlayCapture(const QString& path, QJsonObject& outCapture, QString& outMessage)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outMessage = QStringLiteral("No Play capture at %1; capture Play first.").arg(path);
        return false;
    }
    if (file.size() > MAX_PLAY_CAPTURE_BYTES)
    {
        outMessage = QStringLiteral("%1 exceeds %2 bytes; capture Play again.").arg(path).arg(MAX_PLAY_CAPTURE_BYTES);
        return false;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.read(MAX_PLAY_CAPTURE_BYTES), &error);
    if (error.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outMessage = QStringLiteral("%1 is not a Play capture; capture Play again.").arg(path);
        return false;
    }
    outCapture = document.object();
    return true;
}
} // namespace ludus::editor
