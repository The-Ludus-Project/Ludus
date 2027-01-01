#include "internal/preview_gpu_generation.h"
#include "internal/preview_lighting.h"
#include "internal/preview_shader_set.h"
#include "internal/preview_shading.h"
#include "internal/render_scene.h"
#include "internal/render_scene_limits.h"
#include "internal/world_surface_bake.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/terrain_layers.h>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/materials.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>

#include <ludus/runtime/resources/scene.h>

#include <QImage>
#include <QString>
#include <QVector>

#include <new>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
/// Indices per triangle in a preview mesh's triangle list.
constexpr qsizetype TRIANGLE_INDEX_COUNT = 3;
/// Lowest perceptual roughness CreateLitMaterial admits (its GGX alpha floor).
constexpr float32 MINIMUM_LIT_ROUGHNESS = 0.045F;
/// Irradiance of an upward-facing Solid surface, and the share of it that a downward-facing one receives. The
/// sphere average, (1 + scale) / 2 of the sky value, stays at the previous constant 0.5.
constexpr float32 SOLID_SKY_IRRADIANCE = 0.77F;
constexpr float32 SOLID_GROUND_SCALE = 0.3F;
/// Live material versions per material slot: shadow caster, lit, and the replacement
/// generation's while it prepares.
constexpr uint32 MATERIAL_VERSIONS_PER_SLOT = 3;
bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
QString DescribeUploadFailure(rhi::DeviceHandle device, const QString& asset, rhi::RasterStatus status)
{
    if (status == rhi::RasterStatus::CapacityExceeded)
    {
        rhi::StorageUsage usage;
        rhi::DeviceInfo info;
        if (rhi::GetStorageUsage(device, usage) == rhi::RasterStatus::Ready &&
            rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready)
        {
            constexpr uint64 BYTES_PER_MEBIBYTE = uint64{1024} * 1024;
            return QStringLiteral("GPU upload exceeded a capacity limit while preparing %1. The device is using "
                                  "%2 of %3 MiB of host storage and %4 of %5 MiB of GPU resource storage. "
                                  "Close other captures and retry.")
                .arg(asset)
                .arg(usage.HostBytes / BYTES_PER_MEBIBYTE)
                .arg(info.Description.Storage.HostBytes / BYTES_PER_MEBIBYTE)
                .arg(usage.ResourceBytes / BYTES_PER_MEBIBYTE)
                .arg(info.Description.Storage.ResourceBytes / BYTES_PER_MEBIBYTE);
        }
    }
    return QStringLiteral("Could not upload %1 to the GPU (status %2). Reopen the World and retry.")
        .arg(asset)
        .arg(static_cast<uint32>(status));
}

struct TriangleVertices final
{
    Array<math::Vector3> PositionsMesh;
    Array<math::Vector3> NormalsMesh;
    Array<math::Vector2> MaterialTexcoords;
    Array<math::Vector2> BakeTexcoords;
    Array<math::Vector4> TangentsMesh;
    Array<uint32> Indices;
};

[[nodiscard]] bool
BuildTriangleMesh(bool isWireframe, TriangleVertices& outVertices, renderer::MeshDescription& inoutDescription) noexcept
{
    namespace format = content::scene_format;
    constexpr usize TRIANGLE_CORNERS = static_cast<usize>(TRIANGLE_INDEX_COUNT);
    const usize count = inoutDescription.IndexCount;
    const bool hasTangents = inoutDescription.Tangents.IsEmpty() == false;
    format::BakeChartLayout layout;
    if (count > ~uint32{0} || count % TRIANGLE_CORNERS != 0 || inoutDescription.Normals == nullptr ||
        inoutDescription.Positions == nullptr || inoutDescription.Indices == nullptr ||
        (isWireframe == false &&
         (count > format::MAX_VERTICES ||
          format::TryMakeBakeChartLayout(static_cast<uint32>(count / TRIANGLE_CORNERS), layout) == false)) ||
        outVertices.PositionsMesh.TryResize(count) == false || outVertices.NormalsMesh.TryResize(count) == false ||
        outVertices.MaterialTexcoords.TryResize(count) == false ||
        outVertices.BakeTexcoords.TryResize(count) == false || outVertices.Indices.TryResize(count) == false ||
        (hasTangents == true && outVertices.TangentsMesh.TryResize(count) == false))
    {
        return false;
    }
    for (usize vertex = 0; vertex < count; ++vertex)
    {
        const uint32 sourceIndex = inoutDescription.Indices[vertex];
        if (sourceIndex >= inoutDescription.VertexCount)
        {
            return false;
        }
        outVertices.PositionsMesh[vertex] = inoutDescription.Positions[sourceIndex];
        outVertices.NormalsMesh[vertex] = inoutDescription.Normals[sourceIndex];
        outVertices.MaterialTexcoords[vertex] =
            inoutDescription.Texcoords == nullptr ? math::Vector2{} : inoutDescription.Texcoords[sourceIndex];
        if (hasTangents == true)
        {
            outVertices.TangentsMesh[vertex] = inoutDescription.Tangents[sourceIndex];
        }
        outVertices.Indices[vertex] = static_cast<uint32>(vertex);
        if (isWireframe == true)
        {
            // Debug views never sample a lighting chart. Reuse its independent UV stream
            // so shared material UVs and indexed triangles retain their authored appearance.
            const usize corner = vertex % TRIANGLE_CORNERS;
            outVertices.BakeTexcoords[vertex] = {corner == 1 ? 1.0F : 0.0F, corner == 2 ? 1.0F : 0.0F};
        }
        else if (format::TryGetBakeChartUv(layout,
                                           static_cast<uint32>(vertex / TRIANGLE_CORNERS),
                                           static_cast<uint32>(vertex % TRIANGLE_CORNERS),
                                           outVertices.BakeTexcoords[vertex].X,
                                           outVertices.BakeTexcoords[vertex].Y) == false)
        {
            return false;
        }
    }
    inoutDescription.Positions = outVertices.PositionsMesh.GetData();
    inoutDescription.VertexCount = count;
    inoutDescription.Normals = outVertices.NormalsMesh.GetData();
    inoutDescription.Texcoords = outVertices.MaterialTexcoords.GetData();
    inoutDescription.BakeTexcoords = outVertices.BakeTexcoords.GetData();
    inoutDescription.Tangents = {outVertices.TangentsMesh.GetData(), outVertices.TangentsMesh.GetSize()};
    inoutDescription.Indices = outVertices.Indices.GetData();
    inoutDescription.IndexCount = count;
    return true;
}

/// Diagnostic color uses the display material only. It never enters the scene's emitter table.
void SetUnresolvedMaterialDiagnostic(renderer::LitMaterialDescription& inoutMaterial) noexcept
{
    inoutMaterial.Surface.Tint = {0, 0, 0, 1};
    inoutMaterial.Metallic = 1;
    inoutMaterial.Emission = {UNRESOLVED_MATERIAL_TINT.X, UNRESOLVED_MATERIAL_TINT.Y, UNRESOLVED_MATERIAL_TINT.Z};
    inoutMaterial.IsEmissionTwoSided = true;
    inoutMaterial.DebugView = renderer::MaterialDebugView::None;
}
/// Indices of the triangles with a nonzero mesh-space area. RT1 admission rejects a zero-area
/// triangle, while the raster viewport draws it as nothing; it has no area to hit or emit from,
/// so omitting it leaves the reference integral unchanged.
QVector<uint32> CollectNondegenerateIndices(const resources::SceneMesh& mesh)
{
    QVector<uint32> indices;
    indices.reserve(static_cast<qsizetype>(mesh.Indices.GetSize()));
    for (usize i = 0; i + 2 < mesh.Indices.GetSize(); i += static_cast<usize>(TRIANGLE_INDEX_COUNT))
    {
        const uint32 first = mesh.Indices[i];
        const uint32 second = mesh.Indices[i + 1];
        const uint32 third = mesh.Indices[i + 2];
        const usize vertexCount = mesh.Positions.GetSize();
        if (first < vertexCount && second < vertexCount && third < vertexCount)
        {
            const math::Vector3 areaMesh = math::Cross(mesh.Positions[second] - mesh.Positions[first],
                                                       mesh.Positions[third] - mesh.Positions[first]);
            if (areaMesh.X == 0 && areaMesh.Y == 0 && areaMesh.Z == 0)
            {
                continue;
            }
        }
        // Out-of-range corners stay so CreateMesh rejects the mesh rather than this filter hiding it.
        indices.append(first);
        indices.append(second);
        indices.append(third);
    }
    return indices;
}
#endif
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
/// Whether a texture holds the tiles of a layered terrain, which need mips to minify without aliasing.
[[nodiscard]] bool IsTerrainAtlas(const RenderScene& scene, int32 texture) noexcept
{
    for (const PreviewSurface& surface : scene.Surfaces)
    {
        if (surface.TerrainControl >= 0 &&
            (surface.TerrainColorAtlas == texture || surface.TerrainSurfaceAtlas == texture))
        {
            return true;
        }
    }
    return false;
}

