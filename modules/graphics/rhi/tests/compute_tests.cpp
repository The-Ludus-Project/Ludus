#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/graph.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend
using namespace ludus::foundation;
using namespace ludus::graphics::rhi;
namespace
{
struct ComputeSession final
{
    DeviceHandle Device;
    SurfaceHandle Surface;
    ComputeSession()
    {
        Shutdown();
        reference::Reset();
        backend::ImmediateError = StartupError::None;
        backend::NextFrame = FrameStatus::Ready;
        backend::ActiveKind = Backend::WebGPU;
        backend::IsSelectionSupported = true;
        DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(CreateDevice({}, {}, description, Device, Surface) == DeviceStatus::Pending);
        internal::Complete(backend::PendingToken, StartupError::None, {4096, 16384});
        DeviceInfo info;
        REQUIRE(GetDeviceInfo(Device, info) == DeviceStatus::Ready);
        REQUIRE(info.Enabled.Compute);
        REQUIRE(info.Enabled.IndirectRendering);
    }
    ~ComputeSession() noexcept
    {
        Shutdown();
    }
};
struct Kernel final
{
    BufferHandle Buffer;
    RasterShaderHandle Shader;
    BindingLayoutHandle Layout;
    BindingSetHandle Set;
    ComputePipelineHandle Pipeline;
    Kernel(DeviceHandle device, bool write = true, BufferHandle existing = {})
    {
        const uint8 bytes[16]{};
        Buffer = existing;
        if (GetStatus(device, Buffer) == RasterStatus::InvalidHandle)
        {
            REQUIRE(CreateBuffer(device, {BufferRole::Storage, 16}, bytes, Buffer) == RasterStatus::Ready);
        }
        const RasterBinding binding{0,
                                    write ? RasterBindingKind::StorageReadWrite : RasterBindingKind::StorageRead,
                                    RasterVisibility::Compute,
                                    4};
        RasterShaderDescription description;
        description.Artifact.Stage = ShaderStage::Compute;
        description.Artifact.Wgsl = "reference-only compute metadata";
        description.Artifact.WgslEntry = "computeMain";
        description.Bindings = {&binding, 1};
        REQUIRE(CreateRasterShader(device, description, Shader) == RasterStatus::Ready);
        REQUIRE(CreateBindingLayout(device, {&binding, 1}, Layout) == RasterStatus::Ready);
        const RasterBindingResource resource{ .Buffer = Buffer, .Size = 16 };
        REQUIRE(CreateBindingSet(device, Layout, {&resource, 1}, Set) == RasterStatus::Ready);
        REQUIRE(CreateComputePipeline(device, {Shader, Layout}, Pipeline) == RasterStatus::Ready);
    }
    [[nodiscard]] ComputeDispatch Dispatch() const noexcept
    {
        return {Pipeline, Set};
    }
};
void AddDispatch(DeviceHandle device,
                 OrderedGraph graph,
                 const Kernel& kernel,
                 GraphVersion version,
                 bool write,
                 bool sideEffect = false)
{
    const auto dispatch = kernel.Dispatch();
    const GraphUse use{version,
                       write ? GraphAccessMode::StorageReadWrite : GraphAccessMode::StorageRead,
                       0,
                       16,
                       RasterVisibility::Compute};
    GraphPassDescription pass;
    pass.Name = write ? "compute write" : "compute read";
    pass.Dispatch = &dispatch;
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.SideEffect = sideEffect;
    REQUIRE(AddGraphPass(device, graph, pass) == RasterStatus::Ready);
}
OrderedGraph Plan(DeviceHandle device, const Kernel& kernel)
{
    OrderedGraph graph;
    REQUIRE(CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    GraphVersion input, output;
    REQUIRE(ImportGraphBuffer(device, graph, kernel.Buffer, input) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(device, graph, input, output) == RasterStatus::Ready);
    AddDispatch(device, graph, kernel, output, true, true);
    GraphReport report;
    REQUIRE(CompileOrderedGraph(device, graph, report) == RasterStatus::Ready);
    REQUIRE(report.LivePasses == 1);
    return graph;
}
} // namespace
TEST_CASE("Compute admission negotiates support and rejects the WebGL workload before startup", "[rhi][compute]")
{
    ComputeSession session;
    ComputeCapabilities limits;
    REQUIRE(GetComputeCapabilities(session.Device, limits) == RasterStatus::Ready);
    CHECK(limits.MaxWorkgroupInvocations == 256);
    CHECK(limits.MaxDispatch[0] == 65535);
    const auto preserved = limits.MaxStorageRange;
    CHECK(GetComputeCapabilities({}, limits) == RasterStatus::InvalidHandle);
    CHECK(limits.MaxStorageRange == preserved);
    REQUIRE(DestroyDevice(session.Device) == DeviceStatus::Ready);
    session.Surface = {};
    DeviceDescription required;
    required.Required.Compute = true;
    required.Selection = BackendSelection::WebGL2;
    CHECK(CreateDevice({}, {}, required, session.Device, session.Surface) == DeviceStatus::Unsupported);
    required.Selection = BackendSelection::Auto;
    reference::ComputeAvailable = false;
    REQUIRE(CreateDevice({}, {}, required, session.Device, session.Surface) == DeviceStatus::Pending);
    internal::Complete(backend::PendingToken, StartupError::None, {4096, 16384});
    DeviceInfo info;
    CHECK(GetDeviceInfo(session.Device, info) == DeviceStatus::Failed);
    CHECK(info.Startup.UnmetRequirement == RequirementFailure::Compute);
    CHECK(reference::Dispatches == 0);
}
TEST_CASE("Compute layouts and workgroup limits reject unsupported contracts without allocation", "[rhi][compute]")
{
    ComputeSession session;
    RasterShaderHandle shader;
    RasterShaderDescription description;
    description.Artifact.Stage = ShaderStage::Compute;
    description.Artifact.Wgsl = "fixture";
    description.Artifact.WgslEntry = "computeMain";
    description.WorkgroupSize[0] = 257;
    CHECK(CreateRasterShader(session.Device, description, shader) == RasterStatus::InvalidDescription);
    description.WorkgroupSize[0] = 16;
    description.WorkgroupSize[1] = 17;
    CHECK(CreateRasterShader(session.Device, description, shader) == RasterStatus::InvalidDescription);
    description.WorkgroupSize[1] = 0;
    CHECK(CreateRasterShader(session.Device, description, shader) == RasterStatus::InvalidDescription);
    CHECK(reference::Creates[static_cast<usize>(internal::RasterKind::Shader)] == 0);
    RasterBinding bindings[5];
    for (uint32 i = 0; i < 5; ++i)
    {
        bindings[i] = {i, RasterBindingKind::StorageReadWrite, RasterVisibility::Compute, 4};
    }
    BindingLayoutHandle layout;
    REQUIRE(CreateBindingLayout(session.Device, bindings, layout) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    // R12b: fragment shaders may also write, vertex shaders only read.
    bindings[0].Visibility = RasterVisibility::Fragment;
    REQUIRE(CreateBindingLayout(session.Device, {bindings, 1}, layout) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    bindings[0].Visibility = RasterVisibility::Vertex;
    CHECK(CreateBindingLayout(session.Device, {bindings, 1}, layout) == RasterStatus::InvalidDescription);
    bindings[0].Visibility = RasterVisibility::Both;
    CHECK(CreateBindingLayout(session.Device, {bindings, 1}, layout) == RasterStatus::InvalidDescription);
    bindings[0].Kind = RasterBindingKind::StorageRead;
    REQUIRE(CreateBindingLayout(session.Device, {bindings, 1}, layout) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    Kernel kernel(session.Device);
    const RasterBindingResource wrong{ .Buffer = kernel.Buffer, .Offset = 4, .Size = 4 };
    BindingSetHandle set;
    CHECK(CreateBindingSet(session.Device, kernel.Layout, {&wrong, 1}, set) == RasterStatus::InvalidDescription);
}
TEST_CASE("Byte-addressed storage bindings validate their kind, stride and shader agreement", "[rhi][compute]")
{
    ComputeSession session;
    // A record above the Direct3D 12 structured stride limit; other backends bind it unchanged.
    constexpr usize OVERSIZED_RECORD_BYTES = 9232;
    constexpr usize UNIFORM_BYTES = 16;
    RasterBinding write
    {
        .Binding = 0,
        .Kind = RasterBindingKind::StorageReadWrite,
        .Visibility = RasterVisibility::Compute,
        .MinSize = OVERSIZED_RECORD_BYTES,
        .IsByteAddressed = true,
    };
    RasterBinding read = write;
    read.Kind = RasterBindingKind::StorageRead;
    BindingLayoutHandle writeLayout;
    BindingLayoutHandle readLayout;
    REQUIRE(CreateBindingLayout(session.Device, {&write, 1}, writeLayout) == RasterStatus::Ready);
    REQUIRE(CreateBindingLayout(session.Device, {&read, 1}, readLayout) == RasterStatus::Ready);

    // One buffer holds the record for a writer and a later reader.
    StaticArray<uint8, OVERSIZED_RECORD_BYTES> bytes{};
    BufferHandle buffer;
    REQUIRE(CreateBuffer(session.Device,
                         {BufferRole::Storage, bytes.GetSize()},
                         {bytes.GetData(), bytes.GetSize()},
                         buffer) == RasterStatus::Ready);
    const RasterBindingResource resource{ .Buffer = buffer, .Size = bytes.GetSize() };
    BindingSetHandle writeSet;
    BindingSetHandle readSet;
    REQUIRE(CreateBindingSet(session.Device, writeLayout, {&resource, 1}, writeSet) == RasterStatus::Ready);
    REQUIRE(CreateBindingSet(session.Device, readLayout, {&resource, 1}, readSet) == RasterStatus::Ready);

    // The stride stays a whole number of 32-bit words.
    BindingLayoutHandle rejected;
    RasterBinding unaligned = write;
    unaligned.MinSize = OVERSIZED_RECORD_BYTES - 2;
    CHECK(CreateBindingLayout(session.Device, {&unaligned, 1}, rejected) == RasterStatus::InvalidDescription);
    unaligned.MinSize = 0;
    CHECK(CreateBindingLayout(session.Device, {&unaligned, 1}, rejected) == RasterStatus::InvalidDescription);

    // Only storage buffers have a byte-addressed declaration.
    RasterBinding uniform
    {
        .Binding = 0,
        .Kind = RasterBindingKind::UniformBuffer,
        .Visibility = RasterVisibility::Compute,
        .MinSize = UNIFORM_BYTES,
    };
    REQUIRE(CreateBindingLayout(session.Device, {&uniform, 1}, rejected) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, rejected) == RasterStatus::Ready);
    rejected = {};
    uniform.IsByteAddressed = true;
    CHECK(CreateBindingLayout(session.Device, {&uniform, 1}, rejected) == RasterStatus::InvalidDescription);
    const RasterBinding texture
    {
        .Binding = 0,
        .Kind = RasterBindingKind::Texture2D,
        .Visibility = RasterVisibility::Compute,
        .IsByteAddressed = true,
    };
    CHECK(CreateBindingLayout(session.Device, {&texture, 1}, rejected) == RasterStatus::InvalidDescription);
    const RasterBinding sampler
    {
        .Binding = 0,
        .Kind = RasterBindingKind::Sampler,
        .Visibility = RasterVisibility::Fragment,
        .IsByteAddressed = true,
    };
    CHECK(CreateBindingLayout(session.Device, {&sampler, 1}, rejected) == RasterStatus::InvalidDescription);
    CHECK(GetStatus(session.Device, rejected) == RasterStatus::InvalidHandle);

    // A shader and its layout agree on the declaration, so a structured shader never
    // receives a raw view or a byte-address shader a structured one.
    RasterShaderDescription description;
    description.Artifact.Stage = ShaderStage::Compute;
    description.Artifact.Wgsl = "reference-only compute metadata";
    description.Artifact.WgslEntry = "computeMain";
    description.Bindings = {&write, 1};
    RasterShaderHandle byteAddressedShader;
    REQUIRE(CreateRasterShader(session.Device, description, byteAddressedShader) == RasterStatus::Ready);
    RasterBinding structured = write;
    structured.IsByteAddressed = false;
    description.Bindings = {&structured, 1};
    RasterShaderHandle structuredShader;
    REQUIRE(CreateRasterShader(session.Device, description, structuredShader) == RasterStatus::Ready);
    BindingLayoutHandle structuredLayout;
    REQUIRE(CreateBindingLayout(session.Device, {&structured, 1}, structuredLayout) == RasterStatus::Ready);
    ComputePipelineHandle pipeline;
    CHECK(CreateComputePipeline(session.Device, {byteAddressedShader, structuredLayout}, pipeline) ==
          RasterStatus::InvalidDescription);
    CHECK(CreateComputePipeline(session.Device, {structuredShader, writeLayout}, pipeline) ==
          RasterStatus::InvalidDescription);
    CHECK(GetStatus(session.Device, pipeline) == RasterStatus::InvalidHandle);
    REQUIRE(CreateComputePipeline(session.Device, {byteAddressedShader, writeLayout}, pipeline) == RasterStatus::Ready);
    ComputePipelineHandle structuredPipeline;
    REQUIRE(CreateComputePipeline(session.Device, {structuredShader, structuredLayout}, structuredPipeline) ==
            RasterStatus::Ready);
}
TEST_CASE("Compute buffer versions expose RAW WAR WAW and cull an unobservable reader", "[rhi][compute]")
{
    ComputeSession session;
    Kernel writer(session.Device);
    Kernel reader(session.Device, false, writer.Buffer);
    OrderedGraph graph;
    REQUIRE(CreateOrderedGraph(session.Device, graph) == RasterStatus::Ready);
    GraphVersion input, first, second;
    REQUIRE(ImportGraphBuffer(session.Device, graph, writer.Buffer, input) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(session.Device, graph, input, first) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(session.Device, graph, first, second) == RasterStatus::Ready);
    AddDispatch(session.Device, graph, writer, first, true);
    AddDispatch(session.Device, graph, reader, first, false);
    AddDispatch(session.Device, graph, writer, second, true);
    REQUIRE(AddGraphRoot(session.Device, graph, second, GraphRoot::History) == RasterStatus::Ready);
    GraphReport report;
    REQUIRE(CompileOrderedGraph(session.Device, graph, report) == RasterStatus::Ready);
    CHECK(report.LivePasses == 2);
    CHECK(report.Culled[1]);
    bool raw = false, war = false, waw = false;
    for (uint32 i = 0; i < report.DependencyCount; ++i)
    {
        raw |= report.Dependencies[i].Hazard == GraphHazard::ReadAfterWrite;
        war |= report.Dependencies[i].Hazard == GraphHazard::WriteAfterRead;
        waw |= report.Dependencies[i].Hazard == GraphHazard::WriteAfterWrite;
    }
    CHECK(raw);
    CHECK(war);
    CHECK(waw);
    SubmissionToken token;
    REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::Ready);
    CHECK(reference::Dispatches == 2);
}
TEST_CASE("Compute preflight rejects missing declarations and excessive dispatch before GPU work", "[rhi][compute]")
{
    ComputeSession session;
    Kernel kernel(session.Device);
    OrderedGraph graph;
    REQUIRE(CreateOrderedGraph(session.Device, graph) == RasterStatus::Ready);
    auto dispatch = kernel.Dispatch();
    GraphPassDescription pass;
    pass.Name = "undeclared dispatch";
    pass.Dispatch = &dispatch;
    pass.SideEffect = true;
    dispatch.Groups[0] = 65536;
    CHECK(AddGraphPass(session.Device, graph, pass) == RasterStatus::InvalidDescription);
    dispatch.Groups[0] = 1;
    REQUIRE(AddGraphPass(session.Device, graph, pass) == RasterStatus::Ready);
    GraphReport report;
    CHECK(CompileOrderedGraph(session.Device, graph, report) == RasterStatus::InvalidDescription);
    CHECK(report.ErrorPass == 0);
    CHECK(reference::Dispatches == 0);
    CHECK(reference::Passes == 0);
    REQUIRE(DiscardOrderedGraph(session.Device, graph) == RasterStatus::Ready);
}
TEST_CASE("Compute imported revisions freeze accepted writes while skip and capacity preserve retry", "[rhi][compute]")
{
    ComputeSession session;
    Kernel kernel(session.Device);
    auto first = Plan(session.Device, kernel);
    auto stale = Plan(session.Device, kernel);
    SubmissionToken token;
    backend::NextFrame = FrameStatus::Skipped;
    CHECK(ExecuteOrderedGraph(session.Device, session.Surface, first, token) == RasterStatus::NotReady);
    CHECK(reference::Dispatches == 0);
    backend::NextFrame = FrameStatus::Ready;
    reference::Submission = RasterStatus::CapacityExceeded;
    CHECK(ExecuteOrderedGraph(session.Device, session.Surface, first, token) == RasterStatus::CapacityExceeded);
    CHECK(reference::Dispatches == 0);
    reference::Submission = RasterStatus::Ready;
    REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, first, token) == RasterStatus::Ready);
    token = {};
    CHECK(ExecuteOrderedGraph(session.Device, session.Surface, stale, token) == RasterStatus::InvalidState);
    CHECK(reference::Dispatches == 1);
    REQUIRE(DiscardOrderedGraph(session.Device, stale) == RasterStatus::Ready);
}
TEST_CASE("Compute leases survive public destruction and partial encoding faults the session", "[rhi][compute]")
{
    ComputeSession session;
    Kernel kernel(session.Device);
    auto graph = Plan(session.Device, kernel);
    const auto stale = kernel.Pipeline;
    REQUIRE(Destroy(session.Device, kernel.Pipeline) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, kernel.Set) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, kernel.Buffer) == RasterStatus::Ready);
    CHECK(GetStatus(session.Device, stale) == RasterStatus::InvalidHandle);
    SubmissionToken token;
    SECTION("Completion protects a detached compute pipeline")
    {
        REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::Ready);
        CHECK(reference::Destroys[static_cast<usize>(internal::RasterKind::ComputePipeline)] == 0);
        reference::Completed = reference::Submitted;
        REQUIRE(PollLifetime(session.Device) == RasterStatus::Ready);
        CHECK(reference::Destroys[static_cast<usize>(internal::RasterKind::ComputePipeline)] == 1);
    }
    SECTION("Backend failure cannot masquerade as rollback")
    {
        reference::ComputeResult = RasterStatus::Failed;
        CHECK(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::Failed);
        DeviceInfo info;
        CHECK(GetDeviceInfo(session.Device, info) == DeviceStatus::Failed);
        CHECK(reference::Dispatches == 1);
        CHECK(DiscardOrderedGraph(session.Device, graph) == RasterStatus::Failed);
    }
}

