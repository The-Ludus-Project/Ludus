#include "internal/script_workspace.h"

#include "internal/code_editor.h"

#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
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

QString FormatScriptValue(const QJsonObject& local)
{
    enum class Kind
    {
        Nil,
        Boolean,
        Number,
        String,
        Opaque,
        Nonfinite
    };
    switch (static_cast<Kind>(local.value(QStringLiteral("kind")).toInt(-1)))
    {
        case Kind::Nil:
            return QStringLiteral("nil");
        case Kind::Boolean:
            return local.value(QStringLiteral("boolean")).toBool() == true ? QStringLiteral("true")
                                                                           : QStringLiteral("false");
        case Kind::Number:
            return QString::number(local.value(QStringLiteral("number")).toDouble());
        case Kind::String:
            return QStringLiteral("hex %1%2")
                .arg(local.value(QStringLiteral("bytes")).toString(),
                     local.value(QStringLiteral("truncated")).toBool() == true ? QStringLiteral("…") : QString());
        case Kind::Nonfinite:
            return QStringLiteral("unavailable (nonfinite)");
        case Kind::Opaque:
            return QStringLiteral("unavailable (opaque value)");
    }
    return QStringLiteral("unavailable");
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
    for (const QJsonValue& entry : Evidence_.value(QStringLiteral("programs")).toArray())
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

void ScriptWorkspace::refreshDebugInspection()
{
    const PlaySnapshot& play = Controller_->PlayState();
    const QJsonObject& status = play.ScriptStatus;
    const QString package = status.value(QStringLiteral("package")).toString();
    const QString execution = status.value(QStringLiteral("execution")).toString();
    const QString run = QString::number(play.Epoch) + QLatin1Char('/') + play.Generation + QLatin1Char('/') + package +
                        QLatin1Char('/') + execution;
    const bool isLive = play.Phase == PlayPhase::Running && play.DebuggerStopped == false;
    if (run != mDebugRun)
    {
        mDebugRun = run;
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
            else
            {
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
        const bool isVerified = isLive == true && hasCookedSource == true && point.IsInstalled == true &&
                                point.IsPending == false && point.ResolvedLine > 0;
        const QString description =
            isVerified == true ? QStringLiteral("Luau resolved line %1 → %2").arg(anchoredLine).arg(point.ResolvedLine)
            : isLive == false  ? QStringLiteral("Start Live Play to bind this breakpoint.")
            : hasCookedSource == false ? QStringLiteral("Save, cook, and reload the active script to bind.")
            : point.IsPending == true
                ? QStringLiteral("Waiting for the GameHost breakpoint reply.")
                : QStringLiteral("Luau did not resolve this line. Choose an executable statement.");
        markers.append(
        {
            .Line = isVerified == true ? point.ResolvedLine : anchoredLine,
            .IsVerified = isVerified,
            .Description = description,
        });
    }
    Text_->SetBreakpointMarkers(markers, Graph_ == false && Path_.isEmpty() == false);

    const bool isMoving = play.ScriptBusy == true && play.ScriptAction != QStringLiteral("inspect") &&
                          play.ScriptAction != QStringLiteral("breakpoint");
    if (isLive == false || isMoving == true || status.value(QStringLiteral("partial")).toBool() == false ||
        play.ScriptPaused == false || stop.isEmpty() == true)
    {
        mDisplayedStop.clear();
        mFrames.clear();
        mFrameAssets.clear();
        mLocals.clear();
        const QString waiting = outcome.isEmpty() == false
                                    ? QStringLiteral("Luau · ") + outcome
                                    : QStringLiteral("Luau · Waiting for a script invocation to pause.");
        mDebugInspection->Clear(play.ScriptMessage.isEmpty() == false ? play.ScriptMessage
                                : isLive == true ? waiting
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
            mLocals.clear();
            for (const QJsonValue& entry : status.value(QStringLiteral("frames")).toArray())
            {
                const QJsonObject frame = entry.toObject();
                const QString rawSource = frame.value(QStringLiteral("source")).toString();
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
                const foundation::int32 firstLine = cooked.value(QStringLiteral("first_line")).toInt();
                const QString function = frame.value(QStringLiteral("function")).toString();
                mFrameAssets.append(asset);
                mFrames.append(
                {
                    .Function = function.isEmpty() == true ? QStringLiteral("(anonymous)") : function,
                    .Path = path,
                    .Line =
                        isGenerated == false && firstLine > 0 && compiledLine > 0 ? compiledLine - firstLine + 2 : 0,
                    .Detail = QStringLiteral("%1:%2 · cooked asset").arg(rawSource).arg(compiledLine),
                    .Node = frame.value(QStringLiteral("node")).toString(),
                });
            }
            for (const QJsonValue& entry : status.value(QStringLiteral("locals")).toArray())
            {
                const QJsonObject local = entry.toObject();
                mLocals.append(
                    { .Name = local.value(QStringLiteral("name")).toString(), .Value = FormatScriptValue(local) });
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
            mDebugInspection->SetStop(identity,
                                      outcome.isEmpty() == true ? summary : summary + QStringLiteral(" · ") + outcome,
                                      mFrames);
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

    if (isLive == false || play.ScriptBusy == true || mPendingBreakpointPath.isEmpty() == false)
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
        if (mDebugRun != run || current.ScriptBusy == true || current.Phase != PlayPhase::Running ||
            current.DebuggerStopped == true || mPendingBreakpointPath.isEmpty() == false)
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
            const QJsonValue asset = isTemporaryRemoval == true ? QJsonValue(mTemporaryBreakpointAsset)
                                                                : Program_.value(QStringLiteral("asset"));
            const foundation::int32 firstLine =
                isTemporaryRemoval == true ? mTemporaryBreakpointFirstLine
                                           : getCookedProgram(asset).value(QStringLiteral("first_line")).toInt();
            const foundation::int32 anchoredLine =
                candidate.Anchor.isNull() == false ? candidate.Anchor.blockNumber() + 1 : candidate.Line;
            const foundation::int32 line =
                candidate.ShouldRemove == true && candidate.ResolvedLine > 0 ? candidate.ResolvedLine : anchoredLine;
            QJsonObject command = Cursor(QStringLiteral("breakpoint"));
            command.insert(QStringLiteral("asset"), asset);
            command.insert(QStringLiteral("line"), line + firstLine - 2);
            command.insert(QStringLiteral("enabled"), candidate.ShouldRemove == false);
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
    QString message =
        index == 0 ? QString() : QStringLiteral("The Luau provider copies locals for the top frame only.");
    if (hasLocation == false)
    {
        message += QStringLiteral(" Open the matching cooked source to see its paused line.");
    }
    else if (Graph_ == true && frame.Node.isEmpty() == true)
    {
        message +=
            QStringLiteral(" This compiled location has no authored node mapping. See the raw location in Call Stack.");
    }
    mDebugInspection->SetValues(index == 0 ? mLocals : QList<DebugValue>{}, message.trimmed());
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
