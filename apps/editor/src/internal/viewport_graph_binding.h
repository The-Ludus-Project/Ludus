#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_job.h"
#include "internal/render_graph_source_watch.h"

#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QObject>
#include <QScopedPointer>
#include <QStringList>
#include <QTemporaryDir>

namespace ludus::editor
{
class RenderGraphDocument;
class RenderGraphPreview;

/// One native viewport's target session. The source editor owns a separate, possibly dirty document.
/// Resolver and saved builds share a cancellable lane. Only the newest revision may publish.
class ViewportGraphBinding final : public QObject
{
    Q_OBJECT
public:
    ViewportGraphBinding(const ToolingPaths& tooling, RenderGraphPreview& inoutPreview, QObject* parent);
    void SetProject(const QString& root);
    void Enter(const QString& absolutePath, GraphBindingTarget kind = GraphBindingTarget::World);
    void Select(const QString& graph, const QString& configuration = {});
    void Cancel();
    void Refresh();
    void ClearBuildProblem();
    [[nodiscard]] bool Matches(const RenderGraphDocument& document, const QString& configuration) const;
    [[nodiscard]] bool IsCurrent() const;
    [[nodiscard]] LUDUS_INLINE bool IsBound() const noexcept
    {
        return mIsBound;
    }
    [[nodiscard]] LUDUS_INLINE bool IsPending() const noexcept
    {
        return mHasRequest;
    }
    [[nodiscard]] LUDUS_INLINE QString GetRootPath() const
    {
        return mRoot;
    }
    /// Project-relative package root of the selected saved graph, empty for the engine default.
    [[nodiscard]] QString GetProjectRootGraphPath() const;
    [[nodiscard]] LUDUS_INLINE QString GetGraph() const
    {
        return mGraph;
    }
    [[nodiscard]] LUDUS_INLINE QString GetConfiguration() const
    {
        return mConfiguration;
    }
    [[nodiscard]] LUDUS_INLINE QString GetProblem() const
    {
        return mProblem;
    }
    [[nodiscard]] LUDUS_INLINE QStringList GetGraphs() const
    {
        return mGraphs;
    }
    [[nodiscard]] LUDUS_INLINE QStringList GetConfigurations() const
    {
        return mConfigurations;
    }
    [[nodiscard]] QString DescribeChoice() const;

Q_SIGNALS:
    void Changed();
    void Invalidated();
    void PrepareBuild(QStringList& inoutArguments);
    void Loaded();

private:
    void resolve();
    void start(RenderGraphJobRequest request);
    void finish(const RenderGraphJobResult& result);
    void fail(const QString& reason);
    void build();
    [[nodiscard]] QByteArray readRevision() const;

    ToolingPaths mTooling;
    RenderGraphPreview& mPreview;
    // Destroy the worker before removing the input tree it reads, including on Editor shutdown.
    QScopedPointer<QTemporaryDir> mSnapshotOrNull;
    RenderGraphJob mJob;
    QFileSystemWatcher mWatcher;
    RenderGraphSourceWatch mSourceWatch;
    QString mProject;
    QString mFile;
    QString mTarget;
    GraphBindingTarget mKind = GraphBindingTarget::World;
    QByteArray mRevision;
    foundation::uint64 mSerial = 0;
    bool mIsBound = false;
    bool mHasRequest = false;
    QString mProblem;
    QStringList mGraphs;
    QStringList mConfigurations;
    QString mGraph;
    QString mConfiguration;
    QString mRoot;
    QString mRequestedGraph;
    QString mRequestedConfiguration;
    QString mRuntime;
};
} // namespace ludus::editor
