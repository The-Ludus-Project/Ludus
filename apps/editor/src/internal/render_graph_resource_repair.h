#pragma once

#include "internal/render_graph_shader_edits.h"

#include <QJsonObject>
#include <QString>

class QWidget;

namespace ludus::editor
{
class RenderGraphDocument;

/// Review a source upgrade before accepting the initiating pipeline edit. Empty
/// File means no repair is necessary. A rejection leaves the document untouched.
[[nodiscard]] bool ReviewPipelineResourceEdit(QWidget& inoutParent,
                                              const RenderGraphDocument& document,
                                              const QString& graph,
                                              const QString& configuration,
                                              const QJsonObject& before,
                                              const QJsonObject& after,
                                              ShaderResourceEdit& outRepair,
                                              QString& outError);

/// The source diff and all known uses, including options and inactive graph definitions.
[[nodiscard]] QString
DescribeResourceRepair(const RenderGraphDocument& document, const QString& file, const QByteArray& updated);
} // namespace ludus::editor
