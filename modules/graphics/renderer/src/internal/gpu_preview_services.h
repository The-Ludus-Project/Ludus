#pragma once

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <atomic>
#include <cstring>

#include "gpu_preview_data.h"
#include "gpu_preview_graph.h"
#include "gpu_preview_ray.h"
#include "ltc_table_data.h"
#include "render_graph_ray_scene.h"
#include "scene_memory.h"
// Included only by renderer.cpp. CPU work here only
// freezes input, builds the static BVH, packs bytes, and observes submission state.
// Transport, accumulation and display conversion are exclusively shader work.
namespace ludus::graphics::renderer
{
namespace
{
using internal::GpuPreviewRecord;
using internal::GpuPreviewState;
using internal::ReferenceJob;
/// Bytes in one RGBA8 texel read from an authored preview image.
constexpr usize RGBA8_TEXEL_BYTES = 4;
/// Largest exposure multiplier a GPU preview accepts.
constexpr float32 MAX_GPU_PREVIEW_EXPOSURE = 10000;
/// GPU working memory charged per preview pixel: accumulation, sample and output images.
constexpr usize GPU_PREVIEW_BYTES_PER_PIXEL = 64;
static_assert(LUDUS_GRAPH_VISIBILITY_BINDING ==
              content::render_graph_format::FIRST_STORAGE_SLOT + content::render_graph_format::MAX_STORAGE_BUFFERS);
// Shared cold serializer is defined by reference_services.h in this translation unit.
bool ReferenceFingerprint(ReferenceJob& inoutJob,
                          usize byteBudget,
                          SceneShaderDiagnostics* diagnosticsOrNull = nullptr) noexcept;
constexpr StaticArray<rhi::RasterBinding, LUDUS_GPU_PREVIEW_BINDING_COUNT> GPU_COMPUTE_BINDINGS{
    {{0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Compute, sizeof(internal::GpuPreviewUniform)},
     {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, 16},
     {2, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, 16},
     {LUDUS_GPU_PREVIEW_COLORS_BINDING,
      rhi::RasterBindingKind::StorageReadWrite,
      rhi::RasterVisibility::Compute,
      LUDUS_GPU_PREVIEW_VECTOR_BYTES},
     {LUDUS_GPU_PREVIEW_TEXELS_BINDING,
      rhi::RasterBindingKind::StorageRead,
      rhi::RasterVisibility::Compute,
      LUDUS_GPU_PREVIEW_VECTOR_BYTES},
     {LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING, rhi::RasterBindingKind::RayScene, rhi::RasterVisibility::Compute, 0}}};
constexpr StaticArray<rhi::RasterBinding, LUDUS_GRAPH_VISIBILITY_BINDING_COUNT> GPU_VISIBILITY_BINDINGS{{
    GPU_COMPUTE_BINDINGS[0],
    GPU_COMPUTE_BINDINGS[1],
    GPU_COMPUTE_BINDINGS[2],
    GPU_COMPUTE_BINDINGS[3],
    GPU_COMPUTE_BINDINGS[4],
    GPU_COMPUTE_BINDINGS[5],
    {LUDUS_GRAPH_VISIBILITY_BINDING, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Compute, 0},
    {LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING, rhi::RasterBindingKind::TextureDepth2D, rhi::RasterVisibility::Compute, 0},
}};
constexpr rhi::RasterBinding GPU_IMAGE_BINDINGS[]{
    {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, sizeof(math::Vector4)},
    {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Fragment, sizeof(math::Vector4)}};
float32 GpuBits(uint32 value) noexcept
{
    float32 result = 0;
    std::memcpy(&result, &value, sizeof(value));
    return result;
}
math::Vector4 GpuVector(math::Vector3 value, float32 w = 0) noexcept
{
    return {value.X, value.Y, value.Z, w};
}
// AreSceneCapturesEqual and WriteGpuPreviewCaptureUniform together name every field; classify a new
// ReferenceCaptureDescription field in one of them. The description holds borrowed pointers and counts, so its size
// follows the pointer width: 312 bytes on 64-bit targets and 272 bytes on 32-bit targets such as wasm32
// (eight-byte aligned).
constexpr usize EXPECTED_CAPTURE_DESCRIPTION_BYTES_64_BIT = 312;
constexpr usize EXPECTED_CAPTURE_DESCRIPTION_BYTES_32_BIT = 272;
constexpr usize POINTER_BYTES_64_BIT = 8;
constexpr usize EXPECTED_CAPTURE_DESCRIPTION_BYTES = sizeof(void*) == POINTER_BYTES_64_BIT
                                                         ? EXPECTED_CAPTURE_DESCRIPTION_BYTES_64_BIT
                                                         : EXPECTED_CAPTURE_DESCRIPTION_BYTES_32_BIT;
static_assert(sizeof(ReferenceCaptureDescription) == EXPECTED_CAPTURE_DESCRIPTION_BYTES,
              "classify every ReferenceCaptureDescription field in AreSceneCapturesEqual or "
              "WriteGpuPreviewCaptureUniform");
/// Every field except the view ones WriteGpuPreviewCaptureUniform writes (camera, extent and target samples):
/// equal scene captures of one scene build, fingerprint and pack identical GPU scene words and an identical uniform
/// apart from those view fields, so a job may reuse another's packed scene and rewrite only its view fields.
/// Borrowed inputs compare by identity within one graph update. The preview supplies no atmosphere background.
bool AreSceneCapturesEqual(const ReferenceCaptureDescription& left, const ReferenceCaptureDescription& right) noexcept
{
    return left.ReverseZ == right.ReverseZ && left.InfiniteFar == right.InfiniteFar &&
           left.MaxDepth == right.MaxDepth && left.RouletteDepth == right.RouletteDepth &&
           left.SecondaryDistance == right.SecondaryDistance && left.Environment == right.Environment &&
           left.EnvironmentCoherenceWidthMeters == right.EnvironmentCoherenceWidthMeters &&
           left.EnvironmentTextureOrNull == right.EnvironmentTextureOrNull && left.Lights == right.Lights &&
           left.LightCount == right.LightCount && left.TextureMip == right.TextureMip && left.Seed == right.Seed &&
           left.CenterRays == right.CenterRays && left.Lens == right.Lens &&
           left.LightSampling == right.LightSampling && left.MaterialProfile == right.MaterialProfile &&
           left.VisibleNormalProposal == right.VisibleNormalProposal &&
           left.OpticalWavelengthWorld == right.OpticalWavelengthWorld &&
           left.OpticalConnection == right.OpticalConnection && left.OpticalSpectrum == right.OpticalSpectrum &&
           left.OpticalPathSampling == right.OpticalPathSampling &&
           left.OpticalLightSampling == right.OpticalLightSampling &&
           left.OpticalPolarization == right.OpticalPolarization &&
           left.HasOpticalAnalyzer == right.HasOpticalAnalyzer &&
           left.HasOpticalLightPolarizer == right.HasOpticalLightPolarizer &&
           left.OpticalAnalyzerAxisWorld == right.OpticalAnalyzerAxisWorld &&
           left.OpticalLightPolarizerAxisWorld == right.OpticalLightPolarizerAxisWorld &&
           left.OpticalAnalyzerEllipticity == right.OpticalAnalyzerEllipticity &&
           left.OpticalLightPolarizerEllipticity == right.OpticalLightPolarizerEllipticity &&
           left.OpticalEdgeBoundary == right.OpticalEdgeBoundary && left.HasOpticalPlate == right.HasOpticalPlate &&
           left.OpticalPlateNormalWorld == right.OpticalPlateNormalWorld &&
           left.OpticalPlateAxisWorld == right.OpticalPlateAxisWorld &&
           left.OpticalPlateOrdinaryIndex == right.OpticalPlateOrdinaryIndex &&
           left.OpticalPlateExtraordinaryIndex == right.OpticalPlateExtraordinaryIndex &&
           left.OpticalPlateThicknessWorld == right.OpticalPlateThicknessWorld &&
           left.MediumOrNull == right.MediumOrNull && left.StrandsOrNull == right.StrandsOrNull &&
           left.AtmosphereBackgroundOrNull == right.AtmosphereBackgroundOrNull &&
           left.ProbeRays.GetDataOrNull() == right.ProbeRays.GetDataOrNull() &&
           left.ProbeRays.GetSize() == right.ProbeRays.GetSize();
}
bool SameGpuTexture(const rhi::TextureCpuContent& a, const rhi::TextureCpuContent& b) noexcept
{
    return a.Bytes == b.Bytes && a.Width == b.Width && a.Height == b.Height && a.RowPitch == b.RowPitch &&
           a.Format == b.Format;
}
/// First float4 word of a texture frozen in place in words (FreezeMaterialGraphRayScene): its tight RGBA8 rows start
/// on a word boundary inside words. False for any other texture, which PackGpuScene copies instead.
bool TryFindFrozenTexelWord(const rhi::TextureCpuContent& image,
                            const Array<math::Vector4>& words,
                            usize& outWord) noexcept
{
    if (image.Bytes == nullptr || words.IsEmpty() == true ||
        uint64{image.RowPitch} != uint64{image.Width} * RGBA8_TEXEL_BYTES)
    {
        return false;
    }
    const usize first = reinterpret_cast<usize>(words.GetData());
    const usize address = reinterpret_cast<usize>(image.Bytes);
    const uint64 wordsBytes = uint64{words.GetSize()} * sizeof(math::Vector4);
    const uint64 imageBytes = uint64{image.RowPitch} * image.Height;
    if (address < first || (address - first) % sizeof(math::Vector4) != 0 || address - first > wordsBytes ||
        imageBytes > wordsBytes - (address - first))
    {
        return false;
    }
    outWord = (address - first) / sizeof(math::Vector4);
    return true;
}
/// Pack a catalog CDF by grouping the existing area-times-luminance triangle tickets.
void PackMeshPowerSelection(const ReferenceJob& job, math::Vector4* inoutBoundsWords) noexcept
{
    const usize meshCount = job.ShaderEmitters.GetSize();
    if (meshCount < 2 || job.Scene.EmitterCdf.GetSize() == 0)
    {
        return;
    }
    const uint32 triangleTotal = job.Scene.EmitterCdf[job.Scene.EmitterCdf.GetSize() - 1];
    if (triangleTotal == 0)
    {
        return;
    }
    // Leave room for one environment source. Every analytic and environment light gets one equal
    // share, and the mesh lights split meshCount shares. Reserve one ticket per mesh for support.
    const uint64 sourceCapacity = uint64(meshCount) + job.Description.LightCount + 1;
    const uint64 ticketsPerSource = uint64{~uint32{0}} / sourceCapacity;
    const uint64 weightedTickets = meshCount * (ticketsPerSource - 1);
    for (usize i = 0; i < meshCount; ++i)
    {
        const math::Vector4& emitter = job.ShaderEmitters[i];
        const usize lastTriangle = static_cast<usize>(emitter.X) + static_cast<usize>(emitter.Y) - 1;
        const uint64 cumulative = i + 1 + weightedTickets * job.Scene.EmitterCdf[lastTriangle] / triangleTotal;
        inoutBoundsWords[i * LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_WORDS + LUDUS_GPU_PREVIEW_EMITTER_METADATA_WORD].Y =
            GpuBits(static_cast<uint32>(cumulative));
    }
}
/// Packed words of one closure program; see LUDUS_GPU_PREVIEW_PROGRAM_HEADER_WORDS.
[[nodiscard]] usize CountGpuProgramWords(const content::scene_format::MaterialProgram& program) noexcept
{
    return LUDUS_GPU_PREVIEW_PROGRAM_HEADER_WORDS + program.ConstantCount + program.InstructionCount +
           usize{program.LobeCount} * LUDUS_GPU_PREVIEW_PROGRAM_LOBE_WORDS;
}
/// Pack a valid closure program into CountGpuProgramWords consecutive words.
void PackGpuProgram(const content::scene_format::MaterialProgram& program, math::Vector4* outWords) noexcept
{
    outWords[0] = {GpuBits(program.InstructionCount), GpuBits(program.LobeCount), GpuBits(program.ConstantCount), 0};
    usize word = LUDUS_GPU_PREVIEW_PROGRAM_HEADER_WORDS;
    for (usize constant = 0; constant < program.ConstantCount; ++constant)
    {
        const StaticArray<float32, content::scene_format::MATERIAL_PROGRAM_COMPONENTS>& value =
            program.Constants[constant];
        outWords[word] = {value[0], value[1], value[2], 0};
        ++word;
    }
    for (usize index = 0; index < program.InstructionCount; ++index)
    {
        const content::scene_format::MaterialProgramInstruction& instruction = program.Instructions[index];
        outWords[word] = {
            GpuBits(static_cast<uint32>(instruction.Opcode)),
            GpuBits(uint32{instruction.Destination}),
            GpuBits(uint32{instruction.OperandA}),
            GpuBits(uint32{instruction.OperandB} |
                    (uint32{instruction.OperandC} << LUDUS_GPU_PREVIEW_PROGRAM_OPERAND_SHIFT)),
        };
        ++word;
    }
    for (usize index = 0; index < program.LobeCount; ++index)
    {
        const content::scene_format::MaterialProgramLobe& lobe = program.Lobes[index];
        outWords[word] = {GpuBits(static_cast<uint32>(lobe.Operation)),
                          GpuBits(uint32{lobe.WeightRegister}),
                          GpuBits(uint32{lobe.RoughnessRegister}),
                          lobe.Power};
        outWords[word + 1] = {lobe.Eta[0], lobe.Eta[1], lobe.Eta[2], 0};
        outWords[word + 2] = {lobe.K[0], lobe.K[1], lobe.K[2], 0};
        word += LUDUS_GPU_PREVIEW_PROGRAM_LOBE_WORDS;
    }
}
/// Write one analytic surface's LUDUS_GPU_PREVIEW_ANALYTIC_WORDS words (renderer_gpu_preview_layout.h).
void PackGpuAnalyticSurface(const internal::ReferenceAnalyticSurface& analytic, math::Vector4* outWords) noexcept
{
    const AnalyticSurface& surface = analytic.Surface;
    const math::Affine3& map = surface.ShapeToWorld;
    content::scene_format::PlanarMaskBoundaries mask;
    if (surface.Kind == AnalyticSurfaceKind::PlanarMask)
    {
        mask = content::scene_format::GetPlanarMaskBoundaries(surface.Mask);
    }
    static_assert(content::scene_format::MAX_PLANAR_MASK_BOUNDARIES == LUDUS_GPU_PREVIEW_ANALYTIC_ROW_BOUNDARIES + 1);
    // The inverse transpose's columns are the inverse's rows.
    outWords[0] = GpuVector(analytic.NormalWorldMatrix.Columns[0]);
    outWords[1] = GpuVector(analytic.NormalWorldMatrix.Columns[1]);
    outWords[2] = GpuVector(analytic.NormalWorldMatrix.Columns[2]);
    for (uint32 index = 0; index < LUDUS_GPU_PREVIEW_ANALYTIC_ROW_BOUNDARIES; ++index)
    {
        outWords[index].W = mask.ValuesLocal[index];
    }
    outWords[LUDUS_GPU_PREVIEW_ANALYTIC_IDENTITY_WORD] = {
        GpuBits(static_cast<uint32>(surface.Kind) | (mask.Count << LUDUS_GPU_PREVIEW_ANALYTIC_BOUNDARY_SHIFT) |
                (mask.IsOpenBelow == true ? LUDUS_GPU_PREVIEW_ANALYTIC_OPEN_BELOW : 0U)),
        GpuBits(analytic.Instance),
        GpuBits(static_cast<uint32>(surface.SourceId)),
        GpuBits(static_cast<uint32>(surface.SourceId >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT))};
    math::Vector4* shapeToWorld = outWords + LUDUS_GPU_PREVIEW_ANALYTIC_SHAPE_TO_WORLD_WORD;
    shapeToWorld[0] = {map.Columns[0].X, map.Columns[1].X, map.Columns[2].X, map.Translation.X};
    shapeToWorld[1] = {map.Columns[0].Y, map.Columns[1].Y, map.Columns[2].Y, map.Translation.Y};
    shapeToWorld[2] = {map.Columns[0].Z, map.Columns[1].Z, map.Columns[2].Z, map.Translation.Z};
    outWords[LUDUS_GPU_PREVIEW_ANALYTIC_MATERIAL_WORD] = {GpuBits(analytic.SurfaceIndex),
                                                          GpuBits(surface.MaterialIndex),
                                                          GpuBits(analytic.MaterialKind),
                                                          mask.ValuesLocal[LUDUS_GPU_PREVIEW_ANALYTIC_ROW_BOUNDARIES]};
}
Status PackGpuScene(const ReferenceJob& job,
                    bool shouldPackVisibility,
                    bool shouldPartitionNativeOpacity,
                    usize budget,
                    Array<math::Vector4>& data,
                    Array<math::Vector4>& texels,
                    BorrowedView<const math::Vector4>& outTexelView,
                    internal::GpuPreviewUniform& outUniform,
                    SceneShaderDiagnostics* diagnosticsOrNull) noexcept
{
    const internal::ReferenceSceneData& scene = job.Scene;
    if (scene.EmitterCdf.GetSize() != scene.Emitters.GetSize())
    {
        return Status::InvalidDescription; // Kernels select emitters through the packed CDF.
    }
    const uint64 visibilityWide = uint64(scene.Triangles.GetSize()) * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    const uint64 nodesWide = visibilityWide + (shouldPackVisibility == true ? scene.Triangles.GetSize() : 0);
    const uint64 orderWide = nodesWide + uint64(scene.Nodes.GetSize()) * 3;
    const uint64 emittersWide = orderWide + scene.Order.GetSize();
    if (job.ShaderEmitterBounds.GetSize() != job.ShaderEmitters.GetSize())
    {
        return Status::InvalidDescription;
    }
    const uint64 surfacesWide = emittersWide + scene.Emitters.GetSize() +
                                uint64(job.ShaderEmitters.GetSize()) * (1 + LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_WORDS);
    const uint64 lightsWide = surfacesWide + uint64(scene.InstanceCount) * LUDUS_GPU_PREVIEW_SURFACE_WORDS;
    const uint64 luminairesWide = lightsWide + uint64(job.Description.LightCount) * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
    const uint64 environmentWide = luminairesWide + LUDUS_GPU_PREVIEW_LUMINAIRE_HEADER_WORDS +
                                   uint64(job.LuminaireCount) * LUDUS_GPU_PREVIEW_LUMINAIRE_WORDS;
    const uint64 programsWide =
        environmentWide +
        (job.EnvironmentOrNull != nullptr
             ? LUDUS_GPU_PREVIEW_ENVIRONMENT_HEADER_WORDS + job.EnvironmentOrNull->Pixels.GetSize() +
                   uint64(job.EnvironmentOrNull->SamplingRows.GetSize()) * LUDUS_GPU_PREVIEW_ENVIRONMENT_ROW_WORDS
             : 0);
    uint64 programWords = 0;
    for (usize i = 0; i < scene.InstanceCount; ++i)
    {
        const internal::ReferenceSurfaceData& surface = *scene.Instances[i].Surface;
        if (surface.Bsdf.Scattering.Model == content::scene_format::MaterialModel::Program)
        {
            programWords += CountGpuProgramWords(surface.Program);
        }
    }
    const uint64 analyticsWide = programsWide + programWords;
    const uint64 voxelsWide = analyticsWide + uint64(job.AnalyticSurfaces.GetSize()) * LUDUS_GPU_PREVIEW_ANALYTIC_WORDS;
    // A Voxel kernel can also render a scene with no grids. It reads a zero-count descriptor there. The same word leads
    // to the bounded fields, and holds zero for a scene without them.
    const usize voxelWords = math::Max(job.VoxelWords.GetSize(), usize{1});
    // Append finite sides after the existing directories. No offsets in older scenes change.
    const uint64 contoursWide = voxelsWide + voxelWords + job.FieldWords.GetSize();
    uint64 sizeWide = contoursWide;
    for (const internal::ReferenceAnalyticSurface& analytic : job.AnalyticSurfaces)
    {
        if (analytic.Surface.Kind == AnalyticSurfaceKind::PlanarMask)
        {
            sizeWide += analytic.Surface.Mask.SegmentCount;
        }
    }
    if (sizeWide > ~uint32{0})
    {
        return Status::CapacityExceeded;
    }
    const usize nodes = static_cast<usize>(nodesWide), order = static_cast<usize>(orderWide);
    const usize emitters = static_cast<usize>(emittersWide), surfaces = static_cast<usize>(surfacesWide);
    const usize dataSize = math::Max(static_cast<usize>(sizeWide), usize{1});
    usize size = 0;
    Array<usize> textures;
    const usize textureCount = scene.InstanceCount * LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE;
    const uint64 textureOffsetBytes = uint64{textureCount} * sizeof(usize);
    const auto getImage = [&scene](usize index) noexcept -> const rhi::TextureCpuContent& {
        const internal::ReferenceInstance& instance = scene.Instances[index / LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE];
        return index % LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE == 0   ? instance.Texture
               : index % LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE == 1 ? instance.SurfaceMap
                                                                     : instance.EmissionMap;
    };
    if (textureOffsetBytes > budget || textures.TryResize(textureCount) == false)
    {
        return textureOffsetBytes > budget ? internal::RejectSceneMemory(diagnosticsOrNull,
                                                                         SceneMemoryBudget::CpuScratch,
                                                                         textureOffsetBytes,
                                                                         budget)
                                           : Status::OutOfMemory;
    }
    // A frozen graph scene already holds every texture in the packed layout; its words upload in place, so the scratch
    // needs no second copy of the texels. Any other texture means the texels are copied as before.
    bool areTexelsFrozen = job.ShaderTexelWords.IsEmpty() == false;
    for (usize i = 0; i < textureCount; ++i)
    {
        usize word = 0;
        if (getImage(i).Bytes != nullptr && TryFindFrozenTexelWord(getImage(i), job.ShaderTexelWords, word) == false)
        {
            areTexelsFrozen = false;
        }
        textures[i] = word;
    }
    for (usize i = 0; areTexelsFrozen == false && i < textureCount; ++i)
    {
        const rhi::TextureCpuContent& image = getImage(i);
        textures[i] = size;
        if (image.Bytes == nullptr)
        {
            continue;
        }
        bool isShared = false;
        for (usize j = 0; j < i; ++j)
        {
            if (getImage(j).Bytes != nullptr && SameGpuTexture(image, getImage(j)))
            {
                textures[i] = textures[j];
                isShared = true;
                break;
            }
        }
        if (isShared == false)
        {
            const uint64 words = (uint64(image.Width) * image.Height + 3) / 4;
            usize added = 0;
            if (foundation::TryIntegerCast(words, added) == false || foundation::TryAdd(size, added, size) == false)
            {
                return Status::CapacityExceeded;
            }
        }
    }
    // A float4 offset is serialized as uint32; every allocation is bounded before narrowing.
    if (areTexelsFrozen == true)
    {
        size = job.ShaderTexelWords.GetSize();
    }
    if (size == 0)
    {
        size = 1;
    }
    if (size > ~uint32{0})
    {
        return Status::CapacityExceeded;
    }
    const uint64 copiedTexelWords = areTexelsFrozen == true ? 0 : uint64{size};
    const uint64 requiredBytes =
        (copiedTexelWords + dataSize) * sizeof(math::Vector4) + uint64{textures.GetSize()} * sizeof(usize);
    if (requiredBytes > budget)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull, SceneMemoryBudget::CpuScratch, requiredBytes, budget);
    }
    if (data.TryResize(dataSize) == false || texels.TryResize(static_cast<usize>(copiedTexelWords)) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < scene.Triangles.GetSize(); ++i)
    {
        const internal::ReferenceTriangle& t = scene.Triangles[i];
        math::Vector4* out = data.GetData() + i * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
        out[0] = GpuVector(t.Positions[0], GpuBits(t.Instance));
        out[1] = GpuVector(t.Positions[1], t.Area);
        out[2] = GpuVector(t.Positions[2], GpuBits(t.Primitive));
        for (usize corner = 0; corner < 3; ++corner)
        {
            out[3 + corner] = GpuVector(t.Normals[corner]);
        }
        out[6] = {t.Uvs[0].X, t.Uvs[0].Y, t.Uvs[1].X, t.Uvs[1].Y};
        out[7] = {t.Uvs[2].X, t.Uvs[2].Y, 0, 0};
        out[LUDUS_GPU_PREVIEW_GEOMETRIC_NORMAL_WORD] = GpuVector(t.GeometricNormal, GpuBits(t.ShaderSlot));
        out[LUDUS_GRAPH_EMITTER_WORD] = GpuVector(t.Error, GpuBits(t.ShaderEmitter));
        out[LUDUS_GRAPH_INSTANCE_WORD].W = GpuBits(t.ShaderInstance);
        out[LUDUS_GRAPH_MATERIAL_WORD].W = GpuBits(t.ShaderMaterial);
        out[LUDUS_GRAPH_MATERIAL_KIND_WORD].W = GpuBits(t.ShaderMaterialKind);
        out[LUDUS_GRAPH_SOURCE_WORD].Z = GpuBits(static_cast<uint32>(t.ShaderSourceId));
        out[LUDUS_GRAPH_SOURCE_WORD].W =
            GpuBits(static_cast<uint32>(t.ShaderSourceId >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT));
        for (usize corner = 0; corner < 3; ++corner)
        {
            out[10 + corner] = t.Tangents[corner];
            out[13 + corner] = t.Colors[corner];
        }
    }
    if (shouldPackVisibility == true)
    {
        // A sorted identity indirection preserves material-slot packing and native BVH order.
        // Thanks to Burns and Hunt, "The Visibility Buffer: A Cache-Friendly Approach to Deferred
        // Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ : defer surface
        // reconstruction through triangle/instance identity rather than evaluated material channels.
        math::Vector4* visibility = data.GetData() + static_cast<usize>(visibilityWide);
        for (usize index = 0; index < scene.Triangles.GetSize(); ++index)
        {
            const internal::ReferenceTriangle& triangle = scene.Triangles[index];
            visibility[index] = {GpuBits(triangle.ShaderInstance),
                                 GpuBits(triangle.Primitive),
                                 GpuBits(static_cast<uint32>(index)),
                                 GpuBits(triangle.ShaderDraw)};
        }
        const auto isEarlier = [](const math::Vector4& left, const math::Vector4& right) noexcept {
            uint32 leftInstance = 0;
            uint32 rightInstance = 0;
            uint32 leftPrimitive = 0;
            uint32 rightPrimitive = 0;
            std::memcpy(&leftInstance, &left.X, sizeof(leftInstance));
            std::memcpy(&rightInstance, &right.X, sizeof(rightInstance));
            std::memcpy(&leftPrimitive, &left.Y, sizeof(leftPrimitive));
            std::memcpy(&rightPrimitive, &right.Y, sizeof(rightPrimitive));
            return leftInstance < rightInstance || (leftInstance == rightInstance && leftPrimitive < rightPrimitive);
        };
        Sort(visibility, scene.Triangles.GetSize(), isEarlier);
    }
    for (usize i = 0; i < scene.Nodes.GetSize(); ++i)
    {
        const internal::ReferenceBvhNode& n = scene.Nodes[i];
        math::Vector4* out = data.GetData() + nodes + i * 3;
        out[0] = GpuVector(n.Bounds.Min, GpuBits(n.Left));
        out[1] = GpuVector(n.Bounds.Max, GpuBits(n.Right));
        out[2] = {GpuBits(n.First), GpuBits(n.Count), GpuBits(n.SplitAxis), 0};
    }
    internal::PackGpuPreviewRayOrder(scene, shouldPartitionNativeOpacity, data.GetData() + order);
    if (internal::PackReferenceEmitterSelection(scene, {data.GetData() + emitters, scene.Emitters.GetSize()}) == false)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < job.ShaderEmitters.GetSize(); ++i)
    {
        data[emitters + scene.Emitters.GetSize() + i] = job.ShaderEmitters[i];
    }
    math::Vector4* boundsWords = data.GetData() + emitters + scene.Emitters.GetSize() + job.ShaderEmitters.GetSize();
    for (usize i = 0; i < job.ShaderEmitterBounds.GetSize(); ++i)
    {
        const internal::ReferenceEmitterBounds& bounds = job.ShaderEmitterBounds[i];
        math::Vector4* out = boundsWords + i * LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_WORDS;
        out[0] = GpuVector(bounds.SphereWorld.Center, bounds.SphereWorld.Radius);
        out[1] = GpuVector(bounds.NormalAxisWorld, bounds.CosConeHalfAngle);
        out[LUDUS_GPU_PREVIEW_EMITTER_METADATA_WORD] =
            {GpuBits(bounds.IsEmissionTwoSided == true ? LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_TWO_SIDED : 0U), 0, 0, 0};
    }
    PackMeshPowerSelection(job, boundsWords);
    usize nextProgram = static_cast<usize>(programsWide);
    for (usize i = 0; i < scene.InstanceCount; ++i)
    {
        const internal::ReferenceInstance& instance = scene.Instances[i];
        const internal::ReferenceSurfaceData& surface = *instance.Surface;
        math::Vector4* surfaceWords = data.GetData() + surfaces + i * LUDUS_GPU_PREVIEW_SURFACE_WORDS;
        const content::scene_format::MaterialScattering& scattering = surface.Bsdf.Scattering;
        surfaceWords[LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD] = {scattering.Eta[0],
                                                               scattering.Eta[1],
                                                               scattering.Eta[2],
                                                               GpuBits(static_cast<uint32>(scattering.Model))};
        surfaceWords[LUDUS_GPU_PREVIEW_SCATTERING_K_WORD] = {scattering.K[0],
                                                             scattering.K[1],
                                                             scattering.K[2],
                                                             scattering.AlphaU};
        uint32 programWord = 0;
        if (scattering.Model == content::scene_format::MaterialModel::Program)
        {
            programWord = static_cast<uint32>(nextProgram);
            PackGpuProgram(surface.Program, data.GetData() + nextProgram);
            nextProgram += CountGpuProgramWords(surface.Program);
        }
        surfaceWords[LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD] = {scattering.AlphaV,
                                                                 scattering.CoatingEta,
                                                                 scattering.CoatingThickness,
                                                                 GpuBits(programWord)};
        surfaceWords[LUDUS_GPU_PREVIEW_BASE_COLOR_WORD] = GpuVector(surface.Bsdf.BaseColor, surface.Bsdf.Metallic);
        surfaceWords[LUDUS_GPU_PREVIEW_ROUGHNESS_WORD] =
        {
            .X = surface.Bsdf.Roughness,
            .Y = surface.AlphaCutoff,
            .Z = GpuBits(instance.Texture.Width),
            .W = GpuBits(instance.Texture.Height),
        };
        surfaceWords[LUDUS_GPU_PREVIEW_TINT_WORD] = surface.Tint;
        surfaceWords[LUDUS_GPU_PREVIEW_UV_TRANSFORM_WORD] = surface.UvTransform;
        surfaceWords[LUDUS_GPU_PREVIEW_EMISSION_WORD] =
            GpuVector(surface.Emission, GpuBits(surface.HasTexture == true ? 1U : 0U));
        const uint32 flags =
            (surface.Sampler.Filter == rhi::RasterFilter::Linear ? LUDUS_GPU_PREVIEW_TEXTURE_LINEAR_FLAG : 0U) |
            (surface.Sampler.U == rhi::RasterAddress::Repeat ? LUDUS_GPU_PREVIEW_TEXTURE_REPEAT_U_FLAG : 0U) |
            (surface.Sampler.V == rhi::RasterAddress::Repeat ? LUDUS_GPU_PREVIEW_TEXTURE_REPEAT_V_FLAG : 0U) |
            (instance.Texture.Format == rhi::RasterFormat::Rgba8Srgb ? LUDUS_GPU_PREVIEW_TEXTURE_SRGB_FLAG : 0U);
        surfaceWords[LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD] =
        {
            .X = GpuBits(static_cast<uint32>(textures[i * LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE])),
            .Y = GpuBits(flags),
            .Z = GpuBits(surface.Alpha == MaterialAlpha::Masked ? 1U : 0U),
            .W = GpuBits(surface.IsEmissionTwoSided == true ? 1U : 0U),
        };
        surfaceWords[LUDUS_GPU_PREVIEW_SURFACE_MAP_WORD] =
        {
            .X = surface.NormalScale,
            .Y = GpuBits(instance.SurfaceMap.Width),
            .Z = GpuBits(instance.SurfaceMap.Height),
            .W = GpuBits(surface.HasSurfaceMap == true ? 1U : 0U),
        };
        surfaceWords[LUDUS_GPU_PREVIEW_SURFACE_OPTIONS_WORD] =
        {
            .X = GpuBits(static_cast<uint32>(textures[i * LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE + 1])),
            .Y = GpuBits(flags & LUDUS_GPU_PREVIEW_TEXTURE_SAMPLER_FLAGS),
            .Z = GpuBits(surface.AreAuthoredInputsEnabled == true ? 1U : 0U),
            .W = GpuBits(static_cast<uint32>(scattering.IndexSpectrum)),
        };
        surfaceWords[LUDUS_GPU_PREVIEW_EMISSION_MAP_WORD] =
        {
            .X = GpuBits(static_cast<uint32>(textures[i * LUDUS_GPU_PREVIEW_TEXTURES_PER_SURFACE + 2])),
            .Y = GpuBits((flags & LUDUS_GPU_PREVIEW_TEXTURE_SAMPLER_FLAGS) |
                         (instance.EmissionMap.Format == rhi::RasterFormat::Rgba8Srgb
                              ? LUDUS_GPU_PREVIEW_TEXTURE_SRGB_FLAG
                              : 0U)),
            .Z = GpuBits(instance.EmissionMap.Width),
            .W = GpuBits(instance.EmissionMap.Height),
        };
    }
    for (usize i = 0; areTexelsFrozen == false && i < textureCount; ++i)
    {
        const rhi::TextureCpuContent& image = getImage(i);
        if (image.Bytes == nullptr)
        {
            continue;
        }
        bool isShared = false;
        for (usize j = 0; j < i; ++j)
        {
            isShared = isShared || (textures[j] == textures[i] && getImage(j).Bytes != nullptr);
        }
        if (isShared)
        {
            continue;
        }
        for (usize y = 0; y < image.Height; ++y)
        {
            for (usize x = 0; x < image.Width; ++x)
            {
                uint32 word = 0;
                if (foundation::TryReadLittleEndian(
                        {image.Bytes + y * image.RowPitch + x * RGBA8_TEXEL_BYTES, RGBA8_TEXEL_BYTES},
                        word) == false)
                {
                    return Status::InvalidDescription;
                }
                const usize pixel = y * image.Width + x;
                math::Vector4& v = texels[textures[i] + pixel / 4];
                const float32 bits = GpuBits(word);
                switch (pixel % 4)
                {
                    case 0:
                        v.X = bits;
                        break;
                    case 1:
                        v.Y = bits;
                        break;
                    case 2:
                        v.Z = bits;
                        break;
                    default:
                        v.W = bits;
                        break;
                }
            }
        }
    }
    for (usize i = 0; i < job.Description.LightCount; ++i)
    {
        const DirectLight& light = internal::GetOrderedReferenceLight(job, i);
        math::Vector4* outLight = data.GetData() + static_cast<usize>(lightsWide) + i * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
        outLight[0] = GpuVector(light.Color * light.Intensity, static_cast<float32>(light.Kind));
        outLight[1] = GpuVector(light.Position, light.Range);
        outLight[2] = GpuVector(light.Direction, light.OuterCos);
        // A directional light has no cone: its X holds the coherence width instead of the inner cosine.
        outLight[LUDUS_GRAPH_LIGHT_SOURCE_WORD] = {
            light.Kind == LightKind::Directional ? light.CoherenceWidthMeters : light.InnerCos,
            GpuBits(static_cast<uint32>(light.SourceId)),
            GpuBits(static_cast<uint32>(light.SourceId >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT)),
            light.AngularRadiusRadians};
    }
    data[static_cast<usize>(luminairesWide)] = {GpuBits(job.LuminaireCount),
                                                job.Description.EnvironmentCoherenceWidthMeters,
                                                GpuBits(static_cast<uint32>(job.AnalyticSurfaces.GetSize())),
                                                GpuBits(static_cast<uint32>(analyticsWide))};
    data[static_cast<usize>(voxelsWide)] = {};
    for (usize i = 0; i < job.VoxelWords.GetSize(); ++i)
    {
        data[static_cast<usize>(voxelsWide) + i] = job.VoxelWords[i];
    }
    constexpr uint32 W_COMPONENT = 3U;
    static_assert(LUDUS_FIELD_DIRECTORY_COMPONENT == W_COMPONENT,
                  "The field directory's offset is written to W below.");
    static_assert(LUDUS_FIELD_DIRECTORY_COMPONENT != LUDUS_DETECTOR_DIRECTORY_COMPONENT,
                  "The field directory and the detector need separate offsets in the voxel directory's first word.");
    data[static_cast<usize>(voxelsWide)].W =
        GpuBits(job.FieldWords.IsEmpty() == true ? 0U : static_cast<uint32>(voxelWords));
    for (usize i = 0; i < job.FieldWords.GetSize(); ++i)
    {
        data[static_cast<usize>(voxelsWide) + voxelWords + i] = job.FieldWords[i];
    }
    uint32 segmentWord = static_cast<uint32>(contoursWide);
    for (usize i = 0; i < job.AnalyticSurfaces.GetSize(); ++i)
    {
        math::Vector4* words =
            data.GetData() + static_cast<usize>(analyticsWide) + i * LUDUS_GPU_PREVIEW_ANALYTIC_WORDS;
        PackGpuAnalyticSurface(job.AnalyticSurfaces[i], words);
        const AnalyticSurface& surface = job.AnalyticSurfaces[i].Surface;
        if (surface.Kind == AnalyticSurfaceKind::PlanarMask && surface.Mask.SegmentCount != 0)
        {
            words[0].W = GpuBits(segmentWord);
            words[1].W = GpuBits(surface.Mask.SegmentCount);
            words[2].W = surface.Mask.IsOccupiedAtInfinity == true ? 1.0F : 0.0F;
            for (uint32 index = 0; index < surface.Mask.SegmentCount; ++index)
            {
                const content::scene_format::PlanarMaskSegment& edge = surface.Mask.Segments[index];
                data[segmentWord++] = {edge.BeginU, edge.BeginV, edge.EndU, edge.EndV};
            }
        }
    }
    for (usize i = 0; i < job.LuminaireCount; ++i)
    {
        const PanelLuminaire& luminaire = job.Luminaires[i];
        math::Vector4* outLuminaire = data.GetData() + static_cast<usize>(luminairesWide) +
                                      LUDUS_GPU_PREVIEW_LUMINAIRE_HEADER_WORDS + i * LUDUS_GPU_PREVIEW_LUMINAIRE_WORDS;
        outLuminaire[0] = GpuVector(luminaire.CenterWorld, luminaire.HalfExtentWorld);
        outLuminaire[1] = GpuVector(luminaire.TangentWorld, luminaire.RadianceScale);
        outLuminaire[2] = GpuVector(luminaire.BitangentWorld, luminaire.BeamWidth);
        outLuminaire[LUDUS_GPU_PREVIEW_LUMINAIRE_BEAM_WORD] = {luminaire.BeamSteering,
                                                               luminaire.BeamSpread,
                                                               luminaire.BeamTwist,
                                                               0};
    }
    internal::WriteGpuPreviewCaptureUniform(job.Description, job.ClipToEye, outUniform);
    outUniform.Dimensions[2] = job.Description.MaxDepth;
    constexpr usize FOURTH_COMPONENT = 3;
    constexpr usize RANDOM_KEY_WORD_BITS = 32;
    constexpr uint32 CENTER_RAYS_FLAG = 4;
    outUniform.Dimensions[FOURTH_COMPONENT] = job.Description.RouletteDepth;
    outUniform.Offsets[0] = static_cast<uint32>(nodes);
    outUniform.Offsets[1] = static_cast<uint32>(order);
    outUniform.Offsets[2] = static_cast<uint32>(emitters);
    outUniform.Offsets[FOURTH_COMPONENT] = static_cast<uint32>(surfaces);
    if (job.EnvironmentOrNull != nullptr)
    {
        const internal::EnvironmentData& environment = *job.EnvironmentOrNull;
        const usize start = static_cast<usize>(environmentWide);
        const usize rowCount = environment.SamplingRows.GetSize();
        data[start] = {GpuBits(environment.Width),
                       GpuBits(environment.Height),
                       GpuBits(static_cast<uint32>(rowCount)),
                       0};
        const usize firstTexel = start + LUDUS_GPU_PREVIEW_ENVIRONMENT_HEADER_WORDS;
        for (usize pixel = 0; pixel < environment.Pixels.GetSize(); ++pixel)
        {
            data[firstTexel + pixel] = environment.Pixels[pixel];
            if (rowCount == 0)
            {
                data[firstTexel + pixel].W =
                    environment.Weight > 0
                        ? static_cast<float32>(environment.Distribution[pixel] / environment.Weight)
                        : static_cast<float32>(pixel + 1) / static_cast<float32>(environment.Pixels.GetSize());
            }
        }
        const usize firstRow = firstTexel + environment.Pixels.GetSize();
        for (usize row = 0; row < rowCount; ++row)
        {
            const internal::EnvironmentSamplingRow& source = environment.SamplingRows[row];
            data[firstRow + row * LUDUS_GPU_PREVIEW_ENVIRONMENT_ROW_WORDS] = {source.TexelSolidAngle,
                                                                              0,
                                                                              0,
                                                                              static_cast<float32>(source.EndTicket)};
        }
        outUniform.SurfaceLayout[FOURTH_COMPONENT] =
            static_cast<uint32>(environmentWide) + 1; // Zero denotes absent; offset zero remains representable.
    }
    outUniform.Counts[0] = static_cast<uint32>(scene.Triangles.GetSize());
    outUniform.Counts[1] = static_cast<uint32>(scene.Nodes.GetSize());
    outUniform.Counts[2] = static_cast<uint32>(scene.Emitters.GetSize());
    outUniform.Counts[FOURTH_COMPONENT] = static_cast<uint32>(job.Description.LightCount);
    outUniform.Sampling[0] = static_cast<uint32>(job.Key.Value);
    outUniform.Sampling[1] = static_cast<uint32>(job.Key.Value >> RANDOM_KEY_WORD_BITS);
    outUniform.Sampling[2] = (job.Description.ReverseZ ? 1U : 0U) | (job.Description.InfiniteFar ? 2U : 0U) |
                             (job.Description.CenterRays == true ? CENTER_RAYS_FLAG : 0U);
    bool isOpaque = true;
    bool hasExtendedBsdf = false;
    for (usize i = 0; i < scene.InstanceCount; ++i)
    {
        const internal::ReferenceSurfaceData& surface = *scene.Instances[i].Surface;
        isOpaque = isOpaque == true && surface.Alpha == MaterialAlpha::Opaque;
        hasExtendedBsdf =
            hasExtendedBsdf == true ||
            content::scene_format::SupportsFixedDimensionReflection(surface.Bsdf.Scattering, surface.Program) == false;
    }
    outUniform.Sampling[2] |= isOpaque == true ? LUDUS_GPU_PREVIEW_OPAQUE_FLAG : 0;
    uint32 nativeOpaqueTriangleCount = 0;
    if (shouldPartitionNativeOpacity == true && scene.Order.IsEmpty() == false)
    {
        std::memcpy(&nativeOpaqueTriangleCount, &data[order].Y, sizeof(nativeOpaqueTriangleCount));
    }
    if (isOpaque == false && nativeOpaqueTriangleCount != 0)
    {
        outUniform.Sampling[2] |= LUDUS_GPU_PREVIEW_MIXED_OPACITY_FLAG;
    }
    outUniform.Environment =
        GpuVector(job.Description.Environment, GpuBits(static_cast<uint32>(job.ShaderEmitters.GetSize())));
    outUniform.Options.Z = GpuBits(static_cast<uint32>(scene.InstanceCount));
    outUniform.SurfaceLayout[0] = LUDUS_GPU_PREVIEW_SURFACE_WORDS;
    outUniform.SurfaceLayout[1] = static_cast<uint32>(lightsWide);
    outUniform.SurfaceLayout[2] = LUDUS_GPU_PREVIEW_KERNEL_VERSION;
    outUniform.Options.X = job.Description.SecondaryDistance;
    outUniform.Options.W = GpuBits(job.SceneData | (hasExtendedBsdf == true ? LUDUS_GRAPH_REQUIRES_EXTENDED_BSDF : 0u));
    outUniform.BoundsMinimumWorld = GpuVector(scene.Bounds.Min, GpuBits(static_cast<uint32>(job.SourceGeneration)));
    outUniform.BoundsMaximumWorld =
        GpuVector(scene.Bounds.Max,
                  GpuBits(static_cast<uint32>(job.SourceGeneration >> LUDUS_GRAPH_SOURCE_HIGH_SHIFT)));
    outTexelView = areTexelsFrozen == true ? BorrowedView<const math::Vector4>{job.ShaderTexelWords.GetData(),
                                                                               job.ShaderTexelWords.GetSize()}
                                           : BorrowedView<const math::Vector4>{texels.GetData(), texels.GetSize()};
    return Status::Ready;
}
rhi::BindingLayoutHandle GetGpuComputeLayout(const GpuPreviewState& state, const GpuPreviewRecord& job) noexcept
{
    return (job.HasNativeRayInvocation == true || job.IsRecordReadCompute == true) && state.NativeRecordBytes != 0
               ? state.RecordReadLayout
               : state.ComputeLayout;
}

