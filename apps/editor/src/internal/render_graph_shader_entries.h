#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_usages.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
enum class ShaderEntryAction : foundation::uint8
{
    Assign,
    Add,
    Unassign,
    Delete,
};

struct ShaderEntryEdit final
{
    RenderGraphNodeStage Stage;
    ShaderEntryAction Action = ShaderEntryAction::Assign;
    QString Function;
};

/// Unique top-level definitions matching the manifest callback, in source order.
/// The compiler still validates the body, includes and resource bindings.
struct ShaderEntryChoices final
{
    QStringList Functions;
    QString Problem;
};

[[nodiscard]] ShaderEntryChoices ListShaderEntries(const QByteArray& source, const QJsonObject& program);

[[nodiscard]] ShaderEntryChoices ListShaderEntries(const RenderGraphDocument& document,
                                                   const RenderGraphNodeStage& stage);

/// Stage the assignment in the unpublished node and package. Check remaining references
/// after the document has replaced the node, before publishing a deletion.
[[nodiscard]] RenderGraphDocumentStatus PrepareEntryAssignment(RenderGraphSnapshot& inoutSnapshot,
                                                               QJsonObject& inoutNode,
                                                               const ShaderEntryEdit& edit,
                                                               QString& outError);
[[nodiscard]] RenderGraphDocumentStatus
RemoveEntryRegistration(RenderGraphSnapshot& inoutSnapshot, const ShaderEntryEdit& edit, QString& outError);

/// Locate a unique definition, including multiline declarations. Zero means unknown.
[[nodiscard]] foundation::int32 FindShaderDefinitionLine(const QByteArray& source, const QString& function);

/// Prepare a source change against current draft bytes. Refuse ambiguous definitions.
/// The caller checks package references and publishes graph, manifest and source together.
[[nodiscard]] bool PrepareShaderEntrySource(QByteArray& inoutSource,
                                            const QJsonObject& program,
                                            const ShaderEntryEdit& edit,
                                            QString& outError);
} // namespace ludus::editor
