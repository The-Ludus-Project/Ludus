#include "../src/internal/gpu_denoiser.h"
#include "../src/internal/graph_executors.hpp"
#include "../src/internal/render_graph_deferred.h"
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/graph_executors.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::renderer
{
namespace
{
using content::render_graph_format::ShaderTarget;
using foundation::StaticArray;
using foundation::uint32;
constexpr uint32 WGSL = 1U << static_cast<uint32>(ShaderTarget::Wgsl);
constexpr uint32 SPIRV = 1U << static_cast<uint32>(ShaderTarget::Spirv);
constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = WGSL | SPIRV };
constexpr GraphPassRequirements RASTER
{
    .Requirements = PORTABLE,
    .Operation = GraphOperation::Raster,
    .HasCpuArtifact = true,
    .ArtifactMask = WGSL,
};
constexpr foundation::Sha256Digest IDENTITY{{1}};

TEST_CASE("Graph eligibility visits live passes on the CPU without a GPU session", "[graph-executors]")
{
    StaticArray<GraphPassRequirements, 2> passes{RASTER, { .Requirements = PORTABLE }};
    passes[0].Requirements.IsFloat64Required = true;
    const GraphExecutorPlan plan{IDENTITY, PORTABLE, passes};
    GraphEligibility result;
    GraphExecutorRequest request{ .IsCpuAllowed = true };
    REQUIRE(DescribeGraphExecutors(plan, request, result) == GraphEligibilityStatus::Ready);
    CHECK(result.ExecutorCount == 1);
    CHECK(result.Executors[0].IsCpu == true);
    CHECK(IsGraphInventoryCurrent(result, IDENTITY) == true);
    CHECK(IsGraphInventoryCurrent(result, {}) == false);
    request.HasCpuFloat64 = false;
    passes[1].Operation = GraphOperation::Present;
    REQUIRE(DescribeGraphExecutors(plan, request, result) == GraphEligibilityStatus::NoCandidate);
    CHECK(result.Decisions[0][0] == GraphExclusion::Float64);
    CHECK(result.Decisions[1][0] == GraphExclusion::Presentation);
    passes[0].Requirements.IsFloat64Required = false;
    passes[0].HasCpuArtifact = false;
    passes[1].Requirements.IsInlineQueryRequired = true;
    REQUIRE(DescribeGraphExecutors(plan, request, result) == GraphEligibilityStatus::NoCandidate);
    CHECK(result.Decisions[0][0] == GraphExclusion::Artifact);
    CHECK(result.Decisions[1][0] == GraphExclusion::InlineQueries);
    CHECK(DescribeGraphExecutors(plan, {}, result) == GraphEligibilityStatus::InvalidRequest);
    CHECK(DescribeGraphExecutors({IDENTITY, PORTABLE, {nullptr, 1}}, request, result) ==
          GraphEligibilityStatus::InvalidRequest);
    const StaticArray<rhi::DeviceHandle, MAX_GRAPH_EXECUTORS> tooManyDevices{};
    CHECK(DescribeGraphExecutors(plan,
                                 {
                                     .Devices = tooManyDevices,
                                 },
                                 result) == GraphEligibilityStatus::InvalidRequest);
    CHECK(result.PassCount == 2);
}

TEST_CASE("Graph eligibility separates RHI generations from physical adapters", "[graph-executors]")
{
    GraphExecutor first;
    first.Kind = rhi::AdapterKind::Integrated;
    first.Adapter.Bytes[0] = 1;
    GraphExecutor second = first;
    second.Adapter.DriverId = 2;
    CHECK(CompareGraphAdapters(first, second) == GraphAdapterRelation::Same);
    second.Adapter.Bytes[0] = 2;
    CHECK(CompareGraphAdapters(first, second) == GraphAdapterRelation::Distinct);
    second.Kind = rhi::AdapterKind::Virtual;
    CHECK(CompareGraphAdapters(first, second) == GraphAdapterRelation::Unknown);
    second.Adapter = {};
    CHECK(CompareGraphAdapters(first, second) == GraphAdapterRelation::Unknown);
}

TEST_CASE("Graph candidates require local features, complete artifacts, limits and the right surface",
          "[graph-executors]")
{
    GraphPassRequirements pass = RASTER;
    GraphExecutor device;
    device.Enabled.PortableRaster = true;
    const auto check = [&]() { return internal::CheckGraphExecutor(PORTABLE, pass, device); };
    CHECK(check() == GraphExclusion::Artifact);
    pass.ArtifactMask = SPIRV;
    CHECK(check() == GraphExclusion::None);
    CHECK(internal::CheckGraphExecutor({ .TargetMask = WGSL }, pass, device) == GraphExclusion::Configuration);
    pass.Requirements.IsFloat64Required = true;
    CHECK(check() == GraphExclusion::Float64);
    device.Enabled.HasShaderFloat64 = true;
    pass.Operation = GraphOperation::Compute;
    pass.Requirements.IsInlineQueryRequired = true;
    device.Enabled.RayQueries = true;
    CHECK(check() == GraphExclusion::InlineQueries);
    device.Rays.InlineQueries = true;
    CHECK(check() == GraphExclusion::InlineQueries);
    device.Rays.StaticTriangles = true;
    CHECK(check() == GraphExclusion::Operation);
    device.Enabled.Compute = true;
    pass.GroupSize = {8, 8, 1};
    for (uint32& extent : device.Profile.Compute.MaxWorkgroupSize)
    {
        extent = 8;
    }
    for (uint32& groups : device.Profile.Compute.MaxDispatch)
    {
        groups = 1;
    }
    device.Profile.Compute.MaxWorkgroupInvocations = 32;
    CHECK(check() == GraphExclusion::Limit);
    device.Profile.Compute.MaxWorkgroupInvocations = 64;
    // A ray image needs 32 bytes of accumulation storage per pixel even without a graph Buffer.
    pass.LaunchSize = {8, 8, 1};
    constexpr foundation::usize IMAGE_STORAGE_BYTES = foundation::usize{8} * 8 * 32;
    device.Profile.Compute.MaxStorageRange = IMAGE_STORAGE_BYTES - 1;
    CHECK(check() == GraphExclusion::Limit);
    device.Profile.Compute.MaxStorageRange = IMAGE_STORAGE_BYTES;
    CHECK(check() == GraphExclusion::None);
    pass.LaunchSize = {9, 1, 1};
    CHECK(check() == GraphExclusion::Limit);
    pass.WorkItems = 8;
    CHECK(check() == GraphExclusion::None);
    pass.WorkItems = 9;
    CHECK(check() == GraphExclusion::Limit);
    pass.WorkItems = 0;
    pass.LaunchSize = {8, 8, 1};
    pass.Requirements.TextureExtent = 1;
    CHECK(check() == GraphExclusion::Limit);
    device.Profile.Raster.MaxTextureDimension2D = 1;
    pass.Operation = GraphOperation::RayPipeline;
    CHECK(check() == GraphExclusion::RayPipeline);
    device.Rays.RayPipelines = true;
    CHECK(check() == GraphExclusion::None);
    GraphShaderLayout& layout = pass.Layouts[static_cast<uint32>(ShaderTarget::Spirv)];
    layout.BindingSpan = 16;
    layout.StorageBindings = 6;
    device.Profile.Interface.MaxBindings = 15;
    CHECK(check() == GraphExclusion::Limit);
    device.Profile.Interface.MaxBindings = 16;
    CHECK(check() == GraphExclusion::Limit);
    device.Profile.Compute.MaxStorageBindings = 6;
    CHECK(check() == GraphExclusion::None);
    pass.Requirements.IsInlineQueryRequired = false;
    device.Rays.InlineQueries = false;
    layout.HasRayScene = true;
    CHECK(check() == GraphExclusion::InlineQueries);
    layout.HasRayScene = false;
    pass.LaunchSize = {9, 1, 1};
    CHECK(check() == GraphExclusion::Limit);
    pass.Operation = GraphOperation::Present;
    CHECK(check() == GraphExclusion::Presentation);
    device.HasPresentation = true;
    CHECK(check() == GraphExclusion::None);
}

TEST_CASE("Raster candidates need the profile that the renderer admits", "[graph-executors]")
{
    GraphPassRequirements pass = RASTER;
    pass.ArtifactMask = SPIRV;
    GraphExecutor device;
    device.Enabled.PortableRaster = true;
    const auto check = [&]() { return internal::CheckGraphExecutor(PORTABLE, pass, device); };
    rhi::FormatCapabilities& ldr =
        device.Profile.Formats[static_cast<foundation::usize>(rhi::RasterFormat::Rgba8Unorm)];
    rhi::FormatCapabilities& hdr =
        device.Profile.Formats[static_cast<foundation::usize>(rhi::RasterFormat::Rgba16Float)];
    REQUIRE(check() == GraphExclusion::None);

    pass.Requirements.SampleCount = 4;
    ldr.SampleCounts = 1;
    CHECK(check() == GraphExclusion::Operation);
    ldr.SampleCounts = 1 | 4;
    CHECK(check() == GraphExclusion::None);
    // Each format has its own sample counts.
    pass.Requirements.IsHdrTargetRequired = true;
    hdr.Uses.ColorAttachment = true;
    CHECK(check() == GraphExclusion::Operation);
    pass.Requirements.SampleCount = 1;
    CHECK(check() == GraphExclusion::None);
    hdr.Uses.ColorAttachment = false;
    CHECK(check() == GraphExclusion::Operation);

    pass.Requirements.IsHdrTargetRequired = false;
    pass.Requirements.IsDeferredRequired = true;
    CHECK(check() == GraphExclusion::Operation);
    device.Profile.Interface.MaxColorAttachments = DEFERRED_TARGET_COUNT;
    device.Profile.Interface.MaxBindings = DEFERRED_BINDING_COUNT;
    device.Profile.Compute.MaxStorageBindings = 2;
    device.Profile.Compute.MaxStorageRange = static_cast<uint32>(-1);
    hdr.DepthSampled = true;
    hdr.AttachmentViews = true;
    CHECK(check() == GraphExclusion::Operation);
    hdr.Uses.ColorAttachment = true;
    CHECK(check() == GraphExclusion::None);

    pass.Requirements.IsDenoisingRequired = true;
    CHECK(check() == (internal::IsGpuDenoisingAvailable() == true ? GraphExclusion::None : GraphExclusion::Operation));
}

TEST_CASE("Graph inventory freezes allowed owner generations and rejects stale handles", "[graph-executors]")
{
    rhi::Shutdown();
    rhi::reference::Reset();
    rhi::reference::ProfileAvailable = true;
    rhi::backend::ImmediateError = rhi::StartupError::None;
    rhi::backend::NextFrame = rhi::FrameStatus::Ready;
    rhi::backend::ActiveKind = rhi::Backend::WebGPU;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, {}, {}, device, surface) == rhi::DeviceStatus::Pending);
    rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
    StaticArray<GraphPassRequirements, 2> passes{RASTER, RASTER};
    passes[0].HasCpuArtifact = false;
    passes[1].Requirements.IsFloat64Required = true;
    passes[1].ArtifactMask = 0;
    const GraphExecutorPlan plan{IDENTITY, PORTABLE, passes};
    const GraphExecutorRequest request{ .IsCpuAllowed = true, .Devices = {&device, 1} };
    GraphEligibility result;
    REQUIRE(DescribeGraphExecutors(plan, request, result) == GraphEligibilityStatus::Ready);
    REQUIRE(result.ExecutorCount == 2);
    CHECK(result.Decisions[0][0] == GraphExclusion::Artifact);
    CHECK(result.Decisions[0][1] == GraphExclusion::None);
    CHECK(result.Decisions[1][0] == GraphExclusion::None);
    CHECK(result.Decisions[1][1] != GraphExclusion::None);
    CHECK(IsGraphInventoryCurrent(result, IDENTITY) == true);
    const StaticArray<rhi::DeviceHandle, 2> repeated{device, device};
    CHECK(DescribeGraphExecutors(plan, { .Devices = repeated }, result) == GraphEligibilityStatus::InvalidRequest);
    rhi::Shutdown();
    CHECK(IsGraphInventoryCurrent(result, IDENTITY) == false);
    CHECK(DescribeGraphExecutors(plan, request, result) == GraphEligibilityStatus::StaleOwner);
    CHECK(result.ExecutorCount == 2);
}
} // namespace
} // namespace ludus::graphics::renderer
