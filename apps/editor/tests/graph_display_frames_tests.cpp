#include "internal/graph_display_frames.h"

#include "renderer_composite.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <QByteArray>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using ludus::editor::GraphDisplayFrames;
using ludus::editor::SelectionOutlineRequest;
namespace rhi = ludus::graphics::rhi;

namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend

namespace
{
constexpr uint32 IMAGE_PIXELS = 8;
constexpr uint32 POLL_LIMIT = 16;
constexpr uint32 MAX_TEXTURE_PIXELS = 4096;
constexpr uint32 UNIFORM_BYTES = 16384;
/// The API of this build's compiled renderer shaders.
#if defined(LUDUS_PLATFORM_MACOS)
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Metal;
#elif defined(LUDUS_PLATFORM_WINDOWS)
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Direct3D12;
#else
constexpr rhi::Backend NATIVE_BACKEND = rhi::Backend::Vulkan;
#endif

void CompleteSubmissions()
{
    rhi::reference::Completed = rhi::reference::Submitted;
}

/// Display frames on the reference device, with one published snapshot of a graph image.
struct DisplaySession final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::TextureHandle Source;
    GraphDisplayFrames Frames;

    DisplaySession()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = NATIVE_BACKEND;
        rhi::backend::IsSelectionSupported = true;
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
        REQUIRE(rhi::BeginRasterPass(Device, pass) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken drawn;
        REQUIRE(rhi::EndFrame(Device, drawn) == rhi::RasterStatus::Ready);
        CompleteSubmissions();
        Frames.Initialize(Device,
                          ludus::shaders::renderer_composite::Vertex(),
                          ludus::shaders::renderer_composite::Fragment());
        REQUIRE(Frames.CanDrawSelectionOutline() == true);
        REQUIRE(copyImage() == rhi::RasterStatus::Ready);
        Frames.PublishCopy();
    }
    ~DisplaySession()
    {
        rhi::reference::Submission = rhi::RasterStatus::Ready;
        Frames.Reset();
        rhi::Shutdown();
    }
    DisplaySession(const DisplaySession&) = delete;
    DisplaySession& operator=(const DisplaySession&) = delete;

    [[nodiscard]] rhi::RasterStatus StartCopy()
    {
        const math::Matrix4 worldToClip = math::Matrix4::Identity();
        return Frames.Copy(Surface, Source, IMAGE_PIXELS, IMAGE_PIXELS, &worldToClip);
    }
    void RequestOutline()
    {
        const StaticArray<math::Vector3, 3> positions{{{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}}};
        const StaticArray<uint32, 3> indices{{0, 1, 2}};
        SelectionOutlineRequest request;
        request.SceneIdentity = QByteArray("scene");
        request.Mesh = 0;
        request.PositionsMesh = {positions.GetData(), positions.GetSize()};
        request.Indices = {indices.GetData(), indices.GetSize()};
        REQUIRE(Frames.SetSelectionOutline(request) == true);
    }
    /// Poll recomposition, completing GPU work, until the shown image reflects the request.
    [[nodiscard]] rhi::RasterStatus FinishOutline()
    {
        rhi::RasterStatus status = rhi::RasterStatus::NotReady;
        for (uint32 poll = 0; poll < POLL_LIMIT && status != rhi::RasterStatus::Ready; ++poll)
        {
            status = Frames.PollSelectionOutline();
            CompleteSubmissions();
        }
        return status;
    }

private:
    [[nodiscard]] rhi::RasterStatus copyImage()
    {
        rhi::RasterStatus status = StartCopy();
        for (uint32 poll = 0; poll < POLL_LIMIT && status != rhi::RasterStatus::Ready; ++poll)
        {
            CompleteSubmissions();
            status = Frames.IsCopying() == true ? Frames.PollCopy() : StartCopy();
        }
        return status;
    }
};
} // namespace

TEST_CASE("A refused outline composition keeps its frame and the shown image until it can retry",
          "[editor][frame-producer]")
{
    DisplaySession session;
    const uint64 shown = session.Frames.GetLatestSerial();
    session.RequestOutline();
    const uint64 submittedBefore = rhi::reference::Submitted;
    rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
    for (uint32 poll = 0; poll < POLL_LIMIT && session.Frames.HasOpenFrame() == false; ++poll)
    {
        static_cast<void>(session.Frames.PollSelectionOutline());
    }
    REQUIRE(session.Frames.HasOpenFrame() == true);
    // Another producer cannot take the device, and the refused frame publishes nothing.
    CHECK(rhi::BeginFrame(session.Device, session.Surface) == rhi::DeviceStatus::InvalidState);
    CHECK(session.Frames.PollSelectionOutline() == rhi::RasterStatus::Pending);
    CHECK(session.Frames.HasOpenFrame() == true);
    CHECK(rhi::reference::Submitted == submittedBefore);
    CHECK(session.Frames.GetLatestSerial() == shown);

    // Its draws were refused too, so closing it leaves the outline to be composed again.
    rhi::reference::Submission = rhi::RasterStatus::Ready;
    CHECK(session.Frames.PollSelectionOutline() == rhi::RasterStatus::NotReady);
    CHECK(session.Frames.HasOpenFrame() == false);
    CHECK(rhi::reference::Submitted == submittedBefore + 1);
    CHECK(session.Frames.CanDrawSelectionOutline() == true);
    CHECK(session.Frames.HasPendingSelectionOutline() == true);
    CHECK(session.Frames.GetLatestSerial() == shown);
    CompleteSubmissions();
    CHECK(session.FinishOutline() == rhi::RasterStatus::Ready);
    CHECK(session.Frames.GetLatestSerial() == shown + 1);
    CHECK(session.Frames.HasPendingSelectionOutline() == false);
}

TEST_CASE("A graph copy whose outline is refused publishes clean and is outlined afterwards",
          "[editor][frame-producer]")
{
    DisplaySession session;
    session.RequestOutline();
    REQUIRE(session.FinishOutline() == rhi::RasterStatus::Ready);
    const uint64 shown = session.Frames.GetLatestSerial();
    REQUIRE(session.StartCopy() == rhi::RasterStatus::Pending);
    CompleteSubmissions();
    // The copy itself was accepted; only its composition is refused.
    rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
    REQUIRE(session.Frames.PollCopy() == rhi::RasterStatus::Pending);
    REQUIRE(session.Frames.HasOpenFrame() == true);
    CHECK(session.Frames.PollCopy() == rhi::RasterStatus::Pending);
    CHECK(session.Frames.GetLatestSerial() == shown);

    rhi::reference::Submission = rhi::RasterStatus::Ready;
    REQUIRE(session.Frames.PollCopy() == rhi::RasterStatus::Ready);
    CHECK(session.Frames.HasOpenFrame() == false);
    session.Frames.PublishCopy();
    CHECK(session.Frames.GetLatestSerial() == shown + 1);
    CHECK(session.Frames.HasPendingSelectionOutline() == true);
    CompleteSubmissions();
    CHECK(session.FinishOutline() == rhi::RasterStatus::Ready);
    CHECK(session.Frames.GetLatestSerial() == shown + 2);
}
