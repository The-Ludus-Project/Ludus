#include "world_crash_reporting.h"

#include "internal/crash_capture.h"
#include "internal/crash_diagnostics.h"

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/time/time.hpp>

#import <Foundation/Foundation.h>

namespace ludus::world_demo
{
namespace
{
namespace diagnostics = editor::crash_diagnostics;

void MakeWorldLocator(diagnostics::LocatorBytes& outBytes) noexcept
{
    constexpr foundation::float64 MICROSECONDS_PER_SECOND = 1000000.0;
    const foundation::diagnostics::FatalPacketStorage packet = foundation::diagnostics::GetFatalPacketStorage();
    const foundation::logging::BreadcrumbStorage breadcrumbs = foundation::logging::GetBreadcrumbStorage();
    diagnostics::Locator locator;
    locator.FatalPacketAddress = reinterpret_cast<foundation::uintptr>(packet.Address);
    locator.FatalPacketSize = packet.Size;
    locator.BreadcrumbAddress = reinterpret_cast<foundation::uintptr>(breadcrumbs.Address);
    locator.BreadcrumbSize = breadcrumbs.Size;
    locator.StartTicks = foundation::time::NowTicks();
    locator.StartUnixMicroseconds =
        static_cast<foundation::uint64>(NSDate.date.timeIntervalSince1970 * MICROSECONDS_PER_SECOND);
    locator.IsSourceModified = IS_SOURCE_MODIFIED;
    (void)locator.Component.TryAssign("world-demo");
    (void)locator.Revision.TryAssign(REVISION);
    (void)locator.Flavor.TryAssign(BUILD_FLAVOR);
    diagnostics::EncodeLocator(locator, outBytes);
}
} // namespace

bool StartWorldCrashReporting(bool canSubmit, editor::CrashPurpose purpose) noexcept
{
    @autoreleasepool
    {
        NSFileManager* files = NSFileManager.defaultManager;
        NSString* handlerOrNull = [NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent
            stringByAppendingPathComponent:@"ludus_crash_handler"];
        if (handlerOrNull == nil || [files isExecutableFileAtPath:handlerOrNull] == NO)
        {
            return false;
        }
        NSString* endpoint = [NSString stringWithUTF8String:ENDPOINT];
        NSString* destination = [NSString stringWithUTF8String:DESTINATION];
        NSString* rootOrNull =
            [[files URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject.path
                stringByAppendingPathComponent:@"Ludus/WorldDemo/CrashReports"];
#if LUDUS_WORLD_CRASH_QUALIFICATION
        NSDictionary<NSString*, NSString*>* environment = NSProcessInfo.processInfo.environment;
        rootOrNull = environment[@"LUDUS_WORLD_TEST_PROFILE"];
        // Local test packages can only talk to loopback. A configured HTTPS build ignores this override.
        if (endpoint.length != 0 && environment[@"LUDUS_WORLD_TEST_PORT"] != nil)
        {
            return false;
        }
        if (endpoint.length == 0)
        {
            const NSInteger port = environment[@"LUDUS_WORLD_TEST_PORT"].integerValue;
            constexpr NSInteger MAX_PORT = 65535;
            if (port > 0 && port <= MAX_PORT)
            {
                endpoint = [NSString stringWithFormat:@"http://127.0.0.1:%ld/api/42/minidump/?sentry_key=test", port];
                destination = [NSString stringWithFormat:@"loopback-%ld", port];
            }
        }
#endif
        if (rootOrNull == nil || rootOrNull.isAbsolutePath == NO || (canSubmit == true && endpoint.length == 0))
        {
            return false;
        }
        NSString* database = [rootOrNull stringByAppendingPathComponent:destination];
        constexpr NSUInteger OWNER_ONLY = 0700;
        if ([files createDirectoryAtPath:database
                withIntermediateDirectories:YES
                                 attributes:@{
                                     NSFilePosixPermissions : @(OWNER_ONLY)
                                 }
                                      error:nullptr] == NO)
        {
            return false;
        }
        NSDictionary* attributesOrNull = [files attributesOfItemAtPath:database error:nullptr];
        if ([attributesOrNull.fileType isEqualToString:NSFileTypeDirectory] == NO ||
            attributesOrNull.filePosixPermissions != OWNER_ONLY)
        {
            return false;
        }
        diagnostics::LocatorBytes locator{};
        MakeWorldLocator(locator);
        return editor::StartCrashCapture(handlerOrNull.fileSystemRepresentation,
                                         database.fileSystemRepresentation,
                                         endpoint.UTF8String,
                                         EVENT,
                                         locator,
                                         canSubmit,
                                         purpose);
    }
}

#if LUDUS_WORLD_CRASH_QUALIFICATION
LUDUS_NOINLINE void TriggerWorldQualificationCrash() noexcept
{
    LUDUS_LOG_TEXT(foundation::logging::LOG_CORE, Error, "World demo controlled crash");
    LUDUS_REQUIRE(false, "World demo qualification");
}
#endif
} // namespace ludus::world_demo
