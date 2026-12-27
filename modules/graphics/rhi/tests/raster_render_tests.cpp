#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/pipeline_preparation.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/native_window.h>
#include <string_view>

#include "cull.h"
#include "cull_slots.h"
#include "internal/gpu_scope_backend.h"
#include "internal/measurement.h"
#include "internal/readback.h"
#include "merged_frame.h"
#if defined(LUDUS_TEST_METAL)
#    include "metal_recording_tests.h"
#endif
#include "ordered_frame.h"
#include "raster.h"
#include "raster_slots.h"
#include "raster_test_readiness.h"

#include <catch2/catch_test_macros.hpp>
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;
namespace
{
template <typename T, usize N>
ludus::foundation::BorrowedView<const uint8> RasterBytes(const T (&data)[N]) noexcept
{
    return {reinterpret_cast<const uint8*>(data), sizeof(data)};
}

#if defined(LUDUS_PLATFORM_LINUX)
constexpr uint32 CAPTURE_WIDTH = 96;
constexpr uint32 CAPTURE_HEIGHT = 64;
constexpr usize RGBA_BYTES_PER_PIXEL = 4;
constexpr usize ROW_BYTES = CAPTURE_WIDTH * RGBA_BYTES_PER_PIXEL;
using CapturePixels = StaticArray<uint8, ROW_BYTES * CAPTURE_HEIGHT>;

void CheckAnnotationFrame(rhi::DeviceHandle device,
                          rhi::SurfaceHandle surface,
                          rhi::OrderedGraph& inoutGraph,
                          bool shouldPresent)
{
    const char* destinationOrNull = std::getenv("LUDUS_RENDERDOC_CAPTURE_DIRECTORY");
    rhi::GraphicsCaptureIdentity identity;
    REQUIRE(rhi::SetFrameTarget(device,
                                surface,
                                {
                                    .Width = CAPTURE_WIDTH,
                                    .Height = CAPTURE_HEIGHT,
                                    .ShouldPresentToSurface = shouldPresent,
                                }) == rhi::DeviceStatus::Ready);
    if (destinationOrNull != nullptr)
    {
        rhi::GraphicsCaptureRequest request;
        request.Target.Role = rhi::GraphicsCaptureTargetRole::Standalone;
        request.Destination = {destinationOrNull, std::strlen(destinationOrNull)};
        REQUIRE(rhi::RequestGraphicsCapture(device, request, identity) == rhi::GraphicsCaptureError::None);
    }

    constexpr std::string_view VIEW = "Viewport/Scene";
    constexpr std::string_view GRAPH = "Graph/G0Capture";
    rhi::GpuScopeDescription view;
    rhi::GpuScopeDescription graph;
    REQUIRE(rhi::MakeGpuScope(1, {VIEW.data(), VIEW.size()}, view) == true);
    REQUIRE(rhi::MakeGpuScope(2, {GRAPH.data(), GRAPH.size()}, graph) == true);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginGpuScope(device, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginGpuScope(device, graph) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EncodeOrderedGraph(device, surface, inoutGraph) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndGpuScope(device) == rhi::RasterStatus::Ready);
    // Leave the outer scope open deliberately. Submission must balance the native labels.
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::EndGpuScope(device) == rhi::RasterStatus::InvalidState);
    rhi::testing::RequireReady(device, completion);
    if (destinationOrNull != nullptr)
    {
        rhi::GraphicsCaptureReport report;
        REQUIRE(rhi::GetGraphicsCaptureReport(identity, report) == rhi::GraphicsCaptureError::None);
        INFO(report.Diagnostic.GetData());
        REQUIRE(report.State == rhi::GraphicsCaptureState::Complete);
        REQUIRE(report.IsManifestPublished == true);
        REQUIRE(report.CapturedFrame == report.RequestedFrame + 1);
    }
}

void CheckWaylandAnnotations(rhi::DeviceHandle device,
                             rhi::SurfaceHandle surface,
                             const ludus::qa::OrderedFrameInputs& inputs)
{
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == rhi::RasterStatus::Ready);
    REQUIRE(adapter.SoftwareKnown == true);
    REQUIRE(adapter.Software == false);
    constexpr std::string_view UNIFORM = "G0/UniformBuffer";
    constexpr std::string_view IMAGE = "G0/InputTexture";
    constexpr std::string_view COLOR = "G0/OffscreenColor";
    REQUIRE(rhi::SetDebugName(device, inputs.Tint, {UNIFORM.data(), UNIFORM.size()}) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetDebugName(device, inputs.Image, {IMAGE.data(), IMAGE.size()}) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetDebugName(device, inputs.Offscreen, {COLOR.data(), COLOR.size()}) == rhi::RasterStatus::Ready);
    rhi::OrderedGraph graph;
    rhi::GraphReport report;
    constexpr uint32 LAYERS = 8;
    // The eighth layer blends over the red texel at (12, 16). Reject two equally blank images.
    constexpr usize RED_SAMPLE = 16 * ROW_BYTES + 12 * RGBA_BYTES_PER_PIXEL;
    constexpr uint8 EXPECTED_RED = 191;
    CapturePixels baseline;
    CapturePixels merged;
    for (const bool shouldPresent : {true, false})
    {
        for (const bool shouldMerge : {false, true})
        {
            CAPTURE(shouldPresent, shouldMerge);
            REQUIRE(ludus::qa::BuildMergedFrame(device,
                                                inputs,
                                                graph,
                                                report,
                                                shouldMerge,
                                                LAYERS,
                                                false,
                                                {},
                                                {},
                                                shouldPresent) == rhi::RasterStatus::Ready);
            REQUIRE(report.MergedPasses == (shouldMerge == true ? LAYERS - 1 : 0));
            CheckAnnotationFrame(device, surface, graph, shouldPresent);
            rhi::ReadbackTicket ticket;
            REQUIRE(rhi::RequestTextureReadback(device,
                                                inputs.Offscreen,
                                                {0, 0, 0, CAPTURE_WIDTH, CAPTURE_HEIGHT},
                                                ROW_BYTES,
                                                ticket) == rhi::RasterStatus::Pending);
            rhi::testing::RequireReady(device, ticket);
            CapturePixels& pixels = shouldMerge == true ? merged : baseline;
            REQUIRE(rhi::CopyReadback(device, ticket, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
            CHECK(pixels[RED_SAMPLE] == EXPECTED_RED);
        }
        REQUIRE(std::memcmp(baseline.GetData(), merged.GetData(), baseline.GetSize()) == 0);
    }
    REQUIRE(ludus::qa::BuildOrderedFrame(device, inputs, graph, report, false) == rhi::RasterStatus::Ready);
    REQUIRE(report.Culled[0] == true);
    CheckAnnotationFrame(device, surface, graph, true);
}
#endif
} // namespace

