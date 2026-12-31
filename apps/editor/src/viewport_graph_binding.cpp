#include "internal/viewport_graph_binding.h"

#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_preview.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>

namespace ludus::editor
{
namespace
{
QStringList ReadNames(const QJsonValue& value)
{
    QStringList names;
    for (const QJsonValue entry : value.toArray())
    {
        names.append(entry.toString());
    }
    return names;
}
} // namespace

ViewportGraphBinding::ViewportGraphBinding(const ToolingPaths& tooling,
                                           RenderGraphPreview& inoutPreview,
                                           QObject* parent)
    : QObject(parent), mTooling(tooling), mPreview(inoutPreview)
{
    connect(&mJob, &RenderGraphJob::Finished, this, &ViewportGraphBinding::finish);
    connect(&mWatcher, &QFileSystemWatcher::fileChanged, this, &ViewportGraphBinding::Refresh);
    connect(&mWatcher, &QFileSystemWatcher::directoryChanged, this, &ViewportGraphBinding::Refresh);
    connect(&mSourceWatch, &RenderGraphSourceWatch::SourcesChanged, this, [this]() {
        if (mIsBound == true && mTarget.isEmpty() == false)
        {
            resolve();
        }
    });
}

QByteArray ViewportGraphBinding::readRevision() const
{
    if (mFile.isEmpty() == true)
    {
        return {};
    }
    const QFileInfo info(mFile);
    // On case-sensitive filesystems the exact path can be absent even though the resolver
    // must report an ambiguous spelling. Send that case through the same policy check.
    const QStringList names = QDir(mProject).entryList({info.fileName()}, QDir::AllEntries | QDir::System);
    if (names.size() > 1 || (names.isEmpty() == false && names.first() != info.fileName()))
    {
        return QByteArrayLiteral("ambiguous");
    }
    if (info.isSymLink() == true)
    {
        return QByteArrayLiteral("link");
    }
    if (info.exists() == false)
    {
        return {};
    }
    QFile file(mFile);
    // Admission belongs to the resolver. Bound the change detector even for invalid files.
    if (info.isFile() == false || info.size() > RenderGraphJob::MAX_OUTPUT_BYTES ||
        file.open(QIODevice::ReadOnly) == false)
    {
        return QByteArrayLiteral("unreadable");
    }
    return QCryptographicHash::hash(file.read(RenderGraphJob::MAX_OUTPUT_BYTES), QCryptographicHash::Sha256);
}

void ViewportGraphBinding::SetProject(const QString& root)
{
    const QStringList previous = mWatcher.files() + mWatcher.directories();
    if (previous.isEmpty() == false)
    {
        mWatcher.removePaths(previous);
    }
    mProject = root;
    mFile = root.isEmpty() == true ? QString{} : QDir(root).filePath(QStringLiteral("ludus.rendering.json"));
    if (root.isEmpty() == false)
    {
        mWatcher.addPath(root);
    }
    Enter({});
}

void ViewportGraphBinding::Enter(const QString& absolutePath, GraphBindingTarget kind)
{
    mTarget = absolutePath.isEmpty() == true ? QString{} : QDir(mProject).relativeFilePath(absolutePath);
    mKind = kind;
    mRequestedGraph.clear();
    mRequestedConfiguration.clear();
    resolve();
}

void ViewportGraphBinding::Select(const QString& graph, const QString& configuration)
{
    if (mIsBound == true && mGraphs.contains(graph) == true &&
        (configuration.isEmpty() == true || (graph == mGraph && mConfigurations.contains(configuration) == true)))
    {
        mRequestedGraph = graph;
        mRequestedConfiguration = configuration;
        resolve();
    }
}

void ViewportGraphBinding::Refresh()
{
    if (IsCurrent() == false)
    {
        resolve();
    }
    else if (mIsBound == true && mWatcher.files().contains(mFile) == false && QFileInfo(mFile).isFile() == true)
    {
        mWatcher.addPath(mFile);
    }
}

bool ViewportGraphBinding::IsCurrent() const
{
    return mRevision == readRevision();
}

bool ViewportGraphBinding::Matches(const RenderGraphDocument& document, const QString& configuration) const
{
    if (mIsBound == false)
    {
        return true;
    }
    if (mGraph.isEmpty() == true || mConfiguration != configuration)
    {
        return false;
    }
    return document.IsBuiltIn() == true ? mGraph == QStringLiteral("engine:raster")
                                        : mRoot == QDir(document.GetPackageRoot()).filePath(document.GetRootGraph());
}

QString ViewportGraphBinding::GetProjectRootGraphPath() const
{
    return mRoot.isEmpty() == true ? QString() : QDir(mProject).relativeFilePath(mRoot);
}

QString ViewportGraphBinding::DescribeChoice() const
{
    if (mIsBound == false)
    {
        return {};
    }
    if (mGraph.isEmpty() == true)
    {
        return mTarget;
    }
    return QStringLiteral("%1 · %2 / %3").arg(mTarget, mGraph, mConfiguration);
}

void ViewportGraphBinding::resolve()
{
    const bool isPreviouslyBound = mIsBound;
    mRevision = readRevision();
    mIsBound = mRevision.isEmpty() == false;
    if (mIsBound == false && isPreviouslyBound == false)
    {
        return;
    }
    ++mSerial;
    mJob.Cancel();
    mProblem.clear();
    mGraph.clear();
    mRoot.clear();
    mConfiguration.clear();
    mGraphs.clear();
    mConfigurations.clear();
    mSourceWatch.SetDocument({}, {});
    mHasRequest = mIsBound == true && mTarget.isEmpty() == false;
    if (mIsBound == true && mWatcher.files().contains(mFile) == false && QFileInfo(mFile).isFile() == true)
    {
        mWatcher.addPath(mFile);
    }
    mPreview.BeginTargetSession(mIsBound == true ? mTarget : QString{});
    Q_EMIT Invalidated();
    if (mHasRequest == true && mJob.IsActive() == false)
    {
        start(MakeGraphBindingRequest(mProject, mKind, mTarget, mRequestedGraph, mRequestedConfiguration));
    }
    Q_EMIT Changed();
}

void ViewportGraphBinding::start(RenderGraphJobRequest request)
{
    request.Request = mSerial;
    if (mJob.Start(mTooling, request) == false)
    {
        fail(QStringLiteral("Check the Editor Python tooling and reopen the World to retry."));
    }
}

void ViewportGraphBinding::Cancel()
{
    if (mHasRequest == true)
    {
        ++mSerial;
        mJob.Cancel();
        fail(QStringLiteral("Viewport build cancelled. Reopen the World or select a graph to retry."));
    }
}

void ViewportGraphBinding::ClearBuildProblem()
{
    if (mGraph.isEmpty() == false && mProblem.isEmpty() == false)
    {
        mProblem.clear();
        Q_EMIT Changed();
    }
}

void ViewportGraphBinding::fail(const QString& reason)
{
    mHasRequest = false;
    mProblem = reason;
    Q_EMIT Changed();
}

void ViewportGraphBinding::finish(const RenderGraphJobResult& result)
{
    mSnapshotOrNull.reset();
    if (result.Request.Request != mSerial)
    {
        if (mHasRequest == true)
        {
            start(MakeGraphBindingRequest(mProject, mKind, mTarget, mRequestedGraph, mRequestedConfiguration));
        }
        return;
    }
    if (IsCurrent() == false)
    {
        resolve();
        return;
    }
    if (result.IsSuccessful == false)
    {
        const QString field = result.Location.value(QStringLiteral("field")).toString();
        if (result.Request.Action == QStringLiteral("resolve") && mRequestedGraph.isEmpty() == false &&
            (field == QStringLiteral("request.graph") || field == QStringLiteral("request.configuration")))
        {
            // A saved binding change revoked the temporary choice. Ask the policy owner for
            // the new default. Document errors never select another renderer.
            mRequestedGraph.clear();
            mRequestedConfiguration.clear();
            start(MakeGraphBindingRequest(mProject, mKind, mTarget));
            return;
        }
        fail(result.Message);
        return;
    }
    RenderGraphPreviewSource source;
    if (result.Request.Action == QStringLiteral("resolve"))
    {
        const QJsonObject binding = result.Payload.value(QStringLiteral("bindings")).toObject();
        mGraphs = ReadNames(binding.value(QStringLiteral("allowed")));
        mGraph = binding.value(QStringLiteral("graph")).toString();
        mConfiguration = binding.value(QStringLiteral("configuration")).toString();
        mConfigurations = ReadNames(binding.value(QStringLiteral("configurations")));
        if (mGraphs.contains(mGraph) == false || mConfigurations.contains(mConfiguration) == false)
        {
            mGraph.clear();
            fail(QStringLiteral("Update the project tooling and reopen the World to resolve its graph choices."));
            return;
        }
        mPreview.BeginTargetSession(DescribeChoice());
        if (mGraph != QStringLiteral("engine:raster"))
        {
            mRoot = QDir(mProject).filePath(binding.value(QStringLiteral("root")).toString());
            build();
            return;
        }
        mRuntime = GetDefaultRenderGraphRuntime();
    }
    else
    {
        const QJsonObject runtime = result.Payload.value(QStringLiteral("runtime")).toObject();
        if (runtime.value(QStringLiteral("configuration")).toString() != mConfiguration ||
            QDir::cleanPath(runtime.value(QStringLiteral("runtime_package")).toString()) != mRuntime)
        {
            fail(QStringLiteral("The build returned a different runtime. Select the graph again to rebuild."));
            return;
        }
        RenderGraphDocument current;
        if (current.Load(QFileInfo(mRoot).absolutePath(), DEFAULT_RENDER_GRAPH_ROOT) != RenderGraphDocumentStatus::Ok ||
            ComputeRenderGraphBuildIdentity(current, mConfiguration, RenderGraphSource::Saved) !=
                result.Request.InputIdentity)
        {
            resolve();
            return;
        }
        source.Configuration = mConfiguration;
        source.Generation = runtime.value(QStringLiteral("generation")).toString().toLatin1();
        source.RuntimeIdentity = runtime.value(QStringLiteral("sha256")).toString().toLatin1();
        source.ModelDirectory = QFileInfo(mRoot).absolutePath();
        source.RootFile = DEFAULT_RENDER_GRAPH_ROOT;
        source.ProjectGraphPath = GetProjectRootGraphPath();
        source.InputIdentity = result.Request.InputIdentity;
        source.SourceRevision = result.Request.Revision;
    }
    mHasRequest = false;
    const RenderGraphPreviewLoad loaded = mPreview.Load(mRuntime, GetDefaultRenderGraphRuntime(), source);
    if (loaded != RenderGraphPreviewLoad::Staged && loaded != RenderGraphPreviewLoad::Waiting)
    {
        fail(mPreview.GetDisplayStatus());
        return;
    }
    Q_EMIT Loaded();
    Q_EMIT Changed();
}

void ViewportGraphBinding::build()
{
    RenderGraphDocument document;
    if (document.Load(QFileInfo(mRoot).absolutePath(), DEFAULT_RENDER_GRAPH_ROOT) != RenderGraphDocumentStatus::Ok)
    {
        fail(QStringLiteral("Repair %1 and select the graph again.").arg(mRoot));
        return;
    }
    mSourceWatch.SetDocument(document, {});
    const QString directory = QDir(mProject).filePath(QStringLiteral("out/render-graph/viewport/") + mGraph);
    RenderGraphJobRequest request;
    request.Action = QStringLiteral("build");
    request.Source = RenderGraphSource::Saved;
    request.Revision = document.GetRevision(request.Source);
    request.InputIdentity = ComputeRenderGraphBuildIdentity(document, mConfiguration, request.Source);
    mSnapshotOrNull.reset(new QTemporaryDir);
    request.SnapshotDirectory = mSnapshotOrNull->path();
    if (mSnapshotOrNull->isValid() == false ||
        document.WriteSnapshot(request.SnapshotDirectory, request.Source) != RenderGraphDocumentStatus::Ok)
    {
        mSnapshotOrNull.reset();
        fail(QStringLiteral("Check write access to the temporary folder and select the graph again."));
        return;
    }
    mRuntime = directory + QStringLiteral("/main.lurgrt");
    request.Arguments = {request.SnapshotDirectory + QStringLiteral("/main.lushader.json"),
                         directory + QStringLiteral("/build"),
                         QStringLiteral("--root"),
                         request.SnapshotDirectory,
                         QStringLiteral("--runtime-package"),
                         mRuntime,
                         QStringLiteral("--configuration"),
                         mConfiguration};
    Q_EMIT PrepareBuild(request.Arguments);
    start(request);
    if (mJob.IsActive() == false)
    {
        mSnapshotOrNull.reset();
    }
    Q_EMIT Changed();
}
} // namespace ludus::editor
