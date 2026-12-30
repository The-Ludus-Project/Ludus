#include "internal/setup_guidance.h"

#include "internal/workspace.h"

#include <ludus/foundation/base/types.h>

#include <QRegularExpression>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// The last result code, so every code is visited once.
constexpr int32 LAST_RESULT_CODE = static_cast<int32>(ResultCode::CleanupUnknown);

/// The settings-file version of projects whose build the editor's tools prepare (version 1 predates SDK selection).
constexpr uint32 CMAKE_PROJECT_VERSION = 2;

/// How a tool's message starts when the project has no recorded setup at all. check_project raises it as MissingTools
/// (scripts/python/ludus_tools/project_setup.py), the same code a missing compiler or shader tool gets; the banner
/// tells the two apart because the first is not about tools and the fix reads differently.
[[nodiscard]] QString GetSetupMissingPrefix()
{
    return QStringLiteral("Project setup is missing");
}

/// How many capitals a name needs before it reads as an internal identifier rather than a word.
constexpr int32 IDENTIFIER_CAPITALS = 2;

[[nodiscard]] ResultCode GetResultCode(int32 index)
{
    return static_cast<ResultCode>(index);
}

[[nodiscard]] QString GetCodeName(ResultCode code)
{
    return QString::fromLatin1(ResultCodeName(code));
}

/// Prefixes the controller adds before a tool's message; they say where the problem came from, not what it is.
[[nodiscard]] QStringList GetStatusPrefixes()
{
    return {QStringLiteral("CMake setup needs attention: "),
            QStringLiteral("Project setup needs attention: "),
            QStringLiteral("CMake setup validation unavailable: ")};
}

[[nodiscard]] QString GetFix(ResultCode code)
{
    switch (code)
    {
        case ResultCode::InvalidProject:
            return QStringLiteral("Open Project Settings to correct the file, then check again.");
        case ResultCode::UnsupportedVersion:
            return QStringLiteral("Open the project with a newer Ludus, or ask its owner for a compatible copy.");
        case ResultCode::MissingDebugger:
            return QStringLiteral("Debugging needs a Linux x64 computer with the pinned debugger.");
        case ResultCode::BootstrapStale:
            return QStringLiteral("Update the build settings to build and run this project with the current Ludus.");
        case ResultCode::Conflict:
            return QStringLiteral("Reload the project to pick up the file's current contents.");
        case ResultCode::Busy:
            return QStringLiteral("Wait for the running task to finish, or stop it.");
        case ResultCode::MissingTools:
            return QStringLiteral("Repair the project to prepare its build tools, then build and run it.");
        case ResultCode::Ok:
        case ResultCode::DebuggerFailed:
        case ResultCode::ConfigureFailed:
        case ResultCode::TargetInvalid:
        case ResultCode::ReplyInvalid:
        case ResultCode::BuildFailed:
        case ResultCode::ArtifactInvalid:
        case ResultCode::SpawnFailed:
        case ResultCode::GameWindowMissing:
        case ResultCode::RuntimeFailed:
        case ResultCode::RuntimeSignaled:
        case ResultCode::ProtocolError:
        case ResultCode::Cancelled:
        case ResultCode::ReleaseFailed:
        case ResultCode::GenerationInvalid:
        case ResultCode::Superseded:
        case ResultCode::GraphUnavailable:
        case ResultCode::ReleaseEngineMissing:
        case ResultCode::CleanupUnknown:
            break;
    }
    return QStringLiteral("Repair the project to prepare its build settings and tools, then build and run it.");
}

/// What to do when the project has no recorded setup yet.
[[nodiscard]] QString GetSetupMissingFix()
{
    return QStringLiteral("Repair the build settings to build and run this project.");
}

/// The cause in plain words for codes whose tool message speaks in implementation terms, such as "presets and caches";
/// empty when the tool's own message already reads well.
[[nodiscard]] QString GetPlainCause(ResultCode code)
{
    if (code == ResultCode::BootstrapStale)
    {
        return QStringLiteral("Ludus or its build tools changed since this project was set up.");
    }
    return QString();
}

[[nodiscard]] bool IsRepairable(ResultCode code)
{
    return code != ResultCode::InvalidProject && code != ResultCode::UnsupportedVersion &&
           code != ResultCode::MissingDebugger && code != ResultCode::Busy && code != ResultCode::Conflict;
}

