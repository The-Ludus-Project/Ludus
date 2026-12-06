#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Resolve `path`, as a package file `owner` names it, against the owner's directory, as
/// render_graph_build.py resolves manifest sources and Subgraph assets. The result is a cleaned
/// package-relative path; it is not checked for existence.
[[nodiscard]] QString ResolveRenderGraphSourcePath(const QString& owner, const QString& path);

/// Resolve the include directives of package shader `file` into outIncludes: literal quoted
/// includes (and LUSL `extern slang` imports), relative to file as render_graph_build.py resolves
/// them, limited to paths present in `files` (package-relative path to bytes). Returns false when
/// a directive is computed or names a file outside `files` that the SDK does not provide; such an
/// include can itself include any source. outIncludes holds the resolvable includes either way.
[[nodiscard]] bool
GetRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files, const QString& file, QStringList& outIncludes);
} // namespace ludus::editor
