#include "internal/graph_executors.hpp"
#include "internal/external_input.h"
#include "internal/gpu_denoiser.h"
#include "internal/gpu_preview_data.h"
#include "internal/render_graph_deferred.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/spatial_upscale.h>

namespace ludus::graphics::renderer
{
namespace
{
using foundation::uint32;
using foundation::usize;

bool IsPhysical(rhi::AdapterKind kind) noexcept
{
    return kind == rhi::AdapterKind::Integrated || kind == rhi::AdapterKind::Discrete;
}

bool HasSurface(rhi::DeviceHandle device, rhi::SurfaceHandle surface) noexcept
{
    rhi::SurfaceInfo information;
    return rhi::GetSurfaceInfo(device, surface, information) == rhi::DeviceStatus::Ready &&
           information.State == rhi::SurfaceState::Ready && information.System != platform::WindowSystem::Headless;
}

bool ReadExecutor(rhi::DeviceHandle device, rhi::SurfaceHandle surface, GraphExecutor& outExecutor) noexcept
{
    rhi::DeviceInfo information;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready || information.FrameOpen == true)
    {
        return false;
    }
    outExecutor.Device = device;
    outExecutor.Backend = information.Startup.SelectedBackend;
    outExecutor.Adapter = information.Adapter.Identity;
    outExecutor.Kind = information.Adapter.Kind;
    outExecutor.Enabled = information.Enabled;
    outExecutor.Profile = information.Profile;
    outExecutor.HasPresentation = surface != rhi::SurfaceHandle{} && HasSurface(device, surface) == true;
    rhi::SpatialUpscaleCapabilities spatial;
    outExecutor.HasMetalFxSpatial = rhi::GetSpatialUpscaleCapabilities(device, spatial) == rhi::RasterStatus::Ready &&
                                    spatial.IsMetalFxSpatialSupported == true;
    return information.Enabled.RayQueries == false ||
           rhi::GetRayCapabilities(device, outExecutor.Rays) == rhi::RasterStatus::Ready;
}

// The renderer refuses the same missing profiles when it loads a graph package.
bool HasRasterProfile(const GraphRequirements& requirements, const rhi::DeviceProfile& profile) noexcept
{
    const rhi::FormatCapabilities& hdr = profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba16Float)];
    const rhi::FormatCapabilities& color = requirements.IsHdrTargetRequired == true
                                               ? hdr
                                               : profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba8Unorm)];
    return (requirements.IsDeferredRequired == false || internal::HasDeferredProfile(profile, hdr) == true) &&
           (requirements.IsHdrTargetRequired == false || hdr.Uses.ColorAttachment == true) &&
           (requirements.SampleCount <= 1 || (color.SampleCounts & requirements.SampleCount) != 0) &&
           (requirements.IsDenoisingRequired == false || internal::IsGpuDenoisingAvailable() == true);
}

GraphExclusion
CheckRequirements(const GraphRequirements& requirements, const GraphExecutor& executor, uint32 target) noexcept
{
    if (requirements.IsFloat64Required == true && executor.Enabled.HasShaderFloat64 == false)
    {
        return GraphExclusion::Float64;
    }
    if (requirements.IsInlineQueryRequired == true &&
        (executor.Enabled.RayQueries == false || executor.Rays.StaticTriangles == false ||
         executor.Rays.InlineQueries == false))
    {
        return GraphExclusion::InlineQueries;
    }
    if (requirements.IsRayPipelineRequired == true &&
        (executor.Enabled.RayQueries == false || executor.Rays.RayPipelines == false))
    {
        return GraphExclusion::RayPipeline;
    }
    if (executor.IsCpu == true)
    {
        return requirements.CanRunOnCpu == true ? GraphExclusion::None : GraphExclusion::Operation;
    }
    if ((requirements.TargetMask & target) == 0)
    {
        return GraphExclusion::Operation;
    }
    const rhi::DeviceProfile& profile = executor.Profile;
    if (HasRasterProfile(requirements, profile) == false)
    {
        return GraphExclusion::Operation;
    }
    if (requirements.TextureExtent > profile.Raster.MaxTextureDimension2D ||
        requirements.StorageBytes > profile.Compute.MaxStorageRange ||
        requirements.StorageBytes > profile.Raster.MaxBufferSize ||
        requirements.Bindings > profile.Interface.MaxBindings)
    {
        return GraphExclusion::Limit;
    }
    return GraphExclusion::None;
}

