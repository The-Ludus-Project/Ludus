#include "internal/skin_pose_table.h"

#include "../shaders/skinning_layout.h"
#include "internal/terrain_normals.h"
#include "renderer_compute_skinning_slots.h"

#include <ludus/graphics/rhi/device.h>

namespace ludus::graphics::renderer::internal
{
namespace
{
namespace slots = ludus::shaders::renderer_compute_skinning::slots;
using Status = rhi::RasterStatus;
constexpr usize BINDING_COUNT = 4;
constexpr usize WORD_BYTES = sizeof(math::Vector4);
static_assert(sizeof(Vertex) == LUDUS_SKIN_VERTEX_WORDS * WORD_BYTES);
static_assert(offsetof(Vertex, Position) == 0);
static_assert(offsetof(Vertex, Normal) == WORD_BYTES + sizeof(float32));
static_assert(offsetof(Vertex, Tangent) == 2 * WORD_BYTES + sizeof(math::Vector2));

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
using Resources = StaticArray<rhi::RasterBindingResource, BINDING_COUNT>;
Status CompileSkinning(rhi::DeviceHandle device,
                       const Resources& resources,
                       const rhi::ComputeDispatch& dispatch,
                       rhi::OrderedGraph& outGraph) noexcept
{
    Status status = rhi::CreateOrderedGraph(device, outGraph);
    constexpr rhi::GraphUse READ
    {
        .Access = rhi::GraphAccessMode::StorageRead,
        .Visibility = rhi::RasterVisibility::Compute,
    };
    StaticArray<rhi::GraphUse, BINDING_COUNT> uses{{READ, READ, READ, READ}};
    for (usize i = 0; i < BINDING_COUNT && status == Status::Ready; ++i)
    {
        const rhi::RasterBindingResource& resource = resources[i];
        rhi::GraphUse& use = uses[i];
        use.Size = resource.Size;
        status = rhi::ImportGraphBuffer(device, outGraph, resource.Buffer, use.Resource);
        if (status == Status::Ready && i == slots::POSED_VERTICES)
        {
            const rhi::GraphVersion initial = use.Resource;
            use.Resource = {};
            use.Access = rhi::GraphAccessMode::StorageReadWrite;
            status = rhi::NextGraphVersion(device, outGraph, initial, use.Resource);
        }
    }
    if (status == Status::Ready)
    {
        rhi::GraphPassDescription pass;
        pass.Name = "Skin mesh";
        pass.Dispatch = &dispatch;
        pass.Uses = uses.GetData();
        pass.UseCount = uses.GetSize();
        status = rhi::AddGraphPass(device, outGraph, pass);
    }
    if (status == Status::Ready)
    {
        status = rhi::AddGraphRoot(device, outGraph, uses[slots::POSED_VERTICES].Resource, rhi::GraphRoot::History);
    }
    if (status == Status::Ready)
    {
        rhi::GraphReport report;
        status = rhi::CompileOrderedGraph(device, outGraph, report);
    }
    return status;
}
} // namespace

Status SkinPoseTable::InitializeCompute(rhi::DeviceHandle device, const rhi::RasterShaderDescription& kernel) noexcept
{
    if (mComputeStatus != Status::NotReady || mHasMotionLayout == true)
    {
        return Status::InvalidState;
    }
    rhi::DeviceInfo information;
    rhi::ComputeCapabilities capabilities;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready ||
        information.Startup.SelectedBackend != rhi::Backend::Vulkan ||
        rhi::GetComputeCapabilities(device, capabilities) != Status::Ready ||
        capabilities.MaxStorageBindings < BINDING_COUNT)
    {
        return Status::Unsupported;
    }
    if (kernel.Artifact.Stage != rhi::ShaderStage::Compute || kernel.WorkgroupSize[0] != LUDUS_SKIN_GROUP_WIDTH ||
        kernel.WorkgroupSize[1] != 1 || kernel.WorkgroupSize[2] != 1 || kernel.Bindings.IsValid() == false ||
        kernel.Bindings.GetSize() != BINDING_COUNT)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < BINDING_COUNT; ++i)
    {
        const rhi::RasterBinding& binding = kernel.Bindings[i];
        if (binding.Binding != i || binding.MinSize != WORD_BYTES ||
            binding.Visibility != rhi::RasterVisibility::Compute ||
            binding.Kind != (i == slots::POSED_VERTICES ? rhi::RasterBindingKind::StorageReadWrite
                                                        : rhi::RasterBindingKind::StorageRead))
        {
            return Status::InvalidDescription;
        }
    }
    Status status = rhi::CreateRasterShader(device, kernel, mKernel);
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(device, kernel.Bindings, mComputeLayout);
    }
    if (IsAccepted(status) == false)
    {
        static_cast<void>(rhi::Destroy(device, mKernel));
        return status;
    }
    mComputeStatus = Status::Pending;
    return PollCompute(device);
}

Status SkinPoseTable::PollCompute(rhi::DeviceHandle device) noexcept
{
    if (mComputeStatus == Status::Pending && mHasPipeline == false)
    {
        Status status = rhi::GetStatus(device, mKernel);
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(device, mComputeLayout);
        }
        if (status == Status::Ready)
        {
            status = rhi::CreateComputePipeline(device, {mKernel, mComputeLayout}, mPipeline);
            mHasPipeline = IsAccepted(status);
        }
        mComputeStatus = status;
    }
    if (mHasPipeline == true && mComputeStatus == Status::Pending)
    {
        mComputeStatus = rhi::GetStatus(device, mPipeline);
    }
    return mComputeStatus;
}

