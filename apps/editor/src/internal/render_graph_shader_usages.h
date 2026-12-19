#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class RenderGraphDocument;

/// How a graph reaches a program that compiles the queried shader source (code editor M7,
/// "Used By").
enum class RenderGraphShaderUseKind : foundation::uint8
{
    /// A pipeline node's shader slot names the program.
    PipelineShader,
    /// A pipeline node's program option offers the program as one of its values: a variant.
    PipelineOption,
    /// A Raster node's material and mode select a manifest technique whose stage is the program.
    RasterTechnique,
    /// A manifest registers the program, but no graph node in any configuration uses it.
    Registration,
};

/// One use of a shader source: a graph node (or, for Registration, only a manifest record) and
/// the program through which it compiles the source. Values are copied from the draft package;
/// they hold no references into the document.
struct RenderGraphShaderUse final
{
    RenderGraphShaderUseKind Kind = RenderGraphShaderUseKind::Registration;
    QString Graph;         ///< Package-relative graph file; empty for Registration.
    QString Configuration; ///< Configuration ID in Graph; empty for Registration.
    QString Node;          ///< Node ID in Configuration; empty for Registration.
    /// The pipeline shader slot ID, or the technique stage of a Raster use; empty for Registration.
    QString Slot;
    /// The option and value (`option = Program`) of a PipelineOption use, or the technique ID of a
    /// RasterTechnique use; empty otherwise.
    QString Variant;
    /// False when an option on the node currently selects a different program for this slot.
    bool IsSelected = true;
    QString Manifest; ///< Package-relative manifest that registers Program.
    QString Program;  ///< Package-wide program ID.
    QString Stage;    ///< The slot's stage, or the program's registered stage.
    QString Function; ///< The program's entry function.
    /// The program's registered source. It differs from the queried source when the program
    /// reaches that source through literal includes.
    QString Source;

    [[nodiscard]] bool operator==(const RenderGraphShaderUse& other) const = default;
};

/// The uses of one shader source in one render-graph package draft, in a deterministic order:
/// graph files in package order, then configurations and nodes in authored order, then the
/// programs only a manifest registers.
struct RenderGraphShaderUsages final
{
    QString PackageRoot; ///< The document's package root when the query ran.
    QString Source;      ///< The queried package-relative source.
    /// The draft revision the uses describe. Activation compares the uses again rather than the
    /// revision, so an unrelated edit does not stale a result.
    foundation::uint64 Revision = 0;
    QList<RenderGraphShaderUse> Uses;
    /// Why the result may be incomplete (unreadable graphs, includes that cannot be followed), or
    /// empty.
    QString Message;
};

/// List every program in `document`'s draft whose registered source is `source` or includes it
/// through literal includes, and every graph node in every configuration that uses one of those
/// programs: pipeline shader slots, program options (variants) and Raster techniques. Programs no
/// node uses are listed as Registration uses. Reads only the draft; never touches disk or runs
/// tools. GUI thread, like the document.
[[nodiscard]] RenderGraphShaderUsages FindRenderGraphShaderUsages(const RenderGraphDocument& document,
                                                                  const QString& source);

/// Whether `use`, taken from `usages`, still describes the same graph node and program in
/// `document`'s current draft. False after the package changed, or after the node, its slot or
/// option, or the program it names was renamed or removed, so an old result never opens a
/// different program.
[[nodiscard]] bool IsRenderGraphShaderUseCurrent(const RenderGraphDocument& document,
                                                 const RenderGraphShaderUsages& usages,
                                                 const RenderGraphShaderUse& use);

/// A one-line description of `use` for lists and the accessibility name, such as
/// `Default / tint · ShadeA (fragment, MainA)`.
[[nodiscard]] QString DescribeRenderGraphShaderUse(const RenderGraphShaderUse& use);

/// One program the presented preview runs (code editor M7, "Find the shader program from its preview
/// context"): a shader slot or Raster stage of a node in the previewed configuration, or of a
/// Subgraph instance it imports, with the program that slot compiles today. Values are copied from
/// the draft package.
struct RenderGraphPreviewProgram final
{
    /// The graph instance: node IDs from the previewed configuration through each Subgraph node to
    /// Use.Node, joined by " / " (`lighting / shade`).
    QString Instance;
    /// The Subgraph nodes that import Use.Configuration, outermost first, each as
    /// `file#configuration/node`. Empty for a node of the previewed configuration itself. Two
    /// instances of one library node differ here even though their Use is the same.
    QStringList Callers;
    /// Why the slot has no package source to open (an unregistered program, the engine's own Raster
    /// technique or a source missing from the package); empty for a listed program.
    QString Problem;
    /// The owning node and program. Use.Graph and Use.Configuration name the file and configuration
    /// that author the node, a Subgraph library for a nested node. Kind is PipelineShader for an
    /// authored program, PipelineOption when an option selects another (Variant names it), or
    /// RasterTechnique; IsSelected is always true.
    RenderGraphShaderUse Use;

    [[nodiscard]] bool operator==(const RenderGraphPreviewProgram& other) const = default;
};

