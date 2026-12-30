#include "character_runs.h"
#include "character_script.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/input/actions.h>
#include <ludus/input/keyboard.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/frame_pacing.h>
#include <ludus/platform/keyboard_sink.h>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::character_demo
{
namespace
{
using foundation::StaticArray;
using foundation::uint8;
using gameplay::world::Status;
using input::Binding;
using input::Key;
namespace world = gameplay::world;
constexpr foundation::logging::LogCategory WINDOW_LOG{"CharacterWindow"};
constexpr uint32 WINDOW_WIDTH = 960;
constexpr uint32 WINDOW_HEIGHT = 720;
/// Ceiling for drivers that present without waiting for the display.
constexpr uint64 MAXIMUM_FRAMES_PER_SECOND = 240;
constexpr float32 ZOOM_METRES_PER_FRAME = 0.12F;
constexpr float32 MINIMUM_DISTANCE_METRES = 1.6F;
constexpr float32 MAXIMUM_DISTANCE_METRES = 60;

enum class Action : uint8
{
    Turn,
    Move,
    Run,
    Aim,
    Fire,
    Zoom,
    Motion,
    Level,
    Quit,
};

constexpr Binding BindButton(Action action, Key key) noexcept
{
    return
    {
        .Action = static_cast<input::ActionId>(action),
        .Kind = input::ActionKind::Button,
        .PhysicalKey = key,
    };
}
constexpr Binding BindAxis(Action action, Key key, input::AxisDirection direction) noexcept
{
    return
    {
        .Action = static_cast<input::ActionId>(action),
        .Kind = input::ActionKind::Axis1D,
        .Direction = direction,
        .PhysicalKey = key,
    };
}
constexpr usize BINDING_COUNT = 14;
constexpr StaticArray<Binding, BINDING_COUNT> BINDINGS{{
    BindAxis(Action::Turn, Key::KeyA, input::AxisDirection::Positive),
    BindAxis(Action::Turn, Key::KeyD, input::AxisDirection::Negative),
    BindAxis(Action::Turn, Key::ArrowLeft, input::AxisDirection::Positive),
    BindAxis(Action::Turn, Key::ArrowRight, input::AxisDirection::Negative),
    BindButton(Action::Move, Key::KeyW),
    BindButton(Action::Move, Key::ArrowUp),
    BindButton(Action::Run, Key::ShiftLeft),
    BindButton(Action::Aim, Key::KeyE),
    BindButton(Action::Fire, Key::Space),
    BindAxis(Action::Zoom, Key::KeyZ, input::AxisDirection::Positive),
    BindAxis(Action::Zoom, Key::KeyX, input::AxisDirection::Negative),
    BindButton(Action::Motion, Key::KeyM),
    BindButton(Action::Level, Key::KeyL),
    BindButton(Action::Quit, Key::Escape),
}};

/// What the tick callback reads: the latest held keys, or the script.
struct TickContext final
{
    CharacterMotion& Motion;
    CharacterInput Held;
    bool IsScripted = false;
};
Status RunTick(void* contextOrNull, world::TickInput input) noexcept
{
    TickContext& context = *static_cast<TickContext*>(contextOrNull);
    CharacterInput accepted = context.Held;
    // The driver's bridge gates these on focus loss and stalls, so a cancelled press never moves the character.
    accepted.Turn = input.Axis.X;
    accepted.IsMoving = input.Axis.Y > 0;
    accepted.ShouldFire = input.IsHeld == true || input.IsPressed == true;
    if (context.IsScripted == true)
    {
        accepted = GetScriptedInput(context.Motion.GetReport().Tick);
    }
    return context.Motion.TryTick(accepted) == true ? Status::Success : Status::InvalidConfiguration;
}
void RecordKey(void* userData, const input::KeyboardRecord& record) noexcept
{
    (void)static_cast<input::InputSystem*>(userData)->Ingest(record);
}
void ResetKeys(void* userData, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept
{
    (void)static_cast<input::InputSystem*>(userData)->RequestReset(reason, baseline);
}

/// Window, device and scene in the reverse of their release order.
class WindowSession final
{
public:
    explicit WindowSession(CharacterMotion& inoutMotion) noexcept : mTick{ .Motion = inoutMotion, .Held = {} } {}
    ~WindowSession() noexcept
    {
        mScene.Reset();
        if (mHasDevice == true)
        {
            (void)rhi::DestroyDevice(mDevice);
        }
        if (mWindow.Get() != nullptr)
        {
            mWindow->DetachKeyboardSink();
        }
    }
    WindowSession(const WindowSession&) = delete;
    WindowSession& operator=(const WindowSession&) = delete;

    [[nodiscard]] bool TryOpen(const RunOptions& options) noexcept;
    /// Play until the window closes, the frame limit is reached or a step fails.
    [[nodiscard]] bool TryRun(uint64 frameLimit) noexcept;

private:
    [[nodiscard]] input::ActionState getAction(Action action) const noexcept;
    void readKeys() noexcept;
    /// @return False after an unrecoverable presentation failure.
    [[nodiscard]] bool present() noexcept;

    platform::WindowManager mManager;
    foundation::core::UniquePtr<platform::Window> mWindow;
    input::InputSystem mInput;
    platform::FramePacer mPacer;
    world::TickDriver mDriver;
    TickContext mTick;
    CharacterScene mScene;
    SceneCamera mCamera;
    SceneOutput mOutput = SceneOutput::Lit;
    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    bool mHasDevice = false;
    uint64 mPresentedFrames = 0;
};

bool WindowSession::TryOpen(const RunOptions& options) noexcept
{
    mTick.IsScripted = options.IsScripted;
    if (mManager.Initialize({}) == false ||
        mManager.CreateWindow({ .Name = "Ludus character demo", .Width = WINDOW_WIDTH, .Height = WINDOW_HEIGHT },
                              mWindow) == false)
    {
        LUDUS_LOG_ERROR(WINDOW_LOG, "No window could open. Use --capture DIRECTORY on a machine without a display.");
        return false;
    }
    if (mInput.ReplaceBindings({{BINDINGS.GetData(), BINDINGS.GetSize()}}) != input::BindingStatus::Ok ||
        mPacer.Configure(
        {
            .Interval = {foundation::time::NANOSECONDS_PER_SECOND / MAXIMUM_FRAMES_PER_SECOND},
            .MaximumLateness = {},
        }) != platform::PacingStatus::Ok)
    {
        return false;
    }
    mWindow->AttachKeyboardSink({ .OnRecord = RecordKey, .OnReset = ResetKeys, .UserData = &mInput });
    const platform::NativeWindowInfo native = mWindow->GetNativeWindowInfo();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    if (rhi::CreateDevice({ .Name = "Character demo", .Version = 1 }, native, description, mDevice, mSurface) !=
        rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_ERROR(WINDOW_LOG, "No graphics adapter can present the demo; it needs portable raster.");
        return false;
    }
    mHasDevice = true;
    return mScene.TryInitialize(mDevice,
                                mTick.Motion.GetRig(),
                                native.Width,
                                native.Height,
                                options.ShouldComputeSkinning);
}

input::ActionState WindowSession::getAction(Action action) const noexcept
{
    input::ActionState state;
    (void)mInput.GetAction(static_cast<input::ActionId>(action), state);
    return state;
}

void WindowSession::readKeys() noexcept
{
    mTick.Held.ShouldRun = getAction(Action::Run).Value != 0;
    mTick.Held.ShouldAim = getAction(Action::Aim).Value != 0;
    mCamera.Distance = foundation::math::Clamp(mCamera.Distance + getAction(Action::Zoom).Value * ZOOM_METRES_PER_FRAME,
                                               MINIMUM_DISTANCE_METRES,
                                               MAXIMUM_DISTANCE_METRES);
    if (getAction(Action::Level).Pressed == true)
    {
        mCamera.ShouldForceDistantLevel = mCamera.ShouldForceDistantLevel == false;
    }
    if (getAction(Action::Motion).Pressed == true)
    {
        mOutput = mOutput == SceneOutput::Lit ? SceneOutput::Motion : SceneOutput::Lit;
    }
}

bool WindowSession::present() noexcept
{
    if (rhi::PollLifetime(mDevice) != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(WINDOW_LOG, "The graphics device was lost. Restart the demo.");
        return false;
    }
    const platform::NativeWindowInfo native = mWindow->GetNativeWindowInfo();
    const rhi::DeviceStatus target =
        rhi::SetFrameTarget(mDevice, mSurface, { .Width = native.Width, .Height = native.Height });
    if (target == rhi::DeviceStatus::Skipped)
    {
        return true;
    }
    // A rejected candidate leaves the last Ready view on screen; only the log reports it.
    if (target != rhi::DeviceStatus::Ready || mScene.TryResize(native.Width, native.Height) == false)
    {
        return false;
    }
    (void)mScene.TryPrepare(mTick.Motion, mCamera);
    const rhi::DeviceStatus begun = rhi::BeginFrame(mDevice, mSurface);
    if (begun == rhi::DeviceStatus::Skipped)
    {
        return true;
    }
    if (begun != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    const bool isDrawn = mScene.TryDraw(mSurface, {}, mOutput);
    const bool isEnded = rhi::EndFrame(mDevice) == rhi::DeviceStatus::Ready;
    (void)mScene.TryFinishFrame();
    mPresentedFrames += isDrawn == true && isEnded == true && mScene.GetPresentedTick() != 0 ? 1 : 0;
    return isDrawn == true && isEnded == true;
}

bool WindowSession::TryRun(uint64 frameLimit) noexcept
{
    const world::TickCallback tick{ .Run = RunTick, .ContextOrNull = &mTick };
    uint64 step = 0;
    while (mWindow->HandleEvent({}) == true)
    {
        ++step;
        if (mInput.ConsumeStep(step) != input::StepStatus::Ok)
        {
            return false;
        }
        readKeys();
        if (getAction(Action::Quit).Pressed == true)
        {
            break;
        }
        const input::ActionState turn = getAction(Action::Turn);
        const input::ActionState move = getAction(Action::Move);
        const input::ActionState fire = getAction(Action::Fire);
        const world::TickInput sampled
        {
            .Axis = {turn.Value, move.Value},
            .IsHeld = fire.Value != 0,
            .IsPressed = fire.Pressed,
            .IsReleased = fire.Released,
            .IsCancelled = turn.Cancelled == true || move.Cancelled == true || fire.Cancelled == true,
        };
        const bool isVisible = mWindow->GetVisibility() == platform::WindowVisibility::Visible;
        if (mDriver.Advance(tick, foundation::time::Now(), sampled, isVisible) != Status::Success || present() == false)
        {
            return false;
        }
        if (frameLimit != 0 && mPresentedFrames >= frameLimit)
        {
            break;
        }
        (void)mPacer.Pace(platform::GetSystemPacingClock());
    }
    // Release builds compile the log statement out.
    [[maybe_unused]] const CharacterReport& report = mTick.Motion.GetReport();
    LUDUS_LOG_INFO(WINDOW_LOG,
                   "Presented {} frames of {} ticks; the last view shows tick {} at level {}.",
                   mPresentedFrames,
                   report.Tick,
                   mScene.GetPresentedTick(),
                   mScene.GetPresentedLevel());
    return true;
}
} // namespace

int RunWindow(CharacterMotion& inoutMotion, const RunOptions& options) noexcept
{
    WindowSession session(inoutMotion);
    return session.TryOpen(options) == true && session.TryRun(options.FrameLimit) == true ? 0 : 1;
}
} // namespace ludus::character_demo
