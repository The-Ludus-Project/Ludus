#include "internal/render_script_controller.h"

#include <ludus/content/render_graph_format/plan.h>

#include "internal/render_graph_document.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace
{
/// Typing pauses shorter than this join one check.
constexpr int32 CHECK_DELAY_MILLISECONDS = 300;
/// A graph renders up to the display rate; panels follow its scripts a few times a second.
constexpr int32 REPORT_DELAY_MILLISECONDS = 100;
/// World revisions a completed render may trail the newest request.
constexpr qsizetype MAX_TRACKED_RENDERS = 32;
constexpr const char* EMPTY_SIDECAR = R"({"version":1,"attachments":[]})";

[[nodiscard]] bool IsExposure(const QString& port)
{
    return port == QStringLiteral("exposure");
}

/// Configure a reader's cadence. An On Run reader only answers Run.
[[nodiscard]] renderer::ReadbackSchedule MakeSchedule(const QString& trigger)
{
    renderer::ReadbackSchedule schedule;
    renderer::ReadbackCadence cadence = renderer::ReadbackCadence::OnDemand;
    uint32 interval = 0;
    if (trigger == QStringLiteral("AfterAccumulation"))
    {
        cadence = renderer::ReadbackCadence::AfterAccumulation;
    }
    else if (trigger == QStringLiteral("EveryRender"))
    {
        cadence = renderer::ReadbackCadence::EveryRender;
    }
    else if (const QJsonValue saved = MakeRenderScriptCadence(trigger); saved.isObject() == true)
    {
        cadence = renderer::ReadbackCadence::EveryNRenders;
        interval = static_cast<uint32>(saved.toObject().value(QStringLiteral("every")).toInt());
    }
    static_cast<void>(schedule.Configure(cadence, interval));
    return schedule;
}

[[nodiscard]] QStringList ReadStrings(const QJsonArray& values)
{
    QStringList strings;
    for (const QJsonValueConstRef value : values)
    {
        strings.append(value.toString());
    }
    return strings;
}
} // namespace

RenderScriptController::RenderScriptController(const ToolingPaths& tooling,
                                               const RenderGraphDocument& document,
                                               RenderScriptPreview& inoutPreview,
                                               QObject* parentOrNull)
    : QObject(parentOrNull), mTooling(tooling), mDocument(document), mPreview(inoutPreview)
{
    mCheckTimer.setSingleShot(true);
    mCheckTimer.setInterval(CHECK_DELAY_MILLISECONDS);
    connect(&mCheckTimer, &QTimer::timeout, this, &RenderScriptController::startCheck);
    connect(&mJob, &RenderGraphJob::Finished, this, &RenderScriptController::acceptCheck);
    connect(&mSession, &RenderScriptSession::SendRequested, &mWorker, &RenderScriptWorker::Send);
    connect(&mWorker, &RenderScriptWorker::Answered, &mSession, &RenderScriptSession::Receive);
    connect(&mWorker, &RenderScriptWorker::Stopped, this, &RenderScriptController::acceptWorkerStop);
    connect(&mSession, &RenderScriptSession::ValuesChanged, this, &RenderScriptController::acceptValues);
    mReportTimer.setSingleShot(true);
    mReportTimer.setInterval(REPORT_DELAY_MILLISECONDS);
    connect(&mReportTimer, &QTimer::timeout, this, &RenderScriptController::Changed);
    connect(&mSession, &RenderScriptSession::ReportsChanged, this, &RenderScriptController::scheduleReport);
    connect(&mSession, &RenderScriptSession::ReadRequested, this, [this](const QString& id) {
        mDemandedReads.append(id);
        mPreview.Wake();
    });
    connect(&mSession, &RenderScriptSession::ReadCancelled, this, &RenderScriptController::cancelRead);
    connect(&mLogic, &RenderLogicSession::SendRequested, &mLogicWorker, &RenderScriptWorker::Send);
    connect(&mLogicWorker, &RenderScriptWorker::Answered, &mLogic, &RenderLogicSession::Receive);
    connect(&mLogicWorker, &RenderScriptWorker::Stopped, this, &RenderScriptController::acceptLogicStop);
    connect(&mLogic, &RenderLogicSession::ValuesChanged, this, &RenderScriptController::acceptValues);
    connect(&mLogic, &RenderLogicSession::ReportsChanged, this, &RenderScriptController::scheduleReport);
    connect(&mLogic, &RenderLogicSession::RenderRequested, this, [this]() {
        if (const uint64 revision = mPreview.RenderPassValues(mValues); revision != 0)
        {
            PrepareRender(revision, mGeneration, QStringLiteral("Result carried to the next render"));
        }
    });
    connect(&mLogic, &RenderLogicSession::ReadRequested, this, [this](const QString& id, bool isAutomatic) {
        if (isAutomatic == true && mEventTriggers.value(id) == QStringLiteral("AfterAccumulation"))
        {
            // Its new schedule is due as soon as an accumulation is complete.
            mEventTriggers.remove(id);
        }
        else if (mDemandedReads.contains(id) == false)
        {
            mDemandedReads.append(id);
        }
        mPreview.Wake();
    });
    // A draft runs before it is saved, so typing checks and applies the callback without touching the graph.
    connect(&mSources, &RenderScriptSources::Changed, this, &RenderScriptController::Refresh);
#if !defined(Q_OS_WASM)
    connect(&mWatcher, &QFileSystemWatcher::fileChanged, this, [this]() {
        static_cast<void>(mSources.RefreshFromDisk());
        Refresh();
    });
    // A busy system can drop a file event, so files edited elsewhere are read again when the author comes back.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive)
        {
            static_cast<void>(mSources.RefreshFromDisk());
        }
    });
#endif
}

