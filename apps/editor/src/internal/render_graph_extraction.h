#pragma once

#include "internal/render_scene.h"
#include "internal/world_surface_bake.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <QImage>
#include <QSharedPointer>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// One World extraction converted to RenderGraph records. Mesh geometry borrows Scene's
/// storage (its PreviewMesh arrays or its shared cooked Definition), which this value keeps
/// alive by implicit sharing and reference counting until it is replaced.
struct RenderGraphExtraction final
{
    RenderScene Scene;
    QVector<graphics::renderer::RenderGraphMesh> Meshes;
    QVector<graphics::renderer::RenderGraphItem> Items;
    QVector<graphics::renderer::SceneShaderMaterial> Materials;
    bool HasProceduralWater = false;
    QVector<graphics::renderer::DirectLight> Lights;
    /// Scene.Luminaires, which ShaderInputs.Luminaires borrows.
    QVector<graphics::renderer::PanelLuminaire> Luminaires;
    /// Scene.AnalyticSurfaces, which ShaderInputs.AnalyticSurfaces borrows; each names its own entry of Materials.
    QVector<graphics::renderer::AnalyticSurface> AnalyticSurfaces;
    QVector<graphics::renderer::VoxelInstance> Voxels;
    /// Scene.DistanceFields, which ShaderInputs.Fields borrows; each names its own entry of Materials.
    QVector<graphics::renderer::BoundedField> Fields;
    /// Scene.Detector's window, which ShaderInputs.DetectorOrNull borrows; empty without one.
    QVector<graphics::renderer::VirtualDetector> Detectors;
    QVector<QImage> MaterialImages;
    QVector<foundation::uint32> MaterialOverrides;
    QSharedPointer<const WorldSurfaceBake> SurfaceBake;
    QVector<graphics::renderer::SceneSurfaceChart> SurfaceCharts;
    /// Placed GI Probe Receivers that sample SurfaceBake's probe atlas; empty without a ready atlas.
    QVector<foundation::uint64> ProbeReceiverIds;
    graphics::renderer::SceneShaderInputs ShaderInputs;
    graphics::renderer::ViewDescription View{};
    /// Nonzero caller revision; a changed revision makes the preview prepare again.
    foundation::uint64 Revision = 0;
    /// Nonzero identity changed with every non-camera input; zero disables scene reuse.
    foundation::uint64 ContentRevision = 0;
    /// RenderPreview::GetSequencePreviewRevision this extraction was made from, carried to the presented image.
    foundation::uint64 SequenceRevision = 0;
};

enum class RenderGraphMaterialSource : foundation::uint8
{
    Preview, ///< Show unlit Worlds using the native preview's emissive representation.
    World,   ///< Keep the authored base color for configurations that shade their own inputs.
};

/// Convert the World extraction used by the editor viewport into RenderGraph inputs: one static
/// mesh per scene mesh and one item per object with its straight RGBA tint (object tint times
/// surface tint). Translucent tints are declared Transparent, never silently made opaque.
/// A cooked scene (imported or merged World, Definition set) keeps its geometry only in the
/// decoded definition; its meshes are borrowed from there without copying. Otherwise the
/// authored PreviewMesh arrays are borrowed.
/// @param view Must use a finite projection, as the runtime admits; see
/// RenderPreview::DescribeGraphView.
/// @return False with outError when the scene exceeds the runtime format bounds, is empty or
/// its definition does not parallel its mesh table; outExtraction is unchanged on failure.
[[nodiscard]] bool
MakeRenderGraphExtraction(const RenderScene& scene,
                          const graphics::renderer::ViewDescription& view,
                          foundation::uint64 revision,
                          RenderGraphExtraction& outExtraction,
                          QString& outError,
                          const QSharedPointer<const WorldSurfaceBake>& surfaceBake = {},
                          RenderGraphMaterialSource materialSource = RenderGraphMaterialSource::Preview,
                          bool shouldOmitVoxelChunkMeshes = false);
/// Keep the foliage items in place but undrawn, for ray, visibility-buffer and dynamic-probe graphs, which cannot
/// expand a stand. The item order and source IDs stay, so charts and other generations still match.
/// @return Whether there was any foliage to leave out.
bool ExcludeFoliageItems(QVector<graphics::renderer::RenderGraphItem>& inoutItems);
} // namespace ludus::editor