static void CheckPortableRaster(bool shouldTestRecording, rhi::WindowInfo window = { .Width = 96, .Height = 64 })
{
    const bool isWayland = window.System == ludus::platform::WindowSystem::Wayland;
    int32 mode = shouldTestRecording == true || isWayland == true ? 7 : 0;
    bool shouldWriteColor = true;
    bool shouldForceTiming = shouldTestRecording;
    bool shouldDiscardFinalDepth = false;
    if (shouldTestRecording == false && isWayland == false)
    {
        SECTION("Linear RGBA8 sampling and depth") {}
        SECTION("Disabled color writes retain the frame clear")
        {
            shouldWriteColor = false;
        }
        SECTION("sRGB sampling decodes to linear output")
        {
            mode = 1;
        }
        SECTION("Premultiplied alpha blends over the frame clear")
        {
            mode = 2;
        }
        SECTION("Ordered graph optimizes unobservable passes")
        {
            mode = 3;
            shouldForceTiming = true;
        }
        SECTION("Ordered graph reference keeps every legal pass")
        {
            mode = 4;
        }
        SECTION("Compute culling and indexed indirect drawing")
        {
            mode = 5;
        }
        SECTION("Authored CPU culling and direct drawing")
        {
            mode = 6;
        }
        SECTION("R5 merged painter order matches unmerged complete image")
        {
            mode = 7;
        }
        SECTION("R7 instrumented graph frames and query reuse")
        {
            mode = 7;
            shouldForceTiming = true;
        }
        SECTION("R5 final depth discard preserves depth tests and matches the unmerged image")
        {
            mode = 7;
            shouldDiscardFinalDepth = true;
        }
    }
    const bool graphMode = mode >= 3;
    const bool computeMode = mode == 5;
    struct Guard final
    {
        ~Guard() noexcept
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    rhi::DeviceDescription description;
    description.EnableGpuTiming = shouldForceTiming == true || std::getenv("LUDUS_RHI_GPU_TIMING") != nullptr;
    description.Required.PortableRaster = true;
    description.Required.Compute = computeMode;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, device, surface, &failure);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        REQUIRE(rhi::GetStartup().State == rhi::StartupState::Idle);
        SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    const auto vertex = ludus::shaders::raster::Vertex();
    const auto fragment = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle vs, fs;
    REQUIRE(rhi::CreateRasterShader(device, vertex, vs) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(device, fragment, fs) == rhi::RasterStatus::Ready);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    const float32 tint[4]{1, 1, 1, 1};
    const float32 dim[4]{mode == 7 ? .25F : .5F, .5F, mode == 7 ? .125F : .5F, mode == 7 ? .5F : 1};
    rhi::BufferHandle uniform, backgroundUniform;
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Uniform, sizeof(tint)}, RasterBytes(tint), uniform) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Uniform, sizeof(dim)}, RasterBytes(dim), backgroundUniform) ==
            rhi::RasterStatus::Ready);
    uint8 image[16]{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    if (mode == 1 || mode == 2)
    {
        for (usize i = 0; i < sizeof(image); ++i)
        {
            if (i % 4 == 3)
            {
                image[i] = mode == 2 ? 128 : 255;
            }
            else if (image[i] != 0)
            {
                image[i] = 128;
            }
        }
    }
    rhi::TextureHandle texture;
    rhi::TextureViewHandle view;
    rhi::SamplerHandle sampler;
    const rhi::RasterStatus textureStatus =
        rhi::CreateTexture(device,
                           {2, 2, mode == 1 ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm},
                           {image, 8},
                           texture);
    rhi::testing::RequireReady(device, texture, textureStatus);
    REQUIRE(rhi::CreateTextureView(device, texture, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateSampler(device, {}, sampler) == rhi::RasterStatus::Ready);
    rhi::RasterBindingResource resources[3];
    resources[0].Binding = ludus::shaders::raster::slots::TINT;
    resources[0].Buffer = uniform;
    resources[0].Size = 16;
    resources[1].Binding = ludus::shaders::raster::slots::IMAGE;
    resources[1].Texture = view;
    resources[2].Binding = ludus::shaders::raster::slots::IMAGE_SAMPLER;
    resources[2].Sampler = sampler;
    rhi::BindingSetHandle set, backgroundSet;
    REQUIRE(rhi::CreateBindingSet(device, layout, resources, set) == rhi::RasterStatus::Ready);
    resources[0].Buffer = backgroundUniform;
    REQUIRE(rhi::CreateBindingSet(device, layout, resources, backgroundSet) == rhi::RasterStatus::Ready);
    if (graphMode == false)
    {
        // Public destruction detaches ownership while snapshots still retain records.
        REQUIRE(rhi::Destroy(device, texture) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, view) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, sampler) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, uniform) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, backgroundUniform) == rhi::RasterStatus::Ready);
    }
    const rhi::RasterVertexStream streams[2]{{20, false}, {8, true}};
    const rhi::RasterVertexAttribute attributes[3]{
        {ludus::shaders::raster::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float3},
        {ludus::shaders::raster::locations::INPUT_UV, 0, 12, rhi::RasterVertexFormat::Float2},
        {ludus::shaders::raster::locations::INPUT_OFFSET, 1, 0, rhi::RasterVertexFormat::Float2}};
    rhi::PipelineRequest request;
    rhi::RasterPipelineDescription pipelineDescription{vs,
                                                       fs,
                                                       layout,
                                                       streams,
                                                       attributes,
                                                       true,
                                                       mode == 2,
                                                       graphMode == true ? rhi::RasterTarget::Rgba8Unorm
                                                                         : rhi::RasterTarget::Surface};
    pipelineDescription.ShouldWriteColor = shouldWriteColor;
    REQUIRE(rhi::RequestPipeline(device, pipelineDescription, request) == rhi::RasterStatus::Pending);
    REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(rhi::GetRequestedPipeline(device, request, pipeline) == rhi::RasterStatus::Ready);
    const float32 points[20]{-.4F, -.75F, .25F, 0, 1, -.4F, .75F,  .25F, 0, 0,
                             .4F,  .75F,  .25F, 1, 0, .4F,  -.75F, .25F, 1, 1};
    const float32 back[20]{-.95F, -.95F, .75F, 0, 1, -.95F, .95F,  .75F, 0, 0,
                           .95F,  .95F,  .75F, 1, 0, .95F,  -.95F, .75F, 1, 1};
    float32 offsets[4]{};
    REQUIRE(ludus::qa::CullCpuInstances(offsets) == 2);
    const float32 undefinedOffsets[4]{};
    uint8 computePixels[96 * 64 * 4]{};
    const float32 center[2]{0, 0};
    const uint16 indices[6]{0, 1, 2, 0, 2, 3};
    rhi::BufferHandle vertices, background, instances, centerInstance, index;
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Vertex, sizeof(points)}, RasterBytes(points), vertices) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Vertex, sizeof(back)}, RasterBytes(back), background) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device,
                              {computeMode ? rhi::BufferRole::StorageVertex : rhi::BufferRole::Vertex, sizeof(offsets)},
                              computeMode ? RasterBytes(undefinedOffsets) : RasterBytes(offsets),
                              instances) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Vertex, sizeof(center)}, RasterBytes(center), centerInstance) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Index16, sizeof(indices)}, RasterBytes(indices), index) ==
            rhi::RasterStatus::Ready);
    rhi::RasterVertexSlice slices[2]{{vertices, 0, sizeof(points)}, {instances, 0, sizeof(offsets)}};
    const rhi::RasterDraw draw{pipeline, set, slices, index, 0, 6, 4, 2};
    const float64 clear = mode == 2 ? .25 : 0;
    REQUIRE(rhi::SetFrameTarget(device, surface, {96, 64, clear, clear, clear, 1}) == rhi::DeviceStatus::Ready);
    rhi::SubmissionToken completion;
    if (graphMode)
    {
        rhi::TextureHandle offscreen, unused;
        rhi::TextureViewHandle offscreenView;
        rhi::BindingSetHandle compositeSet;
        rhi::RasterPipelineHandle ui, composite;
        rhi::BufferHandle fullscreen;
        REQUIRE(rhi::CreateTexture(device, {96, 64, rhi::RasterFormat::Rgba8Unorm, true}, {}, offscreen) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateTexture(device, {96, 64, rhi::RasterFormat::Rgba8Unorm, true}, {}, unused) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateTextureView(device, offscreen, offscreenView) == rhi::RasterStatus::Ready);
        resources[0].Buffer = uniform;
        resources[1].Texture = offscreenView;
        REQUIRE(rhi::CreateBindingSet(device, layout, resources, compositeSet) == rhi::RasterStatus::Ready);
        rhi::RasterPipelineDescription
            uiDescription{vs, fs, layout, streams, attributes, true, false, rhi::RasterTarget::Rgba8Unorm, false};
        if (mode == 7)
        {
            uiDescription.Depth = false;
            uiDescription.Blend = true;
        }
        REQUIRE(rhi::CreateRasterPipeline(device, uiDescription, ui) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CreateRasterPipeline(device, {vs, fs, layout, streams, attributes}, composite) ==
                rhi::RasterStatus::Ready);
        const float32 full[20]{-1, -1, 0, 0, 1, -1, 1, 0, 0, 0, 1, 1, 0, 1, 0, 1, -1, 0, 1, 1};
        REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Vertex, sizeof(full)}, RasterBytes(full), fullscreen) ==
                rhi::RasterStatus::Ready);
        ludus::qa::OrderedFrameInputs inputs{vertices,
                                             background,
                                             instances,
                                             centerInstance,
                                             index,
                                             uniform,
                                             backgroundUniform,
                                             fullscreen,
                                             texture,
                                             offscreen,
                                             unused,
                                             pipeline,
                                             ui,
                                             composite,
                                             set,
                                             backgroundSet,
                                             compositeSet,
                                             false};
