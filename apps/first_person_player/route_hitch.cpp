#include "route_hitch.h"

#include <ludus/foundation/profiling/clock.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::first_person
{
namespace
{
using namespace foundation;

constexpr uint32 IDLE_FRAME = 3;
constexpr usize CAPTURE_CHUNKS = 8;
constexpr uint64 PRE_TRIGGER_FRAMES = 2;
constexpr uint64 POST_TRIGGER_FRAMES = 31;
constexpr time::Duration FRAME_BUDGET = time::Milliseconds(100);
constexpr time::Duration INJECTED_DELAY = time::Milliseconds(200);
} // namespace

bool ParseRouteHitchSite(std::string_view name, RouteHitchSite& outSite) noexcept
{
    if (name == "control")
    {
        outSite = RouteHitchSite::Control;
    }
    else if (name == "idle")
    {
        outSite = RouteHitchSite::Idle;
    }
    else if (name == "doorway")
    {
        outSite = RouteHitchSite::Doorway;
    }
    else
    {
        return false;
    }
    return true;
}

bool BeginRouteHitchCapture() noexcept
{
    profiling::RegisterThreadForTrace("Native World route");
    return profiling::BeginHitchCapture(
    {
        .MaxChunks = CAPTURE_CHUNKS,
        .FrameBudgetNanoseconds = FRAME_BUDGET.Nanoseconds,
        .PreTriggerFrames = PRE_TRIGGER_FRAMES,
        .PostTriggerFrames = POST_TRIGGER_FRAMES,
    });
}

RouteHitchTrial::RouteHitchTrial(RouteHitchSite site) noexcept : mSite(site) {}

void RouteHitchTrial::RecordProbe(uint32 frame, uint32 doorwayFrame) noexcept
{
    // A drawable retry can revisit the same fixture frame. Record its probe
    // and inject its delay only on the first attempt.
    const bool isIdleProbe = frame == IDLE_FRAME && mHasRecordedIdle == false;
    const bool isDoorwayProbe = frame == doorwayFrame && mHasRecordedDoorway == false;
    if (isIdleProbe == true)
    {
        LUDUS_PROFILE_MARK(HitchNativeRouteIdle);
        mHasRecordedIdle = true;
    }
    if (isDoorwayProbe == true)
    {
        LUDUS_PROFILE_MARK(HitchNativeRouteDoorwayInput);
        mHasRecordedDoorway = true;
    }
    if ((mSite == RouteHitchSite::Idle && isIdleProbe == true) ||
        (mSite == RouteHitchSite::Doorway && isDoorwayProbe == true))
    {
        LUDUS_PROFILE_SCOPE(HitchNativeRouteDelay);
        threading::SleepFor(INJECTED_DELAY);
    }
}

bool RecordRouteHitchBoundary(uint32 frame) noexcept
{
    // The route fixture numbers presented frames from zero. The recorder uses
    // positive boundary identifiers and its first boundary seeds the interval.
    const profiling::HitchFrameResult result =
        profiling::RecordHitchFrame(static_cast<uint64>(frame) + 1, profiling::NowTicks());
    return result == profiling::HitchFrameResult::Armed || result == profiling::HitchFrameResult::Triggered;
}

bool FinishRouteHitchCapture(bool didComplete, std::string_view path) noexcept
{
    profiling::EndCapture();
    return didComplete == true && profiling::ExportPerfettoTrace(path);
}
} // namespace ludus::first_person
