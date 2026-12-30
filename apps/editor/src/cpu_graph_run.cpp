#include "internal/cpu_graph_run.h"

#include "internal/render_graph_document.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_graph_binding.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// A World binding selects its saved package independently of the graph currently open on the canvas.
struct Selection final
{
    RenderGraphDocument Saved;
    const RenderGraphDocument* DocumentOrNull = nullptr;
    QString Configuration;
    QString ProjectGraphPath;
    QString Output;
    QByteArray Identity;

    bool Resolve(RendererWorkspace& inoutWorkspace)
    {
        const ViewportGraphBinding* bindingOrNull = inoutWorkspace.GetViewportBindingOrNull();
        RenderGraphPreview* previewOrNull = inoutWorkspace.GetPreviewOrNull();
        if (previewOrNull == nullptr)
        {
            return false;
        }
        Output = previewOrNull->GetOutputTarget();
        DocumentOrNull = &inoutWorkspace.GetDocument();
        Configuration = inoutWorkspace.GetConfiguration();
        if (bindingOrNull != nullptr && bindingOrNull->IsBound() == true)
        {
            const QFileInfo root(bindingOrNull->GetRootPath());
            if (root.isFile() == false ||
                Saved.Load(root.absolutePath(), root.fileName()) != RenderGraphDocumentStatus::Ok)
            {
                return false;
            }
            DocumentOrNull = &Saved;
            Configuration = bindingOrNull->GetConfiguration();
            ProjectGraphPath = bindingOrNull->GetProjectRootGraphPath();
        }
        else
        {
            ProjectGraphPath = inoutWorkspace.GetProjectRootGraphPath();
        }
        if (DocumentOrNull->IsLoaded() == false || Configuration.isEmpty() == true)
        {
            return false;
        }
        Identity = ComputeRenderGraphBuildIdentity(*DocumentOrNull, Configuration);
        return Identity.isEmpty() == false;
    }
};
} // namespace

CpuGraphRun::CpuGraphRun(QObject* parent) : QObject(parent)
{
    connect(&mBuild, &RenderGraphJob::Finished, this, [this](const RenderGraphJobResult& result) {
        if (result.IsSuccessful == false || mCancellation.IsCancelled() == true)
        {
            finish({}, QStringLiteral("CPU build failed. %1").arg(result.Message));
            return;
        }
        const QJsonObject frame = result.Payload.value(QStringLiteral("frame")).toObject();
        if (frame.isEmpty() == true || isCurrent() == false)
        {
            finish({}, QStringLiteral("CPU inputs changed or the tools returned no frame. Check the SDK and retry."));
            return;
        }
        mSessionOrNull = new CpuGraphSession(mDirectory);
        mSessionOrNull->moveToThread(&mThread);
        connect(&mThread, &QThread::finished, mSessionOrNull, &QObject::deleteLater);
        if (mThread.isRunning() == false)
        {
            mThread.start();
        }
        execute(frame);
    });
}

CpuGraphRun::~CpuGraphRun()
{
    Cancel();
    mThread.quit();
    mThread.wait();
}

void CpuGraphRun::retire()
{
    if (mSessionOrNull != nullptr)
    {
        mSessionOrNull->deleteLater();
        mSessionOrNull = nullptr;
    }
    mDirectory.reset();
    mExtraction = {};
}

void CpuGraphRun::Cancel()
{
    if (mIsBusy == true)
    {
        mCancellation.Cancel();
        mBuild.Cancel();
    }
}

void CpuGraphRun::Reset()
{
    if (mIsBusy == true)
    {
        Cancel();
    }
    else
    {
        retire();
    }
}

bool CpuGraphRun::isCurrent() const
{
    if (mSource.isNull() == true || mWorkspace.isNull() == true || mWorkspace->GetPreviewOrNull() == nullptr)
    {
        return false;
    }
    if (mIsStep == false)
    {
        return true;
    }
    Selection selected;
    return mWorkspace->GetPreviewSourceOrNull() == mSource.data() &&
           mWorkspace->GetPreviewOrNull()->IsPaused() == true && mSource->GetWorldRevision() == mOrigin.WorldRevision &&
           mSource->GetCameraRevision() == mCamera && mSource->GetSequencePreviewRevision() == mSequence &&
           mSource->GetDrawableSize() == mSize && selected.Resolve(*mWorkspace) == true &&
           mWorkspace->GetCaptureExecution() == mExecution && selected.Identity == mOrigin.InputIdentity &&
           selected.Output == mOrigin.Output;
}