// The compute bindings of a job, one per binding of the job's layout (GpuPreviewState::ComputeBindings), each chosen
// by its slot: the layout's order and optional slots (storage, visibility, ray path capture, LTC table, failure
// summary) then need no position arithmetic. parameters is the job's uniform or one row band's copy; failures is the
// failure summary of the camera history the bindings serve; externalInputs is the job's storage or a staged camera
// update's. Returns the binding count, or zero for a slot this
// renderer does not own.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): uniform and failure-summary buffers occupy distinct layout slots.
usize MakeGpuComputeBindings(
    const GpuPreviewState& state,
    const GpuPreviewRecord& job,
    rhi::BufferHandle parameters,
    rhi::BufferHandle failures,
    const internal::GpuPreviewExternalInputs& externalInputs,
    StaticArray<rhi::RasterBindingResource, internal::GPU_PREVIEW_COMPUTE_BINDING_CAPACITY>& outBindings) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const usize pixels = usize(job.Width) * job.Height;
    outBindings = {};
    for (usize index = 0; index < state.ComputeBindingCount; ++index)
    {
        const uint32 slot = state.ComputeBindings[index].Binding;
        rhi::RasterBindingResource& binding = outBindings[index];
        binding.Binding = slot;
        constexpr uint32 FIRST_TEXTURE = content::render_graph_format::FIRST_SHADER_TEXTURE_BINDING;
        if (slot >= FIRST_TEXTURE && slot - FIRST_TEXTURE < state.ShaderTextureCount)
        {
            const usize textureSlot = slot - FIRST_TEXTURE;
            const internal::GpuPreviewShaderTexture& texture = job.ShaderTextures[textureSlot];
            binding.Texture =
                rhi::IsNull(texture.Texture) == true ? state.DefaultShaderTextures[textureSlot].View : texture.View;
            continue;
        }
        namespace format = content::render_graph_format;
        if (slot >= format::FIRST_EXTERNAL_INPUT_BINDING)
        {
            const uint32 externalSlot = slot - format::FIRST_EXTERNAL_INPUT_BINDING;
            if (externalSlot >= state.ExternalInputCount)
            {
                return 0;
            }
            binding = {slot, externalInputs[externalSlot].Buffer, 0, externalInputs[externalSlot].Size};
            continue;
        }
        const uint32 sampledSlot = slot == format::FIRST_SAMPLED_TEXTURE_BINDING ? 0
                                   : slot >= format::FIRST_ADDITIONAL_SAMPLED_TEXTURE_BINDING
                                       ? slot - format::FIRST_ADDITIONAL_SAMPLED_TEXTURE_BINDING + 1
                                       : format::MAX_SAMPLED_TEXTURES;
        if (sampledSlot < state.SampledTextureCount)
        {
            const internal::GpuPreviewShaderTexture& texture = job.SampledTextures[sampledSlot];
            binding.Texture = rhi::IsNull(texture.Texture) == true ? state.DefaultColorInputView : texture.View;
            continue;
        }
        switch (slot)
        {
            case 0:
                binding = {slot, parameters, 0, sizeof(internal::GpuPreviewUniform)};
                break;
            case 1:
                binding = {slot, job.Data, 0, job.DataBytes};
                break;
            case 2:
                binding = {slot, job.Accumulation, 0, pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES};
                break;
            case LUDUS_GPU_PREVIEW_COLORS_BINDING:
                binding = {slot, job.Colors, 0, pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES};
                break;
            case LUDUS_GPU_PREVIEW_TEXELS_BINDING:
                binding = {slot, job.Texels, 0, job.TexelBytes};
                break;
            case LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING:
                binding.Scene = job.NativeScene;
                break;
            case LUDUS_GRAPH_BUFFER0_BINDING:
            case LUDUS_GRAPH_BUFFER1_BINDING: {
                if (state.HasPersistentBuffers == true)
                {
                    const GpuPreviewGraphBuffer& buffer = job.GraphBuffers[slot - LUDUS_GRAPH_BUFFER0_BINDING];
                    binding = {slot, buffer.Buffer, 0, buffer.Size};
                    break;
                }
                bool isFound = false;
                for (usize storage = 0; storage < job.Storage.GetCount(); ++storage)
                {
                    if (job.Storage.GetBinding(storage).Binding == slot)
                    {
                        binding = job.Storage.GetBinding(storage);
                        isFound = true;
                    }
                }
                if (isFound == false)
                {
                    return 0;
                }
                break;
            }
            case LUDUS_GRAPH_VISIBILITY_BINDING:
                binding.Texture = job.VisibilityView;
                break;
            case LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING:
                binding.Texture = job.VisibilityDepthView;
                break;
            case LUDUS_RAY_PATH_CAPTURE_BINDING:
                if (state.HasStorageTexture == true)
                {
                    binding.Texture = rhi::IsNull(job.StorageTexture) == true ? state.DefaultStorageTextureView
                                                                              : job.StorageTextureView;
                }
                else
                {
                    binding = {slot, job.RayPathCapture.Buffer, 0, job.RayPathCapture.Size};
                }
                break;
            case LUDUS_GRAPH_LTC_TABLE_BINDING:
                binding = {slot, state.LtcTable, 0, sizeof(internal::LTC_TABLE)};
                break;
            case LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING:
                // A kernel reads this table only when its scene carries it (RenderGraph::Update supplies one).
                if (job.WorldTables.AerialPerspectiveBytes == 0)
                {
                    return 0;
                }
                binding = {slot,
                           job.Data,
                           job.WorldTables.AerialPerspectiveOffset,
                           job.WorldTables.AerialPerspectiveBytes};
                break;
            case LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING:
                if (job.WorldTables.AtmosphereSkyBytes == 0)
                {
                    return 0;
                }
                binding = {slot, job.Data, job.WorldTables.AtmosphereSkyOffset, job.WorldTables.AtmosphereSkyBytes};
                break;
            case LUDUS_GRAPH_FAILURE_BINDING:
                binding = {slot, failures, 0, internal::GRAPH_FAILURE_BYTES};
                break;
            default:
                return 0;
        }
    }
    return state.ComputeBindingCount;
}
Status PollGraphShaderTextureView(rhi::DeviceHandle device, internal::GpuPreviewShaderTexture& inoutTexture) noexcept
{
    Status status = rhi::GetStatus(device, inoutTexture.Texture);
    if (status == Status::Ready && inoutTexture.HasView == false)
    {
        rhi::TextureViewDescription view;
        view.IsStorage = true;
        status = rhi::CreateTextureView(device, inoutTexture.Texture, view, inoutTexture.View);
        inoutTexture.HasView = Accepted(status);
    }
    return status == Status::Ready ? rhi::GetStatus(device, inoutTexture.View) : status;
}

