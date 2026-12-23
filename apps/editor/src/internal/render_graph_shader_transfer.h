#pragma once

#include "internal/render_graph_document.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Capture what copied nodes need from their package's root shader manifest, for a paste into
/// another package: the program records that pipeline nodes name (their shader slots, program
/// options and overrides), the sources of those programs and of `shader_struct` records with their
/// literal include closure, the manifest schemas the programs' input/output name, and the Graph
/// settings that captured sources or programs name. Programs the manifest lacks are skipped, so the
/// paste keeps the same unresolved reference. Returns an empty object when the nodes name nothing.
/// Source paths are package-relative; bytes are base64. GUI thread; no disk access.
[[nodiscard]] QJsonObject
CaptureRenderGraphShaderTransfer(const RenderGraphSnapshot& snapshot, const QString& manifest, const QJsonArray& nodes);

/// Import a CaptureRenderGraphShaderTransfer capture into inoutSnapshot's manifest and sources, and
/// point inoutNodes at the imported names. Identical existing programs, sources, schemas and
/// settings are shared. Different existing ones are never changed: the imported copy takes the
/// first free numbered name ("Program2", "file_2.slang", "Schema2", "SETTING_2"), and imported
/// records, include directives, identifiers in imported sources and the nodes' program references
/// and `shader_struct` sources are rewritten to it. A required budgets.programs increase or removal
/// of unused settings reports Capacity through the optional request until approved, as for
/// templates. inoutSnapshot, inoutNodes and outImport change only on Ok; outError explains every
/// failure and its repair. GUI thread; no disk access.
[[nodiscard]] RenderGraphDocumentStatus
ImportRenderGraphShaderTransfer(RenderGraphSnapshot& inoutSnapshot,
                                const QString& manifest,
                                const QJsonObject& transfer,
                                QJsonArray& inoutNodes,
                                RenderGraphShaderImport& outImport,
                                QString& outError,
                                RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull);
} // namespace ludus::editor
