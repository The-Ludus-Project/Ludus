#include "../host_record.hpp"

#include "launch_record.h"

#if LUDUS_MOBILE_PLAYABLE
#    include "../play_session.hpp"
#endif

#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/base/version.hpp>

#import <Foundation/Foundation.h>
#include <string_view>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
#if LUDUS_MOBILE_PLAYABLE
constexpr NSUInteger MAX_RECORD_BYTES = 64UL * 1024 * 1024;
NSString* const RECORD_NAME = @"ludus-m3.log";
#else
constexpr NSUInteger MAX_RECORD_BYTES = 65536;
NSString* const RECORD_NAME = @"ludus-m1.log";
#endif
} // namespace

void ReportEvent(const Event& event) noexcept
{
    WriteLaunchRecord([NSString
        stringWithFormat:@"LudusM1 event=%s pid=%d ms=%llu seq=%llu generation=%llu ticks=%llu target=%s build=%s\n",
                         event.Name,
                         getpid(),
                         ReadWallMilliseconds(),
                         event.AtEvent.Sequence,
                         event.AtEvent.Generation,
                         event.AtEvent.Ticks,
                         foundation::TargetOsName(foundation::kTarget.Os),
                         foundation::git_revision().data()]);
    if (event.AtEvent.Application == State::Terminating)
    {
        CloseLaunchRecord();
    }
}

void WriteGraphicsRecord(const graphics::rhi::mobile::GraphicsEvent& event, uint64 host) noexcept
{
    const std::string_view name{event.Name};
    if (name == "gpu" || name == "cpu" || name == "display")
    {
        WriteLaunchRecord([NSString stringWithFormat:@"M5 %s %llu %llu %llu %llu %llu %llu\n",
                                                     event.Name,
                                                     event.Window,
                                                     event.Swapchain,
                                                     event.First,
                                                     event.Second,
                                                     event.Third,
                                                     event.Fourth]);
        return;
    }
    WriteLaunchRecord(
        [NSString stringWithFormat:@"LudusM2 event=%s pid=%d ms=%llu host=%llu window=%llu swapchain=%llu first=%llu "
                                   @"second=%llu third=%llu fourth=%llu status=%d build=%s detail=%s\n",
                                   event.Name,
                                   getpid(),
                                   ReadWallMilliseconds(),
                                   host,
                                   event.Window,
                                   event.Swapchain,
                                   event.First,
                                   event.Second,
                                   event.Third,
                                   event.Fourth,
                                   event.Status,
                                   foundation::git_revision().data(),
                                   event.Detail]);
}

#if LUDUS_MOBILE_PLAYABLE
void WritePlayRecord(const PlayRecord& record) noexcept
{
    WriteLaunchRecord([NSString stringWithFormat:@"LudusM3 event=%s pid=%d generation=%llu step=%llu contact=%llu "
                                                 @"value=%llu timeNs=%llu x=%.2f y=%.2f scale=%.3f detail=%u\n",
                                                 record.Name,
                                                 getpid(),
                                                 record.Generation,
                                                 record.Step,
                                                 record.Contact,
                                                 record.Value,
                                                 record.TimeNanoseconds,
                                                 static_cast<foundation::float64>(record.PositionPixel.X),
                                                 static_cast<foundation::float64>(record.PositionPixel.Y),
                                                 static_cast<foundation::float64>(record.Scale),
                                                 record.Detail]);
}
#endif

void ReportShell() noexcept
{
    OpenLaunchRecord(RECORD_NAME, MAX_RECORD_BYTES);
    ReportEvent({"shell", {}});
    WriteDeploymentLaunch();
}
} // namespace ludus::mobile