#if defined(LUDUS_PLATFORM_LINUX)
        if (isWayland == true)
        {
            CheckWaylandAnnotations(device, surface, inputs);
            return;
        }
#endif
        rhi::ComputeDispatch dispatch;
        rhi::BufferHandle candidates, arguments;
        if (computeMode)
        {
            const auto& authored = ludus::qa::CULL_CANDIDATES;
            const uint32 zero[5]{};
            REQUIRE(rhi::CreateBuffer(device,
                                      {rhi::BufferRole::Storage, sizeof(authored)},
                                      RasterBytes(authored),
                                      candidates) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::CreateBuffer(device,
                                      {rhi::BufferRole::StorageIndirect, sizeof(zero)},
                                      RasterBytes(zero),
                                      arguments) == rhi::RasterStatus::Ready);
            const auto kernel = ludus::shaders::cull::Compute();
            rhi::RasterShaderHandle shader;
            rhi::BindingLayoutHandle computeLayout;
            REQUIRE(rhi::CreateRasterShader(device, kernel, shader) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::CreateBindingLayout(device, kernel.Bindings, computeLayout) == rhi::RasterStatus::Ready);
            namespace cull_slots = ludus::shaders::cull::slots;
            const rhi::RasterBindingResource bindings[]{{cull_slots::CANDIDATES, candidates, 0, 32},
                                                        {cull_slots::VISIBLE, instances, 0, 16},
                                                        {cull_slots::ARGUMENTS, arguments, 0, 20}};
            REQUIRE(rhi::CreateBindingSet(device, computeLayout, bindings, dispatch.Bindings) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rhi::CreateComputePipeline(device, {shader, computeLayout}, dispatch.Pipeline) ==
                    rhi::RasterStatus::Ready);
            inputs.Compute = &dispatch;
            inputs.Candidates = candidates;
            inputs.Arguments = arguments;
        }
        rhi::OrderedGraph graph;
        rhi::GraphReport report;
