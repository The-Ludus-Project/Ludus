#include "internal/environment_plan.h"
#include "internal/kit_source.h"

#include <ludus/foundation/containers/sort.hpp>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
/// Read a generated file below the environment directory.
/// @param isOptional Whether a missing file is no finding; outBytes is then empty.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the root, then a name below it.
[[nodiscard]] bool ReadGeneratedFile(std::string_view projectRoot,
                                     std::string_view name,
                                     bool isOptional,
                                     content::Bytes& outBytes,
                                     FindingCollector& inoutFindings) noexcept
{
    foundation::String path;
    if (TryJoin(path, {ENVIRONMENT_DIRECTORY, "/", name}) == false)
    {
        inoutFindings.FailAllocation();
        return false;
    }
    const content::Status status =
        content::ReadFile(projectRoot, path.GetView(), MAX_ENVIRONMENT_SOURCE_BYTES, outBytes);
    if (status == content::Status::Ok || (status == content::Status::NotFound && isOptional == true))
    {
        return true;
    }
    inoutFindings.Reject(PackFindingCode::StorageFailure,
                         {path.GetView()},
                         {"Cannot read ", path.GetView(), "."},
                         {"Restore the folder from version control, or install the environment packs again."});
    return false;
}

[[nodiscard]] bool ReadInstalledFile(std::string_view projectRoot,
                                     std::string_view name,
                                     InstalledKit& inoutKit,
                                     FindingCollector& inoutFindings) noexcept
{
    content::Bytes bytes;
    if (ReadGeneratedFile(projectRoot, name, false, bytes, inoutFindings) == false)
    {
        return false;
    }
    PackFindings findings{};
    KitAssembly assembly{};
    const bool isKit = name == ENVIRONMENT_KIT_FILE;
    const PackStatus status = isKit == true ? TryReadConstructionKit(bytes.String(), inoutKit.Kit, findings)
                                            : TryReadKitAssembly(bytes.String(), assembly, findings);
    inoutFindings.Append(findings, name);
    if (status == PackStatus::AllocationFailed ||
        (status == PackStatus::Success && isKit == false && inoutKit.Assemblies.TryAdd(std::move(assembly)) == false))
    {
        inoutFindings.FailAllocation();
        return false;
    }
    return status == PackStatus::Success;
}
} // namespace

PackStatus ReadInstalledKit(std::string_view projectRoot, InstalledKit& outKit, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    if (projectRoot.empty() == true)
    {
        return PackStatus::InvalidArgument;
    }
    content::Bytes bytes;
    if (ReadGeneratedFile(projectRoot, ENVIRONMENT_LOCK_FILE, true, bytes, findings) == false)
    {
        return findings.GetStatus();
    }
    InstalledKit installed{};
    EnvironmentLock lock{};
    if (bytes.Data().empty() == false && ReadLock(bytes.String(), lock, findings) == false)
    {
        return findings.GetStatus();
    }
    for (const LockedFile& file : lock.Files)
    {
        const std::string_view name = file.Path.View();
        if (name == ENVIRONMENT_KIT_FILE || name.starts_with(ENVIRONMENT_ASSEMBLY_PREFIX) == true)
        {
            static_cast<void>(ReadInstalledFile(projectRoot, name, installed, findings));
        }
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        foundation::Sort(installed.Assemblies.GetData(),
                         installed.Assemblies.GetSize(),
                         [](const KitAssembly& left, const KitAssembly& right) noexcept {
                             return left.Id.GetView() < right.Id.GetView();
                         });
        outKit = std::move(installed);
    }
    return status;
}
} // namespace ludus::content::environment_pack