TEST_CASE("R11 compute offsets are copied and exact storage ranges are declared", "[rhi][compute][binding]")
{
    ComputeSession session;
    constexpr usize BUFFER_BYTES = 512;
    const uint8 bytes[BUFFER_BYTES]{};
    BufferHandle buffer;
    REQUIRE(CreateBuffer(session.Device, { .Role = BufferRole::Storage, .Size = sizeof(bytes) }, bytes, buffer) ==
            RasterStatus::Ready);
    Kernel kernel(session.Device, true, buffer);
    REQUIRE(Destroy(session.Device, kernel.Pipeline) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, kernel.Set) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, kernel.Layout) == RasterStatus::Ready);
    const RasterBinding binding
    {
        .Kind = RasterBindingKind::StorageReadWrite,
        .Visibility = RasterVisibility::Compute,
        .MinSize = 4,
        .HasDynamicOffset = true,
    };
    REQUIRE(CreateBindingLayout(session.Device, {&binding, 1}, kernel.Layout) == RasterStatus::Ready);
    const RasterBindingResource resource{ .Buffer = buffer, .Size = 16 };
    REQUIRE(CreateBindingSet(session.Device, kernel.Layout, {&resource, 1}, kernel.Set) == RasterStatus::Ready);
    constexpr char EMBEDDED_ZERO[] = {'a', '\0', 'b'};
    ComputePipelineDescription description{kernel.Shader, kernel.Layout};
    description.DebugName = {EMBEDDED_ZERO, sizeof(EMBEDDED_ZERO)};
    CHECK(CreateComputePipeline(session.Device, description, kernel.Pipeline) == RasterStatus::InvalidDescription);
    description.DebugName = {};
    REQUIRE(CreateComputePipeline(session.Device, description, kernel.Pipeline) == RasterStatus::Ready);
    OrderedGraph graph;
    GraphVersion input;
    GraphVersion output;
    REQUIRE(CreateOrderedGraph(session.Device, graph) == RasterStatus::Ready);
    REQUIRE(ImportGraphBuffer(session.Device, graph, buffer, input) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(session.Device, graph, input, output) == RasterStatus::Ready);
    ComputeDispatch dispatch = kernel.Dispatch();
    dispatch.BindingOffsets.Bytes[0] = 1;
    const GraphUse use
    {
        .Resource = output,
        .Access = GraphAccessMode::StorageReadWrite,
        .Offset = 256,
        .Size = 16,
        .Visibility = RasterVisibility::Compute,
    };
    const GraphPassDescription pass
    {
        .Name = "dynamic storage",
        .Attachment = {},
        .Uses = &use,
        .UseCount = 1,
        .SideEffect = true,
        .Dispatch = &dispatch,
    };
    CHECK(AddGraphPass(session.Device, graph, pass) == RasterStatus::InvalidDescription);
    dispatch.BindingOffsets.Bytes[0] = 256;
    REQUIRE(AddGraphPass(session.Device, graph, pass) == RasterStatus::Ready);
    dispatch.BindingOffsets.Bytes[0] = 0;
    GraphReport report;
    REQUIRE(CompileOrderedGraph(session.Device, graph, report) == RasterStatus::Ready);
    SubmissionToken submission;
    REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, submission) == RasterStatus::Ready);
    CHECK(reference::DispatchPacket.DynamicOffsetCount == 1);
    CHECK(reference::DispatchPacket.DynamicOffsets[0] == 256);
}

