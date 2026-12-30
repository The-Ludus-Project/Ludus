#include "internal/render_target_reader.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "internal/lifecycle.h"
#include "internal/texture_inspection.h"
#include "reference_raster.h"

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using ludus::editor::InspectedTexture;
using ludus::editor::RenderTargetReader;
using ludus::editor::RenderTargetReadStatus;
using ludus::editor::TexelEncoding;
namespace rhi = ludus::graphics::rhi;

namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace
{
constexpr uint32 IMAGE_PIXELS = 8;
/// One Depth32Float word per texel.
constexpr usize DEPTH_IMAGE_BYTES = usize{IMAGE_PIXELS} * IMAGE_PIXELS * sizeof(float32);
constexpr uint32 POLL_LIMIT = 16;
constexpr uint32 MAX_TEXTURE_PIXELS = 4096;
constexpr uint32 UNIFORM_BYTES = 16384;
/// The API of this build's compiled depth pack shader.
#if defined(LUDUS_PLATFORM_MACOS)
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Metal;
#elif defined(LUDUS_PLATFORM_WINDOWS)
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Direct3D12;
#else
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Vulkan;
#endif

/// Finish every submitted frame and requested readback copy.
void CompleteGpuWork()
{
    rhi::reference::Completed = rhi::reference::Submitted;
    for (rhi::RasterStatus& readback : rhi::reference::Transfers[1])
    {
        readback = readback == rhi::RasterStatus::Pending ? rhi::RasterStatus::Ready : readback;
    }
}

/// A reference device with one attachment whose last pass stored its depth and discarded its colour.
struct ReaderSession final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::TextureHandle Source;
    RenderTargetReader Reader;

    ReaderSession()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = NATIVE_BACKEND;
        REQUIRE(rhi::CreateDevice({}, {}, {}, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken,
                                rhi::StartupError::None,
                                {MAX_TEXTURE_PIXELS, UNIFORM_BYTES});
        rhi::TextureDescription description;
        description.Width = IMAGE_PIXELS;
        description.Height = IMAGE_PIXELS;
        description.Attachment = true;
        REQUIRE(rhi::CreateTexture(Device, description, {}, Source) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        rhi::RasterPassDescription pass;
        pass.Color = Source;
        pass.ColorStore = rhi::RasterStore::Discard;
        pass.DepthStore = rhi::RasterStore::Store;
        REQUIRE(rhi::BeginRasterPass(Device, pass) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken drawn;
        REQUIRE(rhi::EndFrame(Device, drawn) == rhi::RasterStatus::Ready);
        CompleteGpuWork();
    }
    ~ReaderSession()
    {
        rhi::reference::Submission = rhi::RasterStatus::Ready;
        Reader.Release();
        rhi::Shutdown();
    }
    ReaderSession(const ReaderSession&) = delete;
    ReaderSession& operator=(const ReaderSession&) = delete;

    [[nodiscard]] RenderTargetReadStatus BeginDepth()
    {
        return Reader.Begin(Device, Surface, Source, rhi::TextureAspect::Depth, IMAGE_PIXELS, IMAGE_PIXELS);
    }
    /// Another producer of the shared device records and submits a complete frame.
    void SubmitOtherFrame()
    {
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        rhi::reference::Submission = rhi::RasterStatus::Ready;
        rhi::SubmissionToken other;
        REQUIRE(rhi::EndFrame(Device, other) == rhi::RasterStatus::Ready);
    }
    /// Poll the read, completing GPU work, until it settles.
    void RequireDepth()
    {
        RenderTargetReadStatus status = RenderTargetReadStatus::Pending;
        for (uint32 poll = 0; poll < POLL_LIMIT && status == RenderTargetReadStatus::Pending; ++poll)
        {
            status = Reader.Poll();
            CompleteGpuWork();
        }
        REQUIRE(status == RenderTargetReadStatus::Complete);
        const InspectedTexture depth = Reader.TakeTexture();
        CHECK(depth.Encoding == TexelEncoding::Depth32Float);
        CHECK(depth.Width == IMAGE_PIXELS);
        CHECK(depth.Height == IMAGE_PIXELS);
        CHECK(static_cast<usize>(depth.Bytes.size()) == DEPTH_IMAGE_BYTES);
    }
};
} // namespace

TEST_CASE("A refused depth packing submission leaves no open frame and the read completes later",
          "[editor][texture-viewer]")
{
    ReaderSession session;
    const uint64 submittedBefore = rhi::reference::Submitted;
    rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
    REQUIRE(session.BeginDepth() == RenderTargetReadStatus::Pending);
    rhi::FrameInfo frame;
    CHECK(rhi::GetFrameInfo(session.Device, session.Surface, frame) != rhi::DeviceStatus::Ready);
    CHECK(session.Reader.Poll() == RenderTargetReadStatus::Pending);
    CHECK(rhi::GetFrameInfo(session.Device, session.Surface, frame) != rhi::DeviceStatus::Ready);
    CHECK(rhi::reference::Submitted == submittedBefore);
    // The packing pass has not sampled the source yet, so its owner must still keep it unchanged.
    CHECK(session.Reader.IsSourcePending() == true);

    session.SubmitOtherFrame();
    CHECK(rhi::reference::Submitted == submittedBefore + 1);
    session.RequireDepth();
    CHECK(session.Reader.IsBusy() == false);
}

TEST_CASE("Cancelling a refused depth read releases the device for the next read", "[editor][texture-viewer]")
{
    ReaderSession session;
    // More rounds than the device has graph records, so a cancelled read that kept its graph would fail.
    for (uint32 round = 0; round < POLL_LIMIT; ++round)
    {
        rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
        REQUIRE(session.BeginDepth() == RenderTargetReadStatus::Pending);
        session.Reader.Cancel();
        CHECK(session.Reader.IsBusy() == false);
    }
    session.SubmitOtherFrame();
    REQUIRE(session.BeginDepth() == RenderTargetReadStatus::Pending);
    session.RequireDepth();
}