/// Upload an atlas with the levels whose footprints stay inside the tiles' gutters.
[[nodiscard]] rhi::RasterStatus CreateTerrainAtlas(rhi::DeviceHandle device,
                                                   const QImage& image,
                                                   rhi::RasterFormat format,
                                                   rhi::TextureHandle& outTexture) noexcept
{
    const uint32 width = static_cast<uint32>(image.width());
    const uint32 height = static_cast<uint32>(image.height());
    renderer::Rgba8MipChain chain;
    const rhi::RasterStatus status = renderer::BuildRgba8MipChain({image.constBits(),
                                                                   static_cast<usize>(image.sizeInBytes()),
                                                                   static_cast<usize>(image.bytesPerLine()),
                                                                   width,
                                                                   height,
                                                                   format},
                                                                  LUDUS_TERRAIN_LAYER_MAX_LEVEL + 1,
                                                                  chain);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    rhi::TextureDescription description{width, height, format};
    description.MipLevels = chain.LevelCount;
    return rhi::CreateTexture(
        device,
        description,
        {{chain.Bytes.GetData(), chain.Bytes.GetSize()}, 0, {chain.Mips.GetData(), chain.Mips.GetSize()}},
        outTexture);
}
#endif
} // namespace

PreviewGpuGeneration::PreviewGpuGeneration(rhi::DeviceHandle device,
                                           const RenderScene& source,
                                           PreviewShading shading,
                                           const PreviewShaderSet& shaders,
                                           const PreviewReferenceSetup* referenceOrNull)
    : Device(device), Source(source), Shading(shading), Shaders(shaders),
      LightingKey(preview_lighting::MakeKey(source)), IsReference(referenceOrNull != nullptr), ShadowFrame(device),
      mProbeGrid(source.ProbeGrid)
{
    if (referenceOrNull != nullptr)
    {
        mReference = *referenceOrNull;
    }
}
PreviewGpuGeneration::~PreviewGpuGeneration() noexcept
{
    Viewport.Reset();
    discardBake(mBakeCandidate);
    discardBake(mPublishedBake);
    Renderer.Reset();
    Environment.Reset();
    for (rhi::TextureHandle& texture : Textures)
    {
        static_cast<void>(rhi::Destroy(Device, texture));
    }
}

rhi::RasterStatus PreviewGpuGeneration::UpdateView(const renderer::ViewDescription& view,
                                                   uint32 width,
                                                   uint32 height,
                                                   renderer::ViewReport& inoutReport) noexcept
{
    if (Viewport.HasPendingView() == true)
    {
        // Replacing it before its upload is done would leave nothing drawable while the camera keeps moving.
        return rhi::RasterStatus::NotReady;
    }
    if (ShouldDrawSprites() == true)
    {
        return Sprites.UpdateView(Viewport, GetSnapshot(), view, width, height, inoutReport);
    }
    if (hasSpriteLayer() == true)
    {
        // A posed view replaces one that drew sprites, so it also removes them.
        renderer::PreparedOverlay none;
        return Viewport.UpdateWithOverlay(GetSnapshot(), view, nullptr, none, inoutReport);
    }
    return Viewport.Update(GetSnapshot(), view, inoutReport);
}

PreviewPreparationStatus PreviewGpuGeneration::Prepare(rhi::SurfaceHandle surface, QString& outError) noexcept
{
    if (mHasFailed == true)
    {
        return PreviewPreparationStatus::Failed;
    }
    if (IsPrepared() == true)
    {
        advanceBake();
        return PreviewPreparationStatus::Ready;
    }
    if (prepareResources(surface, outError) == false)
    {
        mHasFailed = true;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
        rhi::RasterCapabilities capabilities;
        if (outError.isEmpty() == true && IsPreviewLineShading(Shading) == true &&
            rhi::GetRasterCapabilities(Device, capabilities) == rhi::RasterStatus::Ready &&
            capabilities.HasLineFill == false)
        {
            outError = QStringLiteral("Wireframe needs line rasterization, which this GPU backend does not provide. "
                                      "Choose another view.");
        }
#endif
        if (outError.isEmpty() == true)
        {
            switch (mStage)
            {
                case PreparationStage::Renderer:
                    outError = QStringLiteral("GPU renderer initialization failed.");
                    break;
                case PreparationStage::Views:
                    outError = QStringLiteral("GPU viewport composition setup failed.");
                    break;
                case PreparationStage::Materials:
                    outError = QStringLiteral("GPU material pipeline preparation failed.");
                    break;
                case PreparationStage::Assets:
                    outError = QStringLiteral("GPU scene mesh, texture or material upload failed.");
                    break;
                case PreparationStage::Snapshot:
                    outError = QStringLiteral("GPU scene snapshot preparation failed.");
                    break;
                case PreparationStage::Ready:
                    break;
            }
        }
        return PreviewPreparationStatus::Failed;
    }
    return IsPrepared() == true ? PreviewPreparationStatus::Ready : PreviewPreparationStatus::Pending;
}

PreviewPreparationStatus PreviewGpuGeneration::RetryShadowFrame() noexcept
{
    if (advanceShadowStage(ShadowFrame.Retry()) == false)
    {
        mHasFailed = true;
        return PreviewPreparationStatus::Failed;
    }
    return PreviewPreparationStatus::Pending;
}

bool PreviewGpuGeneration::advanceShadowStage(PreviewShadowSubmission submission) noexcept
{
    switch (submission)
    {
        case PreviewShadowSubmission::Open:
            return true;
        case PreviewShadowSubmission::Discarded:
            // A drawn atlas cannot be drawn again, so the refused one is replaced.
            LightingStage = PreviewLightingStage::Shadows;
            return Renderer.Release(Shadows) == rhi::RasterStatus::Ready;
        case PreviewShadowSubmission::Submitted:
            LightingStage = PreviewLightingStage::Materials;
            return true;
        case PreviewShadowSubmission::Failed:
            break;
    }
    return false;
}

bool PreviewGpuGeneration::acceptStage(rhi::RasterStatus status, PreparationStage next) noexcept
{
    if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
    {
        return false;
    }
    mStage = next;
    return true;
}

bool PreviewGpuGeneration::prepareResources(rhi::SurfaceHandle surface, QString& outError) noexcept
{
    switch (mStage)
    {
        case PreparationStage::Renderer:
            return prepareRenderer();
        case PreparationStage::Views:
            return prepareViews();
        case PreparationStage::Materials:
            return prepareMaterials();
        case PreparationStage::Assets:
            return prepareAssets(outError);
        case PreparationStage::Snapshot:
            return prepareSnapshot(surface, outError);
        case PreparationStage::Ready:
            return true;
    }
    return false;
}

bool PreviewGpuGeneration::prepareRenderer() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    renderer::Limits limits;
    limits.Views = renderer::SHADOW_REGION_CAPACITY * 2 + 8;
    // Version 5 (import profile) scenes: every mesh, object and material version.
    limits.Meshes = static_cast<uint32>(PREVIEW_MESH_CAPACITY);
    limits.Objects = static_cast<uint32>(MAX_PREVIEW_OBJECTS);
    limits.Materials = static_cast<uint32>(PREVIEW_MATERIAL_CAPACITY) * MATERIAL_VERSIONS_PER_SLOT;
    limits.MaterialPrograms = 4; // ludus-style: magic-number headroom for rigid, wind, and debug programs
    limits.Snapshots = 8;
    limits.HostBytes = usize{128} * 1024 * 1024;
    return acceptStage(Renderer.Initialize(Device,
                                           Shaders.Get(PreviewShaderProgram::Flat, PreviewShaderStage::Vertex),
                                           Shaders.Get(PreviewShaderProgram::Flat, PreviewShaderStage::Fragment),
                                           limits),
                       PreparationStage::Views);
#else
    return false;
#endif
}

bool PreviewGpuGeneration::prepareViews() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const rhi::RasterStatus status = Renderer.Poll();
    if (status == rhi::RasterStatus::Ready && mIsGridInitialized == false)
    {
        // Optional: without the analytic grid shaders, or when the program cannot take them, the
        // viewport keeps the ribbon grid, so a refusal here is not a failure of the generation.
        static_cast<void>(
            Renderer.InitializeGrid(Shaders.Get(PreviewShaderProgram::Grid, PreviewShaderStage::Vertex),
                                    Shaders.Get(PreviewShaderProgram::Grid, PreviewShaderStage::Fragment)));
        mIsGridInitialized = true;
    }
    return status == rhi::RasterStatus::Pending ||
           (status == rhi::RasterStatus::Ready &&
            acceptStage(
                Renderer.InitializeViews(Shaders.Get(PreviewShaderProgram::Composite, PreviewShaderStage::Vertex),
                                         Shaders.Get(PreviewShaderProgram::Composite, PreviewShaderStage::Fragment)),
                PreparationStage::Materials));
