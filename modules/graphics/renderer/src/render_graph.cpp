#include <ludus/graphics/renderer/rain.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include "../shaders/renderer_gpu_preview_layout.h"
#include "internal/dynamic_diffuse.h"
#include "internal/external_input.h"
#include "internal/gpu_denoiser.h"
#include "internal/gpu_preview_data.h"
#include "internal/gpu_preview_graph.h"
#include "internal/light_transformer_graph.h"
#include "internal/ltc_table_data.h"
#include "internal/raster_mesh_light_shadows.h"
#include "internal/render_graph_deferred.h"
#include "internal/render_graph_failure_words.h"
#include "internal/render_graph_metalfx.h"
#include "internal/render_graph_ordered.h"
#include "internal/render_graph_pool.h"
#include "internal/render_graph_program_cache.h"
#include "internal/render_graph_ray.h"
#include "internal/render_graph_ray_path.h"
#include "internal/render_graph_scene_resources.h"
#include "internal/render_graph_upscale.h"
#include "internal/render_graph_world_features.h"
#include "internal/scene_participation.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/frame_producer.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>
#include <new>

// Thanks to Donald Revie, "Designing a Data-Driven Renderer", GPU Pro 3,
// V.4, sections 4.4-4.8, and Arseny Kapoulkine, "Writing an Efficient Vulkan
// Renderer", GPU Zen 2, IV.4, sections 4.4-4.6: keep scene interpretation separate
// from authored techniques and prewarm complete immutable state. This original
// adapter uses retained Ludus snapshots, not their mutable context stacks.
// Per-draw uniform values follow Patrick Cozzi, "A Framework for GLSL Engine
// Uniforms", Game Engine Gems 2, chapter 6, sections 6.2-6.6: typed values are
// resolved before encoding and cached once per distinct value set, rather than
// becoming shader configurations; we use plan layout records, not string maps.
// Contract: docs/architecture/render-graph-authoring.md.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace math = foundation::math;
using Status = rhi::RasterStatus;
namespace
{
constexpr usize ROLE_COUNT = 2;
constexpr usize UPSCALE_TARGET_COUNT = 2;
constexpr usize MAX_COVERAGE = format::MAX_ITEMS * format::MAX_CAMERAS * ROLE_COUNT;
constexpr usize BOX_CORNER_COUNT = 8;
constexpr usize BOX_INDEX_COUNT = 36;
constexpr usize FLAT_INPUT_COUNT = 6;
constexpr usize MAX_RETAINED_SCENES = 3;
/// Material programs a forward-profile color context prewarms at most: the ordinary program plus the deferred
/// profile's surface-chart and probe programs (the forward-lit profile has only a chart program).
constexpr usize FORWARD_MATERIAL_PROGRAM_COUNT = 3;
/// Frozen ray compute ABI, visibility textures, structured storage, the diagnostic capture slot and the
/// renderer-owned tables.
constexpr usize RAY_COMPUTE_BINDING_CAPACITY =
    LUDUS_GRAPH_VISIBILITY_BINDING_COUNT + format::MAX_STORAGE_BUFFERS + 1 + LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT +
    LUDUS_GRAPH_FAILURE_BINDING_COUNT + LUDUS_GRAPH_WORLD_TABLE_BINDING_COUNT + format::MAX_PASS_EXTERNAL_INPUTS + 1;
constexpr usize MAX_COMPONENTS = 4;
/// Largest packed uniform bytes of one technique: every slot at its largest block.
constexpr usize MAX_TECHNIQUE_UNIFORM_BYTES = format::UNIFORM_SLOT_COUNT * format::MAX_UNIFORM_BLOCK_BYTES;
constexpr usize NO_SET = ~usize{0};
constexpr uint32 MAX_TECHNIQUE = static_cast<uint32>(format::TECHNIQUE_COUNT - 1);
constexpr uint32 MAX_TARGET = static_cast<uint32>(format::ShaderTarget::Dxil);
bool IsRayStorageTarget(BorrowedView<const format::Pass> passes, usize resource) noexcept
{
    for (const format::Pass& pass : passes)
    {
        if (format::UsesStorageTexture(pass) == true && pass.Color == resource)
        {
            return true;
        }
        for (const uint32 texture : pass.ShaderTextures)
        {
            if (texture == resource)
            {
                return true;
            }
        }
    }
    return false;
}

Status CreateRayStorageTarget(rhi::DeviceHandle device,
                              const rhi::TextureDescription& attachment,
                              BorrowedView<const format::Pass> passes,
                              usize resource,
                              rhi::TextureHandle& outTexture) noexcept
{
    for (const format::Pass& pass : passes)
    {
        for (uint32 slot = 0; slot < format::GetShaderTextureCount(pass); ++slot)
        {
            if (pass.ShaderTextures[slot] == resource && (pass.ShaderTextureClearMask & (uint32{1} << slot)) != 0)
            {
                rhi::TextureDescription description = attachment;
                description.IsStorage = true;
                return rhi::CreateTexture(device, description, {}, outTexture);
            }
        }
    }
    return internal::CreateGpuGraphStorageTexture(device,
                                                  { .Width = attachment.Width, .Height = attachment.Height },
                                                  outTexture);
}

bool ArePendingMembersValid(BorrowedView<const ScenePendingMember> members) noexcept
{
    if (members.IsValid() == false || members.GetSize() > format::MAX_ITEMS)
    {
        return false;
    }
    for (const ScenePendingMember& member : members)
    {
        if (member.SourceId == 0 || static_cast<usize>(member.Class) >= format::SCENE_CLASS_COUNT)
        {
            return false;
        }
    }
    return true;
}
bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
/// A Poll or Update result that records its step: NotReady only asks the caller to retry later.
bool IsRecordedFailure(Status status) noexcept
{
    return IsAccepted(status) == false && status != Status::NotReady;
}
bool IsColorTechnique(format::Technique technique) noexcept
{
    return format::GetTechniqueFamily(technique) == format::Technique::ColorAndDepth ||
           format::GetTechniqueFamily(technique) == format::Technique::MaskedColorAndDepth ||
           technique == format::Technique::RayTracing;
}
bool IsMaskedTechnique(format::Technique technique) noexcept
{
    return format::GetTechniqueFamily(technique) == format::Technique::MaskedColorAndDepth ||
           format::GetTechniqueFamily(technique) == format::Technique::MaskedDepthOnly;
}
/// Whether a technique's authored family covers the item's declared static coverage contract.
bool IsCompatible(const format::Pass& pass, const RenderGraphItem& item, const RenderGraphMesh& mesh) noexcept
{
    const format::Technique technique = pass.Program;
    if (pass.Selection == format::DrawSelection::Transparent)
    {
        return item.Coverage == RenderGraphMaterial::Transparent && mesh.Layout == RenderGraphLayout::Static;
    }
    // Admission checks that an explicit solid selection includes the technique's sole compatible class.
    return format::IsImageTechnique(technique) == false && mesh.Layout == RenderGraphLayout::Static &&
           ((item.Coverage == RenderGraphMaterial::Opaque && IsMaskedTechnique(technique) == false) ||
            (item.Coverage == RenderGraphMaterial::Masked && IsMaskedTechnique(technique) == true));
}
/// Most raster passes that produce one visibility pair: an opaque and a masked producer.
constexpr usize MAX_VISIBILITY_PRODUCERS = 2;
/// Whether a raster pass writes a visibility consumer's identity/depth pair from its camera and stores both aspects.
bool WritesVisibilityPair(const format::Pass& producer, const format::Pass& consumer) noexcept
{
    const format::Technique family = format::GetTechniqueFamily(producer.Program);
    return (family == format::Technique::ColorAndDepth || family == format::Technique::MaskedColorAndDepth) &&
           producer.Camera == consumer.Camera && producer.Color == consumer.Visibility &&
           producer.Depth == consumer.VisibilityDepth && producer.ColorLoad == producer.DepthLoad &&
           producer.ColorStore == format::Store::Store && producer.DepthStore == format::Store::Store;
}
/// Raster passes immediately before a visibility consumer that produce its pair: one Clear producer of either
/// coverage family, or a Clear producer followed by a Load producer of the other family, so a scene with opaque
/// and masked items keeps one visible surface per pixel. Zero rejects the plan. The cooker applies the same rule.
usize CountVisibilityProducers(BorrowedView<const format::Pass> passes, usize consumer) noexcept
{
    if (consumer == 0 || consumer >= passes.GetSize() ||
        WritesVisibilityPair(passes[consumer - 1], passes[consumer]) == false)
    {
        return 0;
    }
    const format::Pass& last = passes[consumer - 1];
    if (last.ColorLoad == format::Load::Clear)
    {
        return 1;
    }
    if (last.ColorLoad != format::Load::Load || consumer < MAX_VISIBILITY_PRODUCERS)
    {
        return 0;
    }
    const format::Pass& first = passes[consumer - MAX_VISIBILITY_PRODUCERS];
    return WritesVisibilityPair(first, passes[consumer]) == true && first.ColorLoad == format::Load::Clear &&
                   IsMaskedTechnique(first.Program) != IsMaskedTechnique(last.Program)
               ? MAX_VISIBILITY_PRODUCERS
               : 0;
}
Status CheckDevice(rhi::DeviceHandle device) noexcept
{
    rhi::DeviceInfo information;
    const rhi::DeviceStatus status = rhi::GetDeviceInfo(device, information);
    if (status != rhi::DeviceStatus::Ready)
    {
        return rhi::ToRasterStatus(status);
    }
    return information.FrameOpen == true ? Status::InvalidState : Status::Ready;
}
/// Largest carried block of one binding: the uniform range the layout must admit on every target.
usize GetBindingBytes(const RenderGraphPlan& plan, usize binding) noexcept
{
    usize bytes = 0;
    for (usize i = 0; i < plan.UniformBlocks.GetSize(); ++i)
    {
        const format::UniformBlock& block = plan.UniformBlocks[i];
        if (block.Binding == binding && block.Size > bytes)
        {
            bytes = block.Size;
        }
    }
    return bytes;
}
/// Whether a stage carries an artifact for any shader target.
bool HasShaderArtifact(const rhi::RasterShaderDescription& description) noexcept
{
    const rhi::ShaderDescription& artifact = description.Artifact;
    return artifact.Wgsl.empty() == false || artifact.Msl.empty() == false || artifact.Spirv.IsEmpty() == false ||
           artifact.GlslEs.empty() == false || artifact.Dxil.IsEmpty() == false ||
           artifact.MetalLibrary.IsEmpty() == false;
}
bool IsReadByStage(format::Visibility stages, rhi::ShaderStage stage) noexcept
{
    return stages == format::Visibility::Both ||
           (stages == format::Visibility::Vertex && stage == rhi::ShaderStage::Vertex) ||
           (stages == format::Visibility::Fragment && stage == rhi::ShaderStage::Fragment);
}
/// One stage must declare exactly the plan's bindings for its technique, as read-only uniform buffers.
bool HasPlanBindings(const rhi::RasterShaderDescription& description,
                     const RenderGraphPlan& plan,
                     format::Technique technique) noexcept
{
    usize expected = 0;
    for (usize i = 0; i < plan.UniformBindings.GetSize(); ++i)
    {
        const format::UniformBinding& binding = plan.UniformBindings[i];
        if (binding.Program != technique || IsReadByStage(binding.Stages, description.Artifact.Stage) == false)
        {
            continue;
        }
        ++expected;
        const rhi::RasterVisibility visibility = description.Artifact.Stage == rhi::ShaderStage::Vertex
                                                     ? rhi::RasterVisibility::Vertex
                                                     : rhi::RasterVisibility::Fragment;
        bool isFound = false;
        for (const rhi::RasterBinding& declared : description.Bindings)
        {
            isFound = isFound == true ||
                      (declared.Binding == binding.Slot && declared.Kind == rhi::RasterBindingKind::UniformBuffer &&
                       declared.Visibility == visibility && declared.MinSize == GetBindingBytes(plan, i) &&
                       declared.Count == 1 && declared.HasDynamicOffset == false &&
                       declared.Indexing == rhi::RasterBindingIndexing::Constant && declared.IsRuntimeSized == false &&
                       declared.HasPartialBinding == false);
        }
        if (isFound == false)
        {
            return false;
        }
    }
    return description.Bindings.GetSize() == expected;
}
bool HasFlatInterface(const rhi::RasterShaderDescription& vertex,
                      const rhi::RasterShaderDescription& fragment,
                      const RenderGraphPlan& plan,
                      format::Technique technique) noexcept
{
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || fragment.Artifact.Stage != rhi::ShaderStage::Fragment ||
        (vertex.Inputs.GetSize() != FLAT_INPUT_COUNT && vertex.Inputs.GetSize() != format::VISIBILITY_INPUT_COUNT) ||
        HasPlanBindings(vertex, plan, technique) == false || HasPlanBindings(fragment, plan, technique) == false)
    {
        return false;
    }
    for (usize i = 0; i < vertex.Inputs.GetSize(); ++i)
    {
        const rhi::RasterShaderInput& input = vertex.Inputs[i];
        if (input.Location != i || input.Format != (i == 0                 ? rhi::RasterVertexFormat::Float3
                                                    : i < FLAT_INPUT_COUNT ? rhi::RasterVertexFormat::Float4
                                                                           : rhi::RasterVertexFormat::Float2))
        {
            return false;
        }
    }
    return true;
}
bool AreArtifactsEqual(const rhi::ShaderDescription& left, const rhi::ShaderDescription& right) noexcept
{
    if (left.Wgsl != right.Wgsl || left.Msl != right.Msl || left.GlslEs != right.GlslEs ||
        left.WgslEntry != right.WgslEntry || left.MslEntry != right.MslEntry || left.GlslEsEntry != right.GlslEsEntry ||
        left.SpirvEntry != right.SpirvEntry || left.Spirv.GetSize() != right.Spirv.GetSize() ||
        left.DxilEntry != right.DxilEntry || left.Dxil.GetSize() != right.Dxil.GetSize() ||
        (left.Dxil.IsEmpty() == false &&
         std::memcmp(left.Dxil.GetDataOrNull(), right.Dxil.GetDataOrNull(), left.Dxil.GetSize()) != 0) ||
        left.MetalLibrary.GetSize() != right.MetalLibrary.GetSize() ||
        (left.MetalLibrary.IsEmpty() == false && std::memcmp(left.MetalLibrary.GetDataOrNull(),
                                                             right.MetalLibrary.GetDataOrNull(),
                                                             left.MetalLibrary.GetSize()) != 0))
    {
        return false;
    }
    for (usize i = 0; i < left.Spirv.GetSize(); ++i)
    {
        if (left.Spirv[i] != right.Spirv[i])
        {
            return false;
        }
    }
    return true;
}
/// The authored vertex and fragment of one technique; Composite entries are not techniques.
const rhi::RasterShaderDescription&
GetStage(const RenderGraphPrograms& programs, format::Technique technique, rhi::ShaderStage stage) noexcept
{
    const bool isVertex = stage == rhi::ShaderStage::Vertex;
    const usize index = static_cast<usize>(technique);
    if (index >= format::LEGACY_TECHNIQUE_COUNT && index < format::SCENE_TECHNIQUE_COUNT)
    {
        return programs
            .AdditionalRasterStages[(index - format::LEGACY_TECHNIQUE_COUNT) * format::TECHNIQUE_STAGE_COUNT +
                                    (isVertex == true ? 0 : 1)];
    }
    switch (technique)
    {
        case format::Technique::ColorAndDepth:
        case format::Technique::RayTracing:
            return isVertex == true ? programs.ColorVertex : programs.ColorFragment;
        case format::Technique::DepthOnly:
            return isVertex == true ? programs.DepthVertex : programs.DepthFragment;
        case format::Technique::MaskedColorAndDepth:
            return isVertex == true ? programs.MaskedColorVertex : programs.MaskedColorFragment;
        case format::Technique::MaskedDepthOnly:
            break;
        case format::Technique::MetalFxSpatialUpscale:
        case format::Technique::MetalFxSpatialPerceptualUpscale:
        case format::Technique::BilinearUpscale:
            return isVertex == true ? programs.CompositeVertex : programs.CompositeFragment;
    }
    return isVertex == true ? programs.MaskedDepthVertex : programs.MaskedDepthFragment;
}
/// The display curve a pass's fused ToneMap applies.
ToneCurve GetToneCurve(const format::Pass& pass) noexcept
{
    return pass.ToneMappingCurve == format::DisplayCurve::PbrNeutral ? ToneCurve::PbrNeutral : ToneCurve::Reinhard;
}
struct RayLaunchSize final
{
    uint32 Width;
    uint32 Height;
};
/// Extents at which one graph remembers a refused ray scene: a viewport and the smaller one it shows while a notice
/// or panel takes space, with room to spare.
constexpr usize REFUSED_SCENE_CAPACITY = 4;
#if defined(LUDUS_RENDERER_TEST_READBACK)
/// CPU ceiling for the ray contexts of graphs initialized next; zero keeps RENDER_GRAPH_RAY_CPU_BYTES.
usize nextRayCpuBytesForTesting = 0;
#endif
RayLaunchSize GetRayLaunchSize(const format::Pass& pass,
                               const StaticArray<format::Resource, format::MAX_RESOURCES>& resources) noexcept
{
    if (pass.WorkItemCount != 0)
    {
        return {1, 1};
    }
    if (pass.StorageLaunchWidth != 0)
    {
        return {pass.StorageLaunchWidth, pass.StorageLaunchHeight};
    }
    if (pass.ImageLaunchWidth != 0)
    {
        return {pass.ImageLaunchWidth, pass.ImageLaunchHeight};
    }
    const format::Resource& color = resources[pass.Color];
    return {color.Width, color.Height};
}
void BindRayShaderTextures(const format::Pass& pass,
                           const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures,
                           GpuPreviewGraphInvocation& outInvocation) noexcept
{
    if (pass.SourceColor != format::ABSENT)
    {
        outInvocation.ColorInput = textures[pass.SourceColor];
    }
    for (uint32 slot = 1; slot < format::GetSampledTextureCount(pass); ++slot)
    {
        outInvocation.AdditionalSampledTextures[slot - 1] = textures[format::GetSampledTexture(pass, slot)];
    }
    const uint32 count = format::GetShaderTextureCount(pass);
    for (uint32 slot = 0; slot < count; ++slot)
    {
        outInvocation.ShaderTextures[slot] = textures[pass.ShaderTextures[slot]];
    }
    outInvocation.ShaderTextureClearMask = pass.ShaderTextureClearMask;
    outInvocation.HasShaderOutputsOnly = count != 0 && pass.Color == format::ABSENT && pass.WorkItemCount == 0;
}
/// An execution report with no lowering: every pass and resource mapping ABSENT.
RenderGraphExecutionReport MakeExecutionReport(RenderGraphExecution execution) noexcept
{
    RenderGraphExecutionReport report;
    report.Execution = execution;
    for (uint32& pass : report.GraphPasses)
    {
        pass = format::ABSENT;
    }
    for (usize resource = 0; resource < format::MAX_RESOURCES; ++resource)
    {
        report.GraphResources[resource] = format::ABSENT;
        report.FirstPass[resource] = format::ABSENT;
        report.LastPass[resource] = format::ABSENT;
    }
    for (usize pass = 0; pass < format::MAX_PASSES; ++pass)
    {
        report.PhysicalPassOf[pass] = format::ABSENT;
        report.Boundaries[pass] = RenderGraphPassBoundary::None;
        report.BoundaryOperation[pass] = format::ABSENT;
        report.BoundaryResource[pass] = format::ABSENT;
        report.BoundaryVersion[pass] = format::ABSENT;
    }
    return report;
}
/// Copy a pass scope's name into an execution report.
void CopyPassName(const rhi::GpuScopeDescription& scope, RenderGraphPassName& outName) noexcept
{
    for (usize i = 0; i < outName.GetSize(); ++i)
    {
        outName[i] = scope.Name[i];
    }
}
/// Editor overlays belong to display color, never the visibility codec's triangle/instance IDs.
ViewDescription MakeRasterPassView(const ViewDescription& source,
                                   const RenderGraphPrograms& programs,
                                   const format::Pass& pass) noexcept
{
    const format::Technique technique = pass.Program;
    ViewDescription view = source;
    if (GetStage(programs, technique, rhi::ShaderStage::Vertex).Inputs.GetSize() == format::VISIBILITY_INPUT_COUNT ||
        format::GetTechniqueFamily(technique) == format::Technique::DepthOnly ||
        pass.Selection == format::DrawSelection::Transparent)
    {
        view.WorldGrid.IsVisible = false;
        view.Rain = {};
    }
    return view;
}
/// The camera a deferred pass resolves with: a live exposure replaces the metered or manual one of the view, so
/// both exposure modes show the value the script or control asked for.
ViewDescription MakeExposureView(const ViewDescription& source, const RenderGraphPassInputs& inputs) noexcept
{
    ViewDescription view = source;
    view.Exposure = inputs.ToneMappingExposure != 0 ? ExposureMode::Graph : view.Exposure;
    return view;
}
Status ValidateUniforms(const RenderGraphPlan& plan, StaticArray<bool, format::TECHNIQUE_COUNT> isUsed) noexcept
{
    const format::Header& header = plan.Description;
    if (plan.UniformBindings.IsValid() == false || plan.UniformBlocks.IsValid() == false ||
        plan.UniformFields.IsValid() == false || header.UniformBindingCount != plan.UniformBindings.GetSize() ||
        header.UniformBlockCount != plan.UniformBlocks.GetSize() ||
        header.UniformFieldCount != plan.UniformFields.GetSize() ||
        header.UniformValueCount > format::MAX_UNIFORM_VALUES ||
        plan.UniformBindings.GetSize() > format::MAX_UNIFORM_BINDINGS ||
        plan.UniformBlocks.GetSize() > format::MAX_UNIFORM_BLOCKS ||
        plan.UniformFields.GetSize() > format::MAX_UNIFORM_FIELDS ||
        (header.UniformValueCount == 0) != plan.UniformBindings.IsEmpty())
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < plan.UniformBindings.GetSize(); ++i)
    {
        const format::UniformBinding& binding = plan.UniformBindings[i];
        const uint32 program = static_cast<uint32>(binding.Program);
        const uint32 stages = static_cast<uint32>(binding.Stages);
        // Strict (technique, slot) order matches the Renderer's ascending layout concatenation.
        const bool isOrdered =
            i == 0 || static_cast<uint32>(plan.UniformBindings[i - 1].Program) < program ||
            (plan.UniformBindings[i - 1].Program == binding.Program && plan.UniformBindings[i - 1].Slot < binding.Slot);
        if (program > MAX_TECHNIQUE || isUsed[program] == false || binding.Slot >= format::UNIFORM_SLOT_COUNT ||
            stages == 0 || stages > static_cast<uint32>(format::Visibility::Both) || binding.ValueCount == 0 ||
            binding.ValueOffset > header.UniformValueCount ||
            binding.ValueCount > header.UniformValueCount - binding.ValueOffset || isOrdered == false)
        {
            return Status::InvalidDescription;
        }
    }
    for (usize i = 0; i < plan.UniformBlocks.GetSize(); ++i)
    {
        const format::UniformBlock& block = plan.UniformBlocks[i];
        if (block.Binding >= plan.UniformBindings.GetSize() || static_cast<uint32>(block.Target) > MAX_TARGET ||
            block.Size == 0 || block.Size > format::MAX_UNIFORM_BLOCK_BYTES || block.Size % sizeof(float32) != 0)
        {
            return Status::InvalidDescription;
        }
        for (usize earlier = 0; earlier < i; ++earlier)
        {
            if (plan.UniformBlocks[earlier].Binding == block.Binding &&
                plan.UniformBlocks[earlier].Target == block.Target)
            {
                return Status::InvalidDescription;
            }
        }
    }
    for (usize i = 0; i < plan.UniformFields.GetSize(); ++i)
    {
        const format::UniformField& field = plan.UniformFields[i];
        if (field.Binding >= plan.UniformBindings.GetSize() || static_cast<uint32>(field.Target) > MAX_TARGET ||
            field.Components == 0 || field.Components > MAX_COMPONENTS || field.ByteOffset % sizeof(float32) != 0 ||
            field.ValueOffset > plan.UniformBindings[field.Binding].ValueCount ||
            field.Components > plan.UniformBindings[field.Binding].ValueCount - field.ValueOffset)
        {
            return Status::InvalidDescription;
        }
        bool hasBlock = false;
        for (usize block = 0; block < plan.UniformBlocks.GetSize(); ++block)
        {
            const format::UniformBlock& candidate = plan.UniformBlocks[block];
            hasBlock = hasBlock == true || (candidate.Binding == field.Binding && candidate.Target == field.Target &&
                                            field.ByteOffset <= candidate.Size &&
                                            field.Components * sizeof(float32) <= candidate.Size - field.ByteOffset);
        }
        if (hasBlock == false)
        {
            return Status::InvalidDescription;
        }
    }
    return Status::Ready;
}
/// The selected target must carry a complete layout: one block per binding and fields
/// that write every logical value exactly once, in schema order.
Status ValidateTargetUniforms(const RenderGraphPlan& plan, format::ShaderTarget target) noexcept
{
    for (usize binding = 0; binding < plan.UniformBindings.GetSize(); ++binding)
    {
        bool hasBlock = false;
        for (usize i = 0; i < plan.UniformBlocks.GetSize(); ++i)
        {
            hasBlock = hasBlock == true ||
                       (plan.UniformBlocks[i].Binding == binding && plan.UniformBlocks[i].Target == target);
        }
        uint32 covered = 0;
        for (usize i = 0; i < plan.UniformFields.GetSize(); ++i)
        {
            const format::UniformField& field = plan.UniformFields[i];
            if (field.Binding != binding || field.Target != target)
            {
                continue;
            }
            if (field.ValueOffset != covered)
            {
                return Status::Unsupported;
            }
            covered += field.Components;
        }
        if (hasBlock == false || covered != plan.UniformBindings[binding].ValueCount)
        {
            return Status::Unsupported;
        }
    }
    return Status::Ready;
}
bool AreNamesEqual(BorrowedView<const char> a, BorrowedView<const char> b) noexcept
{
    return a.GetSize() == b.GetSize() &&
           (a.IsEmpty() == true || std::memcmp(a.GetDataOrNull(), b.GetDataOrNull(), a.GetSize()) == 0);
}
/// Whether the external input table is within the contract, names each row uniquely and covers every pass's slots.
bool AreExternalInputTablesValid(const RenderGraphPlan& plan) noexcept
{
    if (plan.ExternalInputs.IsValid() == false || plan.ExternalInputNames.IsValid() == false ||
        plan.ExternalInputs.GetSize() > format::MAX_EXTERNAL_INPUTS ||
        plan.ExternalInputNames.GetSize() != plan.ExternalInputs.GetSize())
    {
        return false;
    }
    for (usize input = 0; input < plan.ExternalInputs.GetSize(); ++input)
    {
        const BorrowedView<const char> name = plan.ExternalInputNames[input];
        rhi::GpuDebugName validated;
        if (format::IsExternalInputAdmitted(plan.ExternalInputs[input]) == false || name.IsValid() == false ||
            name.IsEmpty() == true || rhi::MakeGpuDebugName(name, validated) == false)
        {
            return false;
        }
        for (usize earlier = 0; earlier < input; ++earlier)
        {
            if (AreNamesEqual(plan.ExternalInputNames[earlier], name) == true)
            {
                return false;
            }
        }
    }
    for (const format::Pass& pass : plan.Passes)
    {
        if (format::AreExternalInputsAdmitted(pass, plan.ExternalInputs.GetSize()) == false)
        {
            return false;
        }
    }
    return true;
}
Status ValidatePlan(const RenderGraphPlan& plan) noexcept
{
    if (plan.Description.Version != format::VERSION || plan.Resources.IsValid() == false ||
        plan.Passes.IsValid() == false || plan.Cameras.IsValid() == false || plan.PassNames.IsValid() == false ||
        (plan.PassNames.IsEmpty() == false && plan.PassNames.GetSize() != plan.Passes.GetSize()) ||
        plan.Description.ResourceCount != plan.Resources.GetSize() ||
        plan.Description.PassCount != plan.Passes.GetSize() || plan.Resources.IsEmpty() == true ||
        plan.Passes.IsEmpty() == true || plan.Resources.GetSize() > format::MAX_RESOURCES ||
        plan.Passes.GetSize() > format::MAX_PASSES || plan.Description.CameraCount != plan.Cameras.GetSize() ||
        plan.Description.CameraCount == 0 || plan.Description.CameraCount > format::MAX_CAMERAS)
    {
        return Status::InvalidDescription;
    }
    if (AreExternalInputTablesValid(plan) == false)
    {
        return Status::InvalidDescription;
    }
    uint32 surfaceOwner = format::ABSENT;
    usize rayPassCount = 0;
    bool hasEndedRaySequence = false;
    bool isVisibilitySequence = false;
    StaticArray<bool, format::MAX_RESOURCES> colorDefined{};
    StaticArray<bool, format::MAX_RESOURCES> depthDefined{};
    StaticArray<bool, format::MAX_RESOURCES> hasRayColor{};
    StaticArray<bool, format::MAX_CAMERAS> hasCameraRoute{};
    StaticArray<bool, format::TECHNIQUE_COUNT> isUsed{};
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        const format::Resource& resource = plan.Resources[i];
        if (resource.Width == 0 || resource.Height == 0 || resource.Backing >= plan.Resources.GetSize() ||
            resource.IsSurface > 1 || resource.IsExported > 1 ||
            (resource.Encoding != format::ColorEncoding::Rgba8Unorm &&
             (resource.Encoding != format::ColorEncoding::Rgba16Float || resource.Kind != format::Aspect::Color ||
              resource.IsSurface != 0)) ||
            (resource.Kind != format::Aspect::Color && resource.Kind != format::Aspect::Depth &&
             resource.Kind != format::Aspect::Buffer))
        {
            return Status::InvalidDescription;
        }
        if (resource.Kind == format::Aspect::Buffer)
        {
            if (resource.Backing != i || resource.IsSurface != 0 || resource.IsExported != 0 || resource.Height != 1 ||
                resource.Width % format::RAY_BUFFER_WORD_BYTES != 0 || resource.Width > format::MAX_RAY_BUFFER_BYTES ||
                (resource.BytesPerPixel == 0 && resource.ViewNumerator != 0) ||
                resource.BytesPerPixel > format::MAX_RAY_BUFFER_PIXEL_BYTES ||
                resource.BytesPerPixel % format::RAY_BUFFER_WORD_BYTES != 0)
            {
                return Status::InvalidDescription;
            }
            continue;
        }
        if (resource.IsSurface == 1)
        {
            if (surfaceOwner != format::ABSENT && surfaceOwner != resource.Backing)
            {
                return Status::Unsupported;
            }
            surfaceOwner = resource.Backing;
        }
        for (usize earlier = 0; earlier < i; ++earlier)
        {
            if (resource.Kind == format::Aspect::Depth && plan.Resources[earlier].Kind == format::Aspect::Depth &&
                plan.Resources[earlier].Backing == resource.Backing)
            {
                return Status::Unsupported;
            }
        }
        if (resource.BytesPerPixel != 0)
        {
            return Status::InvalidDescription;
        }
        const format::Resource& backing = plan.Resources[resource.Backing];
        if (backing.Backing != resource.Backing || backing.Width != resource.Width ||
            backing.Height != resource.Height || backing.ViewNumerator != resource.ViewNumerator ||
            backing.ViewDenominator != resource.ViewDenominator || backing.IsSurface != resource.IsSurface ||
            (resource.Kind == format::Aspect::Color && resource.Backing != i) ||
            (resource.IsExported == 1 && resource.IsSurface == 1))
        {
            return Status::Unsupported;
        }
    }
    for (usize camera = 0; camera < plan.Cameras.GetSize(); ++camera)
    {
        const uint32 target = plan.Cameras[camera].Target;
        if (target >= plan.Resources.GetSize() ||
            (plan.Resources[target].IsExported == 0 &&
             (plan.Resources[target].IsSurface == 0 || plan.Resources[target].Kind != format::Aspect::Color)))
        {
            return Status::InvalidDescription;
        }
    }
    if (internal::AreSceneDomainsConsistent(plan.Passes) == false)
    {
        return Status::InvalidDescription;
    }
    for (usize passIndex = 0; passIndex < plan.Passes.GetSize(); ++passIndex)
    {
        const format::Pass& pass = plan.Passes[passIndex];
        if (static_cast<uint32>(pass.Program) > MAX_TECHNIQUE || format::IsDrawSelectionValid(pass) == false)
        {
            return Status::InvalidDescription;
        }
        const bool isBufferDispatch = pass.WorkItemCount != 0;
        const bool isStorageDispatch = format::UsesStorageTexture(pass) == true;
        const bool hasExplicitImageLaunch = pass.ImageLaunchWidth != 0;
        const bool hasLegacyStorageLaunch = pass.StorageLaunchWidth != 0;
        const uint32 sampledTextures = format::GetSampledTextureCount(pass);
        for (uint32 slot = 0; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
        {
            const uint32 texture = format::GetSampledTexture(pass, slot);
            if (slot >= sampledTextures)
            {
                if (texture != format::ABSENT && (slot != 0 || pass.Program == format::Technique::RayTracing))
                {
                    return Status::InvalidDescription;
                }
                continue;
            }
            if (texture >= plan.Resources.GetSize() || texture == pass.Color || hasRayColor[texture] == false ||
                pass.Visibility != format::ABSENT || isBufferDispatch == true)
            {
                return Status::InvalidDescription;
            }
        }
        const uint32 shaderTextures = format::GetShaderTextureCount(pass);
        if ((pass.ShaderTextureClearMask >> shaderTextures) != 0)
        {
            return Status::InvalidDescription;
        }
        const bool hasShaderOutputsOnly = shaderTextures != 0 && pass.Color == format::ABSENT;
        for (uint32 slot = 0; slot < format::MAX_SHADER_TEXTURES; ++slot)
        {
            const uint32 texture = pass.ShaderTextures[slot];
            if (slot >= shaderTextures)
            {
                if (texture != format::ABSENT)
                {
                    return Status::InvalidDescription;
                }
                continue;
            }
            if (texture >= plan.Resources.GetSize() || plan.Resources[texture].Kind != format::Aspect::Color ||
                plan.Resources[texture].IsSurface != 0 || texture == pass.Color || texture == pass.Visibility ||
                texture == pass.VisibilityDepth)
            {
                return Status::InvalidDescription;
            }
            for (uint32 sampledSlot = 0; sampledSlot < sampledTextures; ++sampledSlot)
            {
                if (format::GetSampledTexture(pass, sampledSlot) == texture)
                {
                    return Status::InvalidDescription;
                }
            }
            for (uint32 earlier = 0; earlier < slot; ++earlier)
            {
                if (pass.ShaderTextures[earlier] == texture)
                {
                    return Status::InvalidDescription;
                }
            }
        }
        if ((shaderTextures != 0 && (pass.Program != format::Technique::RayTracing || isStorageDispatch == true ||
                                     pass.Visibility != format::ABSENT || pass.VisibilityDepth != format::ABSENT)) ||
            (hasShaderOutputsOnly == true &&
             ((isBufferDispatch == false && hasExplicitImageLaunch == false) || pass.AccumulationSamples != 0 ||
              pass.ToneMappingExposure != 0 || pass.DenoisingQuality != 0 || pass.ColorLoad != format::Load::Discard ||
              pass.ColorStore != format::Store::Discard)) ||
            hasExplicitImageLaunch != (pass.ImageLaunchHeight != 0) ||
            hasLegacyStorageLaunch != (pass.StorageLaunchHeight != 0) ||
            (hasLegacyStorageLaunch == true &&
             (hasExplicitImageLaunch == true ||
              uint64{pass.StorageLaunchWidth} * pass.StorageLaunchHeight > format::MAX_SCENE_WORK_ITEMS)) ||
            (hasExplicitImageLaunch == true &&
             (pass.Program != format::Technique::RayTracing || isBufferDispatch == true ||
              uint64{pass.ImageLaunchWidth} * pass.ImageLaunchHeight > format::MAX_SCENE_WORK_ITEMS)) ||
            (isStorageDispatch == true &&
             (pass.Program != format::Technique::RayTracing || isBufferDispatch == true ||
              pass.Visibility != format::ABSENT || pass.VisibilityDepth != format::ABSENT ||
              pass.AccumulationSamples != 0 || pass.ToneMappingExposure != 0 || pass.DenoisingQuality != 0)) ||
            (isStorageDispatch == false && pass.Color != format::ABSENT &&
             IsRayStorageTarget(plan.Passes, pass.Color) == true) ||
            (pass.Depth < plan.Resources.GetSize() &&
             IsRayStorageTarget(plan.Passes, plan.Resources[pass.Depth].Backing) == true))
        {
            return Status::InvalidDescription;
        }
        if (isBufferDispatch == true &&
            (pass.Program != format::Technique::RayTracing || pass.WorkItemCount > format::MAX_SCENE_WORK_ITEMS ||
             pass.Camera != format::ABSENT || pass.Color != format::ABSENT))
        {
            return Status::InvalidDescription;
        }
        if (format::IsImageTechnique(pass.Program) == true)
        {
            if (pass.Camera >= plan.Cameras.GetSize() || pass.Color >= plan.Resources.GetSize() ||
                pass.SourceColor >= plan.Resources.GetSize() || pass.SourceColor == pass.Color ||
                plan.Resources[pass.SourceColor].Kind != format::Aspect::Color ||
                plan.Resources[pass.SourceColor].IsSurface != 0 || colorDefined[pass.SourceColor] == false ||
                plan.Resources[pass.Color].Kind != format::Aspect::Color || pass.Depth != format::ABSENT ||
                pass.ColorLoad != format::Load::Clear || pass.ColorStore != format::Store::Store ||
                pass.DepthLoad != format::Load::Discard || pass.DepthStore != format::Store::Discard ||
                pass.AllowsRepeatedCoverage != 0 || pass.SceneData != 0 || pass.RayProgram != 0 ||
                pass.Buffer0 != format::ABSENT || pass.Buffer1 != format::ABSENT || pass.Visibility != format::ABSENT ||
                pass.VisibilityDepth != format::ABSENT || pass.AccumulationSamples != 0 ||
                pass.ToneMappingExposure != 0 || pass.ToneMappingCurve != format::DisplayCurve::Reinhard ||
                pass.DenoisingQuality != 0 || pass.Antialiasing != format::SpatialAntialiasing::Off)
            {
                return Status::InvalidDescription;
            }
            if (pass.Program != format::Technique::BilinearUpscale &&
                (plan.Resources[pass.Color].Width < plan.Resources[pass.SourceColor].Width ||
                 plan.Resources[pass.Color].Height < plan.Resources[pass.SourceColor].Height))
            {
                return Status::InvalidDescription;
            }
            colorDefined[pass.Color] = true;
            depthDefined[pass.Color] = false;
            hasCameraRoute[pass.Camera] =
                hasCameraRoute[pass.Camera] == true || plan.Cameras[pass.Camera].Target == pass.Color;
            hasEndedRaySequence = rayPassCount != 0;
            continue;
        }
        if (pass.SourceColor != format::ABSENT && pass.Program != format::Technique::RayTracing)
        {
            return Status::InvalidDescription;
        }
        if ((isBufferDispatch == false && pass.Camera >= plan.Description.CameraCount) ||
            (pass.Program != format::Technique::RayTracing && pass.Depth >= plan.Resources.GetSize()) ||
            pass.AllowsRepeatedCoverage > 1 ||
            static_cast<uint32>(pass.ColorLoad) > static_cast<uint32>(format::Load::Discard) ||
            static_cast<uint32>(pass.DepthLoad) > static_cast<uint32>(format::Load::Discard) ||
            static_cast<uint32>(pass.ColorStore) > static_cast<uint32>(format::Store::Discard) ||
            static_cast<uint32>(pass.DepthStore) > static_cast<uint32>(format::Store::Discard))
        {
            return Status::InvalidDescription;
        }
        isUsed[static_cast<usize>(pass.Program)] = true;
        if (isBufferDispatch == false)
        {
            const uint32 requiredTarget = plan.Cameras[pass.Camera].Target;
            hasCameraRoute[pass.Camera] =
                hasCameraRoute[pass.Camera] == true || pass.Color == requiredTarget || pass.Depth == requiredTarget;
            for (uint32 slot = 0; slot < shaderTextures; ++slot)
            {
                hasCameraRoute[pass.Camera] =
                    hasCameraRoute[pass.Camera] == true || pass.ShaderTextures[slot] == requiredTarget;
            }
        }
        if ((pass.SceneData & ~::ludus::content::render_graph_format::SCENE_DATA_ALL) != 0 ||
            (pass.SceneData & ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY) == 0)
        {
            return Status::InvalidDescription;
        }
        if (pass.DenoisingQuality > static_cast<uint32>(format::ProcessingQuality::High) ||
            pass.AccumulationSamples > format::MAX_ACCUMULATION_SAMPLES ||
            (pass.Program != format::Technique::RayTracing &&
             (pass.AccumulationSamples != 0 || pass.DenoisingQuality != 0)) ||
            format::IsToneMappingAdmitted(pass) == false || format::IsAntialiasingAdmitted(pass) == false)
        {
            return Status::InvalidDescription;
        }
        if (static_cast<uint32>(pass.Traversal) > static_cast<uint32>(format::RayTraversal::ComputeBvh) ||
            (pass.Program != format::Technique::RayTracing && pass.Traversal != format::RayTraversal::NativeQuery))
        {
            return Status::InvalidDescription;
        }
        if (pass.Program == format::Technique::RayTracing)
        {
            if (hasEndedRaySequence == true || pass.RayProgram >= format::MAX_RAY_PROGRAMS)
            {
                return Status::Unsupported;
            }
            const StaticArray<uint32, format::MAX_RAY_BUFFERS> buffers{{pass.Buffer0, pass.Buffer1}};
            for (const uint32 buffer : buffers)
            {
                if (buffer != format::ABSENT &&
                    (buffer >= plan.Resources.GetSize() || plan.Resources[buffer].Kind != format::Aspect::Buffer))
                {
                    return Status::InvalidDescription;
                }
            }
            if (pass.Buffer0 != format::ABSENT && pass.Buffer0 == pass.Buffer1)
            {
                return Status::InvalidDescription;
            }
            ++rayPassCount;
            for (uint32 slot = 0; slot < shaderTextures; ++slot)
            {
                const uint32 texture = pass.ShaderTextures[slot];
                colorDefined[texture] = true;
                hasRayColor[texture] = true;
            }
            if (isBufferDispatch == true)
            {
                if (rayPassCount > format::MAX_RAY_PASSES || pass.Depth != format::ABSENT ||
                    pass.ColorLoad != format::Load::Discard || pass.ColorStore != format::Store::Discard ||
                    pass.DepthLoad != format::Load::Discard || pass.DepthStore != format::Store::Discard ||
                    (pass.Buffer0 == format::ABSENT && pass.Buffer1 == format::ABSENT && shaderTextures == 0) ||
                    pass.Visibility != format::ABSENT || pass.VisibilityDepth != format::ABSENT ||
                    pass.SourceColor != format::ABSENT || pass.Traversal == format::RayTraversal::HardwarePipeline ||
                    pass.AccumulationSamples != 0 || pass.ToneMappingExposure != 0 || pass.DenoisingQuality != 0 ||
                    isVisibilitySequence == true)
                {
                    return Status::Unsupported;
                }
                continue;
            }
            if (hasShaderOutputsOnly == true)
            {
                if (rayPassCount > format::MAX_RAY_PASSES || pass.Depth != format::ABSENT ||
                    pass.DepthLoad != format::Load::Discard || pass.DepthStore != format::Store::Discard ||
                    isVisibilitySequence == true)
                {
                    return Status::Unsupported;
                }
                continue;
            }
            if (rayPassCount > format::MAX_RAY_PASSES || pass.Color >= plan.Resources.GetSize() ||
                pass.Depth != format::ABSENT || plan.Resources[pass.Color].Kind != format::Aspect::Color ||
                plan.Resources[pass.Color].IsSurface != 0 ||
                pass.ColorLoad != (isStorageDispatch == true ? format::Load::Load : format::Load::Clear) ||
                (isStorageDispatch == true && colorDefined[pass.Color] == true) ||
                pass.ColorStore != format::Store::Store || pass.DepthLoad != format::Load::Discard ||
                pass.DepthStore != format::Store::Discard)
            {
                return Status::Unsupported;
            }
            if ((pass.Visibility == format::ABSENT) != (pass.VisibilityDepth == format::ABSENT))
            {
                return Status::InvalidDescription;
            }
            // One ray sequence is either wholly ordinary or wholly visibility-driven.
            const bool hasVisibility = pass.Visibility != format::ABSENT;
            if (rayPassCount > 1 && hasVisibility != isVisibilitySequence)
            {
                return Status::Unsupported;
            }
            isVisibilitySequence = hasVisibility;
            if (hasVisibility == true)
            {
                if (passIndex == 0 || pass.Visibility >= plan.Resources.GetSize() ||
                    pass.VisibilityDepth >= plan.Resources.GetSize() || pass.Visibility == pass.Color)
                {
                    return Status::InvalidDescription;
                }
                const format::Pass& previous = plan.Passes[passIndex - 1];
                const format::Resource& visibility = plan.Resources[pass.Visibility];
                const format::Resource& depth = plan.Resources[pass.VisibilityDepth];
                const format::Resource& target = plan.Resources[pass.Color];
                if (visibility.Kind != format::Aspect::Color || depth.Kind != format::Aspect::Depth ||
                    depth.Backing != pass.Visibility || visibility.IsSurface != 0 || visibility.Width != target.Width ||
                    visibility.Height != target.Height || visibility.ViewNumerator != target.ViewNumerator ||
                    visibility.ViewDenominator != target.ViewDenominator || colorDefined[pass.Visibility] == false ||
                    depthDefined[pass.Visibility] == false ||
                    (hasExplicitImageLaunch == true &&
                     (visibility.ViewNumerator != 0 || visibility.Width != pass.ImageLaunchWidth ||
                      visibility.Height != pass.ImageLaunchHeight)))
                {
                    return Status::Unsupported;
                }
                // Later passes reread the image the sequence's raster producer wrote; ray passes
                // write only their own color and buffers, so no pass in between can change it.
                if (previous.Program == format::Technique::RayTracing)
                {
                    if (previous.Camera != pass.Camera || previous.Visibility != pass.Visibility ||
                        previous.VisibilityDepth != pass.VisibilityDepth)
                    {
                        return Status::Unsupported;
                    }
                }
                else if (CountVisibilityProducers(plan.Passes, passIndex) == 0)
                {
                    return Status::Unsupported;
                }
            }
            colorDefined[pass.Color] = true;
            depthDefined[pass.Color] = false;
            hasRayColor[pass.Color] = true;
            continue;
        }
        hasEndedRaySequence = rayPassCount != 0;
        if (pass.RayProgram != 0 || pass.Buffer0 != format::ABSENT || pass.Buffer1 != format::ABSENT ||
            pass.Visibility != format::ABSENT || pass.VisibilityDepth != format::ABSENT)
        {
            return Status::InvalidDescription;
        }
        const format::Resource& depth = plan.Resources[pass.Depth];
        if (depth.Kind != format::Aspect::Depth ||
            (pass.DepthLoad == format::Load::Load && depthDefined[depth.Backing] == false))
        {
            return Status::InvalidDescription;
        }
        depthDefined[depth.Backing] = pass.DepthStore == format::Store::Store &&
                                      (pass.DepthLoad == format::Load::Clear ||
                                       (pass.DepthLoad == format::Load::Load && depthDefined[depth.Backing] == true));
        if (IsColorTechnique(pass.Program) == true)
        {
            if (pass.Color >= plan.Resources.GetSize())
            {
                return Status::InvalidDescription;
            }
            const format::Resource& color = plan.Resources[pass.Color];
            if (color.Kind != format::Aspect::Color || depth.Backing != pass.Color ||
                (pass.ColorLoad == format::Load::Load && colorDefined[pass.Color] == false))
            {
                return Status::Unsupported;
            }
            colorDefined[pass.Color] = pass.ColorStore == format::Store::Store &&
                                       (pass.ColorLoad == format::Load::Clear ||
                                        (pass.ColorLoad == format::Load::Load && colorDefined[pass.Color] == true));
        }
        else
        {
            if (pass.Color != format::ABSENT ||
                (pass.ColorLoad == format::Load::Load && colorDefined[depth.Backing] == false))
            {
                return Status::InvalidDescription;
            }
            colorDefined[depth.Backing] =
                pass.ColorStore == format::Store::Store &&
                (pass.ColorLoad == format::Load::Clear ||
                 (pass.ColorLoad == format::Load::Load && colorDefined[depth.Backing] == true));
        }
    }
    for (usize camera = 0; camera < plan.Description.CameraCount; ++camera)
    {
        if (hasCameraRoute[camera] == false)
        {
            return Status::InvalidDescription;
        }
    }
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        const format::Resource& resource = plan.Resources[i];
        const bool isDefined =
            resource.Kind == format::Aspect::Depth ? depthDefined[resource.Backing] : colorDefined[i];
        if ((resource.IsExported == 1 || (resource.Kind == format::Aspect::Color && resource.IsSurface == 1)) &&
            isDefined == false)
        {
            return Status::InvalidDescription;
        }
    }
    usize usedCount = 0;
    for (const bool hasProgram : isUsed)
    {
        usedCount += hasProgram == true ? 1 : 0;
    }
    if (usedCount > format::MAX_AUTHORED_TECHNIQUES)
    {
        return Status::Unsupported;
    }
    return ValidateUniforms(plan, isUsed);
}
/// The complete RHI description of a backing: RGBA8 color with private Depth32, one sample.
/// A depth-only backing keeps this color image: RHI attachments always pair color with private
/// depth, and every raster pipeline targets at least one color format.
rhi::TextureDescription MakeAttachmentDescription(const format::Resource& backing) noexcept
{
    rhi::TextureDescription description;
    description.Width = backing.Width;
    description.Height = backing.Height;
    description.Format = backing.Encoding == format::ColorEncoding::Rgba16Float ? rhi::RasterFormat::Rgba16Float
                                                                                : rhi::RasterFormat::Rgba8Unorm;
    description.Attachment = true;
    return description;
}
/// Whether any logical resource exported from the plan lives in this backing allocation.
bool IsExportBacking(BorrowedView<const format::Resource> resources, usize backing) noexcept
{
    bool isExported = false;
    for (usize i = 0; i < resources.GetSize(); ++i)
    {
        isExported = isExported == true || (resources[i].Backing == backing && resources[i].IsExported == 1);
    }
    return isExported;
}
Status CreateZeroedGraphBuffer(rhi::DeviceHandle device, uint32 capacity, rhi::BufferHandle& outBuffer) noexcept
{
    Array<uint8> zeros;
    if (zeros.TryResize(capacity) == false)
    {
        return Status::OutOfMemory;
    }
    return rhi::CreateBuffer(device,
                             {rhi::BufferRole::Storage, capacity},
                             {zeros.GetData(), zeros.GetSize()},
                             outBuffer);
}
/// Name a prepared graph texture "RenderGraph/Resource/<index>" after its plan resource, so
/// native captures correlate it with graph diagnostics. Diagnostic only: rejection, such as
/// renaming a pooled texture inside a recording frame, never changes preparation.
void NameGraphTexture(rhi::DeviceHandle device, rhi::TextureHandle texture, usize index) noexcept
{
    constexpr char PREFIX[] = "RenderGraph/Resource/";
    constexpr usize DECIMAL_BASE = 10;
    constexpr usize MAX_DECIMAL_DIGITS = 20;
    StaticArray<char, MAX_DECIMAL_DIGITS> digits{};
    usize digitCount = 0;
    do
    {
        digits[digitCount++] = static_cast<char>('0' + index % DECIMAL_BASE);
        index /= DECIMAL_BASE;
    } while (index != 0);
    StaticArray<char, rhi::GPU_SCOPE_NAME_BYTES> text{};
    usize length = sizeof(PREFIX) - 1;
    std::memcpy(text.GetData(), PREFIX, length);
    while (digitCount != 0)
    {
        text[length++] = digits[--digitCount];
    }
    static_cast<void>(rhi::SetDebugName(device, texture, {text.GetData(), length}));
}
} // namespace
Status ResolveRenderGraphResource(const format::Resource& resource,
                                  uint32 referenceWidth,
                                  uint32 referenceHeight,
                                  format::Resource& outResource) noexcept
{
    if (resource.ViewDenominator == 0 || resource.ViewDenominator > format::MAX_TARGET_EXTENT ||
        resource.ViewNumerator > format::MAX_TARGET_EXTENT)
    {
        return Status::InvalidDescription;
    }
    const bool isBuffer = resource.Kind == format::Aspect::Buffer;
    if ((isBuffer == false && resource.BytesPerPixel != 0) ||
        (isBuffer == true && (resource.Width == 0 || resource.Width > format::MAX_RAY_BUFFER_BYTES ||
                              resource.Width % format::RAY_BUFFER_WORD_BYTES != 0 || resource.Height != 1 ||
                              resource.BytesPerPixel > format::MAX_RAY_BUFFER_PIXEL_BYTES ||
                              resource.BytesPerPixel % format::RAY_BUFFER_WORD_BYTES != 0 ||
                              (resource.BytesPerPixel == 0 && resource.ViewNumerator != 0))))
    {
        return Status::InvalidDescription;
    }
    format::Resource resolved = resource;
    if (resource.ViewNumerator != 0)
    {
        if (referenceWidth == 0 || referenceHeight == 0)
        {
            return Status::NotReady;
        }
        const uint64 width =
            (uint64{referenceWidth} * resource.ViewNumerator + resource.ViewDenominator - 1) / resource.ViewDenominator;
        const uint64 height = (uint64{referenceHeight} * resource.ViewNumerator + resource.ViewDenominator - 1) /
                              resource.ViewDenominator;
        if (width > format::MAX_TARGET_EXTENT || height > format::MAX_TARGET_EXTENT)
        {
            return Status::CapacityExceeded;
        }
        if (isBuffer == true)
        {
            const uint64 capacity = width * height * resource.BytesPerPixel;
            if (capacity > format::MAX_RAY_BUFFER_BYTES)
            {
                return Status::CapacityExceeded;
            }
            resolved.Width = static_cast<uint32>(capacity);
            resolved.Height = 1;
        }
        else
        {
            resolved.Width = static_cast<uint32>(width);
            resolved.Height = static_cast<uint32>(height);
        }
    }
    if (isBuffer == true)
    {
        outResource = resolved;
        return Status::Ready;
    }
    if (resolved.Width == 0 || resolved.Height == 0)
    {
        return Status::InvalidDescription;
    }
    if (resolved.Width > format::MAX_TARGET_EXTENT || resolved.Height > format::MAX_TARGET_EXTENT)
    {
        return Status::CapacityExceeded;
    }
    outResource = resolved;
    return Status::Ready;
}
struct RenderGraph::State final
{
    rhi::DeviceHandle Device{};
    format::Header Header{};
    format::ShaderTarget Target = format::ShaderTarget::Spirv;
    StaticArray<format::Resource, format::MAX_RESOURCES> Resources{};
    StaticArray<format::Pass, format::MAX_PASSES> Passes{};
    StaticArray<rhi::GpuScopeDescription, format::MAX_PASSES> PassScopes{};
    // Only the validated active prefix is copied and read; unused capacity has no stage.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    StaticArray<format::UniformBinding, format::MAX_UNIFORM_BINDINGS> UniformBindings{};
    StaticArray<format::StorageBuffer, format::MAX_STORAGE_BUFFERS> StorageBuffers{};
    usize StorageBufferCount = 0;
    StaticArray<format::UniformBlock, format::MAX_UNIFORM_BLOCKS> UniformBlocks{};
    StaticArray<format::UniformField, format::MAX_UNIFORM_FIELDS> UniformFields{};
    /// Uniform range of each binding: its largest carried block, matching the stage MinSize.
    StaticArray<usize, format::MAX_UNIFORM_BINDINGS> BindingBytes{};
    StaticArray<rhi::TextureHandle, format::MAX_RESOURCES> Textures{};
    StaticArray<rhi::BufferHandle, format::MAX_RESOURCES> Buffers{};
    /// Backings leased from PoolOrNull and returned to it on destruction; exports never are.
    StaticArray<bool, format::MAX_RESOURCES> IsPooled{};
    RenderGraphAttachmentPool* PoolOrNull = nullptr;
    RenderGraphAllocationReport Allocation{};
    core::UniquePtr<internal::LightTransformerGraph> Model;
    struct AttachmentReplacement final
    {
        rhi::DeviceHandle Device{};
        RenderGraphAttachmentPool* PoolOrNull = nullptr;
        core::UniquePtr<internal::RenderGraphMetalFxResources> MetalFxResources;
        uint32 Count = 0;
        StaticArray<format::Resource, format::MAX_RESOURCES> Resources{};
        StaticArray<rhi::TextureHandle, format::MAX_RESOURCES> Textures{};
        StaticArray<rhi::BufferHandle, format::MAX_RESOURCES> Buffers{};
        StaticArray<bool, format::MAX_RESOURCES> IsPooled{};
        ~AttachmentReplacement() noexcept
        {
            for (usize i = 0; i < Count; ++i)
            {
                if (IsPooled[i] == true && internal::RenderGraphPoolAccess::IsBound(*PoolOrNull) == true)
                {
                    internal::RenderGraphPoolAccess::Release(*PoolOrNull,
                                                             MakeAttachmentDescription(Resources[i]),
                                                             Textures[i]);
                }
                else
                {
                    static_cast<void>(rhi::Destroy(Device, Textures[i]));
                }
                static_cast<void>(rhi::Destroy(Device, Buffers[i]));
            }
        }
    };
    core::UniquePtr<AttachmentReplacement> Resizing;
    core::UniquePtr<internal::RenderGraphMetalFxResources> MetalFxResources;
    /// Commit only beside the scene prepared for these dimensions. The local retired set
    /// releases old leases through RHI completion, using the same pool ownership ledger.
    void PublishResize() noexcept
    {
        if (Resizing.Get() == nullptr)
        {
            return;
        }
        for (usize i = 0; i < Header.ResourceCount; ++i)
        {
            const format::Resource resource = Resources[i];
            if (Resizing->Buffers[i] != rhi::BufferHandle{})
            {
                const rhi::BufferHandle retired = Buffers[i];
                Buffers[i] = Resizing->Buffers[i];
                Resizing->Buffers[i] = retired;
            }
            const rhi::TextureHandle texture = Textures[i];
            const bool isPooled = IsPooled[i];
            Resources[i] = Resizing->Resources[i];
            Textures[i] = Resizing->Textures[i];
            IsPooled[i] = Resizing->IsPooled[i];
            Resizing->Resources[i] = resource;
            Resizing->Textures[i] = texture;
            Resizing->IsPooled[i] = isPooled;
        }
        MetalFxResources.Swap(Resizing->MetalFxResources);
        Resizing.Reset();
        HasValidOutput = false;
        OutputRevision = 0;
    }
    StaticArray<Renderer, format::TECHNIQUE_COUNT> Contexts{};
    StaticArray<bool, format::TECHNIQUE_COUNT> IsUsed{};
    // Raster-only label exports use the same visibility ABI without a ray consumer.
    bool HasVisibilityInputs = false;
    StaticArray<bool, format::TECHNIQUE_COUNT> HasViews{};
    StaticArray<bool, format::TECHNIQUE_COUNT> UsesHdrAttachment{};
    /// Recipe keys copied from Programs for this device's target; Programs.RecipeKeys is cleared after the copy.
    StaticArray<RenderGraphRecipeKey, format::TECHNIQUE_COUNT> RecipeKeys{};
    StaticArray<bool, format::TECHNIQUE_COUNT> HasRecipeKey{};
    /// Poll reached Ready for every pipeline compiled from the technique's stages.
    StaticArray<bool, format::TECHNIQUE_COUNT> IsRecipePrepared{};
    /// Render/Encode calls rejected while the technique's pipelines were still preparing.
    StaticArray<uint64, format::TECHNIQUE_COUNT> RecipeMisses{};
    bool HasRaySetup = false;
    /// CPU preparation ceiling the ray context is created with; tests lower it to reach a refusal cheaply.
    usize RayCpuBytes = RENDER_GRAPH_RAY_CPU_BYTES;
    /// Updates that built a ray scene, for tests that check a refused scene is not built again.
    uint64 RaySceneBuilds = 0;
    StaticArray<bool, format::TECHNIQUE_COUNT> IsBound{};
    RenderGraphPrograms Programs{};
    /// Capture-variant RayCompute bindings with the appended capture slot; Programs borrows them.
    // RasterBinding initializes Visibility to Both for every nested element.
    StaticArray<rhi::RasterBinding, RAY_COMPUTE_BINDING_CAPACITY>
        RayComputeBindings{}; // NOLINT(bugprone-invalid-enum-default-initialization)
    internal::RenderGraphRayPathCapture RayPathCapture;
    /// Capture-only replacement for every positive authored Accumulate limit; zero keeps the authored limits.
    uint32 AccumulationLimitOverride = 0;
    /// Capture-only bands of each ray sample (SetRayTileGrid), each rendered by its own submission.
    RenderGraphRayTileGrid RayTileGrid{};
    /// Most cells of RayTileGrid the next ray frame dispatches (SetRayTileCells).
    uint32 RayTileCells = 1;
    /// The band the next ray frame dispatches.
    [[nodiscard]] internal::GpuPreviewTileRegion GetNextRayTile() const noexcept
    {
        return internal::MakeGpuPreviewTileRegion(RayTileGrid.Columns,
                                                  RayTileGrid.Rows,
                                                  Current->NextRayTileCell,
                                                  RayTileCells);
    }
    /// Recording path of later frames (SetExecution) and the latest ordered-graph lowering.
    RenderGraphExecution Execution = RenderGraphExecution::Direct;
    bool ShouldPruneEmptyPasses = true;
    RenderGraphExecutionReport ExecutionReport = MakeExecutionReport(RenderGraphExecution::Direct);
    /// Failure summary read-back of PollRayFailures, in flight while HasFailureReadback.
    rhi::ReadbackTicket FailureReadback{};
    bool HasFailureReadback = false;
    uint32 FailurePass = format::ABSENT;
    void ReleaseFailureReadback() noexcept
    {
        if (HasFailureReadback == true)
        {
            static_cast<void>(rhi::Release(Device, FailureReadback));
            HasFailureReadback = false;
        }
    }
    /// Dependencies of a graph initialized without a shared cache; declared before the programs leasing from it.
    RenderGraphProgramCache PrivateProgramCache;
    /// The caller's shared cache, or PrivateProgramCache; set by Initialize and outlives UpscalePrograms.
    RenderGraphProgramCache* ProgramCacheOrNull = nullptr;
    StaticArray<internal::RenderGraphUpscaleProgram, UPSCALE_TARGET_COUNT> UpscalePrograms{};
    StaticArray<bool, UPSCALE_TARGET_COUNT> HasUpscalePrograms{};
    /// Packed bytes of the distinct value sets of the technique being prepared; reused per Update.
    StaticArray<StaticArray<uint8, MAX_TECHNIQUE_UNIFORM_BYTES>, format::MAX_UNIFORM_SETS> Packed{};
    StaticArray<uint8, MAX_TECHNIQUE_UNIFORM_BYTES> Candidate{};
    internal::ForwardSceneResources ForwardResources;
    MaterialProgram ForwardProgram{};
    /// Program drawing static surfaces with a ready chart: the forward chart fragment, or in the deferred profile the
    /// chart G-buffer fragment.
    MaterialProgram ForwardSurfaceChartProgram{};
    /// Deferred program drawing GI Probe Receivers through the probe G-buffer fragment.
    MaterialProgram ForwardProbeProgram{};
    internal::RenderGraphDeferredProgram DeferredProgram;
    bool HasDeferredProgram = false;
    /// Update's cameras in the depth convention this graph draws; see RenderGraph::CanUseReverseDepth.
    StaticArray<ViewDescription, format::MAX_CAMERAS> AdmittedCameras{};
    /// Sky, haze and substituted scene inputs of the latest ray scene preparation; reused across updates.
    internal::RenderGraphWorldTables WorldTables;
    bool HasForwardLighting = false;
    bool HasForwardProgram = false;
    bool HasForwardSurfaceChartProgram = false;
    bool HasForwardProbeProgram = false;
    bool HasForwardResources = false;
    using PassInputs = StaticArray<RenderGraphPassInputs, format::MAX_PASSES>;
    /// Replacements the next Update prepares its views with (SetPassInputs). A scene and a camera update keep the
    /// values they were prepared with, so the drawable frame never mixes two sets.
    PassInputs RequestedInputs{};
    using ExternalInputSet = StaticArray<SharedPtr<internal::ExternalInputPublication>, format::MAX_EXTERNAL_INPUTS>;
    StaticArray<format::ExternalInput, format::MAX_EXTERNAL_INPUTS> ExternalInputs{};
    StaticArray<rhi::GpuDebugName, format::MAX_EXTERNAL_INPUTS> ExternalInputNames{};
    uint32 ExternalInputCount = 0;
    /// Slots that the shared ray kernel binds: the most external inputs of any pass.
    uint32 KernelExternalInputCount = 0;
    /// Publications the next Update binds (SetExternalInput). Like RequestedInputs, a scene and a camera update share
    /// ownership of the set they were prepared with, so records and count never mix two publications.
    ExternalInputSet RequestedExternalInputs{};
    RenderGraphExternalInputRejection ExternalInputRejection{};
    [[nodiscard]] Status RejectExternalInput(RenderGraphExternalInputError error, uint32 input, Status status) noexcept
    {
        ExternalInputRejection = { .Error = error, .Input = input };
        return status;
    }
    /// Storage of a pass's external input slots. The kernel is shared, so a slot the pass does not read borrows the
    /// table's first input; both are read-only.
    [[nodiscard]] internal::GpuPreviewExternalInputs
    GetExternalInputStorage(const format::Pass& pass, const ExternalInputSet& inputs) const noexcept
    {
        internal::GpuPreviewExternalInputs storage{};
        for (uint32 slot = 0; slot < KernelExternalInputCount; ++slot)
        {
            const uint32 input = pass.ExternalInputs[slot] == format::ABSENT ? 0 : pass.ExternalInputs[slot];
            storage[slot] = {inputs[input]->Buffer, inputs[input]->ByteSize};
        }
        return storage;
    }
    /// Whether the kernel of a pass binds other external input storage after a replacement. Unread slots count, because
    /// they borrow the table's first input.
    [[nodiscard]] bool HasReplacedExternalInputs(const format::Pass& pass,
                                                 const ExternalInputSet& replacement) const noexcept
    {
        for (uint32 slot = 0; slot < KernelExternalInputCount; ++slot)
        {
            const uint32 input = pass.ExternalInputs[slot] == format::ABSENT ? 0 : pass.ExternalInputs[slot];
            // A new scene snapshot can retain the very same stream. Adopt its owner on commit without recreating
            // the work-item binding. A different publisher or device may have its own version sequence.
            const internal::ExternalInputPublication& previous = *Current->ExternalInputs[input];
            const internal::ExternalInputPublication& next = *replacement[input];
            if (previous.Buffer != next.Buffer || previous.Revision != next.Revision ||
                previous.Activation != next.Activation)
            {
                return true;
            }
        }
        return false;
    }
    /// The pass with its live replacements: the capture's sample limit first, then the requested one. A pass that
    /// does not accumulate or tone map keeps its zero, which disables either.
    [[nodiscard]] format::Pass ResolvePass(usize pass, const PassInputs& inputs) const noexcept
    {
        format::Pass operation = Passes[pass];
        if (operation.AccumulationSamples != 0)
        {
            const uint32 requested =
                AccumulationLimitOverride != 0 ? AccumulationLimitOverride : inputs[pass].AccumulationSamples;
            operation.AccumulationSamples = requested != 0 ? requested : operation.AccumulationSamples;
        }
        if (operation.ToneMappingExposure != 0 && inputs[pass].ToneMappingExposure != 0)
        {
            operation.ToneMappingExposure = inputs[pass].ToneMappingExposure;
        }
        return operation;
    }
    /// The largest accumulation limit of this graph, which bounds the submitted-sample counter.
    [[nodiscard]] LUDUS_INLINE uint32 GetMaximumAccumulationSamples() const noexcept
    {
        return AccumulationLimitOverride != 0 ? AccumulationLimitOverride : format::MAX_ACCUMULATION_SAMPLES;
    }
    /// Count one valid ray frame: the next band, and a sample once its last band was submitted.
    void CountRayFrame() noexcept
    {
        if (HasRaySetup == false)
        {
            return;
        }
        Current->HasEncodedModel = true;
        Current->NextRayTileCell = internal::GetNextGpuPreviewTileCell(GetNextRayTile());
        if (Current->NextRayTileCell == 0 && Current->SubmittedRaySamples < GetMaximumAccumulationSamples())
        {
            ++Current->SubmittedRaySamples;
        }
    }
    [[nodiscard]] LUDUS_INLINE Renderer& GetContext(format::Technique technique) noexcept
    {
        const format::Technique context =
            Programs.HasClusteredForward == true && technique == format::Technique::DepthOnly
                ? format::Technique::ColorAndDepth
                : technique;
        return Contexts[static_cast<usize>(context)];
    }
    [[nodiscard]] LUDUS_INLINE bool HasForwardProfile() const noexcept
    {
        return Programs.ForwardVertex.Inputs.IsEmpty() == false;
    }
    /// Count one draw request against every used technique whose pipelines are still preparing.
    void NoteRecipeMisses() noexcept
    {
        for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
        {
            if (IsUsed[i] == true && IsRecipePrepared[i] == false)
            {
                ++RecipeMisses[i];
            }
        }
    }
    struct Scene final
    {
        State* OwnerOrNull = nullptr;
        LightTransformerEncoding Model;
        bool HasEncodedModel = false;
        core::UniquePtr<internal::ForwardSceneGeneration> ForwardGeneration;
        internal::DynamicDiffuse Probes;
        bool HasFoliage = false;
        StaticArray<StaticArray<Mesh, format::MAX_MESHES>, format::TECHNIQUE_COUNT> Meshes{};
        StaticArray<bool, format::MAX_MESHES> HasMeshes{};
        StaticArray<StaticArray<UniformSet, format::MAX_UNIFORM_SETS>, format::TECHNIQUE_COUNT> UniformSets{};
        StaticArray<usize, format::TECHNIQUE_COUNT> UniformSetCounts{};
        /// Distinct value set drawn for each item by each bound technique, or NO_SET.
        StaticArray<StaticArray<usize, format::MAX_ITEMS>, format::TECHNIQUE_COUNT> ItemSets{};
        StaticArray<Snapshot, format::MAX_PASSES> Snapshots{};
        StaticArray<PreparedView, format::MAX_PASSES> Views{};
        StaticArray<core::UniquePtr<internal::RenderGraphDeferredPass>, format::MAX_PASSES> DeferredPasses{};
        // Destroy ray bindings before the last snapshot owner can retire their buffers.
        ExternalInputSet ExternalInputs{};
        StaticArray<internal::RenderGraphRayPass, format::MAX_PASSES> RayPasses{};
        StaticArray<internal::RenderGraphUpscalePass, format::MAX_PASSES> UpscalePasses{};
        /// Shared with the scene that this one replaces while their extents and materials stay the same.
        StaticArray<SharedPtr<internal::RenderGraphDeferredTargets>, format::MAX_PASSES> DeferredTargets{};
        rhi::OrderedGraph RayGraph{};
        bool IsRayGraphPrepared = false;
        /// OrderedGraph or MergedOrderedGraph lowering of the next frame; rebuilt between frames.
        rhi::OrderedGraph RasterGraph{};
        bool IsRasterGraphPrepared = false;
        StaticArray<ViewDescription, format::MAX_CAMERAS> Cameras{};
        StaticArray<CameraPreparationReport, format::MAX_PASSES> Preparations{};
        PassInputs Inputs{};
        /// Draws of each raster pass; a forward generation holds its own.
        StaticArray<Array<SceneItem>, format::MAX_PASSES> Items{};
        StaticArray<bool, format::MAX_PASSES> HasSnapshots{};
        StaticArray<bool, format::MAX_PASSES> HasViews{};
        usize MeshCount = 0;
        uint64 Revision = 0;
        uint64 ContentRevision = 0;
        uint64 DeferredAttachmentBytes = 0;
        internal::SceneMemberTablePtr Members;
        /// What the latest encoded frame of this scene did with each pass.
        StaticArray<ScenePassActivity, format::MAX_PASSES> Activities{};
        StaticArray<ScenePassDecision, format::MAX_PASSES> Decisions{};
        StaticArray<ScenePassDecision, format::MAX_PASSES> RecordedDecisions{};
        uint64 SubmissionNanoseconds = 0;
        RenderGraphSceneRevisions Revisions{};
        /// Atmosphere of the ray camera the World-feature tables were resolved from (internal::AreRayAtmospheresEqual).
        AtmosphereDescription RayAtmosphere{};
        RenderGraphCoveragePolicy CoveragePolicy = RenderGraphCoveragePolicy::RejectIncomplete;
        /// Ray launch extents of the resources the scene was prepared for.
        StaticArray<RayLaunchSize, format::MAX_PASSES> LaunchSizes{};
        /// @brief Cameras of the newest Update that offered this Pending scene's content again while it prepared.
        ///
        /// A large World's ray scene prepares for seconds on the renderer's worker, while the editor sends a camera
        /// revision every frame of navigation. Starting the scene over for each would never finish it, so the scene
        /// keeps preparing and Poll prepares these cameras once it publishes. Discarded with the scene.
        bool HasQueuedCameras = false;
        StaticArray<ViewDescription, format::MAX_CAMERAS> QueuedCameras{};
        usize QueuedCameraCount = 0;
        uint64 QueuedRevision = 0;
        internal::DirectionalNearFootprint QueuedFootprint{};
        ExternalInputSet QueuedExternalInputs{};
        /// Samples whose every band was submitted; one per frame when untiled.
        uint32 SubmittedRaySamples = 0;
        /// First grid cell of the band the next ray frame dispatches; zero at a sample boundary.
        uint32 NextRayTileCell = 0;
        ~Scene() noexcept
        {
            if (OwnerOrNull != nullptr)
            {
                static_cast<void>(rhi::DiscardOrderedGraph(OwnerOrNull->Device, RayGraph));
                static_cast<void>(rhi::DiscardOrderedGraph(OwnerOrNull->Device, RasterGraph));
                for (usize i = 0; i < OwnerOrNull->Header.PassCount; ++i)
                {
                    DeferredPasses[i].Reset();
                    DeferredTargets[i].Reset();
                    Renderer& context = OwnerOrNull->GetContext(OwnerOrNull->Passes[i].Program);
                    static_cast<void>(context.Release(Views[i]));
                    static_cast<void>(context.Release(Snapshots[i]));
                }
                for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
                {
                    for (usize mesh = 0; mesh < MeshCount; ++mesh)
                    {
                        static_cast<void>(OwnerOrNull->Contexts[i].Release(Meshes[i][mesh]));
                    }
                    for (usize set = 0; set < UniformSetCounts[i]; ++set)
                    {
                        static_cast<void>(OwnerOrNull->Contexts[i].Release(UniformSets[i][set]));
                    }
                }
            }
        }
    };
    core::UniquePtr<Scene> Current;
    core::UniquePtr<Scene> Pending;
    struct CameraUpdate final
    {
        State* OwnerOrNull = nullptr;
        Scene* SourceOrNull = nullptr;
        StaticArray<PreparedView, format::MAX_PASSES> Views{};
        StaticArray<core::UniquePtr<internal::RenderGraphDeferredPass>, format::MAX_PASSES> DeferredPasses{};
        StaticArray<bool, format::MAX_PASSES> HasRayCamera{};
        StaticArray<ViewDescription, format::MAX_CAMERAS> Cameras{};
        StaticArray<CameraPreparationReport, format::MAX_PASSES> Preparations{};
        PassInputs Inputs{};
        ExternalInputSet ExternalInputs{};
        SharedPtr<internal::PreparedShadowResources> Shadows;
        uint64 Revision = 0;
        ~CameraUpdate() noexcept
        {
            if (OwnerOrNull == nullptr)
            {
                return;
            }
            for (usize i = 0; i < OwnerOrNull->Header.PassCount; ++i)
            {
                if (HasRayCamera[i] == true)
                {
                    SourceOrNull->RayPasses[i].DiscardCamera();
                }
                DeferredPasses[i].Reset();
                static_cast<void>(OwnerOrNull->GetContext(OwnerOrNull->Passes[i].Program).Release(Views[i]));
            }
        }
    };
    core::UniquePtr<CameraUpdate> PendingCamera;
    Status PrepareDeferredView(core::UniquePtr<internal::RenderGraphDeferredPass>& inoutPass,
                               internal::RenderGraphDeferredTargets& inoutTargets,
                               PreparedView view,
                               const ViewDescription& camera,
                               const internal::ForwardSceneGeneration& lighting,
                               const internal::DynamicDiffuse& probes,
                               const format::Pass& operation,
                               const internal::PreparedShadowResources* replacementOrNull = nullptr) noexcept
    {
        if (inoutPass.Get() == nullptr)
        {
            internal::RenderGraphDeferredPass* allocationOrNull = new (std::nothrow) internal::RenderGraphDeferredPass;
            if (allocationOrNull == nullptr)
            {
                return Status::OutOfMemory;
            }
            inoutPass = core::UniquePtr<internal::RenderGraphDeferredPass>{allocationOrNull};
            const internal::PreparedShadowResources& shadows =
                replacementOrNull != nullptr ? *replacementOrNull : lighting.GetShadowResources();
            const Status status = inoutPass->Initialize(
                inoutTargets,
                GetContext(format::Technique::ColorAndDepth),
                view,
                camera,
                shadows.LightWords,
                lighting.GetMeshLightCount(),
                lighting.GetMeshLightGridWord(),
                rhi::IsNull(shadows.Atlas.Texture) == false,
                shadows.Atlas.Sampled,
                operation,
                {
                    .AtmosphereSunIndex = lighting.FindDirectionalLightIndex(camera.Atmosphere.SunSourceId),
                    .AtmosphereMoonIndex = lighting.FindDirectionalLightIndex(camera.Atmosphere.MoonSourceId),
                    .LightingViewLightIndex = lighting.FindLightIndex(camera.LightingViewSourceId),
                    .NearTableWord = shadows.NearTableWord,
                    .DynamicProbes = probes.GetField(),
                });
            if (IsAccepted(status) == false)
            {
                if (status == Status::Unsupported &&
                    (camera.RasterClearGlassThicknessMetres > 0 || camera.ShouldRenderRasterWater == true))
                {
                    LastRejection = RenderGraphSceneRejection::ClearGlassProfile;
                }
                return status;
            }
        }
        return inoutPass->Poll();
    }
    /// Whether every pass draws and rebuilds positions in reverse-Z depth; see RenderGraph::CanUseReverseDepth.
    [[nodiscard]] bool CanUseReverseDepth() const noexcept
    {
        return IsUsed[static_cast<usize>(format::Technique::RayTracing)] == false && HasVisibilityInputs == false;
    }
    /// Prepare replacements for what a camera update changes in the current scene: the view values of passes with a
    /// camera, and the bindings of every pass whose external input storage changed.
    Status PrepareCameras(BorrowedView<const ViewDescription> cameras,
                          uint64 revision,
                          const internal::DirectionalNearFootprint& footprint,
                          const ExternalInputSet& externalInputs) noexcept
    {
        LUDUS_PROFILE_SCOPE(RenderGraphPrepareCameras);
        CameraUpdate* allocationOrNull = new (std::nothrow) CameraUpdate;
        core::UniquePtr<CameraUpdate> candidate{allocationOrNull};
        if (candidate.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
        candidate->OwnerOrNull = this;
        candidate->SourceOrNull = Current.Get();
        if (Current->ForwardGeneration.Get() != nullptr)
        {
            const Status shadows = Current->ForwardGeneration->PrepareCameraShadows(footprint, candidate->Shadows);
            if (IsAccepted(shadows) == false)
            {
                return shadows;
            }
        }
        candidate->Revision = revision;
        candidate->Inputs = RequestedInputs;
        candidate->ExternalInputs = externalInputs;
        // Buffer-only launches were created with this projection (RenderGraphRayPass::Initialize).
        ViewDescription neutralView;
        neutralView.OrthographicCamera = true;
        for (usize i = 0; i < cameras.GetSize(); ++i)
        {
            candidate->Cameras[i] = cameras[i];
            candidate->Cameras[i].OverlayToClip = cameras[i].WorldToClip;
        }
        for (usize i = 0; i < Header.PassCount; ++i)
        {
            const format::Pass& pass = Passes[i];
            const bool isBufferDispatch = pass.WorkItemCount != 0;
            // A pass without a camera keeps its bindings unless they name storage that this update releases.
            if (format::IsImageTechnique(pass.Program) == true ||
                (isBufferDispatch == true && HasReplacedExternalInputs(pass, candidate->ExternalInputs) == false))
            {
                continue;
            }
            Status status = Status::NotReady;
            if (pass.Program == format::Technique::RayTracing)
            {
                const format::Pass operation = ResolvePass(i, candidate->Inputs);
                status =
                    Current->RayPasses[i].PrepareCamera(isBufferDispatch == true ? neutralView : cameras[pass.Camera],
                                                        revision,
                                                        operation.ToneMappingExposure,
                                                        operation.AccumulationSamples,
                                                        GetExternalInputStorage(operation, candidate->ExternalInputs));
                candidate->HasRayCamera[i] = IsAccepted(status);
            }
            else
            {
                ViewReport viewReport;
                ViewDescription view = MakeRasterPassView(candidate->Cameras[pass.Camera], Programs, pass);
                view.PreviousFoliageView = Current->Views[i];
                status =
                    GetContext(pass.Program).PrepareView(Current->Snapshots[i], view, candidate->Views[i], viewReport);
                candidate->Preparations[i] = viewReport.Preparation;
            }
            if (IsAccepted(status) == false)
            {
                return status;
            }
        }
        PendingCamera.Swap(candidate);
        return Status::Pending;
    }
    Status PollCameras() noexcept
    {
        if (Producer.IsNull() == false)
        {
            const Status producer = rhi::GetStatus(Device, Producer);
            if (producer != Status::Ready)
            {
                return producer;
            }
        }
        CameraUpdate& update = *PendingCamera;
        for (usize i = 0; i < Header.PassCount; ++i)
        {
            if (format::IsImageTechnique(Passes[i].Program) == true ||
                (Passes[i].WorkItemCount != 0 && update.HasRayCamera[i] == false))
            {
                continue;
            }
            Status status = update.HasRayCamera[i] == true ? Current->RayPasses[i].PollCamera()
                                                           : GetContext(Passes[i].Program).GetStatus(update.Views[i]);
            if (status == Status::Ready && Programs.HasClusteredDeferred == true &&
                Passes[i].Program == format::Technique::ColorAndDepth)
            {
                if (update.Shadows.Get() != nullptr)
                {
                    status = update.Shadows->Poll();
                    if (status == Status::Ready)
                    {
                        status = GetContext(Passes[i].Program)
                                     .prepareDeferredShadows(Current->Snapshots[i],
                                                             Current->ForwardGeneration->GetMeshLightShadowCasters(),
                                                             update.Shadows->Atlas);
                    }
                }
                if (status == Status::Ready)
                {
                    status = PrepareDeferredView(update.DeferredPasses[i],
                                                 *Current->DeferredTargets[i],
                                                 update.Views[i],
                                                 MakeExposureView(update.Cameras[Passes[i].Camera], update.Inputs[i]),
                                                 *Current->ForwardGeneration,
                                                 Current->Probes,
                                                 ResolvePass(i, update.Inputs),
                                                 update.Shadows.Get());
                }
            }
            if (status != Status::Ready)
            {
                if (status != Status::Pending)
                {
                    PendingCamera.Reset();
                }
                return status;
            }
        }
        // Every replacement is ready. Retire the old binding snapshots before swapping them.
        static_cast<void>(rhi::DiscardOrderedGraph(Device, Current->RayGraph));
        Current->IsRayGraphPrepared = false;
        DiscardRasterGraph();
        // Publication cannot allocate or fail, and no producer is open.
        for (usize i = 0; i < Header.PassCount; ++i)
        {
            if (format::IsImageTechnique(Passes[i].Program) == true ||
                (Passes[i].WorkItemCount != 0 && update.HasRayCamera[i] == false))
            {
                continue;
            }
            if (update.HasRayCamera[i] == true)
            {
                Current->RayPasses[i].CommitCamera();
                update.HasRayCamera[i] = false;
            }
            else
            {
                static_cast<void>(GetContext(Passes[i].Program).Release(Current->Views[i]));
                Current->DeferredPasses[i].Swap(update.DeferredPasses[i]);
                Current->Views[i] = update.Views[i];
                update.Views[i] = {};
            }
        }
        if (update.Shadows.Get() != nullptr)
        {
            Current->ForwardGeneration->CommitCameraShadows(update.Shadows);
        }
        Current->Cameras = update.Cameras;
        Current->Preparations = update.Preparations;
        Current->SubmissionNanoseconds = 0;
        Current->Inputs = update.Inputs;
        Current->ExternalInputs = update.ExternalInputs;
        Current->Revision = update.Revision;
        Current->SubmittedRaySamples = 0;
        Current->NextRayTileCell = 0;
        if (Report.SceneRevision == update.Revision)
        {
            Report.IsReady = true;
        }
        PendingCamera.Reset();
        return Status::Ready;
    }
    internal::SceneRoleRules RoleRules;
    /// Members of the latest Update, kept when it is refused; shared with the scene that Update prepared.
    internal::SceneMemberTablePtr LatestMembers;
    uint64 LatestRevision = 0;
    /// Item copies with the Scene's excluded classes marked, for raster passes and for the shared ray scene.
    Array<RenderGraphItem> RasterItems;
    Array<RenderGraphItem> RayItems;
    StaticArray<RenderGraphCoverageRecord, MAX_COVERAGE> Coverage{};
    usize CoverageCount = 0;
    RenderGraphReport Report{};
    /// Cause of the latest Update rejection; separate from Report, which preflight rejection preserves.
    RenderGraphSceneRejection LastRejection = RenderGraphSceneRejection::None;
    /// @brief Scene inputs whose ray scene exceeded a fixed capacity at some extents, and how Update refused them.
    ///
    /// Building the ray scene and BVH of a large World takes seconds on the caller's thread, and the outcome depends
    /// only on these inputs, the ray launch extents and the graph's fixed CPU ceiling. Update refuses the same inputs
    /// at the same extents again at once, so a caller that offers them again (another camera revision, a candidate
    /// waiting for a scene, or a viewport switching between two sizes) does not rebuild what cannot fit. Other
    /// scene inputs replace these.
    struct RefusedScene final
    {
        bool IsSet = false;
        /// A refusal that depends on what else lives (device resources, allocation) and arrived through Poll: the
        /// next Update of the same inputs reports it once instead of preparing the scene again, then forgets it.
        bool IsOnce = false;
        uint64 ContentRevision = 0;
        RenderGraphSceneRevisions Revisions{};
        AtmosphereDescription RayAtmosphere{};
        RenderGraphCoveragePolicy CoveragePolicy = RenderGraphCoveragePolicy::RejectIncomplete;
        StaticArray<RayLaunchSize, format::MAX_PASSES> LaunchSizes{};
        Status Result = Status::CapacityExceeded;
        RenderGraphReport Report{};
        internal::SceneMemberTablePtr Members;
    };
    StaticArray<RefusedScene, REFUSED_SCENE_CAPACITY> RefusedScenes{};
    /// Entry the next refusal overwrites once every entry is in use.
    usize NextRefusedScene = 0;
    /// Caller retention offered to large ray scenes (SetInputRetention); empty callbacks offer none.
    RenderGraphInputRetention InputRetention{};
    /// Remember that scene's ray scene was refused with result and the current Report. Only a fixed ceiling makes
    /// the refusal certain to repeat; any other refusal is remembered once when isOnce is set, else not at all.
    void RememberRefusedScene(const Scene& scene, Status result, bool isOnce) noexcept
    {
        // Device-wide resources and allocation failures depend on what else lives at the time, so those inputs are
        // built again when offered.
        const SceneMemoryBudget budget = Report.SceneDiagnostics.ExceededBudget;
        const bool isFixedCeiling =
            result == Status::CapacityExceeded &&
            (budget == SceneMemoryBudget::None || budget == SceneMemoryBudget::CpuScene ||
             budget == SceneMemoryBudget::CpuScratch || budget == SceneMemoryBudget::DeviceStorageRange);
        if (isFixedCeiling == false && isOnce == false)
        {
            return;
        }
        usize entry = NextRefusedScene;
        for (usize i = 0; i < RefusedScenes.GetSize(); ++i)
        {
            entry = RefusedScenes[i].IsSet == false ? i : entry;
        }
        NextRefusedScene = (entry + 1) % RefusedScenes.GetSize();
        RefusedScenes[entry] =
        {
            .IsSet = true,
            .IsOnce = isFixedCeiling == false,
            .ContentRevision = scene.ContentRevision,
            .Revisions = scene.Revisions,
            .RayAtmosphere = scene.RayAtmosphere,
            .CoveragePolicy = scene.CoveragePolicy,
            .LaunchSizes = scene.LaunchSizes,
            .Result = result,
            .Report = Report,
            .Members = scene.Members,
        };
    }
    /// Step the running Poll or Update has reached; Poll and Update record it when they fail.
    RenderGraphFailureStage Step = RenderGraphFailureStage::None;
    /// Step at which the latest Poll or Update failed (GetLastFailureStage).
    RenderGraphFailureStage LastFailureStage = RenderGraphFailureStage::None;
    bool IsReady = false;
    /// Ownership of the frame that Render opens, including the retry of a close that EndFrame left open.
    rhi::FrameRecording Recording;
    bool HasExternalRecording = false;
    bool HasRecordedShadowAtlas = false;
    bool HasValidOutput = false;
    bool HasAttemptedDraw = false;
    uint64 RecordingRevision = 0;
    uint64 OutputRevision = 0;
    Status RecordingStatus = Status::Ready;
    rhi::SubmissionToken Producer{};
    /// Whether the opaque color context can draw the editor's magenta marker: it reads instance color
    /// and binds no uniforms. Bound or masked-only color techniques never pretend to provide markers.
    [[nodiscard]] bool HasDiagnosticContext() const noexcept
    {
        constexpr usize COLOR = static_cast<usize>(format::Technique::ColorAndDepth);
        return IsUsed[COLOR] == true && IsBound[COLOR] == false;
    }
    /// Pack one item's logical values into the technique's concatenated target blocks.
    usize PackUniforms(format::Technique technique, BorrowedView<const float32> values) noexcept
    {
        usize size = 0;
        for (usize binding = 0; binding < Header.UniformBindingCount; ++binding)
        {
            if (UniformBindings[binding].Program != technique)
            {
                continue;
            }
            for (usize i = 0; i < BindingBytes[binding]; ++i)
            {
                Candidate[size + i] = 0;
            }
            for (usize index = 0; index < Header.UniformFieldCount; ++index)
            {
                const format::UniformField& field = UniformFields[index];
                if (field.Binding != binding || field.Target != Target)
                {
                    continue;
                }
                for (usize component = 0; component < field.Components; ++component)
                {
                    const float32 value = values[UniformBindings[binding].ValueOffset + field.ValueOffset + component];
                    // Native-endian float32, matching the RHI upload and generated packers.
                    const uint8* bytes = reinterpret_cast<const uint8*>(&value);
                    for (usize byte = 0; byte < sizeof(float32); ++byte)
                    {
                        Candidate[size + field.ByteOffset + component * sizeof(float32) + byte] = bytes[byte];
                    }
                }
            }
            size += BindingBytes[binding];
        }
        return size;
    }
    /// Let a replacement of the current scene draw into the same G-buffers, as a camera update does. Frames draw
    /// them in submission order, so a frame in flight keeps its contents.
    void ShareDeferredTargets(Scene& inoutScene) noexcept
    {
        const StaticArray<format::Resource, format::MAX_RESOURCES>& preparingResources =
            Resizing.Get() != nullptr ? Resizing->Resources : Resources;
        const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
            Resizing.Get() != nullptr ? Resizing->Textures : Textures;
        for (usize i = 0; i < Header.PassCount; ++i)
        {
            const SharedPtr<internal::RenderGraphDeferredTargets>& targets = Current->DeferredTargets[i];
            if (targets.Get() == nullptr)
            {
                continue;
            }
            const uint32 backing = preparingResources[Passes[i].Depth].Backing;
            if (targets->CanServe(textures[backing],
                                  preparingResources[backing].Width,
                                  preparingResources[backing].Height) == true)
            {
                inoutScene.DeferredTargets[i] = targets;
                inoutScene.DeferredAttachmentBytes = Current->DeferredAttachmentBytes;
                ++Allocation.ReusedDeferredTargets;
            }
        }
    }
    Status PollScene(Scene& inoutScene) noexcept
    {
        if (Resizing.Get() != nullptr)
        {
            for (usize i = 0; i < Resizing->Count; ++i)
            {
                if (Resizing->Buffers[i] != rhi::BufferHandle{})
                {
                    const Status ready = rhi::GetStatus(Device, Resizing->Buffers[i]);
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                }
                if (Resizing->Resources[i].Backing == i && Resizing->Resources[i].IsSurface == 0 &&
                    Resizing->Resources[i].Kind != format::Aspect::Buffer)
                {
                    const Status ready = rhi::GetStatus(Device, Resizing->Textures[i]);
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                }
            }
        }
        const StaticArray<format::Resource, format::MAX_RESOURCES>& preparingResources =
            Resizing.Get() != nullptr ? Resizing->Resources : Resources;
        if (inoutScene.ForwardGeneration.Get() != nullptr)
        {
            const Status probes = inoutScene.Probes.Poll();
            if (probes != Status::Ready)
            {
                return probes;
            }
            const Status ready = inoutScene.ForwardGeneration->Poll();
            if (ready != Status::Ready)
            {
                return ready;
            }
        }
        for (usize context = 0; context < format::TECHNIQUE_COUNT; ++context)
        {
            if (IsUsed[context] == false || context == static_cast<usize>(format::Technique::RayTracing))
            {
                continue;
            }
            for (usize mesh = 0; mesh < inoutScene.MeshCount; ++mesh)
            {
                if (inoutScene.HasMeshes[mesh] == true)
                {
                    const Status status = Contexts[context].GetStatus(inoutScene.Meshes[context][mesh]);
                    if (status != Status::Ready)
                    {
                        return status;
                    }
                }
            }
            for (usize set = 0; set < inoutScene.UniformSetCounts[context]; ++set)
            {
                const Status status = Contexts[context].GetStatus(inoutScene.UniformSets[context][set]);
                if (status != Status::Ready)
                {
                    return status;
                }
            }
        }
        for (usize i = 0; i < Header.PassCount; ++i)
        {
            if (Passes[i].Program == format::Technique::MetalFxSpatialUpscale ||
                Passes[i].Program == format::Technique::MetalFxSpatialPerceptualUpscale)
            {
                core::UniquePtr<internal::RenderGraphMetalFxResources>& effects =
                    Resizing.Get() != nullptr ? Resizing->MetalFxResources : MetalFxResources;
                if (effects.Get() == nullptr)
                {
                    effects.Reset(new (std::nothrow) internal::RenderGraphMetalFxResources);
                    if (effects.Get() == nullptr)
                    {
                        return Status::OutOfMemory;
                    }
                }
                if (effects->IsPrepared[i] == false)
                {
                    const bool isSurface = preparingResources[Passes[i].Color].IsSurface == 1;
                    if (isSurface == true)
                    {
                        internal::RenderGraphUpscaleProgram& program = UpscalePrograms[0];
                        if (HasUpscalePrograms[0] == false)
                        {
                            const Status created = program.Initialize(*ProgramCacheOrNull,
                                                                      Programs.CompositeVertex,
                                                                      Programs.CompositeFragment,
                                                                      true);
                            if (IsAccepted(created) == false)
                            {
                                return created;
                            }
                            HasUpscalePrograms[0] = true;
                        }
                        const Status ready = program.Poll();
                        if (ready != Status::Ready)
                        {
                            return ready;
                        }
                    }
                    const format::Resource& source = preparingResources[Passes[i].SourceColor];
                    const format::Resource& destination = preparingResources[Passes[i].Color];
                    rhi::SpatialUpscalerDescription description;
                    description.InputWidth = source.Width;
                    description.InputHeight = source.Height;
                    description.OutputWidth = destination.Width;
                    description.OutputHeight = destination.Height;
                    description.ColorProcessing = Passes[i].Program == format::Technique::MetalFxSpatialUpscale
                                                      ? rhi::SpatialUpscaleColorProcessing::Linear
                                                      : rhi::SpatialUpscaleColorProcessing::Perceptual;
                    const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
                        Resizing.Get() != nullptr ? Resizing->Textures : Textures;
                    const Status created =
                        effects->Passes[i].Initialize(Device,
                                                      description,
                                                      textures[Passes[i].SourceColor],
                                                      textures[Passes[i].Color],
                                                      isSurface == true ? &UpscalePrograms[0] : nullptr);
                    if (IsAccepted(created) == false)
                    {
                        return created;
                    }
                    effects->IsPrepared[i] = true;
                }
                const Status ready = effects->Passes[i].Poll();
                if (ready != Status::Ready)
                {
                    return ready;
                }
                continue;
            }
            if (format::IsImageTechnique(Passes[i].Program) == true)
            {
                const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
                    Resizing.Get() != nullptr ? Resizing->Textures : Textures;
                if (inoutScene.HasViews[i] == false)
                {
                    const usize programIndex = preparingResources[Passes[i].Color].IsSurface == 1 ? 0 : 1;
                    internal::RenderGraphUpscaleProgram& program = UpscalePrograms[programIndex];
                    if (HasUpscalePrograms[programIndex] == false)
                    {
                        const Status created = program.Initialize(*ProgramCacheOrNull,
                                                                  Programs.CompositeVertex,
                                                                  Programs.CompositeFragment,
                                                                  programIndex == 0);
                        if (IsAccepted(created) == false)
                        {
                            return created;
                        }
                        HasUpscalePrograms[programIndex] = true;
                    }
                    const Status ready = program.Poll();
                    if (ready != Status::Ready)
                    {
                        return ready;
                    }
                    const Status created =
                        inoutScene.UpscalePasses[i].Initialize(program, textures[Passes[i].SourceColor]);
                    if (IsAccepted(created) == false)
                    {
                        return created;
                    }
                    inoutScene.HasViews[i] = true;
                }
                const Status ready = inoutScene.UpscalePasses[i].Poll();
                if (ready != Status::Ready)
                {
                    return ready;
                }
                continue;
            }
            Renderer& context = GetContext(Passes[i].Program);
            if (Passes[i].Program == format::Technique::RayTracing && inoutScene.HasViews[i] == true)
            {
                const Status ready = inoutScene.RayPasses[i].Poll();
                if (ready != Status::Ready)
                {
                    // A large ray scene finishes its CPU preparation and admission after Update returned.
                    Step = IsAccepted(ready) == true ? Step : RenderGraphFailureStage::RayScene;
                    return ready;
                }
                continue;
            }
            if (inoutScene.HasSnapshots[i] == false)
            {
                const BorrowedView<const SceneItem> items = inoutScene.ForwardGeneration.Get() != nullptr
                                                                ? inoutScene.ForwardGeneration->GetItems()
                                                                : inoutScene.Items[i].AsView();
                const bool shouldMeasure = Passes[i].Program != format::Technique::RayTracing &&
                                           inoutScene.Cameras[Passes[i].Camera].ShouldMeasurePreparation == true;
                const uint64 start = shouldMeasure == true ? time::NowTicks() : 0;
                const Status created =
                    context.CreateSnapshot(items.GetDataOrNull(), items.GetSize(), inoutScene.Snapshots[i]);
                if (shouldMeasure == true)
                {
                    inoutScene.Preparations[i].SnapshotNanoseconds = time::NowTicks() - start;
                }
                if (IsAccepted(created) == false)
                {
                    return created;
                }
                inoutScene.HasSnapshots[i] = true;
            }
            if (Passes[i].Program == format::Technique::RayTracing)
            {
                if (inoutScene.HasViews[i] == false)
                {
                    const format::Pass pass = ResolvePass(i, inoutScene.Inputs);
                    const bool isBufferDispatch = pass.WorkItemCount != 0;
                    GpuPreviewGraphInvocation invocation{0,
                                                         {},
                                                         pass.AccumulationSamples,
                                                         pass.ToneMappingExposure,
                                                         Passes[i].DenoisingQuality,
                                                         {},
                                                         Passes[i].Traversal == format::RayTraversal::HardwarePipeline};
                    invocation.ToneMappingCurve = GetToneCurve(pass);
                    invocation.WorkItemCount = pass.WorkItemCount;
                    invocation.ExternalInputs = GetExternalInputStorage(pass, inoutScene.ExternalInputs);
                    const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
                        Resizing.Get() != nullptr ? Resizing->Textures : Textures;
                    if (format::UsesStorageTexture(pass) == true)
                    {
                        invocation.StorageTexture = textures[pass.Color];
                    }
                    BindRayShaderTextures(pass, textures, invocation);
                    invocation.HasExplicitImageLaunch = pass.Color != format::ABSENT && pass.ImageLaunchWidth != 0 &&
                                                        format::UsesStorageTexture(pass) == false;
                    const RayLaunchSize launch = GetRayLaunchSize(pass, preparingResources);
                    const Status created = inoutScene.RayPasses[i].Initialize(
                        context,
                        inoutScene.Snapshots[i],
                        isBufferDispatch == true ? ViewDescription{} : inoutScene.Cameras[pass.Camera],
                        launch.Width,
                        launch.Height,
                        nullptr,
                        &invocation);
                    if (IsAccepted(created) == false)
                    {
                        return created;
                    }
                    inoutScene.HasViews[i] = true;
                }
                const Status ready = inoutScene.RayPasses[i].Poll();
                if (ready != Status::Ready)
                {
                    return ready;
                }
                continue;
            }
            if (inoutScene.HasViews[i] == false)
            {
                ViewReport report;
                const ViewDescription view =
                    MakeRasterPassView(inoutScene.Cameras[Passes[i].Camera], Programs, Passes[i]);
                const Status prepared = context.PrepareView(inoutScene.Snapshots[i], view, inoutScene.Views[i], report);
                report.Preparation.SnapshotNanoseconds = inoutScene.Preparations[i].SnapshotNanoseconds;
                inoutScene.Preparations[i] = report.Preparation;
                if (IsAccepted(prepared) == false)
                {
                    return prepared;
                }
                inoutScene.HasViews[i] = true;
            }
            const Status ready = context.GetStatus(inoutScene.Views[i]);
            if (ready != Status::Ready)
            {
                return ready;
            }
            if (Programs.HasClusteredDeferred == true && Passes[i].Program == format::Technique::ColorAndDepth)
            {
                // Shadow packets are built and uploaded between frames, before publication.
                internal::DeferredShadowAtlas* shadowsOrNull =
                    inoutScene.ForwardGeneration.Get() != nullptr ? inoutScene.ForwardGeneration->GetShadowAtlasOrNull()
                                                                  : nullptr;
                if (shadowsOrNull != nullptr)
                {
                    const Status shadows =
                        context.prepareDeferredShadows(inoutScene.Snapshots[i],
                                                       inoutScene.ForwardGeneration->GetMeshLightShadowCasters(),
                                                       *shadowsOrNull);
                    if (shadows != Status::Ready)
                    {
                        return shadows;
                    }
                }
                if (inoutScene.DeferredTargets[i].Get() == nullptr)
                {
                    if (TryMakeShared(GetSystemAllocationDomain(), inoutScene.DeferredTargets[i]) !=
                        OwnershipStatus::Ok)
                    {
                        return Status::OutOfMemory;
                    }
                    const uint32 backing = preparingResources[Passes[i].Depth].Backing;
                    const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
                        Resizing.Get() != nullptr ? Resizing->Textures : Textures;
                    const Status initialized =
                        inoutScene.DeferredTargets[i]->Initialize(DeferredProgram,
                                                                  textures[backing],
                                                                  preparingResources[backing].Width,
                                                                  preparingResources[backing].Height);
                    if (IsAccepted(initialized) == false)
                    {
                        return initialized;
                    }
                    constexpr usize COLOR_CHANNEL_COUNT = 4;
                    constexpr usize ATTACHMENT_BYTES_PER_PIXEL = COLOR_CHANNEL_COUNT * sizeof(uint16) + sizeof(float32);
                    inoutScene.DeferredAttachmentBytes = uint64{preparingResources[backing].Width} *
                                                         preparingResources[backing].Height * DEFERRED_TARGET_COUNT *
                                                         ATTACHMENT_BYTES_PER_PIXEL;
                }
                const Status targets = inoutScene.DeferredTargets[i]->Poll();
                if (targets != Status::Ready)
                {
                    return targets;
                }
                const Status deferred =
                    PrepareDeferredView(inoutScene.DeferredPasses[i],
                                        *inoutScene.DeferredTargets[i],
                                        inoutScene.Views[i],
                                        MakeExposureView(inoutScene.Cameras[Passes[i].Camera], inoutScene.Inputs[i]),
                                        *inoutScene.ForwardGeneration,
                                        inoutScene.Probes,
                                        ResolvePass(i, inoutScene.Inputs));
                if (deferred != Status::Ready)
                {
                    return deferred;
                }
            }
        }
        return Status::Ready;
    }
    Status EncodePasses(rhi::SurfaceHandle surface) noexcept
    {
        RecordingRevision = Current->Revision;
        RecordingStatus = Status::Ready;
        HasAttemptedDraw = false;
        HasRecordedShadowAtlas = false;
        rhi::FrameInfo information;
        const rhi::DeviceStatus acquired = rhi::GetFrameInfo(Device, surface, information);
        if (acquired != rhi::DeviceStatus::Ready)
        {
            RecordingStatus = rhi::ToRasterStatus(acquired);
            return RecordingStatus;
        }
        for (usize resource = 0; resource < Header.ResourceCount; ++resource)
        {
            const format::Resource& description = Resources[resource];
            if (description.IsSurface == 1 &&
                (description.Width != information.Width || description.Height != information.Height))
            {
                RecordingStatus = Status::NotReady;
                return RecordingStatus;
            }
        }
        RecordingStatus = Current->Probes.Encode(surface);
        for (usize pass = 0; pass < Header.PassCount && RecordingStatus == Status::Ready; ++pass)
        {
            const format::Pass& operation = Passes[pass];
            Current->RecordedDecisions[pass] =
                ShouldPruneEmptyPasses == true ? Current->Decisions[pass] : ScenePassDecision::Disabled;
            if (CanSkipEmptyPass(pass) == true)
            {
                // An unchanged image is this pass's complete output, so the frame still counts as drawn.
                HasAttemptedDraw = true;
                Current->Activities[pass] = ScenePassActivity::SkippedEmpty;
                continue;
            }
            Current->Activities[pass] = ScenePassActivity::Encoded;
            const rhi::GpuScope scope(Device, PassScopes[pass]);
            if (Execution != RenderGraphExecution::Direct)
            {
                // PrepareEncoding lowered the whole admitted plan between frames; the RHI opens one nested scope
                // per physical raster pass, named after its first member, inside this first pass's scope.
                if (pass != 0)
                {
                    continue;
                }
                if (Current->IsRasterGraphPrepared == false)
                {
                    return RecordingStatus = Status::NotReady;
                }
                HasAttemptedDraw = true;
                RecordingStatus = rhi::EncodeOrderedGraph(Device, surface, Current->RasterGraph);
                Current->IsRasterGraphPrepared = false;
                continue;
            }
            if (format::IsImageTechnique(operation.Program) == true)
            {
                HasAttemptedDraw = true;
                RecordingStatus = operation.Program == format::Technique::BilinearUpscale
                                      ? Current->UpscalePasses[pass].Draw(Textures[operation.Color])
                                      : MetalFxResources->Passes[pass].Draw();
                continue;
            }
            if (operation.Program == format::Technique::RayTracing)
            {
                if (pass > 0 && Passes[pass - 1].Program == format::Technique::RayTracing)
                {
                    continue;
                }
                if (Current->IsRayGraphPrepared == false)
                {
                    return RecordingStatus = Status::NotReady;
                }
                HasAttemptedDraw = true;
                RecordingStatus = rhi::EncodeOrderedGraph(Device, surface, Current->RayGraph);
                Current->IsRayGraphPrepared = false;
                continue;
            }
            if (IsVisibilityProducer(pass) == true)
            {
                // The ray sequence's ordered graph records its producers before the first ray pass.
                continue;
            }
            const uint32 backing = Resources[operation.Depth].Backing;
            rhi::RasterPassDescription description;
            description.Color = Textures[backing];
            description.ColorLoad = static_cast<rhi::RasterLoad>(operation.ColorLoad);
            description.ColorStore = static_cast<rhi::RasterStore>(operation.ColorStore);
            description.DepthLoad = static_cast<rhi::RasterLoad>(operation.DepthLoad);
            description.DepthStore = static_cast<rhi::RasterStore>(operation.DepthStore);
            if (GetStage(Programs, operation.Program, rhi::ShaderStage::Vertex).Inputs.GetSize() ==
                format::VISIBILITY_INPUT_COUNT)
            {
                // Raster-only visibility exports share the codec's zero-background contract.
                constexpr usize ALPHA_CHANNEL = 3;
                description.Clear[ALPHA_CHANNEL] = 0;
            }
            HasAttemptedDraw = true;
            // Draw the directional map first, then budgeted mesh-light faces, before the lighting resolve.
            internal::DeferredShadowAtlas* shadowsOrNull =
                Programs.HasClusteredDeferred == true && operation.Program == format::Technique::ColorAndDepth &&
                        HasRecordedShadowAtlas == false
                    ? Current->ForwardGeneration->GetShadowAtlasOrNull()
                    : nullptr;
            if (shadowsOrNull != nullptr)
            {
                HasRecordedShadowAtlas = true;
                RecordingStatus =
                    GetContext(operation.Program).drawDeferredShadows(Current->Views[pass], *shadowsOrNull);
                if (RecordingStatus != Status::Ready)
                {
                    continue;
                }
            }
            RecordingStatus =
                Programs.HasClusteredDeferred == true && operation.Program == format::Technique::ColorAndDepth
                    ? Current->DeferredPasses[pass]->Draw(GetContext(operation.Program),
                                                          Current->Views[pass],
                                                          description)
                : Programs.HasClusteredForward == true && operation.Program == format::Technique::DepthOnly
                    ? GetContext(operation.Program).DrawDepthView(Current->Views[pass], description)
                    : GetContext(operation.Program).DrawView(Current->Views[pass], description);
        }
        return RecordingStatus;
    }
    /// Members of one extraction with the cameras and revision it was last given.
    struct SceneMembersView final
    {
        const internal::SceneMemberTable* TableOrNull = nullptr;
        BorrowedView<const ViewDescription> Cameras;
        uint64 Revision = 0;
    };
    [[nodiscard]] SceneMembersView GetMembers(SceneExtraction extraction) const noexcept
    {
        if (extraction == SceneExtraction::Drawing)
        {
            return Current.Get() == nullptr ? SceneMembersView{}
                                            : SceneMembersView{Current->Members.Get(),
                                                               {Current->Cameras.GetData(), Header.CameraCount},
                                                               Current->Revision};
        }
        return {LatestMembers.Get(), {AdmittedCameras.GetData(), Header.CameraCount}, LatestRevision};
    }
    /// Decide once for a complete extraction. Camera changes never alter a role's membership.
    void ClassifyPasses(Scene& inoutScene) const noexcept
    {
        for (usize pass = 0; pass < Header.PassCount; ++pass)
        {
            ScenePassDecision& decision = inoutScene.Decisions[pass];
            const format::Pass& operation = Passes[pass];
            if (HasForwardProfile() == true || Programs.HasClusteredDeferred == true ||
                Programs.HasClusteredForward == true || Model.Get() != nullptr ||
                format::IsImageTechnique(operation.Program) == true ||
                operation.Program == format::Technique::RayTracing || IsVisibilityProducer(pass) == true)
            {
                decision = ScenePassDecision::ObservableEffect;
            }
            else if (inoutScene.Items[pass].IsEmpty() == false)
            {
                decision = ScenePassDecision::Participating;
            }
            else
            {
                decision = inoutScene.Members.Get() == nullptr
                               ? ScenePassDecision::Unproved
                               : internal::ClassifyEmptyPass(RoleRules, *inoutScene.Members, pass, operation);
            }
        }
    }
    [[nodiscard]] bool CanSkipEmptyPass(usize pass) const noexcept
    {
        const ScenePassDecision decision = Current->Decisions[pass];
        return ShouldPruneEmptyPasses == true &&
               (decision == ScenePassDecision::Empty || decision == ScenePassDecision::Excluded);
    }
    /// Whether a raster pass produces the visibility pair of the ray pass after it or after the next producer.
    [[nodiscard]] bool IsVisibilityProducer(usize pass) const noexcept
    {
        const BorrowedView<const format::Pass> passes{Passes.GetData(), Header.PassCount};
        for (usize consumer = pass + 1; consumer < Header.PassCount && consumer <= pass + MAX_VISIBILITY_PRODUCERS;
             ++consumer)
        {
            if (Passes[consumer].Program == format::Technique::RayTracing &&
                Passes[consumer].Visibility != format::ABSENT &&
                consumer - CountVisibilityProducers(passes, consumer) <= pass)
            {
                return true;
            }
        }
        return false;
    }
    /// Whether the cooked plan fits RenderGraphExecution::OrderedGraph, outside the forward, deferred, visibility and
    /// light-transformer profiles: flat ColorAndDepth-family raster passes whose color and depth share one offscreen
    /// allocation and which clear or load both, and bilinear upscales of an earlier pass's offscreen allocation.
    [[nodiscard]] bool IsOrderedProfile() const noexcept
    {
        if (Header.PassCount == 0 || HasForwardProfile() == true || Programs.HasClusteredDeferred == true ||
            Programs.HasClusteredForward == true || Model.Get() != nullptr)
        {
            return false;
        }
        StaticArray<bool, format::MAX_RESOURCES> isWritten{};
        for (usize pass = 0; pass < Header.PassCount; ++pass)
        {
            const format::Pass& operation = Passes[pass];
            if (operation.Color == format::ABSENT || Resources[operation.Color].IsSurface == 1 ||
                Resources[Resources[operation.Color].Backing].IsSurface == 1 ||
                format::GetShaderTextureCount(operation) != 0 || format::GetSampledTextureCount(operation) != 0 ||
                operation.WorkItemCount != 0 || format::UsesStorageTexture(operation) == true)
            {
                return false;
            }
            const uint32 backing = Resources[operation.Color].Backing;
            if (operation.Program == format::Technique::BilinearUpscale)
            {
                if (operation.SourceColor == format::ABSENT ||
                    isWritten[Resources[operation.SourceColor].Backing] == false ||
                    Resources[operation.SourceColor].Backing == backing)
                {
                    return false;
                }
                isWritten[backing] = true;
                continue;
            }
            if (format::IsImageTechnique(operation.Program) == true ||
                operation.Program == format::Technique::RayTracing ||
                format::GetTechniqueFamily(operation.Program) != format::Technique::ColorAndDepth ||
                operation.Depth == format::ABSENT || Resources[operation.Depth].Backing != backing ||
                GetStage(Programs, operation.Program, rhi::ShaderStage::Vertex).Inputs.GetSize() ==
                    format::VISIBILITY_INPUT_COUNT)
            {
                return false;
            }
            const rhi::RasterLoad color = static_cast<rhi::RasterLoad>(operation.ColorLoad);
            const rhi::RasterLoad depth = static_cast<rhi::RasterLoad>(operation.DepthLoad);
            const bool isCleared = color == rhi::RasterLoad::Clear && depth == rhi::RasterLoad::Clear;
            const bool isLoaded =
                color == rhi::RasterLoad::Load && depth == rhi::RasterLoad::Load && isWritten[backing] == true;
            if (isCleared == false && isLoaded == false)
            {
                return false;
            }
            isWritten[backing] = true;
        }
        return true;
    }
    /// Drop the drawable scene's prepared, unencoded ordered graph, releasing its leases without GPU work.
    void DiscardRasterGraph() noexcept
    {
        if (Current.Get() != nullptr)
        {
            static_cast<void>(rhi::DiscardOrderedGraph(Device, Current->RasterGraph));
            Current->IsRasterGraphPrepared = false;
        }
    }
    /// Lower the drawable scene to Current->RasterGraph between frames, after its producer completed, and copy
    /// the outcome into ExecutionReport. Packet admission and the device's draw/resource limits are checked
    /// before the graph is created, so a rejection records no command and leaves the output untouched.
    Status PrepareRasterGraph() noexcept
    {
        RenderGraphExecutionReport report = MakeExecutionReport(Execution);
        report.Result = LowerRasterGraph(report);
        ExecutionReport = report;
        return report.Result;
    }
    Status LowerRasterGraph(RenderGraphExecutionReport& inoutReport) noexcept
    {
        rhi::DeviceInfo information;
        const rhi::DeviceStatus queried = rhi::GetDeviceInfo(Device, information);
        if (queried != rhi::DeviceStatus::Ready)
        {
            return rhi::ToRasterStatus(queried);
        }
        inoutReport.DrawLimit = information.Profile.Storage.DrawsPerPlan;
        inoutReport.ResourceLimit = information.Profile.Storage.ResourcesPerGraph;
        for (usize pass = 0; pass < Header.PassCount; ++pass)
        {
            CopyPassName(PassScopes[pass], inoutReport.PassNames[pass]);
        }
        StaticArray<internal::OrderedViewDraws, format::MAX_PASSES> views{};
        StaticArray<internal::OrderedPass, format::MAX_PASSES> passes{};
        usize retainedCount = 0;
        for (usize pass = 0; pass < Header.PassCount; ++pass)
        {
            const format::Pass& operation = Passes[pass];
            // Filter before measuring reads, lifetimes, resources and merge boundaries. Keep original cooked
            // ordinals for diagnostics. The first writer of each backing clears or upscales, so it always survives.
            if (CanSkipEmptyPass(pass) == true)
            {
                continue;
            }
            internal::OrderedPass& lowered = passes[retainedCount++];
            lowered.Cooked = static_cast<uint32>(pass);
            lowered.Name = PassScopes[pass].Name.GetData();
            lowered.Backing = Resources[operation.Color].Backing;
            lowered.Texture = Textures[lowered.Backing];
            Status status = Status::Ready;
            if (operation.Program == format::Technique::BilinearUpscale)
            {
                lowered.IsUpscale = true;
                lowered.SourceBacking = Resources[operation.SourceColor].Backing;
                lowered.Attachment.DepthLoad = rhi::RasterLoad::Discard;
                lowered.Attachment.DepthStore = rhi::RasterStore::Discard;
                status = Current->UpscalePasses[pass].Describe(lowered.Upscale);
            }
            else
            {
                lowered.Attachment.ColorLoad = static_cast<rhi::RasterLoad>(operation.ColorLoad);
                lowered.Attachment.ColorStore = static_cast<rhi::RasterStore>(operation.ColorStore);
                lowered.Attachment.DepthLoad = static_cast<rhi::RasterLoad>(operation.DepthLoad);
                lowered.Attachment.DepthStore = static_cast<rhi::RasterStore>(operation.DepthStore);
                status = GetContext(operation.Program).describeOpaqueView(Current->Views[pass], views[pass]);
                lowered.ViewOrNull = &views[pass];
            }
            if (status != Status::Ready)
            {
                inoutReport.FailedPass = static_cast<uint32>(pass);
                return status;
            }
        }
        internal::OrderedLoweringInputs inputs;
        inputs.Device = Device;
        inputs.Passes = {passes.GetData(), retainedCount};
        inputs.Resources = {Resources.GetData(), Header.ResourceCount};
        inputs.Plan = {Passes.GetData(), Header.PassCount};
        inputs.Textures = {Textures.GetData(), Header.ResourceCount};
        inputs.ShouldMerge = Execution == RenderGraphExecution::MergedOrderedGraph;
        uint32 useCount = 0;
        Status status = internal::MeasureOrderedGraph(inputs, inoutReport, useCount);
        if (status != Status::Ready)
        {
            return status;
        }
        // Each pass's declared uses are bounded by the graph's resource limit too.
        if (inoutReport.DrawCount > inoutReport.DrawLimit || inoutReport.ResourceCount > inoutReport.ResourceLimit ||
            useCount > inoutReport.ResourceLimit)
        {
            inoutReport.FailedPass = 0;
            return Status::CapacityExceeded;
        }
        rhi::OrderedGraph graph;
        status = internal::LowerOrderedGraph(inputs, inoutReport, graph);
        if (status != Status::Ready)
        {
            return status;
        }
        Current->RasterGraph = graph;
        Current->IsRasterGraphPrepared = true;
        return Status::Ready;
    }
    void CommitShadowRecording() noexcept
    {
        internal::DeferredShadowAtlas* atlasOrNull =
            Current->ForwardGeneration.Get() != nullptr ? Current->ForwardGeneration->GetShadowAtlasOrNull() : nullptr;
        LUDUS_ASSERT(HasRecordedShadowAtlas == false || atlasOrNull != nullptr);
        if (atlasOrNull != nullptr)
        {
            internal::CommitShadowAtlasFrame(*atlasOrNull, HasRecordedShadowAtlas);
        }
    }
    Status FinishFrame(rhi::SubmissionToken& outCompletion) noexcept
    {
        const Status ended = Recording.End(outCompletion);
        if (Recording.HasAcceptedSubmission() == true)
        {
            Producer = outCompletion;
        }
        if (Recording.IsOpen() == true)
        {
            return ended;
        }
        if (HasAttemptedDraw == true)
        {
            // End reports Ready only when every recorded pass succeeded and the frame was submitted.
            HasValidOutput = ended == Status::Ready;
            OutputRevision = HasValidOutput == true ? RecordingRevision : 0;
            if (HasValidOutput == true)
            {
                CommitShadowRecording();
                CountRayFrame();
            }
        }
        return ended;
    }
    ~State() noexcept
    {
        ReleaseFailureReadback();
        MetalFxResources.Reset();
        PendingCamera.Reset();
        Pending.Reset();
        Resizing.Reset();
        Current.Reset();
        // Every pass borrowing an upscale program is gone; return requests and leases before the cache.
        for (internal::RenderGraphUpscaleProgram& program : UpscalePrograms)
        {
            program.Reset();
        }
        ForwardResources.Reset();
        static_cast<void>(
            Contexts[static_cast<usize>(format::Technique::ColorAndDepth)].Release(ForwardSurfaceChartProgram));
        static_cast<void>(Contexts[static_cast<usize>(format::Technique::ColorAndDepth)].Release(ForwardProbeProgram));
        static_cast<void>(Contexts[static_cast<usize>(format::Technique::ColorAndDepth)].Release(ForwardProgram));
        for (usize i = 0; i < Header.ResourceCount; ++i)
        {
            static_cast<void>(rhi::Destroy(Device, Buffers[i]));
            // A pool reset early (a broken precondition, asserted there) no longer takes leases back.
            if (IsPooled[i] == true && internal::RenderGraphPoolAccess::IsBound(*PoolOrNull) == true)
            {
                internal::RenderGraphPoolAccess::Release(*PoolOrNull,
                                                         MakeAttachmentDescription(Resources[i]),
                                                         Textures[i]);
            }
            else
            {
                static_cast<void>(rhi::Destroy(Device, Textures[i]));
            }
        }
    }
};
RenderGraph::RenderGraph() noexcept = default;
RenderGraph::~RenderGraph() noexcept = default;
void RenderGraph::Reset() noexcept
{
    mState.Reset();
}
Status RenderGraph::SetAccumulationLimitOverride(uint32 samples) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (samples == 0 || samples > MAX_RENDER_GRAPH_CAPTURE_SAMPLES)
    {
        return Status::InvalidDescription;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true ||
        state.Current.Get() != nullptr || state.Pending.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    state.AccumulationLimitOverride = samples;
    return Status::Ready;
}
Status RenderGraph::SetPassInputs(uint32 pass, const RenderGraphPassInputs& inputs) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    const bool isExposureInRange =
        inputs.ToneMappingExposure == 0 || (inputs.ToneMappingExposure >= format::MIN_TONE_MAPPING_EXPOSURE &&
                                            inputs.ToneMappingExposure <= format::MAX_TONE_MAPPING_EXPOSURE);
    if (pass >= state.Header.PassCount || isExposureInRange == false ||
        inputs.AccumulationSamples > format::MAX_ACCUMULATION_SAMPLES)
    {
        return Status::InvalidDescription;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    const format::Pass& operation = state.Passes[pass];
    if ((inputs.ToneMappingExposure != 0 && (operation.ToneMappingExposure == 0 || operation.DenoisingQuality != 0)) ||
        (inputs.AccumulationSamples != 0 &&
         (operation.AccumulationSamples == 0 || state.AccumulationLimitOverride != 0)))
    {
        return Status::Unsupported;
    }
    state.RequestedInputs[pass] = inputs;
    return Status::Ready;
}
Status RenderGraph::SetExternalInput(uint32 input,
                                     const RenderGraphExternalInput& publication,
                                     uint64 expectedRevision) noexcept
{
    if (mState.Get() == nullptr || mState->IsReady == false || mState->Recording.IsOpen() == true ||
        mState->HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    using Error = RenderGraphExternalInputError;
    if (input >= state.ExternalInputCount)
    {
        return state.RejectExternalInput(Error::UnknownInput, format::ABSENT, Status::InvalidDescription);
    }
    const internal::ExternalInputPublication* recordsOrNull = publication.mPublication.Get();
    if (recordsOrNull == nullptr)
    {
        return state.RejectExternalInput(Error::Uninitialized, input, Status::InvalidDescription);
    }
    if (recordsOrNull->Device != state.Device)
    {
        return state.RejectExternalInput(Error::DeviceMismatch, input, Status::InvalidHandle);
    }
    const Status ready = rhi::GetStatus(state.Device, recordsOrNull->Buffer);
    if (ready == Status::Pending || ready == Status::NotReady)
    {
        return state.RejectExternalInput(Error::NotReady, input, Status::NotReady);
    }
    if (ready != Status::Ready)
    {
        return state.RejectExternalInput(Error::DeviceMismatch, input, ready);
    }
    const format::ExternalInput& declared = state.ExternalInputs[input];
    if (recordsOrNull->Target != state.Target)
    {
        return state.RejectExternalInput(Error::TargetMismatch, input, Status::Unsupported);
    }
    if (recordsOrNull->Stride != declared.Stride ||
        std::memcmp(recordsOrNull->LayoutDigest.GetData(),
                    declared.LayoutDigests[static_cast<usize>(state.Target)],
                    format::IDENTITY_BYTES) != 0)
    {
        return state.RejectExternalInput(Error::LayoutMismatch, input, Status::InvalidDescription);
    }
    if (recordsOrNull->Capacity != declared.Count)
    {
        return state.RejectExternalInput(Error::CapacityMismatch, input, Status::InvalidDescription);
    }
    if (expectedRevision == 0 || recordsOrNull->Revision != expectedRevision)
    {
        return state.RejectExternalInput(Error::StaleRevision, input, Status::InvalidDescription);
    }
    state.RequestedExternalInputs[input] = publication.mPublication;
    state.ExternalInputRejection = {};
    return Status::Ready;
}
Status RenderGraph::BindEmptyExternalInputs() noexcept
{
    if (mState.Get() == nullptr || mState->IsReady == false || mState->Recording.IsOpen() == true ||
        mState->HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    Status result = Status::Ready;
    for (uint32 input = 0; input < state.ExternalInputCount; ++input)
    {
        SharedPtr<internal::ExternalInputPublication>& requested = state.RequestedExternalInputs[input];
        if (requested.Get() == nullptr)
        {
            const format::ExternalInput& declared = state.ExternalInputs[input];
            RenderGraphExternalInput empty;
            const Status published = empty.create(
                state.Device,
                {
                    .Target = state.Target,
                    .LayoutDigest = {declared.LayoutDigests[static_cast<usize>(state.Target)], format::IDENTITY_BYTES},
                    .Stride = declared.Stride,
                    .Capacity = declared.Count,
                    .Revision = internal::EMPTY_EXTERNAL_INPUT_REVISION,
                    .Records = {},
                },
                RenderGraphExternalInput::DataSource::Placeholder);
            if (IsAccepted(published) == false)
            {
                return published;
            }
            requested = empty.mPublication;
        }
        const Status ready = rhi::GetStatus(state.Device, requested->Buffer);
        if (ready != Status::Ready)
        {
            result = ready == Status::Pending ? Status::NotReady : ready;
        }
    }
    return result;
}
void RenderGraph::ClearExternalInputs() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->RequestedExternalInputs = {};
        mState->ExternalInputRejection = {};
    }
}
uint32 RenderGraph::GetExternalInputCount() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->ExternalInputCount;
}
bool RenderGraph::FindExternalInput(BorrowedView<const char> name, uint32& outInput) const noexcept
{
    if (mState.Get() == nullptr || name.IsValid() == false)
    {
        return false;
    }
    const BorrowedView<const char> trimmed = internal::TrimTerminator(name);
    for (uint32 input = 0; input < mState->ExternalInputCount; ++input)
    {
        if (AreNamesEqual(internal::GetTextView(mState->ExternalInputNames[input]), trimmed) == true)
        {
            outInput = input;
            return true;
        }
    }
    return false;
}
bool RenderGraph::GetExternalInputState(uint32 input, RenderGraphExternalInputState& outState) const noexcept
{
    if (mState.Get() == nullptr || input >= mState->ExternalInputCount)
    {
        return false;
    }
    const State& state = *mState;
    RenderGraphExternalInputState result;
    result.Name = internal::GetTextView(state.ExternalInputNames[input]);
    result.Stride = state.ExternalInputs[input].Stride;
    result.Capacity = state.ExternalInputs[input].Count;
    const internal::ExternalInputPublication* boundOrNull = state.RequestedExternalInputs[input].Get();
    if (boundOrNull != nullptr)
    {
        result.IsBound = true;
        result.IsPlaceholder = boundOrNull->IsPlaceholder;
        result.ActiveCount = boundOrNull->ActiveCount;
        result.Activation = boundOrNull->Activation;
        result.Revision = boundOrNull->IsPlaceholder == true ? 0 : boundOrNull->Revision;
    }
    outState = result;
    return true;
}
RenderGraphExternalInputRejection RenderGraph::GetLastExternalInputRejection() const noexcept
{
    return mState.Get() == nullptr ? RenderGraphExternalInputRejection{} : mState->ExternalInputRejection;
}
Status RenderGraph::SetRayTileCount(uint32 tileCount) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    if (tileCount == 0 || tileCount > MAX_RENDER_GRAPH_RAY_TILES)
    {
        return Status::InvalidDescription;
    }
    return SetRayTileGrid({ .Columns = 1, .Rows = tileCount });
}
Status RenderGraph::SetRayTileGrid(const RenderGraphRayTileGrid& grid) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (grid.Columns == 0 || grid.Rows == 0 || grid.Columns > MAX_RENDER_GRAPH_RAY_TILE_GRID_EXTENT ||
        grid.Rows > MAX_RENDER_GRAPH_RAY_TILE_GRID_EXTENT)
    {
        return Status::InvalidDescription;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true ||
        (state.Current.Get() != nullptr && state.Current->NextRayTileCell != 0))
    {
        return Status::InvalidState;
    }
    if (grid.Columns * grid.Rows > 1)
    {
        if (state.Programs.HasRayTiles == false)
        {
            return Status::Unsupported;
        }
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            const format::Pass& operation = state.Passes[pass];
            if (operation.WorkItemCount != 0 || format::UsesStorageTexture(operation) == true ||
                format::GetShaderTextureCount(operation) != 0 || format::GetSampledTextureCount(operation) != 0)
            {
                return Status::Unsupported;
            }
        }
    }
    state.RayTileGrid = grid;
    state.RayTileCells = 1;
    if (state.Current.Get() != nullptr)
    {
        // The prepared sequence dispatches the previous band layout.
        state.Current->IsRayGraphPrepared = false;
    }
    return Status::Ready;
}
Status RenderGraph::SetRayTileCells(uint32 cells) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (cells == 0)
    {
        return Status::InvalidDescription;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    if (cells != state.RayTileCells && state.Current.Get() != nullptr)
    {
        // The prepared sequence dispatches the previous band.
        state.Current->IsRayGraphPrepared = false;
    }
    state.RayTileCells = cells;
    return Status::Ready;
}
uint32 RenderGraph::GetNextRayTileCell() const noexcept
{
    return mState.Get() == nullptr || mState->Current.Get() == nullptr ? 0 : mState->Current->NextRayTileCell;
}
Status RenderGraph::SetExecution(RenderGraphExecution execution) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    if (execution != RenderGraphExecution::Direct && execution != RenderGraphExecution::OrderedGraph &&
        execution != RenderGraphExecution::MergedOrderedGraph)
    {
        return Status::InvalidDescription;
    }
    if (execution != RenderGraphExecution::Direct && state.IsOrderedProfile() == false)
    {
        return Status::Unsupported;
    }
    state.DiscardRasterGraph();
    state.Execution = execution;
    return Status::Ready;
}
Status RenderGraph::SetEmptyPassPruning(bool shouldPrune) noexcept
{
    if (mState.Get() == nullptr || mState->IsReady == false || mState->Recording.IsOpen() == true ||
        mState->HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    if (mState->ShouldPruneEmptyPasses != shouldPrune)
    {
        mState->DiscardRasterGraph();
        mState->ShouldPruneEmptyPasses = shouldPrune;
    }
    return Status::Ready;
}
RenderGraphExecutionReport RenderGraph::GetExecutionReport() const noexcept
{
    return mState.Get() == nullptr ? MakeExecutionReport(RenderGraphExecution::Direct) : mState->ExecutionReport;
}
uint32 RenderGraph::GetSubmittedRaySamples() const noexcept
{
    return mState.Get() == nullptr || mState->Current.Get() == nullptr ? 0 : mState->Current->SubmittedRaySamples;
}
Status RenderGraph::PollRayFailures(uint32 pass, RenderGraphRayFailures& outFailures) noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr || mState->HasRaySetup == false)
    {
        return Status::NotReady;
    }
    State& state = *mState;
    if (pass >= state.Header.PassCount || state.Passes[pass].Program != format::Technique::RayTracing)
    {
        return Status::InvalidDescription;
    }
    if (state.HasFailureReadback == true && state.FailurePass != pass)
    {
        state.ReleaseFailureReadback();
    }
    if (state.HasFailureReadback == true)
    {
        const Status status = rhi::GetStatus(state.Device, state.FailureReadback);
        if (status == Status::Pending)
        {
            return Status::Pending;
        }
        StaticArray<uint32, LUDUS_GRAPH_FAILURE_WORDS> words{};
        const Status copied = status == Status::Ready ? rhi::CopyReadback(state.Device,
                                                                          state.FailureReadback,
                                                                          reinterpret_cast<uint8*>(words.GetData()),
                                                                          sizeof(words))
                                                      : status;
        state.ReleaseFailureReadback();
        if (copied != Status::Ready)
        {
            return copied;
        }
        outFailures = internal::DecodeGraphFailures(words);
        return Status::Ready;
    }
    // Read the counts after the frames that wrote them.
    if (state.Producer.IsNull() == false)
    {
        const Status completed = rhi::GetStatus(state.Device, state.Producer);
        if (completed != Status::Ready)
        {
            return completed;
        }
    }
    rhi::BufferHandle failures;
    const Status found = state.Current->RayPasses[pass].GetFailures(failures);
    if (found != Status::Ready)
    {
        return found;
    }
    const Status requested =
        rhi::RequestBufferReadback(state.Device, failures, 0, internal::GRAPH_FAILURE_BYTES, state.FailureReadback);
    if (requested != Status::Pending && requested != Status::Ready)
    {
        return requested;
    }
    state.HasFailureReadback = true;
    state.FailurePass = pass;
    return Status::Pending;
}
Status RenderGraph::GetRayWorkload(RenderGraphRayWorkload& outWorkload) const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr || mState->HasRaySetup == false)
    {
        return Status::NotReady;
    }
    const State& state = *mState;
    RenderGraphRayWorkload workload;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program != format::Technique::RayTracing)
        {
            continue;
        }
        const format::Pass& operation = state.Passes[pass];
        if (operation.WorkItemCount != 0)
        {
            workload.Pixels += operation.WorkItemCount;
        }
        else
        {
            const RayLaunchSize launch = GetRayLaunchSize(operation, state.Resources);
            workload.Pixels += uint64{launch.Width} * launch.Height;
        }
        workload.Lights = math::Max(workload.Lights, state.Current->RayPasses[pass].GetLightCount());
    }
    outWorkload = workload;
    return Status::Ready;
}
Status RenderGraph::GetAccumulation(uint32 pass, rhi::BufferHandle& outBuffer) const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr)
    {
        return Status::NotReady;
    }
    const State& state = *mState;
    if (pass >= state.Header.PassCount || state.Passes[pass].Program != format::Technique::RayTracing)
    {
        return Status::InvalidDescription;
    }
    if (state.Passes[pass].WorkItemCount != 0 || format::UsesStorageTexture(state.Passes[pass]) == true ||
        state.Passes[pass].Color == format::ABSENT)
    {
        return Status::Unsupported;
    }
    // Scene/camera publication resets both counters even when it reuses the same caller revision.
    const bool hasSubmittedBand = state.Current->SubmittedRaySamples != 0 || state.Current->NextRayTileCell != 0;
    if (hasSubmittedBand == false || state.HasValidOutput == false || state.Producer.IsNull() == true ||
        rhi::GetStatus(state.Device, state.Producer) != Status::Ready)
    {
        return Status::NotReady;
    }
    // The lookup reads the context's job table without changing it; the internal bridge takes a mutable context.
    return internal::RenderGraphRayPass::GetAccumulation(
        const_cast<Renderer&>(state.Contexts[static_cast<usize>(format::Technique::RayTracing)]),
        state.Current->RayPasses[pass].GetJob(),
        outBuffer);
}
Status RenderGraph::RequestRayPathCapture(const RayPathCaptureDescription& description) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (state.Programs.HasRayPathCapture == false)
    {
        return Status::Unsupported;
    }
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true ||
        state.Current.Get() != nullptr || state.Pending.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    // Records carry the cooked callback-set index; map it back to the one plan pass using it.
    internal::RayPathPassTable passes{};
    for (uint32& pass : passes)
    {
        pass = format::ABSENT;
    }
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        const format::Pass& operation = state.Passes[pass];
        if (operation.Program != format::Technique::RayTracing)
        {
            continue;
        }
        if (operation.RayProgram >= passes.GetSize() || passes[operation.RayProgram] != format::ABSENT)
        {
            return Status::Unsupported;
        }
        passes[operation.RayProgram] = static_cast<uint32>(pass);
    }
    return state.RayPathCapture.Request(state.Device, description, passes);
}
Status RenderGraph::PollRayPathCapture(RayPathCaptureReport& outReport) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (state.RayPathCapture.IsRequested() == false || state.Recording.IsOpen() == true ||
        state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    if (state.Producer.IsNull() == false)
    {
        const Status completed = rhi::GetStatus(state.Device, state.Producer);
        if (completed != Status::Ready)
        {
            return completed;
        }
    }
    return state.RayPathCapture.Poll(outReport);
}
BorrowedView<const RayPathEvent> RenderGraph::GetRayPathEvents() const noexcept
{
    return mState.Get() != nullptr ? mState->RayPathCapture.GetEvents() : BorrowedView<const RayPathEvent>{};
}
BorrowedView<const RayPathSummary> RenderGraph::GetRayPathSummaries() const noexcept
{
    return mState.Get() != nullptr ? mState->RayPathCapture.GetSummaries() : BorrowedView<const RayPathSummary>{};
}
Status RenderGraph::Initialize(rhi::DeviceHandle device,
                               const RenderGraphPlan& sourcePlan,
                               const RenderGraphPrograms& programs,
                               RenderGraphAttachmentPool* poolOrNull,
                               uint32 referenceWidth,
                               uint32 referenceHeight,
                               const LightTransformerModelDescription* modelOrNull,
                               RenderGraphProgramCache* programCacheOrNull) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    Status status = CheckDevice(device);
    if (status != Status::Ready)
    {
        return status;
    }
    if (poolOrNull != nullptr && internal::RenderGraphPoolAccess::IsUsable(*poolOrNull) == false)
    {
        return Status::InvalidDescription;
    }
    if (programCacheOrNull != nullptr &&
        internal::RenderGraphProgramCacheAccess::IsUsable(*programCacheOrNull, device) == false)
    {
        return Status::InvalidDescription;
    }
    StaticArray<format::Resource, format::MAX_RESOURCES> resolvedResources{};
    if (sourcePlan.Description.Version != format::VERSION || sourcePlan.Resources.IsValid() == false ||
        sourcePlan.Resources.GetSize() > format::MAX_RESOURCES)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < sourcePlan.Resources.GetSize(); ++i)
    {
        status =
            ResolveRenderGraphResource(sourcePlan.Resources[i], referenceWidth, referenceHeight, resolvedResources[i]);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    RenderGraphPlan plan = sourcePlan;
    plan.Resources = {resolvedResources.GetData(), sourcePlan.Resources.GetSize()};
    status = ValidatePlan(plan);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize passIndex = 0; passIndex < plan.Passes.GetSize(); ++passIndex)
    {
        const format::Pass& pass = plan.Passes[passIndex];
        if ((pass.Buffer0 != format::ABSENT || pass.Buffer1 != format::ABSENT || pass.RayProgram != 0) &&
            programs.HasPersistentRayBuffers == false)
        {
            return Status::Unsupported;
        }
    }
    if (RequiresNativeRayPipeline(plan) == true)
    {
        if (programs.NativeRayStages.Artifact.HasNativeRayStages == false)
        {
            return Status::InvalidDescription;
        }
        rhi::RayCapabilities capabilities;
        const Status capabilityStatus = rhi::GetRayCapabilities(device, capabilities);
        if (capabilityStatus != Status::Ready || capabilities.RayPipelines == false)
        {
            return capabilityStatus == Status::Ready ? Status::Unsupported : capabilityStatus;
        }
    }
    bool hasNativeRayBinding = false;
    for (const rhi::RasterBinding& binding : programs.RayCompute.Bindings)
    {
        hasNativeRayBinding = hasNativeRayBinding == true || binding.Kind == rhi::RasterBindingKind::RayScene;
    }
    if (UsesRayTracing(plan) == true && RequiresHardwareRayTracing(plan) != hasNativeRayBinding)
    {
        return Status::InvalidDescription;
    }
    const StaticArray<const rhi::RasterShaderDescription*, format::FORWARD_STAGE_ROLE_COUNT> forwardStages{
        {&programs.ForwardVertex,
         &programs.ForwardFragment,
         &programs.ForwardShadow,
         &programs.LightingVertex,
         &programs.LightingFragment,
         &programs.LightingShadow},
    };
    const bool hasForwardProfile = programs.ForwardVertex.Inputs.IsEmpty() == false;
    for (const rhi::RasterShaderDescription* stage : forwardStages)
    {
        const bool hasArtifact = HasShaderArtifact(*stage);
        if (hasArtifact != hasForwardProfile)
        {
            return Status::InvalidDescription;
        }
    }
    if (HasShaderArtifact(programs.ForwardSurfaceChartFragment) == true &&
        (hasForwardProfile == false || programs.HasClusteredForward == true))
    {
        return Status::InvalidDescription;
    }
    const bool hasDepthArtifact = HasShaderArtifact(programs.ForwardDepth);
    if (hasDepthArtifact != programs.HasClusteredForward ||
        (programs.HasClusteredForward == true && hasForwardProfile == false))
    {
        return Status::InvalidDescription;
    }
    const StaticArray<const rhi::RasterShaderDescription*, format::DEFERRED_STAGE_ROLE_COUNT> deferredStages{
        {&programs.DeferredGBufferFragment,
         &programs.DeferredLightingVertex,
         &programs.DeferredLightingFragment,
         &programs.DeferredDepthCopyFragment}};
    for (const rhi::RasterShaderDescription* stage : deferredStages)
    {
        if (HasShaderArtifact(*stage) != programs.HasClusteredDeferred)
        {
            return Status::InvalidDescription;
        }
    }
    // Specialized G-buffer and Atmosphere fragments accompany only the deferred profile.
    if ((HasShaderArtifact(programs.DeferredProbeGBufferFragment) == true ||
         HasShaderArtifact(programs.DeferredSurfaceChartGBufferFragment) == true ||
         HasShaderArtifact(programs.DeferredAtmosphereLightingFragment) == true) &&
        programs.HasClusteredDeferred == false)
    {
        return Status::InvalidDescription;
    }
    // The opaque G-buffer fragment is optional: packages before format::OPAQUE_GBUFFER_PACKAGE_VERSION omit it.
    if (HasShaderArtifact(programs.DeferredOpaqueGBufferFragment) == true && programs.HasClusteredDeferred == false)
    {
        return Status::InvalidDescription;
    }
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const format::Pass& pass = plan.Passes[index];
        if ((pass.WorkItemCount != 0 || format::UsesStorageTexture(pass) == true ||
             format::GetShaderTextureCount(pass) != 0) &&
            (programs.HasSceneShaderInterface == false || programs.HasPersistentRayBuffers == false ||
             programs.HasRayPathCapture == true))
        {
            return Status::Unsupported;
        }
        // Raster display conversion and the filter after it are fused into the clustered deferred pass; no other
        // raster profile has a stage that could apply them.
        if (pass.Program != format::Technique::RayTracing &&
            (pass.ToneMappingExposure != 0 || pass.Antialiasing != format::SpatialAntialiasing::Off) &&
            programs.HasClusteredDeferred == false)
        {
            return Status::Unsupported;
        }
    }
    if (programs.HasClusteredDeferred == true)
    {
        if (programs.HasClusteredForward == false)
        {
            return Status::InvalidDescription;
        }
        usize colorCount = 0;
        usize depthCount = 0;
        for (usize index = 0; index < plan.Passes.GetSize(); ++index)
        {
            const format::Pass& pass = plan.Passes[index];
            if (pass.Program == format::Technique::ColorAndDepth)
            {
                ++colorCount;
                if (pass.DepthStore != format::Store::Store || pass.ColorStore != format::Store::Store ||
                    pass.ColorLoad != format::Load::Clear)
                {
                    return Status::Unsupported;
                }
                if (pass.DepthLoad == format::Load::Load &&
                    (index == 0 || plan.Passes[index - 1].Program != format::Technique::DepthOnly ||
                     plan.Passes[index - 1].Depth != pass.Depth || plan.Passes[index - 1].Camera != pass.Camera))
                {
                    return Status::Unsupported;
                }
            }
            else if (pass.Program == format::Technique::DepthOnly)
            {
                ++depthCount;
                if (index + 1 >= plan.Passes.GetSize() ||
                    plan.Passes[index + 1].Program != format::Technique::ColorAndDepth ||
                    plan.Passes[index + 1].DepthLoad != format::Load::Load ||
                    plan.Passes[index + 1].Depth != pass.Depth || plan.Passes[index + 1].Camera != pass.Camera)
                {
                    return Status::Unsupported;
                }
            }
        }
        if (colorCount != 1 || depthCount > 1)
        {
            return Status::Unsupported;
        }
        rhi::DeviceInfo information;
        rhi::FormatCapabilities formatCapabilities;
        if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready)
        {
            return Status::InvalidHandle;
        }
        const Status formatStatus =
            rhi::GetFormatCapabilities(device, rhi::RasterFormat::Rgba16Float, formatCapabilities);
        if (formatStatus != Status::Ready)
        {
            return formatStatus;
        }
        if (internal::HasDeferredProfile(information.Profile, formatCapabilities) == false)
        {
            return Status::Unsupported;
        }
    }
    if (hasForwardProfile == true)
    {
        for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (format::IsImageTechnique(plan.Passes[pass].Program) == true)
            {
                continue;
            }
            if ((plan.Passes[pass].Program != format::Technique::ColorAndDepth &&
                 (programs.HasClusteredForward == false ||
                  plan.Passes[pass].Program != format::Technique::DepthOnly)) ||
                plan.Passes[pass].SceneData != format::SCENE_DATA_ALL)
            {
                return Status::Unsupported;
            }
        }
    }
    for (usize passIndex = 0; passIndex < plan.Passes.GetSize(); ++passIndex)
    {
        const format::Pass& pass = plan.Passes[passIndex];
        if (pass.Program == format::Technique::MetalFxSpatialUpscale ||
            pass.Program == format::Technique::MetalFxSpatialPerceptualUpscale)
        {
            rhi::SpatialUpscaleCapabilities capabilities;
            const Status capabilityStatus = rhi::GetSpatialUpscaleCapabilities(device, capabilities);
            if (capabilityStatus != Status::Ready)
            {
                return capabilityStatus;
            }
            if (capabilities.IsMetalFxSpatialSupported == false)
            {
                return Status::Unsupported;
            }
        }
        // Denoising is an optional build feature: reject it here, not later at scene preparation.
        if (pass.DenoisingQuality != 0 && internal::IsGpuDenoisingAvailable() == false)
        {
            return Status::Unsupported;
        }
    }
    StaticArray<bool, format::TECHNIQUE_COUNT> usesHdrAttachment{};
    StaticArray<bool, format::TECHNIQUE_COUNT> isTransparent{};
    bool hasTransparent = false;
    StaticArray<bool, format::TECHNIQUE_COUNT> isUsed{};
    bool hasHdrAttachment = false;
    bool hasNonRasterPass = false;
    bool hasVisibilityInputs = false;
    for (const format::Pass& pass : plan.Passes)
    {
        const bool isImage = format::IsImageTechnique(pass.Program);
        const bool isRaster = isImage == false && pass.Program != format::Technique::RayTracing;
        hasNonRasterPass = hasNonRasterPass == true || isRaster == false;
        const usize technique = static_cast<usize>(pass.Program);
        if (isRaster == true)
        {
            const format::Resource& backing = plan.Resources[plan.Resources[pass.Depth].Backing];
            const bool isHdr = backing.Encoding == format::ColorEncoding::Rgba16Float;
            const bool shouldBlend = pass.Selection == format::DrawSelection::Transparent;
            const usize inputCount = GetStage(programs, pass.Program, rhi::ShaderStage::Vertex).Inputs.GetSize();
            hasVisibilityInputs = hasVisibilityInputs == true || inputCount == format::VISIBILITY_INPUT_COUNT;
            if ((isUsed[technique] == true &&
                 (usesHdrAttachment[technique] != isHdr || isTransparent[technique] != shouldBlend)) ||
                (shouldBlend == true && inputCount != format::STATIC_INPUT_COUNT))
            {
                return Status::Unsupported;
            }
            isTransparent[technique] = shouldBlend;
            hasTransparent = hasTransparent == true || shouldBlend == true;
            usesHdrAttachment[technique] = isHdr;
            hasHdrAttachment = hasHdrAttachment == true || isHdr == true;
        }
        if (isImage == false)
        {
            isUsed[technique] = true;
        }
    }
    if ((hasHdrAttachment == true || hasTransparent == true) && (hasNonRasterPass == true || hasForwardProfile == true))
    {
        return Status::Unsupported;
    }
    if (programs.HasClusteredForward == true && isUsed[static_cast<usize>(format::Technique::ColorAndDepth)] == false)
    {
        return Status::Unsupported;
    }
    for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
    {
        const format::Technique technique = static_cast<format::Technique>(i);
        if (isUsed[i] == true && HasFlatInterface(GetStage(programs, technique, rhi::ShaderStage::Vertex),
                                                  GetStage(programs, technique, rhi::ShaderStage::Fragment),
                                                  plan,
                                                  technique) == false)
        {
            return Status::Unsupported;
        }
    }
    // A depth-only technique shares its family's exact geometry stage, and masked coverage
    // is never the opaque void depth function: both are checked, not inferred from names.
    constexpr usize COLOR = static_cast<usize>(format::Technique::ColorAndDepth);
    constexpr usize DEPTH = static_cast<usize>(format::Technique::DepthOnly);
    constexpr usize MASKED_COLOR = static_cast<usize>(format::Technique::MaskedColorAndDepth);
    constexpr usize MASKED_DEPTH = static_cast<usize>(format::Technique::MaskedDepthOnly);
    if ((isUsed[COLOR] == true && isUsed[DEPTH] == true &&
         AreArtifactsEqual(programs.ColorVertex.Artifact, programs.DepthVertex.Artifact) == false) ||
        (isUsed[MASKED_COLOR] == true && isUsed[MASKED_DEPTH] == true &&
         AreArtifactsEqual(programs.MaskedColorVertex.Artifact, programs.MaskedDepthVertex.Artifact) == false) ||
        (isUsed[DEPTH] == true && isUsed[MASKED_DEPTH] == true &&
         AreArtifactsEqual(programs.DepthFragment.Artifact, programs.MaskedDepthFragment.Artifact) == true))
    {
        return Status::Unsupported;
    }
    rhi::DeviceInfo information;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready)
    {
        return Status::NotReady;
    }
    const format::ShaderTarget target = internal::GetShaderTarget(information.Startup.SelectedBackend);
    status = ValidateTargetUniforms(plan, target);
    if (status != Status::Ready)
    {
        return status;
    }
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        if (plan.Resources[i].IsExported == 1 && plan.Resources[i].Kind == format::Aspect::Depth &&
            information.Profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba8Unorm)].DepthSampled == false)
        {
            return Status::Unsupported;
        }
    }
    for (const format::ExternalInput& input : plan.ExternalInputs)
    {
        if (format::HasExternalInputTarget(input, target) == false)
        {
            return Status::Unsupported;
        }
    }
    bool hasVisibility = false;
    uint32 externalInputCount = 0;
    uint32 sampledTextureCount = 0;
    bool hasStorageTexture = false;
    uint32 shaderTextureCount = 0;
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const format::Pass& pass = plan.Passes[index];
        const uint32 passExternalInputCount = format::GetExternalInputCount(pass);
        externalInputCount = passExternalInputCount > externalInputCount ? passExternalInputCount : externalInputCount;
        const uint32 passSampledTextureCount = format::GetSampledTextureCount(pass);
        if (passSampledTextureCount > sampledTextureCount)
        {
            sampledTextureCount = passSampledTextureCount;
        }
        hasStorageTexture = hasStorageTexture == true || format::UsesStorageTexture(pass) == true;
        const uint32 textureCount = format::GetShaderTextureCount(pass);
        if (textureCount > shaderTextureCount)
        {
            shaderTextureCount = textureCount;
        }
        // ValidatePlan pairs later sequence passes with the first pass's raster producers.
        if (pass.Visibility != format::ABSENT && plan.Passes[index - 1].Program != format::Technique::RayTracing)
        {
            hasVisibility = true;
            const usize producerCount = CountVisibilityProducers(plan.Passes, index);
            for (usize producerIndex = index - producerCount; producerIndex < index; ++producerIndex)
            {
                // Only masked coverage reads authored per-draw uniforms; an opaque producer binds nothing.
                const format::Technique producer = plan.Passes[producerIndex].Program;
                const bool canBind = IsMaskedTechnique(producer);
                if (GetStage(programs, producer, rhi::ShaderStage::Vertex).Inputs.GetSize() !=
                        format::VISIBILITY_INPUT_COUNT ||
                    (canBind == false &&
                     (GetStage(programs, producer, rhi::ShaderStage::Vertex).Bindings.IsEmpty() == false ||
                      GetStage(programs, producer, rhi::ShaderStage::Fragment).Bindings.IsEmpty() == false)))
                {
                    return Status::Unsupported;
                }
            }
        }
    }
    if (hasVisibility != programs.HasVisibilityBuffer ||
        ((sampledTextureCount != 0 || externalInputCount != 0) &&
         (hasVisibility == true || programs.HasPersistentRayBuffers == false)) ||
        ((hasStorageTexture == true || shaderTextureCount != 0) && hasVisibility == true) ||
        (hasStorageTexture == true && shaderTextureCount != 0) ||
        (hasVisibility == true && programs.HasSceneShaderInterface == false))
    {
        return Status::InvalidDescription;
    }
    // A graph ray kernel's renderer-owned bindings close its binding list in slot order: the aerial perspective table,
    // the LTC table, the failure summary, the Atmosphere sky, then sampled textures and external inputs. Each table
    // appears exactly when the programs declare it, so peel them from the back.
    std::span<const rhi::RasterBinding> rayBindings = {programs.RayCompute.Bindings.GetDataOrNull(),
                                                       programs.RayCompute.Bindings.GetSize()};
    const auto peelBinding = [&rayBindings](uint32 slot, rhi::RasterBindingKind kind, usize size, bool& outHasBinding) {
        outHasBinding = rayBindings.empty() == false && rayBindings.back().Binding == slot;
        if (outHasBinding == false)
        {
            return true;
        }
        const bool isValid = rayBindings.back().Kind == kind && rayBindings.back().MinSize == size;
        rayBindings = rayBindings.first(rayBindings.size() - 1);
        return isValid;
    };
    for (uint32 slot = format::MAX_PASS_EXTERNAL_INPUTS; slot != 0; --slot)
    {
        bool hasBinding = false;
        if (peelBinding(format::FIRST_EXTERNAL_INPUT_BINDING + slot - 1,
                        rhi::RasterBindingKind::StorageRead,
                        LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                        hasBinding) == false ||
            hasBinding != (slot <= externalInputCount))
        {
            return Status::InvalidDescription;
        }
    }
    for (uint32 slot = format::MAX_SAMPLED_TEXTURES - 1; slot != 0; --slot)
    {
        bool hasBinding = false;
        if (peelBinding(format::GetSampledTextureBinding(slot), rhi::RasterBindingKind::Texture2D, 0, hasBinding) ==
                false ||
            hasBinding != (slot < sampledTextureCount))
        {
            return Status::InvalidDescription;
        }
    }
    bool hasSkyBinding = false;
    bool hasFailureBinding = false;
    bool hasLtcBinding = false;
    bool hasAerialBinding = false;
    bool hasColorInputBinding = false;
    bool hasStorageTextureBinding = false;
    if (peelBinding(LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING,
                    rhi::RasterBindingKind::StorageRead,
                    LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                    hasSkyBinding) == false ||
        peelBinding(LUDUS_GRAPH_FAILURE_BINDING,
                    rhi::RasterBindingKind::StorageReadWrite,
                    sizeof(uint32),
                    hasFailureBinding) == false ||
        peelBinding(LUDUS_GRAPH_LTC_TABLE_BINDING,
                    rhi::RasterBindingKind::StorageRead,
                    LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                    hasLtcBinding) == false ||
        peelBinding(format::FIRST_SAMPLED_TEXTURE_BINDING,
                    rhi::RasterBindingKind::Texture2D,
                    0,
                    hasColorInputBinding) == false ||
        hasColorInputBinding != (sampledTextureCount != 0) ||
        peelBinding(LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING,
                    rhi::RasterBindingKind::StorageRead,
                    LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                    hasAerialBinding) == false ||
        (hasStorageTexture == true && (peelBinding(LUDUS_GRAPH_STORAGE_TEXTURE_BINDING,
                                                   rhi::RasterBindingKind::StorageTexture2DReadWrite,
                                                   0,
                                                   hasStorageTextureBinding) == false ||
                                       hasStorageTextureBinding == false)))
    {
        return Status::InvalidDescription;
    }
    for (uint32 count = shaderTextureCount; count > 0; --count)
    {
        bool hasBinding = false;
        if (peelBinding(format::FIRST_SHADER_TEXTURE_BINDING + count - 1,
                        rhi::RasterBindingKind::StorageTexture2DReadWrite,
                        0,
                        hasBinding) == false ||
            hasBinding == false)
        {
            return Status::InvalidDescription;
        }
    }
    if (hasLtcBinding != programs.HasLtcTable || hasSkyBinding != programs.HasAtmosphereSky ||
        hasAerialBinding != programs.HasAerialPerspective ||
        ((hasLtcBinding == true || hasSkyBinding == true || hasAerialBinding == true) &&
         programs.HasSceneShaderInterface == false))
    {
        return Status::InvalidDescription;
    }
    State* allocationOrNull = new (std::nothrow) State;
    core::UniquePtr<State> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->Device = device;
    candidate->Recording = rhi::FrameRecording{device};
    candidate->Header = plan.Description;
    candidate->Target = target;
    candidate->ExternalInputCount = static_cast<uint32>(plan.ExternalInputs.GetSize());
    candidate->KernelExternalInputCount = externalInputCount;
    for (usize input = 0; input < plan.ExternalInputs.GetSize(); ++input)
    {
        candidate->ExternalInputs[input] = plan.ExternalInputs[input];
        // ValidatePlan accepted the name with the same function.
        static_cast<void>(rhi::MakeGpuDebugName(plan.ExternalInputNames[input], candidate->ExternalInputNames[input]));
    }
    if (programs.HasLightTransformer != (modelOrNull != nullptr))
    {
        return Status::InvalidDescription;
    }
    if (modelOrNull != nullptr)
    {
        candidate->Model.Reset(new (std::nothrow) internal::LightTransformerGraph);
        if (candidate->Model.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
        const Status modelStatus = candidate->Model->Initialize(*modelOrNull);
        if (modelStatus != Status::Ready)
        {
            return modelStatus;
        }
    }
    if (programs.HasLightTransformer == true)
    {
        usize modelPasses = 0;
        for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (plan.Passes[pass].Program == format::Technique::RayTracing)
            {
                if (plan.Passes[pass].Buffer0 == format::ABSENT ||
                    plan.Passes[pass].Traversal != format::RayTraversal::ComputeBvh ||
                    plan.Passes[pass].SceneData != format::SCENE_DATA_ALL)
                {
                    return Status::InvalidDescription;
                }
                ++modelPasses;
            }
        }
        if (modelPasses != 1 || programs.HasPersistentRayBuffers == false)
        {
            return Status::InvalidDescription;
        }
    }
    candidate->Programs = programs;
    candidate->RoleRules.Resolve(plan.Passes, programs, candidate->HasForwardProfile());
    candidate->Programs.RecipeKeys = {};
    if (programs.RecipeKeys.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < programs.RecipeKeys.GetSize(); ++i)
    {
        const RenderGraphRecipeKey& recipe = programs.RecipeKeys[i];
        const usize technique = static_cast<usize>(recipe.Technique);
        if (technique >= format::TECHNIQUE_COUNT || static_cast<uint32>(recipe.Target) > MAX_TARGET)
        {
            return Status::InvalidDescription;
        }
        if (recipe.Target != target)
        {
            continue;
        }
        // One recipe per technique and target keeps each device row's attribution exact.
        if (candidate->HasRecipeKey[technique] == true)
        {
            return Status::InvalidDescription;
        }
        candidate->RecipeKeys[technique] = recipe;
        candidate->HasRecipeKey[technique] = true;
    }
    if (programs.HasRayPathCapture == true)
    {
        // Runtime-package stage metadata never names the diagnostic slot; generated headers reflect it.
        // The capture slot precedes the trailing renderer-owned bindings peeled above, keeping slot order.
        const std::span<const rhi::RasterBinding> bindings = {programs.RayCompute.Bindings.GetDataOrNull(),
                                                              programs.RayCompute.Bindings.GetSize()};
        const usize kernelCount = rayBindings.size();
        const bool hasCaptureBinding =
            kernelCount != 0 && bindings[kernelCount - 1].Binding == LUDUS_RAY_PATH_CAPTURE_BINDING;
        const usize count = bindings.size() + (hasCaptureBinding == true ? 0 : 1);
        if (isUsed[static_cast<usize>(format::Technique::RayTracing)] == false ||
            count > candidate->RayComputeBindings.GetSize())
        {
            return Status::InvalidDescription;
        }
        for (usize i = 0; i < kernelCount; ++i)
        {
            candidate->RayComputeBindings[i] = bindings[i];
        }
        usize next = kernelCount;
        if (hasCaptureBinding == false)
        {
            candidate->RayComputeBindings[next++] = {LUDUS_RAY_PATH_CAPTURE_BINDING,
                                                     rhi::RasterBindingKind::StorageReadWrite,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_RAY_PATH_CAPTURE_WORD_BYTES};
        }
        for (usize i = kernelCount; i < bindings.size(); ++i)
        {
            candidate->RayComputeBindings[next++] = bindings[i];
        }
        candidate->Programs.RayCompute.Bindings = {candidate->RayComputeBindings.GetData(), count};
    }
    if (plan.StorageBuffers.IsValid() == false || plan.StorageBuffers.GetSize() > format::MAX_STORAGE_BUFFERS ||
        (plan.StorageBuffers.IsEmpty() == false &&
         (isUsed[static_cast<usize>(format::Technique::RayTracing)] == false ||
          programs.HasPersistentRayBuffers == true)))
    {
        return Status::InvalidDescription;
    }
    candidate->StorageBufferCount = plan.StorageBuffers.GetSize();
    for (usize i = 0; i < candidate->StorageBufferCount; ++i)
    {
        candidate->StorageBuffers[i] = plan.StorageBuffers[i];
    }
    candidate->IsUsed = isUsed;
    candidate->HasVisibilityInputs = hasVisibilityInputs;
    candidate->UsesHdrAttachment = usesHdrAttachment;
    if (programs.HasClusteredForward == true)
    {
        candidate->IsUsed[static_cast<usize>(format::Technique::DepthOnly)] = false;
    }
    candidate->PoolOrNull = poolOrNull;
    candidate->Allocation.IsPooled = poolOrNull != nullptr;
    if (programCacheOrNull == nullptr)
    {
        const Status bound = candidate->PrivateProgramCache.Initialize(device);
        if (bound != Status::Ready)
        {
            return bound;
        }
    }
    candidate->ProgramCacheOrNull =
        programCacheOrNull != nullptr ? programCacheOrNull : &candidate->PrivateProgramCache;
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        candidate->Resources[i] = plan.Resources[i];
    }
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        candidate->Passes[i] = plan.Passes[i];

        const BorrowedView<const char> name =
            plan.PassNames.IsEmpty() == true
                ? BorrowedView<const char>{"RenderGraph/Pass", sizeof("RenderGraph/Pass") - 1}
                : plan.PassNames[i];
        if (rhi::MakeGpuScope(i + 1, name, candidate->PassScopes[i]) == false)
        {
            return Status::InvalidDescription;
        }
    }
    for (usize i = 0; i < plan.UniformBindings.GetSize(); ++i)
    {
        candidate->UniformBindings[i] = plan.UniformBindings[i];
        candidate->BindingBytes[i] = GetBindingBytes(plan, i);
        candidate->IsBound[static_cast<usize>(plan.UniformBindings[i].Program)] = true;
    }
    for (usize i = 0; i < plan.UniformBlocks.GetSize(); ++i)
    {
        candidate->UniformBlocks[i] = plan.UniformBlocks[i];
    }
    for (usize i = 0; i < plan.UniformFields.GetSize(); ++i)
    {
        candidate->UniformFields[i] = plan.UniformFields[i];
    }
    for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
    {
        if (candidate->IsUsed[i] == false)
        {
            continue;
        }
        const format::Technique technique = static_cast<format::Technique>(i);
        Limits limits;
        limits.Objects = static_cast<uint32>(format::MAX_ITEMS);
        limits.Meshes = static_cast<uint32>(
            (candidate->HasForwardProfile() == true ? format::MAX_ITEMS : format::MAX_MESHES) * MAX_RETAINED_SCENES);
        limits.Snapshots = static_cast<uint32>(format::MAX_PASSES * MAX_RETAINED_SCENES);
        limits.Views = static_cast<uint32>(format::MAX_PASSES * MAX_RETAINED_SCENES);
        if (candidate->HasForwardProfile() == true)
        {
            limits.Materials = static_cast<uint32>(format::MAX_ITEMS * MAX_RETAINED_SCENES);
            // The ordinary, surface-chart and probe material programs prewarm together in the deferred profile.
            limits.MaterialPrograms = static_cast<uint32>(FORWARD_MATERIAL_PROGRAM_COUNT);
        }
        limits.UniformSets = static_cast<uint32>(format::MAX_UNIFORM_SETS * MAX_RETAINED_SCENES);
        status = candidate->Contexts[i].initializeFlat(device,
                                                       GetStage(programs, technique, rhi::ShaderStage::Vertex),
                                                       GetStage(programs, technique, rhi::ShaderStage::Fragment),
                                                       limits,
                                                       isTransparent[i]);
        if (IsAccepted(status) == false)
        {
            return status;
        }
    }
    for (usize i = 0; i < candidate->Header.ResourceCount; ++i)
    {
        const format::Resource& resource = candidate->Resources[i];
        if (resource.Backing != i || resource.IsSurface == 1)
        {
            continue;
        }
        if (resource.Kind == format::Aspect::Buffer)
        {
            status = CreateZeroedGraphBuffer(device, resource.Width, candidate->Buffers[i]);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            continue;
        }
        const rhi::TextureDescription description = MakeAttachmentDescription(resource);
        // Exports are never pooled: a consumer may retain views or bindings beyond the graph.
        const bool isExportBacking = IsExportBacking(plan.Resources, i);
        if (isExportBacking == true)
        {
            ++candidate->Allocation.ExportAllocations;
        }
        else
        {
            ++candidate->Allocation.TransientAllocations;
        }
        const bool isStorageTarget = IsRayStorageTarget(plan.Passes, i);
        if (poolOrNull != nullptr && isExportBacking == false && isStorageTarget == false)
        {
            bool isReused = false;
            status =
                internal::RenderGraphPoolAccess::Acquire(*poolOrNull, description, candidate->Textures[i], isReused);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            candidate->IsPooled[i] = true;
            NameGraphTexture(device, candidate->Textures[i], i);
            if (isReused == true)
            {
                ++candidate->Allocation.ReusedAllocations;
            }
            else
            {
                ++candidate->Allocation.CreatedAllocations;
            }
            continue;
        }
        status = isStorageTarget == true
                     ? CreateRayStorageTarget(device, description, plan.Passes, i, candidate->Textures[i])
                     : rhi::CreateTexture(device, description, {}, candidate->Textures[i]);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        NameGraphTexture(device, candidate->Textures[i], i);
        ++candidate->Allocation.CreatedAllocations;
    }