#if defined(LUDUS_TEST_METAL)
        if (shouldTestRecording == true)
        {
            rhi::testing::CheckMetalRecording(device, surface, inputs);
            return;
        }
#endif
        if (mode == 7)
        {
            uint8 baseline[96 * 64 * 4]{}, merged[96 * 64 * 4]{};
            // Optional benchmark output is test-only (ADR 0003). CPU setup includes
            // authoring/compile; execute includes acquire/encode/submit. A readback
            // waits for actual completion and checks every image outside those timers.
            const bool benchmark = std::getenv("LUDUS_RHI_BENCHMARK") != nullptr;
            if (benchmark)
            {
                rhi::MeasurementAdapter adapter;
                REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == rhi::RasterStatus::Ready);
                const auto printHex = [](std::string_view text) {
                    for (const char byte : text)
                    {
                        std::printf("%02x", static_cast<uint32>(static_cast<uint8>(byte)));
                    }
                };
                std::printf("R7ADAPTER,");
                printHex(adapter.Name);
                const rhi::AdapterDriverInfo& driver = adapter.Driver;
                std::printf(",%u,%u,%u,%u,%u,%u,%u,",
                            adapter.VendorId,
                            adapter.DeviceId,
                            adapter.DriverVersion,
                            adapter.SoftwareKnown == true ? 1U : 0U,
                            adapter.Software == true ? 1U : 0U,
                            static_cast<uint32>(driver.Kind),
                            driver.NativeId);
                printHex(driver.Name.GetView());
                std::printf(",");
                printHex(driver.Info.GetView());
                const rhi::DriverConformanceVersion& version = driver.ConformanceVersion;
                std::printf(",%u.%u.%u.%u\n",
                            static_cast<uint32>(version.Major),
                            static_cast<uint32>(version.Minor),
                            static_cast<uint32>(version.Subminor),
                            static_cast<uint32>(version.Patch));
                rhi::DeviceInfo profile;
                REQUIRE(rhi::GetDeviceInfo(device, profile) == rhi::DeviceStatus::Ready);
                std::printf("R7PROFILE,%u,%u,%u,%u,%u\n",
                            profile.Enabled.PortableRaster ? 1U : 0U,
                            profile.Enabled.Compute ? 1U : 0U,
                            profile.Enabled.OrderedRasterGraph ? 1U : 0U,
                            profile.Profile.Storage.ResourcesPerKind,
                            profile.Profile.Storage.DrawsPerFrame);
                std::printf("R5BACKEND,%u\n", static_cast<uint32>(rhi::GetStartup().SelectedBackend));
            }
            const uint32 counts[]{1, 8, 16, 31};
            const uint32 discardCounts[]{2};
            const BorrowedView<const uint32> layerCounts = shouldDiscardFinalDepth == true
                                                               ? BorrowedView<const uint32>{discardCounts}
                                                               : BorrowedView<const uint32>{counts};
            for (const uint32 layers : layerCounts)
            {
                const uint32 iterations = benchmark ? 144 : 1;
                for (uint32 iteration = 0; iteration < iterations; ++iteration)
                {
                    for (uint32 turn = 0; turn < 2; ++turn)
                    {
                        const bool merge = (turn + iteration) % 2 != 0;
                        const timing::Timestamp setupStart = timing::Now();
                        REQUIRE(ludus::qa::BuildMergedFrame(device,
                                                            inputs,
                                                            graph,
                                                            report,
                                                            merge,
                                                            layers,
                                                            shouldDiscardFinalDepth) == rhi::RasterStatus::Ready);
                        const timing::Timestamp armStart = timing::Now();
                        const auto armed =
                            description.EnableGpuTiming ? rhi::ArmGpuTiming(device) : rhi::RasterStatus::Unsupported;
                        REQUIRE((armed == rhi::RasterStatus::Ready || armed == rhi::RasterStatus::Unsupported));
                        const rhi::RasterStatus passesArmed = description.EnableGpuTiming == true
                                                                  ? rhi::ArmGpuPassTimings(device, benchmark == false)
                                                                  : rhi::RasterStatus::Unsupported;
                        REQUIRE(
                            (passesArmed == rhi::RasterStatus::Ready || passesArmed == rhi::RasterStatus::Unsupported));
                        const timing::Timestamp executeStart = timing::Now();
                        completion = {};
                        REQUIRE(rhi::ExecuteOrderedGraph(device, surface, graph, completion) ==
                                rhi::RasterStatus::Ready);
                        const timing::Timestamp executeEnd = timing::Now();
                        if (shouldForceTiming == true)
                        {
                            rhi::GpuTiming submittedTiming;
                            REQUIRE(rhi::GetGpuTiming(device, submittedTiming) == rhi::RasterStatus::Ready);
                            if (armed == rhi::RasterStatus::Ready)
                            {
                                REQUIRE((submittedTiming.State == rhi::GpuTimingState::Pending ||
                                         submittedTiming.State == rhi::GpuTimingState::Available));
                            }
                        }
                        REQUIRE(rhi::backend::ReadHeadlessPixels(merge ? merged : baseline));
                        const timing::Timestamp completionEnd = timing::Now();
                        rhi::GpuTiming timing;
                        rhi::AllocationTelemetry memory;
                        REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
                        REQUIRE(rhi::GetAllocationTelemetry(device, memory) == rhi::RasterStatus::Ready);
                        REQUIRE(timing.State != rhi::GpuTimingState::Armed);
                        REQUIRE(timing.State != rhi::GpuTimingState::Pending);
                        if (shouldForceTiming == true && armed == rhi::RasterStatus::Ready)
                        {
                            REQUIRE(timing.State == rhi::GpuTimingState::Available);
                        }
                        const timing::Timestamp pollEnd = timing::Now();
                        if (passesArmed == rhi::RasterStatus::Ready)
                        {
                            rhi::GpuPassTimings passes;
                            REQUIRE(rhi::GetGpuPassTimings(device, passes) == rhi::RasterStatus::Ready);
                            REQUIRE(passes.State == rhi::GpuTimingState::Available);
                            CHECK(passes.Count == report.RasterPasses);
                            uint32 logicalPassCount = 0;
                            for (usize passIndex = 0; passIndex < passes.Count; ++passIndex)
                            {
                                const rhi::GpuPassTiming& passTiming = passes.Passes[passIndex];
                                CHECK(passTiming.Timing.State == rhi::GpuTimingState::Available);
                                CHECK(passTiming.Statistics.HasPassingSamples == passes.HasOcclusionQueries);
                                CHECK(passTiming.Statistics.HasVertexInvocations == passes.HasVertexQueries);
                                logicalPassCount += passTiming.Scope.LogicalPassCount;
                            }
                            CHECK(logicalPassCount == report.RasterPasses + report.MergedPasses);
                        }
                        CHECK(report.RasterPasses == (merge ? 2 : layers + 1));
                        CHECK(report.MergedPasses == (merge ? layers - 1 : 0));
                        CHECK(report.DrawCount == layers + 2);
                        if (shouldDiscardFinalDepth == true)
                        {
                            rhi::RasterTextureState state;
                            REQUIRE(rhi::GetTextureState(device, offscreen, state) == rhi::RasterStatus::Ready);
                            CHECK(state.ColorDefined);
                            CHECK_FALSE(state.DepthDefined);
                        }
                        if (benchmark && iteration >= 16)
                        {
                            const auto ns = [](timing::Timestamp from, timing::Timestamp to) {
                                return static_cast<float64>(to.Nanoseconds - from.Nanoseconds);
                            };
                            std::printf("R7,%u,%u,%u,%u,%.0f,%.9g,%u,%.0f,%u,%.0f,%.0f,%.0f,%.0f,%u,%.0f,%.0f\n",
                                        layers,
                                        iteration - 16,
                                        merge ? 1U : 0U,
                                        static_cast<uint32>(timing.State),
                                        timing.DurationNanoseconds,
                                        timing.TickNanoseconds,
                                        timing.ValidBits,
                                        static_cast<float64>(memory.LogicalBytes),
                                        memory.ApiBytesAvailable ? 1U : 0U,
                                        static_cast<float64>(memory.ApiBytes),
                                        static_cast<float64>(memory.PeakObservedApiBytes),
                                        ns(armStart, executeStart),
                                        ns(completionEnd, pollEnd),
                                        memory.AllocatorBlockBytesAvailable ? 1U : 0U,
                                        static_cast<float64>(memory.AllocatorBlockBytes),
                                        static_cast<float64>(memory.PeakObservedAllocatorBlockBytes));
                            std::printf("R5,%u,%u,%u,%.0f,%.0f,%.0f,%u,%u,%.0f,%.0f,%.0f\n",
                                        layers,
                                        iteration - 16,
                                        merge ? 1U : 0U,
                                        ns(setupStart, executeStart),
                                        ns(executeStart, executeEnd),
                                        ns(executeEnd, completionEnd),
                                        report.RasterPasses,
                                        report.DrawCount,
                                        static_cast<float64>(report.PlanStorageBytes),
                                        static_cast<float64>(report.BufferBytes),
                                        static_cast<float64>(report.TextureBytes));
                        }
                    }
                    REQUIRE(std::memcmp(baseline, merged, sizeof(baseline)) == 0);
                    if (shouldDiscardFinalDepth == true)
                    {
                        const usize centerRed = (usize{16} * 96 + 12) * 4;
                        const usize backgroundRed = (usize{16} * 96 + 4) * 4;
                        CHECK(baseline[centerRed] == 255);
                        CHECK(baseline[backgroundRed] == 64);
                    }
                    else if (layers > 1)
                    {
                        // Different hues make painter-order reversal observable;
                        // equal images alone would allow two identically empty results.
                        const usize top = (usize{16} * 96 + 12) * 4;
                        const usize bottom = (usize{48} * 96 + 12) * 4;
                        CHECK(baseline[top] == (layers % 2 == 0 ? 191 : 255));
                        CHECK(baseline[top + 1] == 0);
                        CHECK(baseline[top + 2] == 0);
                        CHECK(baseline[top + 3] == 255);
                        CHECK(baseline[bottom + 2] == (layers % 2 == 0 ? 159 : 255));
                    }
                }
            }
            return;
        }
        REQUIRE(ludus::qa::BuildOrderedFrame(device, inputs, graph, report, mode == 4) == rhi::RasterStatus::Ready);
        // Plan retention, not public ownership, protects attachments during submit.
        if (computeMode == false)
        {
            REQUIRE(rhi::Destroy(device, offscreen) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::Destroy(device, unused) == rhi::RasterStatus::Ready);
        }
        REQUIRE(rhi::Destroy(device, offscreenView) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus passesArmed =
            description.EnableGpuTiming == true ? rhi::ArmGpuPassTimings(device, true) : rhi::RasterStatus::Unsupported;
        REQUIRE((passesArmed == rhi::RasterStatus::Ready || passesArmed == rhi::RasterStatus::Unsupported));
        // NowTicks and timing::Now read the same monotonic clock; calibrated passes must lie inside this window.
        const uint64 executeTicks = timing::Now().Nanoseconds;
        REQUIRE(rhi::ExecuteOrderedGraph(device, surface, graph, completion) == rhi::RasterStatus::Ready);
        if (passesArmed == rhi::RasterStatus::Ready)
        {
            REQUIRE(rhi::backend::ReadHeadlessPixels(computePixels));
            rhi::GpuPassTimings passes;
            REQUIRE(rhi::GetGpuPassTimings(device, passes) == rhi::RasterStatus::Ready);
            const uint64 pollTicks = timing::Now().Nanoseconds;
            REQUIRE(passes.State == rhi::GpuTimingState::Available);
            CHECK(passes.Count == report.RasterPasses + report.ComputePasses);
            uint32 computePassCount = 0;
            usize calibratedPassCount = 0;
            for (usize passIndex = 0; passIndex < passes.Count; ++passIndex)
            {
                const rhi::GpuPassTiming& passTiming = passes.Passes[passIndex];
                CHECK(passTiming.Timing.State == rhi::GpuTimingState::Available);
                const bool isRaster = passTiming.Kind == rhi::GpuPassKind::Raster;
                CHECK(passTiming.Statistics.HasPassingSamples ==
                      (isRaster == true && passes.HasOcclusionQueries == true));
                CHECK(passTiming.Statistics.HasFragmentInvocations ==
                      (isRaster == true && passes.HasFragmentQueries == true));
                if (passTiming.Kind == rhi::GpuPassKind::Compute)
                {
                    ++computePassCount;
                }
                if (passTiming.HasCpuInterval == true)
                {
                    ++calibratedPassCount;
                    CHECK(passTiming.StartTicks + passes.ClockUncertaintyNanoseconds >= executeTicks);
                    CHECK(passTiming.StartTicks <= passTiming.EndTicks);
                    CHECK(passTiming.EndTicks <= pollTicks + passes.ClockUncertaintyNanoseconds);
                }
            }
            CHECK(computePassCount == report.ComputePasses);
#if defined(LUDUS_PLATFORM_MACOS)
            // Metal maps stage-boundary counters onto the CPU trace clock.
            CHECK(calibratedPassCount == passes.Count);
#elif defined(LUDUS_PLATFORM_WINDOWS)
            // Direct3D 12 currently exposes duration-only pass timings.
            CHECK(calibratedPassCount == 0);
#else
            // Vulkan maps timestamp queries through calibrated timestamps when the device admitted
            // them; without the extension every pass stays duration-only.
            CHECK(calibratedPassCount == (rhi::backend::HasPassClockCalibration() == true ? passes.Count : 0));
#endif
            CHECK((calibratedPassCount == 0) == (passes.ClockUncertaintyNanoseconds == 0));
            CHECK(passes.ClockUncertaintyNanoseconds <= rhi::internal::MAX_CLOCK_UNCERTAINTY_NANOSECONDS);
        }
        if (computeMode)
        {
            rhi::ReadbackTicket ticket;
            REQUIRE(rhi::RequestBufferReadback(device, arguments, 0, 20, ticket) == rhi::RasterStatus::Pending);
            timing::Deadline until;
            REQUIRE(until.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
            while (rhi::GetStatus(device, ticket) == rhi::RasterStatus::Pending &&
                   until.IsExpired(timing::Now()) == false)
            {
                threading::SleepFor(timing::Milliseconds(1));
            }
            uint32 actual[5]{};
            REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(actual), sizeof(actual)) ==
                    rhi::RasterStatus::Ready);
            const uint32 expected[5]{6, 2, 0, 0, 0};
            CHECK(std::memcmp(actual, expected, sizeof(actual)) == 0);
            REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::backend::ReadHeadlessPixels(computePixels));
            rhi::BufferHandle cpuInstances;
            REQUIRE(rhi::CreateBuffer(device,
                                      {rhi::BufferRole::Vertex, sizeof(offsets)},
                                      RasterBytes(offsets),
                                      cpuInstances) == rhi::RasterStatus::Ready);
            inputs.Compute = nullptr;
            inputs.Instances = cpuInstances;
            REQUIRE(ludus::qa::BuildOrderedFrame(device, inputs, graph, report, false) == rhi::RasterStatus::Ready);
            completion = {};
            REQUIRE(rhi::ExecuteOrderedGraph(device, surface, graph, completion) == rhi::RasterStatus::Ready);
        }
    }
    else
    {
        rhi::CommandBatch batch;
        REQUIRE(rhi::BeginCommands(device, batch) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::RecordDraw(device, batch, draw) == rhi::RasterStatus::Ready);
        const rhi::RasterVertexSlice backgroundSlices[2]{{background, 0, sizeof(back)},
                                                         {centerInstance, 0, sizeof(center)}};
        REQUIRE(rhi::RecordDraw(device, batch, {pipeline, backgroundSet, backgroundSlices, index, 0, 6, 4, 1}) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, request) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, set) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, backgroundSet) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, vertices) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, instances) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, index) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::FinishCommands(device, batch) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::SubmitCommands(device, surface, batch, completion) == rhi::RasterStatus::Ready);
    }
    uint8 pixels[96 * 64 * 4]{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(pixels));
    CHECK(rhi::GetStatus(device, completion) == rhi::RasterStatus::Ready);
    if (computeMode)
    {
        CHECK(std::memcmp(pixels, computePixels, sizeof(pixels)) == 0);
    }
    const uint8 high = shouldWriteColor == false ? 0 : mode == 1 ? 55 : mode == 2 ? 160 : 255;
    const uint8 low = mode == 2 ? 32 : 0;
    const uint32 xs[4]{12, 36, 60, 84};
    for (usize i = 0; i < 4; ++i)
    {
        const usize top = (usize{16} * 96 + xs[i]) * 4;
        const usize bottom = (usize{48} * 96 + xs[i]) * 4;
        const bool left = i % 2 == 0;
        CHECK(pixels[top] == (left ? high : low));
        CHECK(pixels[top + 1] == (left ? low : high));
        CHECK(pixels[top + 2] == low);
        CHECK(pixels[top + 3] == 255);
        CHECK(pixels[bottom] == (left ? low : high));
        CHECK(pixels[bottom + 1] == (left ? low : high));
        CHECK(pixels[bottom + 2] == high);
        CHECK(pixels[bottom + 3] == 255);
    }
}