/// The code a message starts with ("InvalidProject: ..."), and the text after it.
[[nodiscard]] bool TryStripLeadingCode(const QString& text, ResultCode& outCode, QString& outRemainder)
{
    for (int32 index = 0; index <= LAST_RESULT_CODE; ++index)
    {
        const QString prefix = GetCodeName(GetResultCode(index)) + QStringLiteral(": ");
        if (text.startsWith(prefix) == true)
        {
            outCode = GetResultCode(index);
            outRemainder = text.mid(prefix.size()).trimmed();
            return true;
        }
    }
    return false;
}

/// The first sentence of text and, in outRest, what follows it. A sentence ends at a full stop, question mark or
/// exclamation mark followed by a space and a capital, so a version number or a path keeps its dots.
[[nodiscard]] QString TakeFirstSentence(const QString& text, QString& outRest)
{
    const QRegularExpression boundary(QStringLiteral(R"(^(.+?[.!?])\s+(?=[A-Z]))"));
    const QRegularExpressionMatch match = boundary.match(text);
    if (match.hasMatch() == false)
    {
        outRest.clear();
        return text;
    }
    outRest = text.mid(match.capturedLength()).trimmed();
    return match.captured(1);
}
} // namespace

QString MakeSentence(const QString& text)
{
    QString sentence = text.trimmed();
    if (sentence.isEmpty() == true)
    {
        return sentence;
    }
    sentence[0] = sentence.at(0).toUpper();
    const bool isEnded = QStringLiteral(".!?…").contains(sentence.back());
    return isEnded == true ? sentence : sentence + QLatin1Char('.');
}

QString JoinSentences(const QString& first, const QString& second)
{
    const QString head = MakeSentence(first);
    const QString tail = MakeSentence(second);
    if (head.isEmpty() == true)
    {
        return tail;
    }
    return tail.isEmpty() == true ? head : head + QLatin1Char(' ') + tail;
}

QString DescribeResultCode(ResultCode code)
{
    switch (code)
    {
        case ResultCode::Ok:
            return QStringLiteral("Done");
        case ResultCode::InvalidProject:
            return QStringLiteral("The project's settings file can't be read");
        case ResultCode::UnsupportedVersion:
            return QStringLiteral("The project needs a newer version of Ludus");
        case ResultCode::Conflict:
            return QStringLiteral("The project changed on disk");
        case ResultCode::MissingTools:
            return QStringLiteral("Build tools need to be prepared");
        case ResultCode::MissingDebugger:
            return QStringLiteral("The debugger isn't available");
        case ResultCode::DebuggerFailed:
            return QStringLiteral("The debugger stopped unexpectedly");
        case ResultCode::BootstrapStale:
            return QStringLiteral("This project's build setup is out of date");
        case ResultCode::Busy:
            return QStringLiteral("Another task is still running");
        case ResultCode::ConfigureFailed:
            return QStringLiteral("The project couldn't be configured");
        case ResultCode::TargetInvalid:
            return QStringLiteral("The selected program isn't available");
        case ResultCode::ReplyInvalid:
        case ResultCode::ProtocolError:
            return QStringLiteral("The build tools gave an unexpected answer");
        case ResultCode::BuildFailed:
            return QStringLiteral("The build didn't finish");
        case ResultCode::ArtifactInvalid:
            return QStringLiteral("The build produced something that can't be used");
        case ResultCode::SpawnFailed:
            return QStringLiteral("The program couldn't be started");
        case ResultCode::GameWindowMissing:
            return QStringLiteral("No game window opened");
        case ResultCode::RuntimeFailed:
            return QStringLiteral("The program stopped with an error");
        case ResultCode::RuntimeSignaled:
            return QStringLiteral("The program crashed");
        case ResultCode::Cancelled:
            return QStringLiteral("Stopped");
        case ResultCode::ReleaseFailed:
            return QStringLiteral("The release couldn't be made");
        case ResultCode::GenerationInvalid:
            return QStringLiteral("The live code update can't be used");
        case ResultCode::Superseded:
            return QStringLiteral("A newer request replaced this one");
        case ResultCode::GraphUnavailable:
            return QStringLiteral("The World's render graph can't play");
        case ResultCode::ReleaseEngineMissing:
            return QStringLiteral("The project has no Release engine yet");
        case ResultCode::CleanupUnknown:
            return QStringLiteral("Cleanup couldn't be confirmed");
    }
    return QStringLiteral("Something went wrong");
}

