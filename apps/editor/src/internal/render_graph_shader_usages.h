#pragma once

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>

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
} // namespace ludus::editor