#else
    return false;
#endif
}

bool PreviewGpuGeneration::prepareMaterials() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const rhi::RasterStatus status = Renderer.PollViews();
    if (status == rhi::RasterStatus::Ready)
    {
        if (mIsLightingInitialized == false)
        {
            const rhi::RasterStatus lighting =
                Renderer.InitializeLighting(Shaders.Get(PreviewShaderProgram::Output, PreviewShaderStage::Vertex),
                                            Shaders.Get(PreviewShaderProgram::Output, PreviewShaderStage::Fragment),
                                            Shaders.Get(PreviewShaderProgram::Shadow, PreviewShaderStage::Fragment));
            if (IsAccepted(lighting) == false)
            {
                return false;
            }
            mIsLightingInitialized = true;
        }
        const rhi::RasterStatus lighting = Renderer.PollLighting();
        if (lighting == rhi::RasterStatus::Pending)
        {
            return true;
        }
        if (lighting != rhi::RasterStatus::Ready)
        {
            return false;
        }
        if (shouldUseAuthoredLighting() == true && isDebugView() == true)
        {
            return acceptStage(
                Renderer.PrewarmLitProgram(
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredDebug, PreviewShaderStage::Vertex),
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredDebug, PreviewShaderStage::Fragment),
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredDebugShadow, PreviewShaderStage::Fragment),
                    mProgram,
                    nullptr,
                    getDebugFillMode()),
                PreparationStage::Assets);
        }
        if (shouldUseAuthoredLighting() == true)
        {
            const PreviewShaderProgram program = Shading == PreviewShading::ClearCoatTrial
                                                     ? PreviewShaderProgram::ClusteredClearCoatTrial
                                                     : PreviewShaderProgram::ClusteredAuthored;
            const rhi::RasterStatus prewarmed = Renderer.PrewarmLitProgram(
                Shaders.Get(program, PreviewShaderStage::Vertex),
                Shaders.Get(program, PreviewShaderStage::Fragment),
                Shaders.Get(PreviewShaderProgram::ClusteredAuthoredShadow, PreviewShaderStage::Fragment),
                mProgram);
            if (IsAccepted(prewarmed) == false)
            {
                return false;
            }
            if (hasBendingFoliage() == true && Shading != PreviewShading::ClearCoatTrial)
            {
                const rhi::RasterStatus windPrewarmed = Renderer.PrewarmLitProgram(
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredFoliageWind, PreviewShaderStage::Vertex),
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredFoliageWind, PreviewShaderStage::Fragment),
                    Shaders.Get(PreviewShaderProgram::ClusteredAuthoredFoliageWindShadow, PreviewShaderStage::Fragment),
                    mFoliageWindProgram);
                if (IsAccepted(windPrewarmed) == false)
                {
                    return false;
                }
                mHasFoliageWindProgram = true;
            }
            return acceptStage(prewarmed, PreparationStage::Assets);
        }
        if (shouldUseUnlitDebugView() == true)
        {
            return acceptStage(Renderer.PrewarmLitProgram(
                                   Shaders.Get(PreviewShaderProgram::LitDebug, PreviewShaderStage::Vertex),
                                   Shaders.Get(PreviewShaderProgram::LitDebug, PreviewShaderStage::Fragment),
                                   Shaders.Get(PreviewShaderProgram::LitDebugShadow, PreviewShaderStage::Fragment),
                                   mProgram,
                                   nullptr,
                                   getDebugFillMode()),
                               PreparationStage::Assets);
        }
        const rhi::RasterStatus prewarmed =
            shouldUseLitMaterials() == true
                ? Renderer.PrewarmLitProgram(Shaders.Get(PreviewShaderProgram::Lit, PreviewShaderStage::Vertex),
                                             Shaders.Get(PreviewShaderProgram::Lit, PreviewShaderStage::Fragment),
                                             Shaders.Get(PreviewShaderProgram::LitShadow, PreviewShaderStage::Fragment),
                                             mProgram)
                : Renderer.PrewarmMaterialProgram(
                      Shaders.Get(PreviewShaderProgram::Material, PreviewShaderStage::Vertex),
                      Shaders.Get(PreviewShaderProgram::Material, PreviewShaderStage::Fragment),
                      mProgram);
        if (IsAccepted(prewarmed) == false)
        {
            return false;
        }
        if (shouldUseLitMaterials() == false && hasBendingFoliage() == true)
        {
            const rhi::RasterStatus windPrewarmed = Renderer.PrewarmMaterialProgram(
                Shaders.Get(PreviewShaderProgram::MaterialFoliageWind, PreviewShaderStage::Vertex),
                Shaders.Get(PreviewShaderProgram::MaterialFoliageWind, PreviewShaderStage::Fragment),
                mFoliageWindProgram);
            if (IsAccepted(windPrewarmed) == false)
            {
                return false;
            }
            mHasFoliageWindProgram = true;
        }
        return acceptStage(prewarmed, PreparationStage::Assets);
    }
    return status == rhi::RasterStatus::Pending ||
           (status == rhi::RasterStatus::Ready &&
            acceptStage(Renderer.PrewarmMaterialProgram(
                            Shaders.Get(PreviewShaderProgram::Material, PreviewShaderStage::Vertex),
                            Shaders.Get(PreviewShaderProgram::Material, PreviewShaderStage::Fragment),
                            mProgram),
                        PreparationStage::Assets));
#else
    return false;
#endif
}

bool PreviewGpuGeneration::enableReferenceRendering(QString& outError) noexcept
{
    for (const PreviewSurface& surface : Source.Surfaces)
    {
        if (surface.CliffRepeatMetres > 0)
        {
            outError =
                QStringLiteral("Cliff projection requires Raster. Set Cliff repeat to zero for reference rendering.");
            return false;
        }
    }
    if (HasTerrainLayers(Source) == true)
    {
        outError = QStringLiteral("Layered terrain requires Raster. Turn off Layered materials on the Terrain for "
                                  "reference rendering.");
        return false;
    }
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if ((shouldUseAuthoredLighting() == false && Source.GroomOrNull == nullptr) || Shading != PreviewShading::Lit)
    {
        outError = QStringLiteral("Reference capture needs a lit scene: add a light or an emissive surface.");
        return false;
    }
    // Must precede every mesh and material version, so RT1 retains their CPU copies.
    const rhi::RasterStatus status =
        mReference.Options.Traversal == graphics::renderer::ReferenceTraversal::GpuCompute
            ? Renderer.EnableReferenceRendering(mReference.TraceShader, mReference.ReduceShader, mReference.Options)
            : Renderer.EnableReferenceRendering(mReference.QueryShader, mReference.Options);
    if (status != rhi::RasterStatus::Ready)
    {
        outError = QStringLiteral("Reference rendering could not be enabled on this device (status %1).")
                       .arg(static_cast<uint32>(status));
        return false;
    }
    return true;
#else
    static_cast<void>(outError);
    return false;
#endif
}

