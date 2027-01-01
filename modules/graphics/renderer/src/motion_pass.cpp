#include "internal/motion_pass.h"

#include "../shaders/skinning_layout.h"

// Screen motion between the previously presented frame and this one, for temporal filters
// (docs/architecture/renderer-systems.md, "Skinned meshes and motion vectors"). The shader is renderer_motion.lusl.
namespace ludus::graphics::renderer::internal
{
namespace
{
using Status = rhi::RasterStatus;
/// The position, then the current rows, the previous rows and the history flag.
constexpr usize ATTRIBUTE_COUNT = 2 + 2 * MOTION_CLIP_ROW_COUNT;
constexpr usize SKINNED_BINDING_COUNT = 3;
constexpr usize PREREQUISITE_COUNT = 4;
static_assert(sizeof(MotionInstance) == (ATTRIBUTE_COUNT - 1) * sizeof(math::Vector4));

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
bool IsVertexStageValid(const rhi::RasterShaderDescription& vertex, bool isSkinned, bool hasCompute) noexcept
{
    if (vertex.Artifact.Stage != rhi::ShaderStage::Vertex || vertex.Inputs.GetSize() != ATTRIBUTE_COUNT ||
        vertex.UniformMembers.IsEmpty() == false ||
        vertex.Bindings.GetSize() != (isSkinned == true ? (hasCompute == true ? 1 : SKINNED_BINDING_COUNT) : 0))
    {
        return false;
    }
    for (usize i = 0; i < vertex.Inputs.GetSize(); ++i)
    {
        const rhi::RasterVertexFormat format =
            i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4;
        if (vertex.Inputs[i].Location != i || vertex.Inputs[i].Format != format)
        {
            return false;
        }
    }
    const uint32 firstBinding = hasCompute == true ? LUDUS_SKIN_PREVIOUS_PALETTE_BINDING : LUDUS_SKIN_INFLUENCE_BINDING;
    for (const rhi::RasterBinding& binding : vertex.Bindings)
    {
        if (binding.Kind != rhi::RasterBindingKind::StorageRead || binding.MinSize != sizeof(math::Vector4) ||
            binding.Binding < firstBinding || binding.Binding > LUDUS_SKIN_PREVIOUS_PALETTE_BINDING)
        {
            return false;
        }
    }
    return true;
}
} // namespace

Status MotionPass::Initialize(rhi::DeviceHandle device,
                              uint32 vertexStride,
                              const rhi::RasterShaderDescription& rigidVertex,
                              const rhi::RasterShaderDescription* skinnedVertexOrNull,
                              const rhi::RasterShaderDescription& fragment,
                              rhi::BindingLayoutHandle skinLayout,
                              bool hasCompute) noexcept
{
    if (mSetup != Status::NotReady)
    {
        return Status::InvalidState;
    }
    if (IsVertexStageValid(rigidVertex, false, false) == false ||
        (skinnedVertexOrNull != nullptr && IsVertexStageValid(*skinnedVertexOrNull, true, hasCompute) == false) ||
        fragment.Artifact.Stage != rhi::ShaderStage::Fragment || fragment.Inputs.IsEmpty() == false ||
        fragment.Bindings.IsEmpty() == false || fragment.UniformMembers.IsEmpty() == false)
    {
        return Status::InvalidDescription;
    }
    Status status = rhi::CreateRasterShader(device, rigidVertex, mRigidVertex);
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateRasterShader(device, fragment, mFragment);
    }
    if (IsAccepted(status) == true && skinnedVertexOrNull != nullptr)
    {
        status = rhi::CreateRasterShader(device, *skinnedVertexOrNull, mSkinnedVertex);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(device, {}, mRigidLayout);
    }
    if (IsAccepted(status) == false)
    {
        Clear(device);
        return status;
    }
    mVertexStride = vertexStride;
    mHasSkinning = skinnedVertexOrNull != nullptr;
    mSkinLayout = skinLayout;
    mSetup = Status::Pending;
    return Poll(device);
}
Status MotionPass::Poll(rhi::DeviceHandle device) noexcept
{
    if (mSetup != Status::Pending)
    {
        return mSetup;
    }
    const StaticArray<Status, PREREQUISITE_COUNT> prerequisites{
        rhi::GetStatus(device, mRigidVertex),
        rhi::GetStatus(device, mFragment),
        rhi::GetStatus(device, mRigidLayout),
        mHasSkinning == true ? rhi::GetStatus(device, mSkinnedVertex) : Status::Ready};
    for (const Status ready : prerequisites)
    {
        if (ready != Status::Ready)
        {
            mSetup = ready;
            return ready;
        }
    }
    const StaticArray<rhi::RasterVertexStream, 2> streams{
        {{mVertexStride, false}, {static_cast<uint32>(sizeof(MotionInstance)), true}}};
    StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{};
    attributes[0] = {0, 0, 0, rhi::RasterVertexFormat::Float3};
    for (usize i = 1; i < attributes.GetSize(); ++i)
    {
        attributes[i] = {static_cast<uint32>(i),
                         1,
                         static_cast<uint32>((i - 1) * sizeof(math::Vector4)),
                         rhi::RasterVertexFormat::Float4};
    }
    const usize total = mHasSkinning == true ? PIPELINE_COUNT : PIPELINE_COUNT / 2;
    while (mPhase <= total)
    {
        if (mPhase != 0)
        {
            const Status ready = rhi::GetStatus(device, mPipelines[mPhase - 1]);
            if (ready != Status::Ready)
            {
                mSetup = ready;
                return ready;
            }
        }
        if (mPhase == total)
        {
            break;
        }
        const bool isSkinned = mPhase >= PIPELINE_COUNT / 2;
        rhi::RasterPipelineDescription description{isSkinned == true ? mSkinnedVertex : mRigidVertex,
                                                   mFragment,
                                                   isSkinned == true ? mSkinLayout : mRigidLayout,
                                                   {streams.GetData(), streams.GetSize()},
                                                   {attributes.GetData(), attributes.GetSize()},
                                                   true};
        description.Target = rhi::RasterTarget::Rgba16Float;
        description.DepthWrite = true;
        description.DepthCompare = mPhase % 2 == 0 ? rhi::RasterDepthCompare::Less : rhi::RasterDepthCompare::Greater;
        const Status created = rhi::CreateRasterPipeline(device, description, mPipelines[mPhase]);
        if (IsAccepted(created) == false)
        {
            mSetup = created;
            return created;
        }
        ++mPhase;
        if (created == Status::Pending)
        {
            return created;
        }
    }
    if (mHasRigidBindings == false)
    {
        const Status created = rhi::CreateBindingSet(device, mRigidLayout, {}, mRigidBindings);
        if (IsAccepted(created) == false)
        {
            mSetup = created;
            return created;
        }
        mHasRigidBindings = true;
    }
    mSetup = rhi::GetStatus(device, mRigidBindings);
    return mSetup;
}
bool MotionPass::HasSkinning() const noexcept
{
    return mHasSkinning;
}
rhi::RasterPipelineHandle MotionPass::GetPipeline(bool isSkinned, bool isReverse) const noexcept
{
    return mPipelines[(isSkinned == true ? PIPELINE_COUNT / 2 : 0) + (isReverse == true ? 1 : 0)];
}
rhi::BindingSetHandle MotionPass::GetRigidBindings() const noexcept
{
    return mRigidBindings;
}
void MotionPass::Clear(rhi::DeviceHandle device) noexcept
{
    for (rhi::RasterPipelineHandle pipeline : mPipelines)
    {
        static_cast<void>(rhi::Destroy(device, pipeline));
    }
    static_cast<void>(rhi::Destroy(device, mRigidBindings));
    static_cast<void>(rhi::Destroy(device, mRigidLayout));
    static_cast<void>(rhi::Destroy(device, mFragment));
    static_cast<void>(rhi::Destroy(device, mSkinnedVertex));
    static_cast<void>(rhi::Destroy(device, mRigidVertex));
    *this = {};
}
} // namespace ludus::graphics::renderer::internal
