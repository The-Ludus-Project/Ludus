#include "player_failure.h"

#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#import <AppKit/AppKit.h>

namespace ludus::first_person
{
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_FAILURE, "PackagedWorld");

/// World Release writes the project's name as the display name. Empty if it is absent.
[[nodiscard]] std::string_view GetApplicationName() noexcept
{
    NSString* nameOrNull = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleDisplayName"];
    const char* bytesOrNull = [nameOrNull isKindOfClass:[NSString class]] == YES ? nameOrNull.UTF8String : nullptr;
    return bytesOrNull != nullptr ? std::string_view{bytesOrNull} : std::string_view{};
}

void ShowFailure(const FailureMessage& message) noexcept
{
    NSApplication* application = [NSApplication sharedApplication];
    // The game's delegate turns Quit into closing its windows. None are left, so let macOS quit the app.
    application.delegate = nil;
    // A World that fails before its window opens has not finished launching, and its Dock icon would keep bouncing.
    if (NSRunningApplication.currentApplication.finishedLaunching == NO)
    {
        [application finishLaunching];
    }
    NSString* titleOrNull = [NSString stringWithUTF8String:message.Title.GetData()];
    NSString* adviceOrNull = [NSString stringWithUTF8String:message.Advice.GetData()];
    NSAlert* alertOrNull = [[NSAlert alloc] init];
    if (titleOrNull == nil || adviceOrNull == nil || alertOrNull == nil)
    {
        return;
    }
    alertOrNull.alertStyle = NSAlertStyleCritical;
    alertOrNull.messageText = titleOrNull;
    alertOrNull.informativeText = adviceOrNull;
    [alertOrNull addButtonWithTitle:@"Quit"];
    [application activate];
    [alertOrNull runModal];
}
} // namespace

void ReportPackagedFailure(const PlayerRun& run, PlayerFailure failure) noexcept
{
    if (IsPackagedFailure(run) == false)
    {
        return;
    }
    @autoreleasepool
    {
        FailureMessage message;
        if (TryFormatFailure(failure, GetApplicationName(), message) == false)
        {
            return;
        }
        LUDUS_LOG_ERROR(LOG_FAILURE, "{} {}", message.Title.GetView(), message.Advice.GetView());
        static_cast<void>(foundation::logging::LogSystem::Flush());
        if (ShouldShowFailure(run) == true)
        {
            ShowFailure(message);
        }
    }
}
} // namespace ludus::first_person
