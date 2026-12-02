#include "../host_record.hpp"

#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/base/version.hpp>

#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <os/log.h>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
// The smoke fixture owns one bounded diagnostic file per launch. A run that
// exhausts the bound can still be inspected in Console. Never append across runs.
int gRecordFile = -1;
constexpr NSUInteger MAX_RECORD_BYTES = 65536;
NSUInteger gRemainingBytes = MAX_RECORD_BYTES;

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

void ReportShell() noexcept
{
    NSURL* documents =
        [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* record = [documents URLByAppendingPathComponent:@"ludus-m1.log"];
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
}
} // namespace ludus::mobile
