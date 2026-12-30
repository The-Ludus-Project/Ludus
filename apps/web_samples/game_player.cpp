#include "internal/game_frame.h"
#include "internal/static_game_api.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/native_window.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/services.h>

#include <emscripten.h>

// Static browser player for the same sample GameApi entry used by native shipping
// builds. The page owns input/focus; the player owns instance and RHI lifetimes.
extern "C" ludus::runtime::game_api::Status
LudusGetGameApi(ludus::foundation::uint32, ludus::foundation::uint32, ludus::runtime::game_api::GameApiTable*) noexcept;

namespace
{
using namespace ludus::foundation;
namespace game = ludus::runtime::game_api;
namespace rhi = ludus::graphics::rhi;
core::UniquePtr<ludus::platform::Window> gWindow;
game::StaticGameApi gApi;
game::GameInstance* gInstanceOrNull = nullptr;
game::GameFrameSequence gFrameSequence;
uint64 gPresentedFrames = 0;
uint32 gPausedWidth = 0;
uint32 gPausedHeight = 0;
bool isPaused = false;
bool isScriptPaused = false;
bool hasFailed = false;

// clang-format off
EM_JS(void, Present, (const char* state, uint32 frames), {
    globalThis.ludusPlayerStatus(UTF8ToString(state), frames);
});
EM_JS(int, IsPageHidden, (), { return document.hidden ? 1 : 0; });
EM_JS(uint32, ReadHeldActions, (), {
    const actions = (Module.heldActions || 0) | (Module.pendingActions || 0);
    Module.pendingActions = 0;
    return actions;
});
// clang-format on

void Fail() noexcept
{
    if (gInstanceOrNull != nullptr)
    {
        gApi.Table.Destroy(gInstanceOrNull);
        gInstanceOrNull = nullptr;
    }
    rhi::Shutdown();
    gWindow.Reset();
    hasFailed = true;
    Present("failed", static_cast<uint32>(gPresentedFrames));
}
float64 Color(float32 value) noexcept
{
    return value >= 0.0F ? (value > 1.0F ? 1.0 : static_cast<float64>(value)) : 0.0;
}
void Frame() noexcept
{
    if (hasFailed == true || IsPageHidden() != 0)
    {
        return;
    }
    const rhi::StartupState startup = rhi::GetStartup().State;
    if (startup == rhi::StartupState::Pending)
    {
        return;
    }
    if (startup != rhi::StartupState::Ready || gWindow->HandleEvent({}) == false)
    {
        Fail();
        return;
    }
    const ludus::platform::NativeWindowInfo window = gWindow->GetNativeWindowInfo();
    const uint32 heldActions = ReadHeldActions();
    // Thanks to Tom Greenwood, Sustainable Web Design, ch. 2, "Browser Energy"
    // (https://alistapart.com/article/sustainable-web-design-excerpt/#section6).
    // Count presentations separately from simulation ticks. A paused canvas retains its image until resize.
    if (isPaused == true || isScriptPaused == true)
    {
        if (window.Width == gPausedWidth && window.Height == gPausedHeight)
        {
            return;
        }
    }
    else
    {
        gPausedWidth = 0;
        gPausedHeight = 0;
        game::FrameInput input = gFrameSequence.MakeInput(true);
        input.Width = window.Width;
        input.Height = window.Height;
        input.HeldActions = heldActions;
        const game::Status status = gFrameSequence.Update(gApi.Table, *gInstanceOrNull, input);
        if (status == game::Status::ScriptPaused && gApi.HasScriptDebug == true)
        {
            isScriptPaused = true;
        }
        else if (status != game::Status::Ok)
        {
            Fail();
            return;
        }
    }
    const game::RenderParams& render = gFrameSequence.GetRender();
    const rhi::FrameStatus target = rhi::SetFrameTarget(
    {
        .Width = window.Width,
        .Height = window.Height,
        .Red = Color(render.ClearRed),
        .Green = Color(render.ClearGreen),
        .Blue = Color(render.ClearBlue),
        .Alpha = Color(render.ClearAlpha),
    });
    if (target == rhi::FrameStatus::Skipped)
    {
        return;
    }
    const rhi::FrameStatus begun = target == rhi::FrameStatus::Ready ? rhi::BeginFrameStatus() : target;
    if (begun == rhi::FrameStatus::Skipped)
    {
        return;
    }
    if (begun != rhi::FrameStatus::Ready || rhi::EndFrameStatus() != rhi::FrameStatus::Ready)
    {
        Fail();
        return;
    }
    // Only remember a completed presentation. A skipped resize must retry on the next callback.
    if (isPaused == true || isScriptPaused == true)
    {
        gPausedWidth = window.Width;
        gPausedHeight = window.Height;
    }
    ++gPresentedFrames;
    const char* state = isPaused == true ? "paused" : "playing";
    if (isScriptPaused == true)
    {
        state = "script-paused";
    }
    Present(state, static_cast<uint32>(gPresentedFrames));
}
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void SetPaused(ludus::foundation::uint32 paused) noexcept
{
    isPaused = paused != 0;
}

int main()
{
    using namespace ludus::foundation;
    const game::CreateInfo info
    {
        .StructSize = sizeof(game::CreateInfo),
        .ProjectId = 1,
        .GameId = 1,
        .ModuleGeneration = 1,
        .AuthoredDocument = {},
    };
    ludus::platform::WindowManager manager;
    if (game::BindStaticGameApi(LudusGetGameApi, gApi) == false ||
        gApi.Table.Create(&info, &gInstanceOrNull) != game::Status::Ok || gInstanceOrNull == nullptr ||
        manager.Initialize({}) == false ||
        manager.CreateWindow(
            { .Name = "Ludus web sample", .Width = game::GAME_WINDOW_WIDTH, .Height = game::GAME_WINDOW_HEIGHT },
            gWindow) == false)
    {
        Fail();
        return 1;
    }
    const auto started = rhi::Start({ .Name = "Ludus web sample", .Version = 1 }, gWindow->GetNativeWindowInfo());
    if (started != rhi::StartStatus::Ready && started != rhi::StartStatus::Pending)
    {
        Fail();
        return 1;
    }
    emscripten_set_main_loop(Frame, 0, true);
}