bool PreviewGpuGeneration::prepareAssets(QString& outError) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const rhi::RasterStatus programStatus = Renderer.GetStatus(mProgram);
    if (programStatus == rhi::RasterStatus::Pending)
    {
        return true;
    }
    if (programStatus != rhi::RasterStatus::Ready)
    {
        return false;
    }
    if (mHasFoliageWindProgram == true)
    {
        const rhi::RasterStatus windProgramStatus = Renderer.GetStatus(mFoliageWindProgram);
        if (windProgramStatus == rhi::RasterStatus::Pending)
        {
            return true;
        }
        if (windProgramStatus != rhi::RasterStatus::Ready)
        {
            return false;
        }
    }
    if (mAreAssetsCreated == false)
    {
        if (IsReference == true && enableReferenceRendering(outError) == false)
        {
            return false;
        }
        for (int32 i = 0; i < Source.Meshes.size(); ++i)
        {
            const PreviewMesh& mesh = Source.Meshes[i];
            renderer::MeshDescription description;
            if (Source.Lit == true)
            {
                const resources::SceneMesh& source = Source.Definition->Meshes[static_cast<usize>(i)];
                const usize vertexCount = source.Positions.GetSize();
                // Both chart expansion and realtime upload read one normal and UV per vertex.
                if (source.Normals.GetSize() != vertexCount || source.Texcoords.GetSize() != vertexCount ||
                    (source.Tangents.IsEmpty() == false && source.Tangents.GetSize() != vertexCount))
                {
                    outError = QStringLiteral("Mesh %1 has vertex attributes that do not match its %2 positions. "
                                              "Reimport the mesh with one normal and UV per vertex.")
                                   .arg(i + 1)
                                   .arg(vertexCount);
                    return false;
                }
                description.Positions = source.Positions.GetData();
                description.VertexCount = vertexCount;
                description.Indices = source.Indices.GetData();
                description.IndexCount = source.Indices.GetSize();
                description.Texcoords = source.Texcoords.GetData();
                description.Normals = source.Normals.GetData();
                // Cooked v6 tangent frames; vertices without one (W = 0) use the UV-derived frame.
                description.Tangents = {source.Tangents.GetData(), source.Tangents.GetSize()};
                if (shouldBakeLighting() == true)
                {
                    TriangleVertices bakeVertices;
                    renderer::MeshDescription chartMesh = description;
                    if (BuildTriangleMesh(false, bakeVertices, chartMesh) == true &&
                        IsAccepted(Renderer.CreateMesh(chartMesh, mMeshes[i])) == true)
                    {
                        continue;
                    }
                    mBakeFailure = QStringLiteral("Could not prepare bake chart geometry. Using realtime lighting. "
                                                  "Split large meshes or clear Bake always-on lighting in Properties.");
                }
            }
            // CreateMesh copies normals and indices, so derived storage only lives for this call.
            QVector<math::Vector3> derivedNormals;
            QVector<uint32> referenceIndices;
            if (Source.Lit == true && IsReference == true)
            {
                referenceIndices = CollectNondegenerateIndices(Source.Definition->Meshes[static_cast<usize>(i)]);
                description.Indices = referenceIndices.constData();
                description.IndexCount = static_cast<usize>(referenceIndices.size());
            }
            if (Source.Lit == false)
            {
                description.Positions = mesh.Positions.constData();
                description.VertexCount = static_cast<usize>(mesh.Positions.size());
                description.Indices = mesh.Indices.constData();
                description.IndexCount = static_cast<usize>(mesh.Indices.size());
                description.Texcoords = mesh.Uvs.constData();
                description.Normals = mesh.Normals.isEmpty() == true ? nullptr : mesh.Normals.constData();
                if (description.Normals == nullptr && shouldUseUnlitDebugView() == true)
                {
                    derivedNormals = ComputePreviewMeshNormals(mesh);
                    description.Normals = derivedNormals.constData();
                }
            }
            TriangleVertices wireVertices;
            if (Shading == PreviewShading::OpaqueWireframe &&
                BuildTriangleMesh(true, wireVertices, description) == false)
            {
                outError = QStringLiteral("Could not prepare %1 triangle corners for Opaque Wireframe on mesh %2. "
                                          "Check the mesh indices or switch to Solid to reduce memory use.")
                               .arg(description.IndexCount)
                               .arg(i + 1);
                return false;
            }
            const rhi::RasterStatus meshStatus = Renderer.CreateMesh(description, mMeshes[i]);
            if (IsAccepted(meshStatus) == false)
            {
                outError = DescribeUploadFailure(
                    Device,
                    QStringLiteral("mesh %1 (%2 vertices)").arg(i + 1).arg(description.VertexCount),
                    meshStatus);
                return false;
            }
        }
        for (int32 i = 0; i < Source.Textures.size(); ++i)
        {
            const QImage& image = Source.Textures[i].Pixels;
            // Surface maps are linear data; colour textures decode sRGB.
            const rhi::RasterFormat format =
                Source.Textures[i].IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb;
            const bool isTerrainAtlas = IsTerrainAtlas(Source, i);
            const rhi::RasterStatus textureStatus =
                isTerrainAtlas == true
                    ? CreateTerrainAtlas(Device, image, format, Textures[i])
                    : rhi::CreateTexture(Device,
                                         {
                                             .Width = static_cast<uint32>(image.width()),
                                             .Height = static_cast<uint32>(image.height()),
                                             .Format = format,
                                             .RetainCpuContent = IsReference,
                                         },
                                         {
                                             .Bytes = {image.constBits(), static_cast<usize>(image.sizeInBytes())},
                                             .RowPitch = static_cast<usize>(image.bytesPerLine()),
                                         },
                                         Textures[i]);
            if (IsAccepted(textureStatus) == false)
            {
                outError = DescribeUploadFailure(
                    Device,
                    QStringLiteral("texture %1 (%2 × %3)").arg(i + 1).arg(image.width()).arg(image.height()),
                    textureStatus);
                return false;
            }
        }
        mAreAssetsCreated = true;
    }
    for (int32 i = 0; i < Source.Meshes.size(); ++i)
    {
        const rhi::RasterStatus status = Renderer.GetStatus(mMeshes[i]);
        if (IsAccepted(status) == false)
        {
            return false;
        }
        if (status == rhi::RasterStatus::Pending)
        {
            return true;
        }
    }
    for (int32 i = 0; i < Source.Textures.size(); ++i)
    {
        const rhi::RasterStatus status = rhi::GetStatus(Device, Textures[i]);
        if (IsAccepted(status) == false)
        {
            return false;
        }
        if (status == rhi::RasterStatus::Pending)
        {
            return true;
        }
    }
    if (shouldUseAuthoredLighting() == true)
    {
        mStage = PreparationStage::Snapshot;
        return true;
    }
    if (shouldUseUnlitDebugView() == true)
    {
        if (createUnlitDebugMaterials() == false)
        {
            return false;
        }
        mStage = PreparationStage::Snapshot;
        return true;
    }
    for (int32 i = 0; i < Source.Surfaces.size(); ++i)
    {
        const PreviewSurface& surface = Source.Surfaces[i];
        renderer::MaterialDescription description;
        if (surface.Texture >= 0)
        {
            description.Texture = Textures[surface.Texture];
        }
        description.Tint = surface.Tint;
        if (surface.IsAlphaMasked == true)
        {
            description.Alpha = renderer::MaterialAlpha::Masked;
            description.AlphaCutoff = surface.AlphaCutoff;
        }
        if (Shading == PreviewShading::Solid)
        {
            // Solid shading samples no texture, so masked surfaces draw fully covered.
            description.Texture = {};
            description.Tint = {.6F, .6F, .6F, 1};
            description.Alpha = renderer::MaterialAlpha::Opaque;
        }
        description.Sampler.Filter = rhi::RasterFilter::Linear;
        description.Sampler.U = description.Sampler.V =
            surface.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        renderer::LitMaterialDescription lit;
        lit.Surface = description;
        lit.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
        lit.Surface.Sampler.U = lit.Surface.Sampler.V =
            surface.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        lit.Metallic = surface.Metallic;
        lit.Roughness = surface.Roughness;
        lit.Scattering = surface.Scattering;
        lit.Program = surface.Program;
        lit.Emission = surface.Emission;
        renderer::DirectLight previewLight;
        if (Shading == PreviewShading::Solid)
        {
            // Explicit editor visualization; these values never enter the World.
            previewLight.SourceId = 1;
            previewLight.Intensity = 3;
            previewLight.Direction = {.4F, -.8F, -.5F};
            lit.Lights = &previewLight;
            lit.LightCount = 1;
            lit.Scattering = {};
            lit.Metallic = 0;
            lit.Roughness = 1;
            lit.Emission = {};
            // Hemispheric ambient: faces that look up are brighter than faces that look down, which keeps the
            // sphere-averaged ambient at the previous constant 0.5 while the form reads.
            lit.EnvironmentIrradiance = {SOLID_SKY_IRRADIANCE, SOLID_SKY_IRRADIANCE, SOLID_SKY_IRRADIANCE};
            lit.EnvironmentGroundScale = SOLID_GROUND_SCALE;
        }
        if (surface.HasUnresolvedMaterial == true)
        {
            description.Tint = UNRESOLVED_MATERIAL_TINT;
            SetUnresolvedMaterialDiagnostic(lit);
        }
        renderer::LightSelection selection;
        if (IsAccepted(shouldUseLitMaterials() == true
                           ? Renderer.CreateLitMaterial(mProgram, lit, mMaterials[i], selection)
                           : Renderer.CreateMaterial(mProgram, description, mMaterials[i])) == false)
        {
            return false;
        }
        if (mHasFoliageWindProgram == true && shouldUseLitMaterials() == false &&
            IsAccepted(Renderer.CreateMaterial(mFoliageWindProgram, description, mFoliageWindMaterials[i])) == false)
        {
            return false;
        }
    }
    mStage = PreparationStage::Snapshot;
    return true;
#else
    static_cast<void>(outError);
    return false;
#endif
}

