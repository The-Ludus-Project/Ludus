#include "surface_replay.hpp"

#include "../session.hpp"

#include "fixture.hpp"
#include "surface_retirement.hpp"

#include <cstdio>

namespace ludus::mobile
{
namespace
{
using namespace graphics::rhi::mobile;

struct Lease
{
    uint64 Generation = 0;
    usize Slot = SurfaceRetirement::NO_SLOT;
    unsigned Releases = 0;
};

// Synthetic counterpart of the Galaxy M1 TERM_WINDOW-before-STOP, then
// INIT_WINDOW-before-focus sequence. M2 physical events must be verified on
// their own before they can serve as a captured input trace.
bool RunReplacement(bool shouldDelayCompletion) noexcept
{
    Session session;
    SurfaceRetirement retirement;
    session.Start(BootMode::Normal);
    Lease previous;
    previous.Generation = session.AttachSurface();
    previous.Slot = retirement.Attach(previous.Generation);
    session.SetState(State::Active);
    if (session.CanTick() == false || retirement.GetActive() != previous.Slot)
    {
        std::fputs("first presentation was not drawable\n", stderr);
        return false;
    }

    session.SetState(State::Inactive);
    if (session.RetireSurface(previous.Generation) == false ||
        retirement.Detach(previous.Generation) != previous.Slot || session.CanTick() == true ||
        retirement.GetActive() != SurfaceRetirement::NO_SLOT)
    {
        std::fputs("TERM_WINDOW left the old window drawable\n", stderr);
        return false;
    }
    session.SetState(State::Background);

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

    session.SetState(State::Inactive);
    Lease replacement;
    replacement.Generation = session.AttachSurface();
    replacement.Slot = retirement.Attach(replacement.Generation);
    session.SetState(State::Active);
    if (session.CanTick() == false || previous.Generation >= replacement.Generation ||
        replacement.Slot == SurfaceRetirement::NO_SLOT || retirement.GetActive() != replacement.Slot)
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
        retirement.GetActive() != replacement.Slot)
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
