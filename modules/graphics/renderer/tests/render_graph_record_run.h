#pragma once

// Runs a cooked record fixture and copies its persistent record buffers back: one graph on one headless or canvas
// device, updated once per scene. The ray suite (Metal, Vulkan), the Direct3D 12 suite and the browser probe
// (tools/web-edge-parity-probe) share it, so each backend runs the same requests and comparisons. Test-only.

#include "renderer_composite.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

#include <new>
#include <string_view>
#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/platform/base/window.h>
#endif

namespace ludus::graphics::renderer::testing
{
inline constexpr foundation::uint32 RECORD_RUN_WIDTH = 96;
inline constexpr foundation::uint32 RECORD_RUN_HEIGHT = 64;
inline constexpr foundation::uint64 RECORD_RUN_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * foundation::time::NANOSECONDS_PER_SECOND;
inline constexpr foundation::uint32 RECORD_RUN_POLL_MILLISECONDS = 1;
/// A record pass that the plan lacks.
inline constexpr foundation::uint32 RECORD_RUN_NO_RESOURCE = ~foundation::uint32{0};

/// One cooked runtime package on disk, and the optional device features that its configuration needs.
struct RecordPackage final
{
    std::string_view Directory;
    std::string_view File;
    bool IsNative = false;         ///< Needs inline ray queries.
    bool ShouldUseFloat64 = false; ///< Needs native binary64 shaders.
    bool HasGpuTiming = false;     ///< Request pass timestamps, which a device may not have.
};

/// One scene to draw; every view is borrowed until the run finishes drawing it.
struct RecordScene final
{
    foundation::BorrowedView<const RenderGraphMesh> Meshes;
    foundation::BorrowedView<const RenderGraphItem> Items;
    const SceneShaderInputs* Inputs;
    foundation::uint64 Revision;
    /// Camera of the frame, or null for the default orthographic one.
    const ViewDescription* CameraOrNull = nullptr;
};

/// Shuts the RHI down on both sides of a run, so an earlier failure cannot leak its device into this one.
class RecordRhiGuard final
{
public:
    LUDUS_INLINE RecordRhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~RecordRhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    RecordRhiGuard(const RecordRhiGuard&) = delete;
    RecordRhiGuard& operator=(const RecordRhiGuard&) = delete;
};

/// Let the GPU make progress between polls. A browser completes GPU work only while its event loop runs, so the web
/// build suspends the Wasm stack there.
inline void WaitForRecordGpu()
{
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_sleep(RECORD_RUN_POLL_MILLISECONDS);
#else
    foundation::threading::SleepFor(foundation::time::Milliseconds(RECORD_RUN_POLL_MILLISECONDS));
#endif
}

/// Poll until poll() leaves Pending or the cold GPU budget ends; returns the last status.
template <typename Poll>
[[nodiscard]] rhi::RasterStatus AwaitRecordStatus(rhi::RasterStatus status, const Poll& poll)
{
    const foundation::uint64 beginning = foundation::time::NowTicks();
    while (status == rhi::RasterStatus::Pending &&
           foundation::time::NowTicks() - beginning < RECORD_RUN_TIMEOUT_NANOSECONDS)
    {
        WaitForRecordGpu();
        status = poll();
    }
    return status;
}

/// Read and decode a cooked runtime package.
inline foundation::core::UniquePtr<RenderGraphPackage> LoadRecordPackage(const RecordPackage& location)
{
    foundation::filesystem::Directory directory;
    REQUIRE(directory.Open(location.Directory).Succeeded() == true);
    foundation::filesystem::File file;
    REQUIRE(directory.OpenRead(location.File, file).Succeeded() == true);
    foundation::Array<foundation::uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<foundation::usize>(file.Size())) == true);
    const foundation::filesystem::ReadResult read = file.ReadAt(0, foundation::MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    RenderGraphPackage* allocationOrNull = new (std::nothrow) RenderGraphPackage;
    foundation::core::UniquePtr<RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == RenderGraphPackageStatus::Ready);
    return package;
}

