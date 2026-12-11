#include "internal/native_debug_workspace.h"

#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_file_document.h"
#include "internal/controller.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLineEdit>
#include <QPushButton>
#include <QTextBlock>
#include <QTextDocument>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
#if defined(Q_OS_LINUX)
constexpr int AUTHORIZATION_TIMEOUT_MILLISECONDS = 5000;
#endif
constexpr int MAX_FRAMES = 32;
constexpr int MAX_VALUES = 64;
constexpr qsizetype MAX_BREAKPOINTS = 64;
constexpr qsizetype MAX_VALUE_UNITS = 256;
constexpr int MAX_BREAKPOINT_INPUT = 256;

QJsonObject MakeAttachArguments(qint64 pid)
{
    return {
        {QStringLiteral("pid"), pid},
        {QStringLiteral("initCommands"),
         QJsonArray{QStringLiteral("settings set symbols.enable-external-lookup false")}},
    };
}

bool IsNativeCode(const CodeDocumentTab& tab)
{
    const CodeLanguage language = tab.GetEditor().GetLanguage();
    return language == CodeLanguage::C || language == CodeLanguage::Cpp;
}
} // namespace

NativeDebugWorkspace::NativeDebugWorkspace(EditorController& inoutController,
                                           CodeEditorArea& inoutCodeArea,
                                           QWidget* parentOrNull)
    : QWidget(parentOrNull), mController(inoutController), mCodeArea(inoutCodeArea),
      mInspection(new DebugInspection(this)), mAttach(new QPushButton(QStringLiteral("Attach to Live Play"), this)),
      mDisconnect(new QPushButton(QStringLiteral("Disconnect"), this)),
      mRunToCursor(new QPushButton(QStringLiteral("Run to Cursor"), this)),
      mBreakpointOptions(new QPushButton(QStringLiteral("Breakpoint Details"), this))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* controls = new QHBoxLayout;
    layout->addLayout(controls);
    controls->addWidget(mAttach);
    controls->addWidget(mDisconnect);
    controls->addWidget(mBreakpointOptions);
    controls->addStretch();
    QHBoxLayout* execution = new QHBoxLayout;
    layout->addLayout(execution);
    const QStringList labels{QStringLiteral("Continue"),
                             QStringLiteral("Into"),
                             QStringLiteral("Over"),
                             QStringLiteral("Out")};
    const QStringList commands{QStringLiteral("continue"),
                               QStringLiteral("stepIn"),
                               QStringLiteral("next"),
                               QStringLiteral("stepOut")};
    for (qsizetype index = 0; index < labels.size(); ++index)
    {
        QPushButton* button = new QPushButton(labels.at(index), this);
        const QString command = commands.at(index);
        execution->addWidget(button);
        mSteps.append(button);
        connect(button, &QPushButton::clicked, this, [this, command]() { step(command); });
    }
    execution->addWidget(mRunToCursor);
    execution->addStretch();
    layout->addWidget(mInspection);

#if defined(Q_OS_LINUX)
    mAuthorizationTimeout.setSingleShot(true);
    connect(&mAuthorizationTimeout, &QTimer::timeout, this, [this]() {
        mFailure = QStringLiteral(
            "GameHost did not authorize lldb-dap. Rebuild Live Play with the current SDK, then reattach.");
        detach();
    });
    connect(&mController,
            &EditorController::NativeDebuggerAuthorization,
            this,
            [this](const QString& request, bool isAuthorized, const QString& message) {
                if (request != mAuthorizationRequest || mIsDisconnecting == true)
                {
                    return;
                }
                mAuthorizationRequest.clear();
                mAuthorizationTimeout.stop();
                if (isAuthorized == true)
                {
                    static_cast<void>(mClient.Request(QStringLiteral("attach"), MakeAttachArguments(mPid)));
                }
                else
                {
                    mFailure = message + QStringLiteral(" · Rebuild the GameHost with the current SDK and reattach.");
                    detach();
                }
            });
