#include <ludus/graphics/render_graph_cpu/executor.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>

#include "internal/dispatch.hpp"
#include "internal/kernel_bindings.hpp"
#include "internal/parallel.hpp"
#include "internal/raster_pass.hpp"
#include "internal/store_access.hpp"
#include "internal/texel_codec.hpp"

#include <cstring>

namespace ludus::graphics::render_graph_cpu
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::uint32;
using foundation::uint64;
using foundation::threading::JobStatus;

namespace
{
/// One past the largest shader invocation coordinate.
constexpr uint64 INVOCATION_LIMIT = uint64{static_cast<uint32>(-1)} + 1U;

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

using foundation::usize;

[[nodiscard]] bool IsStopped(const CpuCancellation& cancellation) noexcept
{
    return cancellation.IsRequestedOrNull != nullptr &&
           cancellation.IsRequestedOrNull(cancellation.ContextOrNull) == true;
}

[[nodiscard]] CpuGraphStatus PlanResolve(CpuResourceStore& inoutStore, const CpuColorResolve& resolve) noexcept
{
    CpuResourceStoreAccess::ResourceView source;
    CpuResourceStoreAccess::ResourceView destination;
    if (CpuResourceStoreAccess::FindResource(inoutStore, resolve.Source.Resource, source) == false ||
        CpuResourceStoreAccess::FindResource(inoutStore, resolve.Destination.Resource, destination) == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    const CpuTextureDescription& texture = destination.Texture;
    if (source.IsTexture == true || destination.IsTexture == false || texture.LevelCount != 1 ||
        (texture.Format != CpuTextureFormat::Rgba8Unorm && texture.Format != CpuTextureFormat::Rgba16Float &&
         texture.Format != CpuTextureFormat::Rgba32Float) ||
        source.ByteExtent != usize{texture.Width} * texture.Height * sizeof(internal::TexelWords))
    {
        return CpuGraphStatus::InvalidBinding;
    }
    const CpuGraphStatus status = CpuResourceStoreAccess::PlanRead(inoutStore, resolve.Source);
    return status == CpuGraphStatus::Success ? CpuResourceStoreAccess::PlanWrite(inoutStore, resolve.Destination)
                                             : status;
}

[[nodiscard]] CpuGraphStatus
RunResolve(CpuResourceStore& inoutStore, const CpuColorResolve& resolve, const CpuCancellation& cancellation) noexcept
{
    const CpuGraphStatus status = CpuResourceStoreAccess::BeginWrite(inoutStore, resolve.Destination, CPU_NO_VERSION);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    CpuResourceStoreAccess::ResourceView destination;
    LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(inoutStore, resolve.Destination.Resource, destination) == true);
    const CpuTextureDescription& texture = destination.Texture;
    const foundation::uint8* source = CpuResourceStoreAccess::GetData(inoutStore, resolve.Source);
    foundation::uint8* output = CpuResourceStoreAccess::GetData(inoutStore, resolve.Destination);
    const uint32 stride = GetCpuTexelBytes(texture.Format);
    for (uint32 y = 0; y < texture.Height; ++y)
    {
        if (IsStopped(cancellation) == true)
        {
            return CpuGraphStatus::Cancelled;
        }
        for (uint32 x = 0; x < texture.Width; ++x)
        {
            internal::TexelWords texel = internal::DecodeTexel(CpuTextureFormat::Rgba32Float, source);
            texel[MAX_CPU_TEXEL_COMPONENTS - 1] = internal::GetBits(1);
            internal::EncodeTexel(texture.Format, texel, output);
            output += stride;
            source += sizeof(texel);
        }
    }
    CpuResourceStoreAccess::EndUse(inoutStore, resolve.Source);
    CpuResourceStoreAccess::EndUse(inoutStore, resolve.Destination);
    return CpuGraphStatus::Success;
}

/// Check one pass and lease its versions. Reads come first, so a pass cannot read a version that it writes.
[[nodiscard]] CpuGraphStatus PlanPass(CpuResourceStore& inoutStore,
                                      const CpuPass& pass,
                                      const CpuExecutorLimits& limits,
                                      CpuExecutionReport& inoutReport) noexcept
{
    if (pass.ResolveOrNull != nullptr)
    {
        return pass.KernelOrNull != nullptr || pass.RasterOrNull != nullptr || pass.Bindings.GetSize() != 0
                   ? CpuGraphStatus::InvalidArgument
                   : PlanResolve(inoutStore, *pass.ResolveOrNull);
    }
    if (pass.RasterOrNull != nullptr)
    {
        return pass.KernelOrNull != nullptr || pass.Bindings.GetSize() != 0
                   ? CpuGraphStatus::InvalidArgument
                   : internal::PlanRasterPass(inoutStore, *pass.RasterOrNull, limits.MaxPrimitivesPerPass, inoutReport);
    }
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
    if (kernel.GetHeader().Stage != CpuStage::Compute ||
        std::memcmp(pass.Dispatch.LayoutDigest, kernel.GetHeader().LayoutDigest, IDENTITY_BYTES) != 0)
    {
        return CpuGraphStatus::IncompatibleKernel;
    }
    const BorrowedView<const CpuParameterRecord> parameters = kernel.GetParameters();
    if (pass.Bindings.GetSize() != parameters.GetSize() || pass.Dispatch.BindingCount != parameters.GetSize())
    {
        return CpuGraphStatus::InvalidBinding;
    }
    CpuGraphStatus status = ValidateGroups(pass, limits);
    if (status == CpuGraphStatus::Success)
    {
        status = internal::PlanKernelReads(inoutStore, kernel, pass.Bindings, inoutReport.FailedBinding);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = internal::PlanKernelWrites(inoutStore, pass.Bindings, inoutReport.FailedBinding);
    }
    return status;
}

[[nodiscard]] CpuGraphStatus PlanExecution(CpuResourceStore& inoutStore,
                                           const CpuPlan& plan,
                                           const CpuExecutorLimits& limits,
                                           CpuExecutionReport& inoutReport) noexcept
{
    for (uint32 index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const CpuGraphStatus status = PlanPass(inoutStore, plan.Passes[index], limits, inoutReport);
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
        limits.GroupsPerRange == 0 || limits.MaxPrimitivesPerPass == 0)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    const JobStatus status = mJobGraph.Initialize({ .MaxJobs = internal::MAX_PARALLEL_JOBS, .MaxDependencies = 0 });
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
    return processPlan(inoutStore, plan, outReport, true);
}

CpuGraphStatus
CpuGraphExecutor::Validate(CpuResourceStore& inoutStore, const CpuPlan& plan, CpuExecutionReport& outReport) noexcept
{
    return processPlan(inoutStore, plan, outReport, false);
}

CpuGraphStatus CpuGraphExecutor::processPlan(CpuResourceStore& inoutStore,
                                             const CpuPlan& plan,
                                             CpuExecutionReport& outReport,
                                             bool shouldExecute) noexcept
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
    if (shouldExecute == false)
    {
        CpuResourceStoreAccess::RollBackPlan(inoutStore);
        return status;
    }
    for (uint32 index = 0; index < plan.Passes.GetSize() && status == CpuGraphStatus::Success; ++index)
    {
        status = executePass(inoutStore, plan, plan.Passes[index], outReport);
        if (status == CpuGraphStatus::Success)
        {
            ++outReport.CompletedPassCount;
            if (plan.Progress.NotifyOrNull != nullptr)
            {
                plan.Progress.NotifyOrNull(plan.Progress.ContextOrNull,
                                           outReport.CompletedPassCount,
                                           static_cast<uint32>(plan.Passes.GetSize()));
            }
            if (IsStopped(plan.Cancellation) == true)
            {
                status = CpuGraphStatus::Cancelled;
            }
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
    if (pass.ResolveOrNull != nullptr)
    {
        return RunResolve(inoutStore, *pass.ResolveOrNull, plan.Cancellation);
    }
    return pass.RasterOrNull == nullptr ? executeDispatch(inoutStore, plan, pass, inoutReport)
                                        : internal::RunRasterPass(inoutStore,
                                                                  *pass.RasterOrNull,
                                                                  plan.Cancellation,
                                                                  mJobGraph,
                                                                  plan.JobSystemOrNull,
                                                                  inoutReport);
}

CpuGraphStatus CpuGraphExecutor::executeDispatch(CpuResourceStore& inoutStore,
                                                 const CpuPlan& plan,
                                                 const CpuPass& pass,
                                                 CpuExecutionReport& inoutReport) noexcept
{
    const CpuKernel& kernel = *pass.KernelOrNull;
    internal::BoundKernel bound(inoutStore);
    CpuGraphStatus status = bound.Bind(kernel, pass.Bindings, inoutReport.FailedBinding);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    const internal::DispatchDescription dispatch
    {
        .EntryPoints = kernel.GetEntryPoints(),
        .Groups = pass.Dispatch.Groups,
        .GlobalsOrNull = bound.GetGlobals().GetData(),
        .GroupsPerRange = mLimits.GroupsPerRange,
        .Cancellation = plan.Cancellation,
    };
    status = internal::RunDispatch(dispatch, mJobGraph, plan.JobSystemOrNull, inoutReport);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    bound.StoreTextures(kernel, pass.Bindings);
    internal::EndKernelUses(inoutStore, pass.Bindings);
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::render_graph_cpu
