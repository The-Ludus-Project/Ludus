#include "internal/pack_contents.h"

namespace ludus::content::environment_pack
{
namespace
{
/// Selection passes before unsettled requirements are reported; each pass settles one more level of dependencies.
constexpr usize MAX_SELECTION_PASSES = 64;
constexpr std::string_view PROJECT_NAME = "the project";

/// One requirement and who states it.
struct Demand final
{
    PackRequirement Requirement{};
    PackIdentifier Requirer{}; ///< Empty for the project.
    PackVersion RequirerVersion{};
};

[[nodiscard]] std::string_view GetRequirerName(const Demand& demand) noexcept
{
    return demand.Requirer.IsEmpty() == true ? PROJECT_NAME : demand.Requirer.GetView();
}

[[nodiscard]] PackBindingPath MakeDemandPath(const Demand& demand) noexcept
{
    PackBindingPath path{};
    AssignParts(path, {demand.Requirer.IsEmpty() == true ? "packs[" : "dependencies[", demand.Requirement.Id, "]"});
    return path;
}

class Selector final
{
public:
    Selector(const EnvironmentProject& project,
             const EnvironmentPackLibrary& library,
             FindingCollector& inoutFindings) noexcept
        : mProject(project), mLibrary(library), mFindings(inoutFindings)
    {
    }

    [[nodiscard]] bool Select(foundation::Array<const EnvironmentPackEntry*>& outSelection) noexcept
    {
        foundation::Array<const EnvironmentPackEntry*> selection;
        for (usize pass = 0; pass < MAX_SELECTION_PASSES; ++pass)
        {
            foundation::Array<const EnvironmentPackEntry*> next;
            if (collectDemands(selection) == false || selectVersions(next) == false)
            {
                return false;
            }
            if (selection == next)
            {
                outSelection.Swap(selection);
                return true;
            }
            selection.Swap(next);
        }
        mFindings.Reject(PackFindingCode::VersionConflict,
                         {"packs"},
                         {"The pack requirements do not settle on one set of versions."},
                         {"Require the exact pack versions you want in ", ENVIRONMENT_PROJECT_FILE, "."});
        return false;
    }

private:
    /// Requirements of the project and of the currently selected versions.
    [[nodiscard]] bool collectDemands(const foundation::Array<const EnvironmentPackEntry*>& selection) noexcept
    {
        mDemands.Clear();
        for (const PackRequirement& requirement : mProject.Packs)
        {
            if (mDemands.TryAdd({ .Requirement = requirement }) == false)
            {
                mFindings.FailAllocation();
                return false;
            }
        }
        for (const EnvironmentPackEntry* entry : selection)
        {
            for (const PackRequirement& requirement : entry->Manifest.Dependencies)
            {
                if (mDemands.TryAdd(
                {
                    .Requirement = requirement,
                    .Requirer = entry->Manifest.Id,
                    .RequirerVersion = entry->Manifest.Version,
                }) == false)
                {
                    mFindings.FailAllocation();
                    return false;
                }
            }
        }
        return true;
    }

    /// The library is ordered by ID and version, so the first satisfying entry is the oldest and the result is by ID.
    [[nodiscard]] bool selectVersions(foundation::Array<const EnvironmentPackEntry*>& outSelection) noexcept
    {
        const PackIdentifier* previousOrNull = nullptr;
        for (const EnvironmentPackEntry& entry : mLibrary.Packs)
        {
            const PackIdentifier& id = entry.Manifest.Id;
            if ((previousOrNull != nullptr && AreSameId(*previousOrNull, id) == true) || isDemanded(id) == false ||
                isSatisfying(entry) == false)
            {
                continue;
            }
            previousOrNull = &id;
            if (outSelection.TryAdd(&entry) == false)
            {
                mFindings.FailAllocation();
                return false;
            }
        }
        bool isOk = true;
        for (usize i = 0; i < mDemands.GetSize(); ++i)
        {
            if (isFirstDemand(i) == true && isSelected(outSelection, mDemands[i].Requirement.Id) == false)
            {
                reportUnsatisfied(mDemands[i]);
                isOk = false;
            }
        }
        return isOk;
    }