bool PreviewGpuGeneration::createUnlitDebugMaterials() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    // One material per authored surface plus a default for untextured objects. No lights are
    // invented: unlit Worlds have none, so Light count truthfully shows black.
    for (int32 i = 0; i <= Source.Surfaces.size(); ++i)
    {
        renderer::LitMaterialDescription material;
        if (i < Source.Surfaces.size())
        {
            const PreviewSurface& surface = Source.Surfaces[i];
            if (surface.Texture >= 0)
            {
                material.Surface.Texture = Textures[surface.Texture];
            }
            material.Surface.Sampler.U = material.Surface.Sampler.V =
                surface.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
            material.Metallic = surface.Metallic;
            material.Roughness = math::Clamp(surface.Roughness, MINIMUM_LIT_ROUGHNESS, 1.0F);
        }
        material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
        material.DebugView = GetMaterialDebugView(Shading);
        renderer::LightSelection selection;
        if (IsAccepted(Renderer.CreateLitMaterial(mProgram, material, mMaterials[i], selection)) == false)
        {
            return false;
        }
    }
    return true;
#else
    return false;
#endif
}

bool PreviewGpuGeneration::prepareSnapshot(rhi::SurfaceHandle surface, QString& outError) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (shouldUseAuthoredLighting() == true)
    {
        return prepareLighting(surface, outError);
    }
    if (ShouldDrawSprites() == true)
    {
        const rhi::RasterStatus sprites = Sprites.Prepare(Device, Source.Sprites);
        if (sprites == rhi::RasterStatus::Pending)
        {
            return true;
        }
        if (sprites == rhi::RasterStatus::Unsupported)
        {
            // This device's raster profile has no sprite pass; the objects keep their meshes.
            CanDrawSprites = false;
        }
        else if (sprites != rhi::RasterStatus::Ready)
        {
            outError = QStringLiteral("The GPU could not upload the World's sprite atlas.");
            return false;
        }
    }
    Array<renderer::SceneItem> items;
    rhi::RasterStatus status = makeUnlitItems(items);
    if (status == rhi::RasterStatus::Pending)
    {
        return true;
    }
    // Items share the draws' indices, so sprite objects are dropped only from the snapshot drawn under the sprites.
    usize itemCount = 0;
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        if (ShouldDrawSprites() == false || getDraw(i).IsSprite == false)
        {
            items[itemCount] = items[i];
            ++itemCount;
        }
    }
    status =
        status == rhi::RasterStatus::Ready ? Renderer.CreateSnapshot(items.GetData(), itemCount, mSnapshot) : status;
    if (IsAccepted(status) == false)
    {
        return false;
    }
    mStage = PreparationStage::Ready;
    return true;
#else
    static_cast<void>(surface);
    static_cast<void>(outError);
    return false;
#endif
}

rhi::RasterStatus PreviewGpuGeneration::makeUnlitItems(Array<renderer::SceneItem>& outItems) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const usize itemCount = getDrawCount();
    Array<renderer::SceneItem> items;
    if (items.TryResize(itemCount) == false)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    for (usize i = 0; i < itemCount; ++i)
    {
        const PreviewObject& object = getDraw(i);
        renderer::SceneItem& item = items[i];
        item.FoliageOrNull = object.FoliageOrNull;
        item.FoliageWind = object.FoliageWind;
        item.Geometry = mMeshes[object.Mesh];
        item.Transform = object.Transform;
        item.Material.Color = Shading == PreviewShading::Solid ? math::Vector4{1, 1, 1, 1} : object.Tint;
        item.SourceId = static_cast<uint64>(i) + 1;
        const bool isDebugView = shouldUseUnlitDebugView();
        if (Source.Lit == true || object.Texture >= 0 || isDebugView == true)
        {
            // Debug views need a lit material on every object; untextured ones share the default slot.
            const int32 slot = object.Surface >= 0 ? object.Surface : getDefaultDebugMaterial();
            const renderer::MaterialVersion selected =
                mHasFoliageWindProgram == true && shouldUseLitMaterials() == false && isBendingFoliage(object) == true
                    ? mFoliageWindMaterials[slot]
                    : mMaterials[slot];
            const rhi::RasterStatus status = Renderer.GetStatus(selected);
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            item.Surface = selected;
            if (isDebugView == true)
            {
                item.Material.Color = {1, 1, 1, 1};
            }
        }
    }
    outItems = Move(items);
    return rhi::RasterStatus::Ready;
#else
    static_cast<void>(outItems);
    return rhi::RasterStatus::Unsupported;
#endif
}

rhi::RasterStatus PreviewGpuGeneration::PoseObjects(uint64 revision,
                                                    const QHash<QString, math::Affine3>& transforms,
                                                    const QSet<QString>& hiddenObjects) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    LUDUS_ASSERT(IsPrepared() == true);
    if (mPoseRevision == revision && mPoseBakePublication == mBakePublication)
    {
        return rhi::RasterStatus::Ready;
    }
    if (transforms.isEmpty() == false || hiddenObjects.isEmpty() == false)
    {
        const bool isLit = shouldUseAuthoredLighting();
        const bool hasBake = isLit == true && mPublishedBake.Source.isNull() == false;
        const BorrowedView<const renderer::MaterialVersion> materials =
            hasBake == true ? mPublishedBake.Materials.AsView()
                            : BorrowedView<const renderer::MaterialVersion>{mMaterials.GetData(), mMaterials.GetSize()};
        Array<renderer::SceneItem> items;
        rhi::RasterStatus status = isLit == true ? makeLitItems(materials, hasBake, items) : makeUnlitItems(items);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        usize shownCount = 0;
        for (usize i = 0; i < items.GetSize(); ++i)
        {
            const QString& id = getDraw(i).Id;
            if (hiddenObjects.contains(id) == true)
            {
                continue;
            }
            renderer::SceneItem item = items[i];
            const QHash<QString, math::Affine3>::const_iterator pose = transforms.constFind(id);
            if (pose != transforms.cend() && *pose != item.Transform)
            {
                item.Transform = *pose;
                if (hasBake == true)
                {
                    // A chart is baked for one pose, so a moved object takes its realtime material.
                    item.Surface = mMaterials[mLightingMaterialOwners[i]];
                    item.BakeSceneRevision = 0;
                    item.BakeDependencyRevision = 0;
                }
            }
            items[shownCount] = item;
            ++shownCount;
        }
        status = mHasPose == true ? Renderer.ReplaceSnapshot(items.GetData(), shownCount, mPosedSnapshot)
                                  : Renderer.CreateSnapshot(items.GetData(), shownCount, mPosedSnapshot);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        mHasPose = true;
    }
    else if (mHasPose == true)
    {
        static_cast<void>(Renderer.Release(mPosedSnapshot));
        mHasPose = false;
    }
    mPoseRevision = revision;
    mPoseBakePublication = mBakePublication;
    return rhi::RasterStatus::Ready;
#else
    static_cast<void>(revision);
    static_cast<void>(transforms);
    static_cast<void>(hiddenObjects);
    return rhi::RasterStatus::Unsupported;
#endif
}

bool PreviewGpuGeneration::shouldBakeLighting() const noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW) && !defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    return IsReference == false && IsPreviewRasterComparison(Shading) == true && Source.Lit == true &&
           Source.Definition != nullptr && Source.Definition->Objects.IsEmpty() == false &&
           Source.AlwaysOnLightIds.isEmpty() == false && mBakeFailure.isEmpty() == true;
#else
    return false;
#endif
}

const WorldSurfaceBake* PreviewGpuGeneration::GetPublishedBakeOrNull() const noexcept
{
    return mPublishedBake.Source.data();
}

usize PreviewGpuGeneration::GetPublishedProbeReceiverDraws() const noexcept
{
    return mPublishedBake.ProbeReceiverDraws;
}

QString PreviewGpuGeneration::DescribeBake() const
{
    if (mBakeFailure.isEmpty() == false)
    {
        return mBakeFailure;
    }
    if (mWorkerBakeFailure.isEmpty() == false)
    {
        return mWorkerBakeFailure;
    }
    if (mPublishedBake.Source.isNull() == false)
    {
        QString description = rhi::IsNull(mPublishedBake.ProbeVolume.Texture) == false
                                  ? QStringLiteral("always-on lighting and probe GI baked")
                                  : QStringLiteral("always-on lighting baked");
        if (mPublishedBake.Source->Mode == WorldSurfaceBakeMode::BounceOnlyCorners)
        {
            description += QStringLiteral(" (bounce only, direct lighting live)");
        }
        else if (mPublishedBake.Source->Mode == WorldSurfaceBakeMode::Corners)
        {
            description += QStringLiteral(" (corner charts)");
        }
        return description;
    }
    if (shouldBakeLighting() == true)
    {
        return QStringLiteral("baking always-on lighting…");
    }
    if (mProbeGrid.Counts[0] != 0 && Source.AlwaysOnLightIds.isEmpty() == true)
    {
        return QStringLiteral("Probe GI needs an always-on baked light. Opt in to baking in its Properties.");
    }
    return QStringLiteral("direct lighting");
}

