#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_explorer.h"

#include <QPointer>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QLineEdit;
class QObject;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
class EmptySearchNotice;

/// What Shader Explorer needs from the workspace that owns the render-graph package
/// (rendering workspace RW2). GUI thread only.
class RenderGraphShaderExplorerHost
{
public:
    virtual ~RenderGraphShaderExplorerHost() = default;
    /// The loaded package's draft explorer (BuildRenderGraphShaderExplorer), or one with only a
    /// Message when no package is loaded.
    [[nodiscard]] virtual RenderGraphShaderExplorer BuildShaderExplorer() const = 0;
    /// Open target's source at its entry function and prefer its program context. False, changing
    /// nothing, with the reason and its repair in outReason, when target no longer resolves as
    /// Current in the draft. Needs no visible canvas.
    [[nodiscard]] virtual bool OpenShaderExplorerStage(const RenderGraphShaderTarget& target, QString& outReason) = 0;
    /// Open package file `file` at its first line. False with outReason when it is not a package file.
    [[nodiscard]] virtual bool OpenShaderExplorerSource(const QString& file, QString& outReason) = 0;
    /// Show target's node on the canvas through its caller path. False with outReason when the path
    /// or node no longer exists.
    [[nodiscard]] virtual bool ShowShaderExplorerNode(const RenderGraphShaderTarget& target, QString& outReason) = 0;

protected:
    RenderGraphShaderExplorerHost() = default;
    RenderGraphShaderExplorerHost(const RenderGraphShaderExplorerHost&) = default;
    RenderGraphShaderExplorerHost& operator=(const RenderGraphShaderExplorerHost&) = default;
};

/// The Shader Explorer tool window (rendering workspace RW2): every shader stage of the open
/// render-graph package by root configuration, pass instance and stage, and every source with
/// its programs and includes. Rows mark inactive, generated, shared and unavailable sources and
/// show full program IDs with their manifest; Copy Program ID copies the full ID. Opening a row
/// goes through the host, which re-validates the stage, so a stale row reports its repair here
/// instead of opening another program. Never edits a document. GUI thread only.
class RenderGraphShaderExplorerWindow final : public QWidget
{
    Q_OBJECT
public:
    /// Item data role holding a row's stage index, or -1.
    static constexpr foundation::int32 STAGE_ROLE = Qt::UserRole;
    /// Item data role holding a row's package file, or empty.
    static constexpr foundation::int32 FILE_ROLE = Qt::UserRole + 1;

    explicit RenderGraphShaderExplorerWindow(QWidget* parentOrNull = nullptr);

    /// Attach the host and rebuild. The window keeps a guarded pointer: `inoutHostLifetime` is the
    /// QObject whose destruction ends `inoutHost`; it may be destroyed first.
    void Attach(RenderGraphShaderExplorerHost& inoutHost, QObject& inoutHostLifetime);
    /// Rebuild from the host's draft, keeping the filter and the selected row when it still exists.
    /// Shows why when no package is loaded or the host is gone.
    void Refresh();
    /// Select the Sources row of package file `file` and the stages that compile it. False when
    /// the explorer lists no such source.
    bool RevealFile(const QString& file);
    /// Show only rows whose text contains `filter`, ignoring case, with their ancestors.
    void SetFilter(const QString& filter);
    /// Open the stage or source of the current row. False with the reason in the window.
    bool OpenCurrent();
    /// Show the current stage row's node on the canvas. False with the reason in the window.
    bool ShowCurrentNode();
    /// Copy the current row's full program ID (`<id> (<manifest>)` in the tooltip; the ID alone on
    /// the clipboard). False when the row names no program.
    bool CopyCurrentProgram();
    /// Select the row of stage index `stage` in GetExplorer().Stages. False when it is filtered out.
    bool SelectStage(foundation::int32 stage);
    [[nodiscard]] LUDUS_INLINE const RenderGraphShaderExplorer& GetExplorer() const noexcept
    {
        return mExplorer;
    }
    [[nodiscard]] QString GetStatus() const;
    [[nodiscard]] LUDUS_INLINE QTreeWidget& GetTree() noexcept
    {
        return *mTree;
    }

Q_SIGNALS:
    /// RevealFile selected a row; the host raises the window.
    void RevealRequested();

private:
    void report(const QString& message);
    void populate();
    void updateActions();
    bool activateItem(const QTreeWidgetItem* itemOrNull);
    [[nodiscard]] RenderGraphShaderExplorerHost* hostOrNull() const;
    [[nodiscard]] const RenderGraphShaderExplorerStage* currentStageOrNull() const;
    QLineEdit* mFilter;
    QLabel* mSummary;
    EmptySearchNotice* mNoMatches;
    QLabel* mStatus;
    QPushButton* mOpen;
    QPushButton* mShowNode;
    QPushButton* mCopyProgram;
    QTreeWidget* mTree;
    RenderGraphShaderExplorerHost* mHostOrNull = nullptr;
    QPointer<QObject> mHostLifetime;
    RenderGraphShaderExplorer mExplorer;
};
} // namespace ludus::editor