RenderScriptController::~RenderScriptController()
{
    // Late signals of members must not reach this partly destroyed object.
    disconnect(&mSession, nullptr, this, nullptr);
    disconnect(&mWorker, nullptr, this, nullptr);
    disconnect(&mLogic, nullptr, this, nullptr);
    disconnect(&mLogicWorker, nullptr, this, nullptr);
    disconnect(&mJob, nullptr, this, nullptr);
    mJob.Cancel();
}

void RenderScriptController::scheduleReport()
{
    if (mReportTimer.isActive() == false)
    {
        mReportTimer.start();
    }
}

void RenderScriptController::SetContext(const RenderScriptContext& context)
{
    if (context == mContext)
    {
        return;
    }
    const bool isSameActivation = context.ProjectRoot == mContext.ProjectRoot && context.Root == mContext.Root &&
                                  context.Configuration == mContext.Configuration &&
                                  context.Target == mContext.Target && context.IsDrawing == mContext.IsDrawing;
    if (context.ProjectRoot != mContext.ProjectRoot)
    {
        mSources.SetProject(context.ProjectRoot);
    }
    const bool isSameGraph = context.Root == mContext.Root && context.Configuration == mContext.Configuration &&
                             context.ProjectRoot == mContext.ProjectRoot;
    mContext = context;
    if (isSameGraph == false)
    {
        clearDescription();
    }
    if (isSameActivation == false)
    {
        RestartTarget();
        return;
    }
    Refresh();
}

void RenderScriptController::RestartTarget()
{
    mRenders.clear();
    mSchedules.clear();
    mEventTriggers.clear();
    mDemandedReads.clear();
    mValues.clear();
    mCanRestartWorker = true;
    mCanRestartLogic = true;
    for (const uint64 request : mReads.keys())
    {
        mPreview.CancelResults(request);
    }
    mReads.clear();
    mLogicResults.clear();
    mLogicBatch = 0;
    mSourcesOfLogic.Reset();
    mSession.BeginTarget(GetGraphBindingScopeKey(mContext.Target));
    mLogic.BeginTarget();
    Refresh();
}

void RenderScriptController::clearDescription()
{
    mHasDescription = false;
    mShouldListCandidates = false;
    mCandidates.clear();
    mDescriptions.clear();
    mProblem.clear();
}

void RenderScriptController::Refresh()
{
    QString error;
    QVector<RenderScriptAttachment> attachments;
    if (ParseRenderScripts(mDocument.GetScripts(), attachments, error) == false)
    {
        mAttachments.clear();
        mEvents.clear();
        mProblem = Move(error);
        mSession.SetScripts({}, {});
        mLogic.Accept({});
        Q_EMIT Changed();
        return;
    }
    mAttachments.clear();
    mEvents.clear();
    for (const RenderScriptAttachment& attachment : attachments)
    {
        // Variables and Events lists what reads or writes variables; Scripts lists plain graph scripts.
        QVector<RenderScriptAttachment>& list =
            attachment.HasVariableBindings == true || attachment.Ports.isEmpty() == true ? mEvents : mAttachments;
        list.append(attachment);
    }
    QStringList attached;
    for (const RenderScriptAttachment& attachment : attachments)
    {
        attached.append(attachment.Source);
    }
    mSources.SetAttached(attached);
    watchSources();
    // Supersede a running check: its answer describes an older draft.
    ++mCheckSerial;
    bool hasScripts = false;
    for (const RenderScriptAttachment& attachment : attachments)
    {
        hasScripts = hasScripts == true || attachment.Root == mContext.Root;
    }
    if (mContext.Root.isEmpty() == true || (hasScripts == false && mShouldListCandidates == false))
    {
        mCheckTimer.stop();
        mDescriptions.clear();
        mProblem.clear();
        mSession.SetScripts({}, {});
        mLogic.Accept({});
        Q_EMIT Changed();
        return;
    }
    mCheckTimer.start();
    Q_EMIT Changed();
}

void RenderScriptController::RequestCandidates()
{
    if (mShouldListCandidates == false)
    {
        mShouldListCandidates = true;
        if (mHasDescription == false)
        {
            Refresh();
        }
    }
}

bool RenderScriptController::IsChecking() const noexcept
{
    return mCheckTimer.isActive() == true || mJob.IsActive() == true;
}

void RenderScriptController::watchSources()
{
#if !defined(Q_OS_WASM)
    QStringList wanted;
    const QVector<RenderScriptAttachment> attachments = mAttachments + mEvents;
    for (const RenderScriptAttachment& attachment : attachments)
    {
        const QString path = QDir(mContext.ProjectRoot).filePath(attachment.Source);
        if (attachment.Root == mContext.Root && QFileInfo(path).isFile() == true && wanted.contains(path) == false)
        {
            wanted.append(path);
        }
    }
    const QStringList watched = mWatcher.files();
    for (const QString& path : watched)
    {
        if (wanted.contains(path) == false)
        {
            mWatcher.removePath(path);
        }
    }
    for (const QString& path : wanted)
    {
        // An editor that replaces the file drops its watch, so every refresh restores it.
        if (watched.contains(path) == false)
        {
            mWatcher.addPath(path);
        }
    }
#endif
}

