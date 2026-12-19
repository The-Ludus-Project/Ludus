#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_usages.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class RenderGraphDocument;

/// One shader stage of one graph instance, as Shader Explorer lists it, the canvas opens it and a
/// pin holds it (rendering workspace RW2). It names the logical target, not a tab or a row: the
/// root caller chain, the authoring node and slot, and the program with its source and entry.
/// Values are copied from the draft; they hold no references into the document.
struct RenderGraphShaderTarget final
{
    QString PackageRoot; ///< The document's package root when the target was made.
    /// The Subgraph nodes that import Configuration, outermost first, each `file#configuration/node`.
    /// Empty for a node of a root configuration. Two instances of one library node differ here.
    QStringList Callers;
    QString Graph;         ///< Package-relative graph file that authors Node.
    QString Configuration; ///< Configuration ID in Graph.
    QString Node;          ///< Node ID in Configuration.
    QString Slot;          ///< Pipeline shader slot, or Raster technique stage.
    QString Stage;         ///< The slot's stage, such as `ray_generation`.
    QString Label;         ///< Short stage name, such as `Generate`.
    QString Program;       ///< Package-wide program ID the slot compiles today.
    QString Manifest;      ///< Package-relative manifest that registers Program.
    QString Function;      ///< The program's entry function.
    QString Source;        ///< The program's package-relative source.

    [[nodiscard]] bool operator==(const RenderGraphShaderTarget& other) const = default;
};

/// Whether a target still names what it named when it was made.
enum class RenderGraphShaderTargetState : foundation::uint8
{
    Current,   ///< The caller chain, node and slot exist and the slot still compiles Program from Source.
    Rebound,   ///< They exist, but a caller now imports another library, or the slot another program or source.
    Removed,   ///< A caller, the node, its slot, the program's registration or its source no longer exists.
    Unrelated, ///< The target belongs to another package, or names nothing.
};

/// The target for stage `stage` of `node` in `configuration` of `graph`, reached through `callers`.
[[nodiscard]] RenderGraphShaderTarget MakeRenderGraphShaderTarget(const RenderGraphDocument& document,
                                                                  const QStringList& callers,
                                                                  const QString& graph,
                                                                  const QString& configuration,
                                                                  const QString& node,
                                                                  const RenderGraphNodeStage& stage);

/// Check `target` against `document`'s current draft. outReason says what changed and how to recover
/// (empty for Current). Never matches by display name or row: a renamed node is Removed, and another
/// instance of the same library node is a different target. Reads only the draft; GUI thread.
[[nodiscard]] RenderGraphShaderTargetState ResolveRenderGraphShaderTarget(const RenderGraphDocument& document,
                                                                          const RenderGraphShaderTarget& target,
                                                                          QString& outReason);

/// The instance path of `target` for lists and pins: caller node IDs and the node, joined by " / "
/// (`transport / trace`).
[[nodiscard]] QString DescribeRenderGraphShaderTargetInstance(const RenderGraphShaderTarget& target);

/// A one-line description such as `transport / trace · Generate · generate.lusl › GenerateRay`.
[[nodiscard]] QString DescribeRenderGraphShaderTarget(const RenderGraphShaderTarget& target);

/// The full, copyable identity of target's program: `Program` with the manifest that scopes it
/// (`Generate in main.lushader.json`). Program IDs are package-wide; node IDs do not scope them.
[[nodiscard]] QString DescribeRenderGraphProgramIdentity(const RenderGraphShaderTarget& target);

/// Facts Shader Explorer shows beside a row. A row can carry several.
enum class RenderGraphShaderMark : foundation::uint8
{
    None = 0,
    /// Its configuration is not the one the World builds, or its node is disabled or reaches no output.
    Inactive = 1U << 0U,
    /// The SDK supplies or the build generates the file; it opens read-only, outside the package.
    Generated = 1U << 1U,
    /// Several programs compile the source, or several package sources include it.
    Shared = 1U << 2U,
    /// The slot or include has no package source to open.
    Unavailable = 1U << 3U,
};

/// One shader stage row: a slot of a pass in one configuration of the root graph.
struct RenderGraphShaderExplorerStage final
{
    QString RootConfiguration; ///< The root graph configuration whose walk reached the stage.
    QString Kind;              ///< The authoring node's kind, such as `RayTracingPipeline`.
    RenderGraphShaderTarget Target;
    foundation::uint8 Marks = 0; ///< RenderGraphShaderMark bits.
    QString Note;                ///< Why each mark applies, or the problem of an unavailable stage.
};

/// One source row: a file that a stage compiles, or that such a file includes.
struct RenderGraphShaderExplorerSource final
{
    QString File;         ///< Package-relative file, or the include name of a Generated/Unavailable header.
    QStringList Programs; ///< Programs whose registered source is File, in manifest order.
    QStringList IncludedBy;
    QList<RenderGraphShaderInclude> Includes;
    foundation::uint8 Marks = 0; ///< RenderGraphShaderMark bits.
    QString Note;
};

/// What Shader Explorer lists for one package draft (rendering workspace RW2).
struct RenderGraphShaderExplorer final
{
    QString PackageRoot;
    QString RootFile;
    QString ActiveConfiguration; ///< The root configuration the World builds.
    foundation::uint64 Revision = 0;
    /// Stages by root configuration in authored order, then node order with Subgraph instances expanded.
    QList<RenderGraphShaderExplorerStage> Stages;
    /// Program sources in manifest order, then package includes, then generated and missing headers.
    QList<RenderGraphShaderExplorerSource> Sources;
    /// Why the inventory may be incomplete; empty otherwise.
    QString Message;
};

/// Build Shader Explorer's inventory of `document`'s draft: every root configuration of `rootFile`
/// with its passes, stages, entries and sources, and each source's includes, with marks for
/// inactive, generated, shared and unavailable rows. Reads only the draft; runs no tools; GUI thread.
[[nodiscard]] RenderGraphShaderExplorer BuildRenderGraphShaderExplorer(const RenderGraphDocument& document,
                                                                       const QString& rootFile,
                                                                       const QString& activeConfiguration);

/// The marks as words, in a fixed order (`inactive, shared`); empty for none.
[[nodiscard]] QString DescribeRenderGraphShaderMarks(foundation::uint8 marks);
} // namespace ludus::editor
