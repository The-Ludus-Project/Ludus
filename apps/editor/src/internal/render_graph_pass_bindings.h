#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_explorer.h"

#include <QJsonArray>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
QT_END_NAMESPACE

namespace ludus::editor
{
class RenderGraphDocument;

/// Draft port picker for the stage shown beside Code. Each row names a directed
/// endpoint of the captured instance, even for a pair whose two names match.
class RenderGraphPassBindings final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphPassBindings(QWidget* parent);
    void Refresh(const RenderGraphDocument& document,
                 const RenderGraphShaderTarget& target,
                 const QJsonArray& resources,
                 bool hasCurrentContext);
    [[nodiscard]] bool Select(const QString& endpoint, bool isOutput);
    void ShowProblem(const QString& reason);
    [[nodiscard]] LUDUS_INLINE const RenderGraphShaderTarget& GetTarget() const noexcept
    {
        return mTarget;
    }

Q_SIGNALS:
    void PortRequested(RenderGraphShaderTarget target, foundation::uint64 revision, QString endpoint, bool isOutput);

private:
    QComboBox* mPorts;
    QLabel* mDescription;
    RenderGraphShaderTarget mTarget;
    foundation::uint64 mRevision = 0;
};
} // namespace ludus::editor