#endif
    connect(&mController, &EditorController::StateChanged, this, &NativeDebugWorkspace::refreshPlay);
    connect(&mCodeArea, &CodeEditorArea::TabsChanged, this, &NativeDebugWorkspace::bindTabs);
    connect(&mCodeArea, &CodeEditorArea::ActiveTabChanged, this, &NativeDebugWorkspace::updateControls);
    connect(mAttach, &QPushButton::clicked, this, &NativeDebugWorkspace::attach);
    connect(mDisconnect, &QPushButton::clicked, this, &NativeDebugWorkspace::detach);
    connect(mRunToCursor, &QPushButton::clicked, this, &NativeDebugWorkspace::runToCursor);
    connect(mBreakpointOptions, &QPushButton::clicked, this, &NativeDebugWorkspace::editBreakpoint);
    connect(mInspection, &DebugInspection::FrameChanged, this, &NativeDebugWorkspace::requestFrame);
    connect(mInspection, &DebugInspection::ValuesChanged, this, &NativeDebugWorkspace::paintDebugState);
    connect(&mClient, &DapClient::Started, this, [this]() {
        static_cast<void>(mClient.Request(QStringLiteral("initialize"),
                                          {{QStringLiteral("adapterID"), QStringLiteral("lldb")},
                                           {QStringLiteral("clientID"), QStringLiteral("ludus")},
                                           {QStringLiteral("linesStartAt1"), true},
                                           {QStringLiteral("columnsStartAt1"), true},
                                           {QStringLiteral("pathFormat"), QStringLiteral("path")},
                                           {QStringLiteral("supportsVariablePaging"), true}}));
    });
    connect(&mClient, &DapClient::Event, this, &NativeDebugWorkspace::onEvent);
    connect(&mClient, &DapClient::Reply, this, &NativeDebugWorkspace::onReply);
    connect(&mClient, &DapClient::Ended, this, [this](const QString& message) {
#if defined(Q_OS_LINUX)
        if (mController.PlayState().HostPid == mPid && mController.PlayState().Epoch == mPlayEpoch)
        {
            static_cast<void>(mController.AuthorizeNativeDebugger(0));
        }
#endif
        mAuthorizationTimeout.stop();
        mAuthorizationRequest.clear();
        mIsConfigured = false;
        mIsDisconnecting = false;
        mPid = 0;
        mBreakpointRequests.clear();
        mLatestBreakpointRequests.clear();
        mTemporaryPath.clear();
        mTemporaryRequest = 0;
        for (QList<Breakpoint>& points : mBreakpoints)
        {
            points.removeIf([](const Breakpoint& point) { return point.IsTemporary; });
            for (Breakpoint& point : points)
            {
                point.IsVerified = false;
                point.ResolvedLine = 0;
                point.AdapterId = 0;
                point.Message.clear();
            }
        }
        clearStop(mFailure.isEmpty() == true ? message : mFailure);
        mFailure.clear();
    });
    clearStop(QStringLiteral("Native C/C++ · Start Live Play, then attach lldb-dap to its GameHost."));
    bindTabs();
    refreshPlay();
}

void NativeDebugWorkspace::attach()
{
    const PlaySnapshot& play = mController.PlayState();
    if (play.ScriptPaused == true)
    {
        clearStop(QStringLiteral("Continue the paused Luau invocation in Scripts before attaching lldb-dap."));
        return;
    }
    const QString program = FindPinnedLldbDap();
    if (program.isEmpty() == true)
    {
        clearStop(QStringLiteral("Install lldb-dap from the project's pinned LLVM and attach again."));
        return;
    }
    if (mClient.IsActive() == true)
    {
        return;
    }
    if (play.HostPid <= 0 && mController.CanPlay() == true)
    {
        mShouldAttachOnPlay = true;
        clearStop(QStringLiteral("Building Live Play for native debugging…"));
        mController.Play();
        return;
    }
    if (play.HostPid <= 0)
    {
        return;
    }
    mShouldAttachOnPlay = false;
    mPid = play.HostPid;
    mPlayEpoch = play.Epoch;
    clearStop(QStringLiteral("Attaching to GameHost PID %1…").arg(mPid));
    mClient.Start(program);
    updateControls();
}

