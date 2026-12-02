// Ludus crash handler: Crashpad's handler with a diagnostics postprocessor.
//
// Thanks to the Chromium authors, Crashpad handler/handler_main.h and handler/user_stream_data_source.h:
// https://chromium.googlesource.com/crashpad/crashpad/+/main/handler/ . Embedders pass user stream data sources
// to HandlerMain; each runs in the handler after the crashed process is suspended and snapshotted, before the
// minidump and its attachments are stored. This one reads the process's published locator, copies the fatal packet
// and breadcrumb ring out of the frozen snapshot, applies the crash_diagnostics allowlist, limits and redaction, and
// writes the attachment files that Crashpad then copies into the report. The failing process does none of this
// work. Any failure here removes the attachments and leaves the minidump unchanged.
//
// The std::vector and std::unique_ptr uses below are Crashpad's API types (the HandlerMain source list, snapshot
// results and the stream-source return value), confined to this executable under ADR 0003's private Crashpad
// boundary. Ludus-owned data, including file paths, uses Ludus types.
#include "internal/crash_diagnostics.h"

#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <fcntl.h>
#include <handler/handler_main.h>
#include <handler/user_stream_data_source.h>
#include <minidump/minidump_user_extension_stream_data_source.h>
#include <snapshot/annotation_snapshot.h>
#include <snapshot/module_snapshot.h>
#include <snapshot/process_snapshot.h>
#include <sys/stat.h>
#include <unistd.h>
#include <util/process/process_memory.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <memory>
#include <string_view>
#include <vector>

namespace
{
namespace crash_diagnostics = ludus::editor::crash_diagnostics;
using ludus::foundation::BorrowedView;
using ludus::foundation::uint16;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr usize RING_BYTES =
    ludus::foundation::logging::BREADCRUMB_SLOT_COUNT * ludus::foundation::logging::BREADCRUMB_SLOT_SIZE;
constexpr uint16 LOCATOR_ANNOTATION_TYPE = 0x8001u; // crashpad::Annotation::UserDefinedType(1)
constexpr mode_t OWNER_READ_WRITE = S_IRUSR | S_IWUSR;
constexpr usize MAX_PATH_BYTES = PATH_MAX;
constexpr std::string_view PARTIAL_SUFFIX = ".partial";
using PathText = ludus::foundation::StaticString<MAX_PATH_BYTES>;

// The handler serves one exception at a time, so one set of buffers suffices.
ludus::foundation::StaticArray<uint8, ludus::foundation::diagnostics::FATAL_PACKET_SIZE> packetBytes{};
ludus::foundation::StaticArray<uint8, RING_BYTES> ringBytes{};
ludus::foundation::StaticArray<char, crash_diagnostics::MAX_MANIFEST_BYTES> manifestBytes{};
ludus::foundation::StaticArray<uint8, crash_diagnostics::MAX_EVENT_BYTES> eventBytes{};
crash_diagnostics::CrashEvidence evidence{};
// `<database>/diagnostics`, or empty when the handler was started without a database.
PathText attachmentDirectory;
// Release, environment and tags from the `sentry` annotation the client passed to this handler.
crash_diagnostics::EventIdentity eventIdentity{};

// Join path pieces. Returns false, leaving outPath cleared, when the result does not fit.
bool JoinPath(std::string_view directory, std::string_view name, std::string_view suffix, PathText& outPath) noexcept
{
    outPath.Clear();
    const bool isJoined = outPath.TryAppend(directory) == ludus::foundation::StringStatus::Ok &&
                          outPath.TryAppend("/") == ludus::foundation::StringStatus::Ok &&
                          outPath.TryAppend(name) == ludus::foundation::StringStatus::Ok &&
                          outPath.TryAppend(suffix) == ludus::foundation::StringStatus::Ok;
    if (isJoined == false)
    {
        outPath.Clear();
    }
    return isJoined;
}

// Write through a temporary name and rename, so Crashpad never copies a partial attachment.
bool WriteAttachment(std::string_view name, const void* data, usize size) noexcept
{
    PathText path;
    PathText temporary;
    if (JoinPath(attachmentDirectory.GetView(), name, {}, path) == false ||
        JoinPath(attachmentDirectory.GetView(), name, PARTIAL_SUFFIX, temporary) == false)
    {
        return false;
    }
    const int file = open(temporary.GetData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, OWNER_READ_WRITE);
    if (file < 0)
    {
        return false;
    }
    const uint8* bytes = static_cast<const uint8*>(data);
    usize written = 0;
    while (written < size)
    {
        const ssize_t count = write(file, bytes + written, size - written);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            close(file);
            unlink(temporary.GetData());
            return false;
        }
        written += static_cast<usize>(count);
    }
    if (close(file) != 0 || rename(temporary.GetData(), path.GetData()) != 0)
    {
        unlink(temporary.GetData());
        return false;
    }
    return true;
}