bool PreviewGpuGeneration::SetProbeGrid(const renderer::GiProbeGrid& grid) noexcept
{
    if (preview_lighting::AreProbeGridsEqual(mProbeGrid, grid) == true)
    {
        return false;
    }
    if (mPublishedBake.Source.isNull() == false)
    {
        ++mBakePublication;
    }
    discardBake(mBakeCandidate);
    discardBake(mPublishedBake);
    mProbeGrid = grid;
    mSurfaceBake.clear();
    mBakeFailure.clear();
    mWorkerBakeFailure.clear();
    return true;
}

void PreviewGpuGeneration::SetSurfaceBake(const QSharedPointer<const WorldSurfaceBake>& bake, const QString& failure)
{
    if (bake.isNull() == false && bake != mSurfaceBake)
    {
        discardBake(mBakeCandidate);
        if (mSurfaceBake.isNull() == false)
        {
            mBakeFailure.clear();
        }
        mSurfaceBake = bake;
    }
    mWorkerBakeFailure = failure;
}

void PreviewGpuGeneration::discardBake(BakeResources& inoutBake) noexcept
{
    if (inoutBake.Source.isNull() == false)
    {
        static_cast<void>(Renderer.Release(inoutBake.Snapshot));
    }
    for (renderer::MaterialVersion& material : inoutBake.Materials)
    {
        static_cast<void>(Renderer.Release(material));
    }
    for (renderer::BakedLighting& chart : inoutBake.Charts)
    {
        static_cast<void>(rhi::Destroy(Device, chart.Texture));
    }
    static_cast<void>(rhi::Destroy(Device, inoutBake.ProbeVolume.Texture));
    inoutBake = {};
}

rhi::RasterStatus PreviewGpuGeneration::prepareBake() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW) && !defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    if (mBakeCandidate.Charts.IsEmpty() == true)
    {
        if (mSurfaceBake.isNull() == true ||
            (mProbeGrid.Counts[0] != 0 && mSurfaceBake->ProbeAtlas.Pixels.isEmpty() == true))
        {
            return rhi::RasterStatus::Pending;
        }
        if (static_cast<usize>(mSurfaceBake->Charts.size()) != Source.Definition->Objects.GetSize())
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        if (mBakeCandidate.Charts.TryResize(Source.Definition->Objects.GetSize()) == false)
        {
            return rhi::RasterStatus::OutOfMemory;
        }
        if (mProbeGrid.Counts[0] != 0)
        {
            const WorldProbeAtlas& atlas = mSurfaceBake->ProbeAtlas;
            mBakeCandidate.ProbeVolume.Grid = mProbeGrid;
            mBakeCandidate.ProbeVolume.IrradianceScale = atlas.IrradianceScale;
            const rhi::RasterStatus uploaded = rhi::CreateTexture(
                Device,
                { .Width = atlas.Width, .Height = atlas.Height, .Format = rhi::RasterFormat::Rgba8Unorm },
                {{reinterpret_cast<const uint8*>(atlas.Pixels.constData()), static_cast<usize>(atlas.Pixels.size())},
                 usize{atlas.Width} * content::scene_format::TEXEL_BYTES},
                mBakeCandidate.ProbeVolume.Texture);
            if (IsAccepted(uploaded) == false)
            {
                return uploaded;
            }
        }
        for (usize i = 0; i < mBakeCandidate.Charts.GetSize(); ++i)
        {
            if (Lighting.Surfaces[i].ShouldExcludeFromBake == true)
            {
                if (rhi::IsNull(mBakeCandidate.ProbeVolume.Texture) == false)
                {
                    ++mBakeCandidate.ProbeReceiverDraws;
                }
                continue;
            }
            const WorldSurfaceChart& chart = mSurfaceBake->Charts.at(static_cast<qsizetype>(i));
            const resources::SceneObject& object = Source.Definition->Objects[i];
            renderer::BakedLighting& material = mBakeCandidate.Charts[i];
            material.Scale = chart.Scale;
            material.UvTransform = {1, 1, 0, 0};
            material.SourceId = object.SourceId;
            material.SceneRevision = Lighting.SceneRevision;
            material.DependencyRevision = Lighting.DependencyRevision;
            material.Transform = Source.Objects.at(static_cast<qsizetype>(i)).Transform;
            material.AreTriangleChartsEnabled = true;
            material.ShouldAddToEnvironment = true;
            const rhi::RasterStatus uploaded = rhi::CreateTexture(
                Device,
                { .Width = chart.Width, .Height = chart.Height, .Format = chart.Format },
                {{reinterpret_cast<const uint8*>(chart.Pixels.constData()), static_cast<usize>(chart.Pixels.size())},
                 chart.GetRowBytes()},
                material.Texture);
            if (IsAccepted(uploaded) == false)
            {
                return uploaded;
            }
        }
    }
    if (rhi::IsNull(mBakeCandidate.ProbeVolume.Texture) == false)
    {
        const rhi::RasterStatus status = rhi::GetStatus(Device, mBakeCandidate.ProbeVolume.Texture);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
    }
    for (const renderer::BakedLighting& chart : mBakeCandidate.Charts)
    {
        if (rhi::IsNull(chart.Texture) == true)
        {
            continue;
        }
        const rhi::RasterStatus status = rhi::GetStatus(Device, chart.Texture);
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
    }
    return rhi::RasterStatus::Ready;
#else
    return rhi::RasterStatus::Unsupported;
#endif
}

void PreviewGpuGeneration::advanceBake() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    if (shouldBakeLighting() == false || mSurfaceBake.isNull() == true || mSurfaceBake == mPublishedBake.Source)
    {
        return;
    }
    rhi::RasterStatus status = prepareBake();
    if (status == rhi::RasterStatus::Ready)
    {
        status = prepareBakedSnapshot();
    }
    if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
    {
        discardBake(mBakeCandidate);
        const QString action = mPublishedBake.Source.isNull() == true ? QStringLiteral("Using realtime lighting.")
                                                                      : QStringLiteral("Keeping the previous bake.");
        mBakeFailure = QStringLiteral("Always-on bake upload failed (%1). %2 "
                                      "Simplify the World geometry or clear the bake option in Properties.")
                           .arg(static_cast<uint32>(status))
                           .arg(action);
    }
#endif
}

rhi::RasterStatus PreviewGpuGeneration::prepareBakedSnapshot() noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const usize count = Source.Definition->Objects.GetSize();
    if (mBakeCandidate.Materials.IsEmpty() == true && mBakeCandidate.Materials.TryResize(count) == false)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    while (mBakeCandidate.MaterialCursor < count)
    {
        const usize index = mBakeCandidate.MaterialCursor;
        const rhi::RasterStatus status = createLightingMaterial(index, true, true, mBakeCandidate.Materials[index]);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        ++mBakeCandidate.MaterialCursor;
    }
    renderer::Snapshot replacement;
    const rhi::RasterStatus status = createLitSnapshot({mBakeCandidate.Materials.GetData(), count}, true, replacement);
    if (status == rhi::RasterStatus::Ready)
    {
        mBakeCandidate.Snapshot = replacement;
        mBakeCandidate.Source = mSurfaceBake;
        // CreateSnapshot pins the new materials. Existing prepared views keep
        // their snapshot pinned until the viewport switches to this generation.
        discardBake(mPublishedBake);
        mPublishedBake = Move(mBakeCandidate);
        mBakeCandidate = {};
        ++mBakePublication;
    }
    return status;
#else
    return rhi::RasterStatus::Unsupported;
#endif
}

usize PreviewGpuGeneration::getDrawCount() const noexcept
{
    return static_cast<usize>(Source.Objects.size()) + static_cast<usize>(Source.FoliageParts.size());
}

const PreviewObject& PreviewGpuGeneration::getDraw(usize index) const noexcept
{
    const qsizetype position = static_cast<qsizetype>(index);
    return position < Source.Objects.size() ? Source.Objects.at(position)
                                            : Source.FoliageParts.at(position - Source.Objects.size()).Draw;
}

bool PreviewGpuGeneration::isBendingFoliage(const PreviewObject& object) const noexcept
{
    return object.FoliageOrNull.Get() != nullptr && object.FoliageWind.IsAnchored == false &&
           object.FoliageWind.MaximumMainBendMetres > 0;
}

bool PreviewGpuGeneration::isBendingFoliageIndex(usize index) const noexcept
{
    return isBendingFoliage(getDraw(index));
}

bool PreviewGpuGeneration::hasBendingFoliage() const noexcept
{
    const usize count = getDrawCount();
    for (usize i = 0; i < count; ++i)
    {
        if (isBendingFoliageIndex(i) == true)
        {
            return true;
        }
    }
    return false;
}

