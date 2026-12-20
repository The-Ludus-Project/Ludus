#include "internal/crash_capture.h"

#include "internal/crash_diagnostics.h"

// Thanks to the Chromium authors, "Crashpad Overview Design", Overview/Registration/macOS:
// https://github.com/chromium/crashpad/blob/main/doc/overview_design.md . The Mach exception
// handler snapshots externally; this adapter never formats, symbolizes or uploads on a fault.
// The STL objects below are required by Crashpad's API, confined to healthy startup/database
// calls under ADR 0003's private Crashpad boundary. They do not enter engine headers.
#include <base/files/file_path.h>
#include <client/annotation.h>
#include <client/crash_report_database.h>
#include <client/crashpad_client.h>
#include <client/settings.h>

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#import <Foundation/Foundation.h>

namespace ludus::editor
{
namespace
{
crashpad::CrashpadClient crashClient;
bool hasStartedHandler = false;
// Process-lifetime locator bytes; the handler reads them from the suspended process at capture time.
crash_diagnostics::LocatorBytes locatorBytes{};
// Crashpad's Annotation takes a terminated name with static storage (an ABI array), so spell it as one here.
constexpr char LOCATOR_NAME[] = "ludus.crash-diagnostics";
static_assert(std::string_view(LOCATOR_NAME) == crash_diagnostics::LOCATOR_ANNOTATION_NAME);
constexpr crashpad::Annotation::Type LOCATOR_ANNOTATION_TYPE = crashpad::Annotation::UserDefinedType(1);
crashpad::Annotation locatorAnnotation(LOCATOR_ANNOTATION_TYPE, LOCATOR_NAME, locatorBytes.GetData());
static_assert(crash_diagnostics::LOCATOR_SIZE < crashpad::Annotation::kValueMaxSize);

// Keep the fallback annotation usable even when the handler cannot attach diagnostics.
bool SetQualificationAnnotation(const char* eventJson, std::string& outAnnotation) noexcept
{
    @autoreleasepool
    {
        NSData* data = [NSData dataWithBytes:eventJson length:std::strlen(eventJson)];
        NSMutableDictionary* eventOrNull = [NSJSONSerialization JSONObjectWithData:data
                                                                           options:NSJSONReadingMutableContainers
                                                                             error:nullptr];
        if ([eventOrNull isKindOfClass:NSMutableDictionary.class] == NO ||
            [eventOrNull[@"tags"] isKindOfClass:NSMutableDictionary.class] == NO)
        {
            return false;
        }
        eventOrNull[@"environment"] = @(crash_diagnostics::QUALIFICATION_ENVIRONMENT);
        eventOrNull[@"tags"][@"crash_kind"] = @(crash_diagnostics::QUALIFICATION_ENVIRONMENT);
        eventOrNull[@"fingerprint"] =
            @[ @(crash_diagnostics::DEFAULT_FINGERPRINT), @(crash_diagnostics::QUALIFICATION_FINGERPRINT) ];
        NSData* encodedOrNull = [NSJSONSerialization dataWithJSONObject:eventOrNull options:0 error:nullptr];
        if (encodedOrNull == nil || encodedOrNull.length > crash_diagnostics::MAX_EVENT_ANNOTATION_BYTES)
        {
            return false;
        }
        outAnnotation.assign(static_cast<const char*>(encodedOrNull.bytes), encodedOrNull.length);
        return true;
    }
}

void PublishLocator(foundation::BorrowedView<const foundation::uint8> locator) noexcept
{
    if (locator.IsValid() == false || locator.GetSize() != crash_diagnostics::LOCATOR_SIZE)
    {
        return;
    }
    for (foundation::usize i = 0; i < crash_diagnostics::LOCATOR_SIZE; ++i)
    {
        locatorBytes[i] = locator[i];
    }
    locatorAnnotation.SetSize(static_cast<crashpad::Annotation::ValueSizeType>(crash_diagnostics::LOCATOR_SIZE));
}

std::string MakeAttachmentArgument(const std::string& directory, std::string_view fileName)
{
    return "--attachment=" + directory + "/" + std::string(fileName);
}

// Create the attachment directory, or accept an existing one only when it is a real directory (not a symlink)
// owned by this user and closed to others. Anything else could redirect the handler's attachment writes.
bool PreparePrivateDirectory(const std::string& path) noexcept
{
    constexpr mode_t OWNER_ONLY_DIRECTORY = S_IRWXU;
    if (mkdir(path.c_str(), OWNER_ONLY_DIRECTORY) != 0 && errno != EEXIST)
    {
        return false;
    }
    struct stat status = {};
    return lstat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode) == true && status.st_uid == geteuid() &&
           (status.st_mode & (S_IRWXG | S_IRWXO)) == 0;
}

bool SetDatabasePermissions(crashpad::CrashReportDatabase& inoutDatabase, bool canUpload) noexcept
{
    // Pausing preserves the pending queue. SetUploadsEnabled(false) alone would mark
    // pending reports as skipped, losing automatic delivery after later consent.
    crashpad::Settings* settings = inoutDatabase.GetSettings();
    if (canUpload == false)
    {
        return settings->SetUploadsPaused(true) == true && settings->SetUploadsEnabled(false) == true;
    }
    return settings->SetUploadsEnabled(true) == true && settings->SetUploadsPaused(false) == true;
}
} // namespace