void NativeDebugWorkspace::detach()
{
    if (mClient.IsActive() == true && mIsDisconnecting == false)
    {
        mIsDisconnecting = true;
        clearStop(QStringLiteral("Disconnecting from native GameHost…"));
        mClient.Disconnect(false);
    }
}

void NativeDebugWorkspace::refreshPlay()
{
    const PlaySnapshot& play = mController.PlayState();
    const QString project = mController.State().DescriptorPath;
    if (project != mProject)
    {
        mProject = project;
        mBreakpoints.clear();
        mDirtyBreakpointPaths.clear();
        detach();
        paintDebugState();
    }
    if (mPid > 0 && (mPid != play.HostPid || mPlayEpoch != play.Epoch ||
                     (play.Phase != PlayPhase::Running && play.Phase != PlayPhase::Paused)))
    {
        detach();
    }
    if (mShouldAttachOnPlay == true)
    {
        if (play.HostPid > 0 && (play.Phase == PlayPhase::Running || play.Phase == PlayPhase::Paused))
        {
            attach();
        }
        else if (play.Phase == PlayPhase::Stopped)
        {
            mShouldAttachOnPlay = false;
            clearStop(QStringLiteral("Live Play did not start. Check the Play output, then retry."));
        }
    }
    updateControls();
}

void NativeDebugWorkspace::bindTabs()
{
    for (CodeDocumentTab* tab : mCodeArea.GetTabs())
    {
        if (IsNativeCode(*tab) == false)
        {
            continue;
        }
        const QString path = tab->GetPath();
        if (mBreakpoints.contains(path) == true)
        {
            if (tab->IsDirty() == true)
            {
                mDirtyBreakpointPaths.insert(path);
            }
            else if (mDirtyBreakpointPaths.remove(path) == true)
            {
                sendBreakpoints(path);
            }
        }
        if (tab->property("nativeDebugBound").toBool() == true)
        {
            continue;
        }
        tab->setProperty("nativeDebugBound", true);
        CodeEditor& editor = tab->GetEditor();
        mInspection->BindStackShortcut(editor);
        if (mBreakpoints.contains(path) == true)
        {
            for (Breakpoint& point : mBreakpoints[path])
            {
                if (point.Anchor.isNull() == true)
                {
                    point.Anchor = QTextCursor(editor.document()->findBlockByNumber(point.Line - 1));
                }
            }
        }
        connect(editor.document(), &QObject::destroyed, this, [this, path]() {
            if (mBreakpoints.contains(path) == false)
            {
                return;
            }
            for (Breakpoint& point : mBreakpoints[path])
            {
                if (point.Anchor.isNull() == false)
                {
                    point.Line = point.Anchor.blockNumber() + 1;
                }
                point.Anchor = {};
            }
        });
        connect(&editor, &CodeEditor::ToggleBreakpointRequested, this, [this, tab]() {
            toggleBreakpoint(*tab, tab->GetEditor().textCursor().blockNumber() + 1);
        });
        connect(&editor, &CodeEditor::BreakpointLineRequested, this, [this, tab](int line) {
            toggleBreakpoint(*tab, line);
        });
        connect(&tab->GetController(),
                &CodeDocumentController::DraftTextChanged,
                this,
                &NativeDebugWorkspace::paintDebugState);
    }
    paintDebugState();
    updateControls();
}

void NativeDebugWorkspace::toggleBreakpoint(CodeDocumentTab& inoutTab, int line, bool isTemporary)
{
    CodeEditor& editor = inoutTab.GetEditor();
    const QTextBlock block = editor.document()->findBlockByNumber(line - 1);
    if (line < 1 || block.isValid() == false || IsNativeCode(inoutTab) == false)
    {
        return;
    }
    const QString path = inoutTab.GetPath();
    QList<Breakpoint>& points = mBreakpoints[path];
    for (qsizetype index = 0; index < points.size(); ++index)
    {
        const Breakpoint& point = points.at(index);
        const int anchored = point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
        if (line == anchored || line == point.ResolvedLine)
        {
            if (isTemporary == true)
            {
                if (point.IsVerified == true && point.Condition.isEmpty() == true &&
                    point.LogMessage.isEmpty() == true && point.HitCondition.isEmpty() == true)
                {
                    step(QStringLiteral("continue"));
                }
                return;
            }
            points.removeAt(index);
            sendBreakpoints(path);
            paintDebugState();
            return;
        }
    }
    if (points.size() == MAX_BREAKPOINTS)
    {
        return;
    }
    Breakpoint point;
    point.Anchor = QTextCursor(block);
    point.Line = line;
    point.IsTemporary = isTemporary;
    points.append(point);
    if (isTemporary == true)
    {
        mTemporaryPath = path;
    }
    sendBreakpoints(path);
    paintDebugState();
}

