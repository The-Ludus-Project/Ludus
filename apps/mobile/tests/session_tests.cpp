#include "../session.hpp"

#include "surface_replay.hpp"

#include <cstdio>
#include <string_view>

namespace ludus::mobile
{
struct SessionTestAccess
{
    static void ExhaustSequence(Session& inoutSession) noexcept
    {
        inoutSession.mSnapshot.Sequence = ~uint64{0};
    }
};
} // namespace ludus::mobile

namespace
{
using namespace ludus::mobile;
using ludus::foundation::time::Milliseconds;
ludus::foundation::StaticArray<Event, 128> gEvents{};
usize gCount = 0;
void Record(const Event& event) noexcept
{
    gEvents[gCount++] = event;
}
void Drain(Session& inoutSession) noexcept
{
    gCount = 0;
    inoutSession.Drain(Record);
}
bool HasEvent(usize index, std::string_view name) noexcept
{
    return index < gCount && gEvents[index].Name == name;
}

bool CheckLifecycle() noexcept
{
    Session session;
    session.Start(BootMode::Normal);
    const uint64 first = session.AttachSurface();
    session.SetState(State::Active);
    session.Advance({0});
    session.Advance({Milliseconds(100).Nanoseconds});
    Drain(session);
    if (gCount != 6 || HasEvent(0, "ready") == false || HasEvent(1, "surface") == false ||
        HasEvent(2, "inactive") == false || HasEvent(3, "active") == false || HasEvent(4, "baseline") == false ||
        HasEvent(5, "ticking") == false || session.GetSnapshot().Ticks != 4)
    {
        return false;
    }
    session.SetState(State::Background);
    session.Advance({Milliseconds(10000).Nanoseconds});
    session.SetState(State::Active);
    session.Advance({Milliseconds(11000).Nanoseconds});
    Drain(session);
    if (gCount != 5 || HasEvent(0, "inactive") == false || HasEvent(1, "background") == false ||
        HasEvent(2, "inactive") == false || HasEvent(3, "active") == false || HasEvent(4, "baseline") == false ||
        session.GetSnapshot().Ticks != 4)
    {
        return false;
    }
    if (session.RetireSurface(first) == false || session.CanTick() == true)
    {
        return false;
    }
    const uint64 second = session.AttachSurface();
    if (second <= first || session.RetireSurface(first) == true || session.GetSnapshot().Generation != second)
    {
        return false;
    }
    session.Advance({Milliseconds(20000).Nanoseconds});
    session.Advance({Milliseconds(20020).Nanoseconds});
    session.SetState(State::Terminating);
    session.SetState(State::Active);
    return session.CanTick() == false && session.GetSnapshot().Ticks == 5;
}

bool CheckLossAndControl() noexcept
{
    Session session;
    session.Start(BootMode::WithholdReady);
    (void)session.AttachSurface();
    session.SetState(State::Active);
    session.Advance({0});
    session.Advance({Milliseconds(100).Nanoseconds});
    Drain(session);
    if (HasEvent(0, "control") == false || session.CanTick() == true || session.GetSnapshot().Ticks != 0)
    {
        return false;
    }
    for (usize index = 0; index < 70; ++index)
    {
        session.SetState(State::Inactive);
        session.SetState(State::Active);
    }
    Drain(session);
    if (gCount != 65 || HasEvent(64, "overflow") == false || gEvents[64].AtEvent.Lost != 76 ||
        gEvents[64].AtEvent.Sequence != session.GetSnapshot().Sequence)
    {
        return false;
    }
    SessionTestAccess::ExhaustSequence(session);
    session.SetState(State::Inactive);
    Drain(session);
    return HasEvent(0, "failed") && session.GetSnapshot().HasFailed == true &&
           session.GetSnapshot().Sequence == ~uint64{0};
}
} // namespace
int main()
{
    if (CheckLifecycle() == false)
    {
        std::fputs("Mobile lifecycle or tick reset failed\n", stderr);
        return 1;
    }
    if (CheckLossAndControl() == false)
    {
        std::fputs("Mobile control or event queue failed\n", stderr);
        return 1;
    }
    if (CheckSurfaceReplay() == false || CheckFifoRetirementSupport() == false)
    {
        std::fputs("Mobile surface replay or FIFO retirement policy failed\n", stderr);
        return 1;
    }
    return 0;
}
