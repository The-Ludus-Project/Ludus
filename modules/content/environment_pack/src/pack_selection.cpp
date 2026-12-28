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
             EnvironmentVersionPreference preference,
             FindingCollector& inoutFindings) noexcept
        : mProject(project), mLibrary(library), mFindings(inoutFindings), mPreference(preference)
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
            if (isDemanded(id) == false || isSatisfying(entry) == false)
            {
                continue;
            }
            if (previousOrNull != nullptr && AreSameId(*previousOrNull, id) == true)
            {
                if (mPreference == EnvironmentVersionPreference::Newest)
                {
                    outSelection[outSelection.GetSize() - 1] = &entry;
                }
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
        for (const EnvironmentPackPin& pin : mProject.Pins)
        {
            if (AreSameId(pin.Id, entry.Manifest.Id) == true && pin.Version != entry.Manifest.Version)
            {
                return false;
            }
        }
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
        for (const EnvironmentPackPin& pin : mProject.Pins)
        {
            if (AreSameId(pin.Id, id) == true)
            {
                mFindings.Reject(PackFindingCode::VersionConflict,
                                 {"pins[", id, "]"},
                                 {"Pinned release ", FormatPackVersion(pin.Version), " is missing or incompatible."},
                                 {"Add its library or preview a pack upgrade."});
                return;
            }
        }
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
    EnvironmentVersionPreference mPreference;
    foundation::Array<Demand> mDemands;
};
} // namespace

bool SelectPacks(const EnvironmentProject& project,
                 const EnvironmentPackLibrary& library,
                 foundation::Array<const EnvironmentPackEntry*>& outSelection,
                 EnvironmentVersionPreference preference,
                 FindingCollector& inoutFindings) noexcept
{
    Selector selector(project, library, preference, inoutFindings);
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

PackStatus ReconcileEnvironmentPins(const EnvironmentPackLibrary& library,
                                    EnvironmentProject& inoutProject,
                                    PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    if (inoutProject.Pins.IsEmpty() == true)
    {
        return PackStatus::Success;
    }
    foundation::Array<const EnvironmentPackEntry*> selection;
    if (SelectPacks(inoutProject, library, selection, EnvironmentVersionPreference::Oldest, findings) == false)
    {
        return findings.GetStatus();
    }
    foundation::Array<EnvironmentPackPin> pins;
    for (const EnvironmentPackEntry* entry : selection)
    {
        EnvironmentPackPin pin{};
        for (const EnvironmentPackPin& previous : inoutProject.Pins)
        {
            if (AreSameId(previous.Id, entry->Manifest.Id) == true)
            {
                pin = previous;
                break;
            }
        }
        if (pin.Id.IsEmpty() == true)
        {
            PackContents contents{};
            if (LoadPackContents(*entry, contents, findings) == false)
            {
                return findings.GetStatus() == PackStatus::Success ? PackStatus::AllocationFailed
                                                                   : findings.GetStatus();
            }
            pin = { .Id = entry->Manifest.Id, .Version = entry->Manifest.Version, .PackDigest = contents.PackDigest };
        }
        if (pins.TryAdd(pin) == false)
        {
            return PackStatus::AllocationFailed;
        }
    }
    inoutProject.Pins.Swap(pins);
    return PackStatus::Success;
}

bool VerifyPins(const EnvironmentProject& project,
                const foundation::Array<PackContents>& packs,
                FindingCollector& inoutFindings) noexcept
{
    if (project.Pins.IsEmpty() == true)
    {
        return true;
    }
    inoutFindings.SetPack({});
    for (const PackContents& pack : packs)
    {
        bool hasMatch = false;
        for (const EnvironmentPackPin& pin : project.Pins)
        {
            if (AreSameId(pack.GetManifest().Id, pin.Id) == true)
            {
                hasMatch = pin.Version == pack.GetManifest().Version && pin.PackDigest == pack.PackDigest;
                break;
            }
        }
        if (hasMatch == false)
        {
            inoutFindings.Reject(PackFindingCode::VersionConflict,
                                 {"pins[", pack.GetManifest().Id, "]"},
                                 {"The selected release is unpinned or its contents changed."},
                                 {"Restore the original library or preview a pack upgrade."});
        }
    }
    if (packs.GetSize() != project.Pins.GetSize())
    {
        inoutFindings.Reject(PackFindingCode::VersionConflict,
                             {"pins"},
                             {"The pack selection no longer matches the preset."},
                             {"Restore the selection or preview a pack upgrade."});
    }
    return inoutFindings.IsOk();
}
} // namespace ludus::content::environment_pack