/// Whether external input storage fills exactly the slots the kernel binds and aliases no storage the job writes.
bool AreExternalInputsBindable(const GpuPreviewState& state,
                               const internal::GpuPreviewExternalInputs& externalInputs,
                               BorrowedView<const GpuPreviewGraphBuffer> writable,
                               const GpuPreviewGraphBuffer& rayPathCapture) noexcept
{
    for (usize slot = 0; slot < externalInputs.GetSize(); ++slot)
    {
        const GpuPreviewGraphBuffer& input = externalInputs[slot];
        const bool isPresent = input.Buffer != rhi::BufferHandle{};
        if (isPresent != (slot < state.ExternalInputCount) || isPresent != (input.Size != 0) ||
            input.Size % LUDUS_GPU_PREVIEW_VECTOR_BYTES != 0 ||
            (isPresent == true && input.Buffer == rayPathCapture.Buffer))
        {
            return false;
        }
        for (const GpuPreviewGraphBuffer& buffer : writable)
        {
            if (isPresent == true && input.Buffer == buffer.Buffer)
            {
                return false;
            }
        }
    }
    return true;
}
bool AreExternalInputsBindable(const GpuPreviewState& state, const GpuPreviewGraphInvocation* invocationOrNull) noexcept
{
    // A kernel with external inputs runs only as a graph invocation, which names their storage.
    return invocationOrNull == nullptr ? state.ExternalInputCount == 0
                                       : AreExternalInputsBindable(state,
                                                                   invocationOrNull->ExternalInputs,
                                                                   invocationOrNull->Buffers,
                                                                   invocationOrNull->RayPathCapture);
}

/// Create a merged ray kernel. These kernels keep path and traversal state live across noinline calls, which
/// Metal's size optimization corrupted on an Apple M5, so they compile at Metal's default level.
Status CreateRayKernel(rhi::DeviceHandle device,
                       const rhi::RasterShaderDescription& description,
                       rhi::RasterShaderHandle& outShader) noexcept
{
    rhi::RasterShaderDescription kernel = description;
    kernel.ShouldUseMetalDefaultOptimization = true;
    return rhi::CreateRasterShader(device, kernel, outShader);
}