#if defined(LUDUS_EDITOR_GPU_PREVIEW)
void PreviewGpuGeneration::describeFoliage(usize index, renderer::SceneItem& outItem) const noexcept
{
    const PreviewObject& part = getDraw(index);
    outItem.Geometry = mMeshes[part.Mesh];
    outItem.FoliageOrNull = part.FoliageOrNull;
    outItem.FoliageWind = part.FoliageWind;
    // Object IDs are hashes of entity keys; skip the one that happens to match, so the snapshot stays unique.
    outItem.SourceId = ~static_cast<uint64>(index);
    const Array<resources::SceneObject>& objects = Source.Definition->Objects;
    for (usize object = 0; object < objects.GetSize();)
    {
        const bool isTaken = objects[object].SourceId == outItem.SourceId;
        outItem.SourceId -= isTaken == true ? getDrawCount() : 0;
        object = isTaken == true ? 0 : object + 1;
    }
}
#endif

rhi::RasterStatus PreviewGpuGeneration::makeLitItems(BorrowedView<const renderer::MaterialVersion> materials,
                                                     bool shouldUseBake,
                                                     Array<renderer::SceneItem>& outItems) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    const usize objectCount = Source.Definition->Objects.GetSize();
    const usize count = getDrawCount();
    Array<renderer::SceneItem> items;
    if (items.TryResize(count) == false)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    for (usize i = 0; i < count; ++i)
    {
        // Bakes hold no plants, which keep their live materials.
        const renderer::MaterialVersion material = i >= objectCount        ? mMaterials[mLightingMaterialOwners[i]]
                                                   : shouldUseBake == true ? materials[i]
                                                                           : materials[mLightingMaterialOwners[i]];
        const rhi::RasterStatus ready = Renderer.GetStatus(material);
        if (ready != rhi::RasterStatus::Ready)
        {
            return ready;
        }
        renderer::SceneItem& item = items[i];
        item.Surface = material;
        item.Material.Color = {1, 1, 1, 1};
        if (i >= objectCount)
        {
            describeFoliage(i, item);
            continue;
        }
        const resources::SceneObject& source = Source.Definition->Objects[i];
        item.Geometry = mMeshes[source.Mesh];
        item.Transform = source.Transform;
        item.SourceId = source.SourceId;
        if (shouldUseBake == true)
        {
            item.BakeSceneRevision = Lighting.SceneRevision;
            item.BakeDependencyRevision = Lighting.DependencyRevision;
        }
    }
    outItems = Move(items);
    return rhi::RasterStatus::Ready;
#else
    static_cast<void>(materials);
    static_cast<void>(shouldUseBake);
    static_cast<void>(outItems);
    return rhi::RasterStatus::Unsupported;
#endif
}

rhi::RasterStatus PreviewGpuGeneration::createLitSnapshot(BorrowedView<const renderer::MaterialVersion> materials,
                                                          bool shouldUseBake,
                                                          renderer::Snapshot& outSnapshot) noexcept
{
    Array<renderer::SceneItem> items;
    const rhi::RasterStatus status = makeLitItems(materials, shouldUseBake, items);
    return status == rhi::RasterStatus::Ready ? Renderer.CreateSnapshot(items.GetData(), items.GetSize(), outSnapshot)
                                              : status;
}

rhi::RasterStatus PreviewGpuGeneration::createLightingMaterial(usize objectIndex,
                                                               bool hasShadows,
                                                               bool shouldUseBake,
                                                               renderer::MaterialVersion& outMaterial) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    PreviewGpuGeneration& resources = *this;
    // Plant surfaces follow the objects' and hold only what built-in plants use.
    const PreviewSurface& maps = resources.Source.Surfaces[getDraw(objectIndex).Surface];
    renderer::StaticLightingSurfaceDescription plantSurface;
    const bool isPlant = objectIndex >= resources.Lighting.Surfaces.GetSize();
    if (isPlant == true)
    {
        plantSurface.Texture = static_cast<uint32>(maps.Texture);
        plantSurface.Tint = maps.Tint;
        plantSurface.Metallic = maps.Metallic;
        plantSurface.Roughness = maps.Roughness;
        plantSurface.Alpha =
            maps.IsAlphaMasked == true ? renderer::MaterialAlpha::Masked : renderer::MaterialAlpha::Opaque;
        plantSurface.AlphaCutoff = maps.AlphaCutoff;
    }
    const renderer::StaticLightingSurfaceDescription& surface =
        isPlant == true ? plantSurface : resources.Lighting.Surfaces[objectIndex];
    renderer::LitMaterialDescription material;
    if (surface.Texture != content::scene_format::NO_TEXTURE)
    {
        material.Surface.Texture = resources.Textures[surface.Texture];
    }
    material.Surface.Tint = surface.Tint;
    material.Surface.UvTransform = surface.UvTransform;
    material.Surface.Alpha = surface.Alpha;
    material.Surface.AlphaCutoff = surface.AlphaCutoff;
    material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
    material.Surface.Sampler.U = material.Surface.Sampler.V =
        surface.ShouldRepeatTexture == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
    material.Metallic = surface.Metallic;
    material.Roughness = surface.Roughness;
    material.Scattering = surface.Scattering;
    material.Program = surface.Program;
    material.Emission = surface.Emission;
    material.IsEmissionTwoSided = surface.IsEmissionTwoSided;
    // Cooked v6 maps share the base texture's coordinates and sampler.
    if (maps.SurfaceTexture >= 0)
    {
        material.SurfaceMap = resources.Textures[maps.SurfaceTexture];
        material.NormalScale = maps.NormalScale;
        material.CliffRepeatMetres = maps.CliffRepeatMetres;
    }
    if (maps.EmissionTexture >= 0)
    {
        material.EmissionMap = resources.Textures[maps.EmissionTexture];
    }
    if (maps.TerrainControl >= 0)
    {
        const QImage& control = resources.Source.Textures[maps.TerrainControl].Pixels;
        if (content::scene_format::TryReadTerrainControl(
                {control.constBits(), static_cast<usize>(control.sizeInBytes())},
                static_cast<uint32>(control.width()),
                static_cast<uint32>(control.height()),
                material.TerrainDimensions) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        // The layers replace the baked colour, which stays the texture of views that cannot blend them.
        material.Surface.Texture = resources.Textures[maps.TerrainColorAtlas];
        material.SurfaceMap = resources.Textures[maps.TerrainSurfaceAtlas];
        material.TerrainControlMap = resources.Textures[maps.TerrainControl];
    }
    material.AreAuthoredInputsEnabled = true;
    material.Clusters = &resources.Lighting.Clusters;
    material.Lights = resources.Lighting.Lights.Lights;
    material.LightCount = resources.Lighting.Lights.Count;
    if (hasShadows == true && resources.Lighting.ShadowCount != 0)
    {
        material.Shadows = resources.Shadows;
    }
    material.DebugView = getDebugView();
    if (shouldUseBake == true)
    {
        if (surface.ShouldExcludeFromBake == true)
        {
            material.ProbeVolume = mBakeCandidate.ProbeVolume;
        }
        else
        {
            material.Bake = mBakeCandidate.Charts[objectIndex];
            if (mSurfaceBake->Mode != WorldSurfaceBakeMode::BounceOnlyCorners)
            {
                material.BakedDirectLightIds = {Source.AlwaysOnLightIds.constData(),
                                                static_cast<usize>(Source.AlwaysOnLightIds.size())};
            }
        }
    }
    if (resources.HasEnvironment == true)
    {
        material.EnvironmentOrNull = &resources.Environment;
    }
    else
    {
        const math::Vector3 radiance = resources.Source.Definition->Environment.Rgb;
        material.EnvironmentIrradiance = radiance * math::kPiF;
        material.EnvironmentRadiance = radiance;
    }
    if (maps.HasUnresolvedMaterial == true)
    {
        SetUnresolvedMaterialDiagnostic(material);
    }
    renderer::LightSelection report;
    const renderer::MaterialProgram selectedProgram =
        mHasFoliageWindProgram == true && isBendingFoliageIndex(objectIndex) == true ? mFoliageWindProgram : mProgram;
    return resources.Renderer.CreateLitMaterial(selectedProgram, material, outMaterial, report);
#else
    static_cast<void>(objectIndex);
    static_cast<void>(hasShadows);
    static_cast<void>(shouldUseBake);
    static_cast<void>(outMaterial);
    return rhi::RasterStatus::Unsupported;
#endif
}