SetupGuidance DescribeSetupProblem(const QString& problem)
{
    SetupGuidance guidance;
    QString summary = problem.section(QLatin1Char('\n'), 0, 0).trimmed();
    const QString laterLines = problem.section(QLatin1Char('\n'), 1).trimmed();
    for (const QString& prefix : GetStatusPrefixes())
    {
        if (summary.startsWith(prefix) == true)
        {
            summary = summary.mid(prefix.size()).trimmed();
        }
    }
    ResultCode code = ResultCode::Ok;
    QString remainder;
    if (TryStripLeadingCode(summary, code, remainder) == true)
    {
        guidance.Headline = DescribeResultCode(code) + QStringLiteral(".");
        guidance.Detail = remainder;
        guidance.PlainCause = GetPlainCause(code);
        guidance.Fix = GetFix(code);
        guidance.IsRepairable = IsRepairable(code);
        guidance.IsOutOfDate = code == ResultCode::BootstrapStale;
        // These inputs live outside Project Settings. Keep the tool's instructions in Details and
        // offer the action that selects the SDK or retries after the preset has been added.
        const bool isMissingPreset = remainder.startsWith(QStringLiteral("Missing supported base preset: "));
        const bool isMissingComponent = remainder.startsWith(QStringLiteral("SDK lacks required components: "));
        if (code == ResultCode::InvalidProject && (isMissingPreset == true || isMissingComponent == true))
        {
            QString instruction;
            guidance.Headline = MakeSentence(TakeFirstSentence(remainder, instruction));
            guidance.Fix = isMissingPreset == true
                               ? QStringLiteral("Add this configure preset to CMakePresets.json, then repair again.")
                               : QStringLiteral("Choose an SDK with these components in Repair Project Setup.");
            guidance.IsRepairable = true;
        }
        if (code == ResultCode::MissingTools && remainder.startsWith(GetSetupMissingPrefix()) == true)
        {
            guidance.Headline = QStringLiteral("Project setup is incomplete.");
            guidance.Fix = GetSetupMissingFix();
        }
        guidance.StatusPhrase = guidance.IsOutOfDate == true
                                    ? QStringLiteral("Setup is out of date")
                                    : (guidance.IsRepairable == true ? QStringLiteral("Setup needs repair")
                                                                     : QStringLiteral("Setup needs attention"));
    }
    else
    {
        // A message that already reads well keeps its first sentence as the headline; the rest (often an instruction
        // such as "Choose Project > Repair Project Setup") is detail, so the banner says it once, in its own words.
        QString restOfSummary;
        const QString firstSentence = TakeFirstSentence(ReplaceResultCodeNames(summary), restOfSummary);
        guidance.Headline = summary.isEmpty() == true ? QStringLiteral("This project needs a quick repair.")
                                                      : MakeSentence(firstSentence);
        guidance.Detail = restOfSummary;
        guidance.Fix = GetFix(ResultCode::Ok);
        guidance.StatusPhrase = QStringLiteral("Setup needs repair");
    }
    if (guidance.IsRepairable == false)
    {
        guidance.Severity = NoticeSeverity::Error;
    }
    else if (guidance.IsOutOfDate == true)
    {
        guidance.Severity = NoticeSeverity::Info;
    }
    if (laterLines.isEmpty() == false)
    {
        guidance.Detail = guidance.Detail.isEmpty() == true
                              ? ReplaceResultCodeNames(laterLines)
                              : guidance.Detail + QStringLiteral("\n") + ReplaceResultCodeNames(laterLines);
    }
    return guidance;
}