bool SkinPoseTable::HasCompute() const noexcept
{
    return mComputeStatus == Status::Ready;
}

Status SkinPoseTable::prepareOutput(rhi::DeviceHandle device, const SkinPoseMesh& mesh, Record& inoutRecord) noexcept
{
    inoutRecord.BindVertices = mesh.Vertices;
    inoutRecord.VertexBytes = mesh.VertexBytes;
    // CreateBuffer requires complete initial contents. Reuse the palette scratch after its upload.
    if (mStaging.TryResize(mesh.VertexBytes / WORD_BYTES) == false)
    {
        return Status::OutOfMemory;
    }
    const Status status = rhi::CreateBuffer(device,
                                            {rhi::BufferRole::StorageVertex, mesh.VertexBytes},
                                            {reinterpret_cast<const uint8*>(mStaging.GetData()), mesh.VertexBytes},
                                            inoutRecord.Output);
    if (IsAccepted(status) == false || mesh.HasPrevious == false)
    {
        return status;
    }
    const usize previous = mesh.Previous.Slot;
    if (IsOwned(previous, mesh.Previous.Generation) == false || mRecords[previous].IsEncoded == false)
    {
        return Status::InvalidHandle;
    }
    if (IsForMesh(previous, mesh.Slot, mesh.Generation) == false)
    {
        return status;
    }
    // The immutable binding retains just that output, never the predecessor's own history.
    inoutRecord.HasHistory = true;
    return bindHistory(device, mRecords[previous].Output, inoutRecord);
}

Status SkinPoseTable::bindHistory(rhi::DeviceHandle device, rhi::BufferHandle previous, Record& inoutRecord) noexcept
{
    rhi::BindingLayoutHandle layout;
    const Status ready = GetMotionLayout(device, layout);
    if (ready != Status::Ready)
    {
        return ready;
    }
    const rhi::RasterBindingResource resource{LUDUS_SKIN_PREVIOUS_PALETTE_BINDING,
                                              previous,
                                              0,
                                              inoutRecord.VertexBytes};
    const Status status = rhi::CreateBindingSet(device, layout, {&resource, 1}, inoutRecord.MotionBindings);
    inoutRecord.HasBindings = IsAccepted(status);
    return status;
}

Status SkinPoseTable::pollOutput(rhi::DeviceHandle device, Record& inoutRecord) noexcept
{
    Record& pose = inoutRecord;
    Status status = rhi::GetStatus(device, pose.Output);
    if (status == Status::Ready && pose.HasBindings == false)
    {
        status = bindHistory(device, pose.Output, pose);
    }
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(device, pose.MotionBindings);
    }
    Resources resources{};
    resources[slots::SKIN_INFLUENCES] = {slots::SKIN_INFLUENCES, pose.Influences, 0, pose.InfluenceBytes};
    resources[slots::SKIN_PALETTE] = {slots::SKIN_PALETTE, pose.Palette, 0, pose.PaletteBytes};
    resources[slots::BIND_VERTICES] = {slots::BIND_VERTICES, pose.BindVertices, 0, pose.VertexBytes};
    resources[slots::POSED_VERTICES] = {slots::POSED_VERTICES, pose.Output, 0, pose.VertexBytes};
    if (status == Status::Ready && pose.HasComputeBindings == false)
    {
        status = rhi::CreateBindingSet(device,
                                       mComputeLayout,
                                       {resources.GetData(), resources.GetSize()},
                                       pose.ComputeBindings);
        pose.HasComputeBindings = IsAccepted(status);
    }
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(device, pose.ComputeBindings);
    }
    if (status == Status::Ready)
    {
        const usize count = pose.VertexBytes / sizeof(Vertex);
        const uint32 groups = static_cast<uint32>((count + LUDUS_SKIN_GROUP_WIDTH - 1) / LUDUS_SKIN_GROUP_WIDTH);
        const rhi::ComputeDispatch dispatch{mPipeline, pose.ComputeBindings, {groups, 1, 1}};
        status = CompileSkinning(device, resources, dispatch, pose.Graph);
    }
    return status;
}

Status SkinPoseTable::Encode(rhi::DeviceHandle device, rhi::SurfaceHandle surface, SkinPoseIdentity identity) noexcept
{
    if (IsOwned(identity.Slot, identity.Generation) == false)
    {
        return Status::InvalidHandle;
    }
    Record& pose = mRecords[identity.Slot];
    if (HasCompute() == false || pose.IsEncoded == true)
    {
        return Status::InvalidState;
    }
    if (pose.Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    const Status status = rhi::EncodeOrderedGraph(device, surface, pose.Graph);
    pose.IsEncoded = status == Status::Ready;
    return status;
}

rhi::BufferHandle SkinPoseTable::GetVertices(usize slot) const noexcept
{
    return mRecords[slot].IsEncoded == true ? mRecords[slot].Output : rhi::BufferHandle{};
}
} // namespace ludus::graphics::renderer::internal