bool RenderScriptController::stageDraft(const QTemporaryDir& directory, QJsonObject& outInput) const
{
    if (directory.isValid() == false ||
        mDocument.WriteSnapshot(directory.path(), RenderGraphSource::Draft) != RenderGraphDocumentStatus::Ok)
    {
        return false;
    }
    QJsonObject sources;
    const RenderGraphScriptFiles& files = mDocument.GetScripts();
    for (QMap<QString, QByteArray>::const_iterator staged = files.NewSources.constBegin();
         staged != files.NewSources.constEnd();
         ++staged)
    {
        // The document keeps the starter text for Undo after Save; from then on the project file is the callback.
        if (QFileInfo::exists(QDir(mContext.ProjectRoot).filePath(staged.key())) == false)
        {
            sources.insert(staged.key(), QString::fromUtf8(staged.value()));
        }
    }
    const QMap<QString, QString> drafts = mSources.GetDrafts();
    for (QMap<QString, QString>::const_iterator draft = drafts.constBegin(); draft != drafts.constEnd(); ++draft)
    {
        sources.insert(draft.key(), draft.value());
    }
    QJsonValue target;
    if (mContext.Target.Path.isEmpty() == false)
    {
        target = QJsonObject{
            {mContext.Target.Kind == GraphBindingTarget::World ? QStringLiteral("world") : QStringLiteral("scene"),
             mContext.Target.Path}};
    }
    outInput = {
        {QStringLiteral("version"), 1},
        {QStringLiteral("sidecar"),
         files.IsPresent == true ? QString::fromUtf8(files.Metadata) : QString::fromLatin1(EMPTY_SIDECAR)},
        {QStringLiteral("sources"), sources},
        {QStringLiteral("graph"), mContext.Graph},
        {QStringLiteral("root"), mContext.Root},
        {QStringLiteral("target"), target},
    };
    return true;
}

void RenderScriptController::startCheck()
{
    if (mJob.IsActive() == true)
    {
        // The running check is superseded; acceptCheck starts this one.
        mJob.Cancel();
        return;
    }
    mSnapshotOrNull.reset(new QTemporaryDir);
    QJsonObject input;
    if (stageDraft(*mSnapshotOrNull, input) == false)
    {
        mProblem = QStringLiteral("The graph draft could not be copied for checking. Free disk space in the system's "
                                  "temporary folder, then edit or save the graph again.");
        Q_EMIT Changed();
        return;
    }
    input.insert(QStringLiteral("compile"), true);
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("describe-scripts");
    request.Request = mCheckSerial;
    request.Arguments = {QDir(mSnapshotOrNull->path()).filePath(mDocument.GetRootGraph()),
                         QStringLiteral("--root=") + mSnapshotOrNull->path(),
                         QStringLiteral("--project=") + mContext.ProjectRoot};
    if (mContext.Configuration.isEmpty() == false)
    {
        request.Arguments.append(QStringLiteral("--configuration=") + mContext.Configuration);
    }
    request.StandardInput = QJsonDocument(input).toJson(QJsonDocument::Compact);
    if (mJob.Start(mTooling, request) == false)
    {
        mProblem = QStringLiteral("The project tools are unavailable, so scripts cannot be checked. Start the Editor "
                                  "from an engine checkout or installed SDK with its Python tools.");
    }
    Q_EMIT Changed();
}

bool RenderScriptController::CaptureResult(RenderResultCapture& outCapture, QString& outError) const
{
    if (mContext.IsDrawing == false || mLogic.HasPlan() == false)
    {
        outError = QStringLiteral("No values are live. Show this graph in the viewport and wait for its first render.");
        return false;
    }
    if (mLogic.GetReplay().Id.isEmpty() == false)
    {
        outError = QStringLiteral("A replay is shown. Choose Return to Live first.");
        return false;
    }
    if (mProblem.isEmpty() == false || mLogic.GetDraftProblem().isEmpty() == false)
    {
        outError = QStringLiteral("Your last edit is not live, so the values belong to an earlier version. Repair the "
                                  "problem above, or undo the edit.");
        return false;
    }
    if (IsChecking() == true || mLogic.IsPreparingDraft() == true)
    {
        outError = QStringLiteral("Your last edit is still loading. Try again when the values are current.");
        return false;
    }
    const RenderResultSource source = mPreview.DescribeResult();
    if (source.Problem.isEmpty() == false)
    {
        outError = source.Problem;
        return false;
    }
    QJsonObject request;
    if (stageDraft(outCapture.Package, request) == false)
    {
        outError = QStringLiteral("The graph draft could not be copied. Free disk space in the system's temporary "
                                  "folder, then try again.");
        return false;
    }
    QJsonArray values;
    for (const RenderLogicValue& value : mLogic.GetVariables())
    {
        values.append(QJsonObject{
            {QStringLiteral("id"), value.Id},
            {QStringLiteral("state"), GetRenderLogicStateName(value.State)},
            {QStringLiteral("problem"), value.Problem},
            {QStringLiteral("writer"), value.Writer},
            {QStringLiteral("version"), static_cast<qint64>(value.Version)},
            {QStringLiteral("source"),
             QJsonObject{{QStringLiteral("frame"), static_cast<qint64>(value.Source.Frame)},
                         {QStringLiteral("render"), static_cast<qint64>(value.Source.Render)},
                         {QStringLiteral("revision"), static_cast<qint64>(value.Source.Revision)},
                         {QStringLiteral("generation"), static_cast<qint64>(value.Source.Generation)},
                         {QStringLiteral("sample"), static_cast<qint64>(value.Source.Sample)},
                         {QStringLiteral("epoch"), static_cast<qint64>(value.Source.Epoch)}}},
            {QStringLiteral("bytes"), QString::fromLatin1(mLogic.GetPackedValue(value.Id).toHex())},
        });
    }
    request.insert(QStringLiteral("configuration"), mContext.Configuration);
    request.insert(QStringLiteral("world"), mWorld.isEmpty() == true ? QJsonValue() : QJsonValue(mWorld));
    request.insert(QStringLiteral("assets"), source.Assets);
    request.insert(QStringLiteral("view"), source.View.isEmpty() == true ? QJsonValue() : QJsonValue(source.View));
    request.insert(QStringLiteral("values"), values);
    request.insert(QStringLiteral("environment"), source.Environment);
    outCapture.ProjectRoot = mContext.ProjectRoot;
    outCapture.RootGraph = QDir(outCapture.Package.path()).filePath(mDocument.GetRootGraph());
    outCapture.Configuration = mContext.Configuration;
    outCapture.Request = request;
    return true;
}