#if defined(LUDUS_PLATFORM_LINUX)
TEST_CASE("Wayland Vulkan presented and offscreen annotation captures", "[.gpu-annotations]")
{
    ludus::platform::WindowManager manager;
    REQUIRE(manager.Initialize({}) == true);
    UniquePtr<ludus::platform::Window> window;
    REQUIRE(manager.CreateWindow({ .Name = "Ludus GPU annotations", .Width = CAPTURE_WIDTH, .Height = CAPTURE_HEIGHT },
                                 window) == true);
    const rhi::WindowInfo native = window->GetNativeWindowInfo();
    REQUIRE(native.System == ludus::platform::WindowSystem::Wayland);
    CheckPortableRaster(false, native);
}
#endif

TEST_CASE("Portable indexed instances preserve texture origin, depth and detached binding snapshots",
          "[rhi][gpu][raster]")
{
    CheckPortableRaster(false);
}
#if defined(LUDUS_TEST_METAL)
TEST_CASE("R15 Metal worker recording", "[rhi][gpu][raster][recording]")
{
    CheckPortableRaster(true);
}
#endif

TEST_CASE("Native upload and readback rings preserve bytes across source destruction", "[rhi][gpu][lifetime]")
{
    struct Guard final
    {
        ~Guard() noexcept
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const auto started = rhi::CreateDevice({}, { .Width = 16, .Height = 16 }, description, device, surface, &failure);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter on this host");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    const rhi::BufferRole roles[]{rhi::BufferRole::Uniform,
                                  rhi::BufferRole::Vertex,
                                  rhi::BufferRole::Index16,
                                  rhi::BufferRole::Index32};
    for (const auto role : roles)
    {
        uint8 bytes[16]{1, 2, 3, 4, 5, 6, 7, 8};
        rhi::UploadTicket upload;
        REQUIRE(rhi::RequestBufferUpload(device, {role, sizeof(bytes)}, bytes, sizeof(bytes), upload) ==
                rhi::RasterStatus::Pending);
        bytes[0] = 99;
        timing::Deadline until;
        REQUIRE(until.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
        while (rhi::GetStatus(device, upload) == rhi::RasterStatus::Pending && until.IsExpired(timing::Now()) == false)
        {
            threading::SleepFor(timing::Milliseconds(1));
        }
        rhi::BufferHandle buffer;
        REQUIRE(rhi::TakeUploadedBuffer(device, upload, buffer) == rhi::RasterStatus::Ready);
        rhi::ReadbackTicket readback;
        REQUIRE(rhi::RequestBufferReadback(device, buffer, 0, sizeof(bytes), readback) == rhi::RasterStatus::Pending);
        REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
        while (rhi::GetStatus(device, readback) == rhi::RasterStatus::Pending &&
               until.IsExpired(timing::Now()) == false)
        {
            threading::SleepFor(timing::Milliseconds(1));
        }
        uint8 actual[16]{};
        REQUIRE(rhi::CopyReadback(device, readback, actual, sizeof(actual)) == rhi::RasterStatus::Ready);
        bytes[0] = 1;
        CHECK(std::memcmp(actual, bytes, sizeof(bytes)) == 0);
        REQUIRE(rhi::Release(device, readback) == rhi::RasterStatus::Ready);
    }
}

// Windows native shader/pipeline preparation is synchronous; its profile workload uses the image oracle above.
#if defined(LUDUS_PLATFORM_MACOS) || defined(LUDUS_PLATFORM_LINUX)
TEST_CASE("Native asynchronous compute preparation retains detached dependencies and drains on shutdown",
          "[rhi][gpu][async-preparation]")
{
    struct SessionGuard final
    {
        ~SessionGuard()
        {
            rhi::Shutdown();
        }
    } session;
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 16, .Height = 16 }, description, device, surface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No native GPU adapter on this host");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RasterShaderDescription kernel = ludus::shaders::cull::Compute();
    kernel.ShouldPrepareAsynchronously = true;
    rhi::RasterShaderHandle shader;
    REQUIRE(rhi::CreateRasterShader(device, kernel, shader) == rhi::RasterStatus::Pending);
    const auto awaitReady = [&]<typename Handle>(const Handle& handle) {
        timing::Deadline deadline;
        REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
        rhi::RasterStatus status = rhi::GetStatus(device, handle);
        while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = rhi::GetStatus(device, handle);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    awaitReady(shader);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, kernel.Bindings, layout) == rhi::RasterStatus::Ready);
    rhi::ComputePipelineHandle pipeline;
    struct PipelinePause final
    {
        PipelinePause()
        {
            rhi::backend::SetNativePipelinePreparationPaused(true);
        }
        ~PipelinePause()
        {
            rhi::backend::SetNativePipelinePreparationPaused(false);
        }
    };
    {
        PipelinePause pause;
        REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, pipeline) == rhi::RasterStatus::Pending);
        REQUIRE(rhi::Destroy(device, shader) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::GetStatus(device, pipeline) == rhi::RasterStatus::Pending);
    }
    awaitReady(pipeline);
    REQUIRE(rhi::Destroy(device, pipeline) == rhi::RasterStatus::Ready);
    // Shutdown must drain accepted native work before freeing a borrowed input/device.
    REQUIRE(rhi::CreateRasterShader(device, kernel, shader) == rhi::RasterStatus::Pending);
    awaitReady(shader);
    REQUIRE(rhi::CreateBindingLayout(device, kernel.Bindings, layout) == rhi::RasterStatus::Ready);
    {
        PipelinePause pause;
        REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, pipeline) == rhi::RasterStatus::Pending);
        rhi::Shutdown();
    }
    REQUIRE(rhi::GetStatus(device, pipeline) == rhi::RasterStatus::InvalidHandle);
}
TEST_CASE("Raster pipeline preparation reports creations, shared requests and first-use misses",
          "[rhi][gpu][pipeline-preparation]")
{
    struct SessionGuard final
    {
        ~SessionGuard()
        {
            rhi::backend::SetNativePipelinePreparationPaused(false);
            rhi::Shutdown();
        }
    } session;
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    constexpr uint32 EXTENT = 16;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No native GPU adapter on this host");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    const rhi::RasterShaderDescription vertex = ludus::shaders::raster::Vertex();
    const rhi::RasterShaderDescription fragment = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle vs;
    rhi::RasterShaderHandle fs;
    REQUIRE(rhi::CreateRasterShader(device, vertex, vs) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(device, fragment, fs) == rhi::RasterStatus::Ready);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    rhi::PipelinePreparationReport report;
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.NativeCreations == 0);
    CHECK(report.ResidentPipelines == 0);
    // No backend measures pipeline driver memory; artifact bytes are never reported in its place.
    CHECK(report.HasDriverMemory == false);
    CHECK(report.DriverMemoryBytes == 0);
    const rhi::RasterVertexStream streams[2]{{20, false}, {8, true}};
    const rhi::RasterVertexAttribute attributes[3]{
        {ludus::shaders::raster::locations::INPUT_POSITION, 0, 0, rhi::RasterVertexFormat::Float3},
        {ludus::shaders::raster::locations::INPUT_UV, 0, 12, rhi::RasterVertexFormat::Float2},
        {ludus::shaders::raster::locations::INPUT_OFFSET, 1, 0, rhi::RasterVertexFormat::Float2}};
    rhi::RasterPipelineDescription
        pipelineDescription{vs, fs, layout, streams, attributes, true, false, rhi::RasterTarget::Rgba8Unorm};
    // Direct creation launches immediately; it never waits in the request queue.
    rhi::RasterPipelineHandle direct;
    REQUIRE(rhi::CreateRasterPipeline(device, pipelineDescription, direct) == rhi::RasterStatus::Ready);
    rhi::PipelinePreparation preparation;
    REQUIRE(rhi::GetPipelinePreparation(device, direct, preparation) == rhi::RasterStatus::Ready);
    CHECK(preparation.IsLaunched == true);
    CHECK(preparation.IsReady == true);
    CHECK(preparation.Requests == 0);
    CHECK(preparation.IsShared == false);
    CHECK(preparation.QueueSeconds == 0);
    CHECK(preparation.PreparationSeconds >= 0);
    CHECK(preparation.HasFirstUseMiss == false);
    // A compatible second request shares the first request's native pipeline.
    pipelineDescription.DepthCompare = rhi::RasterDepthCompare::LessEqual;
    rhi::PipelineRequest first;
    rhi::PipelineRequest second;
    REQUIRE(rhi::RequestPipeline(device, pipelineDescription, first) == rhi::RasterStatus::Pending);
    REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetStatus(device, first) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::RequestPipeline(device, pipelineDescription, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetPipelinePreparation(device, first, preparation) == rhi::RasterStatus::Ready);
    CHECK(preparation.IsShared == false);
    CHECK(preparation.Requests == 2);
    CHECK(preparation.IsReady == true);
    CHECK(preparation.QueueSeconds >= 0);
    REQUIRE(rhi::GetPipelinePreparation(device, second, preparation) == rhi::RasterStatus::Ready);
    CHECK(preparation.IsShared == true);
    CHECK(preparation.Requests == 2);
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.NativeCreations == 2);
    CHECK(report.SharedRequests == 1);
    CHECK(report.ResidentPipelines == 2);
    CHECK(report.FirstUseMisses == 0);
    // A pipeline still preparing when the frame asks for it is a first-use miss, never a draw-time creation.
    pipelineDescription.DepthCompare = rhi::RasterDepthCompare::Greater;
    pipelineDescription.ShouldPrepareAsynchronously = true;
    rhi::PipelineRequest late;
    rhi::backend::SetNativePipelinePreparationPaused(true);
    REQUIRE(rhi::RequestPipeline(device, pipelineDescription, late) == rhi::RasterStatus::Pending);
    REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, {EXTENT, EXTENT, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPipelineHandle borrowed;
    CHECK(rhi::GetRequestedPipeline(device, late, borrowed) == rhi::RasterStatus::Pending);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.FirstUseMisses == 1);
    CHECK(report.PreparingPipelines == 1);
    rhi::backend::SetNativePipelinePreparationPaused(false);
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
    rhi::RasterStatus status = rhi::GetStatus(device, late);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::SleepFor(timing::Milliseconds(1));
        status = rhi::GetStatus(device, late);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetPipelinePreparation(device, late, preparation) == rhi::RasterStatus::Ready);
    CHECK(preparation.HasFirstUseMiss == true);
    CHECK(preparation.IsReady == true);
    CHECK(preparation.PreparationSeconds > 0);
    REQUIRE(rhi::GetPipelinePreparationReport(device, report) == rhi::RasterStatus::Ready);
    CHECK(report.NativeCreations == 3);
    CHECK(report.FirstUseMisses == 1);
    CHECK(report.PreparingPipelines == 0);
    CHECK(report.ResidentPipelines == 3);
    CHECK(report.PreparationSeconds > 0);
    REQUIRE(rhi::Release(device, late) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, first) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, direct) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetPipelinePreparation(device, direct, preparation) == rhi::RasterStatus::InvalidHandle);
}
#endif
