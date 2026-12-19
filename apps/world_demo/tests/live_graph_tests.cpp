#include "internal/application.h"
#include "internal/readback.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/base/window.h>
#include <ludus/runtime/shader_development/reload.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::world_demo;
namespace platform = ludus::platform;
namespace rhi = ludus::graphics::rhi;
namespace development = ludus::runtime::shader_development;
namespace timing = ludus::foundation::time;
using Candidate = ludus::graphics::renderer::RenderGraphCandidateState;
constexpr usize WIDTH = 192;
constexpr usize HEIGHT = 128;
constexpr usize CHANNELS = 4;
constexpr usize CENTER = (HEIGHT / 2 * WIDTH + WIDTH / 2) * CHANNELS;

/// Keep the normal windowed frame path, with a readable native GPU surface and no window server.
class TestWindow final : public platform::Window
{
public:
    LUDUS_INLINE TestWindow() noexcept : WindowBase({ .Name = {}, .Width = WIDTH, .Height = HEIGHT }) {}
    LUDUS_INLINE bool HandleEvent(const Event&) noexcept override
    {
        return true;
    }
};

struct Player final
{
    Application App;
    LUDUS_INLINE ~Player() noexcept
    {
        App.Shutdown();
    }
};

#if !defined(LUDUS_PLATFORM_WINDOWS)
// Metal and Vulkan expose a test pause on their native pipeline worker.
struct PreparationPause final
{
    LUDUS_INLINE PreparationPause() noexcept
    {
        rhi::backend::SetNativePipelinePreparationPaused(true);
    }
    LUDUS_INLINE ~PreparationPause() noexcept
    {
        rhi::backend::SetNativePipelinePreparationPaused(false);
    }
};
#endif
} // namespace

TEST_CASE("World presents live worker generations only at frame boundaries",
          "[.world-live-graph][world-demo][shader][gpu]")
{
    constexpr char ROOT[] = "published";
    filesystem::WriteDirectory output;
    REQUIRE(output.Open(ROOT).Succeeded() == true);
    Player player;
    Application& app = player.App;
    platform::Window* window = new TestWindow;
    REQUIRE(app.Start(rhi::BackendSelection::Auto, nullptr, 0, false, UniquePtr<platform::Window>{window}) == true);
    app.SetLiveGraphDirectory({ROOT, sizeof(ROOT) - 1});
    StaticArray<uint8, WIDTH * HEIGHT * CHANNELS> pixels{};
    const auto awaitPresentation = [&](uint64 generation, development::ReloadState delivery, uint64 afterRequest = 0) {
        timing::Deadline deadline;
        REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(30)) == timing::TimeStatus::Ok);
        for (;;)
        {
            REQUIRE(deadline.IsExpired(timing::Now()) == false);
            const uint64 before = app.GetPresentedFrames();
            const LiveGraphReport previous = app.GetLiveGraphReport();
            const AppState state = app.Frame();
            REQUIRE(state != AppState::Failed);
            REQUIRE(state != AppState::Stopped);
            const LiveGraphReport report = app.GetLiveGraphReport();
            REQUIRE(report.Activation.Candidate != Candidate::Failed);
            if (app.GetPresentedFrames() == before)
            {
                REQUIRE(report.PresentedGeneration == previous.PresentedGeneration);
                REQUIRE(report.PresentedSceneRevision == previous.PresentedSceneRevision);
            }
            else if (report.Delivery.Request > afterRequest && report.Delivery.State == delivery &&
                     report.PresentedGeneration == generation)
            {
                REQUIRE(app.GetPresentedFrames() == before + 1);
                REQUIRE(report.Activation.ActiveGeneration == generation);
                REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(pixels)) == true);
                return report;
            }
            threading::SleepFor(timing::Milliseconds(1));
        }
    };
    const LiveGraphReport raster = awaitPresentation(0, development::ReloadState::Failed);
    REQUIRE(raster.Delivery.Failure == development::ReloadFailure::Unreadable);
    REQUIRE(output.Publish("raster", {pixels.GetData(), 1}).Published == true);
    const LiveGraphReport red = awaitPresentation(1, development::ReloadState::Staged);
    REQUIRE(pixels[CENTER] == 255);
    REQUIRE(pixels[CENTER + 1] == 0);
#if defined(LUDUS_PLATFORM_WINDOWS)
    REQUIRE(output.Publish("red", {pixels.GetData(), 1}).Published == true);
#else
    {
        PreparationPause pause;
        REQUIRE(output.Publish("red", {pixels.GetData(), 1}).Published == true);
        const LiveGraphReport pending = awaitPresentation(1, development::ReloadState::Staged, red.Delivery.Request);
        REQUIRE(pixels[CENTER] == 255);
        REQUIRE(pixels[CENTER + 1] == 0);
        REQUIRE(pending.Activation.Candidate == Candidate::Preparing);
        REQUIRE(pending.Activation.CandidateGeneration == 2);
    }
#endif
    const LiveGraphReport green = awaitPresentation(2, development::ReloadState::Staged);
    REQUIRE(green.PresentedSceneRevision > red.PresentedSceneRevision);
    REQUIRE(pixels[CENTER] == 0);
    REQUIRE(pixels[CENTER + 1] == 255);

    // A malformed atomic publication fails in delivery. The green graph still draws newer World frames.
    REQUIRE(output.Publish("main.lurgrt", {pixels.GetData(), 1}).Published == true);
    const LiveGraphReport failed = awaitPresentation(2, development::ReloadState::Failed);
    REQUIRE(failed.Delivery.Request > green.Delivery.Request);
    REQUIRE(failed.Delivery.Failure == development::ReloadFailure::Malformed);
    REQUIRE(failed.Activation.Candidate == Candidate::None);
    REQUIRE(failed.Activation.CandidateGeneration == green.Activation.CandidateGeneration);
    REQUIRE(failed.PresentedSceneRevision > green.PresentedSceneRevision);
    REQUIRE(pixels[CENTER] == 0);
    REQUIRE(pixels[CENTER + 1] == 255);
}