bool PreviewGpuGeneration::prepareLighting(rhi::SurfaceHandle surface, QString& outError) noexcept
{
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    PreviewGpuGeneration& resources = *this;
    const usize objectCount = resources.Source.Definition->Objects.GetSize();
    const usize count = getDrawCount();
    if (resources.LightingStage == PreviewLightingStage::Inputs)
    {
        // Only Lit and Light count, which counts shadowed contributions, read lights. The other debug views need
        // no lighting budget, and neither they nor a reference prepare casters or a shadow atlas.
        preview_lighting::InputsTarget target = preview_lighting::InputsTarget::Raster;
        if (IsReference == true)
        {
            target = preview_lighting::InputsTarget::Reference;
        }
        else if (isDebugView() == true && Shading != PreviewShading::LightCount)
        {
            target = preview_lighting::InputsTarget::Surfaces;
        }
        preview_lighting::InputsLimit limit = preview_lighting::InputsLimit::Emitter;
        const rhi::RasterStatus status =
            preview_lighting::BuildInputs(resources.Source, resources.LightingKey, resources.Lighting, target, &limit);
        if (status == rhi::RasterStatus::Unsupported && target == preview_lighting::InputsTarget::Reference)
        {
            outError = QStringLiteral("Reference capture needs resolved materials. Select a purple World surface "
                                      "and map its material before capturing.");
            return false;
        }
        if (status == rhi::RasterStatus::CapacityExceeded)
        {
            // Name the budget, so the reader knows what to reduce.
            switch (limit)
            {
                case preview_lighting::InputsLimit::Lights:
                    outError = QStringLiteral("The World's lights, counting one per planar emissive patch, exceed "
                                              "the built-in raster preview's %1 lights; no lights were dropped.")
                                   .arg(renderer::MAX_DIRECT_LIGHTS);
                    break;
                case preview_lighting::InputsLimit::ShadowFaces:
                    outError = QStringLiteral("The World's lights need more than the built-in raster preview's %1 "
                                              "shadow faces (six per point or area light); no lights were dropped.")
                                   .arg(renderer::SHADOW_REGION_CAPACITY);
                    break;
                case preview_lighting::InputsLimit::Emitter:
                    outError = QStringLiteral("An emissive surface has more triangles or more emitted power than the "
                                              "built-in raster preview represents; no lights were dropped.");
                    break;
            }
            return false;
        }
        if (status != rhi::RasterStatus::Ready)
        {
            outError = QStringLiteral("Authored lighting admission failed (%1); no lights were dropped.")
                           .arg(static_cast<uint32>(status));
            return false;
        }
        const resources::SceneEnvironment& environment = resources.Source.Definition->Environment;
        if (environment.Width != 0)
        {
            Array<math::Vector4> pixels;
            if (pixels.TryResize(environment.Pixels.GetSize()) == false)
            {
                return false;
            }
            for (usize i = 0; i < pixels.GetSize(); ++i)
            {
                const math::Vector3 rgb{environment.Pixels[i].X * environment.Rgb.X,
                                        environment.Pixels[i].Y * environment.Rgb.Y,
                                        environment.Pixels[i].Z * environment.Rgb.Z};
                pixels[i] = {rgb.X, rgb.Y, rgb.Z, 1};
            }
            renderer::EnvironmentDescription description;
            description.PixelsOrNull = pixels.GetData();
            description.Width = environment.Width;
            description.Height = environment.Height;
            description.FilterWidth = 64;
            description.FilterSamples = 16;
            description.CpuByteBudget = usize{256} * 1024 * 1024;
            if (IsAccepted(resources.Environment.Initialize(Device, description)) == false)
            {
                return false;
            }
            resources.HasEnvironment = true;
        }
        if (preview_lighting::BuildMaterialOwners(resources.Source, mLightingMaterialOwners) == false)
        {
            outError = QStringLiteral("Could not prepare viewport material bindings. Previous view retained.");
            return false;
        }
        // Reference transport traces its own visibility, and surface-only debug views show no lighting.
        resources.LightingStage = target != preview_lighting::InputsTarget::Raster ? PreviewLightingStage::Materials
                                                                                   : PreviewLightingStage::Casters;
    }
    if (resources.HasEnvironment == true)
    {
        const rhi::RasterStatus status = resources.Environment.GetStatus();
        if (status != rhi::RasterStatus::Ready)
        {
            return status == rhi::RasterStatus::Pending;
        }
    }
    if (resources.LightingStage == PreviewLightingStage::Casters)
    {
        while (resources.MaterialCursor < count)
        {
            const usize index = resources.MaterialCursor;
            if (mLightingMaterialOwners[index] == index &&
                IsAccepted(createLightingMaterial(index, false, false, resources.CasterMaterials[index])) == false)
            {
                return false;
            }
            ++resources.MaterialCursor;
        }
        Array<renderer::SceneItem> items;
        if (items.TryResize(count) == false)
        {
            return false;
        }
        for (usize i = 0; i < count; ++i)
        {
            const renderer::MaterialVersion material = resources.CasterMaterials[mLightingMaterialOwners[i]];
            const rhi::RasterStatus ready = resources.Renderer.GetStatus(material);
            if (ready != rhi::RasterStatus::Ready)
            {
                return ready == rhi::RasterStatus::Pending;
            }
            items[i].Surface = material;
            items[i].Material.Color = {1, 1, 1, 1};
            if (i >= objectCount)
            {
                describeFoliage(i, items[i]);
                continue;
            }
            const resources::SceneObject& source = resources.Source.Definition->Objects[i];
            items[i].Geometry = mMeshes[source.Mesh];
            items[i].Transform = source.Transform;
            items[i].SourceId = source.SourceId;
        }
        if (IsAccepted(resources.Renderer.CreateSnapshot(items.GetData(), count, resources.Casters)) == false)
        {
            return false;
        }
        resources.MaterialCursor = 0;
        resources.LightingStage = PreviewLightingStage::Shadows;
    }
    if (resources.LightingStage == PreviewLightingStage::Shadows)
    {
        if (resources.Lighting.ShadowCount == 0)
        {
            resources.LightingStage = PreviewLightingStage::Materials;
        }
        else
        {
            renderer::ShadowAtlasDescription description;
            description.Width = description.Height = preview_lighting::SHADOW_ATLAS_PIXELS;
            description.Regions = resources.Lighting.Shadows.GetData();
            description.Count = resources.Lighting.ShadowCount;
            if (mHasFoliageWindProgram == true &&
                resources.Source.FoliageWind.Mode == renderer::FoliageWindMode::Active)
            {
                description.FoliageWindOrNull = &resources.Source.FoliageWind;
                if (resources.Source.HasStartView == true)
                {
                    mShadowWindCameraPosition = {static_cast<float32>(resources.Source.StartView.EyeWorld.X),
                                                 static_cast<float32>(resources.Source.StartView.EyeWorld.Y),
                                                 static_cast<float32>(resources.Source.StartView.EyeWorld.Z)};
                }
                description.FoliageWindCameraPositionOrNull = &mShadowWindCameraPosition;
            }
            if (IsAccepted(resources.Renderer.PrepareShadowAtlas(resources.Casters, description, resources.Shadows)) ==
                false)
            {
                return false;
            }
            resources.LightingStage = PreviewLightingStage::Submission;
        }
    }
    if (resources.LightingStage == PreviewLightingStage::Submission)
    {
        const rhi::RasterStatus ready = resources.Renderer.GetStatus(resources.Shadows);
        if (ready != rhi::RasterStatus::Ready)
        {
            return ready == rhi::RasterStatus::Pending;
        }
#    if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        constexpr uint32 SHADOW_FRAME_EXTENT = 1;
        if (rhi::SetFrameTarget(Device,
                                surface,
                                {
                                    .Width = SHADOW_FRAME_EXTENT,
                                    .Height = SHADOW_FRAME_EXTENT,
                                    .ShouldPresentToSurface = false,
                                }) != rhi::DeviceStatus::Ready)
        {
            outError = QStringLiteral("The selected GPU backend cannot prepare shadows without presenting.");
            return false;
        }
#    endif
        if (advanceShadowStage(ShadowFrame.Submit(resources.Renderer, resources.Shadows, surface)) == false)
        {
            return false;
        }
        if (ShadowFrame.IsOpen() == true)
        {
            return true;
        }
    }
    if (resources.LightingStage == PreviewLightingStage::Materials)
    {
        if (resources.Lighting.ShadowCount != 0)
        {
            const rhi::RasterStatus status = ShadowFrame.GetProducerStatus();
            if (status != rhi::RasterStatus::Ready)
            {
                return status == rhi::RasterStatus::Pending;
            }
        }
        while (resources.MaterialCursor < count)
        {
            const usize index = resources.MaterialCursor;
            if (mLightingMaterialOwners[index] == index &&
                IsAccepted(createLightingMaterial(index, true, false, mMaterials[index])) == false)
            {
                return false;
            }
            ++resources.MaterialCursor;
        }
        const rhi::RasterStatus status = createLitSnapshot({mMaterials.GetData(), count}, false, mSnapshot);
        if (status != rhi::RasterStatus::Ready)
        {
            return status == rhi::RasterStatus::Pending;
        }
        resources.LightingStage = PreviewLightingStage::Ready;
    }
    mStage = PreparationStage::Ready;
    return true;
#else
    static_cast<void>(surface);
    static_cast<void>(outError);
    return false;
#endif
}

} // namespace ludus::editor