void RenderScriptController::acceptCheck(const RenderGraphJobResult& result)
{
    mSnapshotOrNull.reset();
    if (result.Request.Request != mCheckSerial)
    {
        // A newer edit owns the next check. Its timer may already have run out while this job was ending.
        if (mCheckTimer.isActive() == false && mContext.Root.isEmpty() == false)
        {
            mCheckTimer.start();
        }
        return;
    }
    ++mCheckCount;
    if (result.IsSuccessful == false)
    {
        // The graph draft itself does not compile. Running scripts keep their accepted version.
        mProblem = result.IsCancelled == true ? QString()
                                              : QStringLiteral("Scripts keep their last accepted version until this is "
                                                               "repaired: %1")
                                                    .arg(result.Message);
        Q_EMIT Changed();
        return;
    }
    mProblem.clear();
    const QJsonObject description = result.Payload.value(QStringLiteral("scripts")).toObject();
    readDescription(description);
    applyLogic(description.value(QStringLiteral("logic")));
    applyScripts();
    Q_EMIT Changed();
}

void RenderScriptController::readDescription(const QJsonObject& description)
{
    mHasDescription = true;
    mCandidates = ParseRenderScriptCandidates(description.value(QStringLiteral("candidates")).toArray());
    mDescriptions.clear();
    const QJsonArray endpointProblems = description.value(QStringLiteral("endpoint_problems")).toArray();
    for (const QJsonValueConstRef value : description.value(QStringLiteral("attachments")).toArray())
    {
        const QJsonObject row = value.toObject();
        const QJsonObject problem = row.value(QStringLiteral("problem")).toObject();
        Description entry;
        entry.IsActive = row.value(QStringLiteral("active")).toBool();
        entry.Bytecode = QByteArray::fromBase64(row.value(QStringLiteral("bytecode")).toString().toLatin1());
        entry.Message = problem.value(QStringLiteral("message")).toString();
        entry.Action = problem.value(QStringLiteral("action")).toString();
        for (const QJsonValueConstRef site : problem.value(QStringLiteral("sites")).toArray())
        {
            entry.Sites.append(
            {
                .Line = site.toObject().value(QStringLiteral("line")).toInt(),
                .Column = site.toObject().value(QStringLiteral("column")).toInt(),
                .Message = site.toObject().value(QStringLiteral("message")).toString(),
            });
        }
        mDescriptions.insert(row.value(QStringLiteral("id")).toString(), entry);
    }
    // The endpoint's own failure names the producer that is gone; the attachment only sees a missing grant.
    const QVector<RenderScriptAttachment> attachments = mAttachments + mEvents;
    for (const RenderScriptAttachment& attachment : attachments)
    {
        const QMap<QString, Description>::iterator entry = mDescriptions.find(attachment.Id);
        if (entry == mDescriptions.end() || entry.value().Action != QStringLiteral("Rebind"))
        {
            continue;
        }
        const QStringList endpoints = GetRenderScriptIdentity(attachment).Endpoints;
        for (const QJsonValueConstRef value : endpointProblems)
        {
            const QString port = value.toObject().value(QStringLiteral("port")).toString();
            if (endpoints.contains(port) == true)
            {
                entry.value().Port = port;
                entry.value().Message = value.toObject().value(QStringLiteral("message")).toString();
                break;
            }
        }
    }
    const QJsonObject provider = description.value(QStringLiteral("provider")).toObject();
    if (provider.value(QStringLiteral("available")).toBool() == true)
    {
        setSetup({}, {});
    }
    else
    {
        setSetup(provider.value(QStringLiteral("message")).toString(),
                 ReadStrings(provider.value(QStringLiteral("setup")).toArray()));
    }
}

void RenderScriptController::setSetup(const QString& message, const QStringList& commands)
{
    mSetupMessage = message;
    mSetupCommands = commands;
}

QString RenderScriptController::GetSetupMessage() const
{
    return mSetupMessage;
}