/// The Ordinal-th pass, in graph order, among those that dispatch WorkItemCount buffer work items.
struct RecordPass final
{
    foundation::uint32 WorkItemCount = 0;
    foundation::usize Ordinal = 0;
    /// Select the second buffer of a pass that also binds the records it reads.
    bool IsSecondBuffer = false;
};

/// A device and the fixture's graph on it. Construct one per test case, call Open, then Draw each scene and read its
/// records before the next Draw.
class RecordRun final
{
public:
    RecordRun() = default;
    RecordRun(const RecordRun&) = delete;
    RecordRun& operator=(const RecordRun&) = delete;

    /// Create the device and prepare the package's graph. Skips the test when the adapter lacks a feature that the
    /// configuration needs, and fails it when there is no adapter.
    void Open(const RecordPackage& location)
    {
        openDevice(location);
        rhi::RayCapabilities capabilities;
        if (location.IsNative == true &&
            rhi::GetRayCapabilities(mDevice, capabilities) == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the NativeQuery "
                 "configuration cannot run");
        }
        rhi::DeviceInfo information;
        REQUIRE(rhi::GetDeviceInfo(mDevice, information) == rhi::DeviceStatus::Ready);
        if (location.ShouldUseFloat64 == true && information.Enabled.HasShaderFloat64 == false)
        {
            SKIP("[capability-unavailable:shader-float64] This device runs no native binary64 shaders");
        }
        mPackage = LoadRecordPackage(location);
        // RenderGraphPrograms is tens of KiB, so it stays off a browser's small stack.
        RenderGraphPrograms* programsOrNull = new (std::nothrow) RenderGraphPrograms(
            mPackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()));
        const foundation::core::UniquePtr<RenderGraphPrograms> programs{programsOrNull};
        REQUIRE(programs.Get() != nullptr);
        // A graph that also draws a picture sizes it from the view.
        finishGraph(
            mGraph.Initialize(mDevice, mPackage->GetPlan(), *programs, nullptr, RECORD_RUN_WIDTH, RECORD_RUN_HEIGHT));
    }

    /// The resource that the selected pass writes its records to, or RECORD_RUN_NO_RESOURCE.
    /// Raw words occupy the first graph binding. An ordered structured record occupies the second one in every pass of
    /// its graph, so a pass that binds only the second writes the structured record.
    [[nodiscard]] foundation::uint32 FindRecordResource(const RecordPass& selected) const
    {
        const RenderGraphPlan plan = mPackage->GetPlan();
        foundation::usize remaining = selected.Ordinal;
        for (foundation::usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (plan.Passes[pass].WorkItemCount != selected.WorkItemCount)
            {
                continue;
            }
            if (remaining == 0)
            {
                if (selected.IsSecondBuffer == true)
                {
                    return plan.Passes[pass].Buffer1;
                }
                const foundation::uint32 words = plan.Passes[pass].Buffer0;
                return words != content::render_graph_format::ABSENT ? words : plan.Passes[pass].Buffer1;
            }
            --remaining;
        }
        return RECORD_RUN_NO_RESOURCE;
    }

    /// Publish scene to the graph, render one frame and wait for the GPU to finish it.
    void Draw(const RecordScene& scene)
    {
        foundation::StaticArray<ViewDescription, 1> cameras{};
        cameras[0].OrthographicCamera = true;
        if (scene.CameraOrNull != nullptr)
        {
            cameras[0] = *scene.CameraOrNull;
        }
        RenderGraphReport report;
        finishGraph(mGraph.Update(scene.Meshes,
                                  scene.Items,
                                  {cameras.GetData(), cameras.GetSize()},
                                  scene.Revision,
                                  RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  scene.Inputs));
        Render();
    }

    /// Render the published scene once more and wait for the GPU to finish the frame.
    void Render()
    {
        rhi::SubmissionToken completion;
        REQUIRE(renderFrame(completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = AwaitRecordStatus(rhi::GetStatus(mDevice, completion), [this, &completion] {
            return rhi::GetStatus(mDevice, completion);
        });
        REQUIRE(status == rhi::RasterStatus::Ready);
    }

    /// Copy the first count records of a persistent buffer into outRecords.
    template <typename Record>
    void Read(foundation::uint32 resource, foundation::BorrowedView<Record> outRecords)
    {
        REQUIRE(resource != RECORD_RUN_NO_RESOURCE);
        REQUIRE(outRecords.IsEmpty() == false);
        rhi::BufferHandle buffer;
        foundation::usize bufferBytes = 0;
        REQUIRE(mGraph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
        const foundation::usize readBytes = sizeof(Record) * outRecords.GetSize();
        REQUIRE(bufferBytes >= readBytes);
        readBuffer(buffer, {reinterpret_cast<foundation::uint8*>(outRecords.GetDataOrNull()), readBytes});
    }

    /// Copy the raw accumulation words of an image dispatch, by plan pass index.
    [[nodiscard]] foundation::Array<foundation::math::Vector4> ReadAccumulation(foundation::uint32 pass)
    {
        rhi::BufferHandle buffer;
        REQUIRE(mGraph.GetAccumulation(pass, buffer) == rhi::RasterStatus::Ready);
        foundation::Array<foundation::math::Vector4> words;
        REQUIRE(words.TryResize(foundation::usize{RECORD_RUN_WIDTH} * RECORD_RUN_HEIGHT *
                                RENDER_GRAPH_ACCUMULATION_WORDS) == true);
        readBuffer(buffer,
                   {reinterpret_cast<foundation::uint8*>(words.GetData()),
                    words.GetSize() * sizeof(foundation::math::Vector4)});
        return words;
    }

    /// Copy the RGBA8 color export that the graph's last pass wrote, in rows from the top.
    [[nodiscard]] foundation::Array<foundation::uint8> ReadColor()
    {
        constexpr foundation::usize TEXEL_BYTES = 4;
        const RenderGraphPlan plan = mPackage->GetPlan();
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect = rhi::TextureAspect::Color;
        REQUIRE(mGraph.GetExport(plan.Passes[plan.Passes.GetSize() - 1].Color, texture, aspect) ==
                rhi::RasterStatus::Ready);
        foundation::Array<foundation::uint8> pixels;
        REQUIRE(pixels.TryResize(foundation::usize{RECORD_RUN_WIDTH} * RECORD_RUN_HEIGHT * TEXEL_BYTES) == true);
        rhi::ReadbackTicket ticket;
        const rhi::RasterStatus status =
            AwaitRecordStatus(rhi::RequestTextureReadback(mDevice,
                                                          texture,
                                                          {0, 0, 0, RECORD_RUN_WIDTH, RECORD_RUN_HEIGHT},
                                                          RECORD_RUN_WIDTH * TEXEL_BYTES,
                                                          ticket),
                              [this, &ticket] {
                                  static_cast<void>(rhi::PollLifetime(mDevice));
                                  return rhi::GetStatus(mDevice, ticket);
                              });
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(mDevice, ticket, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(mDevice, ticket) == rhi::RasterStatus::Ready);
        return pixels;
    }

    /// The run's device, for its adapter name and pass timings.
    [[nodiscard]] LUDUS_INLINE rhi::DeviceHandle GetDevice() const
    {
        return mDevice;
    }

private:
    /// Copy the start of a buffer in pieces that fit one transfer.
    void readBuffer(rhi::BufferHandle buffer, foundation::BorrowedView<foundation::uint8> outBytes)
    {
        rhi::LifetimeCapabilities capabilities;
        REQUIRE(rhi::GetLifetimeCapabilities(mDevice, capabilities) == rhi::RasterStatus::Ready);
        REQUIRE(capabilities.TransferBytes != 0);
        for (foundation::usize offset = 0; offset < outBytes.GetSize(); offset += capabilities.TransferBytes)
        {
            const foundation::usize remaining = outBytes.GetSize() - offset;
            const foundation::usize bytes =
                remaining < capabilities.TransferBytes ? remaining : capabilities.TransferBytes;
            rhi::ReadbackTicket ticket;
            const rhi::RasterStatus status =
                AwaitRecordStatus(rhi::RequestBufferReadback(mDevice, buffer, offset, bytes, ticket), [this, &ticket] {
                    static_cast<void>(rhi::PollLifetime(mDevice));
                    return rhi::GetStatus(mDevice, ticket);
                });
            REQUIRE(status == rhi::RasterStatus::Ready);
            REQUIRE(rhi::CopyReadback(mDevice, ticket, outBytes.GetDataOrNull() + offset, bytes) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rhi::Release(mDevice, ticket) == rhi::RasterStatus::Ready);
        }
    }

    void openDevice(const RecordPackage& location)
    {
        rhi::WindowInfo window;
        window.Width = RECORD_RUN_WIDTH;
        window.Height = RECORD_RUN_HEIGHT;
#if defined(LUDUS_PLATFORM_WEB)
        platform::WindowBase::CreateInfo settings;
        settings.Width = RECORD_RUN_WIDTH;
        settings.Height = RECORD_RUN_HEIGHT;
        settings.CanvasSelector = "#canvas";
        settings.CaptureBrowserInput = false;
        REQUIRE(mWindowManager.Initialize({}) == true);
        REQUIRE(mWindowManager.CreateWindow(settings, mWindow) == true);
        window = mWindow->GetNativeWindowInfo();
#endif
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Storage.ResourcesPerGraph = VISIBILITY_GRAPH_RESOURCE_CAPACITY;
        description.Preferred.RayQueries = location.IsNative;
        description.Preferred.HasShaderFloat64 = location.ShouldUseFloat64;
        description.EnableGpuTiming = location.HasGpuTiming;
#if defined(LUDUS_PLATFORM_WEB)
        description.Selection = rhi::BackendSelection::WebGPU;
#endif
        rhi::StartupInfo failure;
        rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, mDevice, mSurface, &failure);
        const foundation::uint64 beginning = foundation::time::NowTicks();
        while (started == rhi::DeviceStatus::Pending &&
               foundation::time::NowTicks() - beginning < RECORD_RUN_TIMEOUT_NANOSECONDS)
        {
            WaitForRecordGpu();
            rhi::DeviceInfo information;
            started = rhi::GetDeviceInfo(mDevice, information);
            failure = information.Startup;
        }
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            FAIL("Record parity requires a GPU adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
    }

    void finishGraph(rhi::RasterStatus status)
    {
        status = AwaitRecordStatus(status, [this] {
            static_cast<void>(rhi::PollLifetime(mDevice));
            return mGraph.Poll();
        });
        CAPTURE(mGraph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    }

    [[nodiscard]] rhi::RasterStatus renderFrame(rhi::SubmissionToken& outCompletion)
    {
#if defined(LUDUS_PLATFORM_WEB)
        // A browser surface starts with a zero frame target and may not have an image yet; size it and retry.
        const foundation::uint64 beginning = foundation::time::NowTicks();
        rhi::RasterStatus status = rhi::RasterStatus::NotReady;
        while (status == rhi::RasterStatus::NotReady &&
               foundation::time::NowTicks() - beginning < RECORD_RUN_TIMEOUT_NANOSECONDS)
        {
            WaitForRecordGpu();
            REQUIRE(rhi::SetFrameTarget(mDevice,
                                        mSurface,
                                        {
                                            .Width = RECORD_RUN_WIDTH,
                                            .Height = RECORD_RUN_HEIGHT,
                                        }) == rhi::DeviceStatus::Ready);
            status = mGraph.Render(mSurface, RECORD_RUN_WIDTH, RECORD_RUN_HEIGHT, outCompletion);
        }
        return status;
#else
        return mGraph.Render(mSurface, RECORD_RUN_WIDTH, RECORD_RUN_HEIGHT, outCompletion);
#endif
    }

    // Destroyed in reverse: the graph and package release their GPU objects, the RHI shuts down, then the canvas
    // closes.
#if defined(LUDUS_PLATFORM_WEB)
    platform::WindowManager mWindowManager;
    foundation::core::UniquePtr<platform::Window> mWindow;
#endif
    RecordRhiGuard mSession;
    rhi::DeviceHandle mDevice{};
    rhi::SurfaceHandle mSurface{};
    foundation::core::UniquePtr<RenderGraphPackage> mPackage;
    RenderGraph mGraph;
};
} // namespace ludus::graphics::renderer::testing