/// Finish a reserved job's creation once its ray scene is ready (defined after PollGpuJob).
Status
AdvanceGpuPreviewCreation(rhi::DeviceHandle device, GpuPreviewState& inoutState, GpuPreviewRecord& inoutJob) noexcept;
Status PollGpuJob(rhi::DeviceHandle device, GpuPreviewState& inoutState, GpuPreviewRecord& inoutJob) noexcept
{
    if (inoutJob.CreationOrNull.Get() != nullptr)
    {
        const Status created = AdvanceGpuPreviewCreation(device, inoutState, inoutJob);
        if (created != Status::Ready)
        {
            return created;
        }
    }
    if (inoutJob.Setup == Status::Pending)
    {
        const bool hasImage = inoutJob.WorkItemCount == 0 && rhi::IsNull(inoutJob.StorageTexture) == true &&
                              inoutJob.HasShaderOutputsOnly == false;
        const rhi::BufferHandle buffers[]{inoutJob.Data,
                                          inoutJob.Texels,
                                          inoutJob.Parameters,
                                          inoutJob.Accumulation,
                                          inoutJob.Colors};
        for (rhi::BufferHandle buffer : buffers)
        {
            const Status status = rhi::GetStatus(device, buffer);
            if (status != Status::Ready)
            {
                return Accepted(status) ? Status::Pending : (inoutJob.Setup = status);
            }
        }
        if (inoutState.HasFailureSummary == true)
        {
            const Status status = rhi::GetStatus(device, inoutJob.Failures);
            if (status != Status::Ready)
            {
                return Accepted(status) ? Status::Pending : (inoutJob.Setup = status);
            }
        }
        const Status storageStatus = inoutJob.Storage.Poll();
        if (storageStatus != Status::Ready)
        {
            return Accepted(storageStatus) == true ? Status::Pending : (inoutJob.Setup = storageStatus);
        }
        if (inoutState.HasNativeRayQueries == true)
        {
            if (inoutJob.IsNativeSceneCreated == false)
            {
                if (inoutJob.HasNativeGeometry == true)
                {
                    const Status geometryStatus = rhi::GetStatus(device, inoutJob.NativeGeometry);
                    if (geometryStatus != Status::Ready)
                    {
                        return Accepted(geometryStatus) == true ? Status::Pending : (inoutJob.Setup = geometryStatus);
                    }
                }
                const rhi::RayInstanceDescription instance
                {
                    .Geometry = inoutJob.NativeGeometry,
                    .AlphaMasked = (inoutJob.Uniform.Sampling[2] & LUDUS_GPU_PREVIEW_OPAQUE_FLAG) == 0,
                };
                const rhi::RaySceneDescription description
                {
                    .Instances = inoutJob.HasNativeGeometry == true ? &instance : nullptr,
                    .Count = inoutJob.HasNativeGeometry == true ? usize{1} : usize{0},
                    .ByteBudget = inoutState.Options.GpuByteBudget - inoutState.GpuBytes,
                };
                const Status sceneStatus = rhi::CreateRayScene(device, description, inoutJob.NativeScene);
                if (Accepted(sceneStatus) == false)
                {
                    return inoutJob.Setup = sceneStatus;
                }
                constexpr char SCENE_NAME[] = "GpuPreview/Scene";
                static_cast<void>(
                    rhi::SetDebugName(device, inoutJob.NativeScene, {SCENE_NAME, sizeof(SCENE_NAME) - 1}));
                inoutJob.IsNativeSceneCreated = true;
                rhi::RayAllocation allocation;
                const Status allocationStatus = rhi::GetRayAllocation(device, inoutJob.NativeScene, allocation);
                if (allocationStatus != Status::Ready)
                {
                    return inoutJob.Setup = allocationStatus;
                }
                const usize nativeBytes = allocation.ResidentBytes + allocation.ScratchBytes;
                inoutJob.GpuBytes += nativeBytes;
                inoutState.GpuBytes += nativeBytes;
            }
            const Status sceneStatus = rhi::GetStatus(device, inoutJob.NativeScene);
            if (sceneStatus != Status::Ready)
            {
                return Accepted(sceneStatus) == true ? Status::Pending : (inoutJob.Setup = sceneStatus);
            }
        }
        for (internal::GpuPreviewShaderTexture& texture : inoutJob.SampledTextures)
        {
            if (rhi::IsNull(texture.Texture) == true || inoutJob.ComputeBindingsCreated == true)
            {
                continue;
            }
            Status ready = Status::Ready;
            if (texture.HasView == false)
            {
                rhi::TextureDescription description;
                ready = rhi::GetTextureDescription(device, texture.Texture, description);
                if (ready == Status::Ready &&
                    (description.Format != rhi::RasterFormat::Rgba8Unorm || description.SampleCount != 1 ||
                     description.Dimension != rhi::TextureDimension::D2 ||
                     (description.Attachment == false && description.IsStorage == false)))
                {
                    return inoutJob.Setup = Status::InvalidDescription;
                }
                if (ready == Status::Ready)
                {
                    ready = rhi::CreateTextureView(device, texture.Texture, texture.View);
                    texture.HasView = Accepted(ready);
                }
            }
            if (ready == Status::Ready)
            {
                ready = rhi::GetStatus(device, texture.View);
            }
            if (ready != Status::Ready)
            {
                return Accepted(ready) == true ? Status::Pending : (inoutJob.Setup = ready);
            }
        }
        if (rhi::IsNull(inoutJob.StorageTexture) == false && inoutJob.ComputeBindingsCreated == false)
        {
            Status ready = rhi::GetStatus(device, inoutJob.StorageTexture);
            if (ready == Status::Ready && inoutJob.HasStorageTextureView == false)
            {
                rhi::TextureViewDescription view;
                view.IsStorage = true;
                ready = rhi::CreateTextureView(device, inoutJob.StorageTexture, view, inoutJob.StorageTextureView);
                inoutJob.HasStorageTextureView = Accepted(ready);
            }
            if (ready == Status::Ready)
            {
                ready = rhi::GetStatus(device, inoutJob.StorageTextureView);
            }
            if (ready != Status::Ready)
            {
                return Accepted(ready) == true ? Status::Pending : (inoutJob.Setup = ready);
            }
        }
        if (inoutJob.ComputeBindingsCreated == false &&
            (inoutState.HasVisibilityBuffer == false || rhi::IsNull(inoutJob.VisibilityTexture) == false))
        {
            const Status created = [&]() noexcept {
                for (uint32 slot = 0; slot < inoutState.ShaderTextureCount; ++slot)
                {
                    internal::GpuPreviewShaderTexture& texture = inoutJob.ShaderTextures[slot];
                    if (rhi::IsNull(texture.Texture) == false)
                    {
                        const Status ready = PollGraphShaderTextureView(device, texture);
                        if (ready != Status::Ready)
                        {
                            return ready;
                        }
                    }
                }
                // Caller-owned buffers bound by the job must be ready before its bindings snapshot them.
                for (usize slot = 0; inoutState.HasPersistentBuffers == true && slot < internal::GPU_GRAPH_BUFFER_COUNT;
                     ++slot)
                {
                    const Status ready = rhi::GetStatus(device, inoutJob.GraphBuffers[slot].Buffer);
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                }
                for (uint32 slot = 0; slot < inoutState.ExternalInputCount; ++slot)
                {
                    const Status ready = rhi::GetStatus(device, inoutJob.ExternalInputs[slot].Buffer);
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                }
                if (inoutState.HasRayPathCapture == true)
                {
                    const Status ready = rhi::GetStatus(device, inoutJob.RayPathCapture.Buffer);
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                }
                StaticArray<rhi::RasterBindingResource, internal::GPU_PREVIEW_COMPUTE_BINDING_CAPACITY> bindings{};
                const usize count = MakeGpuComputeBindings(inoutState,
                                                           inoutJob,
                                                           inoutJob.Parameters,
                                                           inoutJob.Failures,
                                                           inoutJob.ExternalInputs,
                                                           bindings);
                if (count == 0)
                {
                    return Status::InvalidDescription;
                }
                return rhi::CreateBindingSet(device,
                                             GetGpuComputeLayout(inoutState, inoutJob),
                                             {bindings.GetData(), count},
                                             inoutJob.ComputeBindings);
            }();
            if (Accepted(created) == false)
            {
                return inoutJob.Setup = created;
            }
            inoutJob.ComputeBindingsCreated = true;
        }
        if (hasImage == true && inoutJob.ImageBindingsCreated == false)
        {
            const Status ready = rhi::GetStatus(device, inoutJob.ImageParameters);
            if (ready != Status::Ready)
            {
                return Accepted(ready) == true ? Status::Pending : (inoutJob.Setup = ready);
            }
            constexpr usize IMAGE_BINDING_COUNT = 2;
            const StaticArray<rhi::RasterBindingResource, IMAGE_BINDING_COUNT> bindings{
                {{0, inoutJob.ImageParameters, 0, sizeof(math::Vector4)},
                 {1, inoutJob.Colors, 0, usize(inoutJob.Width) * inoutJob.Height * sizeof(math::Vector4)}}};
            const Status created = rhi::CreateBindingSet(device,
                                                         inoutState.ImageLayout,
                                                         {bindings.GetData(), bindings.GetSize()},
                                                         inoutJob.ImageBindings);
            if (Accepted(created) == false)
            {
                return inoutJob.Setup = created;
            }
            inoutJob.ImageBindingsCreated = true;
        }
        Status status =
            inoutJob.ComputeBindingsCreated == true ? rhi::GetStatus(device, inoutJob.ComputeBindings) : Status::Ready;
        if (hasImage == true && status == Status::Ready)
        {
            status = rhi::GetStatus(device, inoutJob.ImageBindings);
        }
        for (const internal::GpuFrameRecord& frame : inoutJob.Frames)
        {
            if (hasImage == true && status == Status::Ready)
            {
                status = rhi::GetStatus(device, frame.Texture);
            }
        }
        if (status != Status::Ready)
        {
            return Accepted(status) ? Status::Pending : (inoutJob.Setup = status);
        }
        if (inoutJob.DenoisingQuality != 0)
        {
            const Status denoising = inoutJob.Denoiser.Prepare(device,
                                                               inoutJob.Colors,
                                                               inoutJob.Width,
                                                               inoutJob.Height,
                                                               inoutJob.DenoisingQuality);
            if (denoising != Status::Ready)
            {
                return inoutJob.Setup = denoising;
            }
        }
        inoutJob.Setup = Status::Ready;
    }
    if (inoutJob.Setup != Status::Ready)
    {
        return inoutJob.Setup;
    }
    if (inoutJob.Info.Pending)
    {
        const Status status = inoutJob.Output.PollSubmission();
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            inoutJob.Setup = status;
            return status;
        }
        inoutJob.Info.Pending = false;
        ++inoutJob.Info.CompletedSamples;
        inoutJob.Info.Complete = inoutJob.Info.CompletedSamples == inoutJob.Info.TargetSamples;
    }
    return Status::Ready;
}
// Create one job's views of the producer's color/depth image; Ready once its compute bindings read them.
Status PrepareVisibilityInput(rhi::DeviceHandle device,
                              GpuPreviewState& inoutState,
                              GpuPreviewRecord& inoutJob,
                              const VisibilityRasterPass& visibility) noexcept
{
    if (visibility.ProducerOrNull == nullptr || rhi::IsNull(visibility.Attachment.Color) == true)
    {
        return Status::InvalidDescription;
    }
    rhi::TextureDescription inputDescription;
    Status status = rhi::GetTextureDescription(device, visibility.Attachment.Color, inputDescription);
    if (status != Status::Ready || inputDescription.Width != inoutJob.Width ||
        inputDescription.Height != inoutJob.Height || inputDescription.Attachment == false ||
        inputDescription.Format != rhi::RasterFormat::Rgba8Unorm || inputDescription.SampleCount != 1)
    {
        return status == Status::Ready ? Status::InvalidDescription : status;
    }
    if (rhi::IsNull(inoutJob.VisibilityTexture) == true)
    {
        rhi::TextureViewHandle colorView;
        rhi::TextureViewHandle depthView;
        status = rhi::CreateTextureView(device, visibility.Attachment.Color, colorView);
        if (Accepted(status) == true)
        {
            rhi::TextureViewDescription depth;
            depth.Aspect = rhi::TextureAspect::Depth;
            status = rhi::CreateTextureView(device, visibility.Attachment.Color, depth, depthView);
        }
        if (Accepted(status) == false)
        {
            static_cast<void>(rhi::Destroy(device, colorView));
            static_cast<void>(rhi::Destroy(device, depthView));
            return status;
        }
        inoutJob.VisibilityTexture = visibility.Attachment.Color;
        inoutJob.VisibilityView = colorView;
        inoutJob.VisibilityDepthView = depthView;
        inoutJob.Setup = Status::Pending;
    }
    status = rhi::GetStatus(device, inoutJob.VisibilityView);
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(device, inoutJob.VisibilityDepthView);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    return PollGpuJob(device, inoutState, inoutJob);
}
/// Test override of GPU_PREVIEW_WORKER_SCENE_TRIANGLES (RenderGraphRayPass::SetGraphRayScenePreparationForTesting).
std::atomic<usize> gWorkerSceneTriangles{internal::GPU_PREVIEW_WORKER_SCENE_TRIANGLES};
/// While set, worker preparations wait before their stages, so a test observes Pending deterministically.
std::atomic<bool> gIsWorkerPreparationHeld{false};
/// Scenes GPU preview preparations packed (PackGpuScene) in this process; read by tests only.
std::atomic<uint64> gGpuPreviewScenePacks{0};
/// Interval at which a held worker preparation looks again; tests only.
constexpr time::Duration HELD_PREPARATION_POLL_INTERVAL = time::Milliseconds(1);
/// Worker lane entry: skip a preparation no job wants any longer, else run its stages.
void ExecuteGpuPreviewScenePreparation(void* contextOrNull) noexcept
{
    internal::GpuPreviewScenePreparation& preparation =
        *static_cast<internal::GpuPreviewScenePreparation*>(contextOrNull);
    while (gIsWorkerPreparationHeld.load(std::memory_order_acquire) == true &&
           preparation.Stage.load(std::memory_order_acquire) == internal::GpuPreviewPreparationStage::Queued)
    {
        threading::SleepFor(HELD_PREPARATION_POLL_INTERVAL);
    }
    internal::GpuPreviewPreparationStage expected = internal::GpuPreviewPreparationStage::Queued;
    if (preparation.Stage.compare_exchange_strong(expected,
                                                  internal::GpuPreviewPreparationStage::Running,
                                                  std::memory_order_acq_rel) == false)
    {
        // Cancelled by the owner thread, which released the scene.
        preparation.Result = Status::InvalidState;
        return;
    }
    internal::RunGpuPreviewScenePreparation(preparation);
}
/// Owner-thread completion: publish the result to the waiting job, or destroy an abandoned preparation.
void CompleteGpuPreviewScenePreparation(void* contextOrNull) noexcept
{
    internal::GpuPreviewScenePreparation* preparation =
        static_cast<internal::GpuPreviewScenePreparation*>(contextOrNull);
    preparation->ReleaseInputs();
    preparation->IsComplete = true;
    if (preparation->IsAbandoned == true)
    {
        // Ownership came back from ReleaseGpuPreviewScenePreparation.
        const core::UniquePtr<internal::GpuPreviewScenePreparation> owner{preparation};
    }
}
/// Deliver every finished worker preparation on the owner thread.
void DeliverGpuPreviewScenePreparations(GpuPreviewState& inoutState) noexcept
{
    while (inoutState.IsWorkerStarted == true && inoutState.Worker.Poll() == true)
    {
    }
}
/// Hand a preparation to the worker lane, starting it on first use. False leaves it with the caller, who runs it.
bool SubmitGpuPreviewScenePreparation(GpuPreviewState& inoutState,
                                      internal::GpuPreviewScenePreparation& inoutPreparation) noexcept
{
    if (inoutState.IsWorkerUnavailable == true)
    {
        return false;
    }
    if (inoutState.IsWorkerStarted == false)
    {
        if (inoutState.Worker.Initialize() != threading::WorkerQueueStatus::Ready)
        {
            inoutState.IsWorkerUnavailable = true;
            return false;
        }
        inoutState.IsWorkerStarted = true;
    }
    inoutPreparation.IsSubmitted = inoutState.Worker.Submit(&ExecuteGpuPreviewScenePreparation,
                                                            &CompleteGpuPreviewScenePreparation,
                                                            &inoutPreparation) == threading::WorkerQueueStatus::Ready;
    return inoutPreparation.IsSubmitted;
}
} // namespace
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
/// Destroy a job's prepared band, if any, and return its uniform bytes to the preview budget.
inline void
ReleaseGpuPreviewTiles(rhi::DeviceHandle device, GpuPreviewState& inoutState, GpuPreviewRecord& inoutJob) noexcept
{
    if (inoutJob.TilesOrNull.Get() == nullptr)
    {
        return;
    }
    GpuPreviewTiles& tiles = *inoutJob.TilesOrNull;
    static_cast<void>(rhi::Destroy(device, tiles.Bindings));
    static_cast<void>(rhi::Destroy(device, tiles.Parameters));
    inoutJob.GpuBytes -= sizeof(GpuPreviewUniform);
    inoutState.GpuBytes -= sizeof(GpuPreviewUniform);
    inoutJob.TilesOrNull.Reset();
}
} // namespace ludus::graphics::renderer::internal

