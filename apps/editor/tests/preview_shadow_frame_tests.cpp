#include "internal/preview_shadow_frame.h"

#include "reference_renderer_session.h"

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "reference_raster.h"

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using ludus::editor::PreviewShadowFrame;
using ludus::editor::PreviewShadowSubmission;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

namespace
{
constexpr uint32 VIEWPORT_PIXELS = 8;
constexpr uint32 ATLAS_PIXELS = 16;

/// The Editor's two producers on one device: the preview's shadow frame and its viewport.
struct ProducerPair final
{
    rr::testing::ReferenceRendererSession Session{false};
    rr::testing::LitFixture Lighting;
    rr::Snapshot Snapshot;
    rr::RasterViewport Viewport;
    PreviewShadowFrame Shadow{Session.Device};

    ProducerPair()
    {
        Lighting.Enable(Session);
        const rr::SceneItem item = Session.Item(1);
        REQUIRE(Session.Renderer.CreateSnapshot(&item, 1, Snapshot) == rhi::RasterStatus::Ready);
        REQUIRE(Viewport.Initialize(Session.Renderer, Session.Device, VIEWPORT_PIXELS, VIEWPORT_PIXELS) ==
                rhi::RasterStatus::Ready);
        rr::ViewReport report;
        REQUIRE(Viewport.Update(Snapshot, {}, report) == rhi::RasterStatus::Ready);
    }
    [[nodiscard]] rr::ShadowAtlas MakeAtlas()
    {
        rr::ShadowRegion region;
        region.Light.SourceId = 1;
        region.Interior = {1, 1, ATLAS_PIXELS - 2, ATLAS_PIXELS - 2};
        rr::ShadowAtlas atlas;
        REQUIRE(Session.Renderer.PrepareShadowAtlas(Snapshot, {ATLAS_PIXELS, ATLAS_PIXELS, &region, 1}, atlas) ==
                rhi::RasterStatus::Ready);
        return atlas;
    }
    [[nodiscard]] bool IsFrameOpen() const
    {
        rhi::DeviceInfo device;
        REQUIRE(rhi::GetDeviceInfo(Session.Device, device) == rhi::DeviceStatus::Ready);
        return device.FrameOpen;
    }
    /// Image that the viewport would show now. Each accepted frame writes the slot that does not hold it.
    [[nodiscard]] rhi::TextureHandle GetViewportImage()
    {
        rr::ViewportFrame frame;
        rr::ViewportImage image;
        REQUIRE(Viewport.Acquire(frame, image) == rhi::RasterStatus::Ready);
        REQUIRE(Viewport.Release(frame) == rhi::RasterStatus::Ready);
        return image.Texture;
    }
};

void CompleteSubmissions()
{
    rhi::reference::Completed = rhi::reference::Submitted;
}
} // namespace

TEST_CASE("A refused shadow submission stays with its producer while the viewport defers", "[editor][frame-producer]")
{
    ProducerPair producers;
    rhi::SubmissionToken first;
    REQUIRE(producers.Viewport.Render(producers.Session.Surface, first) == rhi::RasterStatus::Ready);
    CompleteSubmissions();
    const rhi::TextureHandle shown = producers.GetViewportImage();
    CHECK(producers.Shadow.GetProducerStatus() == rhi::RasterStatus::InvalidHandle);

    // The shadow producer opens its frame, and the refusal leaves it open.
    rr::ShadowAtlas refused = producers.MakeAtlas();
    const uint64 submittedBefore = rhi::reference::Submitted;
    rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
    REQUIRE(producers.Shadow.Submit(producers.Session.Renderer, refused, producers.Session.Surface) ==
            PreviewShadowSubmission::Open);
    CHECK(producers.Shadow.IsOpen() == true);
    CHECK(producers.IsFrameOpen() == true);
    const usize encodedPasses = rhi::reference::Passes;

    // RasterViewport::Render needs a closed frame. It rejects this one without closing or submitting it.
    rhi::SubmissionToken deferred;
    CHECK(producers.Viewport.Render(producers.Session.Surface, deferred) == rhi::RasterStatus::InvalidState);
    CHECK(deferred.IsNull() == true);
    CHECK(producers.Shadow.IsOpen() == true);
    CHECK(producers.IsFrameOpen() == true);
    CHECK(rhi::reference::Submitted == submittedBefore);
    CHECK(rhi::reference::Passes == encodedPasses);
    CHECK(producers.GetViewportImage() == shown);

    // Still refused: the frame stays with its owner.
    CHECK(producers.Shadow.Retry() == PreviewShadowSubmission::Open);
    CHECK(rhi::reference::Submitted == submittedBefore);

    // Cleared: the owner closes the original frame once, without encoding again. Its draws were refused too, so
    // the submission is the shadow producer's but its atlas is not usable.
    rhi::reference::Submission = rhi::RasterStatus::Ready;
    CHECK(producers.Shadow.Retry() == PreviewShadowSubmission::Discarded);
    CHECK(producers.Shadow.IsOpen() == false);
    CHECK(producers.IsFrameOpen() == false);
    CHECK(rhi::reference::Submitted == submittedBefore + 1);
    CHECK(rhi::reference::Passes == encodedPasses);
    CHECK(producers.Shadow.GetProducerStatus() == rhi::RasterStatus::Pending);
    CompleteSubmissions();
    CHECK(producers.Shadow.GetProducerStatus() == rhi::RasterStatus::Ready);
    CHECK(producers.GetViewportImage() == shown);

    // The replacement atlas draws, and then the viewport publishes normally.
    REQUIRE(producers.Session.Renderer.Release(refused) == rhi::RasterStatus::Ready);
    const rr::ShadowAtlas replacement = producers.MakeAtlas();
    CHECK(producers.Shadow.Submit(producers.Session.Renderer, replacement, producers.Session.Surface) ==
          PreviewShadowSubmission::Submitted);
    CHECK(rhi::reference::Submitted == submittedBefore + 2);
    CompleteSubmissions();
    CHECK(producers.Shadow.GetProducerStatus() == rhi::RasterStatus::Ready);
    rhi::SubmissionToken second;
    REQUIRE(producers.Viewport.Render(producers.Session.Surface, second) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Submitted == submittedBefore + 3);
    // The new image stays private until its submission completes.
    rr::ViewportFrame early;
    rr::ViewportImage image;
    CHECK(producers.Viewport.Acquire(early, image) == rhi::RasterStatus::Pending);
    CompleteSubmissions();
    CHECK((producers.GetViewportImage() == shown) == false);
}

TEST_CASE("A shadow frame whose atlas cannot be drawn fails without staying open", "[editor][frame-producer]")
{
    ProducerPair producers;
    const rr::ShadowAtlas atlas = producers.MakeAtlas();
    REQUIRE(producers.Shadow.Submit(producers.Session.Renderer, atlas, producers.Session.Surface) ==
            PreviewShadowSubmission::Submitted);
    // An atlas can be drawn once.
    CHECK(producers.Shadow.Submit(producers.Session.Renderer, atlas, producers.Session.Surface) ==
          PreviewShadowSubmission::Failed);
    CHECK(producers.Shadow.IsOpen() == false);
    CHECK(producers.IsFrameOpen() == false);
}
