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
// The STL types below are Crashpad's API, confined to this executable under ADR 0003's private Crashpad boundary.
#include "internal/crash_diagnostics.h"

#include <ludus/foundation/base/fatal_packet.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/breadcrumb_storage.hpp>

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
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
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

// The handler serves one exception at a time, so one set of buffers suffices.
ludus::foundation::StaticArray<uint8, ludus::foundation::diagnostics::FATAL_PACKET_SIZE> packetBytes{};
ludus::foundation::StaticArray<uint8, RING_BYTES> ringBytes{};
ludus::foundation::StaticArray<char, crash_diagnostics::MAX_MANIFEST_BYTES> manifestBytes{};
ludus::foundation::StaticArray<uint8, crash_diagnostics::MAX_EVENT_BYTES> eventBytes{};
crash_diagnostics::CrashEvidence evidence{};

std::string JoinPath(const std::string& directory, std::string_view name)
{
    return directory + "/" + std::string(name);
}

// Write through a temporary name and rename, so Crashpad never copies a partial attachment.
bool WriteAttachment(const std::string& path, const void* data, usize size) noexcept
{
    const std::string temporary = path + ".partial";
    const int file = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, OWNER_READ_WRITE);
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
            unlink(temporary.c_str());
            return false;
        }
        written += static_cast<usize>(count);
    }
    if (close(file) != 0 || rename(temporary.c_str(), path.c_str()) != 0)
    {
        unlink(temporary.c_str());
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

void Postprocess(const crashpad::ProcessSnapshot& snapshot, const std::string& directory)
{
    const std::string manifestPath = JoinPath(directory, crash_diagnostics::MANIFEST_FILE_NAME);
    const std::string eventPath = JoinPath(directory, crash_diagnostics::SENTRY_EVENT_FILE_NAME);
    // Never attach a previous crash's diagnostics to this report.
    unlink(manifestPath.c_str());
    unlink(eventPath.c_str());

    evidence = crash_diagnostics::CrashEvidence{};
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
        (void)WriteAttachment(manifestPath, manifestBytes.GetData(), manifestSize);
    }
    if (crash_diagnostics::WriteSentryEvent(evidence, eventBytes, eventSize) == true)
    {
        (void)WriteAttachment(eventPath, eventBytes.GetData(), eventSize);
    }
}

class CrashDiagnosticsSource final : public crashpad::UserStreamDataSource
{
public:
    explicit CrashDiagnosticsSource(std::string directory) : mDirectory(std::move(directory)) {}

    std::unique_ptr<crashpad::MinidumpUserExtensionStreamDataSource>
    ProduceStreamData(crashpad::ProcessSnapshot* processSnapshot) override
    {
        if (processSnapshot != nullptr && mDirectory.empty() == false)
        {
            Postprocess(*processSnapshot, mDirectory);
        }
        return nullptr; // The minidump itself is unchanged.
    }

private:
    std::string mDirectory;
};

// The attachment directory follows the --database option that Crashpad's client always passes.
std::string FindAttachmentDirectory(int argc, char* argv[])
{
    constexpr std::string_view OPTION = "--database";
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view argument(argv[i]);
        if (argument.starts_with(OPTION) == false)
        {
            continue;
        }
        const std::string_view rest = argument.substr(OPTION.size());
        if (rest.starts_with('=') == true)
        {
            return JoinPath(std::string(rest.substr(1)), crash_diagnostics::ATTACHMENT_DIRECTORY_NAME);
        }
        if (rest.empty() == true && i + 1 < argc)
        {
            return JoinPath(std::string(argv[i + 1]), crash_diagnostics::ATTACHMENT_DIRECTORY_NAME);
        }
    }
    return {};
}
} // namespace

int main(int argc, char* argv[])
{
    crashpad::UserStreamDataSources sources;
    sources.push_back(std::make_unique<CrashDiagnosticsSource>(FindAttachmentDirectory(argc, argv)));
    return crashpad::HandlerMain(argc, argv, &sources);
}