bool FindLocator(const crashpad::ProcessSnapshot& snapshot, crash_diagnostics::Locator& outLocator)
{
    for (const crashpad::ModuleSnapshot* module : snapshot.Modules())
    {
        for (const crashpad::AnnotationSnapshot& annotation : module->AnnotationObjects())
        {
            if (annotation.type == LOCATOR_ANNOTATION_TYPE &&
                annotation.name == crash_diagnostics::LOCATOR_ANNOTATION_NAME)
            {
                return crash_diagnostics::DecodeLocator(
                    BorrowedView<const uint8>(annotation.value.data(), annotation.value.size()),
                    outLocator);
            }
        }
    }
    return false;
}

// Copy a published region from the suspended process. Returns an empty view when it cannot be read. A declared
// size other than the expected layout's is not read; the returned one-byte view makes the decoder report a layout
// mismatch instead of guessing.
template <usize Capacity>
BorrowedView<const uint8> ReadRegion(const crashpad::ProcessSnapshot& snapshot,
                                     ludus::foundation::uint64 address,
                                     ludus::foundation::uint64 size,
                                     ludus::foundation::StaticArray<uint8, Capacity>& outBytes)
{
    const crashpad::ProcessMemory* memoryOrNull = snapshot.Memory();
    if (memoryOrNull == nullptr || address == 0 || size == 0)
    {
        return {};
    }
    if (size != Capacity)
    {
        return {outBytes.GetData(), 1};
    }
    if (memoryOrNull->Read(address, Capacity, outBytes.GetData()) == false)
    {
        return {};
    }
    return {outBytes.GetData(), Capacity};
}

void RemoveAttachment(std::string_view name) noexcept
{
    PathText path;
    if (JoinPath(attachmentDirectory.GetView(), name, {}, path) == true)
    {
        unlink(path.GetData());
    }
}

void Postprocess(const crashpad::ProcessSnapshot& snapshot)
{
    // Never attach a previous crash's diagnostics to this report.
    RemoveAttachment(crash_diagnostics::MANIFEST_FILE_NAME);
    RemoveAttachment(crash_diagnostics::SENTRY_EVENT_FILE_NAME);

    evidence = crash_diagnostics::CrashEvidence{};
    evidence.Identity = eventIdentity;
    evidence.HasLocator = FindLocator(snapshot, evidence.ProcessLocator);
    BorrowedView<const uint8> packet;
    BorrowedView<const uint8> ring;
    if (evidence.HasLocator == true)
    {
        const crash_diagnostics::Locator& locator = evidence.ProcessLocator;
        packet = ReadRegion(snapshot, locator.FatalPacketAddress, locator.FatalPacketSize, packetBytes);
        ring = ReadRegion(snapshot, locator.BreadcrumbAddress, locator.BreadcrumbSize, ringBytes);
    }
    crash_diagnostics::DecodeFatalPacket(packet, evidence.Assertion);
    crash_diagnostics::DecodeBreadcrumbs(ring, evidence.Breadcrumbs);

    usize manifestSize = 0;
    usize eventSize = 0;
    if (crash_diagnostics::WriteManifest(evidence, manifestBytes, manifestSize) == true)
    {
        (void)WriteAttachment(crash_diagnostics::MANIFEST_FILE_NAME, manifestBytes.GetData(), manifestSize);
    }
    if (crash_diagnostics::WriteSentryEvent(evidence, eventBytes, eventSize) == true)
    {
        (void)WriteAttachment(crash_diagnostics::SENTRY_EVENT_FILE_NAME, eventBytes.GetData(), eventSize);
    }
}