// Every ray image pass allocates this buffer, whether or not the graph accumulates.
bool HasImageStorage(const GraphPassRequirements& pass, const rhi::ComputeCapabilities& compute) noexcept
{
    const foundation::uint64 pixels = foundation::uint64{pass.LaunchSize[0]} * pass.LaunchSize[1];
    return pass.WorkItems != 0 || pixels <= compute.MaxStorageRange / LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES;
}

bool IsWorkgroupSupported(const GraphPassRequirements& pass, const rhi::ComputeCapabilities& compute) noexcept
{
    GraphDispatchDimensions launch = pass.LaunchSize;
    if (pass.WorkItems != 0)
    {
        launch = {internal::GetSceneWorkRowWidth(pass.WorkItems), internal::GetSceneWorkRowCount(pass.WorkItems), 1};
    }
    uint32 remaining = compute.MaxWorkgroupInvocations;
    for (usize axis = 0; axis < pass.GroupSize.GetSize(); ++axis)
    {
        const uint32 extent = pass.GroupSize[axis];
        if (extent == 0 || extent > compute.MaxWorkgroupSize[axis] || extent > remaining || launch[axis] == 0 ||
            (launch[axis] - 1) / extent + 1 > compute.MaxDispatch[axis])
        {
            return false;
        }
        remaining /= extent;
    }
    return true;
}
} // namespace

GraphAdapterRelation CompareGraphAdapters(const GraphExecutor& first, const GraphExecutor& second) noexcept
{
    if (first.IsCpu == true || second.IsCpu == true || first.Adapter.IsAutomatic() == true ||
        second.Adapter.IsAutomatic() == true || first.Adapter.Api != second.Adapter.Api)
    {
        return GraphAdapterRelation::Unknown;
    }
    // A different Vulkan driver on the same UUID is not a second GPU.
    if (first.Adapter.Bytes == second.Adapter.Bytes)
    {
        return GraphAdapterRelation::Same;
    }
    return IsPhysical(first.Kind) == true && IsPhysical(second.Kind) == true ? GraphAdapterRelation::Distinct
                                                                             : GraphAdapterRelation::Unknown;
}

GraphExclusion internal::CheckGraphExecutor(const GraphRequirements& configuration,
                                            const GraphPassRequirements& pass,
                                            const GraphExecutor& executor) noexcept
{
    const uint32 index = static_cast<uint32>(GetShaderTarget(executor.Backend));
    const uint32 target = executor.IsCpu == true ? 0 : uint32{1} << index;
    if (CheckRequirements(configuration, executor, target) != GraphExclusion::None)
    {
        return GraphExclusion::Configuration;
    }
    const GraphExclusion exclusion = CheckRequirements(pass.Requirements, executor, target);
    if (exclusion != GraphExclusion::None)
    {
        return exclusion;
    }
    if (executor.IsCpu == false)
    {
        const GraphShaderLayout& layout = pass.Layouts[index];
        if (layout.BindingSpan > executor.Profile.Interface.MaxBindings ||
            layout.StorageBindings > executor.Profile.Compute.MaxStorageBindings)
        {
            return GraphExclusion::Limit;
        }
        if (layout.HasRayScene == true &&
            (executor.Enabled.RayQueries == false || executor.Rays.StaticTriangles == false ||
             executor.Rays.InlineQueries == false))
        {
            return GraphExclusion::InlineQueries;
        }
    }
    switch (pass.Operation)
    {
        case GraphOperation::Present:
            return executor.HasPresentation == true ? GraphExclusion::None : GraphExclusion::Presentation;
        case GraphOperation::MetalFxSpatial:
            return executor.HasMetalFxSpatial == true ? GraphExclusion::None : GraphExclusion::Operation;
        case GraphOperation::BuiltIn:
            return GraphExclusion::None;
        case GraphOperation::Raster:
            if (executor.IsCpu == false && executor.Enabled.PortableRaster == false)
            {
                return GraphExclusion::Operation;
            }
            break;
        case GraphOperation::RayPipeline:
            if (executor.Enabled.RayQueries == false || executor.Rays.RayPipelines == false)
            {
                return GraphExclusion::RayPipeline;
            }
            [[fallthrough]];
        case GraphOperation::Compute:
            if (executor.IsCpu == false)
            {
                if (executor.Enabled.Compute == false)
                {
                    return GraphExclusion::Operation;
                }
                if (IsWorkgroupSupported(pass, executor.Profile.Compute) == false ||
                    HasImageStorage(pass, executor.Profile.Compute) == false)
                {
                    return GraphExclusion::Limit;
                }
            }
            break;
        default:
            return GraphExclusion::Operation;
    }
    const bool hasArtifact = executor.IsCpu == true ? pass.HasCpuArtifact : (pass.ArtifactMask & target) != 0;
    return hasArtifact == true ? GraphExclusion::None : GraphExclusion::Artifact;
}