void NativeDebugWorkspace::editBreakpoint()
{
    CodeDocumentTab* tabOrNull = mCodeArea.GetActiveTabOrNull();
    if (tabOrNull == nullptr || IsNativeCode(*tabOrNull) == false)
    {
        return;
    }
    const QString path = tabOrNull->GetPath();
    const int line = tabOrNull->GetEditor().textCursor().blockNumber() + 1;
    const QList<Breakpoint> points = mBreakpoints.value(path);
    Breakpoint selected;
    for (const Breakpoint& point : points)
    {
        const int anchored = point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
        if ((anchored == line || point.ResolvedLine == line) && point.IsTemporary == false)
        {
            selected = point;
            break;
        }
    }
    if (selected.Line == 0)
    {
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Native Breakpoint Details"));
    QFormLayout* layout = new QFormLayout(&dialog);
    QLineEdit* condition = new QLineEdit(selected.Condition, &dialog);
    QLineEdit* hits = new QLineEdit(selected.HitCondition, &dialog);
    QLineEdit* log = new QLineEdit(selected.LogMessage, &dialog);
    for (QLineEdit* field : {condition, hits, log})
    {
        field->setMaxLength(MAX_BREAKPOINT_INPUT);
    }
    layout->addRow(QStringLiteral("Condition"), condition);
    layout->addRow(QStringLiteral("Hit condition"), hits);
    layout->addRow(QStringLiteral("Log message"), log);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted && mBreakpoints.contains(path) == true)
    {
        for (Breakpoint& point : mBreakpoints[path])
        {
            if (point.Line == selected.Line && point.IsTemporary == false)
            {
                point.Condition = condition->text();
                point.HitCondition = hits->text();
                point.LogMessage = log->text();
                sendBreakpoints(path);
                paintDebugState();
                break;
            }
        }
    }
}

void NativeDebugWorkspace::sendBreakpoints(const QString& path)
{
    if (mIsConfigured == false || mIsDisconnecting == true || mClient.IsActive() == false)
    {
        return;
    }
    for (const CodeDocumentTab* tab : mCodeArea.GetTabs())
    {
        if (tab->GetPath() == path && tab->IsDirty() == true)
        {
            return;
        }
    }
    QList<int> lines;
    QJsonArray entries;
    for (Breakpoint& point : mBreakpoints[path])
    {
        if (point.Anchor.isNull() == false)
        {
            point.Line = point.Anchor.blockNumber() + 1;
        }
        point.IsVerified = false;
        point.ResolvedLine = 0;
        point.AdapterId = 0;
        QJsonObject entry{{QStringLiteral("line"), point.Line}};
        point.Message = QStringLiteral("Waiting for lldb-dap to resolve this breakpoint.");
        const QHash<QString, QString> capabilities{
            {QStringLiteral("condition"), QStringLiteral("supportsConditionalBreakpoints")},
            {QStringLiteral("hitCondition"), QStringLiteral("supportsHitConditionalBreakpoints")},
            {QStringLiteral("logMessage"), QStringLiteral("supportsLogPoints")},
        };
        const QHash<QString, QString> fields{
            {QStringLiteral("condition"), point.Condition},
            {QStringLiteral("hitCondition"), point.HitCondition},
            {QStringLiteral("logMessage"), point.LogMessage},
        };
        bool isSupported = true;
        for (QHash<QString, QString>::const_iterator field = fields.constBegin(); field != fields.constEnd(); ++field)
        {
            if (field.value().isEmpty() == false)
            {
                if (mCapabilities.value(capabilities.value(field.key())).toBool() == false)
                {
                    isSupported = false;
                    point.Message = QStringLiteral("This lldb-dap does not support %1. Clear it in Breakpoint Details.")
                                        .arg(field.key());
                    break;
                }
                entry.insert(field.key(), field.value());
            }
        }
        if (isSupported == true)
        {
            entries.append(entry);
            lines.append(point.Line);
        }
    }
    const int request = mClient.Request(QStringLiteral("setBreakpoints"),
                                        {{QStringLiteral("source"), QJsonObject{{QStringLiteral("path"), path}}},
                                         {QStringLiteral("breakpoints"), entries}});
    if (request != 0)
    {
        mBreakpointRequests.insert(request, { .Path = path, .Lines = lines });
        mLatestBreakpointRequests.insert(path, request);
        if (path == mTemporaryPath)
        {
            mTemporaryRequest = request;
        }
    }
    else
    {
        for (Breakpoint& point : mBreakpoints[path])
        {
            point.Message =
                QStringLiteral("The adapter could not queue this breakpoint. Reattach to Live Play and retry.");
        }
    }
}

