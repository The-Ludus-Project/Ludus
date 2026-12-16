#include "../host_record.hpp"

#if LUDUS_MOBILE_PLAYABLE
#    include "../play_session.hpp"
#endif

#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/base/version.hpp>

#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <os/log.h>
#include <string_view>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
// The smoke fixture owns one bounded diagnostic file per launch. A run that
// exhausts the bound can still be inspected in Console. Never append across runs.
int gRecordFile = -1;
#if LUDUS_MOBILE_PLAYABLE
constexpr NSUInteger MAX_RECORD_BYTES = 64UL * 1024 * 1024;
NSString* const RECORD_NAME = @"ludus-m3.log";
#else
constexpr NSUInteger MAX_RECORD_BYTES = 65536;
NSString* const RECORD_NAME = @"ludus-m1.log";
#endif
NSUInteger gRemainingBytes = MAX_RECORD_BYTES;

// Play on Device correlation (scripts/python/mobile_deploy.py): the deployment job
// stamps the staged bundle with a build digest and passes a per-launch nonce.
// Both are lowercase hexadecimal; anything else is recorded as "none".
NSString* const DEPLOYMENT_BUILD_KEY = @"LudusDeploymentBuild";
NSString* const DEPLOYMENT_LAUNCH_VARIABLE = @"LUDUS_DEPLOY_LAUNCH";
constexpr NSUInteger MAX_DEPLOYMENT_TOKEN_CHARACTERS = 64;

NSString* ReadDeploymentToken(id valueOrNull) noexcept
{
    if (valueOrNull == nil || [valueOrNull isKindOfClass:NSString.class] == NO)
    {
        return @"none";
    }
    NSString* value = (NSString*)valueOrNull;
    NSCharacterSet* hexadecimal = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"];
    if (value.length == 0 || value.length > MAX_DEPLOYMENT_TOKEN_CHARACTERS ||
        [value rangeOfCharacterFromSet:hexadecimal.invertedSet].location != NSNotFound)
    {
        return @"none";
    }
    return value;
}

void WriteRecord(NSString* line) noexcept
{
    os_log(OS_LOG_DEFAULT, "%{public}s", line.UTF8String);
    if (gRecordFile < 0)
    {
        return;
    }
    NSData* bytes = [line dataUsingEncoding:NSUTF8StringEncoding];
    if (bytes.length > gRemainingBytes ||
        write(gRecordFile, bytes.bytes, bytes.length) != static_cast<ssize_t>(bytes.length))
    {
        close(gRecordFile);
        gRecordFile = -1;
        return;
    }
    gRemainingBytes -= bytes.length;
}
} // namespace

void ReportEvent(const Event& event) noexcept
{
    WriteRecord([NSString
        stringWithFormat:@"LudusM1 event=%s pid=%d ms=%llu seq=%llu generation=%llu ticks=%llu target=%s build=%s\n",
                         event.Name,
                         getpid(),
                         ReadWallMilliseconds(),
                         event.AtEvent.Sequence,
                         event.AtEvent.Generation,
                         event.AtEvent.Ticks,
                         foundation::TargetOsName(foundation::kTarget.Os),
                         foundation::git_revision().data()]);
    if (event.AtEvent.Application == State::Terminating && gRecordFile >= 0)
    {
        close(gRecordFile);
        gRecordFile = -1;
    }
}

void WriteGraphicsRecord(const graphics::rhi::mobile::GraphicsEvent& event, uint64 host) noexcept
{
    const std::string_view name{event.Name};
    if (name == "gpu" || name == "cpu" || name == "display")
    {
        WriteRecord([NSString stringWithFormat:@"M5 %s %llu %llu %llu %llu %llu %llu\n",
                                               event.Name,
                                               event.Window,
                                               event.Swapchain,
                                               event.First,
                                               event.Second,
                                               event.Third,
                                               event.Fourth]);
        return;
    }
    WriteRecord(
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
    WriteRecord([NSString stringWithFormat:@"LudusM3 event=%s pid=%d generation=%llu step=%llu contact=%llu "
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
    NSURL* documents =
        [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* record = [documents URLByAppendingPathComponent:RECORD_NAME];
    if (gRecordFile >= 0)
    {
        close(gRecordFile);
    }
    gRecordFile =
        record == nil
            ? -1
            : open(record.fileSystemRepresentation, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    gRemainingBytes = MAX_RECORD_BYTES;
    ReportEvent({"shell", {}});
    WriteRecord([NSString
        stringWithFormat:@"LudusDeploy event=launch pid=%d ms=%llu build=%@ launch=%@ revision=%s\n",
                         getpid(),
                         ReadWallMilliseconds(),
                         ReadDeploymentToken(NSBundle.mainBundle.infoDictionary[DEPLOYMENT_BUILD_KEY]),
                         ReadDeploymentToken(NSProcessInfo.processInfo.environment[DEPLOYMENT_LAUNCH_VARIABLE]),
                         foundation::git_revision().data()]);
}
} // namespace ludus::mobile
