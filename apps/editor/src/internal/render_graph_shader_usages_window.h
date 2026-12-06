#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_usages.h"

#include <QPointer>
#include <QString>
#include <QTextCursor>
#include <QWidget>

class QLabel;
class QObject;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace ludus::editor
{
class CodeNavigation;

/// What the Used By window needs from the workspace that owns the render-graph package
/// (code editor M7). GUI thread only.
class RenderGraphShaderUsageHost
{
public:
    virtual ~RenderGraphShaderUsageHost() = default;
    /// List the current draft's uses of package source `source`.
    [[nodiscard]] virtual RenderGraphShaderUsages FindShaderUsages(const QString& source) const = 0;
    /// Whether `use`, taken from `usages`, still names the same node and program in the current
    /// draft of the same package.
    [[nodiscard]] virtual bool IsShaderUseCurrent(const RenderGraphShaderUsages& usages,
                                                  const RenderGraphShaderUse& use) const = 0;
    /// Show `use`: select its node on the graph canvas, or open its manifest record for a
    /// Registration. False, changing nothing, when it cannot be shown.
    [[nodiscard]] virtual bool OpenShaderUse(const RenderGraphShaderUse& use) = 0;

protected:
    RenderGraphShaderUsageHost() = default;
    RenderGraphShaderUsageHost(const RenderGraphShaderUsageHost&) = default;
    RenderGraphShaderUsageHost& operator=(const RenderGraphShaderUsageHost&) = default;
};

/// The Used By tool window (code editor M7, CE14): the graphs, nodes, programs and variants
/// that compile a shader source, grouped by graph file and kept while the author follows them.
/// A row opens its use through the host, after checking that the use still names the same node
/// and program; Return to Source goes back to the caret where Used By ran. The window never
/// edits a document. GUI thread only.
class RenderGraphShaderUsagesWindow final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphShaderUsagesWindow(QWidget* parentOrNull = nullptr);
    /// Replace the shown result. The window keeps guarded pointers: `inoutHostLifetime` is the
    /// QObject whose destruction ends `inoutHost`, and `inoutOrigin` ran the query at its editor's
    /// caret. Either may be destroyed first.
    void Show(RenderGraphShaderUsageHost& inoutHost,
              QObject& inoutHostLifetime,
              CodeNavigation& inoutOrigin,
              const RenderGraphShaderUsages& usages);
    /// Open the use at `index` in result order. False, with the reason and its repair in the
    /// window, when the package closed or the use changed after the query.
    bool ActivateResult(foundation::int32 index);
    /// Reveal the source tab and caret the query ran from. False, with the reason in the
    /// window, when that tab has closed.
    bool ReturnToSource();
    /// List the current uses of the same source again. False when the package has closed.
    bool FindAgain();
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetResultCount() const noexcept
    {
        return static_cast<foundation::int32>(mUsages.Uses.size());
    }
    /// The shown result, for tests and hosts.
    [[nodiscard]] LUDUS_INLINE const RenderGraphShaderUsages& GetUsages() const noexcept
    {
        return mUsages;
    }
    /// The summary and any failure message, for tests and accessibility.
    [[nodiscard]] QString GetSummary() const;
    [[nodiscard]] QString GetStatus() const;

Q_SIGNALS:
    /// A new result replaced the previous one; the host raises the window.
    void ResultsShown();

private:
    void report(const QString& message);
    void showUsages(const RenderGraphShaderUsages& usages);
    void activateItem(const QTreeWidgetItem* item);
    QLabel* mSummary;
    QLabel* mStatus;
    QPushButton* mReturn;
    QPushButton* mFindAgain;
    QTreeWidget* mResults;
    RenderGraphShaderUsageHost* mHostOrNull = nullptr;
    QPointer<QObject> mHostLifetime;
    QPointer<CodeNavigation> mOrigin;
    /// The request caret, anchored in the origin editor's document so edits move it.
    QTextCursor mOriginCursor;
    RenderGraphShaderUsages mUsages;
};
} // namespace ludus::editor
