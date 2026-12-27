#include "session.h"

#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::link_session;
using namespace ludus::foundation::logging;
inline constexpr LogCategory LOG_SESSION{"LinkSession"};
constexpr ludus::foundation::time::Duration FRAME_INTERVAL = ludus::foundation::time::Milliseconds(50);

void PrintDirection([[maybe_unused]] const char* profile,
                    [[maybe_unused]] const char* destination,
                    [[maybe_unused]] const Direction& direction) noexcept
{
    LUDUS_LOG_INFO(LOG_SESSION,
                   "{} to {} peer: {} delivered, {} lost, {} duplicated, {} refused, peak queue {}",
                   profile,
                   destination,
                   direction.Counters.Delivered,
                   direction.Counters.Dropped,
                   direction.Counters.Duplicated,
                   direction.Counters.RejectedFull,
                   direction.PeakPending);
}

bool RunProfile(const char* profile, const Links& links) noexcept
{
    Report report;
    if (RunSession(links, FRAME_INTERVAL, report) == false)
    {
        LUDUS_LOG_ERROR(
            LOG_SESSION,
            "{} stopped after {} ticks. Check the frame interval and link delays against the session duration.",
            profile,
            report.CompletedTicks);
        return false;
    }
    PrintDirection(profile, "first", report.ToFirst);
    PrintDirection(profile, "second", report.ToSecond);
    return true;
}
} // namespace

int main()
{
    LogConfig config{};
    config.EnableFile = false;
    LogSystem::Initialize(config);
    const bool isComplete = RunProfile("Control", {}) == true && RunProfile("Adverse", MakeAdverseLinks()) == true;
    LogSystem::Shutdown();
    return isComplete == true ? 0 : 1;
}