QString GetRepairBlocker(const WorkspaceState& state, const RepairGate& gate)
{
    if (gate.IsRepairAllowed == true)
    {
        return QString();
    }
    if (gate.IsBrowser == true)
    {
        return QStringLiteral("Repair needs the desktop editor: the browser can't run local build tools.");
    }
    if (state.OperationPhase == Phase::CleanupUnknown)
    {
        return QStringLiteral("Repair can start once the last task's cleanup is confirmed; see Copy Job Details.");
    }
    if (state.OperationPhase == Phase::Stopping)
    {
        return QStringLiteral("Repair can start once the current task has stopped.");
    }
    if (state.Busy() == true)
    {
        return QStringLiteral("Repair can start when the current task finishes. Wait for it, or stop it.");
    }
    if (gate.IsPlaySessionActive == true)
    {
        return QStringLiteral("Stop the play session to repair the project.");
    }
    if (state.Document != DocumentState::ProjectLoaded)
    {
        return QStringLiteral("Open the project to repair it.");
    }
    if (state.Dirty() == true)
    {
        return QStringLiteral("Save project settings first; repair works from the saved settings.");
    }
    if (state.Saved.ProviderKind != Provider::Cmake || state.Saved.Version != CMAKE_PROJECT_VERSION)
    {
        return QStringLiteral("Repair prepares CMake projects; this project's build is set up another way.");
    }
    return QStringLiteral("Repair can start in a moment, once the last task has finished closing.");
}

SetupNoticeContent DescribeSetupNotice(const QString& problem, const QString& repairBlocker)
{
    const SetupGuidance guidance = DescribeSetupProblem(problem);
    SetupNoticeContent content;
    content.Headline = guidance.Headline;
    content.IsOutOfDate = guidance.IsOutOfDate;
    content.StatusPhrase = guidance.StatusPhrase;
    content.Severity = guidance.Severity;
    // The visible line is one sentence: what to do and what it unlocks, or why the action can't be pressed yet. The
    // tools' own words, which may carry their own instruction, stay in the details so nothing is said twice.
    QStringList paragraphs;
    if (guidance.PlainCause.isEmpty() == false)
    {
        paragraphs.append(MakeSentence(guidance.PlainCause));
    }
    const QString toolDetail = guidance.Detail.isEmpty() == true ? ReplaceResultCodeNames(problem) : guidance.Detail;
    paragraphs.append(QStringLiteral("From the setup check: %1").arg(toolDetail));
    if (guidance.IsRepairable == false)
    {
        content.ActionLabel = QStringLiteral("Open Project Settings");
        content.ActionTooltip = guidance.Fix;
        content.IsActionEnabled = true;
        content.IsOpeningSettings = true;
        content.Detail = guidance.Fix;
    }
    else
    {
        content.ActionLabel =
            guidance.IsOutOfDate == true ? QStringLiteral("Update setup") : QStringLiteral("Repair project");
        content.IsActionEnabled = repairBlocker.isEmpty() == true;
        content.ActionTooltip =
            content.IsActionEnabled == true
                ? QStringLiteral("Refreshes this project's build settings and caches for the current Ludus and "
                                 "tools, then builds and tests the project to confirm it works. It can take a few "
                                 "minutes the first time; you can keep working while it runs.")
                : repairBlocker;
        content.Detail = content.IsActionEnabled == true ? guidance.Fix : repairBlocker;
        paragraphs.append(content.ActionTooltip);
        paragraphs.append(QStringLiteral("Building, launching and debugging the game need a working setup; editing "
                                         "worlds and content does not."));
    }
    content.Details = paragraphs.join(QStringLiteral("\n\n"));
    content.Tooltip = QStringLiteral("%1\n\n%2").arg(content.Headline, content.Details);
    return content;
}

QString ReplaceResultCodeNames(const QString& text)
{
    QString replaced = text;
    for (int32 index = 0; index <= LAST_RESULT_CODE; ++index)
    {
        const ResultCode code = GetResultCode(index);
        replaced.replace(GetCodeName(code) + QStringLiteral(": "), DescribeResultCode(code) + QStringLiteral(": "));
    }
    return replaced;
}

bool ContainsResultCodeName(const QString& text)
{
    for (int32 index = 0; index <= LAST_RESULT_CODE; ++index)
    {
        const QString name = GetCodeName(GetResultCode(index));
        if (text.contains(name + QLatin1Char(':')) == true)
        {
            return true;
        }
        int32 capitals = 0;
        for (const QChar letter : name)
        {
            capitals += letter.isUpper() == true ? 1 : 0;
        }
        if (capitals >= IDENTIFIER_CAPITALS && text.contains(name) == true)
        {
            return true;
        }
    }
    return false;
}
} // namespace ludus::editor