void NativeDebugWorkspace::runToCursor()
{
    CodeDocumentTab* tabOrNull = mCodeArea.GetActiveTabOrNull();
    if (tabOrNull != nullptr && tabOrNull->IsDirty() == false && mTemporaryPath.isEmpty() == true && mThread > 0)
    {
        toggleBreakpoint(*tabOrNull, tabOrNull->GetEditor().textCursor().blockNumber() + 1, true);
    }
}

void NativeDebugWorkspace::paintDebugState()
{
    const int frame = mInspection->GetFrameIndex();
    const DebugFrameLocation location = frame >= 0 && frame < mFrames.size() ? mFrames.at(frame) : DebugFrameLocation{};
    for (CodeDocumentTab* tab : mCodeArea.GetTabs())
    {
        if (IsNativeCode(*tab) == false)
        {
            continue;
        }
        QList<CodeBreakpointMarker> markers;
        const bool isDirty = tab->IsDirty();
        for (const Breakpoint& point : mBreakpoints.value(tab->GetPath()))
        {
            const int requested = point.Anchor.isNull() == false ? point.Anchor.blockNumber() + 1 : point.Line;
            const bool isVerified = isDirty == false && point.IsVerified == true;
            const QString description =
                isDirty == true ? QStringLiteral("Save and rebuild Live Play to bind this draft line.")
                : point.Message.isEmpty() == false ? point.Message
                : isVerified == true
                    ? QStringLiteral("lldb-dap resolved %1 → %2").arg(requested).arg(point.ResolvedLine)
                    : QStringLiteral("Attach lldb-dap to bind this breakpoint.");
            markers.append(
            {
                .Line = isVerified == true && point.ResolvedLine > 0 ? point.ResolvedLine : requested,
                .IsVerified = isVerified,
                .Description = description,
            });
        }
        tab->GetEditor().SetBreakpointMarkers(markers, true);
        const CodeFileDocument* hostOrNull = tab->GetHostOrNull();
        const bool hasLocation = location.Path == tab->GetPath() && isDirty == false && hostOrNull != nullptr &&
                                 mStopRevisions.value(tab->GetPath()) == hostOrNull->GetSnapshot().Identity;
        tab->GetEditor().SetDebugLocation(hasLocation == true ? location.Line : 0,
                                          hasLocation == true ? mInspection->GetInlineValues() : QString());
    }
}

void NativeDebugWorkspace::clearStop(const QString& message)
{
    mThread = 0;
    mFrames.clear();
    mFrameIds.clear();
    mStopRevisions.clear();
    mStackRequest = 0;
    mScopesRequest = 0;
    mVariablesRequest = 0;
    mExecutionRequest = 0;
    mInspection->Clear(message);
    paintDebugState();
    updateControls();
}

void NativeDebugWorkspace::step(const QString& command)
{
    if (mThread <= 0 || mIsDisconnecting == true)
    {
        return;
    }
    const qint64 thread = mThread;
    clearStop(QStringLiteral("Native C/C++ · Running…"));
    mExecutionRequest = mClient.Request(command, {{QStringLiteral("threadId"), thread}});
}