void RenderScriptController::applyScripts()
{
    QVector<RenderScriptProgram> programs;
    QVector<RenderScriptProblem> problems;
    QMap<QString, renderer::ReadbackSchedule> schedules;
    for (const RenderScriptAttachment& attachment : mAttachments)
    {
        const QMap<QString, Description>::const_iterator entry = mDescriptions.constFind(attachment.Id);
        if (entry == mDescriptions.constEnd() || entry.value().IsActive == false || mContext.IsDrawing == false)
        {
            continue;
        }
        QString problem = entry.value().Message;
        RenderScriptProgram program;
        program.Id = attachment.Id;
        program.IsReader = attachment.IsReader();
        program.Bytecode = entry.value().Bytecode;
        for (const QJsonValueConstRef value : attachment.Ports)
        {
            const QJsonObject port = value.toObject();
            program.Trigger = GetRenderScriptTrigger(port.value(QStringLiteral("cadence")));
            RenderScriptPortPlan plan;
            plan.Id = port.value(QStringLiteral("id")).toString();
            plan.Producer = port.value(QStringLiteral("producer")).toString();
            plan.Port = port.value(QStringLiteral("port")).toString();
            plan.Type = port.value(QStringLiteral("layout")).toString();
            for (const RenderScriptCandidate& candidate : mCandidates)
            {
                if (candidate.Producer == plan.Producer && candidate.Port == plan.Port)
                {
                    plan.Pass = candidate.Pass;
                    problem = problem.isEmpty() == true ? candidate.PreviewReason : problem;
                }
            }
            program.Ports.append(plan);
        }
        if (problem.isEmpty() == true && program.Bytecode.isEmpty() == true)
        {
            problem = mSetupMessage.isEmpty() == true
                          ? QStringLiteral("The callback produced no program. Edit it and check again.")
                          : mSetupMessage;
        }
        if (problem.isEmpty() == false)
        {
            problems.append({ .Id = program.Id, .Message = problem });
        }
        else
        {
            programs.append(program);
        }
        if (program.IsReader == true)
        {
            // Keep the count of an unchanged cadence, so an edited body does not restart its interval.
            const RenderScriptProgram* previousOrNull = nullptr;
            const QVector<RenderScriptProgram> readers = mSession.GetReaders();
            for (const RenderScriptProgram& reader : readers)
            {
                previousOrNull = reader.Id == program.Id ? &reader : previousOrNull;
            }
            schedules.insert(program.Id,
                             previousOrNull != nullptr && previousOrNull->Trigger == program.Trigger &&
                                     mSchedules.contains(program.Id) == true
                                 ? mSchedules.value(program.Id)
                                 : MakeSchedule(program.Trigger));
        }
    }
    const QStringList events = mEventTriggers.keys();
    for (const QString& id : events)
    {
        schedules.insert(id, mSchedules.value(id));
    }
    mSchedules = Move(schedules);
    if (programs.isEmpty() == false && ensureWorker() == false)
    {
        // Nothing can run, but each script still says why and the graph keeps its values.
        mSession.StopProvider(mSetupMessage);
    }
    if (programs.isEmpty() == false && mRenders.isEmpty() == true)
    {
        // The viewport already shows this target, so no scene or camera change will name a render to ask about.
        if (const uint64 revision = mPreview.RenderPassValues(mValues); revision != 0)
        {
            PrepareRender(revision, mGeneration);
        }
    }
    mSession.SetScripts(programs, problems);
    mPreview.Wake();
}

bool RenderScriptController::ensureWorker()
{
    if (mWorker.IsRunning() == true)
    {
        return true;
    }
    if (mWorker.Start(FindRenderScriptWorker()) == false)
    {
        setSetup(QStringLiteral("This Editor was built without the render script provider. Configure and build it with "
                                "LUDUS_BUILD_RENDER_SCRIPTS, then restart the Editor. The graph draws with its "
                                "authored values."),
                 {QStringLiteral("./scripts/script-provider bootstrap"),
                  QStringLiteral("./scripts/configure <preset> -DLUDUS_BUILD_RENDER_SCRIPTS=ON"),
                  QStringLiteral("./scripts/build <preset>")});
        return false;
    }
    mSession.RestartProvider();
    return true;
}

void RenderScriptController::acceptWorkerStop(const QString& reason)
{
    mSession.StopProvider(reason);
    if (mCanRestartWorker == true)
    {
        mCanRestartWorker = false;
        static_cast<void>(ensureWorker());
    }
}

bool RenderScriptController::ensureLogicWorker()
{
    if (mLogicWorker.IsRunning() == true)
    {
        return true;
    }
    if (mLogicWorker.Start(FindRenderScriptWorker()) == false)
    {
        mLogic.StopProvider(mSetupMessage.isEmpty() == false
                                ? mSetupMessage
                                : QStringLiteral("This Editor has no render script provider. The graph draws with its "
                                                 "authored values."));
        return false;
    }
    mLogic.RestartProvider();
    return true;
}

void RenderScriptController::acceptLogicStop(const QString& reason)
{
    mLogic.StopProvider(reason);
    if (mCanRestartLogic == true)
    {
        mCanRestartLogic = false;
        static_cast<void>(ensureLogicWorker());
    }
}

void RenderScriptController::applyLogic(const QJsonValue& logic)
{
    if (mContext.IsDrawing == false)
    {
        mLogic.Accept({});
        return;
    }
    const QJsonObject document = logic.toObject();
    const bool isProblem = document.contains(QStringLiteral("problem"));
    if (document.isEmpty() == false && isProblem == false)
    {
        static_cast<void>(ensureLogicWorker());
        QStringList channels;
        for (const QJsonValueConstRef channel : document.value(QStringLiteral("channels")).toArray())
        {
            channels.append(channel.toString());
        }
        // The links are read before the first evaluation, so a new variable never starts from its default.
        mSourcesOfLogic.Follow(ReadRenderLogicFields(document), channels);
        updateSources();
    }
    mLogic.Accept(logic);
}

void RenderScriptController::updateSources()
{
    const QMap<QString, QString> changes = mSourcesOfLogic.Update(mWorld, mSettings);
    mLogic.SetFields(mSourcesOfLogic.GetValues(), mSourcesOfLogic.GetOrigins());
    mLogic.Change(changes);
}

void RenderScriptController::SetSources(const QJsonObject& world, const QMap<QString, QByteArray>& settings)
{
    if (world == mWorld && settings == mSettings)
    {
        return;
    }
    mWorld = world;
    mSettings = settings;
    updateSources();
    // A change that also draws joins its render; this covers one that draws nothing.
    mLogic.Update();
}

void RenderScriptController::recordRender(uint64 revision, const RenderScriptRender& render)
{
    if (mRenders.size() == MAX_TRACKED_RENDERS)
    {
        mRenders.removeFirst();
    }
    mRenders.append({ .Revision = revision, .Render = render });
}

RenderScriptRender RenderScriptController::findRender(const RenderGraphCompletedRender& completed) const
{
    RenderScriptRender render;
    for (const RevisionRender& candidate : mRenders)
    {
        if (candidate.Revision <= completed.Revision)
        {
            render = candidate.Render;
        }
    }
    render.Generation = static_cast<uint32>(completed.Generation);
    render.Sample = completed.Samples;
    render.Epoch = mEpoch;
    return render;
}

