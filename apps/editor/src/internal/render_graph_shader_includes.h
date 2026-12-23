#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// True when `name` is an SDK-provided or render-graph-generated LUSL header that lives outside the
/// package source tree (such as `scene_shader.luslh` or `graph_schemas.luslh`).
[[nodiscard]] bool IsProvidedRenderGraphLuslHeader(const QString& name);

/// Resolve `path`, as a package file `owner` names it, against the owner's directory, as
/// render_graph_build.py resolves manifest sources and Subgraph assets. The result is a cleaned
/// package-relative path; it is not checked for existence.
[[nodiscard]] QString ResolveRenderGraphSourcePath(const QString& owner, const QString& path);

/// Where one include directive of a package shader resolves.
enum class RenderGraphShaderIncludeKind : foundation::uint8
{
    Package,     ///< A file of the package draft, editable like any package source.
    Provided,    ///< A LUSL header the SDK supplies or the build generates; read-only, outside the package.
    Unavailable, ///< A computed directive, or a name neither the package nor the SDK provides.
};

/// One include directive (or LUSL `extern slang` import) of a package shader, in source order.
struct RenderGraphShaderInclude final
{
    QString Name; ///< The name as written; empty for a computed directive.
    QString File; ///< The package-relative file for a Package include; empty otherwise.
    RenderGraphShaderIncludeKind Kind = RenderGraphShaderIncludeKind::Unavailable;

    [[nodiscard]] bool operator==(const RenderGraphShaderInclude& other) const = default;
};

/// Every include directive of package shader `file` in `files`, classified as
/// GetRenderGraphShaderIncludes resolves it: includes first, then LUSL `extern slang` imports.
[[nodiscard]] QList<RenderGraphShaderInclude> ListRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files,
                                                                            const QString& file);

/// Rewrite the quoted names of package shader `file`'s directives, given in ListRenderGraphShaderIncludes order.
/// An empty or unchanged entry, a computed directive and directives past the end of `names` keep their text;
/// every other byte, the newline style and a leading byte order mark are preserved. Returns `source` when nothing
/// changes. The caller checks that each new name still resolves where it should.
[[nodiscard]] QByteArray
ReplaceRenderGraphShaderIncludeNames(const QByteArray& source, const QString& file, const QStringList& names);

/// Resolve the include directives of package shader `file` into outIncludes: literal quoted
/// includes (and LUSL `extern slang` imports), relative to file as render_graph_build.py resolves
/// them, limited to paths present in `files` (package-relative path to bytes). Returns false when
/// a directive is computed or names a file outside `files` that the SDK does not provide; such an
/// include can itself include any source. outIncludes holds the resolvable includes either way.
[[nodiscard]] bool
GetRenderGraphShaderIncludes(const QMap<QString, QByteArray>& files, const QString& file, QStringList& outIncludes);

/// The package files the compiler reads for shader `file`, itself included, and the names of the headers from outside
/// the package that they include (IsProvidedRenderGraphLuslHeader). Both are replaced.
void FindRenderGraphShaderClosure(const QMap<QString, QByteArray>& files,
                                  const QString& file,
                                  QSet<QString>& outFiles,
                                  QSet<QString>& outProvided);
} // namespace ludus::editor