bool CpuGraphRun::Start(QWidget& inoutOwner,
                        RendererWorkspace& inoutWorkspace,
                        RenderPreview& inoutSource,
                        QSize size,
                        bool isStep,
                        QString& outError,
                        bool shouldValidateOnly)
{
    Selection selected;
    if (mIsBusy == true || size.isEmpty() == true || selected.Resolve(inoutWorkspace) == false)
    {
        outError = QStringLiteral("Open a World and select a project graph configuration with an offscreen Export.");
        return false;
    }
    if (shouldValidateOnly == false && isStep == true && mIsStep == true && mSessionOrNull != nullptr &&
        mSource.data() == &inoutSource && mWorkspace.data() == &inoutWorkspace && isCurrent() == true)
    {
        mIsBusy = true;
        mCancellation.Reset();
        execute({});
        return true;
    }
    retire();
    mIsStep = isStep;
    mShouldValidateOnly = shouldValidateOnly;
    mExecution = inoutWorkspace.GetCaptureExecution();
    mWorkspace = &inoutWorkspace;
    mSource = &inoutSource;
    mSize = size;
    mCamera = inoutSource.GetCameraRevision();
    mSequence = inoutSource.GetSequencePreviewRevision();
    const RenderGraphDocument& document = *selected.DocumentOrNull;
    ++mOrigin.Generation;
    mOrigin.WorldRevision = inoutSource.GetWorldRevision();
    mOrigin.SourceRevision = document.GetRevision();
    mOrigin.Configuration = selected.Configuration;
    mOrigin.Output = selected.Output;
    mOrigin.Graph = document.GetRootGraph();
    mOrigin.ProjectGraphPath = selected.ProjectGraphPath;
    mOrigin.InputIdentity = selected.Identity;
    mOrigin.TargetChoice = QStringLiteral("CPU");
    graphics::renderer::ViewDescription view;
    if (inoutSource.DescribeConventionalView(static_cast<uint32>(size.width()),
                                             static_cast<uint32>(size.height()),
                                             view,
                                             outError) == false ||
        MakeRenderGraphExtraction(inoutSource.MakeSequencePreviewScene(),
                                  view,
                                  mOrigin.WorldRevision,
                                  mExtraction,
                                  outError) == false)
    {
        return false;
    }
    mDirectory = QSharedPointer<QTemporaryDir>::create();
    const QString source = mDirectory->filePath(QStringLiteral("source"));
    if (mDirectory->isValid() == false || QDir().mkpath(source) == false ||
        document.WriteSnapshot(source) != RenderGraphDocumentStatus::Ok)
    {
        outError = QStringLiteral("CPU cannot copy the graph. Check the temporary directory and available space.");
        return false;
    }
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("prepare-cpu-frame");
    const QString manifest = GetRenderGraphManifestFile(document.GetRootGraph());
    request.Arguments = {QDir(source).filePath(manifest),
                         mDirectory->filePath(QStringLiteral("host")),
                         QStringLiteral("--configuration"),
                         selected.Configuration,
                         QStringLiteral("--width"),
                         QString::number(size.width()),
                         QStringLiteral("--height"),
                         QString::number(size.height()),
                         QStringLiteral("--trust-source")};
    if (mExecution.isEmpty() == false)
    {
        QFile file(mDirectory->filePath(QStringLiteral("execution.json")));
        const QByteArray data = QJsonDocument(mExecution).toJson(QJsonDocument::Compact);
        if (file.open(QIODevice::WriteOnly) == false || file.write(data) != data.size() || file.flush() == false)
        {
            outError = QStringLiteral("Cannot stage execution settings. Check the temporary directory.");
            return false;
        }
        request.Arguments << QStringLiteral("--execution") << file.fileName();
    }
    const ToolingPaths tools = inoutWorkspace.GetCpuBuildTools(request.Arguments);
    QMessageBox trust(
        QMessageBox::Warning,
        QStringLiteral("Run native shaders?"),
        QStringLiteral("%1 · %2\nCPU shaders run native code with your account's permissions. Only run source and "
                       "tools you have reviewed and trust.")
            .arg(QDir(document.GetPackageRoot()).filePath(document.GetRootGraph()), selected.Configuration),
        QMessageBox::Cancel,
        &inoutOwner);
    if (mExecution.isEmpty() == false)
    {
        trust.setInformativeText(
            QStringLiteral("%1 · %2 · %3")
                .arg(
                    shouldValidateOnly == true ? QStringLiteral("Validate only")
                                               : QStringLiteral("Host shaders and exports"),
                    mExecution.value(QStringLiteral("schedule")).toString(),
                    mExecution.value(QStringLiteral("allowed")).toVariant().toStringList().join(QStringLiteral(", "))));
    }
    trust.setTextFormat(Qt::PlainText);
    QPushButton* run = trust.addButton(QStringLiteral("Run on CPU"), QMessageBox::AcceptRole);
    trust.setDefaultButton(QMessageBox::Cancel);
    trust.exec();
    if (trust.clickedButton() != run || isCurrent() == false)
    {
        outError = QStringLiteral("CPU run cancelled. Review the current graph before trying again.");
        return false;
    }
    mCancellation.Reset();
    mIsBusy = true;
    if (mBuild.Start(tools, request) == false)
    {
        mIsBusy = false;
        outError = QStringLiteral("CPU build tools unavailable. Repair the project's Editor tooling and retry.");
        return false;
    }
    Q_EMIT Progress(QStringLiteral("CPU · Compiling %1…").arg(mOrigin.Configuration));
    return true;
}

