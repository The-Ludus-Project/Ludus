#include <ludus/graphics/render_graph_cpu/executor.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/dispatch.hpp"
#include "internal/shader_abi.hpp"
#include "internal/store_access.hpp"
#include "internal/texel_codec.hpp"
#include "internal/texture_view.hpp"

#include <cstring>

namespace ludus::graphics::render_graph_cpu
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using foundation::threading::JobStatus;
using ResourceView = CpuResourceStoreAccess::ResourceView;

namespace
{
/// One past the largest shader invocation coordinate.
constexpr uint64 INVOCATION_LIMIT = uint64{static_cast<uint32>(-1)} + 1U;
constexpr usize RAW_BUFFER_WORD_BYTES = 4;
constexpr uint32 NO_SCRATCH = static_cast<uint32>(-1);

[[nodiscard]] bool IsBuffer(CpuParameterKind kind) noexcept
{
    return kind == CpuParameterKind::ConstantBuffer || kind == CpuParameterKind::StructuredBuffer ||
           kind == CpuParameterKind::ByteAddressBuffer;
}

/// Bytes that a buffer binding exposes. A zero extent selects the rest of the buffer.
[[nodiscard]] usize GetBoundBytes(const CpuPassBinding& binding, usize resourceBytes) noexcept
{
    return binding.ByteExtent == 0 ? resourceBytes - binding.ByteOffset : binding.ByteExtent;
}

[[nodiscard]] bool IsBufferRangeValid(const CpuParameterRecord& parameter,
                                      const CpuPassBinding& binding,
                                      const ResourceView& resource) noexcept
{
    if (resource.IsTexture == true || binding.ByteOffset % CPU_BINDING_ALIGNMENT != 0 ||
        binding.ByteOffset >= resource.ByteExtent || binding.ByteExtent > resource.ByteExtent - binding.ByteOffset)
    {
        return false;
    }
    const usize boundBytes = GetBoundBytes(binding, resource.ByteExtent);
    if (parameter.Kind == CpuParameterKind::ConstantBuffer)
    {
        return boundBytes >= parameter.ElementStride;
    }
    const usize unit =
        parameter.Kind == CpuParameterKind::StructuredBuffer ? parameter.ElementStride : RAW_BUFFER_WORD_BYTES;
    return boundBytes % unit == 0;
}

[[nodiscard]] bool IsTextureBindingValid(const CpuParameterRecord& parameter,
                                         const CpuPassBinding& binding,
                                         const ResourceView& resource) noexcept
{
    const CpuTextureFormat format = resource.Texture.Format;
    if (resource.IsTexture == false || binding.ByteOffset != 0 || binding.ByteExtent != 0 ||
        internal::GetComponentType(format) != parameter.Component)
    {
        return false;
    }
    if (parameter.Kind == CpuParameterKind::StorageTexture2D && format == CpuTextureFormat::Depth32Float)
    {
        return false;
    }
    return parameter.Format == CpuTextureFormat::Unknown || parameter.Format == format;
}

[[nodiscard]] bool IsSamplerBindingValid(const CpuPassBinding& binding) noexcept
{
    const CpuSamplerDescription& sampler = binding.Sampler;
    return binding.Resource == CpuResource{} && binding.ReadVersion == CPU_NO_VERSION &&
           binding.WriteVersion == CPU_NO_VERSION && binding.ByteOffset == 0 && binding.ByteExtent == 0 &&
           sampler.Filter <= CpuSamplerFilter::Linear && sampler.MipFilter <= CpuSamplerMipFilter::Linear &&
           sampler.HorizontalAddress <= CpuSamplerAddress::Repeat &&
           sampler.VerticalAddress <= CpuSamplerAddress::Repeat &&
           foundation::math::IsFinite(sampler.MinimumLevel) == true &&
           foundation::math::IsFinite(sampler.MaximumLevel) == true && sampler.MinimumLevel <= sampler.MaximumLevel;
}

[[nodiscard]] CpuGraphStatus ValidateBinding(const CpuResourceStore& store,
                                             const CpuParameterRecord& parameter,
                                             const CpuPassBinding& binding) noexcept
{
    if (parameter.Kind == CpuParameterKind::Sampler)
    {
        return IsSamplerBindingValid(binding) == true ? CpuGraphStatus::Success : CpuGraphStatus::InvalidBinding;
    }
    ResourceView resource;
    if (CpuResourceStoreAccess::FindResource(store, binding.Resource, resource) == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    const bool isWritten = parameter.Access == CpuResourceAccess::ReadWrite;
    const bool hasRequiredVersion =
        isWritten == true ? binding.WriteVersion != CPU_NO_VERSION
                          : binding.ReadVersion != CPU_NO_VERSION && binding.WriteVersion == CPU_NO_VERSION;
    const bool isShapeValid = IsBuffer(parameter.Kind) == true ? IsBufferRangeValid(parameter, binding, resource)
                                                               : IsTextureBindingValid(parameter, binding, resource);
    return hasRequiredVersion == true && isShapeValid == true ? CpuGraphStatus::Success
                                                              : CpuGraphStatus::InvalidBinding;
}

[[nodiscard]] CpuGraphStatus ValidateGroups(const CpuPass& pass, const CpuExecutorLimits& limits) noexcept
{
    const CpuLayoutHeader& header = pass.KernelOrNull->GetHeader();
    const CpuGroupRange& groups = pass.Dispatch.Groups;
    uint64 groupCount = 1;
    for (uint32 axis = 0; axis < CPU_GROUP_RANGE_DIMENSIONS; ++axis)
    {
        if (uint64{groups.End[axis]} * header.GroupSize[axis] > INVOCATION_LIMIT ||
            foundation::TryMultiply(groupCount, uint64{groups.End[axis] - groups.Start[axis]}, groupCount) == false)
        {
            return CpuGraphStatus::InvalidDispatch;
        }
    }
    return groupCount <= limits.MaxGroupsPerPass ? CpuGraphStatus::Success : CpuGraphStatus::BudgetExceeded;
}

/// Check one pass and lease its versions. Reads come first, so a pass cannot read a version that it writes.
[[nodiscard]] CpuGraphStatus PlanPass(CpuResourceStore& inoutStore,
                                      const CpuPass& pass,
                                      const CpuExecutorLimits& limits,
                                      uint32& outFailedBinding) noexcept
{
    if (pass.KernelOrNull == nullptr || pass.Bindings.IsValid() == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    const CpuKernel& kernel = *pass.KernelOrNull;
    if (kernel.IsPrepared() == false)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (IsCpuDispatchRecordValid(pass.Dispatch) == false)
    {
        return CpuGraphStatus::InvalidDispatch;
    }
    if (std::memcmp(pass.Dispatch.LayoutDigest, kernel.GetHeader().LayoutDigest, IDENTITY_BYTES) != 0)
    {
        return CpuGraphStatus::IncompatibleKernel;
    }
    const BorrowedView<const CpuParameterRecord> parameters = kernel.GetParameters();
    if (pass.Bindings.GetSize() != parameters.GetSize() || pass.Dispatch.BindingCount != parameters.GetSize())
    {
        return CpuGraphStatus::InvalidBinding;
    }
    CpuGraphStatus status = ValidateGroups(pass, limits);
    const uint32 bindingCount = pass.Dispatch.BindingCount;
    for (uint32 index = 0; index < bindingCount && status == CpuGraphStatus::Success; ++index)
    {
        const CpuPassBinding& binding = pass.Bindings[index];
        status = ValidateBinding(inoutStore, parameters[index], binding);
        for (uint32 other = 0; other < index && status == CpuGraphStatus::Success; ++other)
        {
            const bool isWrittenTwice = binding.WriteVersion != CPU_NO_VERSION &&
                                        pass.Bindings[other].WriteVersion != CPU_NO_VERSION &&
                                        pass.Bindings[other].Resource == binding.Resource;
            status = isWrittenTwice == true ? CpuGraphStatus::InvalidBinding : status;
        }
        if (status == CpuGraphStatus::Success && binding.ReadVersion != CPU_NO_VERSION)
        {
            status = CpuResourceStoreAccess::PlanRead(inoutStore,
                                                      { .Resource = binding.Resource, .Version = binding.ReadVersion });
        }
        outFailedBinding = status == CpuGraphStatus::Success ? CPU_NO_INDEX : index;
    }
    for (uint32 index = 0; index < bindingCount && status == CpuGraphStatus::Success; ++index)
    {
        const CpuPassBinding& binding = pass.Bindings[index];
        if (binding.WriteVersion != CPU_NO_VERSION)
        {
            status = CpuResourceStoreAccess::PlanWrite(inoutStore,
                                                       {
                                                           .Resource = binding.Resource,
                                                           .Version = binding.WriteVersion,
                                                       });
            outFailedBinding = status == CpuGraphStatus::Success ? CPU_NO_INDEX : index;
        }
    }
    return status;
}

#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(push)
// C4324 describes the deliberate padding that aligns the global parameter block for the kernel.
#    pragma warning(disable : 4324)
#endif
/// Host objects of one executing pass: the kernel's globals block, texture views and storage-texture working texels.
class BoundPass final
{
public:
    explicit BoundPass(CpuResourceStore& inoutStore) noexcept : mStore(inoutStore)
    {
        mScratch.Fill(NO_SCRATCH);
    }
    BoundPass(const BoundPass&) = delete;
    BoundPass& operator=(const BoundPass&) = delete;
    BoundPass(BoundPass&&) = delete;
    BoundPass& operator=(BoundPass&&) = delete;
    ~BoundPass() noexcept
    {
        for (const uint32 scratch : mScratch)
        {
            if (scratch != NO_SCRATCH)
            {
                CpuResourceStoreAccess::ReleaseScratch(mStore, scratch);
            }
        }
    }

    /// Acquire output storage and fill every global slot.
    [[nodiscard]] CpuGraphStatus Bind(const CpuPass& pass, uint32& outFailedBinding) noexcept
    {
        const BorrowedView<const CpuParameterRecord> parameters = pass.KernelOrNull->GetParameters();
        for (uint32 index = 0; index < pass.Dispatch.BindingCount; ++index)
        {
            const CpuGraphStatus status = bindParameter(parameters[index], pass.Bindings[index], index);
            if (status != CpuGraphStatus::Success)
            {
                outFailedBinding = index;
                return status;
            }
        }
        return CpuGraphStatus::Success;
    }

    /// Encode the working texels of storage textures into their new versions.
    void StoreTextures(const CpuPass& pass) noexcept
    {
        const BorrowedView<const CpuParameterRecord> parameters = pass.KernelOrNull->GetParameters();
        for (uint32 index = 0; index < pass.Dispatch.BindingCount; ++index)
        {
            if (mScratch[index] == NO_SCRATCH)
            {
                continue;
            }
            const CpuPassBinding& binding = pass.Bindings[index];
            ResourceView resource;
            LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(mStore, binding.Resource, resource) == true);
            internal::EncodeStorageTexels(
                resource.Texture,
                parameters[index].ComponentCount,
                CpuResourceStoreAccess::GetScratch(mStore, mScratch[index]),
                CpuResourceStoreAccess::GetData(mStore,
                                                { .Resource = binding.Resource, .Version = binding.WriteVersion }));
        }
    }

    [[nodiscard]] void* GetGlobals() noexcept
    {
        return mGlobals.GetData();
    }

private:
    /// Every slot starts with an address; only a structured or raw buffer slot also holds a count.
    void storeSlot(const CpuParameterRecord& parameter, const void* address, usize count = 0) noexcept
    {
        const internal::ShaderBufferSlot slot{ .DataOrNull = address, .Count = count };
        LUDUS_ASSERT(parameter.GlobalBytes <= sizeof(slot) &&
                     parameter.GlobalOffset + parameter.GlobalBytes <= mGlobals.GetSize());
        std::memcpy(mGlobals.GetData() + parameter.GlobalOffset, &slot, parameter.GlobalBytes);
    }

    [[nodiscard]] CpuGraphStatus
    bindParameter(const CpuParameterRecord& parameter, const CpuPassBinding& binding, uint32 index) noexcept
    {
        if (parameter.Kind == CpuParameterKind::Sampler)
        {
            storeSlot(parameter, &binding.Sampler);
            return CpuGraphStatus::Success;
        }
        CpuResourceVersion version{ .Resource = binding.Resource, .Version = binding.ReadVersion };
        if (parameter.Access == CpuResourceAccess::ReadWrite)
        {
            version.Version = binding.WriteVersion;
            const CpuGraphStatus status = CpuResourceStoreAccess::BeginWrite(mStore, version, binding.ReadVersion);
            if (status != CpuGraphStatus::Success)
            {
                return status;
            }
        }
        ResourceView resource;
        LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(mStore, binding.Resource, resource) == true);
        uint8* data = CpuResourceStoreAccess::GetData(mStore, version);
        if (parameter.Kind == CpuParameterKind::StorageTexture2D)
        {
            return bindStorageTexture(parameter, resource, data, index);
        }
        if (parameter.Kind == CpuParameterKind::Texture2D)
        {
            mSampledTextures[index].Bind(resource.Texture, data);
            // The kernel receives the interface address, not the address of the implementing view.
            storeSlot(parameter, static_cast<const internal::ShaderTexture*>(&mSampledTextures[index]));
            return CpuGraphStatus::Success;
        }
        data += binding.ByteOffset;
        if (parameter.Kind == CpuParameterKind::ConstantBuffer)
        {
            storeSlot(parameter, data);
            return CpuGraphStatus::Success;
        }
        const usize boundBytes = GetBoundBytes(binding, resource.ByteExtent);
        storeSlot(parameter, data, boundBytes / parameter.ElementStride);
        return CpuGraphStatus::Success;
    }

    [[nodiscard]] CpuGraphStatus bindStorageTexture(const CpuParameterRecord& parameter,
                                                    const ResourceView& resource,
                                                    const uint8* encoded,
                                                    uint32 index) noexcept
    {
        const CpuTextureDescription& texture = resource.Texture;
        usize scratchBytes = usize{texture.Width} * texture.Height;
        if (foundation::TryMultiply(scratchBytes, usize{parameter.ComponentCount} * sizeof(uint32), scratchBytes) ==
            false)
        {
            return CpuGraphStatus::BudgetExceeded;
        }
        const CpuGraphStatus status = CpuResourceStoreAccess::AcquireScratch(mStore, scratchBytes, mScratch[index]);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
        uint8* texels = CpuResourceStoreAccess::GetScratch(mStore, mScratch[index]);
        internal::DecodeStorageTexels(texture, parameter.ComponentCount, encoded, texels);
        mStorageTextures[index].Bind(texture, parameter.ComponentCount, texels);
        storeSlot(parameter, static_cast<const internal::ShaderTexture*>(&mStorageTextures[index]));
        return CpuGraphStatus::Success;
    }

    CpuResourceStore& mStore;
    alignas(CPU_BINDING_ALIGNMENT) StaticArray<uint8, MAX_CPU_GLOBAL_BYTES> mGlobals{};
    StaticArray<internal::SampledTextureView, MAX_CPU_BINDINGS> mSampledTextures{};
    StaticArray<internal::StorageTextureView, MAX_CPU_BINDINGS> mStorageTextures{};
    StaticArray<uint32, MAX_CPU_BINDINGS> mScratch{};
};
#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(pop)
#endif

/// End every use of a pass. The dispatch has been joined, so its storage may be reused.
void EndPassUses(CpuResourceStore& inoutStore, const CpuPass& pass) noexcept
{
    for (const CpuPassBinding& binding : pass.Bindings)
    {
        if (binding.ReadVersion != CPU_NO_VERSION)
        {
            CpuResourceStoreAccess::EndUse(inoutStore,
                                           {
                                               .Resource = binding.Resource,
                                               .Version = binding.ReadVersion,
                                           });
        }
        if (binding.WriteVersion != CPU_NO_VERSION)
        {
            CpuResourceStoreAccess::EndUse(inoutStore,
                                           {
                                               .Resource = binding.Resource,
                                               .Version = binding.WriteVersion,
                                           });
        }
    }
}

[[nodiscard]] CpuGraphStatus PlanExecution(CpuResourceStore& inoutStore,
                                           const CpuPlan& plan,
                                           const CpuExecutorLimits& limits,
                                           CpuExecutionReport& inoutReport) noexcept
{
    for (uint32 index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const CpuGraphStatus status = PlanPass(inoutStore, plan.Passes[index], limits, inoutReport.FailedBinding);
        if (status != CpuGraphStatus::Success)
        {
            inoutReport.FailedPass = index;
            return status;
        }
    }
    for (const CpuResourceVersion& version : plan.Exports)
    {
        const CpuGraphStatus status = CpuResourceStoreAccess::PlanExport(inoutStore, version);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    return CpuGraphStatus::Success;
}
} // namespace

CpuGraphStatus CpuGraphExecutor::Initialize(const CpuExecutorLimits& limits) noexcept
{
    if (mIsInitialized == true)
    {
        return CpuGraphStatus::AlreadyInitialized;
    }
    if (limits.MaxPasses == 0 || limits.MaxPasses > MAX_CPU_PASSES || limits.MaxGroupsPerPass == 0 ||
        limits.GroupsPerRange == 0)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    const JobStatus status = mJobGraph.Initialize({ .MaxJobs = internal::MAX_DISPATCH_JOBS, .MaxDependencies = 0 });
    if (status != JobStatus::Ok)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    mLimits = limits;
    mIsInitialized = true;
    return CpuGraphStatus::Success;
}

CpuGraphStatus
CpuGraphExecutor::Execute(CpuResourceStore& inoutStore, const CpuPlan& plan, CpuExecutionReport& outReport) noexcept
{
    outReport = {};
    if (mIsInitialized == false || CpuResourceStoreAccess::IsInitialized(inoutStore) == false)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (plan.Passes.IsValid() == false || plan.Exports.IsValid() == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    if (plan.Passes.GetSize() > mLimits.MaxPasses)
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    CpuResourceStoreAccess::BeginPlan(inoutStore);
    CpuGraphStatus status = PlanExecution(inoutStore, plan, mLimits, outReport);
    for (uint32 index = 0; index < plan.Passes.GetSize() && status == CpuGraphStatus::Success; ++index)
    {
        status = executePass(inoutStore, plan, plan.Passes[index], outReport);
        if (status == CpuGraphStatus::Success)
        {
            ++outReport.CompletedPassCount;
        }
        else
        {
            outReport.FailedPass = index;
        }
    }
    if (status != CpuGraphStatus::Success)
    {
        CpuResourceStoreAccess::RollBackPlan(inoutStore);
        return status;
    }
    for (const CpuResourceVersion& version : plan.Exports)
    {
        CpuResourceStoreAccess::PublishExport(inoutStore, version);
    }
    return CpuGraphStatus::Success;
}

CpuGraphStatus CpuGraphExecutor::executePass(CpuResourceStore& inoutStore,
                                             const CpuPlan& plan,
                                             const CpuPass& pass,
                                             CpuExecutionReport& inoutReport) noexcept
{
    BoundPass bound(inoutStore);
    CpuGraphStatus status = bound.Bind(pass, inoutReport.FailedBinding);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    const internal::DispatchDescription dispatch
    {
        .EntryPoints = pass.KernelOrNull->GetEntryPoints(),
        .Groups = pass.Dispatch.Groups,
        .GlobalsOrNull = bound.GetGlobals(),
        .GroupsPerRange = mLimits.GroupsPerRange,
        .Cancellation = plan.Cancellation,
    };
    status = internal::RunDispatch(dispatch, mJobGraph, plan.JobSystemOrNull, inoutReport);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    bound.StoreTextures(pass);
    EndPassUses(inoutStore, pass);
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::render_graph_cpu