    [[nodiscard]] bool isDemanded(const PackIdentifier& id) const noexcept
    {
        for (const Demand& demand : mDemands)
        {
            if (AreSameId(demand.Requirement.Id, id) == true)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool isSatisfying(const EnvironmentPackEntry& entry) const noexcept
    {
        for (const Demand& demand : mDemands)
        {
            if (AreSameId(demand.Requirement.Id, entry.Manifest.Id) == true &&
                DoesPackVersionSatisfy(entry.Manifest.Version, demand.Requirement.Minimum) == false)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool isFirstDemand(usize index) const noexcept
    {
        for (usize i = 0; i < index; ++i)
        {
            if (AreSameId(mDemands[i].Requirement.Id, mDemands[index].Requirement.Id) == true)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static bool isSelected(const foundation::Array<const EnvironmentPackEntry*>& selection,
                                         const PackIdentifier& id) noexcept
    {
        for (const EnvironmentPackEntry* entry : selection)
        {
            if (AreSameId(entry->Manifest.Id, id) == true)
            {
                return true;
            }
        }
        return false;
    }

    /// Name the requirement no available version meets, and either the conflicting requirement or the versions found.
    void reportUnsatisfied(const Demand& first) noexcept
    {
        const PackIdentifier& id = first.Requirement.Id;
        const Demand* unmetOrNull = nullptr;
        usize availableCount = 0;
        PackVersionText available{};
        for (const EnvironmentPackEntry& entry : mLibrary.Packs)
        {
            if (AreSameId(entry.Manifest.Id, id) == true)
            {
                ++availableCount;
                available = FormatPackVersion(entry.Manifest.Version);
            }
        }
        for (const Demand& demand : mDemands)
        {
            bool isMet = false;
            for (const EnvironmentPackEntry& entry : mLibrary.Packs)
            {
                isMet = isMet == true ||
                        (AreSameId(entry.Manifest.Id, id) == true &&
                         DoesPackVersionSatisfy(entry.Manifest.Version, demand.Requirement.Minimum) == true);
            }
            if (AreSameId(demand.Requirement.Id, id) == true && isMet == false && unmetOrNull == nullptr)
            {
                unmetOrNull = &demand;
            }
        }
        if (unmetOrNull != nullptr)
        {
            const PackVersionText minimum = FormatPackVersion(unmetOrNull->Requirement.Minimum);
            mFindings.SetPack(unmetOrNull->Requirer);
            if (availableCount == 0)
            {
                mFindings.Reject(PackFindingCode::MissingPack,
                                 {MakeDemandPath(*unmetOrNull)},
                                 {"No library holds ", id, ", which ", GetRequirerName(*unmetOrNull), " requires."},
                                 {"Add ", id, " ", minimum, " or a later compatible version to a pack library."});
            }
            else
            {
                mFindings.Reject(PackFindingCode::VersionConflict,
                                 {MakeDemandPath(*unmetOrNull)},
                                 {GetRequirerName(*unmetOrNull),
                                  " requires ",
                                  id,
                                  " ",
                                  minimum,
                                  " or a later compatible version; the newest available is ",
                                  available,
                                  "."},
                                 {"Add a compatible ", id, " to a pack library, or require ", available, "."});
            }
        }
        else
        {
            reportDisagreement(first);
        }
        mFindings.SetPack({});
    }

    /// Two requirements that available versions meet separately but not together.
    void reportDisagreement(const Demand& first) noexcept
    {
        const Demand* newestOrNull = &first;
        const Demand* otherOrNull = &first;
        for (const Demand& demand : mDemands)
        {
            if (AreSameId(demand.Requirement.Id, first.Requirement.Id) == false)
            {
                continue;
            }
            if (IsPackVersionLess(newestOrNull->Requirement.Minimum, demand.Requirement.Minimum) == true)
            {
                newestOrNull = &demand;
            }
            if (IsPackVersionLess(demand.Requirement.Minimum, otherOrNull->Requirement.Minimum) == true)
            {
                otherOrNull = &demand;
            }
        }
        const PackVersionText newest = FormatPackVersion(newestOrNull->Requirement.Minimum);
        const PackVersionText other = FormatPackVersion(otherOrNull->Requirement.Minimum);
        mFindings.SetPack(otherOrNull->Requirer);
        mFindings.Reject(PackFindingCode::VersionConflict,
                         {MakeDemandPath(*otherOrNull)},
                         {GetRequirerName(*newestOrNull),
                          " requires ",
                          first.Requirement.Id,
                          " ",
                          newest,
                          ", but ",
                          GetRequirerName(*otherOrNull),
                          " requires ",
                          other,
                          "; no available version satisfies both."},
                         {"Use a version of ",
                          GetRequirerName(*otherOrNull),
                          " that accepts ",
                          first.Requirement.Id,
                          " ",
                          newest,
                          ", or select only one of them."});
    }

    const EnvironmentProject& mProject;
    const EnvironmentPackLibrary& mLibrary;
    FindingCollector& mFindings;
    foundation::Array<Demand> mDemands;
};
} // namespace

bool SelectPacks(const EnvironmentProject& project,
                 const EnvironmentPackLibrary& library,
                 foundation::Array<const EnvironmentPackEntry*>& outSelection,
                 FindingCollector& inoutFindings) noexcept
{
    Selector selector(project, library, inoutFindings);
    if (selector.Select(outSelection) == false)
    {
        return false;
    }
    bool isOk = true;
    for (const EnvironmentPackEntry* entry : outSelection)
    {
        bool isSupported = false;
        for (const PackIdentifier& profile : entry->Manifest.Profiles)
        {
            isSupported = isSupported == true || AreSameId(profile, project.Profile) == true;
        }
        if (isSupported == false)
        {
            inoutFindings.SetPack(entry->Manifest.Id);
            inoutFindings.Reject(PackFindingCode::UnsupportedProfile,
                                 {"profiles"},
                                 {entry->Manifest.Id,
                                  " ",
                                  FormatPackVersion(entry->Manifest.Version),
                                  " does not support the project's profile ",
                                  project.Profile,
                                  "; it supports ",
                                  entry->Manifest.Profiles[0],
                                  entry->Manifest.Profiles.GetSize() > 1 ? " and others." : "."},
                                 {"Set \"profile\" in ",
                                  ENVIRONMENT_PROJECT_FILE,
                                  " to a supported profile, or use a pack release that supports it."});
            inoutFindings.SetPack({});
            isOk = false;
        }
    }
    return isOk;
}
} // namespace ludus::content::environment_pack
