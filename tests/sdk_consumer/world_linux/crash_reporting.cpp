#include "world_crash_reporting.h"

#include "internal/crash_diagnostics.h"
#include "signal_stack.h"

#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/time/time.hpp>

#include <base/files/file_path.h>
#include <client/annotation.h>
#include <client/crash_report_database.h>
#include <client/crashpad_client.h>
#include <client/prune_crash_reports.h>
#include <client/settings.h>

#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Thanks to the Chromium authors, Crashpad client/crashpad_client_linux.cc
// (StartHandler and InitializeSignalStackForThread). Healthy startup only.
// Crashpad owns the signal handler. Its C++ ABI stays inside this adapter.
namespace ludus::world_demo
{
namespace
{
namespace diagnostics = editor::crash_diagnostics;
using foundation::uint64;
using foundation::usize;

crashpad::CrashpadClient client;
diagnostics::LocatorBytes locatorBytes{};
crashpad::Annotation annotation(crashpad::Annotation::UserDefinedType(1),
                                diagnostics::LOCATOR_ANNOTATION_NAME.data(),
                                locatorBytes.GetData());

void PublishLocator() noexcept
{
    constexpr uint64 MICROSECONDS_PER_SECOND = 1000000;
    constexpr uint64 NANOSECONDS_PER_MICROSECOND = 1000;
    const foundation::diagnostics::FatalPacketStorage packet = foundation::diagnostics::GetFatalPacketStorage();
    const foundation::logging::BreadcrumbStorage breadcrumbs = foundation::logging::GetBreadcrumbStorage();
    diagnostics::Locator locator;
    locator.FatalPacketAddress = reinterpret_cast<foundation::uintptr>(packet.Address);
    locator.FatalPacketSize = packet.Size;
    locator.BreadcrumbAddress = reinterpret_cast<foundation::uintptr>(breadcrumbs.Address);
    locator.BreadcrumbSize = breadcrumbs.Size;
    timespec now{};
    locator.StartTicks = foundation::time::NowTicks();
    if (clock_gettime(CLOCK_REALTIME, &now) == 0)
    {
        locator.StartUnixMicroseconds = static_cast<uint64>(now.tv_sec) * MICROSECONDS_PER_SECOND +
                                        static_cast<uint64>(now.tv_nsec) / NANOSECONDS_PER_MICROSECOND;
    }
    locator.IsSourceModified = IS_SOURCE_MODIFIED;
    (void)locator.Component.TryAssign("world-demo");
    (void)locator.Revision.TryAssign(REVISION);
    (void)locator.Flavor.TryAssign(BUILD_FLAVOR);
    diagnostics::EncodeLocator(locator, locatorBytes);
    annotation.SetSize(static_cast<crashpad::Annotation::ValueSizeType>(diagnostics::LOCATOR_SIZE));
}

bool EnsurePrivateDirectory(const base::FilePath& path) noexcept
{
    if (mkdir(path.value().c_str(), S_IRWXU) != 0 && errno != EEXIST)
    {
        return false;
    }
    struct stat status{};
    return lstat(path.value().c_str(), &status) == 0 && S_ISDIR(status.st_mode) == true && status.st_uid == geteuid() &&
           (status.st_mode & (S_IRWXG | S_IRWXO | S_IRWXU)) == S_IRWXU;
}

bool HasSignalStack() noexcept
{
    stack_t stack{};
    return sigaltstack(nullptr, &stack) == 0 && (stack.ss_flags & SS_DISABLE) == 0 &&
           stack.ss_size >= WORLD_STACK_MINIMUM;
}

#if LUDUS_WORLD_CRASH_QUALIFICATION
bool IsValidPort(std::string_view port) noexcept
{
    constexpr usize MAX_PORT = 65535;
    constexpr usize RADIX = 10;
    usize value = 0;
    for (const char digit : port)
    {
        if (digit < '0' || digit > '9')
        {
            return false;
        }
        value = value * RADIX + static_cast<usize>(digit - '0');
        if (value > MAX_PORT)
        {
            return false;
        }
    }
    return value != 0;
}
#endif
} // namespace

bool StartWorldCrashReporting(bool canSubmit, editor::CrashPurpose purpose) noexcept
{
    foundation::StaticArray<char, PATH_MAX> executable{};
    const ssize_t length = readlink("/proc/self/exe", executable.GetData(), PATH_MAX);
    if (length <= 0 || length >= PATH_MAX)
    {
        return false;
    }
    const base::FilePath handler = base::FilePath(executable.GetData()).DirName().Append("ludus_crash_handler");
    if (access(handler.value().c_str(), X_OK) != 0)
    {
        return false;
    }
    std::string destination = DESTINATION;
    std::string endpoint = ENDPOINT;
#if LUDUS_WORLD_CRASH_QUALIFICATION
    const char* homeOrNull = std::getenv("LUDUS_WORLD_TEST_PROFILE");
    const char* portOrNull = std::getenv("LUDUS_WORLD_TEST_PORT");
    if (portOrNull != nullptr)
    {
        if (IsValidPort(portOrNull) == false || endpoint.empty() == false)
        {
            return false;
        }
        destination = std::string("loopback-") + portOrNull;
        endpoint = std::string("http://127.0.0.1:") + portOrNull + "/api/42/minidump/?sentry_key=test";
    }
#else
    const char* homeOrNull = std::getenv("HOME");
#endif
    if (homeOrNull == nullptr || homeOrNull[0] != '/' || (canSubmit == true && endpoint.empty() == true))
    {
        return false;
    }
    const base::FilePath root = base::FilePath(homeOrNull).Append(".ludus-world-crashes");
    const base::FilePath directory = root.Append(destination);
    const base::FilePath attachments = directory.Append(diagnostics::ATTACHMENT_DIRECTORY_NAME.data());
    if (EnsurePrivateDirectory(root) == false || EnsurePrivateDirectory(directory) == false ||
        EnsurePrivateDirectory(attachments) == false)
    {
        return false;
    }
    if (crashpad::CrashpadClient::InitializeSignalStackForThread() == false || HasSignalStack() == false)
    {
        LUDUS_LOG_TEXT(foundation::logging::LOG_CORE,
                       Error,
                       "Signal stack below 64 KiB. Rebuild with LUDUS_WORLD_DEFAULT_STACK_CONTROL=OFF.");
        return false;
    }
    // Keep a second launch from changing consent or replacing attachment files for the active player.
    const int lock = open(directory.value().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (lock < 0)
    {
        return false;
    }
    if (flock(lock, LOCK_EX | LOCK_NB) != 0)
    {
        close(lock);
        return false;
    }
    const std::unique_ptr<crashpad::CrashReportDatabase> database =
        crashpad::CrashReportDatabase::Initialize(directory);
    crashpad::Settings* settingsOrNull = database == nullptr ? nullptr : database->GetSettings();
    if (settingsOrNull == nullptr || settingsOrNull->SetUploadsPaused(true) == false ||
        settingsOrNull->SetUploadsEnabled(canSubmit) == false ||
        (canSubmit == true && settingsOrNull->SetUploadsPaused(false) == false))
    {
        close(lock);
        return false;
    }
    // The periodic handler first prunes after ten minutes. Short sessions need the same policy.
    crashpad::PruneCrashReportDatabase(database.get(), crashpad::PruneCondition::GetDefault().get());
    // The report database now owns the attachments. Discard the previous staging copies.
    (void)unlink(attachments.Append(diagnostics::MANIFEST_FILE_NAME.data()).value().c_str());
    (void)unlink(attachments.Append(diagnostics::SENTRY_EVENT_FILE_NAME.data()).value().c_str());
    PublishLocator();
    std::string event = EVENT;
    if (purpose == editor::CrashPurpose::Qualification)
    {
        constexpr std::string_view LAB = R"("environment":"lab","tags":{)";
        const usize position = event.find(LAB);
        if (position == std::string::npos)
        {
            close(lock);
            return false;
        }
        event.replace(
            position,
            LAB.size(),
            R"("environment":"qualification","fingerprint":["{{ default }}","ludus-qualification"],"tags":{"crash_kind":"qualification",)");
    }
    const std::map<std::string, std::string> annotations{{"sentry", event}};
    const std::vector<std::string> arguments{
        "--no-identify-client-via-url",
        "--no-rate-limit",
        "--attachment=" + attachments.Append(diagnostics::MANIFEST_FILE_NAME.data()).value(),
        "--attachment=" + attachments.Append(diagnostics::SENTRY_EVENT_FILE_NAME.data()).value(),
    };
    // No URL means no upload thread, even if the last run had permission.
    if (client.StartHandler(handler,
                            directory,
                            base::FilePath(),
                            canSubmit == true ? endpoint : "",
                            "",
                            annotations,
                            arguments,
                            false,
                            false) == false)
    {
        close(lock);
        return false;
    }
    // Retain the directory lock until process exit, including static destruction.
    return true;
}

#if LUDUS_WORLD_CRASH_QUALIFICATION
namespace
{
LUDUS_NOINLINE void TriggerFault(bool shouldAssert) noexcept
{
    LUDUS_LOG_TEXT(foundation::logging::LOG_CORE, Error, "World demo controlled crash");
    if (shouldAssert == true)
    {
        LUDUS_REQUIRE(false, "World demo qualification");
    }
    volatile foundation::uintptr address = 0;
    *reinterpret_cast<volatile foundation::uint32*>(address) = 1;
}

[[clang::disable_tail_calls]] LUDUS_NOINLINE void CallFault(bool shouldAssert) noexcept
{
    TriggerFault(shouldAssert);
}

[[clang::disable_tail_calls]] LUDUS_NOINLINE void EnterFault(bool shouldAssert) noexcept
{
    CallFault(shouldAssert);
}

[[clang::disable_tail_calls]] LUDUS_NOINLINE void RunFault(bool shouldAssert) noexcept
{
    EnterFault(shouldAssert);
}

void* RunWorker(void*) noexcept
{
    if (HasSignalStack() == true)
    {
        RunFault(false);
    }
    return nullptr;
}
} // namespace

[[clang::disable_tail_calls]] void TriggerWorldQualificationCrash() noexcept
{
    const char* kindOrNull = std::getenv("LUDUS_WORLD_TEST_FAULT");
    const std::string_view kind = kindOrNull == nullptr ? "assert" : kindOrNull;
    if (kind == "worker")
    {
        pthread_t thread{};
        if (pthread_create(&thread, nullptr, RunWorker, nullptr) == 0)
        {
            (void)pthread_join(thread, nullptr);
        }
    }
    else if (kind == "assert" || kind == "main")
    {
        RunFault(kind == "assert");
    }
}
#endif
} // namespace ludus::world_demo