/// The package programs one previewed configuration runs, in authored node order with Subgraph
/// instances expanded in place.
struct RenderGraphPreviewPrograms final
{
    QString PackageRoot;   ///< The document's package root when the query ran.
    QString RootFile;      ///< The previewed root graph, package-relative.
    QString Configuration; ///< The previewed configuration ID in RootFile.
    /// The draft revision the programs describe. Activation compares the programs again rather than
    /// the revision, so an unrelated edit does not stale a result.
    foundation::uint64 Revision = 0;
    QList<RenderGraphPreviewProgram> Programs;
    /// Slots and Raster stages whose program no package manifest registers, such as the engine's
    /// default Raster techniques: they run, but have no package source to open.
    foundation::int32 EngineProgramCount = 0;
    /// The slots and Raster nodes EngineProgramCount counts, in the same walk order, with Problem
    /// naming why each has no package source. Use.Program is empty for an engine technique.
    QList<RenderGraphPreviewProgram> UnavailablePrograms;
    /// Why the list may be incomplete (unreadable graphs or manifests, a missing configuration, a
    /// Subgraph cycle), or empty.
    QString Message;
};

/// List the program every shader slot and Raster stage of `configuration` in `rootFile` compiles in
/// `document`'s draft, following Subgraph nodes into the configurations they import (bounded, and
/// cycle-safe). A slot's program is its option override, else the option's default, else the
/// authored program, as the build applies them. Reads only the draft; never touches disk or runs
/// tools. GUI thread, like the document.
/// @note Nodes the compiler later prunes as unconnected are listed too; the list describes the
/// configuration, not the compiled plan.
[[nodiscard]] RenderGraphPreviewPrograms FindRenderGraphPreviewPrograms(const RenderGraphDocument& document,
                                                                        const QString& rootFile,
                                                                        const QString& configuration);

/// Whether `program`, taken from `programs`, still describes the same node, slot and program in
/// `document`'s current draft of the same package, so a stale row never opens a different program.
[[nodiscard]] bool IsRenderGraphPreviewProgramCurrent(const RenderGraphDocument& document,
                                                      const RenderGraphPreviewPrograms& programs,
                                                      const RenderGraphPreviewProgram& program);

/// A one-line description of `program` for lists and the accessibility name, such as
/// `variant · slot color · variant Look = ShadeB · ShadeB (fragment, MainB) · shared.slang`.
[[nodiscard]] QString DescribeRenderGraphPreviewProgram(const RenderGraphPreviewProgram& program);

/// The short name authors see for a shader stage: `Generate` for `ray_generation`, `Closest` for
/// `closest_hit`, `Fragment` for `fragment`. Unknown stages keep their identifier.
[[nodiscard]] QString GetRenderGraphStageLabel(const QString& stage);

/// One shader stage of a graph node as the canvas offers it (rendering workspace RW2): the program a
/// pipeline slot or Raster technique stage compiles today, with the option override applied.
/// Values are copied from the draft package.
struct RenderGraphNodeStage final
{
    QString Slot;     ///< The pipeline shader slot ID, or the Raster technique stage.
    QString Stage;    ///< The slot's stage, such as `ray_generation`.
    QString Label;    ///< GetRenderGraphStageLabel of Stage, made unique on the node (`Fragment 2`).
    QString Variant;  ///< `option = program` when an option selects the program; else empty.
    QString Program;  ///< Package-wide program ID; empty when the slot names none.
    QString Manifest; ///< Package-relative manifest that registers Program; empty when none does.
    QString Function; ///< The program's entry function.
    QString Source;   ///< The program's package-relative source.
    /// Why the stage cannot open a package source, with the repair; empty when it can.
    QString Problem;

    [[nodiscard]] bool operator==(const RenderGraphNodeStage& other) const = default;
};

/// The stages of node `node` in configuration `configuration` of graph `file`, in authored slot
/// order (vertex before fragment for Raster). Empty for nodes without shaders, an unknown node or
/// an unreadable graph. Reads only the draft; GUI thread, like the document.
[[nodiscard]] QList<RenderGraphNodeStage> ListRenderGraphNodeStages(const RenderGraphDocument& document,
                                                                    const QString& file,
                                                                    const QString& configuration,
                                                                    const QString& node);

/// One shader program a package manifest registers, as the build and Used By read it.
struct RenderGraphProgramEntry final
{
    QString Id;
    QString Manifest; ///< The package-relative .lushader.json that registers the program.
    QString Stage;    ///< "vertex", "fragment", "compute" or a ray stage.
    QString Function; ///< The entry function.
    QString Source;   ///< The package-relative source, resolved against the manifest.
};

/// The programs every `.lushader.json` draft of `document` registers, in manifest and then
/// declaration order. The first registration of an ID wins, as in the build; a program whose
/// source is not a shader source is skipped. outMessage names manifests that are not valid JSON.
[[nodiscard]] QList<RenderGraphProgramEntry> ListRenderGraphPrograms(const RenderGraphDocument& document,
                                                                     QString& outMessage);

/// The one-based line that declares entry function `function` in shader text `source`: the first
/// line where the name follows a return type and opens a parameter list, preferring a definition
/// to a prototype ending in `;`. Line comments are ignored; a return type on the previous line is
/// not recognized.
/// @return 0 when no such line exists.
[[nodiscard]] foundation::int32 FindRenderGraphEntryFunctionLine(const QByteArray& source, const QString& function);
} // namespace ludus::editor