// The client validated the directory at startup, but it may have been replaced since. Write only into a real
// directory (not a symlink) owned by this user and closed to others; anything else is left untouched.
bool IsPrivateDirectory(const PathText& path) noexcept
{
    struct stat status = {};
    return lstat(path.GetData(), &status) == 0 && S_ISDIR(status.st_mode) == true && status.st_uid == geteuid() &&
           (status.st_mode & (S_IRWXG | S_IRWXO)) == 0;
}

class CrashDiagnosticsSource final : public crashpad::UserStreamDataSource
{
public:
    std::unique_ptr<crashpad::MinidumpUserExtensionStreamDataSource>
    ProduceStreamData(crashpad::ProcessSnapshot* processSnapshot) override
    {
        if (processSnapshot != nullptr && attachmentDirectory.GetView().empty() == false &&
            IsPrivateDirectory(attachmentDirectory) == true)
        {
            Postprocess(*processSnapshot);
        }
        return nullptr; // The minidump itself is unchanged.
    }
};

// Read the value of `--<name>=<value>` or `--<name> <value>`. Returns an empty view when the option is absent.
std::string_view FindOption(int argc, char* argv[], std::string_view option, int& inoutIndex) noexcept
{
    for (; inoutIndex < argc; ++inoutIndex)
    {
        const std::string_view argument(argv[inoutIndex]);
        if (argument.starts_with(option) == false)
        {
            continue;
        }
        const std::string_view rest = argument.substr(option.size());
        if (rest.starts_with('=') == true)
        {
            ++inoutIndex;
            return rest.substr(1);
        }
        if (rest.empty() == true && inoutIndex + 1 < argc)
        {
            inoutIndex += 2;
            return argv[inoutIndex - 1];
        }
    }
    return {};
}

// The attachment directory follows the --database option that Crashpad's client always passes. An unusable value
// leaves outDirectory empty, which disables the postprocessor but not the handler.
void FindAttachmentDirectory(int argc, char* argv[], PathText& outDirectory) noexcept
{
    outDirectory.Clear();
    int index = 1;
    const std::string_view database = FindOption(argc, argv, "--database", index);
    if (database.empty() == false)
    {
        (void)JoinPath(database, crash_diagnostics::ATTACHMENT_DIRECTORY_NAME, {}, outDirectory);
    }
}

// Crashpad's client passes each process annotation as `--annotation=<key>=<value>`. Sentry reads the `sentry` one
// only when no `__sentry-event` attachment exists, so its identity is carried into that attachment. An absent or
// unusable annotation leaves outIdentity empty.
void FindEventIdentity(int argc, char* argv[], crash_diagnostics::EventIdentity& outIdentity) noexcept
{
    constexpr std::string_view KEY = "sentry=";
    outIdentity = crash_diagnostics::EventIdentity{};
    int index = 1;
    while (index < argc)
    {
        const std::string_view annotation = FindOption(argc, argv, "--annotation", index);
        if (annotation.starts_with(KEY) == true)
        {
            (void)crash_diagnostics::ParseEventIdentity(annotation.substr(KEY.size()), outIdentity);
            return;
        }
    }
}
} // namespace

int main(int argc, char* argv[])
{
    FindAttachmentDirectory(argc, argv, attachmentDirectory);
    FindEventIdentity(argc, argv, eventIdentity);
    crashpad::UserStreamDataSources sources;
    sources.push_back(std::make_unique<CrashDiagnosticsSource>());
    return crashpad::HandlerMain(argc, argv, &sources);
}