void NativeDebugWorkspace::onEvent(const QString& event, const QJsonObject& body)
{
    if (event == QStringLiteral("initialized"))
    {
        mIsConfigured = true;
        for (const QString& path : mBreakpoints.keys())
        {
            sendBreakpoints(path);
        }
        static_cast<void>(mClient.Request(QStringLiteral("configurationDone")));
    }
    else if (event == QStringLiteral("stopped"))
    {
        if (mTemporaryPath.isEmpty() == false)
        {
            const QString path = mTemporaryPath;
            mTemporaryPath.clear();
            mTemporaryRequest = 0;
            mBreakpoints[path].removeIf([](const Breakpoint& point) { return point.IsTemporary; });
            sendBreakpoints(path);
        }
        mStopSummary = QStringLiteral("Native C/C++ · %1 · %2 · GameHost PID %3")
                           .arg(body.value(QStringLiteral("reason")).toString(QStringLiteral("paused")),
                                body.value(QStringLiteral("allThreadsStopped")).toBool() == true
                                    ? QStringLiteral("all GameHost threads stopped")
                                    : QStringLiteral("thread stop reported"))
                           .arg(mPid);
        clearStop(mStopSummary);
        ++mStop;
        for (const CodeDocumentTab* tab : mCodeArea.GetTabs())
        {
            const CodeFileDocument* hostOrNull = tab->GetHostOrNull();
            if (hostOrNull != nullptr)
            {
                mStopRevisions.insert(tab->GetPath(), hostOrNull->GetSnapshot().Identity);
            }
        }
        mThread = body.value(QStringLiteral("threadId")).toInteger();
        if (mThread > 0)
        {
            mStackRequest = mClient.Request(QStringLiteral("stackTrace"),
                                            {{QStringLiteral("threadId"), mThread},
                                             {QStringLiteral("startFrame"), 0},
                                             {QStringLiteral("levels"), MAX_FRAMES}});
        }
        else
        {
            mInspection->Clear(mStopSummary + QStringLiteral(" · Adapter supplied no inspectable thread."));
        }
        updateControls();
    }
    else if (event == QStringLiteral("breakpoint") && body.value(QStringLiteral("reason")) == QStringLiteral("changed"))
    {
        const QJsonObject reply = body.value(QStringLiteral("breakpoint")).toObject();
        const qint64 id = reply.value(QStringLiteral("id")).toInteger();
        for (QList<Breakpoint>& points : mBreakpoints)
        {
            for (Breakpoint& point : points)
            {
                if (id > 0 && point.AdapterId == id)
                {
                    point.IsVerified = reply.value(QStringLiteral("verified")).toBool();
                    point.ResolvedLine = reply.value(QStringLiteral("line")).toInt(point.Line);
                    point.Message = reply.value(QStringLiteral("message")).toString();
                }
            }
        }
        paintDebugState();
    }
    else if (event == QStringLiteral("continued"))
    {
        clearStop(QStringLiteral("Native C/C++ · GameHost running."));
    }
    else if (event == QStringLiteral("output"))
    {
        const QString category = body.value(QStringLiteral("category")).toString();
        if (category != QStringLiteral("telemetry"))
        {
            mController.AppendNativeDebuggerOutput(body.value(QStringLiteral("output")).toString(),
                                                   category == QStringLiteral("stderr"));
        }
    }
    else if (event == QStringLiteral("terminated") || event == QStringLiteral("exited"))
    {
        detach();
    }
}

void NativeDebugWorkspace::requestFrame(int index)
{
    mScopesRequest = 0;
    mVariablesRequest = 0;
    if (mThread <= 0 || index < 0 || index >= mFrames.size())
    {
        return;
    }
    const DebugFrameLocation location = mFrames.at(index);
    if (location.Path.isEmpty() == false && location.Line > 0 &&
        mCodeArea.OpenFileAtLocation(location.Path, location.Line, 1) == true)
    {
        for (const CodeDocumentTab* tab : mCodeArea.GetTabs())
        {
            const CodeFileDocument* hostOrNull = tab->GetHostOrNull();
            if (tab->GetPath() == location.Path && mStopRevisions.contains(location.Path) == false &&
                tab->IsDirty() == false && hostOrNull != nullptr)
            {
                mStopRevisions.insert(location.Path, hostOrNull->GetSnapshot().Identity);
            }
        }
        Q_EMIT SourceRevealed();
    }
    paintDebugState();
    mScopesRequest = mClient.Request(QStringLiteral("scopes"), {{QStringLiteral("frameId"), mFrameIds.at(index)}});
}

