#pragma once

#include "internal/texture_comparison.h"
#include "internal/world_coverage.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

// Names, formats and uses of the textures in one cooked render-graph generation, for the
// texture viewer. The runtime package is numeric; the cooker writes `<package>.resources.json`
// beside it (scripts/python/ludus_tools/render_graph_execution.py encode_resource_names), which
// is admitted only when its generation identity matches the package. Without it every texture is
// still listed, as "Resource N". Canvas nodes resolve to textures through the same names.
namespace ludus::editor
{
/// One attachment an operation writes or reads, by resource name.
struct RenderGraphAttachmentUse final
{
    QString Aspect;   ///< Sidecar key: "color", "depth" or "texture" (an Export or Present root).
    QString Resource; ///< Expanded resource name, `<graph id>/<target id>` with subgraph instances.
    QString Load;     ///< Raster load operation; empty for roots.
    QString Store;    ///< Raster store operation; empty for roots.
};

/// One expanded graph operation: a Raster pass or an Export/Present root.
struct RenderGraphOperation final
{
    QString Id;   ///< Expanded node ID, for example "Main/raster/draw".
    QString Kind; ///< "Raster", "Export" or "Present".
    QVector<RenderGraphAttachmentUse> Attachments;
};

/// One inspectable logical texture of a generation.
struct RenderGraphTarget final
{
    QString Name;                    ///< Expanded resource name, or "Resource N" without names.
    foundation::uint32 Resource = 0; ///< Logical resource index in the plan.
    foundation::uint32 Backing = 0;  ///< Index of the resource owning the allocation.
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    content::render_graph_format::ColorEncoding Encoding = content::render_graph_format::ColorEncoding::Rgba8Unorm;
    bool IsDepth = false;
    bool IsBuffer = false; ///< Persistent storage has metadata but is not a texture-viewer image.
    bool IsExported = false;
    bool IsSurface = false; ///< Backed by the presentation surface; never inspectable.
    TextureTransfer Transfer = TextureTransfer::Unknown;
    QString UnavailableReason{};
    QStringList Uses; ///< Human-readable uses, in execution order.
};

/// Every texture of one generation, with operation and camera names when known.
struct RenderGraphTargetCatalogue final
{
    QVector<RenderGraphTarget> Targets;
    QVector<RenderGraphOperation> Operations;
    /// Expanded camera ID to the resource name it renders to.
    QVector<QPair<QString, QString>> Cameras;
    /// Expanded ID of the Scene node that supplies the graph's passes, such as `Main/scene`; empty without names.
    QString SceneNode;
    /// Service word (scene_domains.h) of each pass that reads the Scene, as the build derived it.
    QVector<foundation::uint32> SceneServices;
    /// True when a matching names sidecar supplied resource names.
    bool HasNames = false;
    /// True only when the sidecar also binds the exact runtime bytes, distinguishing configurations.
    bool HasExactRuntimeNames = false;
    /// Immutable profiling metadata admitted with the submitted package. Never reread the live sidecar during export.
    QJsonObject TimingPlan;
    /// Why the names sidecar was not used; empty when HasNames or when none was found.
    QString NamesProblem;
    /// Logical float32 values each drawn item of this generation supplies; zero when its techniques read none.
    foundation::uint32 UniformValueCount = 0;
    /// The sidecar's uniform fields; they tile [0, UniformValueCount) exactly when HasUniformNames.
    QVector<RenderGraphUniformField> UniformFields;
    /// True when UniformValueCount is zero or the admitted sidecar names every per-draw value.
    bool HasUniformNames = false;