void CpuGraphRun::execute(const QJsonObject& frame)
{
    Q_EMIT Progress(QStringLiteral("CPU · Preparing World…"));
    QMetaObject::invokeMethod(
        mSessionOrNull,
        [this, frame]() {
            QString error;
            QJsonObject report;
            if (frame.isEmpty() == false && mExecution.isEmpty() == false)
            {
                const QJsonObject request = frame.value(QStringLiteral("execution")).toObject();
                error = request.isEmpty() == true
                            ? QStringLiteral("Execution request missing. Update the project tools.")
                            : mSessionOrNull->Plan(request, report);
            }
            if (frame.isEmpty() == false && error.isEmpty() == true && mShouldValidateOnly == false)
            {
                error = mSessionOrNull->Prepare(frame, mExtraction, mOrigin.Output);
            }
            CpuGraphImage image;
            if (mShouldValidateOnly == false && error.isEmpty() == true && mCancellation.IsCancelled() == false)
            {
                graphics::renderer::CpuGraphFrame request;
                request.Cancellation.ContextOrNull = &mCancellation;
                request.Cancellation.IsRequestedOrNull = [](void* contextOrNull) noexcept {
                    return static_cast<TextureConversionCancellation*>(contextOrNull)->IsCancelled();
                };
                request.Progress.ContextOrNull = this;
                request.Progress.NotifyOrNull = [](void* contextOrNull,
                                                   const graphics::render_graph_cpu::CpuExecutionReport& report,
                                                   uint32 total) noexcept {
                    CpuGraphRun* owner = static_cast<CpuGraphRun*>(contextOrNull);
                    Q_EMIT owner->Progress(
                        QStringLiteral("CPU · Pass %1 of %2").arg(report.CompletedPassCount).arg(total));
                };
                error = mSessionOrNull->Execute(request, mCancellation, image);
            }
            QMetaObject::invokeMethod(
                this,
                [this, image, error, report]() {
                    if (report.isEmpty() == false && error.isEmpty() == true && mCancellation.IsCancelled() == false &&
                        isCurrent() == true)
                    {
                        Q_EMIT mWorkspace->CapturePlanReady(report);
                    }
                    finish(image, error);
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void CpuGraphRun::finish(const CpuGraphImage& image, const QString& error)
{
    QString message = error;
    if (mCancellation.IsCancelled() == true)
    {
        message = QStringLiteral("CPU render cancelled.");
    }
    else if (message.isEmpty() == true && isCurrent() == false)
    {
        message = QStringLiteral("World, camera, size or graph changed. Step again to render the current inputs.");
    }
    if (mShouldValidateOnly == true || mIsStep == false || message.isEmpty() == false)
    {
        retire();
    }
    mIsBusy = false;
    Q_EMIT Finished(image, message);
}
} // namespace ludus::editor