void NativeDebugWorkspace::onReply(int request, const QString& command, const QJsonObject& body, const QString& error)
{
    if (mIsDisconnecting == true)
    {
        return;
    }
    if (command == QStringLiteral("initialize") || command == QStringLiteral("attach") ||
        command == QStringLiteral("configurationDone"))
    {
        if (error.isEmpty() == false)
        {
            mFailure = error + QStringLiteral(" · Check debugger permissions and reattach to Live Play.");
            detach();
        }
        else if (command == QStringLiteral("configurationDone") && mThread == 0)
        {
            mInspection->Clear(QStringLiteral("Native C/C++ · Attached to GameHost PID %1.").arg(mPid));
        }
        else if (command == QStringLiteral("initialize"))
        {
            mCapabilities = body;
#if defined(Q_OS_LINUX)
            const qint64 debuggerPid = mClient.GetProcessId();
            if (debuggerPid > 0)
            {
                mAuthorizationRequest = mController.AuthorizeNativeDebugger(debuggerPid);
            }
            if (mAuthorizationRequest.isEmpty() == true)
            {
                mFailure =
                    QStringLiteral("Could not request debugger authorization. Restart Live Play, then reattach.");
                detach();
            }
            else
            {
                mAuthorizationTimeout.start(AUTHORIZATION_TIMEOUT_MILLISECONDS);
            }
#else
            static_cast<void>(mClient.Request(QStringLiteral("attach"), MakeAttachArguments(mPid)));
#endif
        }
    }
    else if (command == QStringLiteral("setBreakpoints"))
    {
        const BreakpointRequest pending = mBreakpointRequests.take(request);
        if (mLatestBreakpointRequests.value(pending.Path) != request)
        {
            return;
        }
        const QJsonArray replies = body.value(QStringLiteral("breakpoints")).toArray();
        bool hasTemporary = false;
        for (Breakpoint& point : mBreakpoints[pending.Path])
        {
            const qsizetype index = pending.Lines.indexOf(point.Line);
            if (index < 0)
            {
                continue;
            }
            const QJsonObject reply = index < replies.size() ? replies.at(index).toObject() : QJsonObject{};
            point.IsVerified = reply.value(QStringLiteral("verified")).toBool();
            point.AdapterId = reply.value(QStringLiteral("id")).toInteger();
            point.ResolvedLine = reply.value(QStringLiteral("line")).toInt(point.Line);
            point.Message = error.isEmpty() == false ? error : reply.value(QStringLiteral("message")).toString();
            if (point.IsVerified == false && point.Message.isEmpty() == true)
            {
                point.Message = QStringLiteral("Unbound in lldb-dap. Check that Live Play was built with symbols.");
            }
            hasTemporary = hasTemporary == true || (point.IsTemporary == true && point.IsVerified == true);
        }
        paintDebugState();
        if (request == mTemporaryRequest)
        {
            mTemporaryRequest = 0;
            if (hasTemporary == true)
            {
                step(QStringLiteral("continue"));
            }
            else
            {
                const QString path = mTemporaryPath;
                mTemporaryPath.clear();
                mBreakpoints[path].removeIf([](const Breakpoint& point) { return point.IsTemporary; });
                sendBreakpoints(path);
                mInspection->SetValues({},
                                       QStringLiteral("Run to Cursor could not bind here. Choose an executable line."));
            }
        }
    }
    else if (request == mStackRequest && request != 0)
    {
        mStackRequest = 0;
        for (const QJsonValue& entry : body.value(QStringLiteral("stackFrames")).toArray())
        {
            if (mFrames.size() == MAX_FRAMES)
            {
                break;
            }
            const QJsonObject frame = entry.toObject();
            const QString path =
                frame.value(QStringLiteral("source")).toObject().value(QStringLiteral("path")).toString();
            mFrames.append(
            {
                .Function = frame.value(QStringLiteral("name")).toString(),
                .Path = path.isEmpty() == false ? QFileInfo(path).canonicalFilePath() : QString(),
                .Line = frame.value(QStringLiteral("line")).toInt(),
                .Detail = path,
                .Node = {},
            });
            mFrameIds.append(frame.value(QStringLiteral("id")).toInteger());
        }
        const QString summary = error.isEmpty() == false ? mStopSummary + QLatin1Char(' ') + error : mStopSummary;
        mInspection->SetStop({ .Identity = QString::number(mStop), .Summary = summary, .Announcement = {} }, mFrames);
        requestFrame(mInspection->GetFrameIndex());
    }
    else if (request == mScopesRequest && request != 0)
    {
        mScopesRequest = 0;
        for (const QJsonValue& entry : body.value(QStringLiteral("scopes")).toArray())
        {
            const QJsonObject scope = entry.toObject();
            if (scope.value(QStringLiteral("presentationHint")).toString() == QStringLiteral("locals") ||
                scope.value(QStringLiteral("name")).toString() == QStringLiteral("Locals"))
            {
                mVariablesRequest = mClient.Request(
                    QStringLiteral("variables"),
                    {{QStringLiteral("variablesReference"), scope.value(QStringLiteral("variablesReference"))},
                     {QStringLiteral("start"), 0},
                     {QStringLiteral("count"), MAX_VALUES}});
                return;
            }
        }
        mInspection->SetValues({},
                               error.isEmpty() == true ? QStringLiteral("Locals unavailable for the selected frame.")
                                                       : error);
    }
    else if (request == mVariablesRequest && request != 0)
    {
        mVariablesRequest = 0;
        QList<DebugValue> values;
        const QJsonArray entries = body.value(QStringLiteral("variables")).toArray();
        for (const QJsonValue& entry : entries)
        {
            if (values.size() == MAX_VALUES)
            {
                break;
            }
            const QJsonObject value = entry.toObject();
            const QString text = value.value(QStringLiteral("value")).toString();
            values.append(
            {
                .Name = value.value(QStringLiteral("name")).toString().left(MAX_VALUE_UNITS),
                .Value = text.isEmpty() == true          ? QStringLiteral("unavailable")
                         : text.size() > MAX_VALUE_UNITS ? text.left(MAX_VALUE_UNITS) + QChar(u'…')
                                                         : text,
            });
        }
        const QString message = error.isEmpty() == false ? error
                                : entries.size() >= MAX_VALUES
                                    ? QStringLiteral("Showing the first %1 copied locals.").arg(MAX_VALUES)
                                    : QString();
        mInspection->SetValues(values, message);
    }
    else if (request == mExecutionRequest && request != 0 && error.isEmpty() == false)
    {
        clearStop(error + QStringLiteral(" · Disconnect and reattach to recover the current stop."));
    }
}

void NativeDebugWorkspace::updateControls()
{
    const PlaySnapshot& play = mController.PlayState();
    const bool isActive = mClient.IsActive();
    const bool isLive = play.HostPid > 0 && (play.Phase == PlayPhase::Running || play.Phase == PlayPhase::Paused);
    mAttach->setText(isLive == true ? QStringLiteral("Attach to Live Play")
                                    : QStringLiteral("Start Live Play and Attach"));
    mAttach->setEnabled(isActive == false && mShouldAttachOnPlay == false &&
                        (isLive == true || mController.CanPlay() == true));
    mDisconnect->setEnabled(isActive == true && mIsDisconnecting == false);
    const bool isStopped = mThread > 0 && mIsDisconnecting == false;
    for (QPushButton* button : mSteps)
    {
        button->setEnabled(isStopped);
    }
    CodeDocumentTab* tabOrNull = mCodeArea.GetActiveTabOrNull();
    const bool isNative = tabOrNull != nullptr && IsNativeCode(*tabOrNull) == true;
    mBreakpointOptions->setEnabled(isNative);
    mRunToCursor->setEnabled(isStopped == true && isNative == true && mTemporaryPath.isEmpty() == true);
}
} // namespace ludus::editor