    /// Index into Targets of a resource name; -1 when absent.
    [[nodiscard]] qsizetype Find(const QString& name) const noexcept;
};

/// Fill one item's per-draw uniform values by field name from its World coverage.
/// A value named "Field" matches a field ID that is unique across the generation's schemas; "Schema.Field" matches
/// exactly. Values the generation does not read are ignored, so one World can serve several graphs.
/// @param outValues Exactly catalogue.UniformValueCount values on success (empty when the count is zero);
/// unchanged on failure.
/// @param outMissing On failure, "Schema.Field" of each field the coverage gives no value for, or gives a value with
/// the wrong number of components; empty when the generation's sidecar names no uniforms (see HasUniformNames).
[[nodiscard]] bool PackRenderGraphUniforms(const RenderGraphTargetCatalogue& catalogue,
                                           const WorldCoverage& coverage,
                                           QVector<foundation::float32>& outValues,
                                           QStringList& outMissing);

/// One-based cooked scope identities joined by the RHI in this submission, never inferred from a sample count.
[[nodiscard]] QJsonArray GetMergedGpuScopes(const graphics::renderer::RenderGraphExecutionReport& report);

/// Path of the names sidecar the cooker writes beside a runtime package.
[[nodiscard]] QString GetTargetNamesPath(const QString& runtimePackagePath);

/// Query providers that the cook resolved for a runtime package: the sidecar's `query_collections` object, with each
/// operation's providers and the kernels compiled for its callers.
/// @param runtimeIdentity Hex SHA-256 of the package bytes in use. A sidecar of other bytes is not admitted.
/// @return Empty when the package binds no query collection or has no matching sidecar.
[[nodiscard]] QJsonObject ReadQueryProviders(const QString& runtimePackagePath, const QString& runtimeIdentity);

/// One line for a ReadQueryProviders object, for example
/// "blocker Visibility (TriangleBvh, Analytic) · surface Closest (TriangleBvh, Analytic)"; empty for an empty object.
[[nodiscard]] QString DescribeQueryProviders(const QJsonObject& providers);

/// Build the catalogue of a decoded plan. A names document is admitted only when it is version 1,
/// names exactly the plan's resources with matching extents and kinds, and carries the same
/// generation identity; otherwise NamesProblem says why and the numeric names are used.
/// @param generationIdentity RenderGraphPackage::GetGenerationIdentity of the same package.
/// @param namesDocument Sidecar bytes, or empty when no sidecar exists.
/// @param runtimeIdentity Optional hex SHA-256 of decoded runtime bytes. A conflicting binding
/// rejects names; a missing legacy binding keeps HasNames but never HasExactRuntimeNames.
[[nodiscard]] RenderGraphTargetCatalogue
MakeTargetCatalogue(const graphics::renderer::RenderGraphPlan& plan,
                    foundation::BorrowedView<const foundation::uint8> generationIdentity,
                    const QByteArray& namesDocument,
                    const QByteArray& runtimeIdentity = {});

/// Resource names a canvas node shows, in a stable order: a Target its own texture; a Raster
/// node the attachments its pass writes (colour, then depth); a Subgraph node the final
/// attachments of every pass inside it; an Export or Present node the texture it publishes;
/// a Camera node its destination target. Graph IDs are the canvas document's graph ID; nodes
/// of a document opened on its own (a subgraph file) also match every instance of it.
/// @return Empty without names or for nodes that touch no texture (Scene, inputs).
[[nodiscard]] QStringList
ResolveCanvasTargets(const RenderGraphTargetCatalogue& catalogue, const QString& graphId, const QString& nodeId);

/// Plan index of an operation that draws, dispatches or upscales, by expanded operation ID; -1 when the drawing
/// generation has no such pass or no names.
[[nodiscard]] foundation::int32 FindPlanPass(const RenderGraphTargetCatalogue& catalogue, const QString& operation);
/// Expanded operation ID of each plan pass, in plan order; empty without names. The inverse of FindPlanPass.
[[nodiscard]] QVector<QString> ListPlanPasses(const RenderGraphTargetCatalogue& catalogue);

/// Info line: resolution, format and uses, for example
/// "640 × 360 · RGBA8Unorm · colour attachment of Main/raster/draw (Clear → Store) · exported".
[[nodiscard]] QString DescribeTarget(const RenderGraphTarget& target);
} // namespace ludus::editor
