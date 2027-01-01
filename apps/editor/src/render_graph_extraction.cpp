#include "internal/render_graph_extraction.h"
#include "internal/preview_lighting.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/runtime/resources/scene.h>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;

namespace
{
/// Straight alpha below one cannot use the opaque static profile.
constexpr float32 OPAQUE_ALPHA = 1.0F;

/// Whether an authored light drives this entity's glow and currently gives no light: disabled, switched off in the
/// Lights list, hidden by a sequence, or authored at zero. The Editor viewport does not play Flicker.
bool IsFixtureGlowDark(const RenderScene& scene, const QString& entityId)
{
    const QHash<QString, uint64>::const_iterator link = scene.FixtureGlowLights.constFind(entityId);
    if (link == scene.FixtureGlowLights.constEnd())
    {
        return false;
    }
    for (uint32 index = 0; index < scene.AuthoredLights.Count; ++index)
    {
        const renderer::DirectLight& light = scene.AuthoredLights.Lights[index];
        if (light.SourceId == link.value())
        {
            return light.Intensity <= 0;
        }
    }
    return true;
}
} // namespace

bool MakeRenderGraphExtraction(const RenderScene& scene,
                               const renderer::ViewDescription& view,
                               uint64 revision,
                               RenderGraphExtraction& outExtraction,
                               QString& outError,
                               const QSharedPointer<const WorldSurfaceBake>& surfaceBake,
                               RenderGraphMaterialSource materialSource,
                               bool shouldOmitVoxelChunkMeshes)
{
    if (revision == 0 || (scene.Identity.isEmpty() == true && scene.Objects.isEmpty() == true))
    {
        outError = QStringLiteral("Open a World to preview the graph.");
        return false;
    }
    if (static_cast<usize>(scene.Meshes.size()) > format::MAX_MESHES ||
        static_cast<usize>(scene.Objects.size()) > format::MAX_ITEMS)
    {
        outError = QStringLiteral("The World has %1 meshes and %2 objects; the render-graph runtime profile admits at "
                                  "most %3 meshes and %4 draw items.")
                       .arg(scene.Meshes.size())
                       .arg(scene.Objects.size())
                       .arg(format::MAX_MESHES)
                       .arg(format::MAX_ITEMS);
        return false;
    }
    // Cooked (imported or merged) scenes keep geometry only in their immutable decoded
    // definition, whose mesh table parallels Meshes; authored scenes carry it in PreviewMesh.
    const resources::SceneDefinition* definitionOrNull = scene.Definition.Get();
    if (definitionOrNull != nullptr && definitionOrNull->Meshes.GetSize() != static_cast<usize>(scene.Meshes.size()))
    {
        outError = QStringLiteral("The World's cooked scene does not match its mesh table.");
        return false;
    }
    RenderGraphExtraction extraction;
    // Share the scene's geometry storage (including the definition's reference count);
    // borrowed pointers below stay valid while the extraction lives.
    extraction.Scene = scene;
    extraction.View = view;
    extraction.View.Atmosphere = scene.GetAtmosphereForView();
    extraction.View.Rain = scene.Rain;
    extraction.View.FoliageWind = scene.FoliageWind;
    extraction.Revision = revision;
    // Authored mesh documents may omit normals, and the forward renderer rejects a mesh without them
    // (issue 3005). Derive them before any geometry is borrowed; the extraction's scene copy owns them.
    if (definitionOrNull == nullptr)
    {
        for (qsizetype i = 0; i < extraction.Scene.Meshes.size(); ++i)
        {
            if (extraction.Scene.Meshes.at(i).Normals.isEmpty() == true)
            {
                PreviewMesh& mesh = extraction.Scene.Meshes[i];
                mesh.Normals = ComputePreviewMeshNormals(mesh);
            }
        }
    }
    for (qsizetype i = 0; i < extraction.Scene.Meshes.size(); ++i)
    {
        renderer::RenderGraphMesh record;
        if (definitionOrNull != nullptr)
        {
            const resources::SceneMesh& mesh = definitionOrNull->Meshes[static_cast<usize>(i)];
            record.Geometry.Positions = mesh.Positions.GetData();
            record.Geometry.VertexCount = mesh.Positions.GetSize();
            record.Geometry.Indices = mesh.Indices.GetData();
            record.Geometry.IndexCount = mesh.Indices.GetSize();
        }
        else
        {
            const PreviewMesh& mesh = extraction.Scene.Meshes.at(i);
            record.Geometry.Positions = mesh.Positions.constData();
            record.Geometry.VertexCount = static_cast<usize>(mesh.Positions.size());
            record.Geometry.Indices = mesh.Indices.constData();
            record.Geometry.IndexCount = static_cast<usize>(mesh.Indices.size());
        }
        if (definitionOrNull != nullptr)
        {
            const resources::SceneMesh& mesh = definitionOrNull->Meshes[static_cast<usize>(i)];
            record.Geometry.Normals = mesh.Normals.GetData();
            record.Geometry.Texcoords = mesh.Texcoords.GetData();
            record.Geometry.Tangents = {mesh.Tangents.GetData(), mesh.Tangents.GetSize()};
        }
        else
        {
            const PreviewMesh& mesh = extraction.Scene.Meshes.at(i);
            record.Geometry.Normals = mesh.Normals.isEmpty() ? nullptr : mesh.Normals.constData();
            record.Geometry.Texcoords = mesh.Uvs.isEmpty() ? nullptr : mesh.Uvs.constData();
        }
        record.Layout = renderer::RenderGraphLayout::Static;
        extraction.Meshes.append(record);
    }
    extraction.MaterialImages.reserve(extraction.Scene.Textures.size());
    for (const PreviewTexture& texture : extraction.Scene.Textures)
    {
        extraction.MaterialImages.append(texture.Pixels.convertToFormat(QImage::Format_RGBA8888));
    }
    const auto getTexture = [&extraction](int32 index) -> rhi::TextureCpuContent {
        if (index < 0 || index >= extraction.MaterialImages.size())
        {
            return {};
        }
        const QImage& image = extraction.MaterialImages.at(index);
        return {image.constBits(),
                static_cast<usize>(image.sizeInBytes()),
                static_cast<usize>(image.bytesPerLine()),
                static_cast<uint32>(image.width()),
                static_cast<uint32>(image.height()),
                extraction.Scene.Textures.at(index).IsLinear ? rhi::RasterFormat::Rgba8Unorm
                                                             : rhi::RasterFormat::Rgba8Srgb};
    };
    for (qsizetype surfaceIndex = 0; surfaceIndex < extraction.Scene.Surfaces.size(); ++surfaceIndex)
    {
        const PreviewSurface& source = extraction.Scene.Surfaces.at(surfaceIndex);
        renderer::SceneShaderMaterial material;
        material.BaseColor = {source.Tint.X, source.Tint.Y, source.Tint.Z};
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        material.Scattering = source.Scattering;
        material.Program = source.Program;
        material.Emission = source.Emission;
        material.IsEmissionTwoSided = source.IsEmissionTwoSided;
        material.IsEmissionDisplayOnly = source.IsEmissionDisplayOnly;
        material.NormalScale = source.NormalScale;
        material.CliffRepeatMetres = source.CliffRepeatMetres;
        material.IsAlphaMasked = source.IsAlphaMasked;
        material.AlphaCutoff = source.AlphaCutoff;
        // LUSCN retains one import mip and no per-map source samplers. The render graph's scene
        // resources build the minification chain at upload and select levels by derivative LOD.
        material.Sampler.Filter = rhi::RasterFilter::Linear;
        material.Sampler.U = source.Repeat ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        material.Sampler.V = material.Sampler.U;
        material.ColorTexture = getTexture(source.Texture);
        material.SurfaceTexture = getTexture(source.SurfaceTexture);
        material.EmissionTexture = getTexture(source.EmissionTexture);
        material.TerrainColorAtlas = getTexture(source.TerrainColorAtlas);
        material.TerrainSurfaceAtlas = getTexture(source.TerrainSurfaceAtlas);
        material.TerrainControl = getTexture(source.TerrainControl);
        material.HasError = source.HasUnresolvedMaterial == true || source.Tint.W != 1 ||
                            source.Texture >= extraction.Scene.Textures.size() ||
                            source.SurfaceTexture >= extraction.Scene.Textures.size() ||
                            source.EmissionTexture >= extraction.Scene.Textures.size() ||
                            source.TerrainColorAtlas >= extraction.Scene.Textures.size() ||
                            source.TerrainSurfaceAtlas >= extraction.Scene.Textures.size() ||
                            source.TerrainControl >= extraction.Scene.Textures.size();
        extraction.Materials.append(material);
    }
    uint32 untexturedMaterial = renderer::DEFAULT_SCENE_MATERIAL;
    if (materialSource == RenderGraphMaterialSource::World)
    {
        // A schema-bound World supplies the complete reflectance in the object tint.
        // Use a neutral multiplier when it has no separate imported surface.
        renderer::SceneShaderMaterial tintMaterial;
        tintMaterial.BaseColor = {1, 1, 1};
        untexturedMaterial = static_cast<uint32>(extraction.Materials.size());
        extraction.Materials.append(tintMaterial);
    }
    extraction.MaterialOverrides.reserve(extraction.Scene.Objects.size() + extraction.Scene.FoliageParts.size());
    const auto appendItem = [&](const PreviewObject& object, uint64 sourceId) -> bool {
        if (object.Mesh < 0 || object.Mesh >= extraction.Scene.Meshes.size())
        {
            outError = QStringLiteral("World object %1 names a missing mesh.").arg(object.Id);
            return false;
        }
        math::Vector4 color = object.Tint;
        bool hasUnresolvedMaterial = false;
        if (object.Surface >= 0 && object.Surface < extraction.Scene.Surfaces.size())
        {
            // The static profile samples no textures; the surface's flat approximation stands in.
            const PreviewSurface& surface = extraction.Scene.Surfaces.at(object.Surface);
            hasUnresolvedMaterial = surface.HasUnresolvedMaterial;
            const math::Vector4& tint = surface.FlatTint;
            color = {color.X * tint.X, color.Y * tint.Y, color.Z * tint.Z, color.W * tint.W};
        }
        renderer::RenderGraphItem item;
        item.SourceId = sourceId;
        item.MeshIndex = static_cast<uint32>(object.Mesh);
        item.MeshToWorld = object.Transform;
        if (object.FoliageOrNull.Get() != nullptr)
        {
            if (object.Transform != math::Affine3::Identity() || math::IsFinite(object.FoliageLodPixels) == false ||
                object.FoliageLodPixels < 0 ||
                (object.FoliageLodPixels > 0 && object.FoliageLodMesh >= static_cast<uint32>(extraction.Meshes.size())))
            {
                outError = QStringLiteral("Foliage part %1 has an invalid transform or LOD. Use the identity transform "
                                          "and choose an existing coarse mesh or set the pixel threshold to zero.")
                               .arg(object.Id);
                return false;
            }
            // Borrow the owner from the retained scene copy, never from the caller's draft.
            item.FoliageOrNull = &object.FoliageOrNull;
            item.FoliageLodMesh = object.FoliageLodMesh;
            item.FoliageLodPixels = object.FoliageLodPixels;
            item.FoliageWind = object.FoliageWind;
        }
        item.Material.Color = color;
        // An authored masked renderable asks for DefaultStaticMasked techniques whatever its tint.
        const bool isMasked = object.Coverage.Mode == WorldCoverageMode::Masked;
        item.Coverage = hasUnresolvedMaterial == true ? renderer::RenderGraphMaterial::Unsupported
                        : isMasked == true            ? renderer::RenderGraphMaterial::Masked
                        : color.W < OPAQUE_ALPHA      ? renderer::RenderGraphMaterial::Transparent
                                                      : renderer::RenderGraphMaterial::Opaque;
        item.SurfaceTint = object.Tint;
        if (IsFixtureGlowDark(extraction.Scene, object.Id) == true)
        {
            item.DisplayEmissionScale = 0;
        }
        uint32 resolvedMaterial = object.Surface < 0 ? untexturedMaterial : static_cast<uint32>(object.Surface);
        if (object.Surface < 0 && object.HasAuthoredResponse == true &&
            materialSource == RenderGraphMaterialSource::World)
        {
            // Objects without an authored response keep sharing the neutral material.
            renderer::SceneShaderMaterial response = extraction.Materials[untexturedMaterial];
            response.Metallic = object.Metallic;
            response.Roughness = object.Roughness;
            resolvedMaterial = static_cast<uint32>(extraction.Materials.size());
            extraction.Materials.append(response);
        }
        if (extraction.Scene.Lit == false && materialSource == RenderGraphMaterialSource::Preview)
        {
            // The lit default displays the unlit tint as emission over a black base.
            // This preview colour must stay out of the raster mesh-light list.
            renderer::SceneShaderMaterial unlit;
            unlit.BaseColor = {0, 0, 0};
            unlit.Emission = {object.Tint.X, object.Tint.Y, object.Tint.Z};
            unlit.ShouldRegisterRasterMeshLight = false;
            if (object.Surface >= 0 && object.Surface < extraction.Scene.Surfaces.size())
            {
                const PreviewSurface& source = extraction.Scene.Surfaces.at(object.Surface);
                const renderer::SceneShaderMaterial& surfaceMaterial = extraction.Materials[object.Surface];
                unlit.Emission = {unlit.Emission.X * source.Tint.X,
                                  unlit.Emission.Y * source.Tint.Y,
                                  unlit.Emission.Z * source.Tint.Z};
                unlit.Sampler = surfaceMaterial.Sampler;
                unlit.EmissionTexture = surfaceMaterial.ColorTexture;
                unlit.IsAlphaMasked = surfaceMaterial.IsAlphaMasked;
                unlit.AlphaCutoff = surfaceMaterial.AlphaCutoff;
                if (unlit.IsAlphaMasked == true)
                {
                    unlit.ColorTexture = surfaceMaterial.ColorTexture;
                }
                unlit.HasError = surfaceMaterial.HasError;
            }
            resolvedMaterial = static_cast<uint32>(extraction.Materials.size());
            extraction.Materials.append(unlit);
        }
        else if (object.Surface >= 0 && object.Surface < extraction.Scene.Surfaces.size() &&
                 extraction.Scene.Surfaces[object.Surface].HasEmissionPower == true)
        {
            const PreviewSurface& source = extraction.Scene.Surfaces[object.Surface];
            renderer::SceneShaderMaterial resolved = extraction.Materials[object.Surface];
            const renderer::MeshDescription& geometry = extraction.Meshes[object.Mesh].Geometry;
            float64 areaWorld = 0;
            constexpr usize CORNERS = 3;
            for (usize primitive = 0; primitive < geometry.IndexCount / CORNERS; ++primitive)
            {
                const math::Vector3 a =
                    math::TransformPoint(object.Transform, geometry.Positions[geometry.Indices[primitive * CORNERS]]);
                const math::Vector3 b =
                    math::TransformPoint(object.Transform,
                                         geometry.Positions[geometry.Indices[primitive * CORNERS + 1]]);
                const math::Vector3 c =
                    math::TransformPoint(object.Transform,
                                         geometry.Positions[geometry.Indices[primitive * CORNERS + 2]]);
                areaWorld += static_cast<float64>(math::Length(math::Cross(b - a, c - a))) * 0.5;
            }
            if (areaWorld > 0)
            {
                resolved.HasError = resolved.HasError == true ||
                                    renderer::ResolveMeshEmissionPower(source.Emission,
                                                                       source.EmissionPower,
                                                                       areaWorld,
                                                                       source.IsEmissionTwoSided,
                                                                       resolved.Emission) != rhi::RasterStatus::Ready;
            }
            else
            {
                resolved.Emission = {};
            }
            resolvedMaterial = static_cast<uint32>(extraction.Materials.size());
            extraction.Materials.append(resolved);
        }
        if (item.Coverage == renderer::RenderGraphMaterial::Opaque &&
            extraction.Scene.ProceduralWaterEntityIds.contains(object.Id) == true)
        {
            renderer::SceneShaderMaterial water;
            if (resolvedMaterial < static_cast<uint32>(extraction.Materials.size()))
            {
                water = extraction.Materials[resolvedMaterial];
            }
            water.IsRasterWater = true;
            resolvedMaterial = static_cast<uint32>(extraction.Materials.size());
            extraction.Materials.append(water);
            extraction.HasProceduralWater = true;
        }
        extraction.MaterialOverrides.append(resolvedMaterial);
        extraction.Items.append(item);
        return true;
    };
    for (qsizetype i = 0; i < extraction.Scene.Objects.size(); ++i)
    {
        const PreviewObject& object = extraction.Scene.Objects.at(i);
        if (object.IsSequenceHidden == true || (shouldOmitVoxelChunkMeshes == true && object.IsVoxelChunkMesh == true))
        {
            continue;
        }
        if (appendItem(object, static_cast<uint64>(i) + 1) == false)
        {
            return false;
        }
    }
    // Plants follow every object, so object source IDs and baked charts keep their positions.
    const qsizetype objectItemCount = extraction.Items.size();
    for (qsizetype i = 0; i < extraction.Scene.FoliageParts.size(); ++i)
    {
        const PreviewObject& plants = extraction.Scene.FoliageParts.at(i).Draw;
        if (plants.IsSequenceHidden == false &&
            appendItem(plants, static_cast<uint64>(extraction.Scene.Objects.size() + i) + 1) == false)
        {
            return false;
        }
    }
    // Complete all Qt mutations before publishing views into their shared storage.
    for (qsizetype i = 0; i < extraction.Items.size(); ++i)
    {
        extraction.Items[i].MaterialOverrides = {extraction.MaterialOverrides.constData() + i, 1};
    }
    for (const PreviewAnalyticSurface& source : extraction.Scene.AnalyticSurfaces)
    {
        renderer::SceneShaderMaterial material;
        material.BaseColor = source.BaseColor;
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        renderer::AnalyticSurface surface;
        surface.SourceId = source.SourceId;
        surface.Kind = source.Kind;
        surface.Mask = source.Mask;
        surface.ShapeToWorld = source.ShapeToWorld;
        surface.MaterialIndex = static_cast<uint32>(extraction.Materials.size());
        extraction.Materials.append(material);
        extraction.AnalyticSurfaces.append(surface);
    }
    for (const PreviewField& source : extraction.Scene.DistanceFields)
    {
        renderer::SceneShaderMaterial material;
        material.BaseColor = source.BaseColor;
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        renderer::BoundedField field = source.Instance;
        field.MaterialIndex = static_cast<uint32>(extraction.Materials.size());
        extraction.Materials.append(material);
        extraction.Fields.append(field);
    }
    extraction.ShaderInputs.Fields = {extraction.Fields.constData(), static_cast<usize>(extraction.Fields.size())};
    for (const PreviewVoxel& voxel : extraction.Scene.Voxels)
    {
        extraction.Voxels.append(voxel.Instance);
    }
    if (extraction.Scene.Detector.IsPresent() == true)
    {
        extraction.Detectors.append(extraction.Scene.Detector.Detector);
        extraction.ShaderInputs.DetectorOrNull = extraction.Detectors.constData();
    }
    extraction.ShaderInputs.Voxels = {extraction.Voxels.constData(), static_cast<usize>(extraction.Voxels.size())};
    extraction.ShaderInputs.AnalyticSurfaces = {extraction.AnalyticSurfaces.constData(),
                                                static_cast<usize>(extraction.AnalyticSurfaces.size())};
    extraction.ShaderInputs.Materials = {extraction.Materials.constData(),
                                         static_cast<usize>(extraction.Materials.size())};
    for (uint32 i = 0; i < extraction.Scene.AuthoredLights.Count; ++i)
    {
        graphics::renderer::DirectLight light = extraction.Scene.AuthoredLights.Lights[i];
        light.ShouldCastRasterShadows = scene.RasterUnshadowedLightIds.contains(light.SourceId) == false;
        extraction.Lights.append(light);
    }
    extraction.ShaderInputs.Lights = {extraction.Lights.constData(), static_cast<usize>(extraction.Lights.size())};
    for (uint32 i = 0; i < extraction.Scene.Luminaires.Count; ++i)
    {
        extraction.Luminaires.append(extraction.Scene.Luminaires.Luminaires[i]);
    }
    extraction.ShaderInputs.Luminaires = {extraction.Luminaires.constData(),
                                          static_cast<usize>(extraction.Luminaires.size())};
    if (definitionOrNull != nullptr)
    {
        extraction.ShaderInputs.Environment = definitionOrNull->Environment.Rgb;
        extraction.ShaderInputs.EnvironmentWidth = definitionOrNull->Environment.Width;
        extraction.ShaderInputs.EnvironmentHeight = definitionOrNull->Environment.Height;
        extraction.ShaderInputs.EnvironmentPixels = {definitionOrNull->Environment.Pixels.GetData(),
                                                     definitionOrNull->Environment.Pixels.GetSize()};
    }
    // Moving keeps the shared geometry storage the borrowed pointers name.
    if (surfaceBake.isNull() == false && definitionOrNull != nullptr &&
        definitionOrNull->Objects.GetSize() == static_cast<usize>(extraction.Scene.Objects.size()) &&
        surfaceBake->Charts.size() == extraction.Scene.Objects.size() &&
        extraction.Scene.AlwaysOnLightIds.isEmpty() == false &&
        surfaceBake->LightingKey == preview_lighting::MakeKey(scene))
    {
        extraction.SurfaceBake = surfaceBake;
        extraction.SurfaceCharts.reserve(extraction.Items.size());
        // The atlas belongs to the bake's grid, which the lighting key covers; a mismatched extent supplies none.
        const WorldProbeAtlas& atlas = surfaceBake->ProbeAtlas;
        const bool hasProbeAtlas = atlas.Pixels.isEmpty() == false &&
                                   renderer::HasGiProbeAtlasExtent(scene.ProbeGrid, atlas.Width, atlas.Height);
        if (hasProbeAtlas == true)
        {
            renderer::SceneGiProbeVolume& volume = extraction.ShaderInputs.ProbeVolume;
            volume.Grid = scene.ProbeGrid;
            volume.IrradianceScale = atlas.IrradianceScale;
            volume.Atlas = {reinterpret_cast<const uint8*>(atlas.Pixels.constData()),
                            static_cast<usize>(atlas.Pixels.size()),
                            static_cast<usize>(atlas.Width) * content::scene_format::TEXEL_BYTES,
                            atlas.Width,
                            atlas.Height,
                            rhi::RasterFormat::Rgba8Unorm};
        }
        for (qsizetype index = 0; index < objectItemCount; ++index)
        {
            const renderer::RenderGraphItem& item = extraction.Items.at(index);
            // Skipped objects draw no item, so find each draw's bake record through its object index.
            const qsizetype objectIndex = static_cast<qsizetype>(item.SourceId) - 1;
            const resources::SceneObject& sourceObject = definitionOrNull->Objects[static_cast<usize>(objectIndex)];
            if (scene.GiProbeReceiverIds.contains(sourceObject.SourceId) == true)
            {
                // Keep the chart table aligned with the draw list. Deferred Baked Lighting passes sample the probe
                // volume for this receiver; other passes shade it in realtime.
                extraction.SurfaceCharts.append(renderer::SceneSurfaceChart{});
                if (hasProbeAtlas == true)
                {
                    extraction.ProbeReceiverIds.append(item.SourceId);
                }
                continue;
            }
            const WorldSurfaceChart& source = surfaceBake->Charts.at(objectIndex);
            renderer::SceneSurfaceChart chart;
            chart.SourceId = item.SourceId;
            chart.MeshToWorld = item.MeshToWorld;
            chart.Scale = source.Scale;
            chart.Irradiance = {reinterpret_cast<const uint8*>(source.Pixels.constData()),
                                static_cast<usize>(source.Pixels.size()),
                                source.GetRowBytes(),
                                source.Width,
                                source.Height,
                                source.Format};
            extraction.SurfaceCharts.append(chart);
        }
        // Bakes hold no plants. An empty chart keeps the table aligned and shades them in realtime.
        extraction.SurfaceCharts.resize(extraction.Items.size());
    }
    outExtraction = Move(extraction);
    return true;
}
bool ExcludeFoliageItems(QVector<renderer::RenderGraphItem>& inoutItems)
{
    bool hasFoliage = false;
    for (renderer::RenderGraphItem& item : inoutItems)
    {
        if (item.FoliageOrNull != nullptr)
        {
            item.FoliageOrNull = nullptr;
            item.FoliageLodMesh = 0;
            item.FoliageLodPixels = 0;
            item.FoliageWind = {};
            item.IsIntentionallyExcluded = true;
            hasFoliage = true;
        }
    }
    return hasFoliage;
}
} // namespace ludus::editor
