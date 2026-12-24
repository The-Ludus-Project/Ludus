#pragma once

#include "internal/render_graph_document.h"

#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Check that `folder` can hold new package shader files below packageRoot: empty for the package root, or a
/// package-relative path whose names use letters, digits, '_', '.' and '-' with '/' between folders, no hidden or
/// `out` folder, and no component that is a file or a symbolic link on disk. Missing folders are fine; Save creates
/// them. On failure outError names the problem and its repair. Reads only the file system; no writes.
[[nodiscard]] RenderGraphDocumentStatus
CheckRenderGraphShaderFolder(const QString& packageRoot, const QString& folder, QString& outError);

/// Check that `path` can name a new or moved package shader file: a source or header suffix, a valid folder (see
/// CheckRenderGraphShaderFolder), a file name of letters, digits, '_', '.' and '-', not the builder's reserved
/// `wrapper.slang`, no file of `files` or `savedFiles` with the same path ignoring case other than `movedFile`, and
/// nothing on disk at the path. Returns InvalidEdit for a malformed path and Conflict for an occupied one; outError
/// names the repair. Reads only the file system; no writes.
[[nodiscard]] RenderGraphDocumentStatus CheckRenderGraphShaderPath(const QMap<QString, QByteArray>& files,
                                                                   const QStringList& savedFiles,
                                                                   const QString& packageRoot,
                                                                   const QString& path,
                                                                   const QString& movedFile,
                                                                   QString& outError);

/// Rename or move package shader file `source` to `destination` in a caller-owned candidate: its bytes, every
/// manifest program, query slot interface and provider source and Buffer `shader_struct.source` that names it,
/// every literal include or LUSL
/// `extern slang` import that resolves to it, and the moved file's own package includes. Rewritten includes are
/// relative to their file's folder, as render_graph_build.py resolves them, and never climb with `..`.
/// Afterwards every include still resolves to the same file (or now to `destination`). The caller validates the
/// destination with CheckRenderGraphShaderPath first. The suffix must not change. On failure outError names the
/// file to change and the repair, and inoutSnapshot is unchanged. No disk access.
[[nodiscard]] RenderGraphDocumentStatus MoveRenderGraphShaderSource(RenderGraphSnapshot& inoutSnapshot,
                                                                    const QString& source,
                                                                    const QString& destination,
                                                                    QString& outError);
} // namespace ludus::editor
