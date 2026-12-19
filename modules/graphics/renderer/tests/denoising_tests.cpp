#include "../src/internal/gpu_denoiser.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/denoising.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/native_compute.h>

#include <cstring>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;
namespace format = ludus::content::render_graph_format;
using Status = rhi::RasterStatus;
struct RhiCleanup final
{
    ~RhiCleanup() noexcept
    {
        rhi::Shutdown();
    }
};

[[nodiscard]] bool ArePixelsIdentical(BorrowedView<const math::Vector3> left,
                                      BorrowedView<const math::Vector3> right) noexcept
{
    if (left.GetSize() != right.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < left.GetSize(); ++index)
    {
        if (left[index].X != right[index].X || left[index].Y != right[index].Y || left[index].Z != right[index].Z)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("OIDN GPU pass preserves HDR and metadata and retires through graph completion", "[renderer][denoising]")
{
    if (renderer::internal::IsGpuDenoisingAvailable() == false)
    {
        renderer::internal::GpuDenoiser denoiser;
        CHECK(denoiser.Prepare({}, {}, 1, 1, static_cast<uint32>(format::ProcessingQuality::Fast)) ==
              Status::Unsupported);
        return;
    }
    rhi::Shutdown();
    RhiCleanup cleanup;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    constexpr usize EXTENT = 64;
    constexpr usize PIXEL_COUNT = EXTENT * EXTENT;
    StaticArray<math::Vector4, PIXEL_COUNT> pixels{};
    float64 originalError = 0;
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const float32 expected = index % EXTENT < EXTENT / 2 ? .25F : 2;
        const float32 noise = (index * 1664525 + 1013904223) % 257 < 128 ? .5F : -.5F;
        const float32 value = expected * (1 + noise);
        pixels[index] = {value, value, value, static_cast<float32>(index)};
        const float64 difference = static_cast<float64>(value) - static_cast<float64>(expected);
        originalError += difference * difference;
    }
    const usize bytes = sizeof(pixels);
    SECTION("filtering after pending preparation")
    {
        for (const format::ProcessingQuality quality :
             {format::ProcessingQuality::Fast, format::ProcessingQuality::Balanced, format::ProcessingQuality::High})
        {
            rhi::BufferHandle colors;
            REQUIRE(rhi::CreateBuffer(device,
                                      {rhi::BufferRole::Storage, bytes},
                                      {reinterpret_cast<const uint8*>(pixels.GetData()), bytes},
                                      colors) == Status::Ready);
            renderer::internal::GpuDenoiser denoiser;
            Status prepared = denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(quality));
            const uint64 preparationStart = time::NowTicks();
            while (prepared == Status::Pending &&
                   time::NowTicks() - preparationStart < 30 * time::NANOSECONDS_PER_SECOND)
            {
                prepared = denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(quality));
            }
            if (prepared == Status::Unsupported)
            {
                SKIP("OIDN cannot use this Metal device (for example a paravirtual CI adapter)");
            }
            REQUIRE(prepared == Status::Ready);
            rhi::OrderedGraph graph;
            REQUIRE(rhi::CreateOrderedGraph(device, graph) == Status::Ready);
            rhi::GraphVersion input;
            rhi::GraphVersion output;
            REQUIRE(rhi::ImportGraphBuffer(device, graph, colors, input) == Status::Ready);
            REQUIRE(rhi::NextGraphVersion(device, graph, input, output) == Status::Ready);
            const rhi::GraphUse use{output,
                                    rhi::GraphAccessMode::StorageReadWrite,
                                    0,
                                    bytes,
                                    rhi::RasterVisibility::Compute};
            const rhi::ComputeDispatch dispatch = denoiser.GetDispatch();
            rhi::GraphPassDescription pass;
            pass.Name = "OIDN acceptance";
            pass.Dispatch = &dispatch;
            pass.Uses = &use;
            pass.UseCount = 1;
            REQUIRE(rhi::AddGraphPass(device, graph, pass) == Status::Ready);
            REQUIRE(rhi::AddGraphRoot(device, graph, output, rhi::GraphRoot::Readback) == Status::Ready);
            rhi::GraphReport report;
            REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
            denoiser.Reset(); // The graph, then its submission, must retain filter and native buffers.
            rhi::SubmissionToken completion;
            REQUIRE(rhi::ExecuteOrderedGraph(device, surface, graph, completion) == Status::Ready);
            rhi::ReadbackTicket readback;
            REQUIRE(rhi::RequestBufferReadback(device, colors, 0, bytes, readback) == Status::Pending);
            const uint64 start = time::NowTicks();
            while (rhi::GetStatus(device, readback) == Status::Pending &&
                   time::NowTicks() - start < 30 * time::NANOSECONDS_PER_SECOND)
            {
                static_cast<void>(rhi::PollLifetime(device));
            }
            REQUIRE(rhi::GetStatus(device, readback) == Status::Ready);
            StaticArray<math::Vector4, PIXEL_COUNT> filteredPixels{};
            REQUIRE(rhi::CopyReadback(device, readback, reinterpret_cast<uint8*>(filteredPixels.GetData()), bytes) ==
                    Status::Ready);
            float64 denoisedError = 0;
            for (usize index = 0; index < pixels.GetSize(); ++index)
            {
                const float32 expected = index % EXTENT < EXTENT / 2 ? .25F : 2;
                CHECK(math::IsFinite(filteredPixels[index].X) == true);
                CHECK(filteredPixels[index].W == static_cast<float32>(index));
                const float64 difference =
                    static_cast<float64>(filteredPixels[index].X) - static_cast<float64>(expected);
                denoisedError += difference * difference;
            }
            CHECK(denoisedError < originalError);
            CHECK(filteredPixels[EXTENT - 1].X > 1); // No tone mapping or RGBA8 clipping entered the filter.
            REQUIRE(rhi::Release(device, readback) == Status::Ready);
            REQUIRE(rhi::Destroy(device, colors) == Status::Ready);
        }
    }
    SECTION("cancelling preparation retains native inputs until the worker completes")
    {
        rhi::BufferHandle colors;
        REQUIRE(rhi::CreateBuffer(device,
                                  {rhi::BufferRole::Storage, bytes},
                                  {reinterpret_cast<const uint8*>(pixels.GetData()), bytes},
                                  colors) == Status::Ready);
        renderer::internal::GpuDenoiser denoiser;
        const Status prepared =
            denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(format::ProcessingQuality::High));
        REQUIRE((prepared == Status::Pending || prepared == Status::Ready));
        denoiser.Reset();
        REQUIRE(rhi::Destroy(device, colors) == Status::Ready);
        rhi::StorageUsage usage;
        const uint64 start = time::NowTicks();
        do
        {
            REQUIRE(rhi::PollLifetime(device) == Status::Ready);
            REQUIRE(rhi::GetStorageUsage(device, usage) == Status::Ready);
        } while (usage.ResourceBytes != 0 && time::NowTicks() - start < 30 * time::NANOSECONDS_PER_SECOND);
        CHECK(usage.ResourceBytes == 0);
    }
    SECTION("device shutdown drains preparation while the caller retains the filter")
    {
        rhi::BufferHandle colors;
        REQUIRE(rhi::CreateBuffer(device,
                                  {rhi::BufferRole::Storage, bytes},
                                  {reinterpret_cast<const uint8*>(pixels.GetData()), bytes},
                                  colors) == Status::Ready);
        renderer::internal::GpuDenoiser denoiser;
        const Status prepared =
            denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(format::ProcessingQuality::High));
        REQUIRE((prepared == Status::Pending || prepared == Status::Ready));
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        denoiser.Reset();
        return;
    }
    SECTION("native dispatch capacity rejects before submitting GPU work")
    {
        rhi::BufferHandle colors;
        REQUIRE(rhi::CreateBuffer(device,
                                  {rhi::BufferRole::Storage, bytes},
                                  {reinterpret_cast<const uint8*>(pixels.GetData()), bytes},
                                  colors) == Status::Ready);
        renderer::internal::GpuDenoiser denoiser;
        Status prepared =
            denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(format::ProcessingQuality::Fast));
        const uint64 start = time::NowTicks();
        while (prepared == Status::Pending && time::NowTicks() - start < 30 * time::NANOSECONDS_PER_SECOND)
        {
            prepared =
                denoiser.Prepare(device, colors, EXTENT, EXTENT, static_cast<uint32>(format::ProcessingQuality::Fast));
        }
        if (prepared == Status::Unsupported)
        {
            SKIP("OIDN cannot use this Metal device (for example a paravirtual CI adapter)");
        }
        REQUIRE(prepared == Status::Ready);
        rhi::OrderedGraph graph;
        REQUIRE(rhi::CreateOrderedGraph(device, graph) == Status::Ready);
        rhi::GraphVersion version;
        REQUIRE(rhi::ImportGraphBuffer(device, graph, colors, version) == Status::Ready);
        const rhi::ComputeDispatch dispatch = denoiser.GetDispatch();
        for (usize index = 0; index <= rhi::MAX_NATIVE_COMPUTE_PASSES_PER_FRAME; ++index)
        {
            rhi::GraphVersion next;
            REQUIRE(rhi::NextGraphVersion(device, graph, version, next) == Status::Ready);
            const rhi::GraphUse use{next,
                                    rhi::GraphAccessMode::StorageReadWrite,
                                    0,
                                    bytes,
                                    rhi::RasterVisibility::Compute};
            rhi::GraphPassDescription pass;
            pass.Name = "Native capacity acceptance";
            pass.Dispatch = &dispatch;
            pass.Uses = &use;
            pass.UseCount = 1;
            REQUIRE(rhi::AddGraphPass(device, graph, pass) == Status::Ready);
            version = next;
        }
        REQUIRE(rhi::AddGraphRoot(device, graph, version, rhi::GraphRoot::Readback) == Status::Ready);
        rhi::GraphReport report;
        REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
        rhi::SubmissionToken completion;
        CHECK(rhi::ExecuteOrderedGraph(device, surface, graph, completion) == Status::CapacityExceeded);
        CHECK(completion.IsNull() == true);
        REQUIRE(rhi::DiscardOrderedGraph(device, graph) == Status::Ready);
        denoiser.Reset();
        REQUIRE(rhi::Destroy(device, colors) == Status::Ready);
    }
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}

