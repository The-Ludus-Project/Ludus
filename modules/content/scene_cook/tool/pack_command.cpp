#include "pack_command.h"
#include "biome_command_io.h"
#include "tool_output.h"

#include <ludus/content/environment_pack/environment_install.h>
#include <ludus/content/environment_pack/environment_pack.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::core::uint8;
using foundation::core::usize;
namespace environment_pack = content::environment_pack;

/// Parsed `pack` command line.
struct PackArguments final
{
    std::string_view Command;
    std::string_view Project;
    Array<std::string_view> Libraries;
};

[[nodiscard]] bool TryParseArguments(int argc, char** argv, PackArguments& outArguments) noexcept
{
    constexpr int COMMAND_INDEX = 2;
    if (argc <= COMMAND_INDEX)
    {
        return false;
    }
    outArguments.Command = argv[COMMAND_INDEX];
    const bool isCheck = outArguments.Command == "check";
    if (isCheck == false && outArguments.Command != "resolve" && outArguments.Command != "install")
    {
        return false;
    }
    for (int i = COMMAND_INDEX + 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        if (argument == "--library" && i + 1 < argc)
        {
            ++i;
            if (outArguments.Libraries.TryAdd(argv[i]) == false)
            {
                return false;
            }
        }
        else if (argument.starts_with("--") == true || isCheck == true || outArguments.Project.empty() == false)
        {
            return false;
        }
        else
        {
            outArguments.Project = argument;
        }
    }
    return outArguments.Libraries.IsEmpty() == false && isCheck == outArguments.Project.empty();
}

/// Print findings as "pack: binding: message" with the repair on the next line; blocking ones on standard error.
void WriteFindings(const environment_pack::PackFindings& findings) noexcept
{
    for (const environment_pack::PackFinding& finding : findings.Items)
    {
        const int descriptor = finding.IsBlocking == true ? 2 : 1;
        WriteAll(descriptor, finding.IsBlocking == true ? "" : "warning: ");
        WriteAll(descriptor, finding.Pack.GetView());
        WriteAll(descriptor, finding.Pack.IsEmpty() == true ? "" : ": ");
        WriteAll(descriptor, finding.Binding.GetView());
        WriteAll(descriptor, ": ");
        WriteAll(descriptor, finding.Message.View());
        WriteAll(descriptor, "\n  repair: ");
        WriteAll(descriptor, finding.Repair.View());
        WriteAll(descriptor, "\n");
    }
    if (findings.OmittedCount > 0)
    {
        WriteAll(2, "and ");
        WriteUnsigned(2, findings.OmittedCount);
        WriteAll(2, " more findings\n");
    }
}

/// Print an operation's findings and return whether it succeeded.
[[nodiscard]] bool ReportStatus(environment_pack::PackStatus status,
                                const environment_pack::PackFindings& findings) noexcept
{
    WriteFindings(findings);
    if (status == environment_pack::PackStatus::AllocationFailed)
    {
        WriteAll(2, "pack: memory is unavailable\n");
    }
    else if (status == environment_pack::PackStatus::InvalidArgument)
    {
        WriteAll(2, "pack: too many libraries\n");
    }
    return status == environment_pack::PackStatus::Success;
}

void WritePackName(const environment_pack::PackIdentifier& id, const environment_pack::PackVersion& version) noexcept
{
    const environment_pack::PackVersionText text = environment_pack::FormatPackVersion(version);
    WriteAll(1, id.GetView());
    WriteAll(1, " ");
    WriteAll(1, text.GetView());
}

/// Resolve every pack alone, as a project that selects exactly its version would.
[[nodiscard]] int RunCheck(const environment_pack::EnvironmentPackLibrary& library) noexcept
{
    bool isOk = true;
    for (const environment_pack::EnvironmentPackEntry& entry : library.Packs)
    {
        for (const environment_pack::PackIdentifier& profile : entry.Manifest.Profiles)
        {
            environment_pack::EnvironmentProject project{};
            environment_pack::EnvironmentResolution resolution{};
            environment_pack::PackFindings findings{};
            project.Profile = profile;
            if (project.Packs.TryAdd({ .Id = entry.Manifest.Id, .Minimum = entry.Manifest.Version }) == false)
            {
                return EXIT_FAILED;
            }
            // The root is only read for project overrides, which this selection has none of.
            const environment_pack::PackStatus status =
                environment_pack::ResolveEnvironment(entry.Root.GetView(), project, library, resolution, findings);
            const bool isResolved = ReportStatus(status, findings);
            WritePackName(entry.Manifest.Id, entry.Manifest.Version);
            WriteAll(1, " ");
            WriteAll(1, profile.GetView());
            WriteAll(1, isResolved == true ? ": ok\n" : ": failed\n");
            isOk = isOk == true && isResolved == true;
        }
    }
    return isOk == true ? EXIT_OK : EXIT_FAILED;
}

[[nodiscard]] int RunProject(const PackArguments& arguments,
                             const environment_pack::EnvironmentPackLibrary& library) noexcept
{
    environment_pack::EnvironmentProjectSource source{};
    environment_pack::PackFindings findings{};
    if (ReportStatus(environment_pack::ReadEnvironmentProjectSource(arguments.Project, source, findings), findings) ==
        false)
    {
        return EXIT_FAILED;
    }
    if (source.HasFile == false)
    {
        WriteAll(2, environment_pack::ENVIRONMENT_PROJECT_FILE);
        WriteAll(2, ": the project selects no environment packs\n  repair: select packs in the Editor with Tools > ");
        WriteAll(2, "Environment Packs, or add the file.\n");
        return EXIT_FAILED;
    }
    environment_pack::EnvironmentResolution resolution{};
    if (ReportStatus(
            environment_pack::ResolveEnvironment(arguments.Project, source.Project, library, resolution, findings),
            findings) == false)
    {
        return EXIT_FAILED;
    }
    const environment_pack::EnvironmentInstallMode mode = arguments.Command == "install"
                                                              ? environment_pack::EnvironmentInstallMode::Publish
                                                              : environment_pack::EnvironmentInstallMode::Check;
    if (ReportStatus(environment_pack::InstallEnvironment(arguments.Project, resolution, nullptr, mode, findings),
                     findings) == false)
    {
        return EXIT_FAILED;
    }
    for (const environment_pack::ResolvedEnvironmentPack& pack : resolution.Packs)
    {
        WritePackName(pack.Id, pack.Version);
        WriteAll(1, ": ");
        WriteUnsigned(1, pack.Resources.GetSize());
        WriteAll(1, " resources\n");
    }
    WriteAll(1, mode == environment_pack::EnvironmentInstallMode::Publish ? "installed, lock " : "resolved, lock ");
    WriteHexadecimal(1, resolution.LockDigest.Data);
    WriteAll(1, "\n");
    return EXIT_OK;
}
} // namespace

int RunPack(int argc, char** argv) noexcept
{
    PackArguments arguments{};
    if (TryParseArguments(argc, argv, arguments) == false)
    {
        return EXIT_USAGE;
    }
    environment_pack::EnvironmentPackLibrary library{};
    environment_pack::PackFindings findings{};
    if (ReportStatus(environment_pack::LoadEnvironmentPackLibrary(arguments.Libraries.AsView(), library, findings),
                     findings) == false)
    {
        return EXIT_FAILED;
    }
    return arguments.Command == "check" ? RunCheck(library) : RunProject(arguments, library);
}
} // namespace ludus::tools::cook
