#include "internal/script_workspace.h"

#include "internal/code_editor.h"

#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QPushButton>
#include <QTableWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>

namespace ludus::editor
{
namespace
{
constexpr qsizetype MAX_SOURCE_BREAKPOINTS = 64;

// Bound one authored action even when a generated loop keeps stopping on the same node.
constexpr foundation::int32 MAX_NODE_STEPS = 64;

QJsonObject GetTopFrame(const QJsonObject& status)
{
    return status.value(QStringLiteral("frames")).toArray().at(0).toObject();
}

QString DescribeScriptOutcome(const QJsonObject& status)
{
    if (status.isEmpty() == true)
    {
        return {};
    }
    const QString tick = status.value(QStringLiteral("tick")).toString();
    const QJsonValue applied = status.value(QStringLiteral("applied"));
    const QJsonValue interactions = status.value(QStringLiteral("interactions"));
    QStringList details;
    if (tick.isEmpty() == false)
    {
        details.append(QStringLiteral("Committed tick %1").arg(tick));
    }
    if (interactions.isDouble() == true)
    {
        details.append(QStringLiteral("Interactions %1").arg(interactions.toInteger()));
    }
    if (applied.isDouble() == true)
    {
        details.append(QStringLiteral("Commands applied %1").arg(applied.toInteger()));
    }
    const QJsonValue staged = status.value(QStringLiteral("staged_commands"));
    if (staged.isDouble() == true)
    {
        details.append(QStringLiteral("Commands staged for this invocation %1").arg(staged.toInteger()));
    }
    const QJsonValue door = status.value(QStringLiteral("door_open"));
    if (door.isBool() == true)
    {
        details.append(door.toBool() == true ? QStringLiteral("Committed door state open")
                                             : QStringLiteral("Committed door state closed"));
    }
    if (status.value(QStringLiteral("faulted")).toBool() == true)
    {
        details.append(QStringLiteral("Script fault. %1 Restart behavior after inspecting the diagnostic.")
                           .arg(status.value(QStringLiteral("diagnostic")).toString()));
    }
    return details.join(QStringLiteral(" · "));
}
} // namespace

QJsonObject ScriptWorkspace::getCookedProgram(const QJsonValue& asset) const
{
    for (const QJsonValue entry : Evidence_.value(QStringLiteral("programs")).toArray())
    {
        const QJsonObject program = entry.toObject();
        if (program.value(QStringLiteral("asset")) == asset)
        {
            return program;
        }
    }
    return {};
}

void ScriptWorkspace::toggleSourceBreakpoint(foundation::int32 line)
{
    if (Path_.isEmpty() == true || Graph_ == true || line < 1)
    {
        return;
    }
    QList<ScriptBreakpoint>& points = mBreakpoints[Path_];
    for (qsizetype index = 0; index < points.size(); ++index)
    {
        ScriptBreakpoint& point = points[index];
        const foundation::int32 anchoredLine =
            point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
        if (anchoredLine != line && point.ResolvedLine != line)
        {
            continue;
        }
        if (point.IsInstalled == false && (mPendingBreakpointPath != Path_ || mPendingBreakpointLine != point.Line))
        {
            points.removeAt(index);
        }
        else
        {
            point.ShouldRemove = true;
            point.IsPending = true;
        }
        refreshDebugInspection();
        return;
    }
    if (points.size() < MAX_SOURCE_BREAKPOINTS)
    {
        const QTextBlock block = Text_->document()->findBlockByNumber(line - 1);
        points.append(ScriptBreakpoint{ .Anchor = QTextCursor(block), .Line = line });
        refreshDebugInspection();
    }
}

void ScriptWorkspace::runToCursor()
{
    const PlaySnapshot& play = Controller_->PlayState();
    if (play.ScriptPaused == false || play.ScriptBusy == true || Path_.isEmpty() == true || Graph_ == true ||
        MapsMatch() == false || mTemporaryBreakpointPath.isEmpty() == false)
    {
        return;
    }
    const foundation::int32 line = Text_->textCursor().blockNumber() + 1;
    QList<ScriptBreakpoint>& points = mBreakpoints[Path_];
    for (const ScriptBreakpoint& point : points)
    {
        const foundation::int32 anchoredLine =
            point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
        if (anchoredLine == line || point.ResolvedLine == line)
        {
            if (point.IsInstalled == true && point.ShouldRemove == false)
            {
                Send(QStringLiteral("continue"));
            }
            return;
        }
    }
    if (points.size() < MAX_SOURCE_BREAKPOINTS)
    {
        mTemporaryBreakpointPath = Path_;
        mTemporaryBreakpointAsset = Program_.value(QStringLiteral("asset")).toString();
        mTemporaryBreakpointFirstLine =
            getCookedProgram(mTemporaryBreakpointAsset).value(QStringLiteral("first_line")).toInt();
        mTemporaryBreakpointStop = play.ScriptStatus.value(QStringLiteral("stop")).toString();
        points.append(ScriptBreakpoint{ .Anchor = Text_->textCursor(), .Line = line, .IsTemporary = true });
        Refresh();
    }
}

void ScriptWorkspace::retireTemporaryBreakpoint(const QString& stop)
{
    if (mTemporaryBreakpointPath.isEmpty() == true || mTemporaryBreakpointStop == stop)
    {
        return;
    }
    for (ScriptBreakpoint& point : mBreakpoints[mTemporaryBreakpointPath])
    {
        if (point.IsTemporary == true)
        {
            point.ShouldRemove = true;
            point.IsPending = true;
        }
    }
    mTemporaryBreakpointStop = stop;
}

QJsonObject ScriptWorkspace::requestDebugSnapshot(const QString& command, const QJsonObject& arguments)
{
    return mDebugAdapter.Request({{QStringLiteral("type"), QStringLiteral("request")},
                                  {QStringLiteral("seq"), ++mDebugSequence},
                                  {QStringLiteral("command"), command},
                                  {QStringLiteral("arguments"), arguments}},
                                 mDisplayedStop);
}

void ScriptWorkspace::sendDebugExecution(const QString& command)
{
    Controller_->ScriptCommand(LuauDebugAdapter::MakeExecutionCommand(command, Controller_->PlayState().ScriptStatus));
}

void ScriptWorkspace::stepOverNode()
{
    const PlaySnapshot& play = Controller_->PlayState();
    if (Graph_ == false || play.CanDebugScripts() == false || play.ScriptBusy == true || play.ScriptPaused == false ||
        mNodeStep.Run.isEmpty() == false || MapsMatch() == false ||
        play.ScriptStatus.value(QStringLiteral("package")) != Evidence_.value(QStringLiteral("key")))
    {
        return;
    }
    const QJsonObject frame = GetTopFrame(play.ScriptStatus);
    const QString source = frame.value(QStringLiteral("source")).toString();
    const QString node = frame.value(QStringLiteral("node")).toString();
    const QString invocation = play.ScriptStatus.value(QStringLiteral("invocation_tick")).toString();
    if (source.section(QLatin1Char('/'), -1) != Program_.value(QStringLiteral("asset")).toString() ||
        node.isEmpty() == true || invocation.isEmpty() == true)
    {
        mNodeStepMessage = QStringLiteral("The current compiled location has no matching authored node. "
                                          "Use Over to step in the generated Luau.");
        showDebugFrame(false);
        return;
    }

    mNodeStep =
    {
        .Run = mDebugRun,
        .Invocation = invocation,
        .Stop = play.ScriptStatus.value(QStringLiteral("stop")).toString(),
        .Source = source,
        .Node = node,
        .Remaining = MAX_NODE_STEPS - 1,
    };
    mNodeStepMessage.clear();
    sendDebugExecution(QStringLiteral("next"));
}

bool ScriptWorkspace::advanceNodeStep(const QString& run, bool hasCookedSource)
{
    if (mNodeStep.Run.isEmpty() == true)
    {
        return false;
    }
    const PlaySnapshot& play = Controller_->PlayState();
    const QJsonObject& status = play.ScriptStatus;
    const QString stop = status.value(QStringLiteral("stop")).toString();
    const QJsonObject frame = GetTopFrame(status);
    const QString source = frame.value(QStringLiteral("source")).toString();
    const QString node = frame.value(QStringLiteral("node")).toString();
    if (mNodeStep.Run != run || hasCookedSource == false || Graph_ == false || play.CanDebugScripts() == false)
    {
        mNodeStep = {};
        return false;
    }
    if (play.ScriptBusy == true)
    {
        return true;
    }
    if (play.ScriptMessage.isEmpty() == false || play.ScriptPaused == false ||
        status.value(QStringLiteral("invocation_tick")).toString() != mNodeStep.Invocation ||
        status.value(QStringLiteral("reason")).toString() != QStringLiteral("step") || source != mNodeStep.Source ||
        source.section(QLatin1Char('/'), -1) != Program_.value(QStringLiteral("asset")).toString() ||
        (node.isEmpty() == false && node != mNodeStep.Node))
    {
        mNodeStep = {};
        return false;
    }
    if (stop == mNodeStep.Stop)
    {
        return true;
    }
    if (mNodeStep.Remaining == 0)
    {
        mNodeStep = {};
        mNodeStepMessage = QStringLiteral("Step Over Node reached the compiled step limit. "
                                          "Inspect the raw location or use Over to continue.");
        return false;
    }
    mNodeStep.Stop = stop;
    --mNodeStep.Remaining;
    QTimer::singleShot(0, this, [this, run, stop]() {
        const PlaySnapshot& current = Controller_->PlayState();
        if (mNodeStep.Run == run && mNodeStep.Stop == stop && current.ScriptBusy == false &&
            current.CanDebugScripts() == true && current.ScriptPaused == true &&
            current.ScriptStatus.value(QStringLiteral("stop")).toString() == stop && MapsMatch() == true)
        {
            sendDebugExecution(QStringLiteral("next"));
        }
    });
    return true;
}

void ScriptWorkspace::refreshDebugInspection()
{
    const PlaySnapshot& play = Controller_->PlayState();
    const QJsonObject& status = play.ScriptStatus;
    const QString package = status.value(QStringLiteral("package")).toString();
    const QString execution = status.value(QStringLiteral("execution")).toString();
    const QString run = QString::number(play.Epoch) + QLatin1Char('/') + play.Generation + QLatin1Char('/') + package +
                        QLatin1Char('/') + execution + QLatin1Char('/') +
                        status.value(QStringLiteral("session")).toString();
    const bool isLive = play.CanDebugScripts();
    // Editor Pause without a suspended script keeps installed breakpoints but accepts no debugger command.
    const bool isHeld = isLive == false && play.DebuggerStopped == false && play.Phase == PlayPhase::Paused;
    if (run != mDebugRun)
    {
        mDebugRun = run;
        mNodeStep = {};
        mNodeStepMessage.clear();
        mPendingBreakpointPath.clear();
        mTemporaryBreakpointPath.clear();
        mTemporaryBreakpointStop.clear();
        for (QList<ScriptBreakpoint>& points : mBreakpoints)
        {
            points.removeIf(
                [](const ScriptBreakpoint& point) { return point.ShouldRemove == true || point.IsTemporary == true; });
            for (ScriptBreakpoint& point : points)
            {
                point.IsPending = true;
                point.IsInstalled = false;
                point.ResolvedLine = 0;
                point.BindingMessage.clear();
            }
        }
    }

    if (mPendingBreakpointPath.isEmpty() == false && play.ScriptBusy == false)
    {
        QList<ScriptBreakpoint>& points = mBreakpoints[mPendingBreakpointPath];
        for (qsizetype index = 0; index < points.size(); ++index)
        {
            ScriptBreakpoint& point = points[index];
            if (point.Line != mPendingBreakpointLine)
            {
                continue;
            }
            const foundation::int32 resolved = status.value(QStringLiteral("resolved_line")).toInt();
            if (mWasPendingBreakpointRemoval == true && play.ScriptMessage.isEmpty() == true)
            {
                if (point.IsTemporary == true)
                {
                    mTemporaryBreakpointPath.clear();
                }
                points.removeAt(index);
            }
            else if (mWasPendingBreakpointRemoval == true)
            {
                point.ShouldRemove = false;
                point.IsPending = false;
                point.BindingMessage = play.ScriptMessage + QStringLiteral(" Toggle the breakpoint again to retry.");
            }
            else
            {
                point.BindingMessage = play.ScriptMessage;
                point.IsInstalled = resolved > 0 && play.ScriptMessage.isEmpty() == true;
                point.ResolvedLine = point.IsInstalled == true ? resolved - mPendingBreakpointFirstLine + 2 : 0;
                point.IsPending =
                    point.ShouldRemove == true && point.IsInstalled == true && mWasPendingBreakpointRemoval == false;
                if (point.IsTemporary == true && point.ShouldRemove == false)
                {
                    if (point.IsInstalled == true)
                    {
                        const QString plannedStop = mTemporaryBreakpointStop;
                        QTimer::singleShot(0, this, [this, plannedStop, run]() {
                            const PlaySnapshot& current = Controller_->PlayState();
                            if (mDebugRun == run && current.ScriptPaused == true && current.ScriptBusy == false &&
                                current.ScriptStatus.value(QStringLiteral("stop")).toString() == plannedStop)
                            {
                                Send(QStringLiteral("continue"));
                            }
                        });
                    }
                    else
                    {
                        mTemporaryBreakpointPath.clear();
                        points.removeAt(index);
                    }
                }
            }
            break;
        }
        mPendingBreakpointPath.clear();
    }

    const QString stop = status.value(QStringLiteral("stop")).toString();
    const QString outcome = DescribeScriptOutcome(status);
    if (play.ScriptBusy == false)
    {
        retireTemporaryBreakpoint(stop);
    }
    const bool hasCookedSource = package.isEmpty() == false &&
                                 package == Evidence_.value(QStringLiteral("key")).toString() && MapsMatch() == true;
    QList<CodeBreakpointMarker> markers;
    const QList<ScriptBreakpoint> points = mBreakpoints.value(Path_);
    for (const ScriptBreakpoint& point : points)
    {
        const foundation::int32 anchoredLine =
            point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
        const bool isVerified = (isLive == true || isHeld == true) && hasCookedSource == true &&
                                point.IsInstalled == true && point.IsPending == false && point.ResolvedLine > 0;
        const QString description =
            isLive == false && isHeld == false ? QStringLiteral("Start Live Play to bind this breakpoint.")
            : hasCookedSource == false         ? QStringLiteral("Save, cook, and reload the active script to bind.")
            : isHeld == true && point.IsPending == true
                ? QStringLiteral("Resume Live Play to apply this breakpoint change.")
            : point.IsPending == true                 ? QStringLiteral("Waiting for the GameHost breakpoint reply.")
            : point.BindingMessage.isEmpty() == false ? point.BindingMessage
            : isVerified == true
                ? QStringLiteral("Luau resolved line %1 → %2").arg(anchoredLine).arg(point.ResolvedLine)
                : QStringLiteral("Luau did not resolve this line. Choose an executable statement.");
        markers.append(
        {
            .Line = isVerified == true ? point.ResolvedLine : anchoredLine,
            .IsVerified = isVerified,
            .Description = description,
        });
    }
    Text_->SetBreakpointMarkers(markers, Graph_ == false && Path_.isEmpty() == false);

    const bool isSteppingNode = advanceNodeStep(run, hasCookedSource);
    mStepOverNode->setEnabled(isLive == true && hasCookedSource == true && Graph_ == true && play.ScriptBusy == false &&
                              play.ScriptPaused == true && isSteppingNode == false);
    const bool isMoving =
        isSteppingNode == true || (play.ScriptBusy == true && play.ScriptAction != QStringLiteral("inspect") &&
                                   play.ScriptAction != QStringLiteral("breakpoint"));
    if (isLive == false || isMoving == true || status.value(QStringLiteral("partial")).toBool() == false ||
        play.ScriptPaused == false || stop.isEmpty() == true)
    {
        mDisplayedStop.clear();
        mFrames.clear();
        mFrameAssets.clear();
        mFrameIds.clear();
        mCompiledLines.clear();
        mDebugAdapter.SetSnapshot({}, {});
        const QString waiting = isSteppingNode == true ? QStringLiteral("Luau · Stepping to the next authored node…")
                                : outcome.isEmpty() == false
                                    ? QStringLiteral("Luau · ") + outcome
                                    : QStringLiteral("Luau · Waiting for a script invocation to pause.");
        mDebugInspection->Clear(play.ScriptMessage.isEmpty() == false ? play.ScriptMessage
                                : isLive == true                      ? waiting
                                : isHeld == true
                                    ? QStringLiteral("Luau · Live Play is paused with no script stopped. Step to a "
                                                     "script breakpoint, or Resume, to debug scripts.") +
                                          (outcome.isEmpty() == false ? QStringLiteral(" · ") + outcome : QString())
                                    : QStringLiteral("Luau · Start Live Play to debug scripts."));
        Text_->SetDebugLocation(0, {});
    }
    else
    {
        const QString identity = run + QLatin1Char('/') + stop;
        if (identity != mDisplayedStop)
        {
            mDisplayedStop = identity;
            mFrames.clear();
            mFrameAssets.clear();
            mFrameIds.clear();
            mCompiledLines.clear();
            mDebugAdapter.SetSnapshot(identity, status);
            const QJsonObject stack =
                requestDebugSnapshot(QStringLiteral("stackTrace"),
                                     {{QStringLiteral("threadId"), LuauDebugAdapter::INVOCATION_THREAD_ID}});
            const QJsonArray frames =
                stack.value(QStringLiteral("body")).toObject().value(QStringLiteral("stackFrames")).toArray();
            for (const QJsonValue entry : frames)
            {
                const QJsonObject frame = entry.toObject();
                const QJsonObject source = frame.value(QStringLiteral("source")).toObject();
                const QString rawSource = source.value(QStringLiteral("name")).toString();
                const QString asset = rawSource.section(QLatin1Char('/'), -1);
                const QJsonObject cooked = getCookedProgram(asset);
                QString path;
                bool isGenerated = false;
                for (foundation::int32 index = 0; index < Assets_->count(); ++index)
                {
                    const QJsonObject program = Assets_->itemData(index).toJsonObject();
                    if (program.value(QStringLiteral("asset")).toString() == asset)
                    {
                        const QString packagePath =
                            QDir(Root_).absoluteFilePath(Sidecar_.value(QStringLiteral("package")).toString());
                        isGenerated = program.contains(QStringLiteral("graph"));
                        const QString relative = program.value(QStringLiteral("source"))
                                                     .toString(program.value(QStringLiteral("graph")).toString());
                        path = QFileInfo(QFileInfo(packagePath).absoluteDir().filePath(relative)).canonicalFilePath();
                        break;
                    }
                }
                const foundation::int32 compiledLine = frame.value(QStringLiteral("line")).toInt();
                mCompiledLines.append(compiledLine);
                const foundation::int32 firstLine = cooked.value(QStringLiteral("first_line")).toInt();
                mFrameIds.append(frame.value(QStringLiteral("id")).toInt());
                mFrameAssets.append(asset);
                mFrames.append(
                {
                    .Function = frame.value(QStringLiteral("name")).toString(),
                    .Path = path,
                    .Line =
                        isGenerated == false && firstLine > 0 && compiledLine > 0 ? compiledLine - firstLine + 2 : 0,
                    .Detail = QStringLiteral("%1:%2 · cooked asset").arg(rawSource).arg(compiledLine),
                    .Node = source.value(QStringLiteral("adapterData")).toString(),
                });
            }
            const QString reason = status.value(QStringLiteral("reason")).toString(QStringLiteral("safepoint"));
            const QString invocation = status.value(QStringLiteral("invocation_tick")).toString();
            const QString summary =
                QStringLiteral(
                    "Luau · %1 · script invocation paused (effects unpublished) · execution %2 · stop %3%4%5")
                    .arg(reason,
                         execution,
                         stop,
                         invocation.isEmpty() == false ? QStringLiteral(" · invocation tick ") + invocation : QString(),
                         status.value(QStringLiteral("truncated")).toBool() == true
                             ? QStringLiteral(" · Snapshot truncated")
                             : QString());
            const DebugStopPresentation stopPresentation
            {
                .Identity = identity,
                .Summary = outcome.isEmpty() == true ? summary : summary + QStringLiteral(" · ") + outcome,
                .Announcement = QStringLiteral("Luau %1").arg(reason),
            };
            mDebugInspection->SetStop(stopPresentation, mFrames);
            showDebugFrame(true);
        }
        else
        {
            const foundation::int32 index = mDebugInspection->GetFrameIndex();
            if (index >= 0 && index < mFrames.size() && mFrames.at(index).Path == Path_ && hasCookedSource == true &&
                Graph_ == false)
            {
                Text_->SetDebugLocation(mFrames.at(index).Line, mDebugInspection->GetInlineValues());
            }
            else
            {
                Text_->SetDebugLocation(0, {});
            }
        }
    }

    if (isLive == false || isSteppingNode == true || play.ScriptBusy == true ||
        mPendingBreakpointPath.isEmpty() == false)
    {
        return;
    }
    if (Path_.isEmpty() == false && play.ScriptMessage.isEmpty() == true &&
        (status.isEmpty() == true ||
         (play.ScriptPaused == true && status.value(QStringLiteral("partial")).toBool() == false)))
    {
        QTimer::singleShot(0, this, [this]() {
            const PlaySnapshot& current = Controller_->PlayState();
            if (current.ScriptMessage.isEmpty() == true &&
                (current.ScriptStatus.isEmpty() == true ||
                 (current.ScriptPaused == true &&
                  current.ScriptStatus.value(QStringLiteral("partial")).toBool() == false)))
            {
                Send(QStringLiteral("inspect"));
            }
        });
    }
    const QList<ScriptBreakpoint> temporaryPoints = mBreakpoints.value(mTemporaryBreakpointPath);
    for (const ScriptBreakpoint& point : temporaryPoints)
    {
        if (point.IsTemporary == true && point.ShouldRemove == true && point.IsPending == true)
        {
            queueBreakpoint(mTemporaryBreakpointPath, point.Line, true);
            return;
        }
    }
    if (hasCookedSource == true && Graph_ == false)
    {
        for (const ScriptBreakpoint& point : points)
        {
            if (point.IsPending == true)
            {
                queueBreakpoint(Path_, point.Line, false);
                return;
            }
        }
    }
}

void ScriptWorkspace::queueBreakpoint(const QString& path, foundation::int32 requestedLine, bool isTemporaryRemoval)
{
    const QString run = mDebugRun;
    QTimer::singleShot(0, this, [this, path, requestedLine, isTemporaryRemoval, run]() {
        const PlaySnapshot& current = Controller_->PlayState();
        if (mDebugRun != run || current.ScriptBusy == true || current.CanDebugScripts() == false ||
            mPendingBreakpointPath.isEmpty() == false)
        {
            return;
        }
        if (isTemporaryRemoval == false &&
            (Path_ != path || MapsMatch() == false ||
             current.ScriptStatus.value(QStringLiteral("package")) != Evidence_.value(QStringLiteral("key"))))
        {
            return;
        }
        for (const ScriptBreakpoint& candidate : mBreakpoints.value(path))
        {
            if (candidate.Line != requestedLine || candidate.IsPending == false)
            {
                continue;
            }
            if (candidate.ShouldRemove == true && candidate.ResolvedLine > 0)
            {
                QList<ScriptBreakpoint>& points = mBreakpoints[path];
                for (const ScriptBreakpoint& point : points)
                {
                    if (point.ShouldRemove == false && point.IsInstalled == true &&
                        point.ResolvedLine == candidate.ResolvedLine)
                    {
                        points.removeIf(
                            [requestedLine](const ScriptBreakpoint& entry) { return entry.Line == requestedLine; });
                        if (candidate.IsTemporary == true)
                        {
                            mTemporaryBreakpointPath.clear();
                        }
                        refreshDebugInspection();
                        return;
                    }
                }
            }
            const QJsonValue asset = isTemporaryRemoval == true ? QJsonValue(mTemporaryBreakpointAsset)
                                                                : Program_.value(QStringLiteral("asset"));
            const foundation::int32 firstLine =
                isTemporaryRemoval == true ? mTemporaryBreakpointFirstLine
                                           : getCookedProgram(asset).value(QStringLiteral("first_line")).toInt();
            const foundation::int32 anchoredLine =
                candidate.Anchor.isNull() == false ? candidate.Anchor.blockNumber() + 1 : candidate.Line;
            const foundation::int32 line =
                candidate.ShouldRemove == true && candidate.ResolvedLine > 0 ? candidate.ResolvedLine : anchoredLine;
            const QJsonObject breakpoint{{QStringLiteral("line"), line + firstLine - 2}};
            const QJsonObject command = LuauDebugAdapter::MakeBreakpointChange(asset.toString(),
                                                                               breakpoint,
                                                                               candidate.ShouldRemove == false,
                                                                               current.ScriptStatus);
            mPendingBreakpointPath = path;
            mPendingBreakpointLine = candidate.Line;
            mPendingBreakpointFirstLine = firstLine;
            mWasPendingBreakpointRemoval = candidate.ShouldRemove;
            Controller_->ScriptCommand(command);
            break;
        }
    });
}

void ScriptWorkspace::showDebugFrame(bool shouldReveal)
{
    const foundation::int32 index = mDebugInspection->GetFrameIndex();
    if (index < 0 || index >= mFrames.size())
    {
        mDebugInspection->SetValues({}, {});
        return;
    }
    const DebugFrameLocation frame = mFrames.at(index);
    const bool hasLocation = frame.Path == Path_ && MapsMatch() == true &&
                             Controller_->PlayState().ScriptStatus.value(QStringLiteral("package")) ==
                                 Evidence_.value(QStringLiteral("key"));
    const QJsonObject scope =
        requestDebugSnapshot(QStringLiteral("scopes"), {{QStringLiteral("frameId"), mFrameIds.at(index)}});
    const QJsonObject locals =
        scope.value(QStringLiteral("body")).toObject().value(QStringLiteral("scopes")).toArray().at(0).toObject();
    QList<DebugValue> values;
    if (locals.isEmpty() == false)
    {
        const QJsonObject reply = requestDebugSnapshot(
            QStringLiteral("variables"),
            {{QStringLiteral("variablesReference"), locals.value(QStringLiteral("variablesReference"))}});
        for (const QJsonValue entry :
             reply.value(QStringLiteral("body")).toObject().value(QStringLiteral("variables")).toArray())
        {
            const QJsonObject variable = entry.toObject();
            values.append(
            {
                .Name = variable.value(QStringLiteral("name")).toString(),
                .Value = variable.value(QStringLiteral("value")).toString(),
            });
        }
    }
    QString message = scope.value(QStringLiteral("message")).toString();
    if (hasLocation == false)
    {
        message += QStringLiteral(" Open the matching cooked source to see its paused line.");
    }
    else if (Graph_ == true && frame.Node.isEmpty() == true)
    {
        message +=
            QStringLiteral(" This compiled location has no authored node mapping. See the raw location in Call Stack.");
    }
    if (mNodeStepMessage.isEmpty() == false)
    {
        message += QLatin1Char(' ') + mNodeStepMessage;
    }
    mDebugInspection->SetValues(values, message.trimmed());
    refreshGeneratedSource();
    if (hasLocation == false || shouldReveal == false)
    {
        return;
    }
    if (Graph_ == true)
    {
        for (foundation::int32 row = 0; row < Nodes_->rowCount(); ++row)
        {
            QTableWidgetItem* itemOrNull = Nodes_->item(row, 0);
            if (itemOrNull != nullptr && itemOrNull->text() == frame.Node)
            {
                Nodes_->selectRow(row);
                Nodes_->scrollToItem(itemOrNull);
                break;
            }
        }
        return;
    }
    const QTextBlock block = Text_->document()->findBlockByNumber(frame.Line - 1);
    if (frame.Line > 0 && block.isValid() == true)
    {
        Text_->RevealTextCursor(QTextCursor(block));
    }
}
} // namespace ludus::editor
