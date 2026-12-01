#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/timers.hpp>

namespace ludus::mobile
{
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

enum class BootMode : uint8
{
    Normal,
    WithholdReady
};
enum class State : uint8
{
    Launching,
    Inactive,
    Active,
    Background,
    Terminating
};

struct Snapshot
{
    State Application = State::Launching;
    uint64 Sequence = 0;
    uint64 Generation = 0;
    uint64 Ticks = 0;
    uint64 Lost = 0;
    bool IsReady = false;
    bool HasFailed = false;
};
struct Event
{
    const char* Name = "launching";
    Snapshot AtEvent{};
};
using Report = void (*)(const Event&) noexcept;

// Single writer: the UIKit main run loop or the GameActivity native loop.
// The queue carries values only. The OS adapter releases handles synchronously.
class Session final
{
public:
    void Start(BootMode mode) noexcept;
    void SetState(State state) noexcept;
    [[nodiscard]] uint64 AttachSurface() noexcept;
    [[nodiscard]] bool RetireSurface(uint64 generation) noexcept;
    void Advance(foundation::time::Timestamp now) noexcept;
    void Drain(Report report) noexcept;
    [[nodiscard]] bool CanTick() const noexcept;
    [[nodiscard]] LUDUS_INLINE const Snapshot& GetSnapshot() const noexcept
    {
        return mSnapshot;
    }

private:
    friend struct SessionTestAccess;
    void publish(const char* name) noexcept;
    void resetClock() noexcept;
    void transition(State state) noexcept;
    void fail() noexcept;
    static constexpr usize EVENT_CAPACITY = 64;
    static constexpr uint64 MAXIMUM_FRAME_MILLISECONDS = 250;
    foundation::core::StaticArray<Event, EVENT_CAPACITY + 1> mEvents{};
    foundation::time::FrameClock mClock{foundation::time::Milliseconds(MAXIMUM_FRAME_MILLISECONDS)};
    Snapshot mSnapshot{};
    uint64 mLastGeneration = 0;
    uint64 mPhase = 0;
    usize mCount = 0;
    bool mHasReportedTick = false;
    bool mHasStarted = false;
    bool mHasReportedFailure = false;
};
} // namespace ludus::mobile