TEST_CASE("R18c layout entry and per-stage descriptor limits reject before publication", "[rhi][compute][r18c]")
{
    ComputeSession session;
    constexpr usize ENTRY_COUNT = 16;
    // Elements use their default member initializers; the check misreports them as zero enums.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    ludus::foundation::StaticArray<RasterBinding, ENTRY_COUNT> bindings{};
    for (usize entry = 0; entry < ENTRY_COUNT; ++entry)
    {
        bindings[entry] =
        {
            .Binding = static_cast<uint32>(entry),
            .Kind = RasterBindingKind::StorageRead,
            .Visibility = RasterVisibility::Compute,
            .MinSize = 4,
        };
    }
    BindingLayoutHandle layout;
    REQUIRE(CreateBindingLayout(session.Device, {bindings.GetData(), 8}, layout) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    StorageUsage before;
    REQUIRE(GetStorageUsage(session.Device, before) == RasterStatus::Ready);
    CHECK(CreateBindingLayout(session.Device, {bindings.GetData(), 9}, layout) == RasterStatus::Unsupported);
    CHECK(GetStatus(session.Device, layout) == RasterStatus::InvalidHandle);
    for (RasterBinding& binding : bindings)
    {
        binding.Kind = RasterBindingKind::UniformBuffer;
        binding.MinSize = 16;
    }
    CHECK(CreateBindingLayout(session.Device, {bindings.GetData(), 13}, layout) == RasterStatus::Unsupported);
    CHECK(GetStatus(session.Device, layout) == RasterStatus::InvalidHandle);
    // Stage visibility is counted independently: twelve fragment and four vertex uniforms.
    for (usize entry = 0; entry < ENTRY_COUNT; ++entry)
    {
        bindings[entry].Visibility = entry < 12 ? RasterVisibility::Fragment : RasterVisibility::Vertex;
    }
    REQUIRE(CreateBindingLayout(session.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
            RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    reference::BindingLimitOverride = backend::BindingLimits();
    reference::BindingLimitOverride.MaxUniformBuffersPerSet = 12;
    reference::HasBindingLimitOverride = true;
    CHECK(CreateBindingLayout(session.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
          RasterStatus::Unsupported);
    CHECK(GetStatus(session.Device, layout) == RasterStatus::InvalidHandle);
    reference::HasBindingLimitOverride = false;
    bindings[15].Visibility = RasterVisibility::Both;
    CHECK(CreateBindingLayout(session.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
          RasterStatus::Unsupported);
    CHECK(GetStatus(session.Device, layout) == RasterStatus::InvalidHandle);
    bindings[15].Binding = 16;
    CHECK(CreateBindingLayout(session.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
          RasterStatus::InvalidDescription);
    CHECK(GetStatus(session.Device, layout) == RasterStatus::InvalidHandle);
    StorageUsage after;
    REQUIRE(GetStorageUsage(session.Device, after) == RasterStatus::Ready);
    CHECK(after.ResourceBytes == before.ResourceBytes);
    CHECK(reference::Creates[static_cast<usize>(internal::RasterKind::Layout)] == 2);
}

TEST_CASE("Compute-only slots accept read-only storage without a dynamic offset", "[rhi][compute]")
{
    ComputeSession session;
    constexpr uint32 LAST_SLOT = static_cast<uint32>(RASTER_COMPUTE_BINDING_COUNT) - 1;
    RasterBinding binding;
    binding.Binding = LAST_SLOT;
    binding.Kind = RasterBindingKind::StorageRead;
    binding.Visibility = RasterVisibility::Compute;
    binding.MinSize = 16;
    BindingLayoutHandle layout;
    REQUIRE(CreateBindingLayout(session.Device, {&binding, 1}, layout) == RasterStatus::Ready);
    REQUIRE(Destroy(session.Device, layout) == RasterStatus::Ready);
    const auto isRejected = [&](const RasterBinding& changed) {
        BindingLayoutHandle rejected;
        return CreateBindingLayout(session.Device, {&changed, 1}, rejected) == RasterStatus::InvalidDescription;
    };
    RasterBinding changed = binding;
    changed.HasDynamicOffset = true;
    CHECK(isRejected(changed));
    changed = binding;
    changed.Kind = RasterBindingKind::StorageReadWrite;
    CHECK(isRejected(changed));
    changed.Kind = RasterBindingKind::UniformBuffer;
    CHECK(isRejected(changed));
    changed = binding;
    changed.Visibility = RasterVisibility::Fragment;
    CHECK(isRejected(changed));
    changed = binding;
    changed.Binding = LAST_SLOT + 1;
    CHECK(isRejected(changed));
}

TEST_CASE("Compute texture loads track raster color and depth initialization", "[rhi][compute][visibility]")
{
    ComputeSession session;
    TextureDescription textureDescription;
    textureDescription.Width = 16;
    textureDescription.Height = 16;
    textureDescription.Attachment = true;
    TextureHandle texture;
    REQUIRE(CreateTexture(session.Device, textureDescription, {}, texture) == RasterStatus::Ready);
    TextureViewHandle colorView;
    TextureViewHandle depthView;
    REQUIRE(CreateTextureView(session.Device, texture, colorView) == RasterStatus::Ready);
    TextureViewDescription depthDescription;
    depthDescription.Aspect = TextureAspect::Depth;
    REQUIRE(CreateTextureView(session.Device, texture, depthDescription, depthView) == RasterStatus::Ready);
    StaticArray<RasterBinding, 2> bindings{{{0, RasterBindingKind::Texture2D, RasterVisibility::Compute, 0},
                                            {1, RasterBindingKind::TextureDepth2D, RasterVisibility::Compute, 0}}};
    RasterShaderDescription shaderDescription;
    shaderDescription.Artifact.Stage = ShaderStage::Compute;
    shaderDescription.Artifact.Wgsl = "reference compute color/depth loads";
    shaderDescription.Artifact.WgslEntry = "computeMain";
    shaderDescription.Bindings = {bindings.GetData(), bindings.GetSize()};
    RasterShaderHandle shader;
    BindingLayoutHandle layout;
    BindingSetHandle set;
    ComputePipelineHandle pipeline;
    REQUIRE(CreateRasterShader(session.Device, shaderDescription, shader) == RasterStatus::Ready);
    REQUIRE(CreateBindingLayout(session.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
            RasterStatus::Ready);
    StaticArray<RasterBindingResource, 2> resources{
        {{ .Binding = 0, .Texture = colorView }, { .Binding = 1, .Texture = depthView }}};
    REQUIRE(CreateBindingSet(session.Device, layout, {resources.GetData(), resources.GetSize()}, set) ==
            RasterStatus::Ready);
    REQUIRE(CreateComputePipeline(session.Device, {shader, layout}, pipeline) == RasterStatus::Ready);
    OrderedGraph graph;
    GraphVersion previous;
    GraphVersion written;
    RasterTextureState state;
    REQUIRE(GetTextureState(session.Device, texture, state) == RasterStatus::Ready);
    REQUIRE(CreateOrderedGraph(session.Device, graph) == RasterStatus::Ready);
    REQUIRE(ImportGraphTexture(session.Device, graph, texture, state, RasterTextureUse::SampledCompute, previous) ==
            RasterStatus::Ready);
    REQUIRE(NextGraphVersion(session.Device, graph, previous, written) == RasterStatus::Ready);
    GraphPassDescription producer;
    producer.Name = "raster color and depth producer";
    producer.Attachment.Color = texture;
    producer.Attachment.DepthStore = RasterStore::Store;
    SECTION("Both stored aspects are readable") {}
    SECTION("Discarded depth rejects even when color is initialized")
    {
        producer.Attachment.DepthStore = RasterStore::Discard;
    }
    const GraphUse write{written, GraphAccessMode::ColorWrite};
    producer.Uses = &write;
    producer.UseCount = 1;
    REQUIRE(AddGraphPass(session.Device, graph, producer) == RasterStatus::Ready);
    const ComputeDispatch dispatch{pipeline, set};
    const GraphUse read{written, GraphAccessMode::Sampled, 0, 0, RasterVisibility::Compute};
    GraphPassDescription consumer;
    consumer.Name = "compute color and depth consumer";
    consumer.Dispatch = &dispatch;
    consumer.Uses = &read;
    consumer.UseCount = 1;
    consumer.SideEffect = true;
    REQUIRE(AddGraphPass(session.Device, graph, consumer) == RasterStatus::Ready);
    GraphReport report;
    const RasterStatus expected =
        producer.Attachment.DepthStore == RasterStore::Store ? RasterStatus::Ready : RasterStatus::InvalidDescription;
    REQUIRE(CompileOrderedGraph(session.Device, graph, report) == expected);
    if (expected == RasterStatus::Ready)
    {
        CHECK(report.LivePasses == 2);
        CHECK(report.DependencyCount > 0);
        REQUIRE(Destroy(session.Device, colorView) == RasterStatus::Ready);
        REQUIRE(Destroy(session.Device, depthView) == RasterStatus::Ready);
        REQUIRE(Destroy(session.Device, texture) == RasterStatus::Ready);
        SubmissionToken completion;
        REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, completion) == RasterStatus::Ready);
    }
}
