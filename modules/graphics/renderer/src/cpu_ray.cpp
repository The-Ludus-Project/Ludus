#include "../shaders/renderer_gpu_preview_layout.h"
#include "internal/gpu_preview_data.h"
#include "internal/ltc_table_data.h"
#include "internal/reference_data.h"
#include "internal/render_graph_failure_words.h"
#include "internal/render_graph_ray.h"
#include "internal/render_graph_ray_scene.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/cpu_ray.hpp>

#include <cstring>
#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
using render_graph_cpu::CPU_NO_INDEX;
using render_graph_cpu::CPU_NO_VERSION;
using render_graph_cpu::CpuGraphStatus;
using render_graph_cpu::CpuPassBinding;
using render_graph_cpu::CpuResource;
using render_graph_cpu::CpuResourceStore;
using render_graph_cpu::CpuResourceVersion;
namespace format = content::render_graph_format;

static_assert(MAX_CPU_RAY_PROGRAMS == uint32{1} << (LUDUS_GPU_PREVIEW_HISTORY_SHIFT - LUDUS_GRAPH_PASS_INDEX_SHIFT),
              "the pass index occupies the sampling bits below the history epoch");

namespace
{
constexpr uint32 INVALID_PARAMETER = CPU_NO_INDEX;
constexpr const char* UNIFORM_PARAMETER = "Parameters";
constexpr const char* LTC_TABLE_PARAMETER = "LudusLtcTable";
// Positions in CpuRayPass::mBuffers; createOwnedBuffers names them all.
constexpr usize ACCUMULATION_BUFFER = 0;
constexpr usize COLOR_BUFFER = 1;
constexpr usize FAILURE_BUFFER = 2;

/// Create a buffer and write its first contents. A failure leaves no resource behind.
[[nodiscard]] CpuGraphStatus
WriteBuffer(CpuResourceStore& inoutStore, BorrowedView<const uint8> bytes, CpuResourceVersion& outVersion) noexcept
{
    CpuResource resource;
    CpuGraphStatus status = inoutStore.CreateBuffer(bytes.GetSize(), resource);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    status = inoutStore.Write(resource, bytes, outVersion);
    if (status != CpuGraphStatus::Success)
    {
        static_cast<void>(inoutStore.Destroy(resource));
    }
    return status;
}
/// Create a buffer holding the vectors, or one zero vector when there are none.
[[nodiscard]] CpuGraphStatus WriteVectors(CpuResourceStore& inoutStore,
                                          BorrowedView<const math::Vector4> values,
                                          CpuResourceVersion& outVersion) noexcept
{
    static constexpr math::Vector4 ZERO{};
    const BorrowedView<const math::Vector4> source =
        values.IsEmpty() == true ? BorrowedView<const math::Vector4>{&ZERO, 1} : values;
    return WriteBuffer(
        inoutStore,
        {reinterpret_cast<const uint8*>(source.GetDataOrNull()), source.GetSize() * sizeof(math::Vector4)},
        outVersion);
}
/// End the caller lease of a resource's only live version and retire the resource.
void ReleaseBuffer(CpuResourceStore& inoutStore, CpuResourceVersion& inoutVersion) noexcept
{
    if (inoutVersion.Version != CPU_NO_VERSION)
    {
        static_cast<void>(inoutStore.Release(inoutVersion));
        static_cast<void>(inoutStore.Destroy(inoutVersion.Resource));
    }
    inoutVersion = {};
}
[[nodiscard]] CpuPassBinding ReadWhole(const CpuResourceVersion& version) noexcept
{
    return { .Resource = version.Resource, .ReadVersion = version.Version };
}
/// A World-feature table inside the scene words, or the zero header when the scene has none.
[[nodiscard]] CpuPassBinding
ReadTable(const CpuResourceVersion& words, usize offset, usize bytes, const CpuResourceVersion& zeroTable) noexcept
{
    if (bytes == 0)
    {
        return ReadWhole(zeroTable);
    }
    return { .Resource = words.Resource, .ReadVersion = words.Version, .ByteOffset = offset, .ByteExtent = bytes };
}
[[nodiscard]] uint32 FindParameterIndex(const render_graph_cpu::CpuKernel& kernel, const char* name) noexcept
{
    uint32 index = INVALID_PARAMETER;
    static_cast<void>(kernel.FindParameter(name, index));
    return index;
}
} // namespace

