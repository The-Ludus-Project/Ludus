#include "internal/bounded_field.h"
#include "internal/reference_coating.h"
#include "internal/reference_dielectric.h"
#include "internal/render_graph_ray_scene.h"
#include "internal/scene_material_validation.h"
#include "internal/scene_memory.h"
#include "internal/virtual_detector.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <ludus/content/voxel_format/luvox.h>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <bit>
#include <cstring>
#include <new>

// Source/BSDF representation follows the existing Renderer reference profile.
// This freezes data and a BVH only; authored shaders own all transport decisions.
namespace ludus::graphics::renderer::internal
{
namespace
{
using Status = rhi::RasterStatus;
constexpr usize CORNERS = 3;
constexpr float32 MAX_EMISSION = 10000;
constexpr float32 MIN_ROUGHNESS = 0.045F;
constexpr float32 MAX_NORMAL_SCALE = 8;
constexpr float32 POSITION_ROUNDING = 2e-6F;
// Bounds of the emitter triangles scene.Emitters[firstEmitter, end), all of positive area:
// a sphere around their vertex AABB centre and the cone of their geometric normals.
ReferenceEmitterBounds
ComputeEmitterBounds(const ReferenceSceneData& scene, usize firstEmitter, bool isEmissionTwoSided) noexcept
{
    ReferenceEmitterBounds bounds;
    bounds.IsEmissionTwoSided = isEmissionTwoSided;
    math::Aabb3 boxWorld = math::EmptyAabb3();
    math::Vector3 normalSumWorld = {0, 0, 0};
    for (usize i = firstEmitter; i < scene.Emitters.GetSize(); ++i)
    {
        const ReferenceTriangle& triangle = scene.Triangles[scene.Emitters[i]];
        for (const math::Vector3 positionWorld : triangle.Positions)
        {
            boxWorld = math::Merge(boxWorld, {positionWorld, positionWorld});
        }
        normalSumWorld = normalSumWorld + triangle.GeometricNormal * triangle.Area;
    }
    bounds.SphereWorld.Center = (boxWorld.Min + boxWorld.Max) * 0.5F;
    const bool hasAxis = math::TryNormalize(normalSumWorld, bounds.NormalAxisWorld) == math::MathStatus::Success;
    bounds.CosConeHalfAngle = hasAxis == true ? 1.F : -1.F;
    for (usize i = firstEmitter; i < scene.Emitters.GetSize(); ++i)
    {
        const ReferenceTriangle& triangle = scene.Triangles[scene.Emitters[i]];
        for (const math::Vector3 positionWorld : triangle.Positions)
        {
            bounds.SphereWorld.Radius =
                math::Max(bounds.SphereWorld.Radius, math::Length(positionWorld - bounds.SphereWorld.Center));
        }
        if (hasAxis == true)
        {
            bounds.CosConeHalfAngle = math::Max(
                math::Min(bounds.CosConeHalfAngle, math::Dot(triangle.GeometricNormal, bounds.NormalAxisWorld)),
                -1.F);
        }
    }
    if (hasAxis == false)
    {
        bounds.NormalAxisWorld = {0, 0, 1};
    }
    return bounds;
}
/// A distinct material texture of a frozen scene and its first float4 word in ReferenceJob::ShaderTexelWords.
struct FrozenTexture final
{
    rhi::TextureCpuContent Source;
    usize Word = 0;
    bool IsCopied = false;
};
/// Textures with the same rows freeze once; each material keeps its own format, so sRGB and linear reads may share.
bool AreTextureRowsEqual(const rhi::TextureCpuContent& first, const rhi::TextureCpuContent& second) noexcept
{
    return first.Bytes == second.Bytes && first.Width == second.Width && first.Height == second.Height &&
           first.RowPitch == second.RowPitch;
}
/// Index of texture's rows in frozenTextures, or its size when they are not frozen yet.
usize FindFrozenTexture(const Array<FrozenTexture>& frozenTextures, const rhi::TextureCpuContent& texture) noexcept
{
    usize index = 0;
    while (index < frozenTextures.GetSize() && AreTextureRowsEqual(frozenTextures[index].Source, texture) == false)
    {
        ++index;
    }
    return index;
}
bool TryAddSceneAllocation(usize count, usize stride, uint64& inoutBytes) noexcept
{
    uint64 bytes = 0;
    return TryMultiply(static_cast<uint64>(count), static_cast<uint64>(stride), bytes) == true &&
           TryAdd(inoutBytes, bytes, inoutBytes) == true;
}
SceneShaderMaterial SelectSceneMaterial(const SceneShaderMaterial& source, uint32 data) noexcept
{
    SceneShaderMaterial material = source;
    if ((data & ::ludus::content::render_graph_format::SCENE_DATA_MATERIALS) == 0)
    {
        material.BaseColor = {};
        material.Metallic = 0;
        material.Roughness = 1;
        material.ColorTexture = {};
        material.SurfaceTexture = {};
        material.IsAlphaMasked = false;
        material.CliffRepeatMetres = 0;
        material.CliffOriginWorld = {};
        material.TerrainControl = {};
        material.TerrainColorAtlas = {};
        material.TerrainSurfaceAtlas = {};
    }
    return material;
}
bool IsTextureValid(const rhi::TextureCpuContent& texture, bool isData) noexcept
{
    if (texture.Bytes == nullptr)
    {
        return texture.Size == 0 && texture.Width == 0 && texture.Height == 0 && texture.RowPitch == 0;
    }
    return texture.Width > 0 && texture.Height > 0 &&
           (texture.Format == rhi::RasterFormat::Rgba8Unorm ||
            (isData == false && texture.Format == rhi::RasterFormat::Rgba8Srgb)) &&
           uint64(texture.Width) * LUDUS_GRAPH_TEXTURE_CHANNELS <= texture.RowPitch &&
           texture.RowPitch <= texture.Size / texture.Height;
}
bool IsMaterialValid(const SceneShaderMaterial& material) noexcept
{
    return content::scene_format::IsMaterialScatteringValid(material.Scattering) == true &&
           (material.Scattering.Model != content::scene_format::MaterialModel::Program ||
            content::scene_format::IsMaterialProgramValid(material.Program) == true) &&
           internal::IsReferenceCoatingSupported(material.Scattering) == true &&
           internal::IsReferenceDielectricSupported(material.Scattering) == true &&
           (content::scene_format::RequiresZeroMetallic(material.Scattering.Model) == false ||
            material.Metallic == 0) &&
           material.HasError == false && ReferenceColor(material.BaseColor, 1) &&
           ReferenceColor(material.Emission, MAX_EMISSION) && math::IsFinite(material.Metallic) &&
           material.Metallic >= 0 && material.Metallic <= 1 && math::IsFinite(material.Roughness) &&
           material.Roughness >= MIN_ROUGHNESS && material.Roughness <= 1 && math::IsFinite(material.NormalScale) &&
           material.NormalScale >= 0 && material.NormalScale <= MAX_NORMAL_SCALE &&
           math::IsFinite(material.AlphaCutoff) == true && material.AlphaCutoff >= 0 && material.AlphaCutoff <= 1 &&
           (material.Sampler.Filter == rhi::RasterFilter::Nearest ||
            material.Sampler.Filter == rhi::RasterFilter::Linear) &&
           (material.Sampler.U == rhi::RasterAddress::Clamp || material.Sampler.U == rhi::RasterAddress::Repeat) &&
           (material.Sampler.V == rhi::RasterAddress::Clamp || material.Sampler.V == rhi::RasterAddress::Repeat) &&
           math::IsFinite(material.UvTransform) && IsTextureValid(material.ColorTexture, false) &&
           IsTextureValid(material.SurfaceTexture, true) && IsTextureValid(material.EmissionTexture, false);
}
/// Constant, opaque and non-emissive: everything a surface can evaluate without a triangle or a light proposal.
bool IsProceduralMaterialSupported(const SceneShaderMaterial& material) noexcept
{
    const bool hasEmission = material.Emission.X > 0 || material.Emission.Y > 0 || material.Emission.Z > 0;
    return material.IsAlphaMasked == false && material.ColorTexture.Bytes == nullptr &&
           material.SurfaceTexture.Bytes == nullptr && material.EmissionTexture.Bytes == nullptr &&
           (hasEmission == false || material.IsEmissionDisplayOnly == true);
}
enum class ProceduralMaterialIssue : uint8
{
    None,
    Missing,
    Unsupported,
};
/// The one constant material of an analytic surface or a field.
struct ProceduralMaterial final
{
    SceneShaderMaterial Material;
    uint32 Kind = LUDUS_SCENE_MATERIAL_KIND_DEFAULT;
};
/// Resolve a table entry to the material a surface without triangles draws: the neutral default without an assignment,
/// and the error material beside every issue.
ProceduralMaterialIssue ResolveProceduralMaterial(const Array<SceneShaderMaterial>& materials,
                                                  bool hasMaterials,
                                                  uint32 materialIndex,
                                                  ProceduralMaterial& outResolved,
                                                  SceneShaderDiagnostics& inoutDiagnostics) noexcept
{
    outResolved = {};
    if (hasMaterials == false || materialIndex == DEFAULT_SCENE_MATERIAL)
    {
        inoutDiagnostics.DefaultBindings += 1;
        return ProceduralMaterialIssue::None;
    }
    const bool isMissing = materialIndex >= materials.GetSize() || materials[materialIndex].HasError == true;
    if (isMissing == true || IsProceduralMaterialSupported(materials[materialIndex]) == false)
    {
        inoutDiagnostics.ErrorBindings += 1;
        outResolved.Material.BaseColor = {1, 0, 1};
        outResolved.Kind = LUDUS_SCENE_MATERIAL_KIND_ERROR;
        return isMissing == true ? ProceduralMaterialIssue::Missing : ProceduralMaterialIssue::Unsupported;
    }
    outResolved.Material = materials[materialIndex];
    outResolved.Kind = LUDUS_SCENE_MATERIAL_KIND_ASSIGNED;
    return ProceduralMaterialIssue::None;
}
/// Append a material entry without triangles for the source, so GetMaterial reads it by index.
void AppendProceduralSurface(const SceneShaderMaterial& material,
                             uint64 sourceId,
                             usize& inoutSurfaceIndex,
                             ReferenceJob& inoutJob) noexcept
{
    ReferenceSurfaceData& surface = inoutJob.FlatSurfaces[inoutSurfaceIndex];
    surface.Bsdf = {material.BaseColor,
                    material.Metallic,
                    material.Roughness,
                    content::scene_format::GetSurfaceReflectionScattering(material.Scattering)};
    surface.Program = material.Program;
    ReferenceInstance& instance = inoutJob.Scene.Instances[inoutSurfaceIndex++];
    instance.Surface = &surface;
    instance.SourceId = sourceId;
    instance.FirstTriangle = inoutJob.Scene.Triangles.GetSize();
}
constexpr usize NODE_LANES = LUDUS_VOXEL_LANES;

usize CountNodeWords(const VoxelAsset& asset) noexcept
{
    return (asset.GetNodes().GetSize() + NODE_LANES - 1) / NODE_LANES;
}

float32 PackIndex(uint32 value) noexcept
{
    return std::bit_cast<float32>(value);
}

// Store the inverse rows in cell units. The ray parameter stays in world metres under nonuniform scale.
// Surface indices address ordinary materials, but no voxel enters the mesh light proposal table.
// The detector's words follow the grids; its source is resolved from the caller's lights, whichever scene data the
// pass selects.
Status AppendVoxelDirectory(const RenderGraphSceneDescription& input,
                            const VirtualDetectorSource& detectorSource,
                            usize wordCount,
                            usize& inoutSurfaceIndex,
                            ReferenceJob& inoutJob) noexcept
{
    const BorrowedView<const VoxelInstance> grids = input.Inputs.Voxels;
    if (wordCount == 0)
    {
        return Status::Ready;
    }
    const VirtualDetector* detectorOrNull = input.Inputs.DetectorOrNull;
    Array<math::Vector4>& words = inoutJob.VoxelWords;
    if (words.TryResize(wordCount) == false)
    {
        return Status::OutOfMemory;
    }
    words[0] = {PackIndex(static_cast<uint32>(grids.GetSize())),
                PackIndex(static_cast<uint32>(input.Items.GetSize() + input.Inputs.AnalyticSurfaces.GetSize())),
                0,
                0};
    usize offset = 1 + grids.GetSize() * LUDUS_VOXEL_GRID_WORDS;
    for (usize i = 0; i < grids.GetSize(); ++i)
    {
        const VoxelInstance& grid = grids[i];
        math::Matrix3 normal;
        if (TryGetVoxelNormalMatrix(grid, normal) == false)
        {
            return Status::InvalidDescription;
        }
        const VoxelAsset& asset = *grid.AssetOrNull;
        const VoxelCoordinates size = asset.GetSize();
        const usize base = 1 + i * LUDUS_VOXEL_GRID_WORDS;
        for (usize axis = 0; axis < VOXEL_AXES; ++axis)
        {
            const math::Vector3 row = normal.Columns[axis] * static_cast<float32>(1 / asset.GetCellSize());
            if (math::IsFinite(row) == false)
            {
                return Status::InvalidDescription;
            }
            words[base + axis] = {row.X, row.Y, row.Z, 0};
        }
        const math::Vector3 origin = grid.ObjectToWorld.Translation;
        words[base + LUDUS_VOXEL_ORIGIN_WORD] = {origin.X,
                                                 origin.Y,
                                                 origin.Z,
                                                 PackIndex(static_cast<uint32>(inoutSurfaceIndex))};
        words[base + LUDUS_VOXEL_SIZE_WORD] = {PackIndex(size[0]),
                                               PackIndex(size[1]),
                                               PackIndex(size[2]),
                                               PackIndex(static_cast<uint32>(offset))};
        words[base + LUDUS_VOXEL_SOURCE_WORD] = {
            PackIndex(static_cast<uint32>(grid.SourceId)),
            PackIndex(static_cast<uint32>(grid.SourceId >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT)),
            0,
            0};
        for (usize node = 0; node < asset.GetNodes().GetSize(); node += NODE_LANES)
        {
            StaticArray<float32, NODE_LANES> packed{};
            for (usize lane = 0; lane < NODE_LANES && node + lane < asset.GetNodes().GetSize(); ++lane)
            {
                packed[lane] = PackIndex(asset.GetNodes()[node + lane]);
            }
            words[offset++] = std::bit_cast<math::Vector4>(packed);
        }
        for (const content::voxel::VoxelMaterial& material : asset.GetPalette())
        {
            constexpr float32 UNORM = content::voxel_format::UNORM_MAXIMUM;
            ReferenceSurfaceData& surface = inoutJob.FlatSurfaces[inoutSurfaceIndex];
            surface.Bsdf.BaseColor = {math::DecodeSrgb(static_cast<float32>(material.Red) / UNORM),
                                      math::DecodeSrgb(static_cast<float32>(material.Green) / UNORM),
                                      math::DecodeSrgb(static_cast<float32>(material.Blue) / UNORM)};
            surface.Bsdf.Roughness = math::Max(MIN_ROUGHNESS, static_cast<float32>(material.Roughness) / UNORM);
            surface.Bsdf.Metallic = static_cast<float32>(material.Metallic) / UNORM;
            surface.Emission = surface.Bsdf.BaseColor * material.EmissionNits;
            ReferenceInstance& instance = inoutJob.Scene.Instances[inoutSurfaceIndex++];
            instance.Surface = &surface;
            instance.SourceId = grid.SourceId;
            instance.FirstTriangle = inoutJob.Scene.Triangles.GetSize();
        }
    }
    if (detectorOrNull != nullptr)
    {
        static_assert(LUDUS_DETECTOR_DIRECTORY_COMPONENT == 2U);
        words[0].Z = PackIndex(static_cast<uint32>(offset));
        for (const math::Vector4& word : PackVirtualDetector(*detectorOrNull, detectorSource))
        {
            words[offset++] = word;
        }
    }
    return Status::Ready;
}

/// Append the scene's analytic surfaces, each with its own material entry after the mesh surfaces, so GetMaterial
/// reads it by index. No triangle, BVH leaf or scene bound is made for them.
Status AppendAnalyticSurfaces(const RenderGraphSceneDescription& input,
                              const Array<SceneShaderMaterial>& materials,
                              bool hasMaterials,
                              usize& inoutSurfaceIndex,
                              ReferenceJob& inoutJob,
                              SceneShaderDiagnostics& inoutDiagnostics) noexcept
{
    const auto report = [&inoutDiagnostics](AnalyticSurfaceError error, const AnalyticSurface& surface) noexcept {
        if (inoutDiagnostics.AnalyticError == AnalyticSurfaceError::None)
        {
            inoutDiagnostics.AnalyticError = error;
            inoutDiagnostics.ErrorSourceId = surface.SourceId;
            inoutDiagnostics.ErrorMaterial = surface.MaterialIndex;
        }
    };
    for (usize i = 0; i < input.Inputs.AnalyticSurfaces.GetSize(); ++i)
    {
        ReferenceAnalyticSurface admitted;
        admitted.Surface = input.Inputs.AnalyticSurfaces[i];
        const AnalyticSurface& analytic = admitted.Surface;
        const content::scene_format::PlanarMaskProblem maskProblem =
            analytic.Kind == AnalyticSurfaceKind::PlanarMask
                ? content::scene_format::FindPlanarMaskProblem(analytic.Mask)
                : content::scene_format::PlanarMaskProblem{};
        if (maskProblem.Error != PlanarMaskError::None)
        {
            report(AnalyticSurfaceError::Mask, analytic);
            inoutDiagnostics.MaskError = maskProblem.Error;
            inoutDiagnostics.ErrorOpening = maskProblem.Opening;
            return Status::InvalidDescription;
        }
        if (IsAnalyticSurfaceValid(analytic) == false ||
            math::TryNormalMatrix(analytic.ShapeToWorld, {}, admitted.NormalWorldMatrix) != math::MathStatus::Success)
        {
            report(AnalyticSurfaceError::Shape, analytic);
            return Status::InvalidDescription;
        }
        ProceduralMaterial material;
        const ProceduralMaterialIssue issue =
            ResolveProceduralMaterial(materials, hasMaterials, analytic.MaterialIndex, material, inoutDiagnostics);
        if (issue != ProceduralMaterialIssue::None)
        {
            const bool isMissing = issue == ProceduralMaterialIssue::Missing;
            report(isMissing == true ? AnalyticSurfaceError::MissingMaterial
                                     : AnalyticSurfaceError::UnsupportedMaterial,
                   analytic);
            if (input.AreErrorsAllowed == false)
            {
                return isMissing == true ? Status::InvalidDescription : Status::Unsupported;
            }
        }
        admitted.MaterialKind = material.Kind;
        admitted.Instance = static_cast<uint32>(input.Items.GetSize() + i);
        admitted.SurfaceIndex = static_cast<uint32>(inoutSurfaceIndex);
        AppendProceduralSurface(material.Material, analytic.SourceId, inoutSurfaceIndex, inoutJob);
        if (inoutJob.AnalyticSurfaces.TryAdd(admitted) == false)
        {
            return Status::OutOfMemory;
        }
    }
    return Status::Ready;
}
usize CountFieldWords(usize fieldCount) noexcept
{
    return fieldCount == 0 ? 0 : 1 + fieldCount * LUDUS_FIELD_WORDS;
}
/// Append the scene's bounded fields: a directory, one descriptor per field, and one material entry per field after the
/// voxel palettes.
Status AppendBoundedFields(const RenderGraphSceneDescription& input,
                           const Array<SceneShaderMaterial>& materials,
                           bool hasMaterials,
                           usize& inoutSurfaceIndex,
                           ReferenceJob& inoutJob,
                           SceneShaderDiagnostics& inoutDiagnostics) noexcept
{
    const BorrowedView<const BoundedField> fields = input.Inputs.Fields;
    if (fields.IsEmpty() == true)
    {
        return Status::Ready;
    }
    const auto report = [&inoutDiagnostics](BoundedFieldError error, const BoundedField& field) noexcept {
        if (inoutDiagnostics.FieldError == BoundedFieldError::None)
        {
            inoutDiagnostics.FieldError = error;
            inoutDiagnostics.ErrorSourceId = field.SourceId;
            inoutDiagnostics.ErrorMaterial = field.MaterialIndex;
        }
    };
    Array<math::Vector4>& words = inoutJob.FieldWords;
    if (words.TryResize(CountFieldWords(fields.GetSize())) == false)
    {
        return Status::OutOfMemory;
    }
    words[0] = {PackIndex(static_cast<uint32>(fields.GetSize())),
                PackIndex(static_cast<uint32>(input.Items.GetSize() + input.Inputs.AnalyticSurfaces.GetSize() +
                                              input.Inputs.Voxels.GetSize())),
                0,
                0};
    for (usize i = 0; i < fields.GetSize(); ++i)
    {
        const BoundedField& field = fields[i];
        internal::BoundedFieldMarch march;
        if (internal::TryPrepareBoundedField(field, march) == false)
        {
            report(BoundedFieldError::Shape, field);
            return Status::InvalidDescription;
        }
        ProceduralMaterial material;
        const ProceduralMaterialIssue issue =
            ResolveProceduralMaterial(materials, hasMaterials, field.MaterialIndex, material, inoutDiagnostics);
        if (issue != ProceduralMaterialIssue::None)
        {
            const bool isMissing = issue == ProceduralMaterialIssue::Missing;
            report(isMissing == true ? BoundedFieldError::MissingMaterial : BoundedFieldError::UnsupportedMaterial,
                   field);
            if (input.AreErrorsAllowed == false)
            {
                return isMissing == true ? Status::InvalidDescription : Status::Unsupported;
            }
        }
        const math::Matrix3& rows = march.WorldToFieldRows;
        const math::Matrix3 columns{
            {field.FieldToWorld.Columns[0], field.FieldToWorld.Columns[1], field.FieldToWorld.Columns[2]}};
        const math::Vector3 origin = field.FieldToWorld.Translation;
        math::Vector4* const outWords = words.GetData() + 1 + i * LUDUS_FIELD_WORDS;
        outWords[0] = {rows.Columns[0].X, rows.Columns[0].Y, rows.Columns[0].Z, field.HalfExtent.X};
        outWords[1] = {rows.Columns[1].X, rows.Columns[1].Y, rows.Columns[1].Z, field.HalfExtent.Y};
        outWords[2] = {rows.Columns[2].X, rows.Columns[2].Y, rows.Columns[2].Z, field.HalfExtent.Z};
        math::Vector4* const outToWorld = outWords + LUDUS_FIELD_TO_WORLD_WORD;
        outToWorld[0] = {columns.Columns[0].X, columns.Columns[1].X, columns.Columns[2].X, origin.X};
        outToWorld[1] = {columns.Columns[0].Y, columns.Columns[1].Y, columns.Columns[2].Y, origin.Y};
        outToWorld[2] = {columns.Columns[0].Z, columns.Columns[1].Z, columns.Columns[2].Z, origin.Z};
        outWords[LUDUS_FIELD_MARCH_WORD] = {field.Radius,
                                            march.Tolerance,
                                            march.UnitLengthWorld,
                                            PackIndex(field.MaximumSteps)};
        outWords[LUDUS_FIELD_SOURCE_WORD] = {
            PackIndex(static_cast<uint32>(field.SourceId)),
            PackIndex(static_cast<uint32>(field.SourceId >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT)),
            PackIndex(static_cast<uint32>(inoutSurfaceIndex)),
            PackIndex(field.MaterialIndex)};
        outWords[LUDUS_FIELD_MATERIAL_KIND_WORD] = {PackIndex(material.Kind), 0, 0, 0};
        AppendProceduralSurface(material.Material, field.SourceId, inoutSurfaceIndex, inoutJob);
    }
    return Status::Ready;
}
} // namespace
bool IsSceneShaderMaterialValid(const SceneShaderMaterial& material) noexcept
{
    return IsMaterialValid(material);
}
bool IsSceneRadianceValid(math::Vector3 radiance) noexcept
{
    return ReferenceColor(radiance, MAX_EMISSION);
}
Status FreezeMaterialGraphRayScene(const RenderGraphSceneDescription& source,
                                   const ReferenceCaptureDescription& description,
                                   usize byteBudget,
                                   core::UniquePtr<ReferenceJob>& outJob) noexcept
{
    if ((source.SceneData & ~::ludus::content::render_graph_format::SCENE_DATA_ALL) != 0 ||
        (source.SceneData & ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY) == 0)
    {
        return Status::InvalidDescription;
    }
    RenderGraphSceneDescription input = source;
    const bool hasMaterials = (input.SceneData & ::ludus::content::render_graph_format::SCENE_DATA_MATERIALS) != 0;
    const bool hasLights = (input.SceneData & ::ludus::content::render_graph_format::SCENE_DATA_LIGHTS) != 0;
    if (hasMaterials == false && hasLights == false)
    {
        input.Inputs.Materials = {};
    }
    if (hasLights == false)
    {
        input.Inputs.Lights = {};
        input.Inputs.Luminaires = {};
        input.Inputs.Environment = {};
        input.Inputs.EnvironmentPixels = {};
        input.Inputs.EnvironmentWidth = 0;
        input.Inputs.EnvironmentHeight = 0;
        input.Inputs.EnvironmentCoherenceWidthMeters = 0;
    }

    SceneShaderDiagnostics localDiagnostics;
    SceneShaderDiagnostics& diagnostics =
        input.DiagnosticsOrNull != nullptr ? *input.DiagnosticsOrNull : localDiagnostics;
    diagnostics = {};
    constexpr usize MAX_SLOTS = content::render_graph_format::MAX_ITEMS;
    if (outJob.Get() != nullptr || input.Meshes.IsValid() == false || input.Items.IsValid() == false ||
        input.Inputs.Materials.IsValid() == false || input.Inputs.Lights.IsValid() == false ||
        source.Inputs.Lights.IsValid() == false || input.Inputs.Luminaires.IsValid() == false ||
        input.Inputs.AnalyticSurfaces.IsValid() == false || input.Inputs.EnvironmentPixels.IsValid() == false ||
        uint64(input.Inputs.EnvironmentWidth) * input.Inputs.EnvironmentHeight !=
            input.Inputs.EnvironmentPixels.GetSize() ||
        ((input.Inputs.EnvironmentWidth == 0) != (input.Inputs.EnvironmentHeight == 0)) ||
        input.Meshes.GetSize() > content::render_graph_format::MAX_MESHES ||
        input.Items.GetSize() > content::render_graph_format::MAX_ITEMS ||
        input.Inputs.Materials.GetSize() > MAX_SLOTS ||
        ReferenceColor(input.Inputs.Environment, MAX_EMISSION) == false ||
        math::IsFinite(input.Inputs.EnvironmentCoherenceWidthMeters) == false ||
        input.Inputs.EnvironmentCoherenceWidthMeters < 0 ||
        input.Inputs.EnvironmentCoherenceWidthMeters > MAX_DISTANT_COHERENCE_WIDTH_METERS)
    {
        return Status::InvalidDescription;
    }
    if (input.Inputs.DetectorOrNull != nullptr)
    {
        diagnostics.DetectorError = ValidateDetectorMeasurement(input.Inputs);
        if (diagnostics.DetectorError != VirtualDetectorError::None)
        {
            diagnostics.ErrorSourceId = input.Inputs.DetectorOrNull->SourceId;
            return Status::InvalidDescription;
        }
    }
    if (input.Inputs.AnalyticSurfaces.GetSize() > MAX_ANALYTIC_SURFACES)
    {
        diagnostics.AnalyticError = AnalyticSurfaceError::Capacity;
        return Status::CapacityExceeded;
    }
    if (input.Inputs.Fields.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    if (input.Inputs.Fields.GetSize() > MAX_BOUNDED_FIELDS)
    {
        diagnostics.FieldError = BoundedFieldError::Capacity;
        return Status::CapacityExceeded;
    }
    usize triangleCapacity = 0;
    usize surfaceCapacity = input.Inputs.AnalyticSurfaces.GetSize() + input.Inputs.Fields.GetSize();
    if (input.Inputs.Voxels.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    if (input.Inputs.Voxels.GetSize() > MAX_VOXEL_INSTANCES)
    {
        return Status::CapacityExceeded;
    }
    // The detector's words follow the grids of the voxel directory, whose first word is needed to find them.
    const usize detectorWords = input.Inputs.DetectorOrNull != nullptr ? usize{LUDUS_DETECTOR_SCENE_WORDS} : 0;
    usize voxelWords = input.Inputs.Voxels.IsEmpty() == true && detectorWords == 0
                           ? 0
                           : 1 + input.Inputs.Voxels.GetSize() * LUDUS_VOXEL_GRID_WORDS + detectorWords;
    for (const VoxelInstance& grid : input.Inputs.Voxels)
    {
        if (grid.AssetOrNull == nullptr)
        {
            return Status::InvalidDescription;
        }
        if (TryAdd(voxelWords, CountNodeWords(*grid.AssetOrNull), voxelWords) == false || voxelWords > ~uint32{0} ||
            TryAdd(surfaceCapacity, grid.AssetOrNull->GetPalette().GetSize(), surfaceCapacity) == false)
        {
            return Status::CapacityExceeded;
        }
    }
    // Each distinct texture freezes once, already in the packed GPU texel layout, so PackGpuScene uploads the
    // frozen words in place instead of holding a second copy of every texel next to the scene.
    usize textureWords = 0;
    Array<FrozenTexture> frozenTextures;
    if (frozenTextures.TryEnsureCapacity(input.Inputs.Materials.GetSize() * LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE) ==
        false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < input.Inputs.Materials.GetSize(); ++i)
    {
        const SceneShaderMaterial material = SelectSceneMaterial(input.Inputs.Materials[i], input.SceneData);
        // Projection is available only on the authored raster path. Never freeze a UV approximation.
        if (material.CliffRepeatMetres != 0 || material.TerrainControl.Bytes != nullptr)
        {
            diagnostics.ErrorBindings = 1;
            diagnostics.ErrorMaterial = static_cast<uint32>(i);
            return Status::Unsupported;
        }
        if (IsMaterialValid(material) == false)
        {
            if (input.AreErrorsAllowed == false)
            {
                diagnostics.ErrorBindings = 1;
                diagnostics.ErrorMaterial = static_cast<uint32>(i);
                return Status::InvalidDescription;
            }
            continue;
        }
        const StaticArray<const rhi::TextureCpuContent*, LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE> textures{
            {&material.ColorTexture, &material.SurfaceTexture, &material.EmissionTexture}};
        for (const rhi::TextureCpuContent* texture : textures)
        {
            if (texture->Bytes == nullptr || FindFrozenTexture(frozenTextures, *texture) != frozenTextures.GetSize())
            {
                continue;
            }
            const uint64 words = (uint64{texture->Width} * texture->Height + LUDUS_GRAPH_TEXTURE_CHANNELS - 1) /
                                 LUDUS_GRAPH_TEXTURE_CHANNELS;
            usize addedWords = 0;
            if (TryIntegerCast(words, addedWords) == false ||
                frozenTextures.TryAdd({*texture, textureWords, false}) == false)
            {
                return Status::CapacityExceeded;
            }
            if (TryAdd(textureWords, addedWords, textureWords) == false)
            {
                return Status::CapacityExceeded;
            }
        }
    }
    for (usize i = 0; i < input.Items.GetSize(); ++i)
    {
        const RenderGraphItem& item = input.Items[i];
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        if (item.MeshIndex >= input.Meshes.GetSize() || item.SourceId == 0 || item.MaterialOverrides.IsValid() == false)
        {
            return Status::InvalidDescription;
        }
        const RenderGraphMesh& mesh = input.Meshes[item.MeshIndex];
        const MeshDescription& geometry = mesh.Geometry;
        if (mesh.MaterialSlots.IsValid() == false || mesh.MaterialBindings.IsValid() == false ||
            geometry.Positions == nullptr || geometry.Indices == nullptr || geometry.VertexCount == 0 ||
            geometry.IndexCount % CORNERS != 0 || geometry.Tangents.IsValid() == false ||
            geometry.Colors.IsValid() == false || (geometry.Tangents.GetSize() != 0 && geometry.Normals == nullptr) ||
            (geometry.Tangents.GetSize() != 0 && geometry.Tangents.GetSize() != geometry.VertexCount) ||
            (geometry.Colors.GetSize() != 0 && geometry.Colors.GetSize() != geometry.VertexCount) ||
            (mesh.MaterialSlots.GetSize() != 0 && mesh.MaterialSlots.GetSize() != geometry.IndexCount / CORNERS) ||
            math::Max(mesh.MaterialBindings.GetSize(), item.MaterialOverrides.GetSize()) > MAX_SLOTS)
        {
            return Status::InvalidDescription;
        }
        usize declaredSlots = 1;
        for (usize primitive = 0; primitive < mesh.MaterialSlots.GetSize(); ++primitive)
        {
            if (mesh.MaterialSlots[primitive] >= MAX_SLOTS)
            {
                return Status::InvalidDescription;
            }
            declaredSlots = math::Max(declaredSlots, usize(mesh.MaterialSlots[primitive]) + 1);
        }
        if (TryAdd(triangleCapacity, geometry.IndexCount / CORNERS, triangleCapacity) == false ||
            TryAdd(
                surfaceCapacity,
                math::Max(declaredSlots, math::Max(mesh.MaterialBindings.GetSize(), item.MaterialOverrides.GetSize())),
                surfaceCapacity) == false)
        {
            return Status::CapacityExceeded;
        }
    }
    uint64 peak = sizeof(ReferenceJob) + sizeof(EnvironmentData);
    if (TryAddSceneAllocation(voxelWords, sizeof(math::Vector4), peak) == false ||
        TryAddSceneAllocation(CountFieldWords(input.Inputs.Fields.GetSize()), sizeof(math::Vector4), peak) == false ||
        TryAddSceneAllocation(textureWords, sizeof(math::Vector4), peak) == false ||
        TryAddSceneAllocation(frozenTextures.GetCapacity(), sizeof(FrozenTexture), peak) == false ||
        TryAddSceneAllocation(input.Inputs.Materials.GetSize(), sizeof(SceneShaderMaterial), peak) == false ||
        TryAddSceneAllocation(input.Inputs.EnvironmentPixels.GetSize(),
                              sizeof(math::Vector4) + sizeof(float64),
                              peak) == false ||
        TryAddSceneAllocation(input.Inputs.EnvironmentHeight, sizeof(EnvironmentSamplingRow), peak) == false ||
        TryAddSceneAllocation(input.AtmosphereSkyTable.GetSize() + input.AerialPerspectiveTable.GetSize(),
                              sizeof(math::Vector4),
                              peak) == false ||
        TryAddSceneAllocation(input.Inputs.AnalyticSurfaces.GetSize(), sizeof(ReferenceAnalyticSurface), peak) ==
            false ||
        TryAddSceneAllocation(surfaceCapacity,
                              sizeof(ReferenceInstance) + sizeof(ReferenceSurfaceData) + sizeof(math::Vector4) +
                                  sizeof(ReferenceEmitterBounds),
                              peak) == false ||
        TryAddSceneAllocation(triangleCapacity,
                              sizeof(ReferenceTriangle) + 2 * sizeof(ReferenceBvhNode) +
                                  REFERENCE_TRIANGLE_INDEX_ARRAYS * sizeof(uint32),
                              peak) == false)
    {
        return Status::CapacityExceeded;
    }
    if (peak > byteBudget)
    {
        return RejectSceneMemory(&diagnostics, SceneMemoryBudget::CpuScene, peak, byteBudget);
    }
    if (triangleCapacity > (~uint32{0}) / 2 || surfaceCapacity > ~uint32{0})
    {
        return Status::CapacityExceeded;
    }
    ReferenceJob* allocationOrNull = new (std::nothrow) ReferenceJob;
    core::UniquePtr<ReferenceJob> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->SourceGeneration = input.SourceGeneration;
    candidate->SceneData = input.SceneData;
    candidate->Description = description;
    if (math::TryMakeRandomKey(description.Seed, REFERENCE_RANDOM_DOMAIN, candidate->Key) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    candidate->Description.Environment = input.Inputs.Environment;
    candidate->Description.EnvironmentCoherenceWidthMeters = input.Inputs.EnvironmentCoherenceWidthMeters;
    LightSelection lights;
    Status status = NormalizeDirectLights(input.Inputs.Lights.GetDataOrNull(), input.Inputs.Lights.GetSize(), lights);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize i = 0; i < lights.Count; ++i)
    {
        if (IsSceneShaderLightKindSupported(lights.Lights[i].Kind) == false)
        {
            return Status::Unsupported;
        }
        candidate->Lights[i] = lights.Lights[i];
    }
    candidate->Description.LightCount = lights.Count;
    candidate->Description.Lights = candidate->Lights;
    PanelLuminaireSelection luminaires;
    status = NormalizePanelLuminaires(input.Inputs.Luminaires.GetDataOrNull(),
                                      input.Inputs.Luminaires.GetSize(),
                                      luminaires);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize i = 0; i < luminaires.Count; ++i)
    {
        candidate->Luminaires[i] = luminaires.Luminaires[i];
    }
    candidate->LuminaireCount = luminaires.Count;
    candidate->IsCpuOnly = true;
    if (input.Inputs.EnvironmentPixels.GetSize() != 0)
    {
        candidate->EnvironmentOrNull = new (std::nothrow) EnvironmentData;
        if (candidate->EnvironmentOrNull == nullptr)
        {
            return Status::OutOfMemory;
        }
        EnvironmentData& environment = *candidate->EnvironmentOrNull;
        environment.IsCpuOnly = true;
        environment.Width = input.Inputs.EnvironmentWidth;
        environment.Height = input.Inputs.EnvironmentHeight;
        if (environment.Pixels.TryResize(input.Inputs.EnvironmentPixels.GetSize()) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize pixel = 0; pixel < environment.Pixels.GetSize(); ++pixel)
        {
            const math::Vector3 value = math::Hadamard(input.Inputs.EnvironmentPixels[pixel], input.Inputs.Environment);
            if (ReferenceColor(value, MAX_ENVIRONMENT_RADIANCE) == false)
            {
                return Status::InvalidDescription;
            }
            environment.Pixels[pixel] = {value.X, value.Y, value.Z, 0};
        }
    }
    if (candidate->FlatSurfaces.TryResize(surfaceCapacity) == false ||
        candidate->Scene.Instances.TryResize(surfaceCapacity) == false ||
        candidate->Scene.Triangles.TryEnsureCapacity(triangleCapacity) == false ||
        candidate->Scene.Emitters.TryEnsureCapacity(triangleCapacity) == false ||
        candidate->ShaderEmitters.TryEnsureCapacity(surfaceCapacity) == false ||
        candidate->ShaderEmitterBounds.TryEnsureCapacity(surfaceCapacity) == false ||
        candidate->AnalyticSurfaces.TryEnsureCapacity(input.Inputs.AnalyticSurfaces.GetSize()) == false ||
        candidate->ShaderTexelWords.TryResize(textureWords) == false)
    {
        return Status::OutOfMemory;
    }
    // Texture offsets are resolved before any instance borrows their stable owned allocation.
    Array<SceneShaderMaterial> materials;
    if (materials.TryResize(input.Inputs.Materials.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < materials.GetSize(); ++i)
    {
        materials[i] = SelectSceneMaterial(input.Inputs.Materials[i], input.SceneData);
        if (IsMaterialValid(materials[i]) == false)
        {
            materials[i] = {};
            materials[i].HasError = true;
            continue;
        }
        const auto freezeTexture = [&candidate, &frozenTextures](rhi::TextureCpuContent& inoutTexture) noexcept {
            if (inoutTexture.Bytes == nullptr)
            {
                return;
            }
            FrozenTexture& frozen = frozenTextures[FindFrozenTexture(frozenTextures, inoutTexture)];
            const usize rowBytes = usize{inoutTexture.Width} * LUDUS_GRAPH_TEXTURE_CHANNELS;
            uint8* destination = reinterpret_cast<uint8*>(candidate->ShaderTexelWords.GetData() + frozen.Word);
            if (frozen.IsCopied == false)
            {
                // Tight rows: texel (x, y) is word Word + (y * Width + x) / 4, as the GPU kernels address it.
                for (usize y = 0; y < inoutTexture.Height; ++y)
                {
                    std::memcpy(destination + y * rowBytes, inoutTexture.Bytes + y * inoutTexture.RowPitch, rowBytes);
                }
                frozen.IsCopied = true;
            }
            inoutTexture.Bytes = destination;
            inoutTexture.RowPitch = rowBytes;
            inoutTexture.Size = rowBytes * inoutTexture.Height;
        };
        freezeTexture(materials[i].ColorTexture);
        freezeTexture(materials[i].SurfaceTexture);
        freezeTexture(materials[i].EmissionTexture);
    }
    usize surfaceIndex = 0;
    for (usize itemIndex = 0; itemIndex < input.Items.GetSize(); ++itemIndex)
    {
        const RenderGraphItem& item = input.Items[itemIndex];
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        const RenderGraphMesh& mesh = input.Meshes[item.MeshIndex];
        const MeshDescription& geometry = mesh.Geometry;
        math::Matrix3 normalMatrix;
        if (math::TryNormalMatrix(item.MeshToWorld, {}, normalMatrix) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        usize slots = math::Max(usize{1}, math::Max(mesh.MaterialBindings.GetSize(), item.MaterialOverrides.GetSize()));
        for (usize primitive = 0; primitive < mesh.MaterialSlots.GetSize(); ++primitive)
        {
            slots = math::Max(slots, usize(mesh.MaterialSlots[primitive]) + 1);
        }
        for (usize slot = 0; slot < slots; ++slot)
        {
            uint32 materialIndex =
                slot < mesh.MaterialBindings.GetSize() ? mesh.MaterialBindings[slot] : DEFAULT_SCENE_MATERIAL;
            if (slot < item.MaterialOverrides.GetSize() && item.MaterialOverrides[slot] != INHERIT_SCENE_MATERIAL)
            {
                materialIndex = item.MaterialOverrides[slot];
            }
            if (hasMaterials == false && hasLights == false)
            {
                materialIndex = DEFAULT_SCENE_MATERIAL;
            }
            SceneShaderMaterial material;
            uint32 materialKind = materialIndex == DEFAULT_SCENE_MATERIAL ? LUDUS_SCENE_MATERIAL_KIND_DEFAULT
                                                                          : LUDUS_SCENE_MATERIAL_KIND_ASSIGNED;
            if (materialIndex != DEFAULT_SCENE_MATERIAL)
            {
                if (materialIndex >= materials.GetSize() || materials[materialIndex].HasError == true)
                {
                    if (diagnostics.ErrorSourceId == 0)
                    {
                        diagnostics.ErrorMaterial = materialIndex;
                        diagnostics.ErrorSourceId = item.SourceId;
                    }
                    if (input.AreErrorsAllowed == false)
                    {
                        diagnostics.ErrorBindings += 1;
                        return Status::InvalidDescription;
                    }
                    material.BaseColor = {1, 0, 1};
                    materialKind = LUDUS_SCENE_MATERIAL_KIND_ERROR;
                }
                else
                {
                    material = materials[materialIndex];
                }
            }
            if (input.HasMaterialInterface == false && hasMaterials == true)
            {
                material.BaseColor = {item.Material.Color.X, item.Material.Color.Y, item.Material.Color.Z};
                materialKind = LUDUS_SCENE_MATERIAL_KIND_ASSIGNED;
            }
            ReferenceSurfaceData& surface = candidate->FlatSurfaces[surfaceIndex];
            if (math::IsFinite(item.SurfaceTint) == false || item.SurfaceTint.X < 0 || item.SurfaceTint.Y < 0 ||
                item.SurfaceTint.Z < 0 || item.SurfaceTint.X > 1 || item.SurfaceTint.Y > 1 || item.SurfaceTint.Z > 1 ||
                item.SurfaceTint.W != 1)
            {
                return Status::InvalidDescription;
            }
            surface.Bsdf = {
                materialKind == LUDUS_SCENE_MATERIAL_KIND_ERROR
                    ? material.BaseColor
                    : math::Hadamard(material.BaseColor,
                                     math::Vector3{item.SurfaceTint.X, item.SurfaceTint.Y, item.SurfaceTint.Z}),
                material.Metallic,
                material.Roughness,
                // A hair card's strand highlight is a raster technique; ray evaluators shade its surface lobes.
                content::scene_format::GetSurfaceReflectionScattering(material.Scattering)};
            surface.Program = material.Program;
            if (material.IsEmissionDisplayOnly == false)
            {
                surface.Emission = material.Emission;
                surface.HasEmissionMap = material.EmissionTexture.Bytes != nullptr;
            }
            surface.IsEmissionTwoSided = material.IsEmissionTwoSided;
            surface.UvTransform = material.UvTransform;
            surface.NormalScale = material.NormalScale;
            surface.Alpha = material.IsAlphaMasked == true ? MaterialAlpha::Masked : MaterialAlpha::Opaque;
            surface.AlphaCutoff = material.AlphaCutoff;
            surface.Sampler = material.Sampler;
            surface.HasTexture = material.ColorTexture.Bytes != nullptr;
            surface.HasSurfaceMap = material.SurfaceTexture.Bytes != nullptr;
            ReferenceInstance& instance = candidate->Scene.Instances[surfaceIndex];
            instance.Surface = &surface;
            instance.Texture = material.ColorTexture;
            instance.SurfaceMap = material.SurfaceTexture;
            if (surface.HasEmissionMap == true)
            {
                instance.EmissionMap = material.EmissionTexture;
            }
            instance.SourceId = item.SourceId;
            instance.FirstTriangle = candidate->Scene.Triangles.GetSize();
            const bool isEmitter =
                hasLights == true && (surface.Emission.X > 0 || surface.Emission.Y > 0 || surface.Emission.Z > 0);
            const usize firstEmitter = candidate->Scene.Emitters.GetSize();
            float32 totalArea = 0;
            for (usize primitive = 0; primitive < geometry.IndexCount / CORNERS; ++primitive)
            {
                const uint32 triangleSlot = mesh.MaterialSlots.GetSize() != 0 ? mesh.MaterialSlots[primitive] : 0;
                if (triangleSlot != slot)
                {
                    continue;
                }
                ReferenceTriangle triangle;
                triangle.Instance = static_cast<uint32>(surfaceIndex);
                triangle.Primitive = static_cast<uint32>(primitive);
                triangle.ShaderInstance = static_cast<uint32>(itemIndex);
                triangle.ShaderDraw = item.MeshIndex;
                triangle.ShaderMaterial = materialIndex;
                triangle.ShaderSlot = static_cast<uint32>(slot);
                triangle.ShaderMaterialKind = materialKind;
                triangle.ShaderSourceId = item.SourceId;
                for (usize corner = 0; corner < CORNERS; ++corner)
                {
                    const uint32 vertex = geometry.Indices[primitive * CORNERS + corner];
                    if (vertex >= geometry.VertexCount || math::IsFinite(geometry.Positions[vertex]) == false)
                    {
                        return Status::InvalidDescription;
                    }
                    triangle.Positions[corner] = math::TransformPoint(item.MeshToWorld, geometry.Positions[vertex]);
                    const math::Vector3 errorWorld =
                        ComputeReferencePositionError(item.MeshToWorld, geometry.Positions[vertex]);
                    triangle.Error = {math::Max(triangle.Error.X, errorWorld.X),
                                      math::Max(triangle.Error.Y, errorWorld.Y),
                                      math::Max(triangle.Error.Z, errorWorld.Z)};
                    triangle.Uvs[corner] = geometry.Texcoords != nullptr ? geometry.Texcoords[vertex] : math::Vector2{};
                    if (math::IsFinite(triangle.Positions[corner]) == false ||
                        math::IsFinite(triangle.Uvs[corner]) == false)
                    {
                        return Status::InvalidDescription;
                    }
                    triangle.Colors[corner] =
                        geometry.Colors.GetSize() != 0 ? geometry.Colors[vertex] : math::Vector4{1, 1, 1, 1};
                    if (math::IsFinite(triangle.Colors[corner]) == false ||
                        ReferenceColor(
                            {triangle.Colors[corner].X, triangle.Colors[corner].Y, triangle.Colors[corner].Z},
                            1) == false ||
                        triangle.Colors[corner].W < 0 || triangle.Colors[corner].W > 1)
                    {
                        return Status::InvalidDescription;
                    }
                    if (geometry.Tangents.GetSize() != 0)
                    {
                        const math::Vector4 tangent = geometry.Tangents[vertex];
                        math::Vector3 tangentWorld = ReferenceNormalize(
                            math::TransformVector(item.MeshToWorld, {tangent.X, tangent.Y, tangent.Z}));
                        if (math::IsFinite(tangent) == false || (tangent.W != 0 && tangent.W != 1 && tangent.W != -1))
                        {
                            return Status::InvalidDescription;
                        }
                        const float32 orientation =
                            math::Dot(math::Cross(item.MeshToWorld.Columns[0], item.MeshToWorld.Columns[1]),
                                      item.MeshToWorld.Columns[2]) < 0
                                ? -1.F
                                : 1.F;
                        triangle.Tangents[corner] = {tangentWorld.X,
                                                     tangentWorld.Y,
                                                     tangentWorld.Z,
                                                     tangent.W * orientation};
                    }
                    if (geometry.Normals != nullptr)
                    {
                        triangle.Normals[corner] = ReferenceNormalize(normalMatrix * geometry.Normals[vertex]);
                        if (math::IsFinite(geometry.Normals[vertex]) == false)
                        {
                            return Status::InvalidDescription;
                        }
                    }
                }
                const math::Vector3 edgeWorld = triangle.Positions[1] - triangle.Positions[0];
                const math::Vector3 otherEdgeWorld = triangle.Positions[2] - triangle.Positions[0];
                const math::Vector3 crossWorld = math::Cross(edgeWorld, otherEdgeWorld);
                triangle.Area = math::Length(crossWorld) * 0.5F;
                if (math::IsFinite(triangle.Area) == false)
                {
                    return Status::InvalidDescription;
                }
                if (triangle.Area == 0)
                {
                    diagnostics.SkippedTriangles += 1;
                    continue;
                }
                const math::Vector3 positionMesh = geometry.Positions[geometry.Indices[primitive * CORNERS]];
                const math::Vector3 edgeMesh =
                    geometry.Positions[geometry.Indices[primitive * CORNERS + 1]] - positionMesh;
                const math::Vector3 otherEdgeMesh =
                    geometry.Positions[geometry.Indices[primitive * CORNERS + 2]] - positionMesh;
                // Match the existing reference renderer's authored outward orientation,
                // including reflected instances; world area remains unsigned.
                triangle.GeometricNormal = ReferenceNormalize(normalMatrix * math::Cross(edgeMesh, otherEdgeMesh));
                if (math::Length(triangle.GeometricNormal) == 0)
                {
                    triangle.GeometricNormal = ReferenceNormalize(crossWorld);
                }
                if (geometry.Normals != nullptr)
                {
                    for (const math::Vector3 normalWorld : triangle.Normals)
                    {
                        if (math::Length(normalWorld) == 0)
                        {
                            return Status::InvalidDescription;
                        }
                    }
                }
                const float32 rounding = (math::Length(edgeWorld) + math::Length(otherEdgeWorld)) * POSITION_ROUNDING;
                triangle.Error = triangle.Error + math::Vector3{rounding, rounding, rounding};
                if (geometry.Normals == nullptr)
                {
                    for (usize corner = 0; corner < CORNERS; ++corner)
                    {
                        triangle.Normals[corner] = triangle.GeometricNormal;
                    }
                }
                if (isEmitter == true)
                {
                    triangle.ShaderEmitter = static_cast<uint32>(candidate->ShaderEmitters.GetSize());
                    totalArea += triangle.Area;
                    if (math::IsFinite(totalArea) == false || candidate->Scene.Emitters.TryAdd(static_cast<uint32>(
                                                                  candidate->Scene.Triangles.GetSize())) == false)
                    {
                        return Status::CapacityExceeded;
                    }
                }
                if (candidate->Scene.Triangles.TryAdd(triangle) == false)
                {
                    return Status::OutOfMemory;
                }
            }
            instance.TriangleCount = candidate->Scene.Triangles.GetSize() - instance.FirstTriangle;
            if (instance.TriangleCount != 0)
            {
                diagnostics.DefaultBindings += materialKind == LUDUS_SCENE_MATERIAL_KIND_DEFAULT ? 1U : 0U;
                diagnostics.ErrorBindings += materialKind == LUDUS_SCENE_MATERIAL_KIND_ERROR ? 1U : 0U;
            }
            if (isEmitter == true && totalArea > 0)
            {
                if (candidate->ShaderEmitters.TryAdd(
                        {static_cast<float32>(firstEmitter),
                         static_cast<float32>(candidate->Scene.Emitters.GetSize() - firstEmitter),
                         totalArea,
                         static_cast<float32>(surfaceIndex)}) == false ||
                    candidate->ShaderEmitterBounds.TryAdd(
                        ComputeEmitterBounds(candidate->Scene, firstEmitter, material.IsEmissionTwoSided)) == false)
                {
                    return Status::OutOfMemory;
                }
            }
            ++surfaceIndex;
        }
    }
    status = AppendAnalyticSurfaces(input,
                                    materials,
                                    hasMaterials == true || hasLights == true,
                                    surfaceIndex,
                                    *candidate,
                                    diagnostics);
    if (status != Status::Ready)
    {
        return status;
    }
    status =
        AppendVoxelDirectory(input, ResolveVirtualDetectorSource(source.Inputs), voxelWords, surfaceIndex, *candidate);
    if (status != Status::Ready)
    {
        return status;
    }
    status = AppendBoundedFields(input,
                                 materials,
                                 hasMaterials == true || hasLights == true,
                                 surfaceIndex,
                                 *candidate,
                                 diagnostics);
    if (status != Status::Ready)
    {
        return status;
    }
    candidate->Scene.InstanceCount = surfaceIndex;
    // World-feature tables are uploaded beside the scene words for the kernels that read them.
    if (input.AtmosphereSkyTable.IsValid() == false || input.AerialPerspectiveTable.IsValid() == false ||
        candidate->AtmosphereSkyTable.TryResize(input.AtmosphereSkyTable.GetSize()) == false ||
        candidate->AerialPerspectiveTable.TryResize(input.AerialPerspectiveTable.GetSize()) == false)
    {
        return input.AtmosphereSkyTable.IsValid() == false || input.AerialPerspectiveTable.IsValid() == false
                   ? Status::InvalidDescription
                   : Status::OutOfMemory;
    }
    for (usize i = 0; i < input.AtmosphereSkyTable.GetSize(); ++i)
    {
        candidate->AtmosphereSkyTable[i] = input.AtmosphereSkyTable[i];
    }
    for (usize i = 0; i < input.AerialPerspectiveTable.GetSize(); ++i)
    {
        candidate->AerialPerspectiveTable[i] = input.AerialPerspectiveTable[i];
    }
    candidate->Info.CpuBytes = static_cast<usize>(peak);
    outJob.Swap(candidate);
    return Status::Ready;
}
Status FinishMaterialGraphRayScene(ReferenceJob& inoutJob, const ReferenceBuildStop* stopOrNull) noexcept
{
    if (inoutJob.EnvironmentOrNull != nullptr)
    {
        Status status = BuildEnvironmentDistribution(*inoutJob.EnvironmentOrNull);
        if (status == Status::Ready)
        {
            status = BuildEnvironmentSamplingTable(*inoutJob.EnvironmentOrNull);
        }
        if (status != Status::Ready)
        {
            return status;
        }
    }
    Status status = BuildReferenceBvh(inoutJob.Scene, stopOrNull);
    if (status != Status::Ready)
    {
        return status;
    }
    status = BuildReferenceEmitterSelection(inoutJob.Scene);
    if (status != Status::Ready)
    {
        return status;
    }
    return PrepareReferenceCamera(inoutJob);
}
usize CountMaterialGraphRayTriangles(const RenderGraphSceneDescription& source) noexcept
{
    usize triangles = 0;
    for (usize i = 0; source.Items.IsValid() == true && source.Meshes.IsValid() == true && i < source.Items.GetSize();
         ++i)
    {
        const RenderGraphItem& item = source.Items[i];
        if (item.IsIntentionallyExcluded == false && item.MeshIndex < source.Meshes.GetSize())
        {
            triangles += source.Meshes[item.MeshIndex].Geometry.IndexCount / CORNERS;
        }
    }
    return triangles;
}
Status BuildMaterialGraphRayScene(const RenderGraphSceneDescription& source,
                                  const ReferenceCaptureDescription& description,
                                  usize byteBudget,
                                  core::UniquePtr<ReferenceJob>& outJob) noexcept
{
    if (outJob.Get() != nullptr)
    {
        return Status::InvalidDescription;
    }
    core::UniquePtr<ReferenceJob> candidate;
    Status status = FreezeMaterialGraphRayScene(source, description, byteBudget, candidate);
    if (status == Status::Ready)
    {
        status = FinishMaterialGraphRayScene(*candidate);
    }
    if (status == Status::Ready)
    {
        outJob.Swap(candidate);
    }
    return status;
}
} // namespace ludus::graphics::renderer::internal
