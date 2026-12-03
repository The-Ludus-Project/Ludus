#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/status.h>
#include <ludus/gameplay/world/tick_driver.h>

namespace
{
using ludus::foundation::StaticArray;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::foundation::time::Milliseconds;
using ludus::foundation::time::Timestamp;
using ludus::gameplay::world::Status;
using ludus::gameplay::world::TickCallback;
using ludus::gameplay::world::TickDriver;
using ludus::gameplay::world::TickInput;
using ludus::gameplay::world::TickMode;

// Use literal expectations from the frame contract, independent of the driver's policy constants.
constexpr uint64 EPOCH = uint64{1} << 62U;
constexpr uint64 TAP_MILLISECONDS = 5;
constexpr uint64 CATCH_UP_MILLISECONDS = 105;
constexpr uint64 FAULTED_FRAME_MILLISECONDS = 205;
constexpr usize COMPLETED_TICKS = 4;
constexpr uint64 DISCARDED_TICKS = 2;
constexpr uint64 RETAINED_PHASE = 300'000'000;

struct TickRecord final
{
    usize Index = 0;
    TickInput Input;
};

struct CallbackState final
{
    StaticArray<TickRecord, COMPLETED_TICKS> Records{};
    usize Attempts = 0;
    usize Committed = 0;
    usize FailOnAttempt = 0;
};

Timestamp MakeTimestamp(uint64 milliseconds) noexcept
{
    return {EPOCH + Milliseconds(milliseconds).Nanoseconds};
}

Status RunTick(void* contextOrNull, TickInput input) noexcept
{
    if (contextOrNull == nullptr)
    {
        return Status::InvalidConfiguration;
    }
    CallbackState& state = *static_cast<CallbackState*>(contextOrNull);
    ++state.Attempts;
    if (state.Attempts == state.FailOnAttempt || state.Committed == state.Records.GetSize())
    {
        return Status::CapacityExceeded;
    }
    state.Records[state.Committed] = { .Index = state.Committed + 1, .Input = input };
    ++state.Committed;
    return Status::Success;
}

bool VerifyTimingTrace() noexcept
{
    CallbackState state;
    const TickCallback callback{ .Run = RunTick, .ContextOrNull = &state };
    TickDriver driver;
    if (driver.Advance(callback, MakeTimestamp(0), {}) != Status::Success || state.Attempts != 0 ||
        driver.GetFrameSample().IsBaseline == false || driver.GetTickPhase() != 0)
    {
        return false;
    }
    // 5 ms at 60 Hz is 0.3 tick. The press is pending until the first catch-up tick.
    if (driver.Advance(callback, MakeTimestamp(TAP_MILLISECONDS), { .IsHeld = true, .IsPressed = true }) !=
            Status::Success ||
        state.Attempts != 0 || driver.GetTickPhase() != RETAINED_PHASE || driver.GetDiscardedTicks() != 0)
    {
        return false;
    }
    // The next 100 ms supplies six whole ticks. Four commit, two are dropped, and 0.3 tick remains.
    if (driver.Advance(callback, MakeTimestamp(CATCH_UP_MILLISECONDS), { .IsReleased = true }) != Status::Success ||
        state.Attempts != COMPLETED_TICKS || state.Committed != COMPLETED_TICKS ||
        driver.GetDiscardedTicks() != DISCARDED_TICKS || driver.GetTickPhase() != RETAINED_PHASE)
    {
        return false;
    }
    for (usize i = 0; i < state.Records.GetSize(); ++i)
    {
        const TickRecord& record = state.Records[i];
        const bool isFirstTick = i == 0;
        if (record.Index != i + 1 || record.Input.IsHeld == true || record.Input.IsCancelled == true ||
            record.Input.IsPressed != isFirstTick || record.Input.IsReleased != isFirstTick)
        {
            return false;
        }
    }
    return true;
}

bool VerifyPartialFrame() noexcept
{
    CallbackState state{ .FailOnAttempt = 2 };
    const TickCallback callback{ .Run = RunTick, .ContextOrNull = &state };
    TickDriver driver;
    return driver.Advance(callback, MakeTimestamp(0), {}) == Status::Success &&
           driver.Advance(callback, MakeTimestamp(CATCH_UP_MILLISECONDS), {}) == Status::CapacityExceeded &&
           state.Committed == 1 && state.Records[0].Index == 1 && state.Attempts == 2 &&
           driver.GetMode() == TickMode::Faulted && driver.GetTickPhase() == 0 && driver.GetDiscardedTicks() == 0 &&
           driver.Advance(callback, MakeTimestamp(FAULTED_FRAME_MILLISECONDS), {}) == Status::Success &&
           driver.Step(callback) == Status::InvalidPhase && state.Attempts == 2 && state.Committed == 1;
}
} // namespace

int main()
{
    if (VerifyTimingTrace() == false)
    {
        return 1;
    }
    return VerifyPartialFrame() == true ? 0 : 2;
}