#if defined(LUDUS_RENDERER_TEST_READBACK)
    if (nextRayCpuBytesForTesting != 0)
    {
        candidate->RayCpuBytes = nextRayCpuBytesForTesting;
    }
#endif
    mState.Swap(candidate);
    status = Poll();
    if (IsAccepted(status) == false)
    {
        Reset();
    }
    return status;
}
Status RenderGraph::Resize(uint32 referenceWidth, uint32 referenceHeight) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (state.Recording.IsOpen() == true || state.HasExternalRecording == true || HasUnconfirmedEncoding() == true)
    {
        return Status::InvalidState;
    }
    if (referenceWidth == 0 || referenceHeight == 0)
    {
        return Status::NotReady;
    }
    StaticArray<format::Resource, format::MAX_RESOURCES> resources{};
    bool hasChanges = false;
    bool isSameRequest = state.Resizing.Get() != nullptr;
    for (usize i = 0; i < state.Header.ResourceCount; ++i)
    {
        const Status resolved =
            ResolveRenderGraphResource(state.Resources[i], referenceWidth, referenceHeight, resources[i]);
        if (resolved != Status::Ready)
        {
            state.Pending.Reset();
            state.Resizing.Reset();
            return resolved;
        }
        hasChanges = hasChanges == true || resources[i].Width != state.Resources[i].Width ||
                     resources[i].Height != state.Resources[i].Height;
        isSameRequest = isSameRequest == true && resources[i].Width == state.Resizing->Resources[i].Width &&
                        resources[i].Height == state.Resizing->Resources[i].Height;
    }
    if (isSameRequest == true)
    {
        return Status::Pending;
    }
    if (hasChanges == false)
    {
        if (state.Resizing.Get() != nullptr)
        {
            state.Pending.Reset();
            state.Resizing.Reset();
        }
        return Status::Ready;
    }
    state.Pending.Reset();
    state.Resizing.Reset();
    State::AttachmentReplacement* allocationOrNull = new (std::nothrow) State::AttachmentReplacement;
    core::UniquePtr<State::AttachmentReplacement> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->Device = state.Device;
    candidate->PoolOrNull = state.PoolOrNull;
    candidate->Count = state.Header.ResourceCount;
    candidate->Resources = resources;
    const BorrowedView<const format::Resource> descriptions{resources.GetData(), state.Header.ResourceCount};
    for (usize i = 0; i < state.Header.ResourceCount; ++i)
    {
        if (resources[i].Kind == format::Aspect::Buffer)
        {
            if (resources[i].Width != state.Resources[i].Width)
            {
                const Status allocated =
                    CreateZeroedGraphBuffer(state.Device, resources[i].Width, candidate->Buffers[i]);
                if (IsAccepted(allocated) == false)
                {
                    return allocated;
                }
            }
            continue;
        }
        if (resources[i].Backing != i || resources[i].IsSurface == 1)
        {
            continue;
        }
        const rhi::TextureDescription description = MakeAttachmentDescription(resources[i]);
        const bool isExported = IsExportBacking(descriptions, i);
        Status allocated = Status::Ready;
        const bool isStorageTarget = IsRayStorageTarget({state.Passes.GetData(), state.Header.PassCount}, i);
        if (state.PoolOrNull != nullptr && isExported == false && isStorageTarget == false)
        {
            bool isReused = false;
            allocated = internal::RenderGraphPoolAccess::Acquire(*state.PoolOrNull,
                                                                 description,
                                                                 candidate->Textures[i],
                                                                 isReused);
            candidate->IsPooled[i] = IsAccepted(allocated);
            state.Allocation.ReusedAllocations += isReused == true ? 1 : 0;
            state.Allocation.CreatedAllocations += isReused == false && IsAccepted(allocated) == true ? 1 : 0;
        }
        else
        {
            allocated = isStorageTarget == true
                            ? CreateRayStorageTarget(state.Device,
                                                     description,
                                                     {state.Passes.GetData(), state.Header.PassCount},
                                                     i,
                                                     candidate->Textures[i])
                            : rhi::CreateTexture(state.Device, description, {}, candidate->Textures[i]);
            state.Allocation.CreatedAllocations += IsAccepted(allocated) == true ? 1 : 0;
        }
        if (IsAccepted(allocated) == false)
        {
            return allocated;
        }
        NameGraphTexture(state.Device, candidate->Textures[i], i);
    }
    state.Resizing.Swap(candidate);
    return Status::Pending;
}
bool RenderGraph::HasPendingResize() const noexcept
{
    return mState.Get() != nullptr && mState->Resizing.Get() != nullptr;
}
bool RenderGraph::GetResourceDescription(uint32 resource, format::Resource& outResource) const noexcept
{
    if (mState.Get() == nullptr || resource >= mState->Header.ResourceCount)
    {
        return false;
    }
    outResource = mState->Resources[resource];
    return true;
}
Status RenderGraph::GetPersistentBuffer(uint32 resource, rhi::BufferHandle& outBuffer, usize& outBytes) const noexcept
{
    if (mState.Get() == nullptr || resource >= mState->Header.ResourceCount)
    {
        return Status::InvalidDescription;
    }
    const State& state = *mState;
    if (state.Resources[resource].Kind != format::Aspect::Buffer)
    {
        return Status::Unsupported;
    }
    if (state.IsReady == false || state.Recording.IsOpen() == true || state.HasExternalRecording == true ||
        state.Pending.Get() != nullptr || state.PendingCamera.Get() != nullptr || state.Resizing.Get() != nullptr ||
        (state.Producer.IsNull() == false && rhi::GetStatus(state.Device, state.Producer) != Status::Ready))
    {
        return Status::NotReady;
    }
    const uint32 backing = state.Resources[resource].Backing;
    if (state.Model.Get() != nullptr)
    {
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            const uint32 modelResource = state.Passes[pass].Buffer0;
            if (modelResource != format::ABSENT && state.Resources[modelResource].Backing == backing)
            {
                if (state.Current.Get() == nullptr)
                {
                    return Status::NotReady;
                }
                rhi::BufferHandle packet;
                const Status ready = state.Current->Model.Workload.GetBuffer(LIGHT_TRANSFORMER_RESULT_BUFFER, packet);
                if (ready != Status::Ready)
                {
                    return ready;
                }
                outBuffer = packet;
                outBytes = state.Current->Model.PacketBytes;
                return Status::Ready;
            }
        }
    }
    const Status status = rhi::GetStatus(state.Device, state.Buffers[backing]);
    if (status != Status::Ready)
    {
        return status;
    }
    outBuffer = state.Buffers[backing];
    outBytes = state.Resources[backing].Width;
    return Status::Ready;
}
Status RenderGraph::Poll() noexcept
{
    const Status status = pollPreparation();
    if (mState.Get() != nullptr)
    {
        mState->LastFailureStage = IsRecordedFailure(status) == true ? mState->Step : RenderGraphFailureStage::None;
    }
    return status;
}
Status RenderGraph::pollPreparation() noexcept
{
    LUDUS_PROFILE_SCOPE(RenderGraphPoll);
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    state.Step = RenderGraphFailureStage::None;
    if (state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready || state.Recording.IsOpen() == true)
    {
        return admitted == Status::Ready ? Status::InvalidState : admitted;
    }
    state.Step = RenderGraphFailureStage::PipelinePreparation;
    for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
    {
        if (state.IsUsed[i] == false)
        {
            continue;
        }
        Status status = state.Contexts[i].Poll();
        if (status != Status::Ready)
        {
            return status;
        }
        if (i == static_cast<usize>(format::Technique::RayTracing))
        {
            if (state.HasRaySetup == false)
            {
                status = state.Contexts[i].EnableTriangleRayPipeline(
                    state.Programs.RayCompute,
                    state.Programs.RayImageVertex,
                    state.Programs.RayImageFragment,
                    {state.RayCpuBytes,
                     RENDER_GRAPH_RAY_GPU_BYTES,
                     1,
                     {state.StorageBuffers.GetData(), state.StorageBufferCount},
                     state.Programs.NativeRayStages.Artifact.HasNativeRayStages == true
                         ? &state.Programs.NativeRayStages
                         : nullptr,
                     state.Programs.RecordReaderMask != 0 ? &state.Programs.RecordReadCompute : nullptr,
                     {state.Programs.ProgramComputeArtifacts.GetData(),
                      state.Programs.ProgramComputeArtifacts.GetSize()},
                     state.Programs.ProgramComputeMask,
                     state.Programs.RecordReaderMask});
                if (IsAccepted(status) == false)
                {
                    return status;
                }
                state.HasRaySetup = true;
            }
            status = state.Contexts[i].PollGpuPreview();
            if (status != Status::Ready)
            {
                return status;
            }
            state.IsRecipePrepared[i] = true;
            continue;
        }
        if (state.HasViews[i] == false)
        {
            status = state.Contexts[i].initializeViews(
                state.Programs.CompositeVertex,
                state.Programs.CompositeFragment,
                state.UsesHdrAttachment[i] == true ? rhi::RasterTarget::Rgba16Float : rhi::RasterTarget::Rgba8Unorm);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            state.HasViews[i] = true;
        }
        status = state.Contexts[i].PollViews();
        if (status != Status::Ready)
        {
            return status;
        }
        // A forward ColorAndDepth recipe also needs its material program below.
        state.IsRecipePrepared[i] =
            i != static_cast<usize>(format::Technique::ColorAndDepth) || state.HasForwardProfile() == false;
    }
    if (state.HasForwardProfile() == true)
    {
        constexpr usize COLOR_CONTEXT = static_cast<usize>(format::Technique::ColorAndDepth);
        Renderer& context = state.Contexts[COLOR_CONTEXT];
        if (state.HasForwardLighting == false)
        {
            const Status status = context.InitializeLighting(state.Programs.LightingVertex,
                                                             state.Programs.LightingFragment,
                                                             state.Programs.LightingShadow);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            state.HasForwardLighting = true;
        }
        Status status = context.PollLighting();
        if (status != Status::Ready)
        {
            return status;
        }
        if (state.HasForwardProgram == false)
        {
            status = context.prewarmProgram(
                state.Programs.ForwardVertex,
                state.Programs.ForwardFragment,
                &state.Programs.ForwardShadow,
                state.ForwardProgram,
                state.Programs.HasClusteredForward == true ? &state.Programs.ForwardDepth : nullptr,
                state.Programs.HasClusteredDeferred == true ? &state.Programs.DeferredGBufferFragment : nullptr,
                HasShaderArtifact(state.Programs.DeferredOpaqueGBufferFragment) == true
                    ? &state.Programs.DeferredOpaqueGBufferFragment
                    : nullptr);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            state.HasForwardProgram = true;
        }
        status = context.GetStatus(state.ForwardProgram);
        if (status != Status::Ready)
        {
            return status;
        }
        const bool hasDeferredSurfaceCharts = HasShaderArtifact(state.Programs.DeferredSurfaceChartGBufferFragment);
        if (HasShaderArtifact(state.Programs.ForwardSurfaceChartFragment) == true || hasDeferredSurfaceCharts == true)
        {
            if (state.HasForwardSurfaceChartProgram == false)
            {
                // A deferred chart program differs from the ordinary one only in its G-buffer fragment, which also
                // draws opaque charted surfaces so the realtime opaque G-buffer never reads a chart.
                status = hasDeferredSurfaceCharts == true
                             ? context.prewarmProgram(
                                   state.Programs.ForwardVertex,
                                   state.Programs.ForwardFragment,
                                   &state.Programs.ForwardShadow,
                                   state.ForwardSurfaceChartProgram,
                                   state.Programs.HasClusteredForward == true ? &state.Programs.ForwardDepth : nullptr,
                                   &state.Programs.DeferredSurfaceChartGBufferFragment,
                                   nullptr)
                             : context.prewarmProgram(state.Programs.ForwardVertex,
                                                      state.Programs.ForwardSurfaceChartFragment,
                                                      &state.Programs.ForwardShadow,
                                                      state.ForwardSurfaceChartProgram);
                if (IsAccepted(status) == false)
                {
                    return status;
                }
                state.HasForwardSurfaceChartProgram = true;
            }
            status = context.GetStatus(state.ForwardSurfaceChartProgram);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        if (HasShaderArtifact(state.Programs.DeferredProbeGBufferFragment) == true)
        {
            if (state.HasForwardProbeProgram == false)
            {
                // Receivers share every stage with the ordinary program except the G-buffer fragment, which also
                // draws opaque receivers so the realtime opaque G-buffer never samples the probe volume.
                status = context.prewarmProgram(
                    state.Programs.ForwardVertex,
                    state.Programs.ForwardFragment,
                    &state.Programs.ForwardShadow,
                    state.ForwardProbeProgram,
                    state.Programs.HasClusteredForward == true ? &state.Programs.ForwardDepth : nullptr,
                    &state.Programs.DeferredProbeGBufferFragment,
                    nullptr);
                if (IsAccepted(status) == false)
                {
                    return status;
                }
                state.HasForwardProbeProgram = true;
            }
            status = context.GetStatus(state.ForwardProbeProgram);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        state.IsRecipePrepared[COLOR_CONTEXT] = true;
        if (state.HasForwardResources == false)
        {
            status = state.ForwardResources.Initialize(state.Device,
                                                       context,
                                                       state.ForwardProgram,
                                                       state.Programs.HasClusteredForward,
                                                       state.Programs.HasClusteredDeferred,
                                                       state.ForwardSurfaceChartProgram,
                                                       state.ForwardProbeProgram,
                                                       state.Programs.HasPointShadowFaceRefinement);
            if (status != Status::Ready)
            {
                return status;
            }
            state.HasForwardResources = true;
        }
    }
    for (usize i = 0; i < state.Header.ResourceCount; ++i)
    {
        if (state.Resources[i].Backing != i || state.Resources[i].IsSurface == 1)
        {
            continue;
        }
        const Status ready = state.Resources[i].Kind == format::Aspect::Buffer
                                 ? rhi::GetStatus(state.Device, state.Buffers[i])
                                 : rhi::GetStatus(state.Device, state.Textures[i]);
        if (ready != Status::Ready)
        {
            return ready;
        }
    }
    if (state.Programs.HasClusteredDeferred == true)
    {
        if (state.HasDeferredProgram == false)
        {
            const rhi::RasterShaderDescription& surface = state.Programs.DeferredAtmosphereLightingFragment;
            const Status status =
                state.DeferredProgram.Initialize(state.Device,
                                                 state.Programs.DeferredLightingVertex,
                                                 state.Programs.DeferredLightingFragment,
                                                 state.Programs.DeferredDepthCopyFragment,
                                                 HasShaderArtifact(surface) == true ? &surface : nullptr);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            state.HasDeferredProgram = true;
        }
        const Status status = state.DeferredProgram.Poll();
        if (status != Status::Ready)
        {
            return status;
        }
    }
    state.IsReady = true;
    state.Step = RenderGraphFailureStage::ScenePreparation;
    if (state.PendingCamera.Get() != nullptr)
    {
        return state.PollCameras();
    }
    if (state.Pending.Get() != nullptr)
    {
        const Status ready = state.PollScene(*state.Pending);
        if (ready == Status::Ready)
        {
            state.PublishResize();
            state.Current.Swap(state.Pending);
            state.Pending.Reset();
            if (state.Report.IsAccepted == true && state.Report.SceneRevision == state.Current->Revision)
            {
                state.Report.IsReady = true;
            }
            State::Scene& current = *state.Current;
            if (current.HasQueuedCameras == true)
            {
                current.HasQueuedCameras = false;
                const State::ExternalInputSet queuedInputs = current.QueuedExternalInputs;
                current.QueuedExternalInputs = {}; // The camera update owns them from here.
                return state.PrepareCameras({current.QueuedCameras.GetData(), current.QueuedCameraCount},
                                            current.QueuedRevision,
                                            current.QueuedFootprint,
                                            queuedInputs);
            }
        }
        else if (ready != Status::Pending)
        {
            const State::Scene& pending = *state.Pending;
            const bool isReported =
                state.Report.IsAccepted == true &&
                (state.Report.SceneRevision == pending.Revision ||
                 (pending.HasQueuedCameras == true && state.Report.SceneRevision == pending.QueuedRevision));
            if (isReported == true)
            {
                state.Report.IsReady = false;
            }
            if (isReported == true && state.Step == RenderGraphFailureStage::RayScene)
            {
                // The ray scene was refused after Update accepted it: Update reports the refusal for these inputs.
                state.Report.IsAccepted = false;
                state.RememberRefusedScene(pending, ready, true);
            }
            state.Pending.Reset();
            state.Resizing.Reset();
        }
        return ready;
    }
    return Status::Ready;
}
void RenderGraph::SetInputRetention(const RenderGraphInputRetention& retention) noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->InputRetention = retention;
    }
}
Status RenderGraph::Update(BorrowedView<const RenderGraphMesh> meshes,
                           BorrowedView<const RenderGraphItem> items,
                           BorrowedView<const ViewDescription> cameras,
                           uint64 sceneRevision,
                           RenderGraphCoveragePolicy policy,
                           RenderGraphReport& outReport,
                           const SceneShaderInputs* sceneInputsOrNull,
                           uint64 contentRevision,
                           const RenderGraphSceneRevisions& revisions) noexcept
{
    const Status status = updateScene(meshes,
                                      items,
                                      cameras,
                                      sceneRevision,
                                      policy,
                                      outReport,
                                      sceneInputsOrNull,
                                      contentRevision,
                                      revisions);
    if (mState.Get() != nullptr)
    {
        mState->LastFailureStage = IsRecordedFailure(status) == true ? mState->Step : RenderGraphFailureStage::None;
    }
    return status;
}
Status RenderGraph::updateScene(BorrowedView<const RenderGraphMesh> meshes,
                                BorrowedView<const RenderGraphItem> items,
                                BorrowedView<const ViewDescription> cameras,
                                uint64 sceneRevision,
                                RenderGraphCoveragePolicy policy,
                                RenderGraphReport& outReport,
                                const SceneShaderInputs* sceneInputsOrNull,
                                uint64 contentRevision,
                                const RenderGraphSceneRevisions& revisions) noexcept
{
    LUDUS_PROFILE_SCOPE(RenderGraphUpdate);
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    state.LastRejection = RenderGraphSceneRejection::None;
    state.Step = RenderGraphFailureStage::None;
    if (state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready || state.Recording.IsOpen() == true || state.IsReady == false)
    {
        return admitted != Status::Ready ? admitted : Status::NotReady;
    }
    // A capture graph traces one extraction: a replacement would record samples [0, N) again.
    if (state.Programs.HasRayPathCapture == true && (state.RayPathCapture.IsRequested() == false ||
                                                     state.Current.Get() != nullptr || state.Pending.Get() != nullptr))
    {
        return Status::InvalidState;
    }
    state.Step = RenderGraphFailureStage::ExternalInputs;
    for (uint32 input = 0; input < state.ExternalInputCount; ++input)
    {
        if (state.RequestedExternalInputs[input].Get() == nullptr)
        {
            return state.RejectExternalInput(RenderGraphExternalInputError::Missing, input, Status::InvalidDescription);
        }
        // SetExternalInput admits only Ready storage; a placeholder may still be in validation.
        const Status ready = rhi::GetStatus(state.Device, state.RequestedExternalInputs[input]->Buffer);
        if (ready != Status::Ready)
        {
            return state.RejectExternalInput(RenderGraphExternalInputError::NotReady,
                                             input,
                                             ready == Status::Pending ? Status::NotReady : ready);
        }
    }
    state.ExternalInputRejection = {};
    state.Step = RenderGraphFailureStage::ExtractionInputs;
    if (meshes.IsValid() == false || items.IsValid() == false || cameras.IsValid() == false ||
        meshes.GetSize() > format::MAX_MESHES || items.GetSize() > format::MAX_ITEMS ||
        cameras.GetSize() != state.Header.CameraCount || sceneRevision == 0 ||
        (policy != RenderGraphCoveragePolicy::RejectIncomplete && policy != RenderGraphCoveragePolicy::DiagnosticColor))
    {
        return Status::InvalidDescription;
    }
    state.Step = RenderGraphFailureStage::CameraValues;
    for (usize cameraIndex = 0; cameraIndex < cameras.GetSize(); ++cameraIndex)
    {
        const ViewDescription& camera = cameras[cameraIndex];
        if (math::IsFinite(camera.RasterExposureStops) == false ||
            math::Abs(camera.RasterExposureStops) > ViewDescription::MAXIMUM_RASTER_EXPOSURE_STOPS ||
            static_cast<uint32>(camera.LightingView) > DEFERRED_LIGHTING_VIEW_LAST ||
            static_cast<uint32>(camera.Exposure) > EXPOSURE_MODE_LAST ||
            (camera.Exposure == ExposureMode::Physical && ComputeExposureMultiplier(camera.ExposureValue100) == 0))
        {
            return Status::InvalidDescription;
        }
        // The conventional rewrite below needs a finite far plane, and graph overlays bound a finite frustum.
        if ((camera.Depth == DepthConvention::ReverseZ && camera.InfiniteFar == true) ||
            (camera.Depth != DepthConvention::Conventional && camera.Depth != DepthConvention::ReverseZ))
        {
            state.LastRejection = RenderGraphSceneRejection::CameraDepth;
            return Status::Unsupported;
        }
    }
    // Admit each camera in the convention every pass of this graph can draw and rebuild positions from. The
    // conventional rewrite is exact for a finite projection: reverse-Z depth z/w becomes (w - z)/w.
    const bool canUseReverseDepth = state.CanUseReverseDepth();
    // An Atmosphere is an optional World feature. Only the clustered deferred programs compose it in raster passes; a
    // ray kernel draws the sky and haze through World-feature tables when it calls their scene functions. Report
    // any enabled effects the graph omits before removing the Atmosphere from non-deferred raster inputs.
    WorldFeatureMask unrenderedWorldFeatures = 0;
    const bool hasWorldTables = state.Programs.HasAtmosphereSky == true || state.Programs.HasAerialPerspective == true;
    // The ray scene is shared by every ray pass, so its tables follow the first ray pass's camera.
    usize rayCameraIndex = 0;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program == format::Technique::RayTracing &&
            state.Passes[pass].Camera < cameras.GetSize())
        {
            rayCameraIndex = state.Passes[pass].Camera;
            break;
        }
    }
    const AtmosphereDescription rayAtmosphere =
        cameras.IsEmpty() == false ? cameras[rayCameraIndex].Atmosphere : AtmosphereDescription{};
    const math::Vector3 rayEyeWorld =
        cameras.IsEmpty() == false ? cameras[rayCameraIndex].CameraPosition : math::Vector3{};
    for (usize cameraIndex = 0; cameraIndex < cameras.GetSize(); ++cameraIndex)
    {
        ViewDescription& admittedCamera = state.AdmittedCameras[cameraIndex];
        admittedCamera = cameras[cameraIndex];
        if (IsValidRain(admittedCamera.Rain) == false)
        {
            return Status::InvalidDescription;
        }
        if (state.Programs.HasClusteredDeferred == false)
        {
            if (admittedCamera.Rain.Intensity > 0 || admittedCamera.Rain.Wetness > 0 ||
                admittedCamera.Rain.ReceiverWetness > 0 || admittedCamera.Rain.SnowCover > 0)
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::Rain);
            }
            admittedCamera.Rain = {};
        }
        if (admittedCamera.Atmosphere.IsEnabled == true)
        {
            if (renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::AtmosphereSky) ==
                WorldFeatureSupport::NotRendered)
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::AtmosphereSky);
            }
            if (admittedCamera.Atmosphere.ShouldLightScene == true &&
                renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::AerialPerspective) ==
                    WorldFeatureSupport::NotRendered)
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::AerialPerspective);
            }
            if (admittedCamera.Atmosphere.Aurora.IsEnabled == true &&
                admittedCamera.Atmosphere.Aurora.EmissionPerMetre != 0 &&
                renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::Aurora) ==
                    WorldFeatureSupport::NotRendered)
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::Aurora);
            }
            FogDescription& fog = admittedCamera.Atmosphere.Fog;
            if ((fog.HeightExtinctionPerMetre != 0 || fog.LocalExtinctionPerMetre != 0) &&
                (renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::Fog) ==
                     WorldFeatureSupport::NotRendered ||
                 admittedCamera.OrthographicCamera == true || admittedCamera.Atmosphere.ShouldLightScene == false ||
                 admittedCamera.Atmosphere.VoxelCloud.IsEnabled == true))
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::Fog);
                fog = {};
            }
            if (admittedCamera.Atmosphere.Clouds.IsEnabled == true &&
                renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::CloudLayer) ==
                    WorldFeatureSupport::NotRendered)
            {
                unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::CloudLayer);
            }
        }
        if (state.Programs.HasClusteredDeferred == false)
        {
            admittedCamera.Atmosphere = {};
        }
        if (admittedCamera.Depth == DepthConvention::ReverseZ && canUseReverseDepth == false)
        {
            for (math::Vector4& column : admittedCamera.WorldToClip.Columns)
            {
                column.Z = column.W - column.Z;
            }
            admittedCamera.Depth = DepthConvention::Conventional;
        }
    }
    const bool hasRayPasses = state.IsUsed[static_cast<usize>(format::Technique::RayTracing)];
    if (sceneInputsOrNull != nullptr && sceneInputsOrNull->Voxels.IsEmpty() == false && hasRayPasses == false &&
        state.RoleRules.IsReceiverExcluded(format::SceneClass::Voxel) == false)
    {
        unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::VoxelGrids);
    }
    if (sceneInputsOrNull != nullptr && sceneInputsOrNull->Fields.IsEmpty() == false && hasRayPasses == false &&
        state.RoleRules.IsReceiverExcluded(format::SceneClass::Field) == false)
    {
        unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::DistanceFields);
    }
    if (sceneInputsOrNull != nullptr && sceneInputsOrNull->AnalyticSurfaces.IsEmpty() == false &&
        hasRayPasses == false && state.RoleRules.IsReceiverExcluded(format::SceneClass::Analytic) == false)
    {
        unrenderedWorldFeatures |= GetWorldFeatureBit(WorldFeature::AnalyticSurfaces);
    }
    bool hasUnrenderedRasterWater = false;
    for (usize cameraIndex = 0; cameraIndex < cameras.GetSize(); ++cameraIndex)
    {
        const ViewDescription& camera = cameras[cameraIndex];
        const float32 thicknessMetres = camera.RasterClearGlassThicknessMetres;
        if (math::IsFinite(thicknessMetres) == false || thicknessMetres < 0 || thicknessMetres > 1)
        {
            return Status::InvalidDescription;
        }
        if (camera.ShouldRenderRasterWater == true &&
            (math::IsFinite(camera.RasterWaterRipplePhase) == false || camera.RasterWaterRipplePhase < 0 ||
             camera.RasterWaterRipplePhase > 1))
        {
            return Status::InvalidDescription;
        }
        const bool shouldRenderGlass =
            thicknessMetres > 0 && camera.LightingView != DeferredLightingView::IndirectDiffuse;
        if (shouldRenderGlass == false && camera.ShouldRenderRasterWater == false)
        {
            continue;
        }
        const bool canRenderTransmission =
            state.Programs.HasClusteredDeferred == true && state.Execution == RenderGraphExecution::Direct &&
            state.Header.PassCount == 1 && state.Passes[0].Program == format::Technique::ColorAndDepth &&
            state.Passes[0].ColorLoad == format::Load::Clear && state.Passes[0].DepthLoad == format::Load::Clear &&
            state.Passes[0].ColorStore == format::Store::Store && state.Passes[0].DepthStore == format::Store::Store &&
            camera.Atmosphere.IsEnabled == false && camera.LightingView == DeferredLightingView::Final &&
            internal::CanRenderClearGlass(state.Device) == true;
        if (camera.ShouldRenderRasterWater == true && camera.ShouldAllowOpaqueWaterFallback == true)
        {
            bool hasSkin = false;
            if (sceneInputsOrNull != nullptr && sceneInputsOrNull->Materials.IsValid() == true)
            {
                for (const SceneShaderMaterial& material : sceneInputsOrNull->Materials)
                {
                    if (material.Scattering.Model == content::scene_format::MaterialModel::Skin)
                    {
                        hasSkin = true;
                        break;
                    }
                }
            }
            if (canRenderTransmission == false || hasSkin == true)
            {
                state.AdmittedCameras[cameraIndex].ShouldRenderRasterWater = false;
                hasUnrenderedRasterWater = true;
            }
        }
        if (canRenderTransmission == false &&
            (shouldRenderGlass == true || state.AdmittedCameras[cameraIndex].ShouldRenderRasterWater == true))
        {
            state.LastRejection = RenderGraphSceneRejection::ClearGlassProfile;
            return Status::Unsupported;
        }
    }
    cameras = {state.AdmittedCameras.GetData(), cameras.GetSize()};
    state.Step = RenderGraphFailureStage::ExtractionInputs;
    const bool hasRevisions = revisions.Geometry != 0 && revisions.Instances != 0 && revisions.Materials != 0 &&
                              revisions.Lights != 0 && revisions.Environment != 0;
    if (hasRevisions == false && revisions != RenderGraphSceneRevisions{})
    {
        return Status::InvalidDescription;
    }
    // A changed Atmosphere changes the ray scene's sky, Sun and haze, so the scene is prepared again.
    internal::DirectionalNearFootprint footprint =
        state.Programs.HasDirectionalNearCascades == true && cameras.GetSize() == 1
            ? internal::GetDirectionalNearFootprint(cameras[0])
            : internal::DirectionalNearFootprint{};
    footprint.CanReserveTiles = state.Programs.HasDirectionalNearCascades;
    const bool canReuse =
        state.Current.Get() != nullptr && state.Current->CoveragePolicy == policy &&
        (hasRevisions == true ? state.Current->Revisions == revisions
                              : contentRevision != 0 && state.Current->ContentRevision == contentRevision) &&
        (hasWorldTables == false || internal::AreRayAtmospheresEqual(state.Current->RayAtmosphere, rayAtmosphere));
    bool hasDynamicProbes = false;
    for (const ViewDescription& camera : cameras)
    {
        if (camera.DiffuseBounce == ScreenSpaceDiffuse::DynamicProbes)
        {
            hasDynamicProbes = true;
            break;
        }
    }
    if (canReuse == true && state.Resizing.Get() == nullptr && state.Pending.Get() == nullptr)
    {
        // Camera-only updates can omit the item table. The probe builder expands only MeshToWorld.
        if (state.Current->HasFoliage == true && hasDynamicProbes == true)
        {
            state.LastRejection = RenderGraphSceneRejection::Foliage;
            return Status::Unsupported;
        }
        if (state.PendingCamera.Get() != nullptr)
        {
            return Status::NotReady;
        }
        state.LatestMembers = state.Current->Members;
        state.LatestRevision = sceneRevision;
        state.Step = RenderGraphFailureStage::ScenePreparation;
        const Status prepared = state.PrepareCameras(cameras, sceneRevision, footprint, state.RequestedExternalInputs);
        if (prepared != Status::IdentityExhausted || meshes.IsEmpty() == true)
        {
            if (IsAccepted(prepared) == true)
            {
                state.Report.SceneRevision = sceneRevision;
                state.Report.IsAccepted = true;
                state.Report.VisibilityItemCount = 0;
                state.Report.IsReady = false;
                state.Report.UnrenderedWorldFeatures = unrenderedWorldFeatures;
                state.Report.HasUnrenderedRasterWater = hasUnrenderedRasterWater;
            }
            outReport = state.Report;
            return prepared;
        }
    }
    // The ray launch extents of the resources this update prepares, which a refused scene was measured at.
    StaticArray<RayLaunchSize, format::MAX_PASSES> launchSizes{};
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program == format::Technique::RayTracing)
        {
            launchSizes[pass] =
                GetRayLaunchSize(state.Passes[pass],
                                 state.Resizing.Get() != nullptr ? state.Resizing->Resources : state.Resources);
        }
    }
    // A Pending scene of the same content and extents is still preparing; keep it rather than start over.
    if (state.Pending.Get() != nullptr && state.IsUsed[static_cast<usize>(format::Technique::RayTracing)] == true &&
        state.Pending->CoveragePolicy == policy &&
        (hasRevisions == true ? state.Pending->Revisions == revisions
                              : contentRevision != 0 && state.Pending->ContentRevision == contentRevision) &&
        (hasWorldTables == false || internal::AreRayAtmospheresEqual(state.Pending->RayAtmosphere, rayAtmosphere)))
    {
        bool isSameExtent = true;
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            isSameExtent = isSameExtent == true && state.Pending->LaunchSizes[pass].Width == launchSizes[pass].Width &&
                           state.Pending->LaunchSizes[pass].Height == launchSizes[pass].Height;
        }
        if (isSameExtent == true)
        {
            State::Scene& pending = *state.Pending;
            state.LatestMembers = pending.Members;
            state.LatestRevision = sceneRevision;
            pending.HasQueuedCameras = true;
            for (usize cameraIndex = 0; cameraIndex < cameras.GetSize(); ++cameraIndex)
            {
                pending.QueuedCameras[cameraIndex] = cameras[cameraIndex];
            }
            pending.QueuedCameraCount = cameras.GetSize();
            pending.QueuedRevision = sceneRevision;
            pending.QueuedFootprint = footprint;
            pending.QueuedExternalInputs = state.RequestedExternalInputs;
            state.Step = RenderGraphFailureStage::ScenePreparation;
            state.Report.SceneRevision = sceneRevision;
            state.Report.IsAccepted = true;
            state.Report.VisibilityItemCount = 0;
            state.Report.IsReady = false;
            state.Report.UnrenderedWorldFeatures = unrenderedWorldFeatures;
            state.Report.HasUnrenderedRasterWater = hasUnrenderedRasterWater;
            outReport = state.Report;
            return Status::Pending;
        }
    }
    for (State::RefusedScene& refused : state.RefusedScenes)
    {
        const bool isSameScene =
            refused.IsSet == true && refused.CoveragePolicy == policy &&
            (hasRevisions == true ? refused.Revisions == revisions
                                  : contentRevision != 0 && refused.ContentRevision == contentRevision) &&
            (hasWorldTables == false || internal::AreRayAtmospheresEqual(refused.RayAtmosphere, rayAtmosphere));
        if (isSameScene == false)
        {
            refused = {};
            continue;
        }
        bool isSameExtent = true;
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            isSameExtent = isSameExtent == true && refused.LaunchSizes[pass].Width == launchSizes[pass].Width &&
                           refused.LaunchSizes[pass].Height == launchSizes[pass].Height;
        }
        if (isSameExtent == true)
        {
            state.Step = RenderGraphFailureStage::RayScene;
            state.LatestMembers = refused.Members;
            state.LatestRevision = sceneRevision;
            state.Report = refused.Report;
            state.Report.SceneRevision = sceneRevision;
            outReport = state.Report;
            const Status result = refused.Result;
            if (refused.IsOnce == true)
            {
                refused = {};
            }
            return result;
        }
    }
    LUDUS_PROFILE_SCOPE(RenderGraphBuildScene);
    bool hasFoliage = false;
    state.Step = RenderGraphFailureStage::ItemValues;
    for (usize itemIndex = 0; itemIndex < items.GetSize(); ++itemIndex)
    {
        const RenderGraphItem& item = items[itemIndex];
        if (item.FoliageOrNull != nullptr)
        {
            hasFoliage = true;
            if (hasDynamicProbes == true || state.HasForwardProfile() == false || hasRayPasses == true ||
                state.HasVisibilityInputs == true ||
                renderer::GetWorldFeatureSupport(state.Programs, WorldFeature::Foliage) !=
                    WorldFeatureSupport::Supported)
            {
                state.LastRejection = RenderGraphSceneRejection::Foliage;
                return Status::Unsupported;
            }
        }
        if (item.SourceId == 0 || item.MeshIndex >= meshes.GetSize() || item.Uniforms.IsValid() == false)
        {
            return Status::InvalidDescription;
        }
        // Every drawn item supplies the complete logical table; an excluded item may omit it.
        const bool hasValues = item.Uniforms.IsEmpty() == false;
        if ((hasValues == true && item.Uniforms.GetSize() != state.Header.UniformValueCount) ||
            (hasValues == false && state.Header.UniformValueCount != 0 && item.IsIntentionallyExcluded == false))
        {
            return Status::InvalidDescription;
        }
        for (usize value = 0; value < item.Uniforms.GetSize(); ++value)
        {
            if (math::IsFinite(item.Uniforms[value]) == false)
            {
                return Status::InvalidDescription;
            }
        }
    }
    if (sceneInputsOrNull != nullptr && ArePendingMembersValid(sceneInputsOrNull->PendingMembers) == false)
    {
        return Status::InvalidDescription;
    }
    if (internal::TryMakeSceneMembers(meshes,
                                      items,
                                      sceneInputsOrNull,
                                      hasRevisions == true ? revisions.Geometry : 0,
                                      state.LatestMembers,
                                      state.LatestMembers) == false)
    {
        return Status::OutOfMemory;
    }
    state.LatestRevision = sceneRevision;
    // Classes the Scene excludes become per-item exclusions, separately for what the camera sees and for the scene the
    // ray passes share. A marked copy cannot outlive this call, so it is not offered to a retained preparation.
    const BorrowedView<const RenderGraphItem> submittedItems = items;
    BorrowedView<const RenderGraphItem> rayItems = items;
    if (internal::ApplySceneExclusions(state.RoleRules,
                                       internal::SceneExclusionScope::RayScene,
                                       submittedItems,
                                       state.RayItems,
                                       rayItems) == false ||
        internal::ApplySceneExclusions(state.RoleRules,
                                       internal::SceneExclusionScope::Raster,
                                       submittedItems,
                                       state.RasterItems,
                                       items) == false)
    {
        return Status::OutOfMemory;
    }
    state.CoverageCount = 0;
    state.Report = {};
    state.Report.SceneRevision = sceneRevision;
    // Draws retain their extraction indices across culling, exclusions and opaque/masked pass selection.
    // Check the original range before preparing meshes, uniform sets or the ray scene.
    if (state.HasVisibilityInputs == true && items.GetSize() > VISIBILITY_MAX_INSTANCE_COUNT)
    {
        state.LastRejection = RenderGraphSceneRejection::VisibilityCapacity;
        state.Report.VisibilityItemCount = static_cast<uint32>(items.GetSize());
        outReport = state.Report;
        return Status::CapacityExceeded;
    }
    state.Report.UnrenderedWorldFeatures = unrenderedWorldFeatures;
    state.Report.HasUnrenderedRasterWater = hasUnrenderedRasterWater;
    for (usize camera = 0; camera < cameras.GetSize(); ++camera)
    {
        for (usize role = 0; role < ROLE_COUNT; ++role)
        {
            usize routeCount = 0;
            for (usize pass = 0; pass < state.Header.PassCount; ++pass)
            {
                const format::Pass& operation = state.Passes[pass];
                routeCount += format::IsImageTechnique(operation.Program) == false && operation.Camera == camera &&
                                      ((role == 1 && operation.Program != format::Technique::RayTracing) ||
                                       (role == 0 && IsColorTechnique(operation.Program) == true))
                                  ? 1U
                                  : 0U;
            }
            if (routeCount == 0)
            {
                continue;
            }
            for (usize i = 0; i < items.GetSize(); ++i)
            {
                const RenderGraphItem& item = items[i];
                const RenderGraphMesh& mesh = meshes[item.MeshIndex];
                // Only routes of the item's own material family count; another family's route
                // is neither coverage nor a conflicting repetition.
                usize compatibleCount = 0;
                bool isRepeatedAllowed = true;
                for (usize pass = 0; pass < state.Header.PassCount; ++pass)
                {
                    const format::Pass& operation = state.Passes[pass];
                    if (operation.Camera == camera &&
                        ((role == 1 && operation.Program != format::Technique::RayTracing) ||
                         (role == 0 && IsColorTechnique(operation.Program) == true)) &&
                        IsCompatible(operation, item, mesh) == true)
                    {
                        ++compatibleCount;
                        isRepeatedAllowed =
                            isRepeatedAllowed == true && (operation.Program == format::Technique::RayTracing ||
                                                          operation.AllowsRepeatedCoverage == 1);
                    }
                }
                RenderGraphCoverageRecord record;
                record.SourceId = item.SourceId;
                record.Camera = static_cast<uint32>(camera);
                record.Role = role == 0 ? format::Aspect::Color : format::Aspect::Depth;
                bool hasDuplicate = false;
                for (usize other = 0; other < items.GetSize(); ++other)
                {
                    hasDuplicate = hasDuplicate == true || (other != i && items[other].SourceId == item.SourceId);
                }
                if (item.IsIntentionallyExcluded == true)
                {
                    record.Status = RenderGraphCoverage::IntentionallyExcluded;
                    ++state.Report.Excluded;
                }
                else if (hasDuplicate == true || (compatibleCount > 1 && isRepeatedAllowed == false))
                {
                    record.Status = RenderGraphCoverage::Conflicting;
                    record.Reason = RenderGraphReason::Duplicate;
                    ++state.Report.Conflicting;
                }
                else if (compatibleCount == 0)
                {
                    record.Status = RenderGraphCoverage::Unsupported;
                    record.Reason = mesh.Layout != RenderGraphLayout::Static ? RenderGraphReason::Layout
                                                                             : RenderGraphReason::Material;
                    record.HasDiagnosticRoute =
                        role == 0 && policy == RenderGraphCoveragePolicy::DiagnosticColor &&
                        state.HasDiagnosticContext() == true &&
                        (mesh.Layout == RenderGraphLayout::Static || mesh.HasDiagnosticBounds == true);
                    if (role == 0 && item.Coverage == RenderGraphMaterial::Transparent)
                    {
                        if (state.Report.UnsupportedTransparent == 0)
                        {
                            state.Report.TransparentSourceId = item.SourceId;
                            state.Report.TransparentCamera = record.Camera;
                        }
                        ++state.Report.UnsupportedTransparent;
                    }
                    ++state.Report.Unsupported;
                }
                else
                {
                    record.Status = RenderGraphCoverage::Covered;
                    ++state.Report.Covered;
                }
                state.Coverage[state.CoverageCount++] = record;
            }
        }
    }
    outReport = state.Report;
    if (state.Report.Conflicting != 0 ||
        (state.Report.Unsupported != 0 && policy == RenderGraphCoveragePolicy::RejectIncomplete))
    {
        state.LastRejection = RenderGraphSceneRejection::Coverage;
        return Status::Unsupported;
    }
    // A ray through an unserved surface would show the scene behind it, so reject before any dispatch unless the Scene
    // excludes the class from every role the rays use.
    const bool isAnalyticExcluded = state.RoleRules.IsRaySceneExcluded(format::SceneClass::Analytic);
    const bool isVoxelExcluded = state.RoleRules.IsRaySceneExcluded(format::SceneClass::Voxel);
    const bool isFieldExcluded = state.RoleRules.IsRaySceneExcluded(format::SceneClass::Field);
    if (sceneInputsOrNull != nullptr && hasRayPasses == true)
    {
        if (sceneInputsOrNull->AnalyticSurfaces.IsValid() == false || sceneInputsOrNull->Voxels.IsValid() == false ||
            sceneInputsOrNull->Fields.IsValid() == false)
        {
            return Status::InvalidDescription;
        }
        if (sceneInputsOrNull->Voxels.IsEmpty() == false && state.Programs.HasVoxelQueries == false &&
            isVoxelExcluded == false)
        {
            state.LastRejection = RenderGraphSceneRejection::VoxelProvider;
            state.Report.SceneDiagnostics.ErrorSourceId = sceneInputsOrNull->Voxels[0].SourceId;
            outReport = state.Report;
            return Status::Unsupported;
        }
        if (sceneInputsOrNull->AnalyticSurfaces.IsEmpty() == false && state.Programs.HasAnalyticQueries == false &&
            isAnalyticExcluded == false)
        {
            state.LastRejection = RenderGraphSceneRejection::AnalyticSurfaceProvider;
            state.Report.SceneDiagnostics.AnalyticError = AnalyticSurfaceError::MissingProvider;
            state.Report.SceneDiagnostics.ErrorSourceId = sceneInputsOrNull->AnalyticSurfaces[0].SourceId;
            outReport = state.Report;
            return Status::Unsupported;
        }
        if ((state.Programs.HasHalfPlaneQueries == false || state.Programs.HasPlanarMaskQueries == false ||
             state.Programs.HasContourQueries == false) &&
            isAnalyticExcluded == false)
        {
            for (const AnalyticSurface& surface : sceneInputsOrNull->AnalyticSurfaces)
            {
                if ((surface.Kind == AnalyticSurfaceKind::HalfPlane && state.Programs.HasHalfPlaneQueries == false) ||
                    (surface.Kind == AnalyticSurfaceKind::PlanarMask &&
                     (state.Programs.HasPlanarMaskQueries == false ||
                      (surface.Mask.SegmentCount != 0 && state.Programs.HasContourQueries == false))))
                {
                    state.LastRejection = RenderGraphSceneRejection::AnalyticSurfaceProvider;
                    state.Report.SceneDiagnostics.AnalyticError = AnalyticSurfaceError::StaleProvider;
                    state.Report.SceneDiagnostics.ErrorSourceId = surface.SourceId;
                    outReport = state.Report;
                    return Status::Unsupported;
                }
            }
        }
    }
    if (sceneInputsOrNull != nullptr && hasRayPasses == true && sceneInputsOrNull->Fields.IsEmpty() == false &&
        state.Programs.HasFieldQueries == false && isFieldExcluded == false)
    {
        state.LastRejection = RenderGraphSceneRejection::FieldProvider;
        state.Report.SceneDiagnostics.FieldError = BoundedFieldError::MissingProvider;
        state.Report.SceneDiagnostics.ErrorSourceId = sceneInputsOrNull->Fields[0].SourceId;
        outReport = state.Report;
        return Status::Unsupported;
    }
    // Neither an older lit program nor a ray scene can blend terrain layers, so reject instead of drawing another
    // surface. Passes that read no materials are unaffected.
    bool isTerrainRejected = state.HasForwardProfile() == true && state.Programs.HasTerrainLayers == false;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        isTerrainRejected =
            isTerrainRejected == true || (state.Passes[pass].Program == format::Technique::RayTracing &&
                                          (state.Passes[pass].SceneData & format::SCENE_DATA_MATERIALS) != 0);
    }
    if (sceneInputsOrNull != nullptr && isTerrainRejected == true)
    {
        for (usize index = 0; index < sceneInputsOrNull->Materials.GetSize(); ++index)
        {
            if (sceneInputsOrNull->Materials[index].TerrainControl.Bytes != nullptr)
            {
                state.LastRejection = RenderGraphSceneRejection::TerrainLayers;
                state.Report.SceneDiagnostics.ErrorMaterial = static_cast<uint32>(index);
                outReport = state.Report;
                return Status::Unsupported;
            }
        }
    }
    State::Scene* allocationOrNull = new (std::nothrow) State::Scene;
    core::UniquePtr<State::Scene> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->OwnerOrNull = &state;
    candidate->MeshCount = meshes.GetSize();
    candidate->Revision = sceneRevision;
    candidate->Members = state.LatestMembers;
    candidate->ContentRevision = contentRevision;
    candidate->HasFoliage = hasFoliage;
    candidate->Revisions = revisions;
    candidate->RayAtmosphere = rayAtmosphere;
    candidate->CoveragePolicy = policy;
    candidate->LaunchSizes = launchSizes;
    candidate->Inputs = state.RequestedInputs;
    candidate->ExternalInputs = state.RequestedExternalInputs;
    for (usize camera = 0; camera < cameras.GetSize(); ++camera)
    {
        candidate->Cameras[camera] = cameras[camera];
        candidate->Cameras[camera].OverlayToClip = cameras[camera].WorldToClip;
    }
    // Other materials or draws may need fewer attachments than the current G-buffers keep.
    if (hasRevisions == true && state.Current.Get() != nullptr &&
        state.Current->Revisions.Materials == revisions.Materials &&
        state.Current->Revisions.Instances == revisions.Instances)
    {
        state.ShareDeferredTargets(*candidate);
    }
    const auto drawsItem = [&state](const RenderGraphItem& item, const RenderGraphMesh& mesh) noexcept {
        bool isDrawn = false;
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            isDrawn = isDrawn == true || IsCompatible(state.Passes[pass], item, mesh) == true;
        }
        return isDrawn;
    };
    const auto hasColorRoute = [&state](const RenderGraphItem& item,
                                        const RenderGraphMesh& mesh,
                                        uint32 camera) noexcept {
        bool hasRoute = false;
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            const format::Pass& operation = state.Passes[pass];
            hasRoute = hasRoute == true || (operation.Camera == camera && IsColorTechnique(operation.Program) == true &&
                                            IsCompatible(operation, item, mesh) == true);
        }
        return hasRoute;
    };
    const bool hasDiagnostic =
        policy == RenderGraphCoveragePolicy::DiagnosticColor && state.HasDiagnosticContext() == true;
    state.Step = RenderGraphFailureStage::SceneResources;
    if (state.HasForwardProfile() == true)
    {
        if (sceneInputsOrNull != nullptr)
        {
            if (sceneInputsOrNull->Materials.IsValid() == false ||
                sceneInputsOrNull->Materials.GetSize() > format::MAX_ITEMS)
            {
                return Status::InvalidDescription;
            }
        }
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            // An upscale pass reads a finished image, as Initialize admits.
            if (format::IsImageTechnique(state.Passes[pass].Program) == true)
            {
                continue;
            }
            if ((state.Passes[pass].Program != format::Technique::ColorAndDepth &&
                 (state.Programs.HasClusteredForward == false ||
                  state.Passes[pass].Program != format::Technique::DepthOnly)) ||
                state.Passes[pass].SceneData != format::SCENE_DATA_ALL)
            {
                return Status::Unsupported;
            }
        }
        RenderGraphSceneDescription source;
        source.Meshes = meshes;
        source.Items = items;
        source.Inputs = sceneInputsOrNull != nullptr ? *sceneInputsOrNull : SceneShaderInputs{};
        source.HasMaterialInterface = sceneInputsOrNull != nullptr;
        source.SourceGeneration = sceneRevision;
        // Unchanged caster inputs allow a replacement to retain submitted visibility. The resource owner
        // separately checks normalized light values that participate in shadow allocation.
        internal::ForwardSceneReuse reuse;
        if (hasRevisions == true && state.Current.Get() != nullptr && state.Current->CoveragePolicy == policy)
        {
            if (state.Current->Revisions.Geometry != revisions.Geometry)
            {
                // Animated meshes produce new byte identities continuously. Keep the published scene's pins
                // for exact reuse and retire older versions before they consume the device's resource slots.
                state.ForwardResources.EvictIdleMeshes();
            }
            RenderGraphSceneRevisions previous = state.Current->Revisions;
            previous.Lights = revisions.Lights;
            reuse.CanReuseGeometry = previous == revisions;
            previous.Environment = revisions.Environment;
            if (previous == revisions)
            {
                reuse.MatchingCastersOrNull = state.Current->ForwardGeneration.Get();
            }
            if (state.Current->Revisions != RenderGraphSceneRevisions{})
            {
                reuse.PreviousOrNull = state.Current->ForwardGeneration.Get();
                reuse.CanReuseEnvironment = state.Current->Revisions.Environment == revisions.Environment;
            }
        }
        const Status prepared = state.ForwardResources.Prepare(source,
                                                               state.LatestMembers->MeshBounds.AsView(),
                                                               candidate->ForwardGeneration,
                                                               footprint,
                                                               reuse);
        if (IsAccepted(prepared) == false)
        {
            return prepared;
        }
        if (hasDynamicProbes == true)
        {
            const Status probes = candidate->Probes.Prepare(state.Device, source);
            if (IsAccepted(probes) == false)
            {
                return probes;
            }
        }
    }
    state.Step = RenderGraphFailureStage::Meshes;
    for (usize meshIndex = 0; state.HasForwardProfile() == false && meshIndex < meshes.GetSize(); ++meshIndex)
    {
        const RenderGraphMesh& mesh = meshes[meshIndex];
        bool isRequired = false;
        for (usize itemIndex = 0; itemIndex < items.GetSize(); ++itemIndex)
        {
            const RenderGraphItem& item = items[itemIndex];
            const bool isDiagnostic =
                hasDiagnostic == true && (mesh.Layout == RenderGraphLayout::Static || mesh.HasDiagnosticBounds == true);
            isRequired = isRequired == true || (item.MeshIndex == meshIndex && item.IsIntentionallyExcluded == false &&
                                                (drawsItem(item, mesh) == true || isDiagnostic == true));
        }
        if (isRequired == false)
        {
            continue;
        }

        StaticArray<math::Vector3, BOX_CORNER_COUNT> corners{};
        const StaticArray<uint32, BOX_INDEX_COUNT> indices{{0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
                                                            2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5}};
        MeshDescription description = mesh.Geometry;
        if (mesh.Layout != RenderGraphLayout::Static)
        {
            if (mesh.HasDiagnosticBounds == false || hasDiagnostic == false)
            {
                continue;
            }
            if (math::IsFinite(mesh.BoundsMesh) == false || mesh.BoundsMesh.Min.X > mesh.BoundsMesh.Max.X ||
                mesh.BoundsMesh.Min.Y > mesh.BoundsMesh.Max.Y || mesh.BoundsMesh.Min.Z > mesh.BoundsMesh.Max.Z)
            {
                return Status::InvalidDescription;
            }
            for (usize corner = 0; corner < BOX_CORNER_COUNT; ++corner)
            {
                corners[corner] = {(corner & 1) == 0 ? mesh.BoundsMesh.Min.X : mesh.BoundsMesh.Max.X,
                                   (corner & 2) == 0 ? mesh.BoundsMesh.Min.Y : mesh.BoundsMesh.Max.Y,
                                   (corner & 4) == 0 ? mesh.BoundsMesh.Min.Z : mesh.BoundsMesh.Max.Z};
            }
            description = {};
            description.Positions = corners.GetData();
            description.VertexCount = corners.GetSize();
            description.Indices = indices.GetData();
            description.IndexCount = indices.GetSize();
        }
        candidate->HasMeshes[meshIndex] = true;
        for (usize context = 0; context < format::TECHNIQUE_COUNT; ++context)
        {
            if (state.IsUsed[context] == false || context == static_cast<usize>(format::Technique::RayTracing))
            {
                continue;
            }
            const Status created =
                state.Contexts[context].CreateMesh(description, candidate->Meshes[context][meshIndex]);
            if (IsAccepted(created) == false)
            {
                return created;
            }
        }
    }
    state.Step = RenderGraphFailureStage::SceneResources;
    // Pack and deduplicate per-draw values for every bound technique. Each distinct value
    // set becomes one immutable uniform set; equal values share it and stay instanced.
    for (usize context = 0; context < format::TECHNIQUE_COUNT; ++context)
    {
        StaticArray<usize, format::MAX_ITEMS>& itemSets = candidate->ItemSets[context];
        for (usize itemIndex = 0; itemIndex < items.GetSize(); ++itemIndex)
        {
            itemSets[itemIndex] = NO_SET;
        }
        if (state.IsUsed[context] == false || state.IsBound[context] == false)
        {
            continue;
        }
        const format::Technique technique = static_cast<format::Technique>(context);
        // All passes sharing a context have the same family and blend state, checked at initialization.
        const format::Pass* routeOrNull = nullptr;
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            if (state.Passes[pass].Program == technique)
            {
                routeOrNull = &state.Passes[pass];
                break;
            }
        }
        if (routeOrNull == nullptr)
        {
            continue;
        }
        for (usize itemIndex = 0; itemIndex < items.GetSize(); ++itemIndex)
        {
            const RenderGraphItem& item = items[itemIndex];
            if (item.IsIntentionallyExcluded == true ||
                IsCompatible(*routeOrNull, item, meshes[item.MeshIndex]) == false)
            {
                continue;
            }
            const usize size = state.PackUniforms(technique, item.Uniforms);
            usize& count = candidate->UniformSetCounts[context];
            usize match = NO_SET;
            for (usize set = 0; set < count && match == NO_SET; ++set)
            {
                bool isEqual = true;
                for (usize byte = 0; byte < size && isEqual == true; ++byte)
                {
                    isEqual = state.Packed[set][byte] == state.Candidate[byte];
                }
                match = isEqual == true ? set : NO_SET;
            }
            if (match == NO_SET && count == format::MAX_UNIFORM_SETS)
            {
                // Finish counting this technique's unmatched items so the report says how many need a repair.
                if (state.Report.UniformSetExcessItems == 0)
                {
                    state.Report.UniformSetSourceId = item.SourceId;
                    state.Report.UniformSetTechnique = technique;
                }
                ++state.Report.UniformSetExcessItems;
                continue;
            }
            if (match == NO_SET)
            {
                const Status created = state.Contexts[context].CreateUniformSet({state.Candidate.GetData(), size},
                                                                                candidate->UniformSets[context][count]);
                if (IsAccepted(created) == false)
                {
                    return created;
                }
                for (usize byte = 0; byte < size; ++byte)
                {
                    state.Packed[count][byte] = state.Candidate[byte];
                }
                match = count++;
            }
            itemSets[itemIndex] = match;
        }
        if (state.Report.UniformSetExcessItems != 0)
        {
            state.LastRejection = RenderGraphSceneRejection::UniformSets;
            outReport = state.Report;
            return Status::CapacityExceeded;
        }
    }
    for (usize pass = 0; state.HasForwardProfile() == false && pass < state.Header.PassCount; ++pass)
    {
        const format::Pass& operation = state.Passes[pass];
        const usize context = static_cast<usize>(operation.Program);
        for (usize itemIndex = 0; itemIndex < items.GetSize(); ++itemIndex)
        {
            const RenderGraphItem& item = items[itemIndex];
            const RenderGraphMesh& mesh = meshes[item.MeshIndex];
            if (item.IsIntentionallyExcluded == true)
            {
                continue;
            }
            const bool isCompatible = IsCompatible(operation, item, mesh);
            const bool isDiagnostic = isCompatible == false && hasDiagnostic == true &&
                                      operation.Program == format::Technique::ColorAndDepth &&
                                      candidate->HasMeshes[item.MeshIndex] == true &&
                                      hasColorRoute(item, mesh, operation.Camera) == false;
            if (isCompatible == false && isDiagnostic == false)
            {
                continue;
            }
            SceneItem drawing;
            drawing.SourceId = item.SourceId;
            drawing.SortLayer = item.SortLayer;
            drawing.DrawIndex = item.MeshIndex;
            drawing.InstanceIndex = static_cast<uint32>(itemIndex);
            drawing.Geometry = candidate->Meshes[context][item.MeshIndex];
            drawing.Transform = item.MeshToWorld;
            drawing.Material = item.Material;
            if (candidate->ItemSets[context][itemIndex] != NO_SET)
            {
                drawing.Uniforms = candidate->UniformSets[context][candidate->ItemSets[context][itemIndex]];
            }
            if (isCompatible == false)
            {
                // Existing authored flat color is runtime data, not a new shader.
                // Overlay pipeline is prewarmed and cannot establish required depth.
                drawing.Material.Color = {1, 0, 1, 1};
                drawing.Pass = Layer::Overlay;
                // OverlayToClip is the extracted camera matrix in this graph
                // profile, so world-space diagnostic geometry follows navigation.
            }
            if (candidate->Items[pass].TryAdd(drawing) == false)
            {
                return Status::OutOfMemory;
            }
        }
    }
    state.ClassifyPasses(*candidate);
    const StaticArray<format::Resource, format::MAX_RESOURCES>& preparingResources =
        state.Resizing.Get() != nullptr ? state.Resizing->Resources : state.Resources;
    RenderGraphSceneDescription rayScene{meshes,
                                         rayItems,
                                         sceneInputsOrNull != nullptr && state.Programs.HasSceneShaderInterface == true
                                             ? *sceneInputsOrNull
                                             : SceneShaderInputs{},
                                         state.Programs.HasSceneShaderInterface,
                                         policy == RenderGraphCoveragePolicy::DiagnosticColor,
                                         &state.Report.SceneDiagnostics,
                                         sceneRevision};
    rayScene.InputRetentionOrNull = rayItems.GetDataOrNull() == submittedItems.GetDataOrNull() &&
                                            state.InputRetention.RetainOrNull != nullptr &&
                                            state.InputRetention.ReleaseOrNull != nullptr
                                        ? &state.InputRetention
                                        : nullptr;
    state.Step = RenderGraphFailureStage::WorldTables;
    if (hasWorldTables == true)
    {
        const Status resolved = state.WorldTables.Resolve(rayAtmosphere,
                                                          rayEyeWorld,
                                                          state.Programs.HasAtmosphereSky,
                                                          state.Programs.HasAerialPerspective,
                                                          rayScene.Inputs);
        if (resolved != Status::Ready)
        {
            outReport = state.Report;
            return resolved;
        }
        rayScene.Inputs = state.WorldTables.GetInputs();
        rayScene.AtmosphereSkyTable = state.WorldTables.GetSkyTable();
        rayScene.AerialPerspectiveTable = state.WorldTables.GetAerialPerspectiveTable();
    }
    // A detector measures the whole scene. Without a class that has members its field would be another scene's, so it
    // stays unmeasured and its records Unwritten.
    if ((isAnalyticExcluded == true && rayScene.Inputs.AnalyticSurfaces.IsEmpty() == false) ||
        (isVoxelExcluded == true && rayScene.Inputs.Voxels.IsEmpty() == false) ||
        (isFieldExcluded == true && rayScene.Inputs.Fields.IsEmpty() == false))
    {
        rayScene.Inputs.DetectorOrNull = nullptr;
    }
    if (isAnalyticExcluded == true)
    {
        rayScene.Inputs.AnalyticSurfaces = {};
    }
    if (isVoxelExcluded == true)
    {
        rayScene.Inputs.Voxels = {};
    }
    if (isFieldExcluded == true)
    {
        rayScene.Inputs.Fields = {};
    }
    state.Step = RenderGraphFailureStage::LightTransformer;
    if (state.Model.Get() != nullptr)
    {
        for (usize pass = 0; pass < state.Header.PassCount; ++pass)
        {
            if (state.Passes[pass].Program == format::Technique::RayTracing &&
                state.Model->GetRequiredPacketBytes() > preparingResources[state.Passes[pass].Buffer0].Width)
            {
                state.Report.Model.Issue = LightTransformerPreparationIssue::EmbeddingCapacity;
                state.Report.Model.RequiredPacketBytes = state.Model->GetRequiredPacketBytes();
                state.Report.Model.EmbeddingBufferBytes = preparingResources[state.Passes[pass].Buffer0].Width;
                outReport = state.Report;
                return Status::CapacityExceeded;
            }
        }
        const Status encoded = state.Model->Prepare(rayScene, state.Device, candidate->Model, state.Report.Model);
        if (encoded != Status::Ready)
        {
            outReport = state.Report;
            return encoded;
        }
    }
    state.Step = RenderGraphFailureStage::RayScene;
    ++state.RaySceneBuilds;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program != format::Technique::RayTracing)
        {
            continue;
        }
        const format::Pass operation = state.ResolvePass(pass, candidate->Inputs);
        rayScene.SceneData = operation.SceneData;
        StaticArray<GpuPreviewGraphBuffer, format::MAX_RAY_BUFFERS> buffers{};
        const StaticArray<uint32, format::MAX_RAY_BUFFERS> indices{{operation.Buffer0, operation.Buffer1}};
        for (usize slot = 0; slot < indices.GetSize(); ++slot)
        {
            if (indices[slot] != format::ABSENT)
            {
                const uint32 index = indices[slot];
                const rhi::BufferHandle buffer =
                    state.Resizing.Get() != nullptr && state.Resizing->Buffers[index] != rhi::BufferHandle{}
                        ? state.Resizing->Buffers[index]
                        : state.Buffers[index];
                buffers[slot] = {buffer, preparingResources[index].Width};
                if (slot == 0 && state.Model.Get() != nullptr)
                {
                    rhi::BufferHandle packet;
                    const Status modelBuffer =
                        candidate->Model.Workload.GetBuffer(LIGHT_TRANSFORMER_RESULT_BUFFER, packet);
                    if (modelBuffer != Status::Ready)
                    {
                        return modelBuffer;
                    }
                    buffers[slot] = {packet, candidate->Model.PacketBytes};
                }
            }
        }
        // Ray passes reading the same scene data of this update share the first one's uploaded
        // scene, so a graph stores and charges each distinct packed scene once, not once per pass.
        GpuPreview sceneSource{};
        bool hasSceneSource = false;
        for (usize earlier = 0; earlier < pass && hasSceneSource == false; ++earlier)
        {
            if (state.Passes[earlier].Program == format::Technique::RayTracing &&
                candidate->HasViews[earlier] == true && state.Passes[earlier].SceneData == operation.SceneData)
            {
                sceneSource = candidate->RayPasses[earlier].GetJob();
                hasSceneSource = true;
            }
        }
        GpuPreviewGraphInvocation invocation{
            operation.RayProgram,
            state.Programs.HasPersistentRayBuffers == true
                ? BorrowedView<const GpuPreviewGraphBuffer>{buffers.GetData(), buffers.GetSize()}
                : BorrowedView<const GpuPreviewGraphBuffer>{},
            operation.AccumulationSamples,
            operation.ToneMappingExposure,
            operation.DenoisingQuality,
            state.RayPathCapture.GetBuffer(),
            operation.Traversal == format::RayTraversal::HardwarePipeline,
            hasSceneSource == true ? &sceneSource : nullptr};
        invocation.ToneMappingCurve = GetToneCurve(operation);
        invocation.WorkItemCount = operation.WorkItemCount;
        invocation.ExternalInputs = state.GetExternalInputStorage(operation, candidate->ExternalInputs);
        invocation.IsRecordReadCompute = invocation.HasNativeRayInvocation == false &&
                                         (state.Programs.RecordReaderMask & (uint32{1} << operation.RayProgram)) != 0;
        const StaticArray<rhi::TextureHandle, format::MAX_RESOURCES>& textures =
            state.Resizing.Get() != nullptr ? state.Resizing->Textures : state.Textures;
        if (format::UsesStorageTexture(operation) == true)
        {
            invocation.StorageTexture = textures[operation.Color];
        }
        BindRayShaderTextures(operation, textures, invocation);
        invocation.HasExplicitImageLaunch = operation.Color != format::ABSENT && operation.ImageLaunchWidth != 0 &&
                                            format::UsesStorageTexture(operation) == false;
        const bool isBufferDispatch = operation.WorkItemCount != 0;
        const RayLaunchSize launch = GetRayLaunchSize(operation, preparingResources);
        const Status created = candidate->RayPasses[pass].Initialize(
            state.GetContext(operation.Program),
            {},
            isBufferDispatch == true ? ViewDescription{} : cameras[operation.Camera],
            launch.Width,
            launch.Height,
            &rayScene,
            &invocation);
        if (IsAccepted(created) == false)
        {
            state.RememberRefusedScene(*candidate, created, false);
            outReport = state.Report;
            return created;
        }
        candidate->HasViews[pass] = true;
    }
    state.Step = RenderGraphFailureStage::ScenePreparation;
    const Status prepared = state.PollScene(*candidate);
    if (IsAccepted(prepared) == false)
    {
        if (state.Step == RenderGraphFailureStage::RayScene)
        {
            // A ray scene the worker already refused: report it like a refusal found while starting the passes.
            state.RememberRefusedScene(*candidate, prepared, false);
            outReport = state.Report;
        }
        return prepared;
    }
    state.PendingCamera.Reset();
    state.Report.IsAccepted = true;
    state.Report.IsReady = prepared == Status::Ready;
    if (prepared == Status::Ready)
    {
        state.PublishResize();
        state.Current.Swap(candidate);
        state.Pending.Reset();
    }
    else
    {
        state.Pending.Swap(candidate);
    }
    outReport = state.Report;
    return prepared;
}
RenderGraphAllocationReport RenderGraph::GetAllocationReport() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    RenderGraphAllocationReport report = mState->Allocation;
    const State::Scene* currentOrNull = mState->Current.Get();
    for (const State::Scene* sceneOrNull : {currentOrNull, static_cast<const State::Scene*>(mState->Pending.Get())})
    {
        if (sceneOrNull == nullptr)
        {
            continue;
        }
        // Count G-buffers that a pending scene shares with the current one once.
        const auto isShared = [currentOrNull, sceneOrNull](usize pass) noexcept {
            return sceneOrNull != currentOrNull && currentOrNull != nullptr &&
                   sceneOrNull->DeferredTargets[pass].Get() == currentOrNull->DeferredTargets[pass].Get();
        };
        bool hasOwnTargets = false;
        for (usize pass = 0; pass < sceneOrNull->DeferredTargets.GetSize(); ++pass)
        {
            hasOwnTargets = hasOwnTargets == true ||
                            (sceneOrNull->DeferredTargets[pass].Get() != nullptr && isShared(pass) == false);
        }
        if (sceneOrNull->DeferredAttachmentBytes != 0 && hasOwnTargets == true)
        {
            report.DeferredAllocations += DEFERRED_TARGET_COUNT;
            report.DeferredAttachmentBytes += sceneOrNull->DeferredAttachmentBytes;
        }
        for (usize pass = 0; pass < sceneOrNull->DeferredTargets.GetSize(); ++pass)
        {
            const SharedPtr<internal::RenderGraphDeferredTargets>& targets = sceneOrNull->DeferredTargets[pass];
            if (isShared(pass) == true)
            {
                continue;
            }
            const uint64 glassBytes = targets.Get() != nullptr ? targets->GetClearGlassAttachmentBytes() : 0;
            if (glassBytes != 0)
            {
                ++report.ClearGlassAllocations;
                report.ClearGlassAttachmentBytes += glassBytes;
            }
            const uint64 filterBytes = targets.Get() != nullptr ? targets->GetAntialiasingAttachmentBytes() : 0;
            if (filterBytes != 0)
            {
                ++report.AntialiasingAllocations;
                report.AntialiasingAttachmentBytes += filterBytes;
            }
            const uint64 skinBytes = targets.Get() != nullptr ? targets->GetSkinAttachmentBytes() : 0;
            if (skinBytes != 0)
            {
                report.DeferredSkinAllocations += internal::DEFERRED_SKIN_TARGET_COUNT;
                report.DeferredSkinAttachmentBytes += skinBytes;
            }
            if (targets.Get() != nullptr)
            {
                report.ScreenSpaceGiAttachmentBytes += targets->GetScreenSpaceGiAttachmentBytes();
            }
            const uint64 skyBytes = targets.Get() != nullptr ? targets->GetSkyVisibilityAttachmentBytes() : 0;
            if (skyBytes != 0)
            {
                report.DeferredSkyVisibilityAllocations += 2;
                report.DeferredSkyVisibilityAttachmentBytes += skyBytes;
            }
        }
    }
    return report;
}
RenderGraphAtmosphereEnvironmentReport RenderGraph::GetAtmosphereEnvironmentReport() const noexcept
{
    if (mState.Get() == nullptr || mState->HasDeferredProgram == false)
    {
        return {};
    }
    const internal::AtmosphereEnvironmentCounters& counters =
        mState->DeferredProgram.GetAtmosphereEnvironmentCounters();
    return
    {
        .LiveGenerations = counters.LiveGenerations,
        .PeakGenerations = counters.PeakGenerations,
        .LiveBytes = counters.LiveGenerations * internal::ATMOSPHERE_ENVIRONMENT_BYTES,
        .PeakBytes = counters.PeakGenerations * internal::ATMOSPHERE_ENVIRONMENT_BYTES,
        .Hits = counters.Hits,
        .Builds = counters.Builds,
        .Draws = counters.Draws,
        .Retirements = counters.Retirements,
        .Failures = counters.Failures,
    };
}
namespace
{
/// Handles enumerated per Renderer call; covers its stage variants or one material program.
constexpr usize RENDERER_PIPELINE_CAPACITY = 16;
/// Renderer calls one technique row makes: the context's stage variants plus each material program.
constexpr usize RECIPE_RENDERER_CALLS = 1 + FORWARD_MATERIAL_PROGRAM_COUNT;
/// Pipelines one technique row can enumerate.
constexpr usize RECIPE_PIPELINE_CAPACITY = RENDERER_PIPELINE_CAPACITY * RECIPE_RENDERER_CALLS;
} // namespace
Status RenderGraph::GetPipelineReport(RenderGraphPipelineReport& outReport) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::NotReady;
    }
    const State& state = *mState;
    RenderGraphPipelineReport report;
    const Status device = rhi::GetPipelinePreparationReport(state.Device, report.Device);
    if (device != Status::Ready)
    {
        return device;
    }
    report.Target = state.Target;
    for (const internal::RenderGraphUpscaleProgram& program : state.UpscalePrograms)
    {
        rhi::PipelinePreparation preparation;
        if (program.HasRequest() == false ||
            rhi::GetPipelinePreparation(state.Device, program.GetRequest(), preparation) != Status::Ready)
        {
            continue;
        }
        ++report.Upscale.Requests;
        report.Upscale.SharedRequests += preparation.IsShared == true ? 1 : 0;
        if (preparation.IsReady == true)
        {
            ++report.Upscale.ReadyRequests;
            report.Upscale.PrewarmSeconds += preparation.PreparationSeconds;
            report.Upscale.QueueSeconds += preparation.QueueSeconds;
        }
    }
    for (usize i = 0; i < format::TECHNIQUE_COUNT; ++i)
    {
        if (state.IsUsed[i] == false)
        {
            continue;
        }
        StaticArray<rhi::RasterPipelineHandle, RECIPE_PIPELINE_CAPACITY> pipelines{};
        usize count = state.Contexts[i].getStagePipelines({pipelines.GetData(), RENDERER_PIPELINE_CAPACITY});
        if (i == static_cast<usize>(format::Technique::ColorAndDepth) && state.HasForwardProfile() == true)
        {
            const Renderer& context = state.Contexts[i];
            count += context.getProgramPipelines(state.ForwardProgram,
                                                 {pipelines.GetData() + count, RENDERER_PIPELINE_CAPACITY});
            // The forward profile has at most a chart program; the deferred profile may have chart and probe programs.
            count += context.getProgramPipelines(state.ForwardSurfaceChartProgram,
                                                 {pipelines.GetData() + count, RENDERER_PIPELINE_CAPACITY});
            count += context.getProgramPipelines(state.ForwardProbeProgram,
                                                 {pipelines.GetData() + count, RENDERER_PIPELINE_CAPACITY});
        }
        RenderGraphPipelineRecipe& row = report.Recipes[report.RecipeCount++];
        row.Recipe.Technique = static_cast<format::Technique>(i);
        row.Recipe.Target = state.Target;
        row.HasRecipeKey = state.HasRecipeKey[i];
        if (row.HasRecipeKey == true)
        {
            row.Recipe.Key = state.RecipeKeys[i].Key;
        }
        row.FirstUseMisses = state.RecipeMisses[i];
        for (usize pipeline = 0; pipeline < count; ++pipeline)
        {
            rhi::PipelinePreparation preparation;
            // Null handles name variants not created yet; they are not native pipelines.
            if (rhi::GetPipelinePreparation(state.Device, pipelines[pipeline], preparation) != Status::Ready)
            {
                continue;
            }
            ++row.NativePipelines;
            row.ReadyPipelines += preparation.IsReady == true ? 1 : 0;
            row.DrawnPipelines += preparation.HasBeenDrawn == true ? 1 : 0;
            row.FirstUseMisses += preparation.HasFirstUseMiss == true ? 1 : 0;
            row.PrewarmSeconds += preparation.PreparationSeconds;
            row.QueueSeconds += preparation.QueueSeconds;
        }
    }
    outReport = report;
    return Status::Ready;
}
bool RenderGraph::CanUseReverseDepth() const noexcept
{
    return mState.Get() != nullptr && mState->CanUseReverseDepth() == true;
}
bool RenderGraph::GetSceneParticipation(
    SceneExtraction extraction,
    uint64 sourceId,
    StaticArray<SceneParticipationRecord, format::SCENE_ROLE_COUNT>& outRecords) const noexcept
{
    const State::SceneMembersView view =
        mState.Get() != nullptr ? mState->GetMembers(extraction) : State::SceneMembersView{};
    if (view.TableOrNull == nullptr)
    {
        return false;
    }
    for (const internal::SceneMember& member : view.TableOrNull->Members)
    {
        if (member.SourceId != sourceId)
        {
            continue;
        }
        for (usize role = 0; role < format::SCENE_ROLE_COUNT; ++role)
        {
            outRecords[role] = internal::GetMemberParticipation(mState->RoleRules,
                                                                member,
                                                                static_cast<format::SceneRole>(role),
                                                                view.Cameras);
            SceneParticipationRecord& record = outRecords[role];
            if (record.Role == format::SceneRole::Receiver && record.Status == SceneParticipation::Covered &&
                record.Pass < mState->Header.PassCount && mState->Current.Get() != nullptr &&
                mState->Current->Members.Get() == view.TableOrNull && mState->Current->Revision == view.Revision)
            {
                record.Preparation = mState->Current->Preparations[record.Pass];
            }
        }
        return true;
    }
    return false;
}
SceneParticipationReport RenderGraph::GetSceneParticipationReport(SceneExtraction extraction) const noexcept
{
    const State::SceneMembersView view =
        mState.Get() != nullptr ? mState->GetMembers(extraction) : State::SceneMembersView{};
    if (view.TableOrNull == nullptr)
    {
        return {};
    }
    SceneParticipationReport report =
        internal::MakeParticipationReport(mState->RoleRules, *view.TableOrNull, view.Cameras, mState->Header.PassCount);
    report.SceneRevision = view.Revision;
    // The latest update shares its table with the drawing scene until its content changes.
    if (mState->Current.Get() != nullptr && mState->Current->Members.Get() == view.TableOrNull)
    {
        const bool isDrawing = mState->Current->Revision == view.Revision;
        report.SubmissionNanoseconds = isDrawing == true ? mState->Current->SubmissionNanoseconds : 0;
        for (usize pass = 0; pass < mState->Header.PassCount; ++pass)
        {
            if (isDrawing == true)
            {
                report.Passes[pass].Preparation = mState->Current->Preparations[pass];
            }
            report.Passes[pass].Activity = mState->Current->Activities[pass];
            report.Passes[pass].Decision = mState->Current->RecordedDecisions[pass];
            report.SkippedPasses += report.Passes[pass].Activity == ScenePassActivity::SkippedEmpty ? 1U : 0U;
        }
    }
    return report;
}
BorrowedView<const RenderGraphCoverageRecord> RenderGraph::GetCoverage() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    return {mState->Coverage.GetData(), mState->CoverageCount};
}
RenderGraphSceneRejection RenderGraph::GetLastRejection() const noexcept
{
    return mState.Get() != nullptr ? mState->LastRejection : RenderGraphSceneRejection::None;
}
RenderGraphFailureStage RenderGraph::GetLastFailureStage() const noexcept
{
    return mState.Get() != nullptr ? mState->LastFailureStage : RenderGraphFailureStage::None;
}
WorldFeatureSupport RenderGraph::GetWorldFeatureSupport(WorldFeature feature) const noexcept
{
    if (mState.Get() == nullptr || mState->IsReady == false)
    {
        return WorldFeatureSupport::NotRendered;
    }
    // The program flags do not describe the plan's passes, which Update checks for a stand as well.
    if (feature == WorldFeature::Foliage &&
        (mState->HasForwardProfile() == false || mState->HasVisibilityInputs == true ||
         mState->IsUsed[static_cast<usize>(format::Technique::RayTracing)] == true))
    {
        return WorldFeatureSupport::NotRendered;
    }
    return renderer::GetWorldFeatureSupport(mState->Programs, feature);
}
RenderGraphReport RenderGraph::GetReport() const noexcept
{
    RenderGraphReport report = mState.Get() == nullptr ? RenderGraphReport{} : mState->Report;
    if (mState.Get() != nullptr)
    {
        report.Resources = mState->ForwardResources.GetReport();
        if (mState->Current.Get() != nullptr && mState->Current->ForwardGeneration.Get() != nullptr)
        {
            mState->Current->ForwardGeneration->DescribeDrawableShadows(report.Resources);
            report.PendingMeshLightShadowFaces = mState->Current->ForwardGeneration->GetPendingMeshLightShadowFaces();
            report.Resources.SurfaceChartDraws = mState->Current->ForwardGeneration->GetSurfaceChartDrawCount();
            report.Resources.ProbeReceiverDraws = mState->Current->ForwardGeneration->GetProbeReceiverDrawCount();
        }
    }
    return report;
}
bool RenderGraph::HasPendingShadowMaps() const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr ||
        mState->Current->ForwardGeneration.Get() == nullptr)
    {
        return false;
    }
    const internal::DeferredShadowAtlas* atlasOrNull = mState->Current->ForwardGeneration->GetShadowAtlasOrNull();
    return atlasOrNull != nullptr && internal::HasDrawableShadowMaps(*atlasOrNull);
}
SkyVisibilityReport RenderGraph::GetSkyVisibilityReport() const noexcept
{
    SkyVisibilityReport report;
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr ||
        mState->Current->ForwardGeneration.Get() == nullptr)
    {
        return report;
    }
    const internal::DeferredShadowAtlas* atlasOrNull = mState->Current->ForwardGeneration->GetShadowAtlasOrNull();
    if (atlasOrNull == nullptr || atlasOrNull->SkyCount == 0)
    {
        return report;
    }
    const uint32 drawn = atlasOrNull->Submitted.DrawnDirectional;
    const uint32 lightMaps = atlasOrNull->DirectionalCount + atlasOrNull->NearCount;
    const uint32 skyMaps = drawn - math::Min(drawn, lightMaps);
    report.WholeWorldMaps = math::Min(skyMaps, atlasOrNull->SkyCount);
    report.LocalMaps = skyMaps - report.WholeWorldMaps;
    if (report.WholeWorldMaps != 0)
    {
        report.FinestSubmittedLevel =
            report.LocalMaps != 0 ? SkyVisibilityLevel::Local : SkyVisibilityLevel::WholeWorld;
    }
    report.Revision = atlasOrNull->SkyRevision;
    report.AnchorWorld = atlasOrNull->SkyAnchorWorld;
    report.HasBudgetFallback = atlasOrNull->HasLocalSkyBudgetFallback;
    const ShadowRegion& coarse = atlasOrNull->Directional[lightMaps];
    const math::Vector4 row = math::Transpose(coarse.WorldToClip).Columns[0];
    report.CoarseMetresPerTexel =
        2 / (math::Length(math::Vector3{row.X, row.Y, row.Z}) * static_cast<float32>(coarse.Interior.Width));
    if (atlasOrNull->LocalSkyCount != 0)
    {
        report.LocalMetresPerTexel =
            2 * static_cast<float32>(SKY_VISIBILITY_LOCAL_RADIUS_METRES) / static_cast<float32>(coarse.Interior.Width);
    }
    return report;
}
DeferredLightingSource RenderGraph::GetDrawableLightingSource(uint32 resource) const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr || resource >= mState->Header.ResourceCount)
    {
        return DeferredLightingSource::None;
    }
    const State& state = *mState;
    uint32 output = resource;
    for (usize count = state.Header.PassCount; count > 0; --count)
    {
        const format::Pass& pass = state.Passes[count - 1];
        const uint32 color = pass.Color;
        if (color < state.Header.ResourceCount && state.Resources[color].Backing == state.Resources[output].Backing)
        {
            if (format::IsImageTechnique(pass.Program) == true && pass.SourceColor < state.Header.ResourceCount)
            {
                // An upscale only resamples an earlier pass's image. That pass chose the lighting shader.
                output = pass.SourceColor;
                continue;
            }
            const internal::RenderGraphDeferredPass* passOrNull = state.Current->DeferredPasses[count - 1].Get();
            return passOrNull == nullptr ? DeferredLightingSource::None : passOrNull->GetLightingSource();
        }
    }
    return DeferredLightingSource::None;
}
bool RenderGraph::HasDrawableScreenSpaceDiffuse() const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr)
    {
        return false;
    }
    for (const core::UniquePtr<internal::RenderGraphDeferredPass>& pass : mState->Current->DeferredPasses)
    {
        if (pass.Get() != nullptr && pass->ShouldDrawScreenSpaceGi() == true)
        {
            return true;
        }
    }
    return false;
}
bool RenderGraph::HasDrawableDynamicDiffuse() const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr)
    {
        return false;
    }
    for (const core::UniquePtr<internal::RenderGraphDeferredPass>& pass : mState->Current->DeferredPasses)
    {
        if (pass.Get() != nullptr && pass->ShouldDrawDynamicGi() == true)
        {
            return true;
        }
    }
    return false;
}
uint64 RenderGraph::GetDrawableSceneRevision() const noexcept
{
    return mState.Get() == nullptr || mState->Current.Get() == nullptr ? 0 : mState->Current->Revision;
}
bool RenderGraph::HasOpenFrame() const noexcept
{
    return mState.Get() != nullptr && mState->Recording.IsOpen() == true;
}
bool RenderGraph::HasPendingSamples() const noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr || mState->HasRaySetup == false)
    {
        return false;
    }
    const State& state = *mState;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        const format::Pass& operation = state.Passes[pass];
        if (operation.WorkItemCount != 0)
        {
            continue;
        }
        bool hasLaterWriter = false;
        for (usize next = pass + 1; next < state.Header.PassCount; ++next)
        {
            hasLaterWriter = hasLaterWriter == true || (state.Passes[next].Program == format::Technique::RayTracing &&
                                                        state.Passes[next].Color == operation.Color);
        }
        const uint32 limit = state.ResolvePass(pass, state.Current->Inputs).AccumulationSamples;
        if (hasLaterWriter == false && operation.Program == format::Technique::RayTracing &&
            (limit == 0 || state.Current->SubmittedRaySamples < limit))
        {
            return true;
        }
    }
    return false;
}
uint64 RenderGraph::GetOutputSceneRevision() const noexcept
{
    if (mState.Get() == nullptr || mState->HasValidOutput == false || mState->Producer.IsNull() == true ||
        rhi::GetStatus(mState->Device, mState->Producer) != Status::Ready)
    {
        return 0;
    }
    return mState->OutputRevision;
}
Status RenderGraph::PrepareEncoding() noexcept
{
    if (mState.Get() == nullptr || mState->Current.Get() == nullptr || mState->IsReady == false)
    {
        return Status::NotReady;
    }
    State& state = *mState;
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready || state.HasExternalRecording == true)
    {
        return admitted == Status::Ready ? Status::InvalidState : admitted;
    }
    if (state.Producer.IsNull() == false)
    {
        const Status completed = rhi::GetStatus(state.Device, state.Producer);
        if (completed != Status::Ready)
        {
            return completed == Status::Pending ? Status::NotReady : completed;
        }
    }
    if (state.Execution != RenderGraphExecution::Direct && state.Current->IsRasterGraphPrepared == false)
    {
        const Status lowered = state.PrepareRasterGraph();
        if (lowered != Status::Ready)
        {
            return lowered;
        }
    }
    if (state.Current->IsRayGraphPrepared == true)
    {
        return Status::Ready;
    }
    StaticArray<GpuPreview, format::MAX_RAY_PASSES> jobs{};
    StaticArray<rhi::TextureHandle, format::MAX_RAY_PASSES> targets{};
    usize count = 0;
    VisibilityRasterPass visibility;
    const VisibilityRasterPass* visibilityOrNull = nullptr;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program != format::Technique::RayTracing)
        {
            continue;
        }
        const format::Pass& operation = state.Passes[pass];
        // The raster producers precede the first pass; later passes share their image.
        if (operation.Visibility != format::ABSENT && visibilityOrNull == nullptr)
        {
            const format::Pass& producer = state.Passes[pass - 1];
            visibility.ProducerOrNull = &state.GetContext(producer.Program);
            visibility.View = state.Current->Views[pass - 1];
            visibility.Attachment.Color = state.Textures[operation.Visibility];
            visibility.Attachment.ColorLoad = static_cast<rhi::RasterLoad>(producer.ColorLoad);
            visibility.Attachment.ColorStore = static_cast<rhi::RasterStore>(producer.ColorStore);
            visibility.Attachment.DepthLoad = static_cast<rhi::RasterLoad>(producer.DepthLoad);
            visibility.Attachment.DepthStore = static_cast<rhi::RasterStore>(producer.DepthStore);
            if (CountVisibilityProducers({state.Passes.GetData(), state.Header.PassCount}, pass) ==
                MAX_VISIBILITY_PRODUCERS)
            {
                // A Load producer adds its family's items to the pair the earlier Clear producer wrote.
                const usize base = pass - MAX_VISIBILITY_PRODUCERS;
                visibility.BaseProducerOrNull = &state.GetContext(state.Passes[base].Program);
                visibility.BaseView = state.Current->Views[base];
            }
            visibilityOrNull = &visibility;
        }
        // Every pass dispatches the same band in each frame, from a uniform copy prepared for that band.
        const Status tile = state.Current->RayPasses[pass].PrepareTile(state.GetNextRayTile(), visibilityOrNull);
        if (tile != Status::Ready)
        {
            return tile == Status::Pending ? Status::NotReady : tile;
        }
        jobs[count] = state.Current->RayPasses[pass].GetJob();
        targets[count++] = operation.Color == format::ABSENT ? rhi::TextureHandle{} : state.Textures[operation.Color];
    }
    if (count != 0)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(state.Device, state.Current->RayGraph));
        const Status prepared =
            state.Contexts[static_cast<usize>(format::Technique::RayTracing)].prepareGpuPreviewGraphSequence(
                {jobs.GetData(), count},
                {targets.GetData(), count},
                state.GetNextRayTile(),
                state.Current->RayGraph,
                visibilityOrNull,
                state.Model.Get() != nullptr && state.Current->HasEncodedModel == false ? &state.Current->Model.Workload
                                                                                        : nullptr);
        if (prepared != Status::Ready)
        {
            return prepared;
        }
        state.Current->IsRayGraphPrepared = true;
    }
    return Status::Ready;
}
Status RenderGraph::Render(rhi::SurfaceHandle surface,
                           uint32 surfaceWidth,
                           uint32 surfaceHeight,
                           rhi::SubmissionToken& outCompletion) noexcept
{
    LUDUS_PROFILE_SCOPE(RenderGraphRender);
    if (mState.Get() == nullptr || outCompletion.IsNull() == false)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (state.HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    if (state.Recording.IsOpen() == true)
    {
        return state.FinishFrame(outCompletion);
    }
    const Status admitted = CheckDevice(state.Device);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    if (state.IsReady == false || state.Current.Get() == nullptr)
    {
        state.NoteRecipeMisses();
        return Status::NotReady;
    }
    if (state.Producer.IsNull() == false)
    {
        const Status completed = rhi::GetStatus(state.Device, state.Producer);
        if (completed != Status::Ready)
        {
            return completed == Status::Pending ? Status::NotReady : completed;
        }
    }
    for (usize resource = 0; resource < state.Header.ResourceCount; ++resource)
    {
        const format::Resource& description = state.Resources[resource];
        if (description.IsSurface == 1 && (description.Width != surfaceWidth || description.Height != surfaceHeight))
        {
            return Status::NotReady;
        }
    }
    const bool shouldMeasure =
        state.Header.CameraCount != 0 && state.Current->Cameras[0].ShouldMeasurePreparation == true;
    const uint64 start = shouldMeasure == true ? time::NowTicks() : 0;
    const Status prepared = PrepareEncoding();
    if (prepared != Status::Ready)
    {
        return prepared;
    }
    const Status started = state.Recording.Begin(surface);
    if (started != Status::Ready)
    {
        return started;
    }
    state.Recording.Record(state.EncodePasses(surface));
    const Status submitted = state.FinishFrame(outCompletion);
    if (shouldMeasure == true)
    {
        state.Current->SubmissionNanoseconds = IsAccepted(submitted) == true ? time::NowTicks() - start : 0;
    }
    return submitted;
}
Status RenderGraph::Encode(rhi::SurfaceHandle surface) noexcept
{
    if (mState.Get() == nullptr || mState->Recording.IsOpen() == true || mState->HasExternalRecording == true)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    rhi::DeviceInfo information;
    const rhi::DeviceStatus owner = rhi::GetDeviceInfo(state.Device, information);
    if (owner != rhi::DeviceStatus::Ready)
    {
        return rhi::ToRasterStatus(owner);
    }
    if (information.FrameOpen == false)
    {
        return Status::InvalidState;
    }
    if (state.IsReady == false || state.Current.Get() == nullptr)
    {
        state.NoteRecipeMisses();
        return Status::NotReady;
    }
    if (state.Producer.IsNull() == false)
    {
        const Status completed = rhi::GetStatus(state.Device, state.Producer);
        if (completed != Status::Ready)
        {
            return completed == Status::Pending ? Status::NotReady : completed;
        }
    }
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        if (state.Passes[pass].Program == format::Technique::RayTracing && state.Current->IsRayGraphPrepared == false)
        {
            return Status::NotReady;
        }
    }
    if (state.Execution != RenderGraphExecution::Direct && state.Current->IsRasterGraphPrepared == false)
    {
        return Status::NotReady;
    }
    const Status encoded = state.EncodePasses(surface);
    state.HasExternalRecording = state.HasAttemptedDraw;
    if (state.HasExternalRecording == true)
    {
        state.HasValidOutput = false;
        state.OutputRevision = 0;
    }
    return encoded;
}
bool RenderGraph::HasUnconfirmedEncoding() const noexcept
{
    return mState.Get() != nullptr && mState->HasExternalRecording == true;
}
Status RenderGraph::ConfirmSubmission(rhi::SubmissionToken completion) noexcept
{
    if (mState.Get() == nullptr || mState->HasExternalRecording == false)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    const Status owner = CheckDevice(state.Device);
    if (owner != Status::Ready && owner != Status::DeviceLost)
    {
        return owner;
    }
    if (owner == Status::Ready && completion.IsNull() == false)
    {
        const Status submitted = rhi::GetStatus(state.Device, completion);
        if (submitted != Status::Ready && submitted != Status::Pending && submitted != Status::Failed)
        {
            return submitted;
        }
        state.Producer = completion;
        state.HasValidOutput = state.RecordingStatus == Status::Ready && submitted != Status::Failed;
        state.OutputRevision = state.HasValidOutput == true ? state.RecordingRevision : 0;
        if (state.HasValidOutput == true)
        {
            state.CommitShadowRecording();
            state.CountRayFrame();
        }
        state.HasExternalRecording = false;
        return state.RecordingStatus == Status::Ready ? submitted : state.RecordingStatus;
    }
    state.HasValidOutput = false;
    state.OutputRevision = 0;
    state.HasExternalRecording = false;
    return owner == Status::DeviceLost ? owner : Status::Failed;
}
Status RenderGraph::GetExportAllocation(uint32 resource,
                                        rhi::TextureHandle& outTexture,
                                        rhi::TextureAspect& outAspect) const noexcept
{
    if (mState.Get() == nullptr || resource >= mState->Header.ResourceCount ||
        mState->Resources[resource].IsExported == 0)
    {
        return Status::InvalidDescription;
    }
    const State& state = *mState;
    if (state.IsReady == false)
    {
        return Status::NotReady;
    }
    const rhi::TextureHandle texture = state.Textures[state.Resources[resource].Backing];
    const Status ready = rhi::GetStatus(state.Device, texture);
    if (ready != Status::Ready)
    {
        return ready == Status::Pending ? Status::NotReady : ready;
    }
    outTexture = texture;
    outAspect =
        state.Resources[resource].Kind == format::Aspect::Color ? rhi::TextureAspect::Color : rhi::TextureAspect::Depth;
    return Status::Ready;
}
Status
RenderGraph::GetExport(uint32 resource, rhi::TextureHandle& outTexture, rhi::TextureAspect& outAspect) const noexcept
{
    if (mState.Get() == nullptr || resource >= mState->Header.ResourceCount)
    {
        return Status::InvalidDescription;
    }
    const State& state = *mState;
    if (state.Resources[resource].IsExported == 0)
    {
        return Status::InvalidDescription;
    }
    if (state.HasValidOutput == false || state.Producer.IsNull() == true ||
        rhi::GetStatus(state.Device, state.Producer) != Status::Ready)
    {
        return Status::NotReady;
    }
    outTexture = state.Textures[state.Resources[resource].Backing];
    outAspect =
        state.Resources[resource].Kind == format::Aspect::Color ? rhi::TextureAspect::Color : rhi::TextureAspect::Depth;
    return Status::Ready;
}
Status RenderGraph::GetResourceAllocation(uint32 resource,
                                          rhi::TextureHandle& outTexture,
                                          rhi::TextureAspect& outAspect) const noexcept
{
    if (mState.Get() == nullptr || resource >= mState->Header.ResourceCount)
    {
        return Status::InvalidDescription;
    }
    const State& state = *mState;
    const format::Resource& logical = state.Resources[resource];
    if (logical.Kind == format::Aspect::Buffer || logical.IsSurface == 1 ||
        state.Resources[logical.Backing].IsSurface == 1)
    {
        return Status::Unsupported;
    }
    if (state.HasValidOutput == false || state.Producer.IsNull() == true ||
        rhi::GetStatus(state.Device, state.Producer) != Status::Ready)
    {
        return Status::NotReady;
    }
    outTexture = state.Textures[logical.Backing];
    outAspect = logical.Kind == format::Aspect::Color ? rhi::TextureAspect::Color : rhi::TextureAspect::Depth;
    return Status::Ready;
}
#if defined(LUDUS_RENDERER_TEST_READBACK)
void internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(usize bytes) noexcept
{
    nextRayCpuBytesForTesting = bytes;
}
uint64 internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(const RenderGraph& graph) noexcept
{
    return graph.mState.Get() != nullptr ? graph.mState->RaySceneBuilds : 0;
}
Status internal::RenderGraphRayPass::GetGraphAccumulationForTesting(RenderGraph& inoutGraph,
                                                                    uint32 pass,
                                                                    rhi::BufferHandle& outBuffer) noexcept
{
    if (inoutGraph.mState.Get() == nullptr || inoutGraph.mState->Current.Get() == nullptr)
    {
        return Status::NotReady;
    }
    RenderGraph::State& state = *inoutGraph.mState;
    if (pass >= state.Header.PassCount || state.Passes[pass].Program != format::Technique::RayTracing)
    {
        return Status::InvalidDescription;
    }
    return GetAccumulationForTesting(state.Contexts[static_cast<usize>(format::Technique::RayTracing)],
                                     state.Current->RayPasses[pass].GetJob(),
                                     outBuffer);
}
#endif
} // namespace ludus::graphics::renderer
