#include "internal/render_graph_job.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/profiling/profiling.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#if defined(Q_OS_WASM)
// Browser builds have no child processes; render-graph jobs report unavailable.
#else
#    include <QProcess>
#    include <QProcessEnvironment>
#endif

namespace ludus::editor
{
using namespace foundation;

int32 RenderGraphJobResult::GetDiagnosticCount() const
{
    if (IsSuccessful == true)
    {
        return static_cast<int32>(Warnings.size()) + 1;
    }
    const bool hasBatch = Diagnostics.isEmpty() == false && Code.isEmpty() == false &&
                          Diagnostics.first().toObject().value(QStringLiteral("code")).toString() == Code;
    return static_cast<int32>(Diagnostics.size()) + (hasBatch == true ? 0 : 1);
}

bool RenderGraphJobResult::HasSourceSites() const
{
    for (const QJsonValueConstRef diagnostic : Diagnostics)
    {
        if (diagnostic.toObject().contains(QStringLiteral("sites")) == true)
        {
            return true;
        }
    }
    return false;
}

QJsonObject RenderGraphJobResult::GetDiagnostic(int32 row) const
{
    if (row < 0 || row >= GetDiagnosticCount())
    {
        return {};
    }
    if (IsSuccessful == true)
    {
        return row == 0 ? QJsonObject{} : Warnings.at(row - 1).toObject();
    }
    const bool hasBatch = Diagnostics.isEmpty() == false && Code.isEmpty() == false &&
                          Diagnostics.first().toObject().value(QStringLiteral("code")).toString() == Code;
    if (hasBatch == true)
    {
        return Diagnostics.at(row).toObject();
    }
    return row == 0 ? QJsonObject{{QStringLiteral("code"), Code},
                                  {QStringLiteral("severity"), QStringLiteral("error")},
                                  {QStringLiteral("message"), Message},
                                  {QStringLiteral("location"), Location}}
                    : Diagnostics.at(row - 1).toObject();
}

QString DescribeRenderGraphDiagnostic(const QJsonObject& diagnostic)
{
    QString description = diagnostic.value(QStringLiteral("message")).toString();
    for (const QString& key : {QStringLiteral("expected"), QStringLiteral("actual"), QStringLiteral("repair")})
    {
        const QString detail = diagnostic.value(key).toString();
        if (detail.isEmpty() == false)
        {
            description += QStringLiteral("\n%1: %2").arg(key, detail);
        }
    }
    return description;
}

RenderGraphJobRequest MakeGraphBindingRequest(const QString& projectRoot,
                                              GraphBindingTarget kind,
                                              const QString& relativePath,
                                              const QString& graph,
                                              const QString& configuration,
                                              GraphBindingQuery query)
{
    RenderGraphJobRequest request;
    request.Action =
        query == GraphBindingQuery::ScriptGrants ? QStringLiteral("resolve-scripts") : QStringLiteral("resolve");
    request.Arguments.append(QStringLiteral("--project=") + projectRoot);
    const QString target = kind == GraphBindingTarget::World ? QStringLiteral("--world=") : QStringLiteral("--scene=");
    request.Arguments.append(target + relativePath);
    if (graph.isNull() == false)
    {
        request.Arguments.append(QStringLiteral("--graph=") + graph);
    }
    if (configuration.isNull() == false)
    {
        request.Arguments.append(QStringLiteral("--configuration=") + configuration);
    }
    return request;
}

// Each parameter maps to its own CLI flag, as in the cook-bindings command line, so a swap changes the request
// text that the tools validate and reject.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): mirrors the CLI's positional output and repeated target flags.
RenderGraphJobRequest MakeGraphBindingCookRequest(const QString& projectRoot,
                                                  const QString& outputDirectory,
                                                  const QStringList& worlds,
                                                  const QStringList& scenes,
                                                  const QString& graph,
                                                  const QString& configuration)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("cook-bindings");
    request.Arguments.append(outputDirectory);
    request.Arguments.append(QStringLiteral("--project=") + projectRoot);
    for (const QString& world : worlds)
    {
        request.Arguments.append(QStringLiteral("--world=") + world);
    }
    for (const QString& scene : scenes)
    {
        request.Arguments.append(QStringLiteral("--scene=") + scene);
    }
    if (graph.isNull() == false)
    {
        request.Arguments.append(QStringLiteral("--graph=") + graph);
    }
    if (configuration.isNull() == false)
    {
        request.Arguments.append(QStringLiteral("--configuration=") + configuration);
    }
    return request;
}

RenderGraphJobRequest MakeGraphBindingDescriptionRequest(const QString& projectRoot)
{
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("describe-bindings");
    request.Arguments.append(QStringLiteral("--project=") + projectRoot);
    return request;
}

RenderGraphJobRequest MakeGraphBindingSaveRequest(const QString& projectRoot, const QByteArray& document)
{
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("save-bindings");
    request.Arguments.append(QStringLiteral("--project=") + projectRoot);
    request.StandardInput = document;
    return request;
}

RenderGraphJob::RenderGraphJob(QObject* parentOrNull) : QObject(parentOrNull) {}

