#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/gameplay/world/status.h>

namespace ludus::gameplay::world
{
/// Normalized movement axes and one action's final held state and edges.
struct TickInput final
{
    /// Latest movement axes in the caller's normalized input space, with zero neutral.
    foundation::math::Vector2 Axis{};
    /// Whether the action is currently held.
    bool IsHeld = false;
    /// Whether a press is pending.
    bool IsPressed = false;
    /// Whether a release is pending.
    bool IsReleased = false;
    /// Whether the input was cancelled. Cancellation takes precedence over other edges.
    bool IsCancelled = false;
};

/// Coalesce presentation input for the next simulation tick. Use on one owning thread.
class InputBridge final
{
public:
    /// Sample latest axis and held values and accumulate press and release edges.
    /// A cancelled sample clears older input. After cancellation, ignore input through the next neutral sample.
    void Sample(TickInput input) noexcept;
    /// Clear axes, held state and edges, and queue one cancellation without fabricating a release.
    void Cancel() noexcept;
    /// Return the current axes and held state with any pending edges, then clear only the edges.
    [[nodiscard]] TickInput Consume() noexcept;

private:
    TickInput mPending;
    bool mIsGated = false;
};

/// When a driver may invoke its tick callback.
enum class TickMode : foundation::uint8
{
    /// Advance may run ticks from accepted frame time.
    Playing,
    /// Only an explicit Step may invoke a tick.
    Paused,
    /// Ticks are disabled after a failure until the caller changes mode or resets the driver.
    Faulted
};
/// Default maximum presentation interval accepted as simulation debt; the excess is reported as discarded.
inline constexpr foundation::time::Duration MAXIMUM_FRAME_DELTA{foundation::time::NANOSECONDS_PER_SECOND / 4};
/// Default fixed rate in ticks per second of accepted frame time.
inline constexpr foundation::uint64 DEFAULT_TICKS_PER_SECOND = 60;
/// Default maximum ticks one presentation callback may run before whole-tick debt is discarded.
inline constexpr foundation::uint32 MAXIMUM_CATCH_UP_TICKS = 4;
/// Phase units one tick consumes. A frame adds elapsed nanoseconds times ticks per second,
/// so a tick is exactly 1/rate second without rounding the tick length to whole nanoseconds.
inline constexpr foundation::uint64 PHASE_UNITS_PER_TICK = foundation::time::NANOSECONDS_PER_SECOND;
/// Bounds and cadence for accumulating frame time. Record the policy with replay metadata.
/// The caller authors the step executed by its callback and configures the rate to match.
struct TickPolicy final
{
    /// Simulation ticks per second of accepted frame time; must be nonzero.
    foundation::uint64 TicksPerSecond = DEFAULT_TICKS_PER_SECOND;
    /// FrameClock cap: the only clamp on a presentation interval. Zero freezes accepted time.
    foundation::time::Duration MaximumFrameDelta = MAXIMUM_FRAME_DELTA;
    /// Catch-up budget per presentation callback; must be nonzero.
    foundation::uint32 MaximumCatchUpTicks = MAXIMUM_CATCH_UP_TICKS;
};
/// Execute one fixed simulation tick using the supplied input and optional caller context.
/// Return Success only after the tick commits. The driver preserves the exact returned failure status.
using TickFunction = Status(void* contextOrNull, TickInput input) noexcept;
/// Synchronous tick function and borrowed application state. Both must remain valid during the driver call.
struct TickCallback final
{
    /// Function invoked once per due tick or explicit step.
    TickFunction& Run;
    /// Caller state passed to Run, or null when the function needs no state.
    void* ContextOrNull = nullptr;
};
/// Frame-to-simulation boundary: owns the one FrameClock, so every debt reset also drops the frame baseline.
/// Pause/resume, suspension, faults and session replacement therefore never catch up excluded time.
/// Debt is a rational phase in checked uint64 units (see PHASE_UNITS_PER_TICK), so tick and remainder
/// accounting is exact and independent of how accepted time is partitioned into frames, within the catch-up budget.
/// Use from one owner thread. A callback may update its own simulation, but must not reenter or mutate this driver.
class TickDriver final
{
public:
    /// Validate and adopt a policy, then drop debt, pending input edges and the frame baseline.
    /// The largest frame contribution plus the largest carried remainder,
    /// MaximumFrameDelta * TicksPerSecond + PHASE_UNITS_PER_TICK - 1, must fit uint64.
    /// @return InvalidConfiguration for a zero rate, a zero catch-up budget or that overflow;
    /// failure preserves the previous policy and all timing state.
    [[nodiscard]] Status Configure(const TickPolicy& policy) noexcept;
    /// Sample the timestamp read once at this presentation callback and run bounded fixed ticks.
    /// Hidden or non-Playing frames reset debt, input edges and the frame baseline instead.
    /// A sample below the highest observed timestamp counts a regression and adds no time.
    /// Each successful tick consumes PHASE_UNITS_PER_TICK; whole ticks beyond the catch-up budget are
    /// discarded and counted, and only the fractional remainder carries to the next frame.
    /// @param callback Function and caller state for each tick. Successful earlier invocations stay committed.
    /// @param now Presentation timestamp from the same monotonic clock as previous calls.
    /// @param input Latest gameplay input after UI routing. Edges carry forward when no tick is due.
    /// @param isVisible False when this frame should exclude time and cancel gameplay input.
    /// @return Success even when no tick was due or allowed. A callback failure is returned unchanged,
    /// stops the frame immediately, enters Faulted and drops all carried phase. The callback owns
    /// its tick identity and any failure cleanup. InvalidConfiguration also reports phase arithmetic failure.
    [[nodiscard]] Status
    Advance(TickCallback callback, foundation::time::Timestamp now, TickInput input, bool isVisible = true) noexcept;
    /// Invoke one tick with neutral input while Paused. The frame clock and accounting do not advance.
    /// @return InvalidPhase in every other mode, or the exact callback status. A failure enters Faulted.
    [[nodiscard]] Status Step(TickCallback callback) noexcept;
    /// Set the mode and drop debt, input and the frame baseline, including when reselecting the current mode.
    void SetMode(TickMode mode) noexcept;
    /// Drop debt, pending input edges and the frame baseline without changing mode.
    void Interrupt() noexcept;
    /// Return to Playing and drop debt, pending input edges and the frame baseline; the policy is kept.
    /// Diagnostics and the timestamp high-water mark are retained, as with Interrupt.
    void Reset() noexcept;
    /// Current simulation mode.
    [[nodiscard]] LUDUS_INLINE TickMode GetMode() const noexcept
    {
        return mMode;
    }
    /// Interpolation factor in [0, 1) derived from the carried phase remainder while Playing;
    /// 1 (exact current transforms) otherwise.
    [[nodiscard]] foundation::float32 GetAlpha() const noexcept;
    /// Policy adopted by the latest successful Configure (the defaults until then).
    [[nodiscard]] LUDUS_INLINE const TickPolicy& GetPolicy() const noexcept
    {
        return mPolicy;
    }
    /// Carried fractional debt in phase units, below PHASE_UNITS_PER_TICK when Advance returns.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetTickPhase() const noexcept
    {
        return mTickPhase;
    }
    /// Whole ticks of accepted time discarded because they exceeded the catch-up budget.
    /// Reported separately from GetClampedTime, the frame clamp applied before accumulation.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetDiscardedTicks() const noexcept
    {
        return mDiscardedTicks;
    }
    /// Sample from the latest Advance, for presentation and diagnostics.
    [[nodiscard]] LUDUS_INLINE const foundation::time::FrameSample& GetFrameSample() const noexcept
    {
        return mFrameSample;
    }
    /// Total frame time accepted as simulation debt.
    [[nodiscard]] LUDUS_INLINE foundation::time::Duration GetAcceptedTime() const noexcept
    {
        return mAccepted;
    }
    /// Total frame time beyond the policy's MaximumFrameDelta, discarded before accumulation.
    [[nodiscard]] LUDUS_INLINE foundation::time::Duration GetClampedTime() const noexcept
    {
        return mClamped;
    }
    /// Time between observed frames excluded by baselines, pause, suspension, faults or replacement.
    [[nodiscard]] LUDUS_INLINE foundation::time::Duration GetExcludedTime() const noexcept
    {
        return mExcluded;
    }
    /// Number of Advance timestamps below the highest observed timestamp.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetClockRegressions() const noexcept
    {
        return mClockRegressions;
    }

private:
    void dropTiming() noexcept;
    void recordFrame(foundation::time::Duration interval) noexcept;
    InputBridge mInput;
    TickPolicy mPolicy;
    foundation::time::FrameClock mFrameClock{MAXIMUM_FRAME_DELTA};
    foundation::time::FrameSample mFrameSample;
    foundation::time::Timestamp mObserved;
    foundation::time::Duration mAccepted;
    foundation::time::Duration mClamped;
    foundation::time::Duration mExcluded;
    foundation::uint64 mClockRegressions = 0;
    foundation::uint64 mTickPhase = 0;
    foundation::uint64 mDiscardedTicks = 0;
    bool mHasObserved = false;
    TickMode mMode = TickMode::Playing;
};
} // namespace ludus::gameplay::world
