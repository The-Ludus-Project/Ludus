#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/diagnostic.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <ludus/content/content.h>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace content = ludus::content;
namespace rhi = ludus::graphics::rhi;

constexpr uint32 INVOCATION_COUNT = 2;
constexpr usize BUFFER_BYTES = sizeof(uint32) * INVOCATION_COUNT;
constexpr usize BACKING_WORDS = 2 * INVOCATION_COUNT;
constexpr usize BACKING_BYTES = sizeof(uint32) * BACKING_WORDS;
constexpr usize ARTIFACT_LIMIT = 2 * 1024 * 1024;
constexpr int TRACE_ARGUMENT_COUNT = 5;
constexpr int STANDARD_ARGUMENT_COUNT = TRACE_ARGUMENT_COUNT - 1;
constexpr std::string_view ENTRY = "ShaderDebugMain";
using Words = StaticArray<uint32, INVOCATION_COUNT>;

bool Fail(std::string_view message) noexcept
{
    base::EmergencyReport(base::DiagnosticSeverity::Error, "SDK shader debug", message);
    return false;
}

bool ReadOutput(rhi::DeviceHandle device, rhi::BufferHandle buffer, Words& outWords) noexcept
{
    rhi::ReadbackTicket ticket;
    if (rhi::RequestBufferReadback(device, buffer, 0, BUFFER_BYTES, ticket) != rhi::RasterStatus::Pending)
    {
        return Fail("Cannot request shader output readback");
    }
    constexpr uint64 DEADLINE_SECONDS = 20;
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(DEADLINE_SECONDS)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm shader output readback deadline");
    }
    rhi::RasterStatus status = rhi::GetStatus(device, ticket);
    while ((status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::NotReady) &&
           deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = rhi::GetStatus(device, ticket);
    }
    if (status == rhi::RasterStatus::Ready)
    {
        status = rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outWords.GetData()), BUFFER_BYTES);
    }
    const rhi::RasterStatus released = rhi::Release(device, ticket);
    return status == rhi::RasterStatus::Ready && released == rhi::RasterStatus::Ready;
}

bool SaveOutput(std::string_view directory, const Words& words) noexcept
{
    StaticArray<uint8, BUFFER_BYTES> encoded{};
    for (usize i = 0; i < INVOCATION_COUNT; ++i)
    {
        if (TryWriteLittleEndian(words[i], {encoded.GetData() + i * sizeof(uint32), sizeof(uint32)}) == false)
        {
            return Fail("Cannot encode the verified GPU readback");
        }
    }
    if (content::SaveFile(directory, "execution.u32le", {encoded.GetData(), encoded.GetSize()}, nullptr) !=
        content::Status::Ok)
    {
        return Fail("Cannot save execution.u32le. Use a writable qualification directory.");
    }
    return true;
}

