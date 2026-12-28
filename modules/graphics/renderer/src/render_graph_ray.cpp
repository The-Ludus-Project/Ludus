#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "../shaders/renderer_gpu_preview_layout.h"
#include "internal/render_graph_ray.h"

#include <ludus/foundation/containers/static_array.hpp>

// Thanks to the Slang project, "Supported Compilation Targets", Metal target,
// https://shader-slang.org/slang/user-guide/targets: the graph links authored
// ray functions into the portable compute target with an explicit resource ABI.
namespace ludus::graphics::renderer
{
namespace
{
template <foundation::usize BINDING_COUNT>
constexpr foundation::StaticArray<rhi::RasterBinding, BINDING_COUNT - 1>
MakeSoftwareRayBindings(const foundation::StaticArray<rhi::RasterBinding, BINDING_COUNT>& bindings) noexcept
{
    // Every element uses RasterBinding's valid Visibility::Both default member initializer.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    foundation::StaticArray<rhi::RasterBinding, BINDING_COUNT - 1> result{};
    foundation::usize destination = 0;
    for (const rhi::RasterBinding& binding : bindings)
    {
        if (binding.Kind != rhi::RasterBindingKind::RayScene)
        {
            result[destination++] = binding;
        }
    }
    return result;
}
} // namespace
void SetRenderGraphRayInterface(rhi::RasterShaderDescription& inoutDescription,
                                rhi::ShaderStage stage,
                                bool hasPersistentBuffers,
                                bool hasVisibilityBuffer,
                                bool hasNativeRayQueries) noexcept
{
    using namespace foundation;
    constexpr usize COMPUTE_BINDING_COUNT = LUDUS_GPU_PREVIEW_BINDING_COUNT;
    constexpr usize IMAGE_INPUT_COUNT = 1;
    constexpr usize IMAGE_BINDING_COUNT = 2;
    constexpr usize PARAMETERS_BYTES = LUDUS_GPU_PREVIEW_PARAMETERS_BYTES;
    constexpr usize VECTOR_BYTES = LUDUS_GPU_PREVIEW_VECTOR_BYTES;
    constexpr uint32 WORKGROUP_WIDTH = LUDUS_GPU_PREVIEW_GROUP_WIDTH;
    static constexpr StaticArray<rhi::RasterBinding, COMPUTE_BINDING_COUNT> COMPUTE_BINDINGS{
        {
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Compute, PARAMETERS_BYTES},
            {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
            {2, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, VECTOR_BYTES},
            {3, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, VECTOR_BYTES},
            {4, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
            {LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING, rhi::RasterBindingKind::RayScene, rhi::RasterVisibility::Compute, 0},
        },
    };
    static constexpr StaticArray<rhi::RasterBinding, IMAGE_BINDING_COUNT> IMAGE_BINDINGS{
        {
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, VECTOR_BYTES},
            {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Fragment, VECTOR_BYTES},
        },
    };
    static constexpr StaticArray<rhi::RasterShaderInput, IMAGE_INPUT_COUNT> IMAGE_INPUTS{
        {
            {0, rhi::RasterVertexFormat::Float2},
        },
    };
    static constexpr StaticArray<rhi::RasterBinding, LUDUS_GRAPH_VISIBILITY_BINDING_COUNT> VISIBILITY_BINDINGS{{
        COMPUTE_BINDINGS[0],
        COMPUTE_BINDINGS[1],
        COMPUTE_BINDINGS[2],
        COMPUTE_BINDINGS[3],
        COMPUTE_BINDINGS[4],
        COMPUTE_BINDINGS[5],
        {LUDUS_GRAPH_VISIBILITY_BINDING, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Compute, 0},
        {LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING,
         rhi::RasterBindingKind::TextureDepth2D,
         rhi::RasterVisibility::Compute,
         0},
    }};
    static constexpr StaticArray<rhi::RasterBinding, LUDUS_GRAPH_COMPUTE_BINDING_COUNT> PERSISTENT_BINDINGS{
        {{0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Compute, PARAMETERS_BYTES},
         {1, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
         {2, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, VECTOR_BYTES},
         {3, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, VECTOR_BYTES},
         {4, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
         {LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING, rhi::RasterBindingKind::RayScene, rhi::RasterVisibility::Compute, 0},
         {LUDUS_GRAPH_BUFFER0_BINDING,
          rhi::RasterBindingKind::StorageReadWrite,
          rhi::RasterVisibility::Compute,
          VECTOR_BYTES},
         {LUDUS_GRAPH_BUFFER1_BINDING,
          rhi::RasterBindingKind::StorageReadWrite,
          rhi::RasterVisibility::Compute,
          VECTOR_BYTES}}};
    static constexpr StaticArray<rhi::RasterBinding,
                                 LUDUS_GRAPH_COMPUTE_BINDING_COUNT + LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT>
        PERSISTENT_VISIBILITY_BINDINGS{{PERSISTENT_BINDINGS[0],
                                        PERSISTENT_BINDINGS[1],
                                        PERSISTENT_BINDINGS[2],
                                        PERSISTENT_BINDINGS[3],
                                        PERSISTENT_BINDINGS[4],
                                        PERSISTENT_BINDINGS[5],
                                        PERSISTENT_BINDINGS[6],
                                        PERSISTENT_BINDINGS[7],
                                        VISIBILITY_BINDINGS[LUDUS_GPU_PREVIEW_BINDING_COUNT],
                                        VISIBILITY_BINDINGS[LUDUS_GPU_PREVIEW_BINDING_COUNT + 1]}};
    static constexpr foundation::StaticArray<rhi::RasterBinding, COMPUTE_BINDING_COUNT - 1> SOFTWARE_COMPUTE_BINDINGS =
        MakeSoftwareRayBindings(COMPUTE_BINDINGS);
    static constexpr foundation::StaticArray<rhi::RasterBinding, LUDUS_GRAPH_VISIBILITY_BINDING_COUNT - 1>
        SOFTWARE_VISIBILITY_BINDINGS = MakeSoftwareRayBindings(VISIBILITY_BINDINGS);
    static constexpr foundation::StaticArray<rhi::RasterBinding, LUDUS_GRAPH_COMPUTE_BINDING_COUNT - 1>
        SOFTWARE_PERSISTENT_BINDINGS = MakeSoftwareRayBindings(PERSISTENT_BINDINGS);
    static constexpr foundation::
        StaticArray<rhi::RasterBinding, LUDUS_GRAPH_COMPUTE_BINDING_COUNT + LUDUS_GRAPH_VISIBILITY_TEXTURE_COUNT - 1>
            SOFTWARE_PERSISTENT_VISIBILITY_BINDINGS = MakeSoftwareRayBindings(PERSISTENT_VISIBILITY_BINDINGS);
    inoutDescription.Artifact.Stage = stage;
    inoutDescription.Bindings = {};
    inoutDescription.Inputs = {};
    if (stage == rhi::ShaderStage::Compute)
    {
        inoutDescription.Bindings =
            hasVisibilityBuffer == true
                ? (hasPersistentBuffers == true
                       ? ludus::foundation::BorrowedView{PERSISTENT_VISIBILITY_BINDINGS.GetData(),
                                                         PERSISTENT_VISIBILITY_BINDINGS.GetSize()}
                       : ludus::foundation::BorrowedView{VISIBILITY_BINDINGS.GetData(), VISIBILITY_BINDINGS.GetSize()})
                : (hasPersistentBuffers == true
                       ? ludus::foundation::BorrowedView{PERSISTENT_BINDINGS.GetData(), PERSISTENT_BINDINGS.GetSize()}
                       : ludus::foundation::BorrowedView{COMPUTE_BINDINGS.GetData(), COMPUTE_BINDINGS.GetSize()});
        if (hasNativeRayQueries == false)
        {
            inoutDescription.Bindings =
                hasVisibilityBuffer == true
                    ? (hasPersistentBuffers == true
                           ? ludus::foundation::BorrowedView{SOFTWARE_PERSISTENT_VISIBILITY_BINDINGS.GetData(),
                                                             SOFTWARE_PERSISTENT_VISIBILITY_BINDINGS.GetSize()}
                           : ludus::foundation::BorrowedView{SOFTWARE_VISIBILITY_BINDINGS.GetData(),
                                                             SOFTWARE_VISIBILITY_BINDINGS.GetSize()})
                    : (hasPersistentBuffers == true
                           ? ludus::foundation::BorrowedView{SOFTWARE_PERSISTENT_BINDINGS.GetData(),
                                                             SOFTWARE_PERSISTENT_BINDINGS.GetSize()}
                           : ludus::foundation::BorrowedView{SOFTWARE_COMPUTE_BINDINGS.GetData(),
                                                             SOFTWARE_COMPUTE_BINDINGS.GetSize()});
        }
        inoutDescription.WorkgroupSize[0] = WORKGROUP_WIDTH;
        inoutDescription.WorkgroupSize[1] = 1;
        inoutDescription.WorkgroupSize[2] = 1;
    }
    else if (stage == rhi::ShaderStage::Vertex)
    {
        inoutDescription.Inputs = {IMAGE_INPUTS.GetData(), IMAGE_INPUTS.GetSize()};
    }
    else if (stage == rhi::ShaderStage::Fragment)
    {
        inoutDescription.Bindings = {IMAGE_BINDINGS.GetData(), IMAGE_BINDINGS.GetSize()};
    }
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
RenderGraphRayPass::~RenderGraphRayPass() noexcept
{
    if (mContextOrNull != nullptr)
    {
        static_cast<void>(mContextOrNull->Release(mJob));
    }
}
bool TryMakeGraphRayCapture(const ViewDescription& camera,
                            const GraphRayLaunch& launch,
                            ReferenceCaptureDescription& outDescription) noexcept
{
    if (camera.Depth != DepthConvention::Conventional || camera.InfiniteFar == true)
    {
        return false;
    }
    ReferenceCaptureDescription description;
    description.WorldToClip = camera.WorldToClip;
    description.CameraPosition = camera.CameraPosition;
    // Scene packing still validates the shared camera record. Buffer-only launches use its neutral
    // orthographic projection and the shader leaves all camera fields zero.
    description.OrthographicCamera = camera.OrthographicCamera == true || launch.WorkItemCount != 0;
    description.Width = launch.Width;
    description.Height = launch.Height;
    description.TargetSamples = launch.AccumulationSamples != 0
                                    ? launch.AccumulationSamples
                                    : content::render_graph_format::MAX_ACCUMULATION_SAMPLES;
    description.MaxDepth = 1;
    description.RouletteDepth = 1;
    description.CenterRays = true;
    outDescription = description;
    return true;
}
rhi::RasterStatus RenderGraphRayPass::Initialize(Renderer& inoutContext,
                                                 Snapshot snapshot,
                                                 const ViewDescription& camera,
                                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): extent
                                                 foundation::uint32 width,
                                                 foundation::uint32 height,
                                                 const RenderGraphSceneDescription* sceneOrNull,
                                                 const GpuPreviewGraphInvocation* invocationOrNull) noexcept
{
    if (mContextOrNull != nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    ReferenceCaptureDescription description;
    if (TryMakeGraphRayCapture(
            camera,
            {
                .Width = width,
                .Height = height,
                .WorkItemCount = invocationOrNull != nullptr ? invocationOrNull->WorkItemCount : 0,
                .AccumulationSamples = invocationOrNull != nullptr ? invocationOrNull->AccumulationSamples : 0,
            },
            description) == false)
    {
        return rhi::RasterStatus::Unsupported;
    }
    // A camera/scene edit restarts accumulation, but must not replay the same per-pixel stream.
    description.Seed = sceneOrNull != nullptr ? sceneOrNull->SourceGeneration : 0;
    const rhi::RasterStatus status =
        inoutContext.BeginGpuPreview(snapshot, description, mJob, sceneOrNull, invocationOrNull);
    if (status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending)
    {
        mContextOrNull = &inoutContext;
    }
    return status;
}
rhi::RasterStatus RenderGraphRayPass::Poll() noexcept
{
    if (mContextOrNull == nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    GpuPreviewInfo information;
    return mContextOrNull->GetGpuPreviewInfo(mJob, information);
}
} // namespace ludus::graphics::renderer::internal

namespace ludus::graphics::renderer::internal
{
rhi::RasterStatus RenderGraphRayPass::PrepareCamera(
    const ViewDescription& camera,
    foundation::uint64 revision,
    foundation::float32 toneMappingExposure,
    foundation::uint32 accumulationSamples,
    const foundation::StaticArray<GpuPreviewGraphBuffer, content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS>&
        externalInputs) noexcept
{
    return mContextOrNull->prepareGpuPreviewCamera(mJob,
                                                   camera,
                                                   revision,
                                                   {
                                                       .ToneMappingExposure = toneMappingExposure,
                                                       .AccumulationSamples = accumulationSamples,
                                                       .ExternalInputs = externalInputs,
                                                   });
}
rhi::RasterStatus RenderGraphRayPass::PollCamera() noexcept
{
    return mContextOrNull->pollGpuPreviewCamera(mJob);
}
void RenderGraphRayPass::CommitCamera() noexcept
{
    mContextOrNull->commitGpuPreviewCamera(mJob);
}
void RenderGraphRayPass::DiscardCamera() noexcept
{
    mContextOrNull->discardGpuPreviewCamera(mJob);
}
rhi::RasterStatus RenderGraphRayPass::PrepareTile(const GpuPreviewTileRegion& region,
                                                  const VisibilityRasterPass* visibilityOrNull) noexcept
{
    return mContextOrNull->prepareGpuPreviewTile(mJob, region, visibilityOrNull);
}
foundation::uint32 RenderGraphRayPass::GetLightCount() const noexcept
{
    return mContextOrNull->getGpuPreviewLightCount(mJob);
}
rhi::RasterStatus RenderGraphRayPass::GetFailures(rhi::BufferHandle& outBuffer) const noexcept
{
    return mContextOrNull == nullptr ? rhi::RasterStatus::NotReady
                                     : mContextOrNull->getGpuPreviewFailures(mJob, outBuffer);
}
} // namespace ludus::graphics::renderer::internal