bool StartCrashCapture(const char* handlerPath,
                       const char* databasePath,
                       const char* uploadUrl,
                       const char* eventJson,
                       foundation::BorrowedView<const foundation::uint8> locator,
                       bool canUpload,
                       CrashPurpose purpose) noexcept
{
    if (handlerPath == nullptr || databasePath == nullptr || uploadUrl == nullptr || eventJson == nullptr)
    {
        return false;
    }
    PublishLocator(locator);
    const std::unique_ptr<crashpad::CrashReportDatabase> database =
        crashpad::CrashReportDatabase::Initialize(base::FilePath(databasePath));
    if (database == nullptr || SetDatabasePermissions(*database, canUpload) == false)
    {
        return false;
    }
    std::map<std::string, std::string> annotations;
    if (purpose == CrashPurpose::Qualification)
    {
        if (SetQualificationAnnotation(eventJson, annotations["sentry"]) == false)
        {
            return false;
        }
    }
    else
    {
        annotations.emplace("sentry", eventJson);
    }
    // Upstream's hourly throttle permanently skips other reports. Preserve distinct
    // failures and let the service's fixed quota govern admission.
    std::vector<std::string> arguments{"--no-identify-client-via-url", "--no-rate-limit"};
    // The bundled handler's postprocessor writes these files for each crash; Crashpad stores them with the report
    // and uploads them only under the same consent as the minidump. A missing file is skipped, never fatal.
    const std::string attachments =
        std::string(databasePath) + "/" + std::string(crash_diagnostics::ATTACHMENT_DIRECTORY_NAME);
    if (PreparePrivateDirectory(attachments) == true)
    {
        arguments.push_back(MakeAttachmentArgument(attachments, crash_diagnostics::MANIFEST_FILE_NAME));
        arguments.push_back(MakeAttachmentArgument(attachments, crash_diagnostics::SENTRY_EVENT_FILE_NAME));
    }
    hasStartedHandler = crashClient.StartHandler(base::FilePath(handlerPath),
                                                 base::FilePath(databasePath),
                                                 base::FilePath(),
                                                 uploadUrl,
                                                 "",
                                                 annotations,
                                                 arguments,
                                                 true,
                                                 false);
    return hasStartedHandler;
}

bool SetCrashUploadsEnabled(const char* databasePath, bool canUpload) noexcept
{
    if (databasePath == nullptr)
    {
        return false;
    }
    const std::unique_ptr<crashpad::CrashReportDatabase> database =
        crashpad::CrashReportDatabase::Initialize(base::FilePath(databasePath));
    if (database == nullptr || SetDatabasePermissions(*database, canUpload) == false)
    {
        return false;
    }
    if (canUpload == true && hasStartedHandler == true)
    {
        crashClient.RequestRetry();
    }
    return true;
}

bool ReadCrashReportCounts(const char* databasePath,
                           foundation::usize& outPending, // NOLINT(bugprone-easily-swappable-parameters)
                           foundation::usize& outUploaded) noexcept
{
    if (databasePath == nullptr)
    {
        return false;
    }
    const std::unique_ptr<crashpad::CrashReportDatabase> database =
        crashpad::CrashReportDatabase::Initialize(base::FilePath(databasePath));
    if (database == nullptr)
    {
        return false;
    }
    std::vector<crashpad::CrashReportDatabase::Report> pending;
    std::vector<crashpad::CrashReportDatabase::Report> completed;
    if (database->GetPendingReports(&pending) != crashpad::CrashReportDatabase::kNoError ||
        database->GetCompletedReports(&completed) != crashpad::CrashReportDatabase::kNoError)
    {
        return false;
    }
    foundation::usize uploaded = 0;
    for (const crashpad::CrashReportDatabase::Report& report : completed)
    {
        if (report.uploaded == true)
        {
            ++uploaded;
        }
    }
    outPending = pending.size();
    outUploaded = uploaded;
    return true;
}

bool ReadCrashExecutablePath(char* outPath, foundation::usize capacity) noexcept
{
    if (outPath == nullptr)
    {
        return false;
    }
    @autoreleasepool
    {
        const char* pathOrNull = [[[NSBundle mainBundle] executablePath] UTF8String];
        if (pathOrNull == nullptr)
        {
            return false;
        }
        const foundation::usize length = std::strlen(pathOrNull);
        if (length >= capacity)
        {
            return false;
        }
        std::memcpy(outPath, pathOrNull, length + 1);
        return true;
    }
}
} // namespace ludus::editor