#if defined(Q_OS_WASM)
RenderGraphJob::~RenderGraphJob() = default;

bool RenderGraphJob::Start(const ToolingPaths&, const RenderGraphJobRequest&)
{
    return false;
}

void RenderGraphJob::Cancel() {}

bool RenderGraphJob::WaitForFinished(int32)
{
    return true;
}

void RenderGraphJob::finish(int32, bool) {}
#else
namespace
{
void RecordShaderBuildTrace(const RenderGraphJobResult& result,
                            uint64 processRequestedTicks,
                            uint64 processObservedEndTicks) noexcept
{
    const QJsonObject timing = result.Payload.value(QStringLiteral("build"))
                                   .toObject()
                                   .value(QStringLiteral("shader_stage_timing"))
                                   .toObject();
    const QJsonArray stages = timing.value(QStringLiteral("stages")).toArray();
    bool hasUnavailableTiming = timing.isEmpty();
    for (qsizetype i = 0; i < stages.size(); ++i)
    {
        const QJsonArray ticks = stages[i].toArray();
        constexpr qsizetype SHADER_STAGE_TIMING_FIELDS = 3;
        if (ticks.size() != SHADER_STAGE_TIMING_FIELDS)
        {
            hasUnavailableTiming = true;
            continue;
        }
        const qint64 queued = ticks[0].toInteger();
        const qint64 began = ticks[1].toInteger();
        const qint64 ended = ticks[2].toInteger();
        if (queued <= 0 || began < queued || ended < began || static_cast<uint64>(queued) < processRequestedTicks ||
            static_cast<uint64>(ended) > processObservedEndTicks)
        {
            // Reject clocks whose epoch cannot be reconciled with the editor's monotonic clock.
            hasUnavailableTiming = true;
            continue;
        }
        const uint64 stage = static_cast<uint64>(i) + 1;
        RecordShaderStageTrace(result.Request.EditTrace,
                               stage,
                               "Await shader build lane",
                               static_cast<uint64>(queued),
                               static_cast<uint64>(began));
        RecordShaderStageTrace(result.Request.EditTrace,
                               stage,
                               "Compile and validate shader stage",
                               static_cast<uint64>(began),
                               static_cast<uint64>(ended));
    }
    if (hasUnavailableTiming == true)
    {
        EndViewportTrace(BeginGraphEditStage(result.Request.EditTrace, "Shader stage timestamps unavailable"));
    }
    if (timing.value(QStringLiteral("omitted")).toInteger() > 0)
    {
        EndViewportTrace(BeginGraphEditStage(result.Request.EditTrace, "Additional shader stages omitted"));
    }
}
} // namespace

RenderGraphJob::~RenderGraphJob()
{
    if (mProcessOrNull != nullptr)
    {
        EndViewportTrace(mProcessStartTrace, "workspace closed");
        EndViewportTrace(mProcessTrace, "workspace closed");
        EndViewportTrace(mRequest.EditTrace.Lifetime, "workspace closed");
        mProcessOrNull->disconnect(this);
        mProcessOrNull->kill();
        mProcessOrNull->waitForFinished(1000);
    }
}

bool RenderGraphJob::Start(const ToolingPaths& tooling, const RenderGraphJobRequest& request)
{
    const QString package = QDir(tooling.ToolingRoot).filePath(QStringLiteral("scripts/python"));
    if (mProcessOrNull != nullptr || tooling.ToolingRoot.isEmpty() == true ||
        QFileInfo(QDir(package).filePath(QStringLiteral("ludus_tools/render_graph.py"))).isFile() == false)
    {
        return false;
    }
    mRequest = request;
    mOutput.clear();
    mIsCancelled = false;
    mProcessOrNull = new QProcess(this);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"), package);
    environment.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    if (request.Action == QStringLiteral("dump"))
    {
        // Older tooling ignores this capability request and still returns the ordinary plan.
        environment.insert(QStringLiteral("LUDUS_EDITOR_RENDER_GRAPH_OUTPUT_LIMIT"), QString::number(MAX_OUTPUT_BYTES));
        environment.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    }
    mProcessOrNull->setProcessEnvironment(environment);
    mProcessOrNull->setProcessChannelMode(QProcess::SeparateChannels);
    connect(mProcessOrNull, &QProcess::readyReadStandardOutput, this, [this]() {
        const QByteArray chunk = mProcessOrNull->readAllStandardOutput();
        if (mOutput.size() + chunk.size() > MAX_OUTPUT_BYTES)
        {
            mProcessOrNull->kill();
            return;
        }
        mOutput.append(chunk);
    });
    connect(mProcessOrNull, &QProcess::readyReadStandardError, this, [this]() {
        // Human diagnostics are not parsed; the JSON result is authoritative.
        static_cast<void>(mProcessOrNull->readAllStandardError());
    });
    connect(mProcessOrNull, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        finish(exitCode, status == QProcess::CrashExit);
    });
    connect(mProcessOrNull, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            finish(-1, true);
        }
    });
    QProcess* process = mProcessOrNull;
    connect(process, &QProcess::started, this, [this, process]() {
        if (mProcessOrNull != process)
        {
            return;
        }
        EndViewportTrace(mProcessStartTrace);
        mProcessTrace = BeginGraphEditStage(mRequest.EditTrace, "Shader tool process (observed)");
        const int64 written = process->write(mRequest.StandardInput);
        if (written != mRequest.StandardInput.size())
        {
            process->kill();
        }
        process->closeWriteChannel();
    });
    const QString python = tooling.PythonPath.isEmpty() == false ? tooling.PythonPath : QStringLiteral("python3");
    QStringList arguments{QStringLiteral("-m"),
                          QStringLiteral("ludus_tools"),
                          QStringLiteral("--json"),
                          QStringLiteral("render-graph"),
                          request.Action};
    arguments += request.Arguments;