bool Run(rhi::DeviceHandle device,
         rhi::SurfaceHandle surface,
         const content::Bytes& data,
         std::string_view target,
         std::string_view traceDirectory,
         Words& outWords) noexcept
{
    constexpr uint32 FIRST_INPUT = 3;
    constexpr uint32 SECOND_INPUT = 5;
    constexpr uint32 FIRST_EXPECTED = (FIRST_INPUT - 1) * 2 + 1;
    constexpr uint32 SECOND_EXPECTED = (SECOND_INPUT + 1) * 2 + 1;
    // The Vulkan validation trial exceeds the descriptor's two-word range only.
    // Backing storage still owns the referenced third word.
    const StaticArray<uint32, BACKING_WORDS> input{FIRST_INPUT, SECOND_INPUT, 0, 0};
    const Words expected{FIRST_EXPECTED, SECOND_EXPECTED};
    rhi::RasterShaderDescription shaderDescription;
    shaderDescription.Artifact.Stage = rhi::ShaderStage::Compute;
    if (target == "metal")
    {
        shaderDescription.Artifact.Msl = data.String();
        shaderDescription.Artifact.MslEntry = ENTRY;
    }
    else if (target == "dxil")
    {
        shaderDescription.Artifact.Dxil = {data.Data().data(), data.Data().size()};
        shaderDescription.Artifact.DxilEntry = ENTRY;
    }
    else
    {
        if (data.Data().size() % sizeof(uint32) != 0)
        {
            return Fail("SPIR-V artifact is not word aligned");
        }
        shaderDescription.Artifact.Spirv = {reinterpret_cast<const uint32*>(data.Data().data()),
                                            data.Data().size() / sizeof(uint32)};
        // The worker keeps the authored name in OpName but emits the SPIR-V
        // entry point as "main". Vulkan binds the OpEntryPoint name.
        shaderDescription.Artifact.SpirvEntry = "main";
    }
    shaderDescription.WorkgroupSize[0] = INVOCATION_COUNT;
    const rhi::RasterBinding binding{0,
                                     rhi::RasterBindingKind::StorageReadWrite,
                                     rhi::RasterVisibility::Compute,
                                     sizeof(uint32)};
    shaderDescription.Bindings = {&binding, 1};
    rhi::RasterShaderHandle shader;
    rhi::BindingLayoutHandle layout;
    rhi::ComputeDispatch dispatch;
    rhi::BufferHandle buffer;
    if (rhi::CreateRasterShader(device, shaderDescription, shader) != rhi::RasterStatus::Ready ||
        rhi::CreateBindingLayout(device, shaderDescription.Bindings, layout) != rhi::RasterStatus::Ready ||
        rhi::CreateBuffer(device,
                          {rhi::BufferRole::Storage, BACKING_BYTES},
                          {reinterpret_cast<const uint8*>(input.GetData()), BACKING_BYTES},
                          buffer) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot load the native shader or allocate its inputs");
    }
    const rhi::RasterBindingResource resource{ .Buffer = buffer, .Size = BUFFER_BYTES };
    rhi::OrderedGraph graph;
    rhi::GraphVersion initial;
    rhi::GraphVersion written;
    if (rhi::CreateBindingSet(device, layout, {&resource, 1}, dispatch.Bindings) != rhi::RasterStatus::Ready ||
        rhi::CreateComputePipeline(device, {shader, layout}, dispatch.Pipeline) != rhi::RasterStatus::Ready ||
        rhi::CreateOrderedGraph(device, graph) != rhi::RasterStatus::Ready ||
        rhi::ImportGraphBuffer(device, graph, buffer, initial) != rhi::RasterStatus::Ready ||
        rhi::NextGraphVersion(device, graph, initial, written) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot prepare the shader debug dispatch");
    }
    const rhi::GraphUse use{written,
                            rhi::GraphAccessMode::StorageReadWrite,
                            0,
                            BUFFER_BYTES,
                            rhi::RasterVisibility::Compute};
    rhi::GraphPassDescription pass;
    pass.Name = "ShaderDebug/TwoInvocations";
    pass.Dispatch = &dispatch;
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.SideEffect = true;
    rhi::GraphReport report;
    if (rhi::AddGraphPass(device, graph, pass) != rhi::RasterStatus::Ready ||
        rhi::CompileOrderedGraph(device, graph, report) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot compile the shader debug dispatch");
    }
    rhi::GraphicsCaptureIdentity identity;
    if (traceDirectory.empty() == false)
    {
        rhi::GraphicsCaptureRequest request;
        request.Destination = {traceDirectory.data(), traceDirectory.size()};
        if (rhi::RequestGraphicsCapture(device, request, identity) != rhi::GraphicsCaptureError::None)
        {
            return Fail("Cannot arm native capture. Set Metal enablement or launch under RenderDoc.");
        }
    }
    rhi::SubmissionToken completion;
    if (rhi::ExecuteOrderedGraph(device, surface, graph, completion) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot execute the shader debug dispatch");
    }
    if (traceDirectory.empty() == false)
    {
        rhi::GraphicsCaptureReport captured;
        if (rhi::GetGraphicsCaptureReport(identity, captured) != rhi::GraphicsCaptureError::None ||
            captured.State != rhi::GraphicsCaptureState::Complete)
        {
            return Fail("Cannot finish native capture");
        }
    }
    if (ReadOutput(device, buffer, outWords) == false || outWords != expected)
    {
        return Fail("Expected shader invocation results 5 and 13");
    }
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != STANDARD_ARGUMENT_COUNT && argumentCount != TRACE_ARGUMENT_COUNT)
    {
        static_cast<void>(Fail("Use DIRECTORY ARTIFACT metal|dxil|spirv [NATIVE_TRACE_DIRECTORY]"));
        return 1;
    }
    constexpr usize TARGET_ARGUMENT = 3;
    const std::string_view target(arguments[TARGET_ARGUMENT]);
    content::Bytes bytes;
    if ((target != "metal" && target != "dxil" && target != "spirv") ||
        content::ReadFile(arguments[1], arguments[2], ARTIFACT_LIMIT, bytes) != content::Status::Ok)
    {
        return 1;
    }
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, device, surface) != rhi::DeviceStatus::Ready)
    {
        static_cast<void>(Fail("Cannot create a native compute device"));
        return 1;
    }
    const std::string_view trace = argumentCount == TRACE_ARGUMENT_COUNT ? arguments[TRACE_ARGUMENT_COUNT - 1] : "";
    Words output;
    const bool hasPassed = Run(device, surface, bytes, target, trace, output);
    const rhi::DeviceStatus destroyed = rhi::DestroyDevice(device);
    return hasPassed == true && destroyed == rhi::DeviceStatus::Ready && SaveOutput(arguments[1], output) == true ? 0
                                                                                                                  : 1;
}
