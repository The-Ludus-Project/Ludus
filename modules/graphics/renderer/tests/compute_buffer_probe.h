#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::renderer_tests
{
using namespace foundation;
namespace rhi = graphics::rhi;
using rhi::RasterStatus;

constexpr uint32 HEADLESS_EXTENT_PIXELS = 16;

struct RhiSession final
{
    ~RhiSession()
    {
        rhi::Shutdown();
    }
};

inline bool IsAccepted(RasterStatus status) noexcept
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

inline void RunComputeBufferProbe(const rhi::RasterShaderDescription& shader,
                                  uint32 groupCount,
                                  BorrowedView<uint8> inoutBytes,
                                  bool isFloat64Required = false)
{
    REQUIRE(inoutBytes.IsValid() == true);
    REQUIRE(inoutBytes.GetSize() > 0);
    rhi::Shutdown();
    const RhiSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.Preferred.HasShaderFloat64 = isFloat64Required;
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
    if (isFloat64Required == true)
    {
        rhi::DeviceInfo info;
        REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
        REQUIRE(info.Supported.HasShaderFloat64 == info.Enabled.HasShaderFloat64);
        REQUIRE(info.UnmetPreferences.HasShaderFloat64 != info.Enabled.HasShaderFloat64);
        if (info.Enabled.HasShaderFloat64 == false)
        {
            rhi::RasterShaderHandle rejected;
            REQUIRE(rhi::CreateRasterShader(device, shader, rejected) == RasterStatus::Unsupported);
            REQUIRE(rhi::GetStatus(device, rejected) == RasterStatus::InvalidHandle);
            SKIP("[capability-unavailable:shader-float64] Select a device with native float64 shader arithmetic");
        }
    }

    rhi::BufferHandle buffer;
    const BorrowedView<const uint8> contents = inoutBytes;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         {
                                             .Role = rhi::BufferRole::Storage,
                                             .Size = inoutBytes.GetSize(),
                                         },
                                         contents,
                                         buffer)) == true);
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
    WaitUntilReady(device, buffer);
    WaitUntilReady(device, shaderHandle);
    WaitUntilReady(device, layout);

    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = buffer, .Size = inoutBytes.GetSize() };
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
                            inoutBytes.GetSize(),
                            rhi::RasterVisibility::Compute};
    const rhi::ComputeDispatch dispatch{ .Pipeline = pipeline, .Bindings = bindings, .Groups = {groupCount, 1, 1} };
    rhi::GraphPassDescription pass;
    pass.Name = "Compute buffer probe";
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
    REQUIRE(IsAccepted(rhi::RequestBufferReadback(device, buffer, 0, inoutBytes.GetSize(), ticket)) == true);
    WaitUntilReady(device, ticket);
    REQUIRE(rhi::CopyReadback(device, ticket, inoutBytes.GetDataOrNull(), inoutBytes.GetSize()) == RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
}
} // namespace ludus::renderer_tests
