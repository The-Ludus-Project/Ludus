#include "orthonormal_basis_gpu.h"
#include "orthonormal_basis_gpu_layout.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/orthonormal_basis.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using rhi::RasterStatus;

struct SamplingFrameProbe final
{
    math::Vector4 NormalWorld;
    math::Vector4 TangentWorld;
    math::Vector4 BitangentWorld;
};
static_assert(sizeof(SamplingFrameProbe) == LUDUS_ORTHONORMAL_BASIS_VECTORS_PER_PROBE * sizeof(math::Vector4));

constexpr uint32 PROBE_COUNT = 8;
using SamplingFrameProbes = StaticArray<SamplingFrameProbe, PROBE_COUNT>;
constexpr usize PROBE_BYTES = PROBE_COUNT * sizeof(SamplingFrameProbe);
constexpr float32 Z_SIGN_BOUNDARY_OFFSET = 1e-5F;
// Bounds unit-length, dot-product and determinant residuals after binary32 shader and host arithmetic.
constexpr float32 FRAME_TOLERANCE = 2e-6F;
constexpr uint32 HEADLESS_EXTENT_PIXELS = 16;

struct RhiSession final
{
    ~RhiSession()
    {
        rhi::Shutdown();
    }
};

bool IsAccepted(RasterStatus status) noexcept
{
    return status == RasterStatus::Ready || status == RasterStatus::Pending;
}

template <typename Poll>
RasterStatus WaitForGpu(Poll poll, RasterStatus waitingStatus)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    RasterStatus status = poll();
    while (status == waitingStatus && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = poll();
    }
    return status;
}

template <typename Handle>
void WaitUntilReady(rhi::DeviceHandle device, Handle handle)
{
    REQUIRE(WaitForGpu(
                [device, handle] {
                    REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
                    return rhi::GetStatus(device, handle);
                },
                RasterStatus::Pending) == RasterStatus::Ready);
}

void RunSamplingFrameProbe(SamplingFrameProbes& inoutProbes)
{
    rhi::Shutdown();
    const RhiSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({},
                          { .Width = HEADLESS_EXTENT_PIXELS, .Height = HEADLESS_EXTENT_PIXELS },
                          description,
                          device,
                          surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);

    rhi::BufferHandle buffer;
    const BorrowedView<const uint8> contents{reinterpret_cast<const uint8*>(inoutProbes.GetData()), PROBE_BYTES};
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         {
                                             .Role = rhi::BufferRole::Storage,
                                             .Size = PROBE_BYTES,
                                         },
                                         contents,
                                         buffer)) == true);
    const rhi::RasterShaderDescription shader = ludus::shaders::orthonormal_basis_gpu::Compute();
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
    WaitUntilReady(device, buffer);
    WaitUntilReady(device, shaderHandle);
    WaitUntilReady(device, layout);

    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = buffer, .Size = PROBE_BYTES };
    rhi::BindingSetHandle bindings;
    rhi::ComputePipelineHandle pipeline;
    REQUIRE(IsAccepted(rhi::CreateBindingSet(device, layout, {&resource, 1}, bindings)) == true);
    REQUIRE(IsAccepted(rhi::CreateComputePipeline(device, { .Shader = shaderHandle, .Layout = layout }, pipeline)) ==
            true);
    WaitUntilReady(device, bindings);
    WaitUntilReady(device, pipeline);

    rhi::OrderedGraph graph;
    rhi::GraphVersion input;
    rhi::GraphVersion output;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, input) == RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, input, output) == RasterStatus::Ready);
    const rhi::GraphUse use{output,
                            rhi::GraphAccessMode::StorageReadWrite,
                            0,
                            PROBE_BYTES,
                            rhi::RasterVisibility::Compute};
    const rhi::ComputeDispatch dispatch{ .Pipeline = pipeline, .Bindings = bindings, .Groups = {PROBE_COUNT, 1, 1} };
    rhi::GraphPassDescription pass;
    pass.Name = "Orthonormal basis probe";
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.SideEffect = true;
    pass.Dispatch = &dispatch;
    REQUIRE(rhi::AddGraphPass(device, graph, pass) == RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, {HEADLESS_EXTENT_PIXELS, HEADLESS_EXTENT_PIXELS, 0, 0, 0, 1}) ==
            rhi::DeviceStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(WaitForGpu([&] { return rhi::ExecuteOrderedGraph(device, surface, graph, completion); },
                       RasterStatus::NotReady) == RasterStatus::Ready);
    WaitUntilReady(device, completion);

    rhi::ReadbackTicket ticket;
    REQUIRE(IsAccepted(rhi::RequestBufferReadback(device, buffer, 0, PROBE_BYTES, ticket)) == true);
    WaitUntilReady(device, ticket);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(inoutProbes.GetData()), PROBE_BYTES) ==
            RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
}
} // namespace

TEST_CASE("GPU orthonormal bases remain orthonormal, right-handed and match the CPU at the poles",
          "[renderer][gpu][reference-compute][orthonormal-basis][restir-gi-sampling-frame]")
{
    // Duff et al., Section 2. Preserve their rounded binary32 inputs: re-normalizing can hide the loss of precision.
    const math::Vector4 lostOrthogonalityWorld{0.00038527316F, 0.00038460016F, -0.99999988079F, 0};
    const math::Vector4 flippedHandednessWorld{-0.00019813581F, -0.00008946839F, -0.99999988079F, 0};
    SamplingFrameProbes probes{{
        {lostOrthogonalityWorld, {}, {}},
        {flippedHandednessWorld, {}, {}},
        {{0, 0, -1, 0}, {}, {}},
        {{0, 0, 1, 0}, {}, {}},
        {{1, 0, -Z_SIGN_BOUNDARY_OFFSET, 0}, {}, {}},
        {{1, 0, Z_SIGN_BOUNDARY_OFFSET, 0}, {}, {}},
        {{1, 0, -0.0F, 0}, {}, {}},
        {{1, 0, 0.0F, 0}, {}, {}},
    }};
    const SamplingFrameProbes inputs = probes;
    RunSamplingFrameProbe(probes);

    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        CAPTURE(index);
        const math::Vector4& inputWorld = inputs[index].NormalWorld;
        const math::Vector4& tangent = probes[index].TangentWorld;
        const math::Vector4& bitangent = probes[index].BitangentWorld;
        const math::Vector3 normalWorld{inputWorld.X, inputWorld.Y, inputWorld.Z};
        const math::Vector3 tangentWorld{tangent.X, tangent.Y, tangent.Z};
        const math::Vector3 bitangentWorld{bitangent.X, bitangent.Y, bitangent.Z};
        REQUIRE(math::IsFinite(tangentWorld) == true);
        REQUIRE(math::IsFinite(bitangentWorld) == true);
        CHECK(math::Abs(math::Dot(tangentWorld, tangentWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(bitangentWorld, bitangentWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, normalWorld) - 1) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, tangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(normalWorld, bitangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(tangentWorld, bitangentWorld)) < FRAME_TOLERANCE);
        CHECK(math::Abs(math::Dot(math::Cross(tangentWorld, bitangentWorld), normalWorld) - 1) < FRAME_TOLERANCE);
        // The shader is FoundationMath's port: it matches the CPU reference within binary32 rounding.
        const math::OrthonormalBasis cpuBasisWorld = math::MakeOrthonormalBasis(normalWorld);
        CHECK(math::Length(tangentWorld - cpuBasisWorld.Tangent) < FRAME_TOLERANCE);
        CHECK(math::Length(bitangentWorld - cpuBasisWorld.Bitangent) < FRAME_TOLERANCE);
    }
}
