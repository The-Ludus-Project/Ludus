#include "surface_replay.hpp"

#include "../session.hpp"

#include "fixture.hpp"
#include "surface_retirement.hpp"

#include <ludus/foundation/base/types.h>

#include <cstdio>

namespace ludus::mobile
{
namespace
{
using namespace graphics::rhi::mobile;

enum class FixtureFrame : foundation::uint8
{
    None,
    Clear,
    Triangle
};

struct Lease
{
    uint64 Generation = 0;
    usize Slot = SurfaceRetirement::NO_SLOT;
    unsigned Releases = 0;
    FixtureFrame LastFrame = FixtureFrame::None;
};

bool PresentFixture(const Session& session,
                    const SurfaceRetirement& retirement,
                    Lease& inoutLease,
                    FixtureFrame frame) noexcept
{
    if (session.CanTick() == false || session.GetSnapshot().Generation != inoutLease.Generation ||
        retirement.GetActive() != inoutLease.Slot)
    {
        return false;
    }
    inoutLease.LastFrame = frame;
    return true;
}

// Galaxy Z Flip5, Android 17, b0ac2d952afa, FIFO after foreground rotation.
// The trace ends window 1/swapchain 5 in PAUSE, LOST_FOCUS, TERM_WINDOW,
// gpu-complete, STOP order. START, RESUME, INIT_WINDOW and GAINED_FOCUS
// lead to clear and triangle on window 2/swapchain 6 in the same host.
// Move only the old completion past the replacement's first presentations.
bool RunReplacement(bool shouldDelayCompletion) noexcept
{
    Session session;
    SurfaceRetirement retirement;
    session.Start(BootMode::Normal);
    Lease previous;
    previous.Generation = session.AttachSurface();
    previous.Slot = retirement.Attach(previous.Generation);
    session.SetState(State::Active);
    if (PresentFixture(session, retirement, previous, FixtureFrame::Clear) == false ||
        PresentFixture(session, retirement, previous, FixtureFrame::Triangle) == false)
    {
        std::fputs("first presentation was not drawable\n", stderr);
        return false;
    }

    session.SetState(State::Inactive); // PAUSE
    session.SetState(State::Inactive); // LOST_FOCUS
    if (session.RetireSurface(previous.Generation) == false ||
        retirement.Detach(previous.Generation) != previous.Slot ||
        PresentFixture(session, retirement, previous, FixtureFrame::Clear) == true ||
        retirement.GetActive() != SurfaceRetirement::NO_SLOT)
    {
        std::fputs("TERM_WINDOW left the old window drawable\n", stderr);
        return false;
    }

    const auto completePrevious = [&]() noexcept {
        if (retirement.Complete(previous.Slot, previous.Generation) == false)
        {
            return false;
        }
        ++previous.Releases;
        return true;
    };
    if (shouldDelayCompletion == false && completePrevious() == false)
    {
        std::fputs("early completion did not retire the old window\n", stderr);
        return false;
    }

    session.SetState(State::Background); // STOP
    session.SetState(State::Inactive);   // START
    session.SetState(State::Inactive);   // RESUME without focus
    Lease replacement;
    replacement.Generation = session.AttachSurface(); // INIT_WINDOW
    session.SetState(State::Active);                  // GAINED_FOCUS
    replacement.Slot = retirement.Attach(replacement.Generation);
    if (previous.Generation >= replacement.Generation || replacement.Slot == SurfaceRetirement::NO_SLOT ||
        PresentFixture(session, retirement, replacement, FixtureFrame::Clear) == false ||
        PresentFixture(session, retirement, replacement, FixtureFrame::Triangle) == false)
    {
        std::fputs("replacement did not become drawable\n", stderr);
        return false;
    }
    if (shouldDelayCompletion == true && (retirement.GetRetiringGeneration(previous.Slot) != previous.Generation ||
                                          previous.Releases != 0 || completePrevious() == false))
    {
        std::fputs("late completion did not release exactly the retiring lease\n", stderr);
        return false;
    }
    if (previous.Releases != 1 || retirement.Complete(previous.Slot, previous.Generation) == true ||
        session.RetireSurface(previous.Generation) == true || session.CanTick() == false ||
        retirement.GetActive() != replacement.Slot || replacement.LastFrame != FixtureFrame::Triangle ||
        previous.LastFrame != FixtureFrame::Triangle)
    {
        std::fputs("stale completion changed the active window\n", stderr);
        return false;
    }
    (void)session.RetireSurface(replacement.Generation);
    if (retirement.Detach(replacement.Generation) != replacement.Slot ||
        retirement.Complete(replacement.Slot, replacement.Generation) == false ||
        retirement.Complete(replacement.Slot, replacement.Generation) == true)
    {
        std::fputs("replacement lease did not retire exactly once\n", stderr);
        return false;
    }
    session.SetState(State::Terminating);
    session.Start(BootMode::Normal);
    return session.AttachSurface() > replacement.Generation;
}
} // namespace

bool CheckSurfaceReplay() noexcept
{
    return RunReplacement(false) && RunReplacement(true);
}

bool CheckFifoRetirementSupport() noexcept
{
    return SelectRetirementSupport(true, true, true) == RetirementSupport::PresentFence &&
           SelectRetirementSupport(true, true, false) == RetirementSupport::MissingFeature &&
           SelectRetirementSupport(true, false, false) == RetirementSupport::MissingDeviceExtension &&
           SelectRetirementSupport(false, true, true) == RetirementSupport::MissingInstanceExtensions &&
           SelectFifoImageCount(FIFO_BASELINE_IMAGES, {2, 0}) == FIFO_BASELINE_IMAGES &&
           SelectFifoImageCount(FIFO_BASELINE_IMAGES, {2, 2}) == FIFO_CONTROL_IMAGES &&
           SelectFifoImageCount(FIFO_CONTROL_IMAGES, {FIFO_BASELINE_IMAGES, 0}) == FIFO_BASELINE_IMAGES;
}
} // namespace ludus::mobile
