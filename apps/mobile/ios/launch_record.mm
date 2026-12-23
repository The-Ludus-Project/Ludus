#include "launch_record.h"

#include "../host_time.hpp"

#include <ludus/foundation/base/version.hpp>

#include <fcntl.h>
#include <os/log.h>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
// One bounded diagnostic file per launch. A run that exhausts the bound can still be inspected in Console. Never
// append across runs.
int gRecordFile = -1;
NSUInteger gRemainingBytes = 0;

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
} // namespace

void CloseLaunchRecord() noexcept
{
    if (gRecordFile >= 0)
    {
        close(gRecordFile);
        gRecordFile = -1;
    }
}

void OpenLaunchRecord(NSString* fileName, NSUInteger maximumBytes) noexcept
{
    CloseLaunchRecord();
    NSURL* documents =
        [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* record = [documents URLByAppendingPathComponent:fileName];
    gRecordFile =
        record == nil
            ? -1
            : open(record.fileSystemRepresentation, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    gRemainingBytes = maximumBytes;
}

void WriteLaunchRecord(NSString* line) noexcept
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
        CloseLaunchRecord();
        return;
    }
    gRemainingBytes -= bytes.length;
}

void WriteDeploymentLaunch() noexcept
{
    WriteLaunchRecord([NSString
        stringWithFormat:@"LudusDeploy event=launch pid=%d ms=%llu build=%@ launch=%@ revision=%s\n",
                         getpid(),
                         ReadWallMilliseconds(),
                         ReadDeploymentToken(NSBundle.mainBundle.infoDictionary[DEPLOYMENT_BUILD_KEY]),
                         ReadDeploymentToken(NSProcessInfo.processInfo.environment[DEPLOYMENT_LAUNCH_VARIABLE]),
                         foundation::git_revision().data()]);
}
} // namespace ludus::mobile