void RenderScriptController::PrepareRender(uint64 revision,
                                           uint64 generation,
                                           const QString& cause,
                                           bool hasMovedCamera)
{
    mGeneration = generation;
    const RenderScriptRender render = mSession.PrepareRender(
    {
        .Revision = static_cast<uint32>(revision),
        .Generation = static_cast<uint32>(generation),
    });
    recordRender(revision, render);
    // Watched host inputs are explicit: an event that does not watch the camera keeps its result.
    QMap<QString, QString> changes;
    if (hasMovedCamera == true)
    {
        changes.insert(QStringLiteral("host:Camera"), QStringLiteral("Camera moved"));
    }
    mLogic.Change(changes);
    mLogic.PrepareRender(render, cause);
}

void RenderScriptController::AcceptGeneration(uint64 generation)
{
    mGeneration = generation;
    if (mSession.GetReports().isEmpty() == true && mLogic.HasPlan() == false && mLogic.IsPreparingDraft() == false)
    {
        if (mRenders.isEmpty() == false)
        {
            // The rebuilt graph draws the same scene, so the first event added later can read its result.
            PrepareRender(mRenders.last().Revision, generation, QStringLiteral("Graph rebuilt"));
        }
        return;
    }
    if (const uint64 revision = mPreview.RenderPassValues(mValues); revision != 0)
    {
        PrepareRender(revision, generation, QStringLiteral("Graph rebuilt"));
    }
}

void RenderScriptController::acceptValues()
{
    mValues.clear();
    const QVector<RenderScriptValue> values = mSession.GetValues() + mLogic.GetValues();
    for (const RenderScriptValue& value : values)
    {
        const bool isInRange = IsExposure(value.Port) == true
                                   ? value.Value >= static_cast<float64>(format::MIN_TONE_MAPPING_EXPOSURE) &&
                                         value.Value <= static_cast<float64>(format::MAX_TONE_MAPPING_EXPOSURE)
                                   : value.Value >= 1 && value.Value <= format::MAX_ACCUMULATION_SAMPLES;
        if (isInRange == true)
        {
            mValues.append(value);
        }
    }
    const RenderScriptRender latest = mRenders.isEmpty() == true ? RenderScriptRender{} : mRenders.last().Render;
    if (const uint64 revision = mPreview.RenderPassValues(mValues); revision != 0)
    {
        // This render answers the same request: it must not ask the scripts again.
        recordRender(revision, latest);
    }
}

QString RenderScriptController::describeValueProblem(const QString& id) const
{
    const QVector<RenderScriptValue> values = mSession.GetValues() + mLogic.GetValues();
    for (const RenderScriptValue& value : values)
    {
        if (value.Script == id && mValues.contains(value) == false)
        {
            return IsExposure(value.Port) == true
                       ? QStringLiteral(
                             "Exposure %1 is outside %2 to %3, so the authored exposure draws. Write a value "
                             "in that range.")
                             .arg(value.Value)
                             .arg(static_cast<float64>(format::MIN_TONE_MAPPING_EXPOSURE))
                             .arg(static_cast<float64>(format::MAX_TONE_MAPPING_EXPOSURE))
                       : QStringLiteral(
                             "%1 samples is outside 1 to %2, so the authored limit applies. Write a count in "
                             "that range.")
                             .arg(value.Value)
                             .arg(format::MAX_ACCUMULATION_SAMPLES);
        }
    }
    return {};
}

void RenderScriptController::OfferResults(const RenderGraphCompletedRender& completed)
{
    const bool hasRendered = completed.Serial != mOfferedSerial;
    mOfferedSerial = completed.Serial;
    if (completed.Revision != mEpochRevision || completed.Generation != mEpochGeneration)
    {
        mEpochRevision = completed.Revision;
        mEpochGeneration = completed.Generation;
        ++mEpoch;
    }
    const RenderScriptRender producer = findRender(completed);
    const QVector<RenderScriptProgram> readers = mSession.GetReaders();
    for (const RenderScriptProgram& reader : readers)
    {
        if (mDemandedReads.removeAll(reader.Id) != 0)
        {
            requestRead(reader.Id, producer);
            continue;
        }
        const QMap<QString, renderer::ReadbackSchedule>::iterator schedule = mSchedules.find(reader.Id);
        if (schedule == mSchedules.end())
        {
            continue;
        }
        const renderer::ReadbackOpportunity opportunity =
        {
            .HasRendered = hasRendered,
            .Epoch = mEpoch,
            .IsEpochComplete = completed.IsAccumulationComplete,
            .IsInFlight = mSession.GetReport(reader.Id).IsRunning,
        };
        if (schedule.value().ShouldRead(opportunity) == true && mSession.BeginRead(reader.Id, producer) == true)
        {
            requestRead(reader.Id, producer);
        }
    }
    offerLogicResults(producer,
                      {
                          .HasRendered = hasRendered,
                          .Epoch = mEpoch,
                          .IsEpochComplete = completed.IsAccumulationComplete,
                          .IsInFlight = mLogicBatch != 0 || mLogic.IsFinishing() == true,
                      });
}