#    if defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT)
    if (request.Action == QStringLiteral("build"))
    {
        arguments.append(QStringLiteral("--bounds-checks"));
    }
#    endif
    mProcessRequestedTicks = 0;
    if (request.EditTrace.Lifetime.Capture != 0 && request.Action == QStringLiteral("build"))
    {
        arguments.append(QStringLiteral("--trace-shader-stages"));
        mProcessRequestedTicks = profiling::NowTicks();
    }
    mProcessStartTrace = BeginGraphEditStage(mRequest.EditTrace, "Launch shader tool process");
    mProcessTrace = {};
    mProcessOrNull->start(python, arguments);
    return true;
}

void RenderGraphJob::Cancel()
{
    if (mProcessOrNull != nullptr)
    {
        mIsCancelled = true;
        mProcessOrNull->kill();
    }
}

bool RenderGraphJob::WaitForFinished(int32 milliseconds)
{
    if (mProcessOrNull != nullptr)
    {
        // QProcess emits started, readyRead and finished from inside its wait functions, so stdin is written
        // and finish() publishes before this returns.
        static_cast<void>(mProcessOrNull->waitForFinished(milliseconds));
    }
    return mProcessOrNull == nullptr;
}

void RenderGraphJob::finish(int32 exitCode, bool isCrashed)
{
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    mOutput.append(mProcessOrNull->readAllStandardOutput());
    QProcess* process = mProcessOrNull;
    mProcessOrNull = nullptr;
    process->disconnect(this);
    process->deleteLater();
    RenderGraphJobResult result;
    if (mIsCancelled == true)
    {
        result.Request = mRequest;
        result.IsCancelled = true;
        result.Code = QStringLiteral("RenderGraphCancelled");
        result.Message = QStringLiteral("Cancelled; previous results and packages are unchanged.");
    }
    else if (isCrashed == true && mOutput.isEmpty() == true)
    {
        result.Request = mRequest;
        result.Code = QStringLiteral("RenderGraphToolUnavailable");
        result.Message = QStringLiteral("The render-graph tool could not run. Check the editor's Python tooling.");
    }
    else
    {
        result = ParseOutput(mRequest, mOutput, exitCode);
    }
    if (mProcessRequestedTicks != 0)
    {
        RecordShaderBuildTrace(result, mProcessRequestedTicks, profiling::NowTicks());
    }
    const char* outcomeOrNull = result.IsSuccessful == true  ? nullptr
                                : result.IsCancelled == true ? "cancelled"
                                                             : "tool failed";
    EndViewportTrace(mProcessStartTrace, outcomeOrNull);
    EndViewportTrace(mProcessTrace, outcomeOrNull);
    Q_EMIT Finished(result);
}
#endif

bool RenderGraphJob::IsActive() const noexcept
{
    return mProcessOrNull != nullptr;
}

RenderGraphJobResult
RenderGraphJob::ParseOutput(const RenderGraphJobRequest& request, const QByteArray& output, int32 exitCode)
{
    RenderGraphJobResult result;
    result.Request = request;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(output.trimmed(), &error);
    const QJsonObject object = document.object();
    if (error.error != QJsonParseError::NoError || document.isObject() == false ||
        object.value(QStringLiteral("schema")).toInt() != 1)
    {
        result.Code = QStringLiteral("RenderGraphToolOutput");
        result.Message =
            QStringLiteral("The render-graph tool returned no versioned JSON result (exit %1).").arg(exitCode);
        return result;
    }
    if (object.contains(QStringLiteral("error")) == true)
    {
        const QJsonObject failure = object.value(QStringLiteral("error")).toObject();
        result.Code = failure.value(QStringLiteral("code")).toString();
        result.Message = failure.value(QStringLiteral("message")).toString();
        result.Location = failure.value(QStringLiteral("location")).toObject();
        result.Diagnostics = failure.value(QStringLiteral("diagnostics")).toArray();
        return result;
    }
    result.Payload = object;
    result.IsSuccessful = exitCode == 0;
    // Warnings of a successful build, such as RenderGraphBuildReasonlessFailure, follow its summary row.
    result.Warnings = object.value(QStringLiteral("build")).toObject().value(QStringLiteral("diagnostics")).toArray();
    if (result.IsSuccessful == false)
    {
        result.Code = QStringLiteral("RenderGraphRejected");
        result.Message = QStringLiteral("The render-graph tool reported a rejected result.");
    }
    return result;
}

} // namespace ludus::editor
