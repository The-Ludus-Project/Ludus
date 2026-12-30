#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <ludus/platform/base/window.h>

#include <ludus/graphics/rhi/rhi.h>

#include <ludus/runtime/lifecycle/runner.h>

#include "simulation.h"

namespace ludus::smoke
{
namespace lifecycle = runtime::lifecycle;
enum class State : foundation::uint8
{
    Stopped,
    Loading,
    Playing,
    Failed,
    DeviceLost,
    Stopping
};
// One main-thread application, matching the RHI's single-session contract.
class Application final
{
public:
    using RendererRetirementGate = bool (*)() noexcept;
    explicit Application(RendererRetirementGate canRetireRendererOrNull = nullptr) noexcept;
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&) = delete;
    Application& operator=(Application&&) = delete;
    // Native uses Auto. Browser Auto attempts WebGPU and one WebGL 2 fallback.
    // Returns false for an immediate start failure or while retirement blocks a
    // new attempt. Tick continues pumping any pending cleanup.
    bool Start(graphics::rhi::BackendSelection selection = graphics::rhi::BackendSelection::Auto) noexcept;
    State Tick() noexcept;
    // Stop advances immediately and returns if an adapter is still retiring.
    // The owner must keep calling Tick until Stopping ends.
    void Shutdown() noexcept;
    [[nodiscard]] LUDUS_INLINE State GetState() const noexcept
    {
        return mState;
    }
    [[nodiscard]] LUDUS_INLINE graphics::rhi::StartupError GetError() const noexcept
    {
        return mError;
    }
    [[nodiscard]] LUDUS_INLINE const Simulation& GetSimulation() const noexcept
    {
        return mSimulation;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint32 GetFrames() const noexcept
    {
        return mFrames;
    }
    [[nodiscard]] LUDUS_INLINE const lifecycle::Runner& GetLifecycle() const noexcept
    {
        return mLifecycle;
    }
    // Bounded per-attempt diagnostics for QA, captured before the RHI session is
    // torn down on failure so they survive into the status report.
    [[nodiscard]] LUDUS_INLINE graphics::rhi::StartupError GetWebGpuError() const noexcept
    {
        return mWebGpuError;
    }
    [[nodiscard]] LUDUS_INLINE graphics::rhi::StartupError GetWebGl2Error() const noexcept
    {
        return mWebGl2Error;
    }

private:
    void advanceLifecycle(bool shouldPumpWindow) noexcept;
    void reportRuntimeFailure(graphics::rhi::StartupError error, foundation::usize nodeId) noexcept;
    static void pumpWindow(void* contextOrNull) noexcept;
    static lifecycle::StartResult startWindow(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult startRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult pollRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult prepareRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopWindow(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopRhi(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult beginStopRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult pollStopRenderer(void*, foundation::uint64) noexcept;
    foundation::UniquePtr<platform::Window> mWindow;
    static constexpr foundation::usize NODE_COUNT = 3;
    lifecycle::Node mNodes[NODE_COUNT];
    lifecycle::NodeRecord mRecords[NODE_COUNT];
    foundation::usize mJournal[NODE_COUNT]{};
    lifecycle::Runner mLifecycle;
    RendererRetirementGate mCanRetireRendererOrNull;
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