TEST_CASE("LinearDenoiser replays frozen linear RGB without mutating source bytes and measures cost separately",
          "[renderer][denoising]")
{
    constexpr uint32 EXTENT = 32;
    constexpr usize PIXEL_COUNT = usize{EXTENT} * usize{EXTENT};
    StaticArray<math::Vector3, PIXEL_COUNT> sourcePixels{};
    StaticArray<math::Vector3, PIXEL_COUNT> originalCopy{};
    float64 originalError = 0;
    for (usize index = 0; index < sourcePixels.GetSize(); ++index)
    {
        const float32 expected = index % EXTENT < EXTENT / 2 ? 0.25F : 2.0F;
        const float32 noise = (index * 1664525 + 1013904223) % 257 < 128 ? 0.5F : -0.5F;
        const float32 value = expected * (1.0F + noise);
        sourcePixels[index] = {value, value, value};
        originalCopy[index] = sourcePixels[index];
        const float64 difference = static_cast<float64>(value) - static_cast<float64>(expected);
        originalError += difference * difference;
    }

    SECTION("rejects invalid extent, mismatched count and out-of-range quality")
    {
        renderer::LinearDenoiser denoiser;
        const BorrowedView<const math::Vector3> view{sourcePixels.GetData(), sourcePixels.GetSize()};
        CHECK(denoiser.Start({}, {}, view, 0, EXTENT, format::ProcessingQuality::Balanced) ==
              Status::InvalidDescription);
        CHECK(denoiser.GetPhase() == renderer::LinearDenoisePhase::Failed);
        CHECK(denoiser.Start({}, {}, view, EXTENT, EXTENT / 2, format::ProcessingQuality::Balanced) ==
              Status::InvalidDescription);
        CHECK(denoiser.Start({}, {}, view, EXTENT, EXTENT, static_cast<format::ProcessingQuality>(99)) ==
              Status::InvalidDescription);
    }

    if (renderer::IsDenoisingAvailable() == false)
    {
        renderer::LinearDenoiser denoiser;
        const BorrowedView<const math::Vector3> view{sourcePixels.GetData(), sourcePixels.GetSize()};
        CHECK(denoiser.Start({}, {}, view, EXTENT, EXTENT, format::ProcessingQuality::Balanced) == Status::Unsupported);
        CHECK(denoiser.GetPhase() == renderer::LinearDenoisePhase::Failed);
        CHECK(denoiser.GetStatus() == Status::Unsupported);
        CHECK(ArePixelsIdentical({sourcePixels.GetData(), sourcePixels.GetSize()},
                                 {originalCopy.GetData(), originalCopy.GetSize()}) == true);
        return;
    }

    rhi::Shutdown();
    RhiCleanup cleanup;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);

    renderer::LinearDenoiser denoiser;
    const BorrowedView<const math::Vector3> view{sourcePixels.GetData(), sourcePixels.GetSize()};
    const Status startStatus =
        denoiser.Start(device, surface, view, EXTENT, EXTENT, format::ProcessingQuality::Balanced);
    REQUIRE((startStatus == Status::Pending || startStatus == Status::Ready || startStatus == Status::Unsupported));
    if (startStatus == Status::Unsupported)
    {
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        SKIP("OIDN cannot use this Metal device (for example a paravirtual CI adapter)");
    }

    const uint64 deadlineStart = time::NowTicks();
    constexpr uint64 TIMEOUT_NANOSECONDS = 30 * time::NANOSECONDS_PER_SECOND;
    renderer::LinearDenoisePhase phase = denoiser.GetPhase();
    while ((phase == renderer::LinearDenoisePhase::Preparing || phase == renderer::LinearDenoisePhase::Executing) &&
           time::NowTicks() - deadlineStart < TIMEOUT_NANOSECONDS)
    {
        phase = denoiser.Service();
    }
    if (phase == renderer::LinearDenoisePhase::Failed && denoiser.GetStatus() == Status::Unsupported)
    {
        denoiser.Release();
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        SKIP("OIDN cannot use this Metal device (for example a paravirtual CI adapter)");
    }
    REQUIRE(phase == renderer::LinearDenoisePhase::Complete);
    CHECK(ArePixelsIdentical({sourcePixels.GetData(), sourcePixels.GetSize()},
                             {originalCopy.GetData(), originalCopy.GetSize()}) == true);

    const BorrowedView<const math::Vector3> output = denoiser.GetOutput();
    REQUIRE(output.GetSize() == PIXEL_COUNT);
    float64 denoisedError = 0;
    for (usize index = 0; index < output.GetSize(); ++index)
    {
        const float32 expected = index % EXTENT < EXTENT / 2 ? 0.25F : 2.0F;
        CHECK(math::IsFinite(output[index].X) == true);
        CHECK(math::IsFinite(output[index].Y) == true);
        CHECK(math::IsFinite(output[index].Z) == true);
        const float64 difference = static_cast<float64>(output[index].X) - static_cast<float64>(expected);
        denoisedError += difference * difference;
    }
    CHECK(denoisedError < originalError);
    CHECK(output[EXTENT - 1].X > 1.0F);

    const renderer::LinearDenoiseMetrics metrics = denoiser.GetMetrics();
    CHECK(metrics.DeviceBufferBytes == PIXEL_COUNT * sizeof(math::Vector4));
    CHECK(metrics.HostOutputBytes == PIXEL_COUNT * sizeof(math::Vector3));
    CHECK(metrics.FilterScratchTargetBytes == renderer::LINEAR_DENOISE_SCRATCH_TARGET_BYTES);
    CHECK(metrics.PrepareNanoseconds + metrics.ExecuteNanoseconds > 0);

    denoiser.Release();
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}