namespace ludus::graphics::renderer
{
void Renderer::State::DropGpuPreview(usize slot) noexcept
{
    GpuPreviewRecord& job = GpuPreview->Jobs[slot];
    if (job.CreationOrNull.Get() != nullptr)
    {
        // A job dropped while its scene prepares: jobs sharing its record fail instead of waiting for it, and an
        // unfinished worker preparation is cancelled and destroyed by its completion.
        internal::GpuPreviewSceneRecord& record = GpuPreview->Scenes[job.Scene];
        if (job.CreationOrNull->SharedScene == internal::NO_GPU_PREVIEW_SCENE && record.IsPreparing == true)
        {
            record.IsPreparing = false;
            record.PreparationFailure = Status::InvalidState;
        }
        job.CreationOrNull.Reset();
    }
    job.CameraUpdate.Reset();
    internal::ReleaseGpuPreviewTiles(Device, *GpuPreview, job);
    job.Denoiser.Reset();
    job.DenoisingQuality = 0;
    job.HasPendingCamera = false;
    static_cast<void>(rhi::Destroy(Device, job.ComputeBindings));
    job.RayPathCapture = {};
    job.ExternalInputs = {};
    job.PendingExternalInputs = {};
    for (usize bufferIndex = 0; bufferIndex < internal::GPU_GRAPH_BUFFER_COUNT; ++bufferIndex)
    {
        if (job.HasOwnedGraphBuffers[bufferIndex] == true)
        {
            static_cast<void>(rhi::Destroy(Device, job.GraphBuffers[bufferIndex].Buffer));
        }
        job.GraphBuffers[bufferIndex] = {};
        job.HasOwnedGraphBuffers[bufferIndex] = false;
    }
    job.Storage.Reset();
    static_cast<void>(rhi::Destroy(Device, job.VisibilityView));
    static_cast<void>(rhi::Destroy(Device, job.VisibilityDepthView));
    for (internal::GpuPreviewShaderTexture& texture : job.SampledTextures)
    {
        static_cast<void>(rhi::Destroy(Device, texture.View));
    }
    static_cast<void>(rhi::Destroy(Device, job.StorageTextureView));
    for (internal::GpuPreviewShaderTexture& texture : job.ShaderTextures)
    {
        static_cast<void>(rhi::Destroy(Device, texture.View));
        texture = {};
    }
    job.HasShaderOutputsOnly = false;
    job.ShaderTextureClearMask = 0;
    job.VisibilityTexture = {};
    static_cast<void>(rhi::Destroy(Device, job.ImageBindings));
    static_cast<void>(rhi::Destroy(Device, job.NativeScene));
    if (job.Scene != internal::NO_GPU_PREVIEW_SCENE)
    {
        // The last referencing job releases the shared scene, once its own producers retired.
        internal::GpuPreviewSceneRecord& scene = GpuPreview->Scenes[job.Scene];
        scene.References -= 1;
        if (scene.References == 0)
        {
            static_cast<void>(rhi::Destroy(Device, scene.NativeGeometry));
            static_cast<void>(rhi::Destroy(Device, scene.Data));
            static_cast<void>(rhi::Destroy(Device, scene.Texels));
            GpuPreview->GpuBytes -= scene.GpuBytes;
            scene = {};
        }
        job.Scene = internal::NO_GPU_PREVIEW_SCENE;
    }
    job.NativeGeometry = {};
    job.Data = {};
    job.Texels = {};
    job.HasNativeGeometry = false;
    job.IsNativeSceneCreated = false;
    static_cast<void>(rhi::Destroy(Device, job.Parameters));
    static_cast<void>(rhi::Destroy(Device, job.Accumulation));
    static_cast<void>(rhi::Destroy(Device, job.Failures));
    static_cast<void>(rhi::Destroy(Device, job.Colors));
    static_cast<void>(rhi::Destroy(Device, job.ImageParameters));
    for (internal::GpuFrameRecord& frame : job.Frames)
    {
        static_cast<void>(rhi::Destroy(Device, frame.Texture));
    }
    job.Output.WithdrawImages();
    GpuPreview->GpuBytes -= job.GpuBytes;
    job.GpuBytes = 0;
    job.ComputeBindingsCreated = job.ImageBindingsCreated = false;
    job.Used = job.Owned = false;
    if (job.Generation != LAST_ID)
    {
        ++job.Generation;
    }
}
void Renderer::State::RetireGpuPreviews() noexcept
{
    for (usize i = 0; i < internal::GPU_PREVIEW_JOB_COUNT; ++i)
    {
        GpuPreviewRecord& job = GpuPreview->Jobs[i];
        if (job.Used == true && job.Owned == false && job.Output.HasLease() == false)
        {
            const Status status = PollGpuJob(Device, *GpuPreview, job);
            if (status != Status::Pending && status != Status::NotReady)
            {
                DropGpuPreview(i);
            }
        }
    }
}
void Renderer::State::ClearGpuPreview() noexcept
{
    if (GpuPreview.Get() == nullptr)
    {
        return;
    }
    for (usize i = 0; i < internal::GPU_PREVIEW_JOB_COUNT; ++i)
    {
        if (GpuPreview->Jobs[i].Used)
        {
            DropGpuPreview(i);
        }
    }
    internal::GpuPreviewState& state = *GpuPreview;
    static_cast<void>(rhi::Destroy(Device, state.ComputePipeline));
    static_cast<void>(rhi::Destroy(Device, state.NativeRayPipeline));
    static_cast<void>(rhi::Destroy(Device, state.NativeRayShader));
    static_cast<void>(rhi::Destroy(Device, state.RecordReadComputePipeline));
    static_cast<void>(rhi::Destroy(Device, state.RecordReadComputeShader));
    for (usize program = 0; program < content::render_graph_format::MAX_RAY_PROGRAMS; ++program)
    {
        static_cast<void>(rhi::Destroy(Device, state.ProgramComputePipelines[program]));
        static_cast<void>(rhi::Destroy(Device, state.ProgramComputeShaders[program]));
    }
    static_cast<void>(rhi::Destroy(Device, state.ImagePipeline));
    static_cast<void>(rhi::Destroy(Device, state.ComputeLayout));
    static_cast<void>(rhi::Destroy(Device, state.RecordReadLayout));
    static_cast<void>(rhi::Destroy(Device, state.ImageLayout));
    static_cast<void>(rhi::Destroy(Device, state.ComputeShader));
    static_cast<void>(rhi::Destroy(Device, state.VertexShader));
    static_cast<void>(rhi::Destroy(Device, state.FragmentShader));
    static_cast<void>(rhi::Destroy(Device, state.Quad));
    static_cast<void>(rhi::Destroy(Device, state.Indices));
    static_cast<void>(rhi::Destroy(Device, state.LtcTable));
    static_cast<void>(rhi::Destroy(Device, state.DefaultColorInputView));
    static_cast<void>(rhi::Destroy(Device, state.DefaultColorInput));
    static_cast<void>(rhi::Destroy(Device, state.DefaultStorageTextureView));
    static_cast<void>(rhi::Destroy(Device, state.DefaultStorageTexture));
    for (internal::GpuPreviewShaderTexture& texture : state.DefaultShaderTextures)
    {
        static_cast<void>(rhi::Destroy(Device, texture.View));
        static_cast<void>(rhi::Destroy(Device, texture.Texture));
    }
    GpuPreview.Reset();
}
Status Renderer::EnableGpuPreview(const rhi::RasterShaderDescription& compute,
                                  const rhi::RasterShaderDescription& vertex,
                                  const rhi::RasterShaderDescription& fragment,
                                  const GpuPreviewOptions& options) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (mState->GpuPreview || mState->Reference)
    {
        return Status::InvalidState;
    }
    Status status = RendererAdmission(mState->Device);
    if (status != Status::Ready)
    {
        return status;
    }
    if (options.CpuByteBudget <= sizeof(GpuPreviewState) || options.GpuByteBudget < internal::GPU_PREVIEW_QUAD_BYTES ||
        math::IsFinite(options.Exposure) == false || options.Exposure <= 0 ||
        options.Exposure > MAX_GPU_PREVIEW_EXPOSURE)
    {
        return Status::InvalidDescription;
    }
    rhi::ComputeCapabilities caps;
    status = rhi::GetComputeCapabilities(mState->Device, caps);
    if (status != Status::Ready)
    {
        return status;
    }
    // A graph ray kernel closes its bindings with renderer-owned slots in slot order: the ray path capture buffer of a
    // diagnostic capture-variant kernel, the aerial perspective table, the LTC table, the failure summary, the
    // Atmosphere sky, additional sampled textures and the external inputs. Each is optional; peel them from the back
    // and validate each as the renderer binds it.
    std::span<const rhi::RasterBinding> kernelBindings = {compute.Bindings.GetDataOrNull(), compute.Bindings.GetSize()};
    bool isTrailingValid = true;
    const auto peel = [&kernelBindings, &isTrailingValid](uint32 slot,
                                                          rhi::RasterBindingKind kind,
                                                          usize size) -> const rhi::RasterBinding* {
        if (kernelBindings.empty() == true || kernelBindings.back().Binding != slot)
        {
            return nullptr;
        }
        const rhi::RasterBinding* bindingOrNull = &kernelBindings.back();
        isTrailingValid = isTrailingValid == true && bindingOrNull->Kind == kind &&
                          bindingOrNull->Visibility == rhi::RasterVisibility::Compute &&
                          bindingOrNull->MinSize == size && bindingOrNull->HasDynamicOffset == false &&
                          bindingOrNull->Count == 1 && bindingOrNull->IsRuntimeSized == false &&
                          bindingOrNull->HasPartialBinding == false &&
                          bindingOrNull->Indexing == rhi::RasterBindingIndexing::Constant;
        kernelBindings = kernelBindings.first(kernelBindings.size() - 1);
        return bindingOrNull;
    };
    namespace format = content::render_graph_format;
    uint32 externalInputCount = 0;
    for (uint32 slot = format::MAX_PASS_EXTERNAL_INPUTS; slot != 0; --slot)
    {
        if (peel(format::FIRST_EXTERNAL_INPUT_BINDING + slot - 1,
                 rhi::RasterBindingKind::StorageRead,
                 LUDUS_GPU_PREVIEW_VECTOR_BYTES) != nullptr)
        {
            ++externalInputCount;
        }
        else if (externalInputCount != 0)
        {
            return Status::InvalidDescription;
        }
    }
    uint32 sampledTextureCount = 0;
    for (uint32 slot = format::MAX_SAMPLED_TEXTURES - 1; slot != 0; --slot)
    {
        if (peel(format::GetSampledTextureBinding(slot), rhi::RasterBindingKind::Texture2D, 0) != nullptr)
        {
            ++sampledTextureCount;
        }
        else if (sampledTextureCount != 0)
        {
            return Status::InvalidDescription;
        }
    }
    const rhi::RasterBinding* skyBindingOrNull =
        peel(LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING, rhi::RasterBindingKind::StorageRead, LUDUS_GPU_PREVIEW_VECTOR_BYTES);
    const rhi::RasterBinding* failureBindingOrNull =
        peel(LUDUS_GRAPH_FAILURE_BINDING, rhi::RasterBindingKind::StorageReadWrite, sizeof(uint32));
    const rhi::RasterBinding* ltcTableBindingOrNull =
        peel(LUDUS_GRAPH_LTC_TABLE_BINDING, rhi::RasterBindingKind::StorageRead, LUDUS_GPU_PREVIEW_VECTOR_BYTES);
    if (peel(format::FIRST_SAMPLED_TEXTURE_BINDING, rhi::RasterBindingKind::Texture2D, 0) != nullptr)
    {
        ++sampledTextureCount;
    }
    else if (sampledTextureCount != 0)
    {
        return Status::InvalidDescription;
    }
    const rhi::RasterBinding* aerialBindingOrNull = peel(LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING,
                                                         rhi::RasterBindingKind::StorageRead,
                                                         LUDUS_GPU_PREVIEW_VECTOR_BYTES);
    uint32 shaderTextureCount = 0;
    for (const rhi::RasterBinding& binding : kernelBindings)
    {
        if (binding.Binding == format::FIRST_SHADER_TEXTURE_BINDING &&
            binding.Kind == rhi::RasterBindingKind::StorageTexture2DReadWrite)
        {
            shaderTextureCount = kernelBindings.back().Binding - format::FIRST_SHADER_TEXTURE_BINDING + 1;
            break;
        }
    }
    if (shaderTextureCount > format::MAX_SHADER_TEXTURES)
    {
        return Status::InvalidDescription;
    }
    for (uint32 remaining = shaderTextureCount; remaining != 0; --remaining)
    {
        if (peel(format::FIRST_SHADER_TEXTURE_BINDING + remaining - 1,
                 rhi::RasterBindingKind::StorageTexture2DReadWrite,
                 0) == nullptr)
        {
            return Status::InvalidDescription;
        }
    }
    const bool hasStorageTexture =
        kernelBindings.empty() == false &&
        kernelBindings.back().Kind == rhi::RasterBindingKind::StorageTexture2DReadWrite &&
        peel(LUDUS_GRAPH_STORAGE_TEXTURE_BINDING, rhi::RasterBindingKind::StorageTexture2DReadWrite, 0) != nullptr;
    const rhi::RasterBinding* captureBindingOrNull = peel(LUDUS_RAY_PATH_CAPTURE_BINDING,
                                                          rhi::RasterBindingKind::StorageReadWrite,
                                                          LUDUS_RAY_PATH_CAPTURE_WORD_BYTES);
    // A World-feature table is read only through the graph scene that supplies it.
    if (isTrailingValid == false ||
        ((skyBindingOrNull != nullptr || aerialBindingOrNull != nullptr) && failureBindingOrNull == nullptr))
    {
        return Status::InvalidDescription;
    }
    bool hasNativeRayQueries = false;
    for (const rhi::RasterBinding& binding : kernelBindings)
    {
        hasNativeRayQueries = hasNativeRayQueries == true || binding.Kind == rhi::RasterBindingKind::RayScene;
    }
    if (hasNativeRayQueries == true)
    {
        rhi::RayCapabilities rayCapabilities;
        status = rhi::GetRayCapabilities(mState->Device, rayCapabilities);
        if (status != Status::Ready || rayCapabilities.StaticTriangles == false ||
            rayCapabilities.InlineQueries == false)
        {
            return status == Status::Ready ? Status::Unsupported : status;
        }
    }
    const usize baseBindingCount = GPU_COMPUTE_BINDINGS.GetSize() - (hasNativeRayQueries == true ? 0 : 1);
    // Frozen kernel ABI: consume independently cooked target reflection, never invent it.
    const bool hasVisibilityBuffer =
        kernelBindings.size() >= baseBindingCount + LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT &&
        kernelBindings[kernelBindings.size() - LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT].Kind ==
            rhi::RasterBindingKind::Texture2D;
    const usize visibilityBindingCount = hasVisibilityBuffer == true ? LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT : 0;
    const usize bufferBindingCount = kernelBindings.size() - visibilityBindingCount;
    const usize storageBindingCount = baseBindingCount + options.StorageBuffers.GetSize();
    const bool hasPersistentBuffers = options.StorageBuffers.IsEmpty() == true &&
                                      bufferBindingCount == baseBindingCount + internal::GPU_GRAPH_BUFFER_COUNT;
    if (((sampledTextureCount != 0 || hasStorageTexture == true || shaderTextureCount != 0 ||
          externalInputCount != 0) &&
         (hasPersistentBuffers == false || hasVisibilityBuffer == true)) ||
        options.StorageBuffers.IsValid() == false || options.StorageBuffers.GetSize() > format::MAX_STORAGE_BUFFERS ||
        (hasPersistentBuffers == false && bufferBindingCount != storageBindingCount) || compute.WorkgroupSize[0] == 0 ||
        compute.WorkgroupSize[1] == 0 || compute.WorkgroupSize[2] != 1)
    {
        return Status::InvalidDescription;
    }
    if (compute.WorkgroupSize[0] > caps.MaxWorkgroupSize[0] || compute.WorkgroupSize[1] > caps.MaxWorkgroupSize[1] ||
        uint64(compute.WorkgroupSize[0]) * compute.WorkgroupSize[1] > caps.MaxWorkgroupInvocations)
    {
        return Status::Unsupported;
    }
    for (usize i = 0; i < baseBindingCount; ++i)
    {
        const ludus::graphics::rhi::RasterBinding& a = kernelBindings[i];
        const rhi::RasterBinding& b = GPU_COMPUTE_BINDINGS[i];
        if (a.Binding != b.Binding || a.Kind != b.Kind || a.Visibility != b.Visibility || a.MinSize != b.MinSize)
        {
            return Status::InvalidDescription;
        }
    }
    usize nativeRecordBytes = 0;
    for (const rhi::RasterShaderDescription* readerOrNull :
         {options.NativeRayStagesOrNull, options.RecordReadComputeOrNull})
    {
        if (hasPersistentBuffers == false || readerOrNull == nullptr)
        {
            continue;
        }
        for (const rhi::RasterBinding& binding : readerOrNull->Bindings)
        {
            if (binding.Binding == LUDUS_GRAPH_BUFFER1_BINDING && binding.Kind == rhi::RasterBindingKind::StorageRead)
            {
                if (binding.MinSize == 0 || binding.MinSize > caps.MaxStorageRange ||
                    binding.MinSize % sizeof(uint32) != 0 || binding.Visibility != rhi::RasterVisibility::Compute ||
                    (nativeRecordBytes != 0 && nativeRecordBytes != binding.MinSize))
                {
                    return Status::InvalidDescription;
                }
                nativeRecordBytes = binding.MinSize;
            }
        }
    }
    for (usize index = baseBindingCount; hasPersistentBuffers == true && index < bufferBindingCount; ++index)
    {
        const rhi::RasterBinding& binding = kernelBindings[index];
        const usize expectedSize = binding.Binding == LUDUS_GRAPH_BUFFER1_BINDING && nativeRecordBytes != 0
                                       ? nativeRecordBytes
                                       : LUDUS_GPU_PREVIEW_VECTOR_BYTES;
        if (binding.Binding != LUDUS_GRAPH_BUFFER0_BINDING + index - baseBindingCount ||
            binding.Kind != rhi::RasterBindingKind::StorageReadWrite ||
            binding.Visibility != rhi::RasterVisibility::Compute || binding.MinSize != expectedSize)
        {
            return Status::InvalidDescription;
        }
    }
    for (usize i = 0; i < options.StorageBuffers.GetSize(); ++i)
    {
        const format::StorageBuffer& storage = options.StorageBuffers[i];
        const rhi::RasterBinding& binding = kernelBindings[baseBindingCount + i];
        constexpr uint32 WORD_BYTES = sizeof(uint32);
        if (storage.Slot < format::FIRST_STORAGE_SLOT ||
            storage.Slot >= format::FIRST_STORAGE_SLOT + format::MAX_STORAGE_BUFFERS || storage.Stride == 0 ||
            storage.Stride > format::MAX_STORAGE_STRIDE || storage.Stride % WORD_BYTES != 0 ||
            storage.Count > format::MAX_STORAGE_ELEMENTS || storage.IsReadOnly > 1 ||
            (i != 0 && options.StorageBuffers[i - 1].Slot >= storage.Slot) || binding.Binding != storage.Slot ||
            binding.MinSize != storage.Stride ||
            binding.Kind != (storage.IsReadOnly == 1 ? rhi::RasterBindingKind::StorageRead
                                                     : rhi::RasterBindingKind::StorageReadWrite) ||
            binding.Visibility != rhi::RasterVisibility::Compute || binding.HasDynamicOffset == true ||
            binding.Count != 1 || binding.IsRuntimeSized == true || binding.HasPartialBinding == true ||
            binding.Indexing != rhi::RasterBindingIndexing::Constant)
        {
            return Status::InvalidDescription;
        }
    }
    if (hasVisibilityBuffer == true)
    {
        for (usize i = 0; i < LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT; ++i)
        {
            const rhi::RasterBinding& actual = kernelBindings[bufferBindingCount + i];
            const rhi::RasterBinding& expected = GPU_VISIBILITY_BINDINGS[LUDUS_GPU_PREVIEW_BINDING_COUNT + i];
            if (actual.Binding != expected.Binding || actual.Kind != expected.Kind ||
                actual.Visibility != expected.Visibility || actual.MinSize != expected.MinSize ||
                actual.HasDynamicOffset == true || actual.Count != 1 || actual.IsRuntimeSized == true ||
                actual.HasPartialBinding == true || actual.Indexing != rhi::RasterBindingIndexing::Constant)
            {
                return Status::InvalidDescription;
            }
        }
    }
    if (vertex.Inputs.GetSize() != 1 || vertex.Inputs[0].Location != 0 ||
        vertex.Inputs[0].Format != rhi::RasterVertexFormat::Float2 || vertex.Bindings.IsEmpty() == false ||
        fragment.Bindings.GetSize() != 2)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < fragment.Bindings.GetSize(); ++i)
    {
        const rhi::RasterBinding& expected = GPU_IMAGE_BINDINGS[i];
        const rhi::RasterBinding& actual = fragment.Bindings[i];
        if (actual.Binding != expected.Binding || actual.Kind != expected.Kind ||
            actual.Visibility != expected.Visibility || actual.MinSize != expected.MinSize)
        {
            return Status::InvalidDescription;
        }
    }
    GpuPreviewState* allocation = new (std::nothrow) GpuPreviewState;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<GpuPreviewState> state(allocation);
    state->Options = options;
    state->HasPersistentBuffers = hasPersistentBuffers;
    for (GpuPreviewRecord& job : state->Jobs)
    {
        job.Output = rhi::FrameProducer(mState->Device);
    }
    state->ExternalInputCount = externalInputCount;
    state->NativeRecordBytes = nativeRecordBytes;
    state->HasNativeRayQueries = hasNativeRayQueries;
    for (usize i = 0; i < options.StorageBuffers.GetSize(); ++i)
    {
        state->StorageDescriptions[i] = options.StorageBuffers[i];
    }
    state->Options.NativeRayStagesOrNull = nullptr;
    state->Options.RecordReadComputeOrNull = nullptr;
    state->Options.ProgramComputeArtifacts = {};
    state->Options.StorageBuffers = {state->StorageDescriptions.GetData(), options.StorageBuffers.GetSize()};
    state->WorkgroupWidth = compute.WorkgroupSize[0];
    state->WorkgroupHeight = compute.WorkgroupSize[1];
    state->ComputeBindingCount = compute.Bindings.GetSize();
    for (usize i = 0; i < compute.Bindings.GetSize(); ++i)
    {
        state->ComputeBindings[i] = compute.Bindings[i];
    }
    state->HasVisibilityBuffer = hasVisibilityBuffer;
    state->SampledTextureCount = sampledTextureCount;
    state->HasStorageTexture = hasStorageTexture;
    state->ShaderTextureCount = shaderTextureCount;
    state->HasRayPathCapture = captureBindingOrNull != nullptr;
    state->HasLtcTable = ltcTableBindingOrNull != nullptr;
    state->HasFailureSummary = failureBindingOrNull != nullptr;
    const usize colorInputBytes = sampledTextureCount != 0 ? sizeof(uint32) : 0;
    const usize ltcBytes = state->HasLtcTable == true ? sizeof(internal::LTC_TABLE) : 0;
    const usize storageTextureBytes = (shaderTextureCount + (hasStorageTexture == true ? 1 : 0)) * sizeof(uint32);
    if (options.GpuByteBudget - internal::GPU_PREVIEW_QUAD_BYTES < ltcBytes + colorInputBytes + storageTextureBytes)
    {
        return Status::CapacityExceeded;
    }
    status = EnableReferenceRendering(
        {},
        {ReferenceTraversal::CpuOracle, options.CpuByteBudget - sizeof(GpuPreviewState), 0, 1});
    if (status != Status::Ready)
    {
        return status;
    }
    mState->GpuPreview = core::Move(state);
    internal::GpuPreviewState& target = *mState->GpuPreview;
    if (options.NativeRayStagesOrNull != nullptr)
    {
        const rhi::RasterShaderDescription& native = *options.NativeRayStagesOrNull;
        if (native.Artifact.HasNativeRayStages == false || native.Artifact.Stage != rhi::ShaderStage::Compute ||
            native.WorkgroupSize[0] != compute.WorkgroupSize[0] ||
            native.WorkgroupSize[1] != compute.WorkgroupSize[1] || native.WorkgroupSize[2] != compute.WorkgroupSize[2])
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return Status::InvalidDescription;
        }
        rhi::RayCapabilities rayCapabilities;
        status = rhi::GetRayCapabilities(mState->Device, rayCapabilities);
        if (status != Status::Ready || rayCapabilities.RayPipelines == false)
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return Status::Unsupported;
        }
        status = CreateRayKernel(mState->Device, *options.NativeRayStagesOrNull, target.NativeRayShader);
        target.HasNativeRayShader = Accepted(status);
        if (Accepted(status) == false)
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return status;
        }
    }
    if (options.RecordReadComputeOrNull != nullptr)
    {
        const rhi::RasterShaderDescription& reader = *options.RecordReadComputeOrNull;
        if (nativeRecordBytes == 0 || reader.Artifact.HasNativeRayStages == true ||
            reader.Artifact.Stage != rhi::ShaderStage::Compute || reader.WorkgroupSize[0] != compute.WorkgroupSize[0] ||
            reader.WorkgroupSize[1] != compute.WorkgroupSize[1] || reader.WorkgroupSize[2] != compute.WorkgroupSize[2])
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return Status::InvalidDescription;
        }
        status = CreateRayKernel(mState->Device, reader, target.RecordReadComputeShader);
        target.HasRecordReadComputeShader = Accepted(status);
        if (Accepted(status) == false)
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return status;
        }
    }
    if (options.ProgramComputeMask != 0)
    {
        // Each per-program kernel replaces only the artifact of the writer or reader description it shares a layout
        // with.
        constexpr uint32 MAX_PROGRAM_COMPUTE_MASK = (uint32{1} << content::render_graph_format::MAX_RAY_PROGRAMS) - 1;
        if (options.ProgramComputeMask > MAX_PROGRAM_COMPUTE_MASK ||
            options.ProgramComputeArtifacts.GetSize() < content::render_graph_format::MAX_RAY_PROGRAMS ||
            ((options.RecordReaderMask & options.ProgramComputeMask) != 0 &&
             options.RecordReadComputeOrNull == nullptr))
        {
            mState->ClearGpuPreview();
            mState->ClearReference();
            return Status::InvalidDescription;
        }
        for (usize program = 0; program < content::render_graph_format::MAX_RAY_PROGRAMS; ++program)
        {
            const uint32 bit = uint32{1} << program;
            if ((options.ProgramComputeMask & bit) == 0)
            {
                continue;
            }
            const bool isReader = (options.RecordReaderMask & bit) != 0;
            rhi::RasterShaderDescription description = isReader == true ? *options.RecordReadComputeOrNull : compute;
            description.Artifact = options.ProgramComputeArtifacts[program];
            if (description.Artifact.Stage != rhi::ShaderStage::Compute ||
                description.Artifact.HasNativeRayStages == true)
            {
                mState->ClearGpuPreview();
                mState->ClearReference();
                return Status::InvalidDescription;
            }
            status = CreateRayKernel(mState->Device, description, target.ProgramComputeShaders[program]);
            if (Accepted(status) == false)
            {
                mState->ClearGpuPreview();
                mState->ClearReference();
                return status;
            }
            target.ProgramComputeMask |= bit;
            target.ProgramReaderMask |= isReader == true ? bit : 0;
        }
    }
    status = CreateRayKernel(mState->Device, compute, target.ComputeShader);
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(mState->Device, vertex, target.VertexShader);
    }
    if (Accepted(status))
    {
        status = rhi::CreateRasterShader(mState->Device, fragment, target.FragmentShader);
    }
    if (Accepted(status))
    {
        status = PollGpuPreview();
    }
    if (Accepted(status) == false)
    {
        mState->ClearGpuPreview();
        mState->ClearReference();
    }
    return status;
}
Status Renderer::EnableTriangleRayPipeline(const rhi::RasterShaderDescription& compute,
                                           const rhi::RasterShaderDescription& vertex,
                                           const rhi::RasterShaderDescription& fragment,
                                           const GpuPreviewOptions& options) noexcept
{
    const Status status = EnableGpuPreview(compute, vertex, fragment, options);
    if (status == Status::Ready || status == Status::Pending)
    {
        mState->GpuPreview->IsGraphRayScene = true;
    }
    return status;
}
namespace
{
Status PrepareGpuPreviewComputeVariant(rhi::DeviceHandle device,
                                       rhi::RasterShaderHandle shader,
                                       rhi::BindingLayoutHandle layout,
                                       rhi::ComputePipelineHandle& inoutPipeline,
                                       bool& inoutIsCreated) noexcept
{
    if (inoutIsCreated == false)
    {
        const Status status = rhi::CreateComputePipeline(device, {shader, layout}, inoutPipeline);
        inoutIsCreated = Accepted(status);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return rhi::GetStatus(device, inoutPipeline);
}
} // namespace

Status Renderer::PollGpuPreview() noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::NotReady;
    }
    Status status = RendererAdmission(mState->Device);
    if (status != Status::Ready)
    {
        return status;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    DeliverGpuPreviewScenePreparations(state);
    if (state.Setup != Status::Pending)
    {
        if (state.Setup == Status::Ready)
        {
            mState->RetireGpuPreviews();
        }
        return state.Setup;
    }
    const rhi::RasterVertexStream streams[]{{sizeof(math::Vector2), false}};
    const rhi::RasterVertexAttribute attributes[]{{0, 0, 0, rhi::RasterVertexFormat::Float2}};
    for (;;)
    {
        bool created = false;
        switch (state.Phase)
        {
            case 0:
                if (state.HasNativeRayShader == true)
                {
                    status = rhi::GetStatus(mState->Device, state.NativeRayShader);
                    if (status != Status::Ready)
                    {
                        break;
                    }
                }
                if (state.HasRecordReadComputeShader == true)
                {
                    status = rhi::GetStatus(mState->Device, state.RecordReadComputeShader);
                    if (status != Status::Ready)
                    {
                        break;
                    }
                }
                status = Status::Ready;
                for (usize program = 0; status == Status::Ready && program < state.ProgramComputeShaders.GetSize();
                     ++program)
                {
                    if ((state.ProgramComputeMask & (uint32{1} << program)) != 0)
                    {
                        status = rhi::GetStatus(mState->Device, state.ProgramComputeShaders[program]);
                    }
                }
                if (status != Status::Ready)
                {
                    break;
                }
                status = rhi::GetStatus(mState->Device, state.ComputeShader);
                if (status == Status::Ready)
                {
                    status = rhi::GetStatus(mState->Device, state.VertexShader);
                }
                if (status == Status::Ready)
                {
                    status = rhi::GetStatus(mState->Device, state.FragmentShader);
                }
                if (status == Status::Ready)
                {
                    status = rhi::CreateBindingLayout(mState->Device,
                                                      {state.ComputeBindings.GetData(), state.ComputeBindingCount},
                                                      state.ComputeLayout);
                    created = Accepted(status);
                }
                break;
            case 1:
                status = rhi::GetStatus(mState->Device, state.ComputeLayout);
                if (status == Status::Ready && state.NativeRecordBytes != 0)
                {
                    if (state.HasCreatedRecordReadLayout == false)
                    {
                        StaticArray<rhi::RasterBinding, internal::GPU_PREVIEW_COMPUTE_BINDING_CAPACITY> bindings =
                            state.ComputeBindings;
                        for (usize index = 0; index < state.ComputeBindingCount; ++index)
                        {
                            if (bindings[index].Binding == LUDUS_GRAPH_BUFFER1_BINDING)
                            {
                                bindings[index].Kind = rhi::RasterBindingKind::StorageRead;
                            }
                        }
                        status = rhi::CreateBindingLayout(mState->Device,
                                                          {bindings.GetData(), state.ComputeBindingCount},
                                                          state.RecordReadLayout);
                        state.HasCreatedRecordReadLayout = Accepted(status);
                    }
                    if (status == Status::Ready)
                    {
                        status = rhi::GetStatus(mState->Device, state.RecordReadLayout);
                    }
                }
                if (status == Status::Ready)
                {
                    status = rhi::CreateBindingLayout(mState->Device, GPU_IMAGE_BINDINGS, state.ImageLayout);
                    created = Accepted(status);
                }
                break;
            case 2:
                status = rhi::GetStatus(mState->Device, state.ImageLayout);
                if (status == Status::Ready)
                {
                    status = rhi::CreateComputePipeline(mState->Device,
                                                        {state.ComputeShader, state.ComputeLayout},
                                                        state.ComputePipeline);
                    created = Accepted(status);
                }
                break;
            case 3:
                status = Status::Ready;
                for (usize program = 0; status == Status::Ready && program < state.ProgramComputeShaders.GetSize();
                     ++program)
                {
                    const uint32 bit = uint32{1} << program;
                    if ((state.ProgramComputeMask & bit) == 0)
                    {
                        continue;
                    }
                    bool isCreated = (state.ProgramPipelineMask & bit) != 0;
                    status = PrepareGpuPreviewComputeVariant(
                        mState->Device,
                        state.ProgramComputeShaders[program],
                        (state.ProgramReaderMask & bit) != 0 ? state.RecordReadLayout : state.ComputeLayout,
                        state.ProgramComputePipelines[program],
                        isCreated);
                    state.ProgramPipelineMask |= isCreated == true ? bit : 0;
                }
                if (status != Status::Ready)
                {
                    break;
                }
                if (state.HasRecordReadComputeShader == true)
                {
                    status = PrepareGpuPreviewComputeVariant(mState->Device,
                                                             state.RecordReadComputeShader,
                                                             state.RecordReadLayout,
                                                             state.RecordReadComputePipeline,
                                                             state.HasCreatedRecordReadComputePipeline);
                    if (status != Status::Ready)
                    {
                        break;
                    }
                }
                if (state.HasNativeRayShader == true)
                {
                    const rhi::BindingLayoutHandle layout =
                        state.NativeRecordBytes != 0 ? state.RecordReadLayout : state.ComputeLayout;
                    status = PrepareGpuPreviewComputeVariant(mState->Device,
                                                             state.NativeRayShader,
                                                             layout,
                                                             state.NativeRayPipeline,
                                                             state.HasCreatedNativeRayPipeline);
                    if (status != Status::Ready)
                    {
                        break;
                    }
                }
                status = rhi::GetStatus(mState->Device, state.ComputePipeline);
                if (status == Status::Ready)
                {
                    status = rhi::CreateRasterPipeline(mState->Device,
                                                       {state.VertexShader,
                                                        state.FragmentShader,
                                                        state.ImageLayout,
                                                        streams,
                                                        attributes,
                                                        false,
                                                        false,
                                                        rhi::RasterTarget::Rgba8Unorm},
                                                       state.ImagePipeline);
                    created = Accepted(status);
                }
                break;
            default: {
                status = rhi::GetStatus(mState->Device, state.ImagePipeline);
                if (status != Status::Ready)
                {
                    break;
                }
                const math::Vector2 corners[]{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
                const uint16 indices[]{0, 1, 2, 0, 2, 3};
                if (state.QuadCreated == false)
                {
                    status = rhi::CreateBuffer(mState->Device,
                                               {rhi::BufferRole::Vertex, sizeof(corners)},
                                               {reinterpret_cast<const uint8*>(corners), sizeof(corners)},
                                               state.Quad);
                    state.QuadCreated = Accepted(status);
                }
                if (Accepted(status) && state.IndicesCreated == false)
                {
                    status = rhi::CreateBuffer(mState->Device,
                                               {rhi::BufferRole::Index16, sizeof(indices)},
                                               {reinterpret_cast<const uint8*>(indices), sizeof(indices)},
                                               state.Indices);
                    state.IndicesCreated = Accepted(status);
                }
                if (Accepted(status) == true && state.HasLtcTable == true && state.IsLtcTableCreated == false)
                {
                    status = rhi::CreateBuffer(
                        mState->Device,
                        {rhi::BufferRole::Storage, sizeof(internal::LTC_TABLE)},
                        {reinterpret_cast<const uint8*>(internal::LTC_TABLE.GetData()), sizeof(internal::LTC_TABLE)},
                        state.LtcTable);
                    state.IsLtcTableCreated = Accepted(status);
                }
                if (Accepted(status))
                {
                    status = rhi::GetStatus(mState->Device, state.Quad);
                }
                if (status == Status::Ready)
                {
                    status = rhi::GetStatus(mState->Device, state.Indices);
                }
                if (status == Status::Ready && state.HasLtcTable == true)
                {
                    status = rhi::GetStatus(mState->Device, state.LtcTable);
                }
                if (status == Status::Ready && state.SampledTextureCount != 0)
                {
                    if (rhi::IsNull(state.DefaultColorInput) == true)
                    {
                        constexpr uint8 BLACK_RGBA[]{0, 0, 0, 0};
                        rhi::TextureDescription description;
                        description.Width = 1;
                        description.Height = 1;
                        status = rhi::CreateTexture(mState->Device,
                                                    description,
                                                    {{BLACK_RGBA, sizeof(BLACK_RGBA)}, sizeof(BLACK_RGBA)},
                                                    state.DefaultColorInput);
                    }
                    if (status == Status::Ready)
                    {
                        status = rhi::GetStatus(mState->Device, state.DefaultColorInput);
                    }
                    if (status == Status::Ready && state.HasDefaultColorInputView == false)
                    {
                        status = rhi::CreateTextureView(mState->Device,
                                                        state.DefaultColorInput,
                                                        state.DefaultColorInputView);
                        state.HasDefaultColorInputView = Accepted(status);
                    }
                    if (status == Status::Ready)
                    {
                        status = rhi::GetStatus(mState->Device, state.DefaultColorInputView);
                    }
                }
                if (status == Status::Ready && state.HasStorageTexture == true)
                {
                    if (rhi::IsNull(state.DefaultStorageTexture) == true)
                    {
                        status = internal::CreateGpuGraphStorageTexture(mState->Device,
                                                                        { .Width = 1, .Height = 1 },
                                                                        state.DefaultStorageTexture);
                    }
                    if (status == Status::Ready)
                    {
                        status = rhi::GetStatus(mState->Device, state.DefaultStorageTexture);
                    }
                    if (status == Status::Ready && state.HasDefaultStorageTextureView == false)
                    {
                        rhi::TextureViewDescription view;
                        view.IsStorage = true;
                        status = rhi::CreateTextureView(mState->Device,
                                                        state.DefaultStorageTexture,
                                                        view,
                                                        state.DefaultStorageTextureView);
                        state.HasDefaultStorageTextureView = Accepted(status);
                    }
                    if (status == Status::Ready)
                    {
                        status = rhi::GetStatus(mState->Device, state.DefaultStorageTextureView);
                    }
                }
                for (uint32 slot = 0; slot < state.ShaderTextureCount && status == Status::Ready; ++slot)
                {
                    internal::GpuPreviewShaderTexture& texture = state.DefaultShaderTextures[slot];
                    if (rhi::IsNull(texture.Texture) == true)
                    {
                        status = internal::CreateGpuGraphStorageTexture(mState->Device,
                                                                        { .Width = 1, .Height = 1 },
                                                                        texture.Texture);
                    }
                    if (status == Status::Ready)
                    {
                        status = PollGraphShaderTextureView(mState->Device, texture);
                    }
                }
                if (status == Status::Ready)
                {
                    static_assert(sizeof(corners) + sizeof(indices) == internal::GPU_PREVIEW_QUAD_BYTES);
                    state.GpuBytes = internal::GPU_PREVIEW_QUAD_BYTES +
                                     (state.HasLtcTable == true ? sizeof(internal::LTC_TABLE) : 0) +
                                     (state.SampledTextureCount != 0 ? sizeof(uint32) : 0) +
                                     (state.HasStorageTexture == true ? sizeof(uint32) : 0) +
                                     state.ShaderTextureCount * sizeof(uint32);
                    state.Setup = Status::Ready;
                    return status;
                }
                break;
            }
        }
        if (Accepted(status) == false)
        {
            state.Setup = status;
            return status;
        }
        // A creator may publish Pending: phase advances only when its output exists.
        if (created)
        {
            ++state.Phase;
        }
        if (status == Status::Pending)
        {
            return status;
        }
    }
}
Status Renderer::BeginGpuPreview(Snapshot snapshot,
                                 const ReferenceCaptureDescription& description,
                                 renderer::GpuPreview& outOutput,
                                 const RenderGraphSceneDescription* graphSceneOrNull,
                                 const GpuPreviewGraphInvocation* invocationOrNull) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::NotReady;
    }
    Status status = PollGpuPreview();
    if (status != Status::Ready)
    {
        return status;
    }
    if (invocationOrNull != nullptr && invocationOrNull->HasNativeRayInvocation == true &&
        mState->GpuPreview->HasNativeRayShader == false)
    {
        return Status::Unsupported;
    }
    if (invocationOrNull != nullptr && invocationOrNull->IsRecordReadCompute == true &&
        (mState->GpuPreview->HasRecordReadComputeShader == false || invocationOrNull->HasNativeRayInvocation == true))
    {
        return Status::InvalidDescription;
    }
    if (Access::Owner(outOutput) != 0)
    {
        return Status::InvalidState;
    }
    State::SnapshotRecord* source = Resolve(mState->SnapshotRecords, mState->Owner, snapshot);
    if (source == nullptr && graphSceneOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (graphSceneOrNull != nullptr && mState->GpuPreview->IsGraphRayScene == false)
    {
        return Status::InvalidState;
    }
    if (description.MaxDepth > LUDUS_GPU_PREVIEW_MAX_DEPTH ||
        description.TargetSamples > content::render_graph_format::MAX_ACCUMULATION_SAMPLES ||
        uint64{description.Width} * description.Height > content::render_graph_format::MAX_SCENE_WORK_ITEMS)
    {
        return Status::Unsupported;
    }
    // The GPU preview shades single-scattering GGX with disk-warp visible-normal sampling only.
    if (description.MaterialProfile != ReferenceMaterialProfile::SingleScattering ||
        description.VisibleNormalProposal != ReferenceVisibleNormalProposal::DiskWarp)
    {
        return Status::Unsupported;
    }
    // It also traces pinhole camera rays; a sharp image must not stand in for a defocused capture.
    if (description.Lens.ApertureDiameterWorld != 0)
    {
        return Status::Unsupported;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    const uint32 workItemCount = invocationOrNull != nullptr ? invocationOrNull->WorkItemCount : 0;
    const bool isBufferDispatch = workItemCount != 0;
    namespace format = content::render_graph_format;
    StaticArray<rhi::TextureHandle, format::MAX_SAMPLED_TEXTURES> sampledTextures{};
    if (invocationOrNull != nullptr)
    {
        sampledTextures[0] = invocationOrNull->ColorInput;
        for (uint32 slot = 1; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
        {
            sampledTextures[slot] = invocationOrNull->AdditionalSampledTextures[slot - 1];
        }
    }
    const rhi::TextureHandle storageTexture =
        invocationOrNull != nullptr ? invocationOrNull->StorageTexture : rhi::TextureHandle{};
    const bool isStorageDispatch = rhi::IsNull(storageTexture) == false;
    const bool hasShaderOutputsOnly = invocationOrNull != nullptr && invocationOrNull->HasShaderOutputsOnly == true;
    const bool hasImage = isBufferDispatch == false && isStorageDispatch == false && hasShaderOutputsOnly == false;
    if (invocationOrNull != nullptr)
    {
        for (uint32 slot = 0; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
        {
            const rhi::TextureHandle texture = sampledTextures[slot];
            if (rhi::IsNull(texture) == false &&
                (slot >= state.SampledTextureCount || isBufferDispatch == true || texture == storageTexture))
            {
                return Status::InvalidDescription;
            }
        }
        if ((invocationOrNull->ShaderTextureClearMask >> format::MAX_SHADER_TEXTURES) != 0)
        {
            return Status::InvalidDescription;
        }
        bool hasShaderTexture = false;
        for (usize slot = 0; slot < invocationOrNull->ShaderTextures.GetSize(); ++slot)
        {
            const rhi::TextureHandle texture = invocationOrNull->ShaderTextures[slot];
            const bool shouldClear = (invocationOrNull->ShaderTextureClearMask & (uint32{1} << slot)) != 0;
            if (rhi::IsNull(texture) == true)
            {
                if (shouldClear == true)
                {
                    return Status::InvalidDescription;
                }
                continue;
            }
            if (shouldClear == true)
            {
                rhi::TextureDescription textureDescription;
                const Status described = rhi::GetTextureDescription(mState->Device, texture, textureDescription);
                if (described != Status::Ready)
                {
                    return described;
                }
                if (textureDescription.Attachment == false || textureDescription.IsStorage == false)
                {
                    return Status::InvalidDescription;
                }
            }
            hasShaderTexture = true;
            if (slot >= state.ShaderTextureCount || texture == storageTexture || state.HasRayPathCapture == true)
            {
                return Status::InvalidDescription;
            }
            for (rhi::TextureHandle sampledTexture : sampledTextures)
            {
                if (texture == sampledTexture)
                {
                    return Status::InvalidDescription;
                }
            }
            for (usize earlier = 0; earlier < slot; ++earlier)
            {
                if (texture == invocationOrNull->ShaderTextures[earlier])
                {
                    return Status::InvalidDescription;
                }
            }
        }
        if (hasShaderOutputsOnly == true &&
            (hasShaderTexture == false || isStorageDispatch == true || isBufferDispatch == true ||
             invocationOrNull->AccumulationSamples != 0 || invocationOrNull->DenoisingQuality != 0 ||
             invocationOrNull->ToneMappingExposure != 0))
        {
            return Status::InvalidDescription;
        }
    }
    const bool hasExplicitImageLaunch = invocationOrNull != nullptr && invocationOrNull->HasExplicitImageLaunch == true;
    if (hasExplicitImageLaunch == true && hasImage == false)
    {
        return Status::InvalidDescription;
    }
    if (isStorageDispatch == true &&
        (state.HasStorageTexture == false || isBufferDispatch == true ||
         uint64(description.Width) * description.Height > content::render_graph_format::MAX_SCENE_WORK_ITEMS ||
         invocationOrNull->AccumulationSamples != 0 || invocationOrNull->DenoisingQuality != 0 ||
         invocationOrNull->ToneMappingExposure != 0 || state.HasRayPathCapture == true))
    {
        return Status::InvalidDescription;
    }
    if (isBufferDispatch == true &&
        (workItemCount > content::render_graph_format::MAX_SCENE_WORK_ITEMS || description.Width != 1 ||
         description.Height != 1 || state.HasPersistentBuffers == false || state.HasVisibilityBuffer == true ||
         state.HasRayPathCapture == true || invocationOrNull->HasNativeRayInvocation == true ||
         invocationOrNull->AccumulationSamples != 0 || invocationOrNull->DenoisingQuality != 0 ||
         invocationOrNull->ToneMappingExposure != 0))
    {
        return Status::InvalidDescription;
    }
    if (invocationOrNull != nullptr &&
        (state.IsGraphRayScene == false ||
         (state.HasPersistentBuffers == false &&
          (invocationOrNull->Program != 0 || invocationOrNull->Buffers.IsEmpty() == false)) ||
         (invocationOrNull->ToneMappingCurve != ToneCurve::Reinhard &&
          invocationOrNull->ToneMappingCurve != ToneCurve::PbrNeutral) ||
         (invocationOrNull->ToneMappingExposure != 0 &&
          (invocationOrNull->ToneMappingExposure >= content::render_graph_format::MIN_TONE_MAPPING_EXPOSURE &&
           invocationOrNull->ToneMappingExposure <= content::render_graph_format::MAX_TONE_MAPPING_EXPOSURE) ==
              false) ||
         invocationOrNull->DenoisingQuality >
             static_cast<uint32>(content::render_graph_format::ProcessingQuality::High) ||
         invocationOrNull->AccumulationSamples > MAX_RENDER_GRAPH_CAPTURE_SAMPLES ||
         invocationOrNull->Program >= content::render_graph_format::MAX_RAY_PROGRAMS ||
         invocationOrNull->Buffers.IsValid() == false ||
         (invocationOrNull->Buffers.GetSize() != 0 &&
          invocationOrNull->Buffers.GetSize() != internal::GPU_GRAPH_BUFFER_COUNT)))
    {
        return Status::InvalidDescription;
    }
    const bool hasRayPathCapture = invocationOrNull != nullptr && invocationOrNull->RayPathCapture.Size != 0 &&
                                   invocationOrNull->RayPathCapture.Buffer != rhi::BufferHandle{};
    if (hasRayPathCapture != state.HasRayPathCapture ||
        (hasRayPathCapture == true && invocationOrNull->RayPathCapture.Size % LUDUS_RAY_PATH_CAPTURE_WORD_BYTES != 0))
    {
        return Status::InvalidDescription;
    }
    if (AreExternalInputsBindable(state, invocationOrNull) == false)
    {
        return Status::InvalidDescription;
    }
    if (invocationOrNull != nullptr && invocationOrNull->DenoisingQuality != 0 &&
        internal::IsGpuDenoisingAvailable() == false)
    {
        return Status::Unsupported;
    }
    usize sharedScene = internal::NO_GPU_PREVIEW_SCENE;
    if (invocationOrNull != nullptr && invocationOrNull->SceneSourceOrNull != nullptr)
    {
        const internal::GpuPreviewRecord* sceneSourceOrNull =
            Resolve(state.Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, *invocationOrNull->SceneSourceOrNull);
        if (graphSceneOrNull == nullptr || sceneSourceOrNull == nullptr ||
            sceneSourceOrNull->Scene == internal::NO_GPU_PREVIEW_SCENE)
        {
            return Status::InvalidHandle;
        }
        sharedScene = sceneSourceOrNull->Scene;
    }
    usize slot = 0;
    status = FreeSlot(state.Jobs, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize i = 0; source != nullptr && i < source->Count; ++i)
    {
        if (source->Items[i].Input.Pass == Layer::Overlay)
        {
            continue;
        }
        const usize material = source->Items[i].MaterialSlot;
        if (material != NO_MATERIAL &&
            (mState->Materials[material].HasBake || mState->Materials[material].ShadowSlot != NO_SHADOW))
        {
            return Status::Unsupported;
        }
    }
    const bool isSceneShared = sharedScene != internal::NO_GPU_PREVIEW_SCENE;
    // Ray passes of one graph update that share a scene would each rebuild the same CPU scene and
    // BVH, fingerprint and pack it, only to confirm what the first pass already uploaded. For a
    // large World that rebuild dominates activation, once per pass (about 30 s each for Sponza).
    // The passes' captures usually differ only in their view: a buffer dispatch launches 1x1 with
    // an orthographic camera, image passes have their own extents and accumulation targets. A
    // sharing job whose capture packs the same scene reuses the record's packed result and writes
    // its own view fields; another capture still rebuilds and is checked below.
    const bool shouldReusePackedScene = isSceneShared == true &&
                                        state.Scenes[sharedScene].SceneData == graphSceneOrNull->SceneData &&
                                        AreSceneCapturesEqual(state.Scenes[sharedScene].Capture, description) == true;
    internal::GpuPreviewCreation* creationAllocationOrNull = new (std::nothrow) internal::GpuPreviewCreation;
    core::UniquePtr<internal::GpuPreviewCreation> creation{creationAllocationOrNull};
    if (creation.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    if (shouldReusePackedScene == true)
    {
        // The camera checks a rebuild would make (FinishMaterialGraphRayScene), now, for this job's view only. The
        // job holds inline light tables, too large for a browser build's stack.
        ReferenceJob* viewAllocationOrNull = new (std::nothrow) ReferenceJob;
        const core::UniquePtr<ReferenceJob> view{viewAllocationOrNull};
        if (view.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
        view->IsCpuOnly = true;
        view->Description = description;
        if (internal::PrepareReferenceCamera(*view) != Status::Ready)
        {
            return Status::InvalidDescription;
        }
        creation->ClipToEye = view->ClipToEye;
    }
    creation->Description = description;
    creation->SharedScene = sharedScene;
    creation->ShouldReusePackedScene = shouldReusePackedScene;
    creation->CpuRemaining = mState->Reference->Options.CpuByteBudget - mState->Reference->CpuBytes;
    creation->DiagnosticsOrNull = graphSceneOrNull != nullptr ? graphSceneOrNull->DiagnosticsOrNull : nullptr;
    if (invocationOrNull != nullptr)
    {
        creation->HasInvocation = true;
        creation->Invocation = *invocationOrNull;
        creation->Invocation.SceneSourceOrNull = nullptr;
        for (usize bufferIndex = 0; bufferIndex < invocationOrNull->Buffers.GetSize(); ++bufferIndex)
        {
            creation->Buffers[bufferIndex] = invocationOrNull->Buffers[bufferIndex];
        }
        creation->Invocation.Buffers =
            invocationOrNull->Buffers.IsEmpty() == true
                ? BorrowedView<const GpuPreviewGraphBuffer>{}
                : BorrowedView<const GpuPreviewGraphBuffer>{creation->Buffers.GetData(),
                                                            invocationOrNull->Buffers.GetSize()};
    }
    SceneShaderDiagnostics* diagnosticsOrNull =
        creation->DiagnosticsOrNull != nullptr ? creation->DiagnosticsOrNull : &creation->LocalDiagnostics;
    const usize cpuRemaining = creation->CpuRemaining;
    bool shouldPrepareOnWorker = false;
    if (shouldReusePackedScene == false)
    {
        internal::GpuPreviewScenePreparation* preparationAllocationOrNull =
            new (std::nothrow) internal::GpuPreviewScenePreparation;
        core::UniquePtr<internal::GpuPreviewScenePreparation> preparation{preparationAllocationOrNull};
        if (preparation.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
        preparation->CpuRemaining = cpuRemaining;
        preparation->ShouldPackVisibility = state.HasVisibilityBuffer;
        preparation->ShouldPartitionNativeOpacity = state.ShouldPartitionNativeOpacity;
        const RenderGraphInputRetention* retentionOrNull =
            graphSceneOrNull != nullptr ? graphSceneOrNull->InputRetentionOrNull : nullptr;
        const usize workerTriangles = gWorkerSceneTriangles.load(std::memory_order_relaxed);
        void* inputsTokenOrNull = nullptr;
        if (retentionOrNull != nullptr && retentionOrNull->RetainOrNull != nullptr &&
            retentionOrNull->ReleaseOrNull != nullptr &&
            internal::CountMaterialGraphRayTriangles(*graphSceneOrNull) >= workerTriangles)
        {
            inputsTokenOrNull = retentionOrNull->RetainOrNull(retentionOrNull->ContextOrNull);
        }
        if (inputsTokenOrNull != nullptr)
        {
            // The caller keeps its inputs until the token is released, so even the copy of them runs on the
            // worker. Only the graph's World-feature tables, which the next Update replaces, are copied here.
            preparation->InputsTokenOrNull = inputsTokenOrNull;
            preparation->ReleaseInputsOrNull = retentionOrNull->ReleaseOrNull;
            const BorrowedView<const math::Vector4> skyTable = graphSceneOrNull->AtmosphereSkyTable;
            const BorrowedView<const math::Vector4> aerialTable = graphSceneOrNull->AerialPerspectiveTable;
            if (skyTable.IsValid() == false || aerialTable.IsValid() == false)
            {
                return Status::InvalidDescription;
            }
            if (preparation->AtmosphereSkyTable.TryResize(skyTable.GetSize()) == false ||
                preparation->AerialPerspectiveTable.TryResize(aerialTable.GetSize()) == false)
            {
                return Status::OutOfMemory;
            }
            for (usize i = 0; i < skyTable.GetSize(); ++i)
            {
                preparation->AtmosphereSkyTable[i] = skyTable[i];
            }
            for (usize i = 0; i < aerialTable.GetSize(); ++i)
            {
                preparation->AerialPerspectiveTable[i] = aerialTable[i];
            }
            preparation->Source = *graphSceneOrNull;
            preparation->Source.DiagnosticsOrNull = &preparation->Diagnostics;
            preparation->Source.InputRetentionOrNull = nullptr;
            preparation->Source.AtmosphereSkyTable = {preparation->AtmosphereSkyTable.GetData(),
                                                      preparation->AtmosphereSkyTable.GetSize()};
            preparation->Source.AerialPerspectiveTable = {preparation->AerialPerspectiveTable.GetData(),
                                                          preparation->AerialPerspectiveTable.GetSize()};
            preparation->Capture = description;
            preparation->IsSourcePending = true;
            preparation->IsGraphScene = true;
            shouldPrepareOnWorker = true;
        }
        else if (graphSceneOrNull != nullptr)
        {
            // Only the copy of the caller's inputs happens here; the BVH and everything after it read owned data.
            status =
                internal::FreezeMaterialGraphRayScene(*graphSceneOrNull, description, cpuRemaining, preparation->Scene);
            if (status != Status::Ready)
            {
                return status;
            }
            preparation->IsGraphScene = true;
            preparation->Diagnostics = *diagnosticsOrNull;
            shouldPrepareOnWorker = preparation->Scene->Scene.Triangles.GetSize() >= workerTriangles;
        }
        else if (state.IsGraphRayScene == true)
        {
            Array<internal::GraphRaySceneInput> inputs;
            if (inputs.TryEnsureCapacity(source->Count) == false)
            {
                return Status::OutOfMemory;
            }
            for (usize i = 0; source != nullptr && i < source->Count; ++i)
            {
                const State::Item& item = source->Items[i];
                if (item.Input.Pass != Layer::Opaque || item.MaterialSlot != NO_MATERIAL ||
                    mState->MeshRecords[item.MeshSlot].Reference.Get() == nullptr)
                {
                    return Status::Unsupported;
                }
                const math::Vector4 color = item.Input.Material.Color;
                if (inputs.TryAdd({mState->MeshRecords[item.MeshSlot].Reference.Get(),
                                   item.Input.Transform,
                                   {color.X, color.Y, color.Z},
                                   item.Input.SourceId}) == false)
                {
                    return Status::OutOfMemory;
                }
            }
            const usize inputBytes = inputs.GetCapacity() * sizeof(internal::GraphRaySceneInput);
            if (inputBytes > cpuRemaining)
            {
                return Status::CapacityExceeded;
            }
            status = internal::BuildGraphRayScene({inputs.GetData(), inputs.GetSize()},
                                                  description,
                                                  cpuRemaining - inputBytes,
                                                  preparation->Scene);
            if (status == Status::Ready &&
                ReferenceFingerprint(*preparation->Scene,
                                     cpuRemaining - inputBytes - preparation->Scene->Info.CpuBytes) == false)
            {
                return Status::OutOfMemory;
            }
        }
        else
        {
            status = mState->BuildReferenceJob(Access::Slot(snapshot), description, preparation->Scene, true);
        }
        if (status != Status::Ready)
        {
            return status;
        }
        creation->Preparation.Swap(preparation);
    }
    // Reserve the job, and the record of a scene it does not share, as the caller's Pending candidate. A sharing
    // job of this update can join the record before its scene exists, because its scene data and capture are known.
    GpuPreviewRecord& job = state.Jobs[slot];
    job.Used = job.Owned = true;
    job.Setup = Status::Pending;
    job.Info = {};
    if (isSceneShared == true)
    {
        state.Scenes[sharedScene].References += 1;
        job.Scene = sharedScene;
    }
    else
    {
        // Each job holds at most one record, so a free record exists for this free job slot.
        usize sceneSlot = 0;
        while (sceneSlot < state.Scenes.GetSize() && state.Scenes[sceneSlot].References != 0)
        {
            ++sceneSlot;
        }
        LUDUS_ASSERT(sceneSlot < state.Scenes.GetSize());
        internal::GpuPreviewSceneRecord& record = state.Scenes[sceneSlot];
        record.References = 1;
        record.IsPreparing = true;
        record.PreparationFailure = Status::Ready;
        record.SceneData =
            graphSceneOrNull != nullptr ? graphSceneOrNull->SceneData : creation->Preparation->Scene->SceneData;
        record.Capture = description;
        job.Scene = sceneSlot;
    }
    job.CreationOrNull.Swap(creation);
    internal::GpuPreviewScenePreparation* preparationOrNull = job.CreationOrNull->Preparation.Get();
    if (shouldPrepareOnWorker == false || SubmitGpuPreviewScenePreparation(state, *preparationOrNull) == false)
    {
        if (preparationOrNull != nullptr)
        {
            internal::RunGpuPreviewScenePreparation(*preparationOrNull);
            preparationOrNull->ReleaseInputs();
            preparationOrNull->IsComplete = true;
        }
    }
    status = PollGpuJob(mState->Device, state, job);
    if (Accepted(status) == false)
    {
        mState->DropGpuPreview(slot);
        return status;
    }
    outOutput = Access::Make<renderer::GpuPreview>({mState->Owner, job.Generation, slot});
    return status;
}
namespace
{
/// Create the GPU resources of a reserved job whose ray scene is ready: its own finished preparation, or the packed
/// scene of the record it shares. Admission against the preview, RHI and device budgets happens here, against what
/// lives now. Failure leaves partial resources for DropGpuPreview and writes budget findings to the diagnostics.
Status CreateGpuPreviewJobResources(rhi::DeviceHandle device,
                                    GpuPreviewState& inoutState,
                                    GpuPreviewRecord& inoutJob,
                                    const internal::GpuPreviewCreation& creation,
                                    SceneShaderDiagnostics* diagnosticsOrNull) noexcept
{
    GpuPreviewState& state = inoutState;
    GpuPreviewRecord& job = inoutJob;
    namespace format = content::render_graph_format;
    const ReferenceCaptureDescription& description = creation.Description;
    const GpuPreviewGraphInvocation* invocationOrNull = creation.HasInvocation == true ? &creation.Invocation : nullptr;
    const internal::GpuPreviewScenePreparation* preparationOrNull = creation.Preparation.Get();
    const bool isSceneShared = creation.SharedScene != internal::NO_GPU_PREVIEW_SCENE;
    const uint32 workItemCount = invocationOrNull != nullptr ? invocationOrNull->WorkItemCount : 0;
    const bool isBufferDispatch = workItemCount != 0;
    StaticArray<rhi::TextureHandle, format::MAX_SAMPLED_TEXTURES> sampledTextures{};
    if (invocationOrNull != nullptr)
    {
        sampledTextures[0] = invocationOrNull->ColorInput;
        for (uint32 slot = 1; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
        {
            sampledTextures[slot] = invocationOrNull->AdditionalSampledTextures[slot - 1];
        }
    }
    const rhi::TextureHandle storageTexture =
        invocationOrNull != nullptr ? invocationOrNull->StorageTexture : rhi::TextureHandle{};
    const bool isStorageDispatch = rhi::IsNull(storageTexture) == false;
    const bool hasShaderOutputsOnly = invocationOrNull != nullptr && invocationOrNull->HasShaderOutputsOnly == true;
    const bool hasImage = isBufferDispatch == false && isStorageDispatch == false && hasShaderOutputsOnly == false;
    const bool hasExplicitImageLaunch = invocationOrNull != nullptr && invocationOrNull->HasExplicitImageLaunch == true;
    const bool hasRayPathCapture = invocationOrNull != nullptr && invocationOrNull->RayPathCapture.Size != 0 &&
                                   invocationOrNull->RayPathCapture.Buffer != rhi::BufferHandle{};
    const usize cpuRemaining = creation.CpuRemaining;
    internal::GpuPreviewUniform uniform;
    internal::GpuPreviewWorldTables worldTables;
    usize sceneCpuBytes = 0;
    usize dataBytes = 0;
    usize texelBytes = 0;
    usize texelScratchBytes = 0;
    uint32 sceneData = 0;
    uint64 fingerprintLow = 0;
    uint64 fingerprintHigh = 0;
    const Array<math::Vector4>* dataOrNull = nullptr;
    const math::Vector4* texelsOrNull = nullptr;
    if (creation.ShouldReusePackedScene == true)
    {
        const internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        uniform = record.PackedUniform;
        internal::WriteGpuPreviewCaptureUniform(description, creation.ClipToEye, uniform);
        worldTables = record.WorldTables;
        sceneCpuBytes = record.SceneCpuBytes;
        dataBytes = record.DataBytes;
        texelBytes = record.TexelBytes;
        texelScratchBytes = record.TexelScratchBytes;
        sceneData = record.SceneData;
        fingerprintLow = record.FingerprintLow;
        fingerprintHigh = record.FingerprintHigh;
    }
    else
    {
        const ReferenceJob& scene = *preparationOrNull->Scene;
        uniform = preparationOrNull->Uniform;
        worldTables = preparationOrNull->WorldTables;
        sceneCpuBytes = scene.Info.CpuBytes;
        dataOrNull = &preparationOrNull->Data;
        texelsOrNull = preparationOrNull->TexelView.GetDataOrNull();
        dataBytes = dataOrNull->GetSize() * sizeof(math::Vector4);
        texelBytes = preparationOrNull->TexelView.GetSize() * sizeof(math::Vector4);
        texelScratchBytes = preparationOrNull->Texels.GetSize() * sizeof(math::Vector4);
        sceneData = scene.SceneData;
        fingerprintLow = scene.Scene.FingerprintLow;
        fingerprintHigh = scene.Scene.FingerprintHigh;
    }
    // Frozen geometry/BVH and input texels are CPU setup data; no host path state exists.
    if (sceneCpuBytes > cpuRemaining)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull, SceneMemoryBudget::CpuScene, sceneCpuBytes, cpuRemaining);
    }
    const usize scratch = cpuRemaining - sceneCpuBytes;
    Status status = Status::Ready;
    const usize pixels = usize(description.Width) * description.Height;
    const usize uploadBytes = dataBytes + texelBytes;
    if (isSceneShared == true)
    {
        // The caller vouches that both jobs packed the same scene description; a different
        // packed layout means it did not, so reject rather than bind mismatched offsets.
        const internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        if (record.SceneData != sceneData || record.DataBytes != dataBytes || record.TexelBytes != texelBytes ||
            record.FingerprintLow != fingerprintLow || record.FingerprintHigh != fingerprintHigh)
        {
            return Status::InvalidDescription;
        }
    }
    // A shared scene is already uploaded and charged by its record.
    const usize sceneUploadBytes = isSceneShared == true ? 0 : uploadBytes;
    // The common shader binding layout needs one scratch record for buffer-only jobs.
    const usize bytesPerItem = hasImage == true ? GPU_PREVIEW_BYTES_PER_PIXEL
                                                : LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES + LUDUS_GPU_PREVIEW_VECTOR_BYTES;
    const usize uniformBytes = sizeof(uniform) + (hasImage == true ? sizeof(math::Vector4) : 0);
    usize gpuBytes = 0;
    if (foundation::TryMultiply(pixels, bytesPerItem, gpuBytes) == false ||
        foundation::TryAdd(gpuBytes, sceneUploadBytes, gpuBytes) == false ||
        foundation::TryAdd(gpuBytes, uniformBytes, gpuBytes) == false)
    {
        return Status::CapacityExceeded;
    }
    for (usize bufferIndex = 0; state.HasPersistentBuffers == true && bufferIndex < internal::GPU_GRAPH_BUFFER_COUNT;
         ++bufferIndex)
    {
        const bool shouldCreatePrivateBuffer = invocationOrNull == nullptr ||
                                               invocationOrNull->Buffers.IsEmpty() == true ||
                                               (invocationOrNull->Buffers[bufferIndex].Buffer == rhi::BufferHandle{} &&
                                                invocationOrNull->Buffers[bufferIndex].Size == 0);
        if (state.NativeRecordBytes != 0 && bufferIndex + LUDUS_GRAPH_BUFFER0_BINDING == LUDUS_GRAPH_BUFFER1_BINDING &&
            (shouldCreatePrivateBuffer == true ||
             invocationOrNull->Buffers[bufferIndex].Size < state.NativeRecordBytes))
        {
            return Status::InvalidDescription;
        }
        if (shouldCreatePrivateBuffer == true &&
            foundation::TryAdd(gpuBytes, usize{LUDUS_GPU_PREVIEW_VECTOR_BYTES}, gpuBytes) == false)
        {
            return Status::CapacityExceeded;
        }
    }
    const usize gpuRemaining = state.Options.GpuByteBudget - state.GpuBytes;
    if (gpuBytes > gpuRemaining)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull, SceneMemoryBudget::GpuPreview, gpuBytes, gpuRemaining);
    }
    // Texels frozen in the packed layout are part of the scene bytes; only a copy of them needs scratch.
    const uint64 requiredScratch =
        uint64{dataBytes} + texelScratchBytes + uint64{pixels} * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES;
    if (requiredScratch > scratch)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull, SceneMemoryBudget::CpuScratch, requiredScratch, scratch);
    }
    rhi::ComputeCapabilities computeCaps;
    rhi::StorageUsage usage;
    status = rhi::GetStorageUsage(device, usage);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::DeviceInfo deviceInformation;
    if (rhi::GetDeviceInfo(device, deviceInformation) != rhi::DeviceStatus::Ready)
    {
        return Status::NotReady;
    }
    const uint64 resourceBudget = deviceInformation.Profile.Storage.ResourceBytes;
    const uint64 resourceRemaining = resourceBudget - math::Min(resourceBudget, usage.ResourceBytes);
    if (gpuBytes > resourceRemaining)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull,
                                           SceneMemoryBudget::RhiResources,
                                           gpuBytes,
                                           resourceRemaining);
    }
    rhi::FormatCapabilities formatCaps;
    status = rhi::GetComputeCapabilities(device, computeCaps);
    if (status == Status::Ready)
    {
        status = rhi::GetFormatCapabilities(device, rhi::RasterFormat::Rgba8Unorm, formatCaps);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const usize largestStorageBuffer =
        math::Max(math::Max(dataBytes, texelBytes), pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES);
    if (largestStorageBuffer > computeCaps.MaxStorageRange)
    {
        return internal::RejectSceneMemory(diagnosticsOrNull,
                                           SceneMemoryBudget::DeviceStorageRange,
                                           largestStorageBuffer,
                                           computeCaps.MaxStorageRange);
    }
    // World-feature tables bind at LUDUS_GRAPH_WORLD_TABLE_ALIGNMENT_BYTES offsets into the scene buffer.
    if (computeCaps.StorageOffsetAlignment != 0 &&
        ((worldTables.AerialPerspectiveBytes != 0 &&
          worldTables.AerialPerspectiveOffset % computeCaps.StorageOffsetAlignment != 0) ||
         (worldTables.AtmosphereSkyBytes != 0 &&
          worldTables.AtmosphereSkyOffset % computeCaps.StorageOffsetAlignment != 0)))
    {
        return Status::Unsupported;
    }
    const uint32 dispatchWidth =
        isBufferDispatch == true ? internal::GetSceneWorkRowWidth(workItemCount) : description.Width;
    const uint32 dispatchHeight =
        isBufferDispatch == true ? internal::GetSceneWorkRowCount(workItemCount) : description.Height;
    if ((dispatchWidth - 1) / state.WorkgroupWidth + 1 > computeCaps.MaxDispatch[0] ||
        (dispatchHeight - 1) / state.WorkgroupHeight + 1 > computeCaps.MaxDispatch[1] ||
        (hasImage == true && (description.Width > formatCaps.MaxAttachmentDimension2D ||
                              description.Height > formatCaps.MaxAttachmentDimension2D)))
    {
        return Status::Unsupported;
    }
    Array<uint8> zeros;
    if (zeros.TryResize(pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES) == false)
    {
        return Status::OutOfMemory;
    }
    job.Info = {};
    job.GpuBytes = gpuBytes - sceneUploadBytes;
    state.GpuBytes += gpuBytes;
    job.DataBytes = dataBytes;
    job.TexelBytes = texelBytes;
    if (isSceneShared == true)
    {
        const internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        job.Data = record.Data;
        job.Texels = record.Texels;
        job.NativeGeometry = record.NativeGeometry;
        job.HasNativeGeometry = record.HasNativeGeometry;
    }
    else
    {
        // The record was reserved with the job, which holds its only reference so far.
        internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        record.DataBytes = dataBytes;
        record.TexelBytes = texelBytes;
        record.TexelScratchBytes = texelScratchBytes;
        record.GpuBytes = sceneUploadBytes;
        record.SceneData = sceneData;
        record.FingerprintLow = fingerprintLow;
        record.FingerprintHigh = fingerprintHigh;
        record.Capture = description;
        record.PackedUniform = uniform;
        record.SceneCpuBytes = sceneCpuBytes;
        record.WorldTables = worldTables;
    }
    job.WorldTables = worldTables;
    job.Width = description.Width;
    job.Height = description.Height;
    job.WorkItemCount = workItemCount;
    job.HasExplicitImageLaunch = hasExplicitImageLaunch;
    for (uint32 sampledSlot = 0; sampledSlot < state.SampledTextureCount; ++sampledSlot)
    {
        job.SampledTextures[sampledSlot].Texture = sampledTextures[sampledSlot];
    }
    job.StorageTexture = storageTexture;
    job.HasShaderOutputsOnly = hasShaderOutputsOnly;
    if (invocationOrNull != nullptr)
    {
        job.ShaderTextureClearMask = invocationOrNull->ShaderTextureClearMask;
        for (uint32 textureSlot = 0; textureSlot < state.ShaderTextureCount; ++textureSlot)
        {
            job.ShaderTextures[textureSlot].Texture = invocationOrNull->ShaderTextures[textureSlot];
        }
    }
    job.Info.TargetSamples = description.TargetSamples;
    job.Info.SceneFingerprintLow = fingerprintLow;
    job.Info.SceneFingerprintHigh = fingerprintHigh;
    uniform.Options.Y = state.Options.Exposure;
    if (invocationOrNull != nullptr)
    {
        internal::WriteGraphInvocationUniform(
            {
                .Program = invocationOrNull->Program,
                .AccumulationSamples = invocationOrNull->AccumulationSamples,
                .WorkItemCount = workItemCount,
                .ToneMappingExposure = invocationOrNull->ToneMappingExposure,
            },
            uniform);
    }
    job.HasNativeRayInvocation = invocationOrNull != nullptr && invocationOrNull->HasNativeRayInvocation == true;
    job.ExternalInputs =
        invocationOrNull != nullptr ? invocationOrNull->ExternalInputs : internal::GpuPreviewExternalInputs{};
    job.IsRecordReadCompute = invocationOrNull != nullptr && invocationOrNull->IsRecordReadCompute == true;
    job.RayProgram = invocationOrNull != nullptr ? invocationOrNull->Program : 0;
    job.DenoisingQuality = invocationOrNull != nullptr ? invocationOrNull->DenoisingQuality : 0;
    job.RayPathCapture = hasRayPathCapture == true ? invocationOrNull->RayPathCapture : GpuPreviewGraphBuffer{};
    uniform.Sampling[2] |= job.DenoisingQuality != 0 ? LUDUS_GPU_PREVIEW_DENOISING_FLAG : 0;
    const bool isPbrNeutral =
        invocationOrNull != nullptr && invocationOrNull->ToneMappingCurve == ToneCurve::PbrNeutral;
    uniform.Sampling[2] |= isPbrNeutral == true ? LUDUS_GPU_PREVIEW_PBR_NEUTRAL_FLAG : 0;
    job.Uniform = uniform;
    const math::Vector4 dimensions{float32(job.Width),
                                   float32(job.Height),
                                   job.DenoisingQuality != 0 ? uniform.Options.Y : 0,
                                   isPbrNeutral == true ? 1.0F : 0.0F};
    if (isSceneShared == false)
    {
        internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, dataBytes},
                                   {reinterpret_cast<const uint8*>(dataOrNull->GetData()), dataBytes},
                                   record.Data);
        if (Accepted(status))
        {
            status = rhi::CreateBuffer(device,
                                       {rhi::BufferRole::Storage, texelBytes},
                                       {reinterpret_cast<const uint8*>(texelsOrNull), texelBytes},
                                       record.Texels);
        }
        job.Data = record.Data;
        job.Texels = record.Texels;
    }
    if (Accepted(status))
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Uniform, sizeof(uniform)},
                                   {reinterpret_cast<const uint8*>(&uniform), sizeof(uniform)},
                                   job.Parameters);
    }
    if (Accepted(status))
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES},
                                   {zeros.GetData(), pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES},
                                   job.Accumulation);
    }
    if (Accepted(status) && state.HasFailureSummary == true)
    {
        status = internal::CreateGpuFailureSummary(device, job.Failures);
    }
    if (Accepted(status))
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES},
                                   {zeros.GetData(), pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES},
                                   job.Colors);
    }
    if (Accepted(status) == true && hasImage == true)
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Uniform, sizeof(dimensions)},
                                   {reinterpret_cast<const uint8*>(&dimensions), sizeof(dimensions)},
                                   job.ImageParameters);
    }
    for (internal::GpuFrameRecord& frame : job.Frames)
    {
        if (Accepted(status) == true && hasImage == true)
        {
            status = rhi::CreateTexture(device,
                                        {job.Width, job.Height, rhi::RasterFormat::Rgba8Unorm, true},
                                        {},
                                        frame.Texture);
        }
    }
    if (Accepted(status) == true)
    {
        status = job.Storage.Initialize(
            device,
            state.Options.StorageBuffers,
            job.Width,
            job.Height,
            {scratch - static_cast<usize>(requiredScratch), state.Options.GpuByteBudget - state.GpuBytes});
        job.GpuBytes += job.Storage.GetBytes();
        state.GpuBytes += job.Storage.GetBytes();
    }
    if (Accepted(status) == true && state.HasNativeRayQueries == true && isSceneShared == false)
    {
        internal::GpuPreviewSceneRecord& record = state.Scenes[job.Scene];
        rhi::RayAllocation allocation;
        status = internal::CreateGpuPreviewRayGeometry(device,
                                                       preparationOrNull->Scene->Scene,
                                                       preparationOrNull->ShouldPartitionNativeOpacity,
                                                       scratch - static_cast<usize>(requiredScratch),
                                                       state.Options.GpuByteBudget - state.GpuBytes,
                                                       record.NativeGeometry,
                                                       allocation);
        record.HasNativeGeometry = preparationOrNull->Scene->Scene.Order.GetSize() != 0;
        job.NativeGeometry = record.NativeGeometry;
        job.HasNativeGeometry = record.HasNativeGeometry;
        if (Accepted(status) == true)
        {
            const usize nativeBytes = allocation.ResidentBytes + allocation.ScratchBytes;
            record.GpuBytes += nativeBytes;
            state.GpuBytes += nativeBytes;
        }
    }
    for (usize bufferIndex = 0; Accepted(status) == true && state.HasPersistentBuffers == true &&
                                bufferIndex < internal::GPU_GRAPH_BUFFER_COUNT;
         ++bufferIndex)
    {
        GpuPreviewGraphBuffer buffer = invocationOrNull != nullptr && invocationOrNull->Buffers.IsEmpty() == false
                                           ? invocationOrNull->Buffers[bufferIndex]
                                           : GpuPreviewGraphBuffer{};
        if (buffer.Buffer == rhi::BufferHandle{} && buffer.Size == 0)
        {
            static constexpr StaticArray<uint8, LUDUS_GPU_PREVIEW_VECTOR_BYTES> ZERO_WORD{};
            status = rhi::CreateBuffer(device,
                                       {rhi::BufferRole::Storage, ZERO_WORD.GetSize()},
                                       {ZERO_WORD.GetData(), ZERO_WORD.GetSize()},
                                       buffer.Buffer);
            buffer.Size = ZERO_WORD.GetSize();
            job.HasOwnedGraphBuffers[bufferIndex] = Accepted(status);
        }
        else if (buffer.Size == 0 || buffer.Size % LUDUS_GPU_PREVIEW_VECTOR_BYTES != 0 ||
                 buffer.Size > computeCaps.MaxStorageRange)
        {
            status = Status::InvalidDescription;
        }
        job.GraphBuffers[bufferIndex] = buffer;
    }
    return status;
}
/// Finish a reserved job's creation once its ray scene is ready. Pending while its own preparation runs on the
/// worker or the record it shares is still being prepared by another job. A job its owner released is not
/// created. Failure records the job's setup status and fails jobs that share its record.
Status
AdvanceGpuPreviewCreation(rhi::DeviceHandle device, GpuPreviewState& inoutState, GpuPreviewRecord& inoutJob) noexcept
{
    DeliverGpuPreviewScenePreparations(inoutState);
    internal::GpuPreviewCreation& creation = *inoutJob.CreationOrNull;
    const bool isRecordOwner = creation.SharedScene == internal::NO_GPU_PREVIEW_SCENE;
    internal::GpuPreviewSceneRecord& record = inoutState.Scenes[inoutJob.Scene];
    const auto fail = [&](Status status) noexcept {
        if (isRecordOwner == true && record.IsPreparing == true)
        {
            record.IsPreparing = false;
            record.PreparationFailure = status;
        }
        inoutJob.CreationOrNull.Reset();
        return inoutJob.Setup = status;
    };
    if (inoutJob.Owned == false)
    {
        // Nothing reads a released job; its creation would only spend budget. Retirement drops it.
        return fail(Status::InvalidState);
    }
    internal::GpuPreviewScenePreparation* preparationOrNull = creation.Preparation.Get();
    if (preparationOrNull != nullptr && preparationOrNull->IsComplete == false)
    {
        return Status::Pending;
    }
    if (isRecordOwner == false)
    {
        if (record.IsPreparing == true)
        {
            return Status::Pending;
        }
        if (record.PreparationFailure != Status::Ready)
        {
            return fail(record.PreparationFailure);
        }
    }
    SceneShaderDiagnostics* diagnosticsOrNull =
        creation.DiagnosticsOrNull != nullptr ? creation.DiagnosticsOrNull : &creation.LocalDiagnostics;
    if (preparationOrNull != nullptr)
    {
        *diagnosticsOrNull = preparationOrNull->Diagnostics;
        if (preparationOrNull->Result != Status::Ready)
        {
            return fail(preparationOrNull->Result);
        }
    }
    const Status status = CreateGpuPreviewJobResources(device, inoutState, inoutJob, creation, diagnosticsOrNull);
    if (Accepted(status) == false)
    {
        return fail(status);
    }
    if (isRecordOwner == true)
    {
        record.IsPreparing = false;
    }
    inoutJob.CreationOrNull.Reset();
    return Status::Ready;
}
} // namespace
Status Renderer::PrepareGpuPreviewGraph(renderer::GpuPreview job,
                                        rhi::TextureHandle target,
                                        rhi::OrderedGraph& outGraph,
                                        const VisibilityRasterPass* visibilityOrNull) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    Status status = RendererAdmission(mState->Device);
    if (status != Status::Ready)
    {
        return status;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    constexpr usize JOB_COUNT = internal::GPU_PREVIEW_JOB_COUNT;
    internal::GpuPreviewRecord* jobOrNull = Resolve(state.Jobs, JOB_COUNT, mState->Owner, job);
    if (jobOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    status = PollGpuJob(mState->Device, state, *jobOrNull);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::TextureDescription description;
    status = rhi::GetTextureDescription(mState->Device, target, description);
    if (status != Status::Ready)
    {
        return status;
    }
    if ((jobOrNull->HasExplicitImageLaunch == false &&
         (description.Width != jobOrNull->Width || description.Height != jobOrNull->Height)) ||
        description.Attachment == false || description.Format != rhi::RasterFormat::Rgba8Unorm ||
        description.SampleCount != 1)
    {
        return Status::InvalidDescription;
    }
    if (state.HasVisibilityBuffer != (visibilityOrNull != nullptr))
    {
        return Status::InvalidDescription;
    }
    if (visibilityOrNull != nullptr)
    {
        status = PrepareVisibilityInput(mState->Device, state, *jobOrNull, *visibilityOrNull);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    // Build directly into the caller's null graph: CreateOrderedGraph rejects occupied outputs.
    // On later failure discard only the graph allocated by this invocation.
    status = rhi::CreateOrderedGraph(mState->Device, outGraph);
    if (status != Status::Ready)
    {
        return status;
    }
    status = internal::BuildGpuGraph(mState->Device, state, *jobOrNull, 0, outGraph, &target, visibilityOrNull);
    if (status != Status::Ready)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(mState->Device, outGraph));
    }
    return status;
}
Status Renderer::PrepareGpuPreviewGraphSequence(BorrowedView<const renderer::GpuPreview> jobs,
                                                BorrowedView<const rhi::TextureHandle> targets,
                                                rhi::OrderedGraph& outGraph,
                                                const VisibilityRasterPass* visibilityOrNull) noexcept
{
    return prepareGpuPreviewGraphSequence(jobs, targets, internal::GpuPreviewTileRegion{}, outGraph, visibilityOrNull);
}
Status Renderer::prepareGpuPreviewGraphSequence(BorrowedView<const renderer::GpuPreview> jobs,
                                                BorrowedView<const rhi::TextureHandle> targets,
                                                const internal::GpuPreviewTileRegion& region,
                                                rhi::OrderedGraph& outGraph,
                                                const VisibilityRasterPass* visibilityOrNull,
                                                const rhi::ComputeWorkload* prefixOrNull) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    Status status = RendererAdmission(mState->Device);
    if (status != Status::Ready)
    {
        return status;
    }
    if (jobs.IsValid() == false || targets.IsValid() == false || jobs.IsEmpty() == true ||
        jobs.GetSize() != targets.GetSize() || jobs.GetSize() > content::render_graph_format::MAX_RAY_PASSES)
    {
        return Status::InvalidDescription;
    }
    if (mState->GpuPreview->HasVisibilityBuffer != (visibilityOrNull != nullptr))
    {
        return Status::InvalidDescription;
    }
    StaticArray<const GpuPreviewRecord*, content::render_graph_format::MAX_RAY_PASSES> records{};
    GpuPreviewState& state = *mState->GpuPreview;
    for (usize index = 0; index < jobs.GetSize(); ++index)
    {
        GpuPreviewRecord* jobOrNull = Resolve(state.Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, jobs[index]);
        if (jobOrNull == nullptr)
        {
            return Status::InvalidHandle;
        }
        for (usize earlier = 0; earlier < index; ++earlier)
        {
            if (records[earlier] == jobOrNull)
            {
                return Status::InvalidDescription;
            }
        }
        status = PollGpuJob(mState->Device, state, *jobOrNull);
        if (status == Status::Ready && visibilityOrNull != nullptr)
        {
            status = PrepareVisibilityInput(mState->Device, state, *jobOrNull, *visibilityOrNull);
        }
        if (status != Status::Ready)
        {
            return status;
        }
        if (jobOrNull->WorkItemCount != 0 || jobOrNull->HasShaderOutputsOnly == true)
        {
            if (rhi::IsNull(targets[index]) == false || visibilityOrNull != nullptr || region.IsWhole() == false)
            {
                return Status::InvalidDescription;
            }
            records[index] = jobOrNull;
            continue;
        }
        if (rhi::IsNull(jobOrNull->StorageTexture) == false)
        {
            if (targets[index] != jobOrNull->StorageTexture || visibilityOrNull != nullptr || region.IsWhole() == false)
            {
                return Status::InvalidDescription;
            }
            records[index] = jobOrNull;
            continue;
        }
        for (const internal::GpuPreviewShaderTexture& texture : jobOrNull->ShaderTextures)
        {
            if (rhi::IsNull(texture.Texture) == false && texture.Texture == targets[index])
            {
                return Status::InvalidDescription;
            }
        }
        rhi::TextureDescription description;
        status = rhi::GetTextureDescription(mState->Device, targets[index], description);
        if (status != Status::Ready)
        {
            return status;
        }
        if ((jobOrNull->HasExplicitImageLaunch == false &&
             (description.Width != jobOrNull->Width || description.Height != jobOrNull->Height)) ||
            description.Attachment == false || description.Format != rhi::RasterFormat::Rgba8Unorm ||
            description.SampleCount != 1 ||
            (visibilityOrNull != nullptr && targets[index] == visibilityOrNull->Attachment.Color))
        {
            return Status::InvalidDescription;
        }
        // A tiled job dispatches only the band it prepared; whole-image jobs ignore the band.
        const internal::GpuPreviewTiles* tilesOrNull = jobOrNull->TilesOrNull.Get();
        if (tilesOrNull != nullptr && (region != tilesOrNull->Region || tilesOrNull->HasBindings == false))
        {
            return Status::InvalidState;
        }
        records[index] = jobOrNull;
    }
    return internal::BuildGpuGraphSequence(mState->Device,
                                           state,
                                           {records.GetData(), jobs.GetSize()},
                                           targets,
                                           outGraph,
                                           visibilityOrNull,
                                           prefixOrNull);
}
Status Renderer::AdvanceGpuPreview(renderer::GpuPreview handle,
                                   rhi::SurfaceHandle surface,
                                   rhi::SubmissionToken& outCompletion) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    Status status = RendererAdmission(mState->Device);
    if (status != Status::Ready)
    {
        return status;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    internal::GpuPreviewRecord* job = Resolve(state.Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (job == nullptr)
    {
        return Status::InvalidHandle;
    }
    status = PollGpuJob(mState->Device, state, *job);
    if (status != Status::Ready)
    {
        return status == Status::Pending ? Status::NotReady : status;
    }
    if (job->Info.Complete == true || job->WorkItemCount != 0 || job->HasShaderOutputsOnly == true ||
        rhi::IsNull(job->StorageTexture) == false)
    {
        return Status::InvalidState;
    }
    uint32 frame = 0;
    status = job->Output.SelectSlot(frame);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::OrderedGraph graph;
    status = internal::BuildGpuGraph(mState->Device, state, *job, frame, graph);
    if (status == Status::Ready)
    {
        status = rhi::ExecuteOrderedGraph(mState->Device, surface, graph, outCompletion);
    }
    static_cast<void>(rhi::DiscardOrderedGraph(mState->Device, graph));
    if (status != Status::Ready)
    {
        return status;
    }
    status = job->Output.RecordSubmission(frame, outCompletion);
    LUDUS_ASSERT(status == Status::Ready, "The job selected this slot for the submission");
    job->Frames[frame].Samples = job->Info.CompletedSamples + 1;
    job->Info.Pending = true;
    return status;
}
Status Renderer::GetGpuPreviewInfo(renderer::GpuPreview handle, GpuPreviewInfo& output) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    internal::GpuPreviewRecord* job = Resolve(state.Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (job == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status status = PollGpuJob(mState->Device, state, *job);
    if (Accepted(status) == false)
    {
        return status;
    }
    output = job->Info;
    return status;
}
Status
Renderer::AcquireGpuPreviewFrame(renderer::GpuPreview handle, GpuPreviewFrame& frame, GpuPreviewImage& output) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    if (Access::Owner(frame) != 0)
    {
        return Status::InvalidState;
    }
    internal::GpuPreviewState& state = *mState->GpuPreview;
    internal::GpuPreviewRecord* job = Resolve(state.Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (job == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status status = PollGpuJob(mState->Device, state, *job);
    if (Accepted(status) == false)
    {
        return status;
    }
    rhi::FrameLease lease;
    rhi::SubmissionToken producer;
    const Status acquired = job->Output.Acquire(lease, producer);
    if (acquired != Status::Ready)
    {
        return acquired;
    }
    const internal::GpuFrameRecord& image = job->Frames[lease.Slot];
    frame = Access::Make<GpuPreviewFrame>(
        {mState->Owner, lease.Generation, Access::Slot(handle) * rhi::FrameProducer::SLOT_COUNT + lease.Slot});
    output = {image.Texture, producer, job->Width, job->Height, image.Samples};
    return Status::Ready;
}
Status Renderer::Release(renderer::GpuPreview& handle) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    internal::GpuPreviewRecord* job =
        Resolve(mState->GpuPreview->Jobs, internal::GPU_PREVIEW_JOB_COUNT, mState->Owner, handle);
    if (job == nullptr)
    {
        return Status::InvalidHandle;
    }
    job->Owned = false;
    mState->RetireGpuPreviews();
    handle = {};
    return Status::Ready;
}
Status Renderer::Release(GpuPreviewFrame& handle) noexcept
{
    if (mState.Get() == nullptr || mState->GpuPreview.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    const usize slot = Access::Slot(handle);
    if (Access::Owner(handle) != mState->Owner ||
        slot >= internal::GPU_PREVIEW_JOB_COUNT * rhi::FrameProducer::SLOT_COUNT)
    {
        return Status::InvalidHandle;
    }
    GpuPreviewRecord& job = mState->GpuPreview->Jobs[slot / rhi::FrameProducer::SLOT_COUNT];
    const Status released = job.Output.Release(
    {
        .Slot = static_cast<uint32>(slot % rhi::FrameProducer::SLOT_COUNT),
        .Generation = Access::Generation(handle),
    });
    if (released != Status::Ready)
    {
        return released;
    }
    handle = {};
    mState->RetireGpuPreviews();
    return Status::Ready;
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
void RenderGraphRayPass::SetScenePreparationForTesting(usize workerTriangles, bool isHeld) noexcept
{
    gWorkerSceneTriangles.store(workerTriangles != 0 ? workerTriangles : internal::GPU_PREVIEW_WORKER_SCENE_TRIANGLES,
                                std::memory_order_relaxed);
    gIsWorkerPreparationHeld.store(isHeld, std::memory_order_release);
}
uint64 RenderGraphRayPass::GetScenePacksForTesting() noexcept
{
    return gGpuPreviewScenePacks.load(std::memory_order_acquire);
}
} // namespace ludus::graphics::renderer::internal
