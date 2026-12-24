#pragma once

#include "internal/render_graph_document.h"
#include "internal/render_graph_script_files.h"

#include <QSet>
#include <QString>

namespace ludus::editor
{
/// Read the project's optional sidecar (bounded, never through a link). Failure leaves outFiles unchanged.
[[nodiscard]] RenderGraphDocumentStatus ReadRenderGraphScriptFiles(const QString& projectRoot,
                                                                   RenderGraphScriptFiles& outFiles);
/// Check that publishing draft over saved replaces no external change: the sidecar on disk must equal saved, and a
/// referenced new callback must be absent, identical or in created. Writes nothing.
[[nodiscard]] RenderGraphDocumentStatus CheckRenderGraphScriptFiles(const QString& projectRoot,
                                                                    const RenderGraphScriptFiles& saved,
                                                                    const RenderGraphScriptFiles& draft,
                                                                    const QSet<QString>& created,
                                                                    QString& outError);
/// Create the referenced new callbacks exclusively, then replace or remove the sidecar. Call after
/// CheckRenderGraphScriptFiles. inoutCreated gains every callback written here; none is ever removed or replaced.
[[nodiscard]] RenderGraphDocumentStatus WriteRenderGraphScriptFiles(const QString& projectRoot,
                                                                    const RenderGraphScriptFiles& saved,
                                                                    const RenderGraphScriptFiles& draft,
                                                                    QSet<QString>& inoutCreated,
                                                                    QString& outError);
} // namespace ludus::editor