void RenderScriptController::offerLogicResults(const RenderScriptRender& producer,
                                               renderer::ReadbackOpportunity opportunity)
{
    // Events of one completed render run together, so their copies are ordered and delivered as one batch.
    QStringList due;
    const QVector<RenderScriptProgram> readers = mLogic.GetReaders();
    for (const RenderScriptProgram& reader : readers)
    {
        if (mEventTriggers.value(reader.Id) != reader.Trigger)
        {
            // A cadence edit restarts its count.
            mEventTriggers.insert(reader.Id, reader.Trigger);
            mSchedules.insert(reader.Id, MakeSchedule(reader.Trigger));
        }
        const bool isDue = mSchedules[reader.Id].ShouldRead(opportunity);
        if (isDue == true || (opportunity.IsInFlight == false && mDemandedReads.contains(reader.Id) == true))
        {
            mDemandedReads.removeAll(reader.Id);
            due.append(reader.Id);
        }
    }
    if (due.isEmpty() == true)
    {
        return;
    }
    // A value and what follows from it belong to the same render.
    due += mLogic.GetCompletionConsumers(due);
    mLogicBatch = mReadSerial + 1;
    mLogicResults.clear();
    bool hasOrdered = false;
    for (const QString& id : due)
    {
        bool hasPorts = false;
        for (const RenderScriptAttachment& event : mEvents)
        {
            hasPorts = hasPorts == true || (event.Id == id && event.Ports.isEmpty() == false);
        }
        if (hasPorts == false)
        {
            mLogicResults.insert(id, {});
            continue;
        }
        QString problem;
        if (orderRead({ .Script = id, .Producer = producer, .Batch = mLogicBatch }, problem) == true)
        {
            hasOrdered = true;
        }
        else
        {
            mLogic.FailResult(id, problem);
        }
    }
    if (hasOrdered == false)
    {
        mLogicBatch = 0;
        const RenderLogicResults results = mLogicResults;
        mLogicResults.clear();
        static_cast<void>(mLogic.DeliverResults(producer, results));
    }
}

void RenderScriptController::acceptLogicResult(const Read& read, const RenderGraphResultValues& values)
{
    if (read.Batch != mLogicBatch)
    {
        return;
    }
    if (values.Problem.isEmpty() == true)
    {
        mLogicResults.insert(read.Script, values.Values);
    }
    else
    {
        mLogic.FailResult(read.Script, values.Problem);
    }
    for (const Read& other : mReads)
    {
        if (other.Batch == read.Batch)
        {
            return;
        }
    }
    mLogicBatch = 0;
    const RenderLogicResults results = Move(mLogicResults);
    mLogicResults.clear();
    static_cast<void>(mLogic.DeliverResults(read.Producer, results));
}

bool RenderScriptController::orderRead(const Read& read, QString& outProblem)
{
    QJsonArray ports;
    const QVector<RenderScriptAttachment> attachments = mAttachments + mEvents;
    for (const RenderScriptAttachment& attachment : attachments)
    {
        ports = attachment.Id == read.Script ? attachment.Ports : ports;
    }
    ++mReadSerial;
    if (mPreview.RequestResults(mReadSerial, ports, outProblem) == false)
    {
        return false;
    }
    mReads.insert(mReadSerial, read);
    return true;
}

void RenderScriptController::requestRead(const QString& id, const RenderScriptRender& producer)
{
    QString problem;
    if (orderRead({ .Script = id, .Producer = producer }, problem) == false)
    {
        mSession.FailResult(id, problem);
    }
}

void RenderScriptController::cancelRead(const QString& id)
{
    mDemandedReads.removeAll(id);
    const QList<uint64> requests = mReads.keys();
    for (const uint64 request : requests)
    {
        if (mReads.value(request).Script == id)
        {
            mReads.remove(request);
            mPreview.CancelResults(request);
        }
    }
}

void RenderScriptController::AcceptResults(const RenderGraphResultValues& values)
{
    if (mReads.contains(values.Request) == false)
    {
        return;
    }
    const Read read = mReads.take(values.Request);
    if (read.Batch != 0)
    {
        acceptLogicResult(read, values);
        return;
    }
    if (values.Problem.isEmpty() == false)
    {
        mSession.FailResult(read.Script, values.Problem);
        return;
    }
    const RenderScriptRender newest = mRenders.isEmpty() == true ? read.Producer : mRenders.last().Render;
    mSession.DeliverResult(read.Script, read.Producer, newest, values.Values);
}

void RenderScriptController::DropResults()
{
    const QMap<uint64, Read> reads = mReads;
    mReads.clear();
    mLogicBatch = 0;
    mLogicResults.clear();
    for (const Read& read : reads)
    {
        if (read.Batch == 0)
        {
            static_cast<void>(mSession.Cancel(read.Script));
        }
    }
}

bool RenderScriptController::Run(const QString& id, QString& outError)
{
    if (mContext.IsDrawing == false)
    {
        outError = QStringLiteral("The viewport draws another graph. Choose this graph and configuration in the World "
                                  "viewport, then run again.");
        return false;
    }
    for (const RenderScriptAttachment& event : mEvents)
    {
        if (event.Id != id)
        {
            continue;
        }
        mCanRestartLogic = true;
        if (ensureLogicWorker() == false)
        {
            outError = mSetupMessage.isEmpty() == false ? mSetupMessage : mLogic.GetEvent(id).Message;
            return false;
        }
        if (mLogic.Run(id) == false)
        {
            const RenderLogicReport report = mLogic.GetEvent(id);
            outError = report.State == RenderLogicState::Pending ? QStringLiteral("This event is already running.")
                       : mLogic.HasPlan() == false
                           ? QStringLiteral("There is nothing to run yet. Repair the reported problem, or check that "
                                            "the event targets this World.")
                           : QStringLiteral("Another event is running. Run this one when it finishes.");
            return false;
        }
        return true;
    }
    mCanRestartWorker = true;
    const bool wasStopped = mWorker.IsRunning() == false;
    if (ensureWorker() == false)
    {
        outError = mSetupMessage;
        Q_EMIT Changed();
        return false;
    }
    const RenderScriptReport report = mSession.GetReport(id);
    if (wasStopped == true && report.IsRunning == true)
    {
        // Starting the provider applied every script again, this one included.
        return true;
    }
    if (mSession.Run(id) == false)
    {
        outError = report.IsRunning == true ? QStringLiteral("This script is already running.")
                   : report.Message.isEmpty() == false
                       ? report.Message
                       : QStringLiteral("There is nothing to run yet. Wait for the first frame, or check that the "
                                        "script targets this World.");
        return false;
    }
    return true;
}

