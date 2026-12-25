#pragma once

// Text summaries of scene import previews and stored import reports, shared by
// the Level and World workspaces. Pure functions over the JSON that
// Ludus::SceneCook returns, so they are tested without a project or a GPU.

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace ludus::editor
{
/// A picked scene source split into what Ludus::SceneCook expects.
struct ImportSource final
{
    /// Absolute source directory.
    QString Directory;
    /// Scene entry file name inside Directory; empty selects the reference profile.
    QString Entry;
};

/// Split a picked path: a directory keeps pbrt-reference-v1 (empty entry); a scene
/// file (.pbrt, .gltf, .glb, .obj, .luscene.json, .vox or .luvox.json) selects its directory and file name, routed by
/// AssetOptions::SourceEntry to the importer its content selects.
[[nodiscard]] ImportSource SplitImportSource(const QString& path);

/// One line naming the import options an import_options value holds: its lighting environment,
/// source lighting, or (for null, from an import that predates recorded options) that none were stored.
[[nodiscard]] QString DescribeImportOptions(const QJsonValue& options);

/// Multi-line preview of a PreviewImport response: profile, source and cooked
/// counts, budget use, fallbacks and the import options it would record.
[[nodiscard]] QString DescribeImportPreview(const QJsonObject& response);

/// Multi-line summary of one stored or previewed import report (either profile).
[[nodiscard]] QString DescribeImportReport(const QJsonObject& report);

/// Summaries of a response's import_reports and import_sources members, one block per
/// import with its source and stored import options; empty when the level has neither.
[[nodiscard]] QString DescribeImportReports(const QJsonObject& response);
} // namespace ludus::editor