struct CpuRayScene::State final
{
    ~State() noexcept
    {
        Release();
    }
    State() noexcept = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    void Release() noexcept
    {
        if (StoreOrNull == nullptr)
        {
            return;
        }
        for (CpuResourceVersion* version : {&Words, &Texels, &ZeroTable})
        {
            ReleaseBuffer(*StoreOrNull, *version);
        }
        StoreOrNull = nullptr;
    }

    /// Packed scene until Publish copies it to the store.
    core::UniquePtr<internal::GpuPreviewScenePreparation> Preparation;
    internal::GpuPreviewUniform Uniform{};
    internal::GpuPreviewWorldTables Tables{};
    CpuResourceStore* StoreOrNull = nullptr;
    CpuResourceVersion Words{};
    CpuResourceVersion Texels{};
    /// Header of an absent World-feature table: the shaders then keep the World environment and omit the haze.
    CpuResourceVersion ZeroTable{};
};

CpuRayScene::CpuRayScene() noexcept = default;
CpuRayScene::~CpuRayScene() noexcept = default;

rhi::RasterStatus
CpuRayScene::Prepare(const RenderGraphSceneDescription& scene, usize byteBudget, bool shouldPackVisibility) noexcept
{
    if (mState.Get() != nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    State* allocationOrNull = new (std::nothrow) State;
    core::UniquePtr<State> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    internal::GpuPreviewScenePreparation* preparationOrNull = new (std::nothrow) internal::GpuPreviewScenePreparation;
    core::UniquePtr<internal::GpuPreviewScenePreparation> preparation{preparationOrNull};
    if (preparation.Get() == nullptr)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    // Every pass replaces the view fields, so the scene packs for the neutral work-item camera.
    const internal::GraphRayLaunch neutralLaunch{ .Width = 1, .Height = 1, .WorkItemCount = 1 };
    ReferenceCaptureDescription capture;
    if (internal::TryMakeGraphRayCapture({}, neutralLaunch, capture) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    capture.Seed = scene.SourceGeneration;
    preparation->Source = scene;
    preparation->Source.DiagnosticsOrNull = &preparation->Diagnostics;
    preparation->Source.InputRetentionOrNull = nullptr;
    preparation->Capture = capture;
    preparation->IsSourcePending = true;
    preparation->IsGraphScene = true;
    preparation->ShouldPackVisibility = shouldPackVisibility;
    preparation->CpuRemaining = byteBudget;
    internal::RunGpuPreviewScenePreparation(*preparation);
    if (scene.DiagnosticsOrNull != nullptr)
    {
        *scene.DiagnosticsOrNull = preparation->Diagnostics;
    }
    if (preparation->Result != rhi::RasterStatus::Ready)
    {
        return preparation->Result;
    }
    candidate->Uniform = preparation->Uniform;
    candidate->Tables = preparation->WorldTables;
    candidate->Preparation.Swap(preparation);
    mState.Swap(candidate);
    return rhi::RasterStatus::Ready;
}

CpuGraphStatus CpuRayScene::Publish(CpuResourceStore& inoutStore) noexcept
{
    if (mState.Get() == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    State& state = *mState;
    if (state.StoreOrNull != nullptr)
    {
        return CpuGraphStatus::AlreadyInitialized;
    }
    const internal::GpuPreviewScenePreparation& packed = *state.Preparation;
    state.StoreOrNull = &inoutStore;
    CpuGraphStatus status = WriteVectors(inoutStore, {packed.Data.GetData(), packed.Data.GetSize()}, state.Words);
    if (status == CpuGraphStatus::Success)
    {
        status = WriteVectors(inoutStore, packed.TexelView, state.Texels);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = WriteVectors(inoutStore, {}, state.ZeroTable);
    }
    if (status != CpuGraphStatus::Success)
    {
        state.Release();
        return status;
    }
    state.Preparation.Reset();
    return status;
}

bool CpuRayScene::IsPublished() const noexcept
{
    return mState.Get() != nullptr && mState->StoreOrNull != nullptr;
}

CpuRayPass::~CpuRayPass() noexcept
{
    release();
}

void CpuRayPass::release() noexcept
{
    if (mStoreOrNull == nullptr)
    {
        return;
    }
    for (CpuResourceVersion* version : {&mParameters, &mLtcTable})
    {
        ReleaseBuffer(*mStoreOrNull, *version);
    }
    for (OwnedBuffer& buffer : mBuffers)
    {
        if (buffer.Version != CPU_NO_VERSION)
        {
            static_cast<void>(mStoreOrNull->Release({buffer.Resource, buffer.Version}));
        }
        static_cast<void>(mStoreOrNull->Destroy(buffer.Resource));
        buffer = {};
    }
    mStoreOrNull = nullptr;
    mSceneOrNull = nullptr;
    mKernelOrNull = nullptr;
    mOutputCount = 0;
}

CpuGraphStatus CpuRayPass::Initialize(CpuResourceStore& inoutStore,
                                      const CpuRayScene& scene,
                                      const render_graph_cpu::CpuKernel& kernel,
                                      const CpuRayPassDescription& description) noexcept
{
    if (mStoreOrNull != nullptr)
    {
        return CpuGraphStatus::AlreadyInitialized;
    }
    if (scene.IsPublished() == false || kernel.IsPrepared() == false)
    {
        return CpuGraphStatus::NotInitialized;
    }
    const bool isImage = description.WorkItemCount == 0;
    // The rules of BeginGpuPreview: a work-item launch has no pixels, so nothing accumulates or resolves.
    if (scene.mState->StoreOrNull != &inoutStore || description.Program >= MAX_CPU_RAY_PROGRAMS ||
        description.AccumulationSamples > format::MAX_ACCUMULATION_SAMPLES ||
        math::IsFinite(description.ToneMappingExposure) == false || description.ToneMappingExposure < 0 ||
        (isImage == true && (description.Width == 0 || description.Height == 0 ||
                             uint64{description.Width} * description.Height > format::MAX_SCENE_WORK_ITEMS)) ||
        (isImage == false && (description.Width != 0 || description.Height != 0 ||
                              description.WorkItemCount > format::MAX_SCENE_WORK_ITEMS ||
                              description.AccumulationSamples != 0 || description.ToneMappingExposure != 0)))
    {
        return CpuGraphStatus::InvalidArgument;
    }
    mStoreOrNull = &inoutStore;
    mSceneOrNull = &scene;
    mKernelOrNull = &kernel;
    const CpuGraphStatus status = createResources(description);
    if (status != CpuGraphStatus::Success)
    {
        release();
    }
    return status;
}

CpuGraphStatus CpuRayPass::createResources(const CpuRayPassDescription& description) noexcept
{
    const bool isImage = description.WorkItemCount == 0;
    ReferenceCaptureDescription capture;
    if (internal::TryMakeGraphRayCapture(isImage == true ? description.Camera : ViewDescription{},
                                         {
                                             .Width = isImage == true ? description.Width : 1,
                                             .Height = isImage == true ? description.Height : 1,
                                             .WorkItemCount = description.WorkItemCount,
                                             .AccumulationSamples = description.AccumulationSamples,
                                         },
                                         capture) == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    internal::ReferenceJob camera;
    camera.IsCpuOnly = true;
    camera.Description = capture;
    if (internal::PrepareReferenceCamera(camera) != rhi::RasterStatus::Ready)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    internal::GpuPreviewUniform uniform = mSceneOrNull->mState->Uniform;
    internal::WriteGpuPreviewCaptureUniform(capture, camera.ClipToEye, uniform);
    internal::WriteGraphInvocationUniform(
        {
            .Program = description.Program,
            .AccumulationSamples = description.AccumulationSamples,
            .WorkItemCount = description.WorkItemCount,
            .ToneMappingExposure = description.ToneMappingExposure,
        },
        uniform);

    if (description.ShouldUsePbrNeutral == true)
    {
        uniform.Sampling[2] |= LUDUS_GPU_PREVIEW_PBR_NEUTRAL_FLAG;
    }
    const uint32 width =
        isImage == true ? description.Width : internal::GetSceneWorkRowWidth(description.WorkItemCount);
    const uint32 height =
        isImage == true ? description.Height : internal::GetSceneWorkRowCount(description.WorkItemCount);
    const format::CpuLayoutHeader& header = mKernelOrNull->GetHeader();
    mGroupCounts[0] = (width - 1) / header.GroupSize[0] + 1;
    mGroupCounts[1] = (height - 1) / header.GroupSize[1] + 1;
    mGroupCounts[2] = 1;

    const CpuGraphStatus status = createConstantInputs(&uniform, sizeof(uniform));
    return status == CpuGraphStatus::Success ? createOwnedBuffers(usize{capture.Width} * capture.Height) : status;
}

CpuGraphStatus CpuRayPass::createConstantInputs(const void* uniform, usize uniformBytes) noexcept
{
    // Every scene wrapper reads the uniform; a kernel without it is not a ray pass.
    const uint32 uniformIndex = FindParameterIndex(*mKernelOrNull, UNIFORM_PARAMETER);
    if (uniformIndex == INVALID_PARAMETER ||
        mKernelOrNull->GetParameters()[uniformIndex].Kind != format::CpuParameterKind::ConstantBuffer ||
        mKernelOrNull->GetParameters()[uniformIndex].ElementStride != uniformBytes)
    {
        return CpuGraphStatus::IncompatibleKernel;
    }
    CpuGraphStatus status = WriteBuffer(*mStoreOrNull, {static_cast<const uint8*>(uniform), uniformBytes}, mParameters);
    const uint32 tableIndex = FindParameterIndex(*mKernelOrNull, LTC_TABLE_PARAMETER);
    if (status == CpuGraphStatus::Success && tableIndex != INVALID_PARAMETER)
    {
        const BorrowedView<const uint8> table{reinterpret_cast<const uint8*>(internal::LTC_TABLE.GetData()),
                                              sizeof(internal::LTC_TABLE)};
        status = WriteBuffer(*mStoreOrNull, table, mLtcTable);
    }
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    const CpuRayScene::State& scene = *mSceneOrNull->mState;
    const internal::GpuPreviewWorldTables& tables = scene.Tables;
    mConstantInputs = {{
        {uniformIndex, ReadWhole(mParameters)},
        {FindParameterIndex(*mKernelOrNull, "sceneWords"), ReadWhole(scene.Words)},
        {FindParameterIndex(*mKernelOrNull, "textureWords"), ReadWhole(scene.Texels)},
        {FindParameterIndex(*mKernelOrNull, "LudusAtmosphereSky"),
         ReadTable(scene.Words, tables.AtmosphereSkyOffset, tables.AtmosphereSkyBytes, scene.ZeroTable)},
        {FindParameterIndex(*mKernelOrNull, "LudusAerialPerspective"),
         ReadTable(scene.Words, tables.AerialPerspectiveOffset, tables.AerialPerspectiveBytes, scene.ZeroTable)},
        {tableIndex, ReadWhole(mLtcTable)},
    }};
    return status;
}

CpuGraphStatus CpuRayPass::createOwnedBuffers(usize pixelCount) noexcept
{
    struct Shape final
    {
        const char* Name;
        usize ByteExtent;
    };
    const StaticArray<Shape, OWNED_BUFFER_COUNT> shapes{{
        {"accumulation", pixelCount * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES},
        {"colors", pixelCount * LUDUS_GPU_PREVIEW_VECTOR_BYTES},
        {"graphFailures", internal::GRAPH_FAILURE_BYTES},
        {"LudusPrivateGraphBuffer0", LUDUS_GPU_PREVIEW_VECTOR_BYTES},
        {"LudusPrivateGraphBuffer1", LUDUS_GPU_PREVIEW_VECTOR_BYTES},
    }};
    for (usize index = 0; index < shapes.GetSize(); ++index)
    {
        OwnedBuffer& buffer = mBuffers[index];
        buffer.Parameter = FindParameterIndex(*mKernelOrNull, shapes[index].Name);
        if (buffer.Parameter == INVALID_PARAMETER)
        {
            continue;
        }
        CpuGraphStatus status = CpuGraphStatus::Success;
        if (index < OUTPUT_COUNT)
        {
            // Without a committed version, the kernel starts from the zeroed history.
            status = mStoreOrNull->CreateBuffer(shapes[index].ByteExtent, buffer.Resource);
        }
        else
        {
            // A zeroed version also serves a read-only parameter.
            CpuResourceVersion zeros;
            status = WriteVectors(*mStoreOrNull, {}, zeros);
            buffer.Resource = zeros.Resource;
            buffer.Version = zeros.Version;
        }
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    return CpuGraphStatus::Success;
}

void CpuRayPass::bindOwned(BoundFlags& inoutIsBound, bool shouldReset) noexcept
{
    for (const ConstantInput& input : mConstantInputs)
    {
        if (input.Parameter != INVALID_PARAMETER)
        {
            mBindings[input.Parameter] = input.Binding;
            inoutIsBound[input.Parameter] = true;
        }
    }
    mOutputCount = 0;
    for (usize index = 0; index < mBuffers.GetSize(); ++index)
    {
        OwnedBuffer& buffer = mBuffers[index];
        // A caller's graph buffer replaces the placeholder of the same name.
        if (buffer.Parameter == INVALID_PARAMETER || inoutIsBound[buffer.Parameter] == true)
        {
            continue;
        }
        CpuPassBinding binding{ .Resource = buffer.Resource, .ReadVersion = buffer.Version };
        if (mKernelOrNull->GetParameters()[buffer.Parameter].Access == format::CpuResourceAccess::ReadWrite)
        {
            buffer.EncodedVersion = mStoreOrNull->GetLatestVersion(buffer.Resource) + 1;
            binding.WriteVersion = buffer.EncodedVersion;
            if (shouldReset == true && index < OUTPUT_COUNT)
            {
                binding.ReadVersion = CPU_NO_VERSION;
            }
        }
        mBindings[buffer.Parameter] = binding;
        inoutIsBound[buffer.Parameter] = true;
        if (index < OUTPUT_COUNT)
        {
            mOutputs[mOutputCount] = {buffer.Resource, buffer.EncodedVersion};
            ++mOutputCount;
        }
    }
}

CpuGraphStatus CpuRayPass::Encode(BorrowedView<const CpuRayBinding> bindings,
                                  render_graph_cpu::CpuPass& outPass,
                                  bool shouldReset) noexcept
{
    mFailedParameterOrNull = nullptr;
    if (mStoreOrNull == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (bindings.IsValid() == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    mOutputCount = 0;
    BoundFlags isBound{};
    for (const CpuRayBinding& binding : bindings)
    {
        const uint32 index =
            binding.NameOrNull != nullptr ? FindParameterIndex(*mKernelOrNull, binding.NameOrNull) : INVALID_PARAMETER;
        if (index == INVALID_PARAMETER || isBound[index] == true || isRendererOwned(index) == true)
        {
            mFailedParameterOrNull = binding.NameOrNull;
            return CpuGraphStatus::InvalidBinding;
        }
        mBindings[index] = binding.Binding;
        isBound[index] = true;
    }
    bindOwned(isBound, shouldReset);
    const BorrowedView<const format::CpuParameterRecord> parameters = mKernelOrNull->GetParameters();
    for (usize index = 0; index < parameters.GetSize(); ++index)
    {
        if (isBound[index] == false)
        {
            mOutputCount = 0;
            mFailedParameterOrNull = reinterpret_cast<const char*>(parameters[index].Name);
            return CpuGraphStatus::InvalidBinding;
        }
    }
    render_graph_cpu::CpuPass pass;
    pass.KernelOrNull = mKernelOrNull;
    for (usize axis = 0; axis < mGroupCounts.GetSize(); ++axis)
    {
        pass.Dispatch.Groups.End[axis] = mGroupCounts[axis];
    }
    pass.Dispatch.BindingCount = mKernelOrNull->GetHeader().ParameterCount;
    std::memcpy(pass.Dispatch.LayoutDigest,
                mKernelOrNull->GetHeader().LayoutDigest,
                sizeof(pass.Dispatch.LayoutDigest));
    pass.Bindings = {mBindings.GetData(), parameters.GetSize()};
    outPass = pass;
    return CpuGraphStatus::Success;
}

bool CpuRayPass::isRendererOwned(uint32 parameter) const noexcept
{
    for (const ConstantInput& input : mConstantInputs)
    {
        if (input.Parameter == parameter)
        {
            return true;
        }
    }
    for (usize index = 0; index < OUTPUT_COUNT; ++index)
    {
        if (mBuffers[index].Parameter == parameter)
        {
            return true;
        }
    }
    return false;
}

BorrowedView<const CpuResourceVersion> CpuRayPass::GetOutputs() const noexcept
{
    return {mOutputs.GetData(), mOutputCount};
}

CpuResourceVersion CpuRayPass::GetEncodedColors() const noexcept
{
    const OwnedBuffer& colors = mBuffers[COLOR_BUFFER];
    return mOutputCount == 0 ? CpuResourceVersion{} : CpuResourceVersion{colors.Resource, colors.EncodedVersion};
}

CpuGraphStatus CpuRayPass::Commit() noexcept
{
    if (mStoreOrNull == nullptr || mOutputCount == 0)
    {
        return CpuGraphStatus::NotInitialized;
    }
    for (usize index = 0; index < mOutputCount; ++index)
    {
        render_graph_cpu::CpuBackingIdentity identity;
        const CpuGraphStatus status = mStoreOrNull->GetBackingIdentity(mOutputs[index], identity);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    for (usize index = 0; index < OUTPUT_COUNT; ++index)
    {
        OwnedBuffer& buffer = mBuffers[index];
        if (buffer.Parameter == INVALID_PARAMETER)
        {
            continue;
        }
        if (buffer.Version != CPU_NO_VERSION)
        {
            static_cast<void>(mStoreOrNull->Release({buffer.Resource, buffer.Version}));
        }
        buffer.Version = buffer.EncodedVersion;
    }
    mOutputCount = 0;
    return CpuGraphStatus::Success;
}

CpuResourceVersion CpuRayPass::GetAccumulation() const noexcept
{
    const OwnedBuffer& accumulation = mBuffers[ACCUMULATION_BUFFER];
    return {accumulation.Resource, accumulation.Version};
}

CpuResourceVersion CpuRayPass::GetColors() const noexcept
{
    const OwnedBuffer& colors = mBuffers[COLOR_BUFFER];
    return {colors.Resource, colors.Version};
}

CpuGraphStatus CpuRayPass::ReadFailures(RenderGraphRayFailures& outFailures) const noexcept
{
    const OwnedBuffer& failures = mBuffers[FAILURE_BUFFER];
    if (mStoreOrNull == nullptr || failures.Version == CPU_NO_VERSION)
    {
        return CpuGraphStatus::NotInitialized;
    }
    internal::GraphFailureWords words{};
    const CpuGraphStatus status = mStoreOrNull->Read({failures.Resource, failures.Version},
                                                     {reinterpret_cast<uint8*>(words.GetData()), sizeof(words)});
    if (status == CpuGraphStatus::Success)
    {
        outFailures = internal::DecodeGraphFailures(words);
    }
    return status;
}

const char* CpuRayPass::GetFailedParameterOrNull() const noexcept
{
    return mFailedParameterOrNull;
}
} // namespace ludus::graphics::renderer
