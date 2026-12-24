#include <ludus/content/environment_pack/environment_install.h>

#include "internal/pack_json.h"

#include <ludus/foundation/containers/sort.hpp>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
[[nodiscard]] bool IsEntryLess(const EnvironmentPackEntry& left, const EnvironmentPackEntry& right) noexcept
{
    if (AreSameId(left.Manifest.Id, right.Manifest.Id) == false)
    {
        return left.Manifest.Id.GetView() < right.Manifest.Id.GetView();
    }
    return IsPackVersionLess(left.Manifest.Version, right.Manifest.Version);
}

/// Read one pack directory of a library and add it unless an equal entry exists.
void AddPack(std::string_view libraryRoot,
             std::string_view directory,
             foundation::Array<EnvironmentPackEntry>& inoutPacks,
             FindingCollector& inoutFindings) noexcept
{
    EnvironmentPackEntry entry;
    content::Bytes bytes;
    if (TryJoin(entry.Root, {libraryRoot, "/", directory}) == false)
    {
        inoutFindings.FailAllocation();
        return;
    }
    const content::Status status =
        content::ReadFile(entry.Root.GetView(), ENVIRONMENT_PACK_FILE, MAX_ENVIRONMENT_SOURCE_BYTES, bytes);
    if (status != content::Status::Ok)
    {
        inoutFindings.Reject(PackFindingCode::MissingReference,
                             {ENVIRONMENT_LIBRARY_FILE, ": packs[", directory, "]"},
                             {"Cannot read ", directory, "/", ENVIRONMENT_PACK_FILE, " in ", libraryRoot, "."},
                             {"Restore the pack directory, or remove it from ", ENVIRONMENT_LIBRARY_FILE, "."});
        return;
    }
    PackFindings manifestFindings{};
    const PackStatus manifestStatus = TryReadEnvironmentPack(bytes.String(), entry.Manifest, manifestFindings);
    inoutFindings.Append(manifestFindings, directory);
    if (manifestStatus != PackStatus::Success)
    {
        if (manifestStatus == PackStatus::AllocationFailed)
        {
            inoutFindings.FailAllocation();
        }
        return;
    }
    entry.ManifestDigest = content::Hash(bytes.Data());
    for (const EnvironmentPackEntry& other : inoutPacks)
    {
        if (AreSameId(other.Manifest.Id, entry.Manifest.Id) == false ||
            (other.Manifest.Version == entry.Manifest.Version) == false)
        {
            continue;
        }
        if ((other.ManifestDigest == entry.ManifestDigest) == false)
        {
            inoutFindings.SetPack(entry.Manifest.Id);
            inoutFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                 {"version"},
                                 {"Two different packs are version ",
                                  FormatPackVersion(entry.Manifest.Version),
                                  ": ",
                                  other.Root.GetView(),
                                  " and ",
                                  entry.Root.GetView(),
                                  "."},
                                 {"Give the changed pack a new version, or remove one copy."});
            inoutFindings.SetPack({});
        }
        return;
    }
    if (inoutPacks.GetSize() >= MAX_ENVIRONMENT_PACKS)
    {
        inoutFindings.Reject(PackFindingCode::InvalidValue,
                             {"packs"},
                             {"The libraries hold more than ", MAX_ENVIRONMENT_PACKS, " packs."},
                             {"Search fewer libraries."});
        return;
    }
    if (inoutPacks.TryAdd(std::move(entry)) == false)
    {
        inoutFindings.FailAllocation();
    }
}

void AddLibrary(std::string_view root,
                foundation::Array<EnvironmentPackEntry>& inoutPacks,
                FindingCollector& inoutFindings) noexcept
{
    content::Bytes bytes;
    if (content::ReadFile(root, ENVIRONMENT_LIBRARY_FILE, MAX_ENVIRONMENT_SOURCE_BYTES, bytes) != content::Status::Ok)
    {
        inoutFindings.Reject(PackFindingCode::MissingReference,
                             {ENVIRONMENT_LIBRARY_FILE},
                             {"Cannot read ", ENVIRONMENT_LIBRARY_FILE, " in ", root, "."},
                             {"Choose the folder that contains ", ENVIRONMENT_LIBRARY_FILE, "."});
        return;
    }
    PackFindings indexFindings{};
    FindingCollector index(indexFindings);
    SourceReader reader(index);
    parsing::JsonValue document;
    parsing::JsonValue packs;
    if (reader.ReadRoot(bytes.String(), ENVIRONMENT_PACK_SCHEMA_VERSION, document) == true &&
        reader.CheckMembers(document, {}, {"schema", "packs"}) == true &&
        reader.ReadArray(document, {}, "packs", true, MAX_ENVIRONMENT_PACKS, packs) == true)
    {
        for (usize i = 0; i < packs.Count(); ++i)
        {
            std::string_view directory;
            if (packs.At(i).String(directory) == false || content::ValidPath(directory) == false)
            {
                reader.Malformed({MakeElementPath("packs", i)},
                                 {"Expected a contained relative directory."},
                                 {"Write the pack's directory below the library with '/' separators."});
                continue;
            }
            AddPack(root, directory, inoutPacks, inoutFindings);
        }
    }
    inoutFindings.Append(indexFindings, ENVIRONMENT_LIBRARY_FILE);
    if (index.GetStatus() == PackStatus::AllocationFailed)
    {
        inoutFindings.FailAllocation();
    }
}
} // namespace

PackStatus LoadEnvironmentPackLibrary(foundation::BorrowedView<const std::string_view> libraryRoots,
                                      EnvironmentPackLibrary& outLibrary,
                                      PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    if (libraryRoots.IsValid() == false || libraryRoots.GetSize() > MAX_ENVIRONMENT_LIBRARIES)
    {
        return PackStatus::InvalidArgument;
    }
    foundation::Array<EnvironmentPackEntry> packs;
    for (const std::string_view root : libraryRoots)
    {
        AddLibrary(root, packs, findings);
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        foundation::Sort(packs.GetData(), packs.GetSize(), IsEntryLess);
        outLibrary.Packs.Swap(packs);
    }
    return status;
}
} // namespace ludus::content::environment_pack
