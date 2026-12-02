#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/platform/base/window.h>

#include <ludus/graphics/rhi/rhi.h>

#include "lifecycle.h"
#include "simulation.h"

namespace ludus::smoke
{
enum class State : foundation::uint8
{
    Stopped,
    Loading,
    Playing,
    Failed,
    DeviceLost
};
// One main-thread application, matching the RHI's single-session contract.
class Application final
{
public:
    Application() noexcept;
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&) = delete;
    Application& operator=(Application&&) = delete;
    // Browser backend policy. Native ignores it (Vulkan). Default Auto attempts
    // WebGPU, then one WebGL 2 fallback; forced values diagnose a single path.
    bool Start(graphics::rhi::BackendSelection selection = graphics::rhi::BackendSelection::Auto) noexcept;
    State Tick() noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] State GetState() const noexcept
    {
        return mState;
    }
    [[nodiscard]] graphics::rhi::StartupError GetError() const noexcept
    {
        return mError;
    }
    [[nodiscard]] const Simulation& GetSimulation() const noexcept
    {
        return mSimulation;
    }
    [[nodiscard]] foundation::uint32 GetFrames() const noexcept
    {
        return mFrames;
    }
    [[nodiscard]] const lifecycle::Runner& GetLifecycle() const noexcept
    {
        return mLifecycle;
    }
    // Bounded per-attempt diagnostics for QA, captured before the RHI session is
    // torn down on failure so they survive into the status report.
    [[nodiscard]] graphics::rhi::StartupError GetWebGpuError() const noexcept
    {
        return mWebGpuError;
    }
    [[nodiscard]] graphics::rhi::StartupError GetWebGl2Error() const noexcept
    {
        return mWebGl2Error;
    }

private:
    void Fail(State, graphics::rhi::StartupError, foundation::usize nodeId = 1) noexcept;
    static void pumpWindow(void* contextOrNull) noexcept;
    static lifecycle::StartResult startWindow(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult startRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult pollRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult prepareRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopWindow(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopRenderer(void*, foundation::uint64) noexcept;
    foundation::UniquePtr<platform::Window> mWindow;
    static constexpr foundation::usize NodeCount = 3;
    lifecycle::Node mNodes[NodeCount];
    lifecycle::NodeRecord mRecords[NodeCount];
    foundation::usize mJournal[NodeCount]{};
    lifecycle::Runner mLifecycle;
    graphics::rhi::BackendSelection mSelection = graphics::rhi::BackendSelection::Auto;
    Simulation mSimulation;
    State mState = State::Stopped;
    graphics::rhi::StartupError mError = graphics::rhi::StartupError::None;
    graphics::rhi::StartupError mWebGpuError = graphics::rhi::StartupError::None;
    graphics::rhi::StartupError mWebGl2Error = graphics::rhi::StartupError::None;
    foundation::time::FrameClock mFrameClock{MAXIMUM_FRAME_DELTA};
    foundation::uint32 mFrames = 0;
};
} // namespace ludus::smoke