bool RenderScriptController::Cancel(const QString& id)
{
    if (mLogic.GetEvent(id).State == RenderLogicState::Pending)
    {
        return mLogic.Cancel();
    }
    return mSession.Cancel(id);
}

void RenderScriptController::SetBypassed(const QString& id, bool isBypassed)
{
    for (const RenderScriptAttachment& event : mEvents)
    {
        if (event.Id == id)
        {
            mLogic.SetBypassed(id, isBypassed);
            return;
        }
    }
    mSession.SetBypassed(id, isBypassed);
}

bool RenderScriptController::IsBypassed(const QString& id) const
{
    return mSession.IsBypassed(id) == true || mLogic.IsBypassed(id) == true;
}

const RenderScriptValue* RenderScriptController::FindValueOrNull(const QString& producer, const QString& port) const
{
    for (const RenderScriptValue& value : mValues)
    {
        if (value.Producer == producer && value.Port == port)
        {
            return &value;
        }
    }
    return nullptr;
}

RenderScriptRow RenderScriptController::GetEventRow(const QString& id) const
{
    RenderScriptRow row;
    for (const RenderScriptAttachment& event : mEvents)
    {
        if (event.Id != id)
        {
            continue;
        }
        const Description description = mDescriptions.value(id);
        row.Attachment = event;
        row.IsInConfiguration = event.Root == mContext.Root && event.Configuration == mContext.Configuration;
        row.IsEligible = event.IsEligible(mContext.Target);
        row.Report.Id = id;
        const RenderLogicReport report = mLogic.GetEvent(id);
        const QString valueProblem = describeValueProblem(id);
        row.Report.Message = description.Message.isEmpty() == false ? description.Message
                             : valueProblem.isEmpty() == false      ? valueProblem
                                                                    : report.Message;
        const bool isBypassed = mLogic.IsBypassed(id);
        switch (report.State)
        {
            case RenderLogicState::Current:
                row.Report.State = RenderScriptState::Live;
                break;
            case RenderLogicState::Previous:
                row.Report.State = RenderScriptState::Previous;
                break;
            case RenderLogicState::Pending:
                row.Report.State = RenderScriptState::Pending;
                break;
            case RenderLogicState::Failed:
            case RenderLogicState::Blocked:
                row.Report.State = RenderScriptState::Suspended;
                break;
            case RenderLogicState::Unset:
                row.Report.State = RenderScriptState::Inactive;
                break;
        }
        row.Report.State = description.Message.isEmpty() == false || valueProblem.isEmpty() == false
                               ? RenderScriptState::Problem
                           : isBypassed == true ? RenderScriptState::Bypassed
                                                : row.Report.State;
        row.Report.IsRunning = report.State == RenderLogicState::Pending;
        row.Report.Producer = report.Source;
        row.Report.Requested = report.Source;
        row.Report.Values = report.Outputs.isEmpty() == true ? report.Results : report.Outputs;
        row.Report.Reports = report.Reports;
        row.Report.HeapBytes = report.HeapBytes;
        row.Report.Runs = static_cast<uint32>(report.Runs);
        row.Action = description.Message.isEmpty() == false  ? description.Action
                     : row.Report.Message.isEmpty() == false ? QStringLiteral("GoToCode")
                                                             : QString();
        row.Port = description.Port;
        row.Sites = description.Sites;
    }
    return row;
}

QVector<RenderScriptRow> RenderScriptController::GetRows() const
{
    QVector<RenderScriptRow> rows;
    for (const RenderScriptAttachment& event : mEvents)
    {
        // C++ callbacks have no Luau source to show here.
        if (event.Root == mContext.Root && event.Source.endsWith(GetRenderScriptSuffix()) == true)
        {
            rows.append(GetEventRow(event.Id));
        }
    }
    for (const RenderScriptAttachment& attachment : mAttachments)
    {
        if (attachment.Root != mContext.Root)
        {
            continue;
        }
        RenderScriptRow row;
        row.Attachment = attachment;
        row.IsInConfiguration = attachment.Configuration == mContext.Configuration;
        row.IsEligible = attachment.IsEligible(mContext.Target);
        row.Report = mSession.GetReport(attachment.Id);
        row.Report.Id = attachment.Id;
        const Description description = mDescriptions.value(attachment.Id);
        row.Action = description.Action;
        row.Port = description.Port;
        row.Sites = description.Sites;
        if (row.IsInConfiguration == true && row.Report.State == RenderScriptState::Inactive &&
            description.Message.isEmpty() == false)
        {
            // A broken binding is repairable even while the viewport shows something else.
            row.Report.State = RenderScriptState::Problem;
            row.Report.Message = description.Message;
        }
        else if (row.Report.State == RenderScriptState::Inactive)
        {
            row.Report.Message =
                row.IsInConfiguration == false
                    ? QStringLiteral("Runs in configuration %1.").arg(attachment.Configuration)
                : mContext.IsDrawing == false
                    ? QStringLiteral("The viewport does not draw this graph and configuration. Open a World "
                                     "or scene that uses them, with Live Preview on.")
                : row.IsEligible == false ? QStringLiteral("The open World or scene is not one of its targets.")
                                          : QString();
        }
        else if (const QString problem = describeValueProblem(attachment.Id);
                 problem.isEmpty() == false && row.Report.Message.isEmpty() == true)
        {
            row.Report.State = RenderScriptState::Problem;
            row.Report.Message = problem;
            row.Action = QStringLiteral("GoToCode");
        }
        rows.append(row);
    }
    return rows;
}
} // namespace ludus::editor
