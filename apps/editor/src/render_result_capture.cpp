#include "internal/render_result_capture.h"

#include <QJsonDocument>
#include <QTimer>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString LIST_ACTION = QStringLiteral("list-results");
const QString SAVE_ACTION = QStringLiteral("save-result");
const QString COMPARE_ACTION = QStringLiteral("compare-result");

[[nodiscard]] QJsonObject MakeUncertaintyJson(const RenderResultUncertainty& uncertainty)
{
    QJsonObject json{{QStringLiteral("kind"), uncertainty.Kind}};
    if (uncertainty.Kind == QStringLiteral("Entered"))
    {
        json.insert(QStringLiteral("value"), uncertainty.Value);
    }
    if (uncertainty.Kind == QStringLiteral("Variable"))
    {
        json.insert(QStringLiteral("variable"), uncertainty.Variable);
    }
    return json;
}

[[nodiscard]] QJsonObject MakeChoiceJson(const RenderResultChoice& choice)
{
    QJsonArray fields;
    for (const RenderResultField& field : choice.Fields)
    {
        fields.append(QJsonObject{
            {QStringLiteral("id"), field.Id},
            {QStringLiteral("uncertainty"), MakeUncertaintyJson(field.Uncertainty)},
            {QStringLiteral("tolerance"),
             QJsonObject{{QStringLiteral("absolute"), field.Absolute}, {QStringLiteral("relative"), field.Relative}}},
        });
    }
    return {
        {QStringLiteral("name"), choice.Name},
        {QStringLiteral("fields"), fields},
        {QStringLiteral("settings"), QJsonArray::fromStringList(choice.FixedSettings)},
        {QStringLiteral("variables"), QJsonArray::fromStringList(choice.FixedVariables)},
        {QStringLiteral("is_view_fixed"), choice.IsViewFixed},
        {QStringLiteral("comparison"), choice.Comparison},
    };
}

[[nodiscard]] RenderGraphJobRequest MakeCaptureRequest(const QString& action, const RenderResultCapture& capture)
{
    RenderGraphJobRequest request;
    request.Action = action;
    request.Arguments = {capture.RootGraph,
                         QStringLiteral("--root=") + capture.Package.path(),
                         QStringLiteral("--project=") + capture.ProjectRoot};
    return request;
}
} // namespace

RenderResultTool::RenderResultTool(const ToolingPaths& tooling, QObject* parentOrNull)
    : QObject(parentOrNull), mTooling(tooling)
{
    connect(&mJob, &RenderGraphJob::Finished, this, [this](const RenderGraphJobResult& result) {
        if (mHasNext == true)
        {
            run();
            return;
        }
        if (result.Request.Request == mSerial)
        {
            Q_EMIT Finished(result);
        }
    });
}

void RenderResultTool::List(const QString& projectRoot)
{
    RenderGraphJobRequest request;
    request.Action = LIST_ACTION;
    request.Arguments = {QStringLiteral("--project=") + projectRoot};
    start(request);
}

void RenderResultTool::Save(const RenderResultCapture& capture,
                            const RenderResultChoice& choice,
                            const QString& replacedDigest)
{
    RenderGraphJobRequest request = MakeCaptureRequest(SAVE_ACTION, capture);
    if (replacedDigest.isEmpty() == false)
    {
        request.Arguments.append(QStringLiteral("--replace=") + replacedDigest);
    }
    QJsonObject input = capture.Request;
    input.insert(QStringLiteral("result"), MakeChoiceJson(choice));
    request.StandardInput = QJsonDocument(input).toJson(QJsonDocument::Compact);
    start(request);
}

void RenderResultTool::Compare(const RenderResultCapture& capture,
                               const QString& baseline,
                               bool shouldAllowMethodChange)
{
    RenderGraphJobRequest request = MakeCaptureRequest(COMPARE_ACTION, capture);
    request.Arguments.append(QStringLiteral("--baseline=") + baseline);
    if (shouldAllowMethodChange == true)
    {
        request.Arguments.append(QStringLiteral("--allow-method-change"));
    }
    request.StandardInput = QJsonDocument(capture.Request).toJson(QJsonDocument::Compact);
    start(request);
}

void RenderResultTool::start(const RenderGraphJobRequest& request)
{
    mNext = request;
    mNext.Request = ++mSerial;
    mHasNext = true;
    if (mJob.IsActive() == true)
    {
        // Its end starts this one.
        mJob.Cancel();
        return;
    }
    run();
}

void RenderResultTool::run()
{
    mHasNext = false;
    const RenderGraphJobRequest request = mNext;
    if (mJob.Start(mTooling, request) == true)
    {
        return;
    }
    RenderGraphJobResult result;
    result.Request = request;
    result.Code = QStringLiteral("MissingTools");
    result.Message =
        QStringLiteral("The project tools are unavailable, so baselines cannot be read or saved. Start the "
                       "desktop Editor from an engine checkout or installed SDK with its Python tools.");
    // The caller connects and finishes its own change first.
    QTimer::singleShot(0, this, [this, result]() {
        if (result.Request.Request == mSerial)
        {
            Q_EMIT Finished(result);
        }
    });
}
} // namespace ludus::editor
