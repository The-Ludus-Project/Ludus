#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_usages.h"

#include <QFrame>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QHBoxLayout;
class QLabel;
class QToolButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// The shader stage actions of the selected graph pass (rendering workspace RW2): one button per stage,
/// such as Generate, Miss and Closest on a ray pass, shown beside the node on the canvas. A button asks
/// the owner to open that stage's source at its entry function; it never edits the draft. A failed
/// request is reported in the bar itself, where the author acted. GUI thread only; the canvas owns it.
class RenderGraphStageBar final : public QFrame
{
    Q_OBJECT
public:
    explicit RenderGraphStageBar(QWidget* parentOrNull = nullptr);

    /// Show `stages` of `node`, replacing the previous buttons and clearing any message. An empty list
    /// hides the bar's buttons.
    void SetStages(const QString& node, const QList<RenderGraphNodeStage>& stages);
    /// The node whose stages are shown; empty when none.
    [[nodiscard]] LUDUS_INLINE const QString& GetNode() const noexcept
    {
        return mNode;
    }
    /// The shown stages, in button order.
    [[nodiscard]] LUDUS_INLINE const QList<RenderGraphNodeStage>& GetStages() const noexcept
    {
        return mStages;
    }
    /// Show why a request from this bar failed and how to recover, until the stages change.
    void ShowMessage(const QString& message);
    /// The shown failure message; empty when none.
    [[nodiscard]] QString GetMessage() const;

Q_SIGNALS:
    /// The author chose stage `slot` of the shown node.
    void StageRequested(const QString& node, const QString& slot);

private:
    QString mNode;
    QList<RenderGraphNodeStage> mStages;
    QHBoxLayout* mButtons;
    QLabel* mMessage;
};

/// The accessible name and tooltip of a stage action: what it opens, or why it cannot.
[[nodiscard]] QString DescribeRenderGraphStageAction(const RenderGraphNodeStage& stage);
} // namespace ludus::editor