GraphEligibilityStatus DescribeGraphExecutors(const GraphExecutorPlan& plan,
                                              const GraphExecutorRequest& request,
                                              GraphEligibility& outEligibility) noexcept
{
    if (plan.Identity == foundation::Sha256Digest{} || plan.Passes.IsValid() == false ||
        plan.Passes.IsEmpty() == true || plan.Passes.GetSize() > MAX_GRAPH_OPERATIONS ||
        request.Devices.IsValid() == false || request.Devices.GetSize() > rhi::MAX_DEVICE_OWNERS ||
        (request.IsCpuAllowed == false && request.Devices.IsEmpty() == true))
    {
        return GraphEligibilityStatus::InvalidRequest;
    }
    GraphEligibility result;
    result.Identity = plan.Identity;
    result.PassCount = plan.Passes.GetSize();
    result.Presentation = request.Presentation;
    if (request.IsCpuAllowed == true)
    {
        GraphExecutor& host = result.Executors[result.ExecutorCount++];
        host.IsCpu = true;
        host.Enabled.HasShaderFloat64 = request.HasCpuFloat64;
    }
    bool hasSurface = request.Presentation == rhi::SurfaceHandle{};
    for (const rhi::DeviceHandle device : request.Devices)
    {
        for (usize previous = 0; previous < result.ExecutorCount; ++previous)
        {
            if (result.Executors[previous].IsCpu == false && result.Executors[previous].Device == device)
            {
                return GraphEligibilityStatus::InvalidRequest;
            }
        }
        GraphExecutor& executor = result.Executors[result.ExecutorCount++];
        if (ReadExecutor(device, request.Presentation, executor) == false)
        {
            return GraphEligibilityStatus::StaleOwner;
        }
        hasSurface = hasSurface == true || executor.HasPresentation == true;
    }
    if (hasSurface == false)
    {
        return GraphEligibilityStatus::StaleOwner;
    }
    GraphEligibilityStatus status = GraphEligibilityStatus::Ready;
    for (usize pass = 0; pass < result.PassCount; ++pass)
    {
        result.Operations[pass] = plan.Passes[pass].Operation;
        bool hasCandidate = false;
        for (usize owner = 0; owner < result.ExecutorCount; ++owner)
        {
            const GraphExclusion reason =
                internal::CheckGraphExecutor(plan.Configuration, plan.Passes[pass], result.Executors[owner]);
            result.Decisions[pass][owner] = reason;
            hasCandidate = hasCandidate == true || reason == GraphExclusion::None;
        }
        if (hasCandidate == false)
        {
            status = GraphEligibilityStatus::NoCandidate;
        }
    }
    outEligibility = result;
    return status;
}

bool IsGraphInventoryCurrent(const GraphEligibility& eligibility, const foundation::Sha256Digest& identity) noexcept
{
    if (eligibility.Identity != identity || eligibility.ExecutorCount == 0 ||
        eligibility.ExecutorCount > MAX_GRAPH_EXECUTORS)
    {
        return false;
    }
    for (usize index = 0; index < eligibility.ExecutorCount; ++index)
    {
        const GraphExecutor& executor = eligibility.Executors[index];
        if (executor.IsCpu == false)
        {
            bool isFrameOpen = false;
            if (rhi::GetDeviceStatus(executor.Device, isFrameOpen) != rhi::DeviceStatus::Ready || isFrameOpen == true ||
                (executor.HasPresentation == true && HasSurface(executor.Device, eligibility.Presentation) == false))
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::graphics::renderer
