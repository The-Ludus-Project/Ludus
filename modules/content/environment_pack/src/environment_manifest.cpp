#include <ludus/content/environment_pack/environment_pack.h>

#include "internal/pack_json.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
using parsing::JsonArrayReader;
using parsing::JsonValue;

constexpr usize VERSION_FIELD_COUNT = 3;
constexpr uint64 VERSION_RADIX = 10;
constexpr uint64 MAX_VERSION_FIELD = 0xffffffffU;
constexpr std::string_view CLIMATE_SUFFIX = ".luwth";
constexpr std::string_view CLIMATE_COVER_PREFIX = "climate/";

/// Append an element, reporting an allocation failure.
template <typename ElementType>
[[nodiscard]] bool
TryAppend(foundation::Array<ElementType>& inoutItems, ElementType element, FindingCollector& inoutFindings) noexcept
{
    if (inoutItems.TryAdd(std::move(element)) == false)
    {
        inoutFindings.FailAllocation();
        return false;
    }
    return true;
}

/// Read each element of an array member through a callable that takes (element, path) and returns whether it is valid.
/// Every element is read, so one pass reports each problem.
template <typename ReadType>
[[nodiscard]] bool ReadElements(SourceReader& inoutReader,
                                JsonValue object,
                                std::string_view path,
                                const char* member,
                                bool isRequired,
                                usize maximum,
                                const ReadType& read) noexcept
{
    JsonValue array;
    if (inoutReader.ReadArray(object, path, member, isRequired, maximum, array) == false)
    {
        return false;
    }
    const PackBindingPath arrayPath = MakeMemberPath(path, member);
    JsonArrayReader elements(array);
    bool isOk = true;
    usize index = 0;
    for (JsonValue element = elements.ReadNext(); element.Valid() == true; element = elements.ReadNext())
    {
        const PackBindingPath elementPath = MakeElementPath(arrayPath.GetView(), index);
        isOk = read(element, elementPath.GetView()) == true && isOk == true;
        ++index;
    }
    return isOk;
}

template <typename ElementType, typename GetType>
void SortByIdentity(foundation::Array<ElementType>& inoutItems, const GetType& getIdentity) noexcept
{
    foundation::Sort(inoutItems.GetData(),
                     inoutItems.GetSize(),
                     [&](const ElementType& left, const ElementType& right) noexcept {
                         return getIdentity(left) < getIdentity(right);
                     });
}

/// Report the first two elements that share an identity.
template <typename ElementType, typename GetType>
[[nodiscard]] bool AreUnique(const foundation::Array<ElementType>& items,
                             std::string_view member,
                             const GetType& getIdentity,
                             FindingCollector& inoutFindings) noexcept
{
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        for (usize j = 0; j < i; ++j)
        {
            if (getIdentity(items[i]) == getIdentity(items[j]))
            {
                inoutFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                     {MakeElementPath(member, i)},
                                     {"'", getIdentity(items[i]), "' appears twice in '", member, "'."},
                                     {"Remove or rename one of the two entries."});
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ReadRequirements(SourceReader& inoutReader,
                                    JsonValue root,
                                    const char* member,
                                    foundation::Array<PackRequirement>& outRequirements) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackRequirement requirement{};
        return inoutReader.CheckMembers(element, path, {"id", "version"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", requirement.Id) == true &&
               inoutReader.ReadVersion(element, path, "version", requirement.Minimum) == true &&
               TryAppend(outRequirements, requirement, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, member, false, MAX_PACK_REQUIREMENTS, read) == true &&
           AreUnique(
               outRequirements,
               member,
               [](const PackRequirement& value) noexcept { return value.Id.GetView(); },
               findings) == true;
}

void ReadPreset(SourceReader& inoutReader, JsonValue root, EnvironmentProject& inoutProject) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto readPin = [&](JsonValue element, std::string_view path) noexcept {
        EnvironmentPackPin pin{};
        std::string_view digest;
        if (inoutReader.CheckMembers(element, path, {"id", "version", "sha256"}) == false ||
            inoutReader.ReadIdentifier(element, path, "id", pin.Id) == false ||
            inoutReader.ReadVersion(element, path, "version", pin.Version) == false ||
            inoutReader.ReadText(element, path, "sha256", true, digest) == false)
        {
            return false;
        }
        if (TryParseDigest(digest, pin.PackDigest) == false)
        {
            inoutReader.Malformed({path, ".sha256"},
                                  {"Invalid pack digest."},
                                  {"Save the preset again from its source project."});
            return false;
        }
        return TryAppend(inoutProject.Pins, pin, findings);
    };
    if (ReadElements(inoutReader, root, {}, "pins", false, MAX_ENVIRONMENT_PACKS, readPin) == true)
    {
        static_cast<void>(AreUnique(
            inoutProject.Pins,
            "pins",
            [](const EnvironmentPackPin& pin) noexcept { return pin.Id.GetView(); },
            findings));
    }
    std::string_view recipe;
    std::string_view palette;
    if (inoutReader.ReadText(root, {}, "recipe_source", false, recipe) == false ||
        inoutReader.ReadText(root, {}, "palette_source", false, palette) == false)
    {
        return;
    }
    const JsonValue seed = root.Get("seed");
    if ((recipe.empty() == false && seed.Integer(inoutProject.Seed) == false) ||
        (recipe.empty() == true && seed.Valid() == true))
    {
        inoutReader.Malformed({"seed"},
                              {"A recipe and its seed belong together."},
                              {"Supply recipe_source and an unsigned 64-bit seed, or remove both."});
    }
    if (inoutProject.RecipeSource.TryAssign(recipe) != foundation::StringStatus::Ok ||
        inoutProject.PaletteSource.TryAssign(palette) != foundation::StringStatus::Ok)
    {
        findings.FailAllocation();
    }
}

[[nodiscard]] bool
ReadClimates(SourceReader& inoutReader, JsonValue root, foundation::Array<PackClimate>& outClimates) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackClimate climate{};
        return inoutReader.CheckMembers(element, path, {"id", "path"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", climate.Id) == true &&
               inoutReader.ReadPath(element, path, "path", true, CLIMATE_SUFFIX, climate.Path) == true &&
               TryAppend(outClimates, climate, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "climates", false, MAX_PACK_CLIMATES, read) == true &&
           AreUnique(
               outClimates,
               "climates",
               [](const PackClimate& value) noexcept { return value.Id.GetView(); },
               findings) == true;
}

[[nodiscard]] bool ReadAudio(SourceReader& inoutReader, JsonValue root, foundation::Array<PackAudio>& outAudio) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackAudio audio{};
        return inoutReader.CheckMembers(element, path, {"id", "resource"}) == true &&
               inoutReader.ReadIdentifier(element, path, "id", audio.Id) == true &&
               inoutReader.ReadResource(element, path, "resource", audio.Resource) == true &&
               TryAppend(outAudio, audio, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "audio", false, MAX_PACK_AUDIO, read) == true &&
           AreUnique(
               outAudio,
               "audio",
               [](const PackAudio& value) noexcept { return value.Id.GetView(); },
               findings) == true;
}

/// Read an array of contained path strings with a required suffix.
[[nodiscard]] bool ReadFiles(SourceReader& inoutReader,
                             JsonValue root,
                             const char* member,
                             std::string_view suffix,
                             foundation::Array<content::ResourcePath>& outPaths) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        content::ResourcePath file{};
        std::string_view text;
        if (element.String(text) == false || content::ValidPath(text) == false || text.ends_with(suffix) == false ||
            file.Set(text) == false)
        {
            inoutReader.Malformed({path},
                                  {"Expected a contained relative path ending in ", suffix, "."},
                                  {"Write the file's path below the pack directory with '/' separators."});
            return false;
        }
        return TryAppend(outPaths, file, findings);
    };
    return ReadElements(inoutReader, root, {}, member, false, MAX_PACK_FILES, read) == true &&
           AreUnique(
               outPaths,
               member,
               [](const content::ResourcePath& value) noexcept { return value.View(); },
               findings) == true;
}

[[nodiscard]] bool
ReadProfiles(SourceReader& inoutReader, JsonValue root, foundation::Array<PackIdentifier>& outProfiles) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackIdentifier profile{};
        std::string_view text;
        if (element.String(text) == false || procedural::IsBiomeIdentifier(text) == false ||
            profile.TryAssign(text) != foundation::StringStatus::Ok)
        {
            inoutReader.Malformed({path},
                                  {"Expected a profile name."},
                                  {"Use a World budget profile such as ", DEFAULT_ENVIRONMENT_PROFILE, "."});
            return false;
        }
        return TryAppend(outProfiles, profile, findings);
    };
    return ReadElements(inoutReader, root, {}, "profiles", true, MAX_PACK_PROFILES, read) == true &&
           AreUnique(
               outProfiles,
               "profiles",
               [](const PackIdentifier& value) noexcept { return value.GetView(); },
               findings) == true;
}

[[nodiscard]] bool
ReadLodLevels(SourceReader& inoutReader, JsonValue element, std::string_view path, PackLodChain& inoutChain) noexcept
{
    float64 previous = 0;
    const auto read = [&](JsonValue level, std::string_view levelPath) noexcept {
        PackLodLevel value{};
        if (inoutReader.CheckMembers(level, levelPath, {"mesh", "distance_metres"}) == false ||
            inoutReader.ReadResource(level, levelPath, "mesh", value.Mesh) == false)
        {
            return false;
        }
        if (level.Get("distance_metres").Number(value.DistanceMetres) == false ||
            foundation::math::IsFinite(value.DistanceMetres) == false || value.DistanceMetres <= previous ||
            value.DistanceMetres > MAX_PACK_LOD_DISTANCE_METRES)
        {
            inoutReader.GetFindings().Reject(PackFindingCode::InvalidValue,
                                             {MakeMemberPath(levelPath, "distance_metres")},
                                             {"The switch distance does not increase, or exceeds 100000 m."},
                                             {"Give each coarser level a larger distance in metres."});
            return false;
        }
        previous = value.DistanceMetres;
        return inoutChain.Levels.TryAdd(value);
    };
    return ReadElements(inoutReader, element, path, "levels", true, MAX_PACK_LOD_LEVELS, read);
}

[[nodiscard]] bool
ReadLods(SourceReader& inoutReader, JsonValue root, foundation::Array<PackLodChain>& outLods) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackLodChain chain{};
        return inoutReader.CheckMembers(element, path, {"mesh", "levels"}) == true &&
               inoutReader.ReadResource(element, path, "mesh", chain.Mesh) == true &&
               ReadLodLevels(inoutReader, element, path, chain) == true &&
               TryAppend(outLods, std::move(chain), findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "lods", false, MAX_PACK_LOD_CHAINS, read) == true &&
           AreUnique(
               outLods,
               "lods",
               [](const PackLodChain& value) noexcept { return value.Mesh.View(); },
               findings) == true;
}

[[nodiscard]] bool
ReadMaterials(SourceReader& inoutReader, JsonValue root, foundation::Array<PackMeshMaterial>& outMaterials) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackMeshMaterial entry{};
        return inoutReader.CheckMembers(element, path, {"mesh", "material"}) == true &&
               inoutReader.ReadResource(element, path, "mesh", entry.Mesh) == true &&
               inoutReader.ReadResource(element, path, "material", entry.Material) == true &&
               TryAppend(outMaterials, entry, findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "materials", false, MAX_PACK_MATERIALS, read) == true &&
           AreUnique(
               outMaterials,
               "materials",
               [](const PackMeshMaterial& value) noexcept { return value.Mesh.View(); },
               findings) == true;
}

[[nodiscard]] bool IsCoverName(std::string_view text) noexcept
{
    return content::ValidId(text) == true ||
           (text.starts_with(CLIMATE_COVER_PREFIX) == true &&
            procedural::IsBiomeIdentifier(text.substr(CLIMATE_COVER_PREFIX.size())) == true);
}

[[nodiscard]] bool ReadRedistribution(SourceReader& inoutReader,
                                      JsonValue element,
                                      std::string_view path,
                                      PackRedistribution& outTerms) noexcept
{
    std::string_view name;
    if (inoutReader.ReadText(element, path, "redistribution", true, name) == false)
    {
        return false;
    }
    for (const PackRedistribution terms :
         {PackRedistribution::Permitted, PackRedistribution::WithNotice, PackRedistribution::Restricted})
    {
        if (GetPackRedistributionName(terms) == name)
        {
            outTerms = terms;
            return true;
        }
    }
    inoutReader.Malformed({MakeMemberPath(path, "redistribution")},
                          {"Unknown redistribution terms '", name, "'."},
                          {"Use permitted, with_notice or restricted, as the licence allows."});
    return false;
}

[[nodiscard]] bool
ReadCredit(SourceReader& inoutReader, JsonValue element, std::string_view path, PackCredit& outCredit) noexcept
{
    if (inoutReader.CheckMembers(
            element,
            path,
            {"id", "title", "attribution", "source", "license", "notice", "redistribution", "covers"}) == false ||
        inoutReader.ReadIdentifier(element, path, "id", outCredit.Id) == false ||
        inoutReader.ReadMessage(element, path, "title", true, outCredit.Title) == false ||
        inoutReader.ReadMessage(element, path, "attribution", true, outCredit.Attribution) == false ||
        inoutReader.ReadMessage(element, path, "source", true, outCredit.Source) == false ||
        inoutReader.ReadMessage(element, path, "license", true, outCredit.License) == false ||
        inoutReader.ReadPath(element, path, "notice", false, {}, outCredit.Notice) == false ||
        ReadRedistribution(inoutReader, element, path, outCredit.Redistribution) == false)
    {
        return false;
    }
    if (outCredit.Redistribution == PackRedistribution::WithNotice && outCredit.Notice.Length == 0)
    {
        inoutReader.Malformed({MakeMemberPath(path, "notice")},
                              {"Terms 'with_notice' need the notice text."},
                              {"Set 'notice' to the licence text file in the pack."});
        return false;
    }
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue cover, std::string_view coverPath) noexcept {
        std::string_view text;
        content::ResourceId asset{};
        if (cover.String(text) == false || IsCoverName(text) == false || asset.Set(text) == false)
        {
            inoutReader.Malformed({coverPath},
                                  {"Expected a resource ID or climate/<id>."},
                                  {"Copy the ID from the pack's catalog."});
            return false;
        }
        return TryAppend(outCredit.Covers, asset, findings);
    };
    return ReadElements(inoutReader, element, path, "covers", false, MAX_PACK_CREDIT_COVERS, read);
}

/// Exactly one credit covers everything unlisted, and no asset is listed twice.
[[nodiscard]] bool CheckCoverage(const foundation::Array<PackCredit>& credits, FindingCollector& inoutFindings) noexcept
{
    usize defaultCount = 0;
    foundation::Array<content::ResourceId> covers;
    for (const PackCredit& credit : credits)
    {
        defaultCount += credit.Covers.IsEmpty() == true ? 1 : 0;
        if (covers.TryAddRange(credit.Covers.AsView()) == false)
        {
            inoutFindings.FailAllocation();
            return false;
        }
    }
    SortByIdentity(covers, [](const content::ResourceId& value) noexcept { return value.View(); });
    for (usize i = 1; i < covers.GetSize(); ++i)
    {
        if (covers[i].View() == covers[i - 1].View())
        {
            inoutFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                 {"credits[].covers[", covers[i], "]"},
                                 {"More than one credit entry covers ", covers[i], "."},
                                 {"List the asset once, in the credit of its actual source."});
            return false;
        }
    }
    if (defaultCount != 1)
    {
        inoutFindings.Reject(PackFindingCode::InvalidValue,
                             {"credits"},
                             {"The pack has ", defaultCount, " credits without 'covers'; it needs exactly one."},
                             {"Omit 'covers' in the credit of the pack's own data; list the assets of the others."});
        return false;
    }
    return true;
}

[[nodiscard]] bool
ReadCredits(SourceReader& inoutReader, JsonValue root, foundation::Array<PackCredit>& outCredits) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](JsonValue element, std::string_view path) noexcept {
        PackCredit credit{};
        return ReadCredit(inoutReader, element, path, credit) == true &&
               TryAppend(outCredits, std::move(credit), findings) == true;
    };
    return ReadElements(inoutReader, root, {}, "credits", true, MAX_PACK_CREDITS, read) == true &&
           AreUnique(
               outCredits,
               "credits",
               [](const PackCredit& value) noexcept { return value.Id.GetView(); },
               findings) == true &&
           CheckCoverage(outCredits, findings) == true;
}

template <typename ElementType>
[[nodiscard]] bool TryCopy(const foundation::Array<ElementType>& source,
                           foundation::Array<ElementType>& outCopy) noexcept
{
    foundation::Array<ElementType> copy;
    if (copy.TryAddRange(source.AsView()) == false)
    {
        return false;
    }
    outCopy.Swap(copy);
    return true;
}
} // namespace

bool IsPackVersionLess(const PackVersion& left, const PackVersion& right) noexcept
{
    if (left.Major != right.Major)
    {
        return left.Major < right.Major;
    }
    return left.Minor != right.Minor ? left.Minor < right.Minor : left.Patch < right.Patch;
}

bool DoesPackVersionSatisfy(const PackVersion& available, const PackVersion& minimum) noexcept
{
    return available.Major == minimum.Major && (available.Major != 0 || available.Minor == minimum.Minor) &&
           IsPackVersionLess(available, minimum) == false;
}

bool TryParsePackVersion(std::string_view text, PackVersion& outVersion) noexcept
{
    foundation::StaticArray<uint32, VERSION_FIELD_COUNT> fields{};
    usize at = 0;
    for (usize field = 0; field < VERSION_FIELD_COUNT; ++field)
    {
        const usize start = at;
        uint64 value = 0;
        while (at < text.size() && text[at] >= '0' && text[at] <= '9' && value <= MAX_VERSION_FIELD)
        {
            value = value * VERSION_RADIX + static_cast<uint64>(text[at] - '0');
            ++at;
        }
        const usize length = at - start;
        const bool isLast = field + 1 == VERSION_FIELD_COUNT;
        const bool isTerminated = isLast == true ? at == text.size() : at < text.size() && text[at] == '.';
        if (length == 0 || value > MAX_VERSION_FIELD || (length > 1 && text[start] == '0') || isTerminated == false)
        {
            return false;
        }
        fields[field] = static_cast<uint32>(value);
        ++at;
    }
    outVersion = { .Major = fields[0], .Minor = fields[1], .Patch = fields[2] };
    return true;
}

PackVersionText FormatPackVersion(const PackVersion& version) noexcept
{
    PackVersionText text{};
    for (const TextPart& part :
         {TextPart(version.Major), TextPart("."), TextPart(version.Minor), TextPart("."), TextPart(version.Patch)})
    {
        // The capacity holds three uint32 fields and two dots.
        const foundation::StringStatus status = text.TryAppend(part.GetText());
        static_cast<void>(status);
    }
    return text;
}

PackStatus
TryReadEnvironmentPack(std::string_view text, EnvironmentPackManifest& outManifest, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    SourceReader reader(findings);
    EnvironmentPackManifest manifest{};
    JsonValue root;
    if (reader.ReadRoot(text, ENVIRONMENT_PACK_SCHEMA_VERSION, root) == true &&
        reader.CheckMembers(root,
                            {},
                            {"schema",
                             "id",
                             "version",
                             "name",
                             "profiles",
                             "dependencies",
                             "definitions",
                             "recipes",
                             "palette",
                             "lods",
                             "materials",
                             "climates",
                             "audio",
                             "credits"}) == true)
    {
        // Read every section, so one check reports each problem of the manifest.
        if (reader.ReadIdentifier(root, {}, "id", manifest.Id) == true)
        {
            findings.SetPack(manifest.Id);
        }
        static_cast<void>(reader.ReadVersion(root, {}, "version", manifest.Version));
        static_cast<void>(reader.ReadMessage(root, {}, "name", true, manifest.Name));
        static_cast<void>(ReadProfiles(reader, root, manifest.Profiles));
        static_cast<void>(ReadRequirements(reader, root, "dependencies", manifest.Dependencies));
        for (const PackRequirement& dependency : manifest.Dependencies)
        {
            if (AreSameId(dependency.Id, manifest.Id) == true)
            {
                findings.Reject(PackFindingCode::InvalidValue,
                                {"dependencies[", dependency.Id, "]"},
                                {"The pack depends on itself."},
                                {"Remove the entry; a pack may always bind its own assets."});
            }
        }
        static_cast<void>(
            ReadFiles(reader, root, "definitions", procedural::BIOME_DEFINITION_SUFFIX, manifest.Definitions));
        static_cast<void>(ReadFiles(reader, root, "recipes", procedural::BIOME_RECIPE_SUFFIX, manifest.Recipes));
        static_cast<void>(
            reader.ReadPath(root, {}, "palette", false, procedural::BIOME_PALETTE_SUFFIX, manifest.Palette));
        static_cast<void>(ReadLods(reader, root, manifest.Lods));
        static_cast<void>(ReadMaterials(reader, root, manifest.Materials));
        static_cast<void>(ReadClimates(reader, root, manifest.Climates));
        static_cast<void>(ReadAudio(reader, root, manifest.Audio));
        static_cast<void>(ReadCredits(reader, root, manifest.Credits));
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        outManifest = std::move(manifest);
    }
    return status;
}

PackStatus
TryReadEnvironmentProject(std::string_view text, EnvironmentProject& outProject, PackFindings& outFindings) noexcept
{
    FindingCollector findings(outFindings);
    SourceReader reader(findings);
    EnvironmentProject project{};
    JsonValue root;
    if (reader.ReadRoot(text, ENVIRONMENT_PROJECT_SCHEMA_VERSION, root) == true &&
        reader.CheckMembers(root,
                            {},
                            {"schema",
                             "profile",
                             "packs",
                             "palette",
                             "materials",
                             "climates",
                             "audio",
                             "pins",
                             "recipe_source",
                             "seed",
                             "palette_source"}) == true)
    {
        static_cast<void>(reader.ReadIdentifier(root, {}, "profile", project.Profile));
        static_cast<void>(ReadRequirements(reader, root, "packs", project.Packs));
        static_cast<void>(
            reader.ReadPath(root, {}, "palette", false, procedural::BIOME_PALETTE_SUFFIX, project.Palette));
        ReadPreset(reader, root, project);
        static_cast<void>(ReadMaterials(reader, root, project.Materials));
        static_cast<void>(ReadClimates(reader, root, project.Climates));
        static_cast<void>(ReadAudio(reader, root, project.Audio));
    }
    const PackStatus status = findings.GetStatus();
    if (status == PackStatus::Success)
    {
        outProject = std::move(project);
    }
    return status;
}

PackStatus TryWriteEnvironmentProject(const EnvironmentProject& project, foundation::Array<uint8>& outBytes) noexcept
{
    foundation::Array<EnvironmentPackPin> pins;
    foundation::Array<PackRequirement> packs;
    foundation::Array<PackMeshMaterial> materials;
    foundation::Array<PackClimate> climates;
    foundation::Array<PackAudio> audio;
    if (TryCopy(project.Pins, pins) == false || TryCopy(project.Packs, packs) == false ||
        TryCopy(project.Materials, materials) == false || TryCopy(project.Climates, climates) == false ||
        TryCopy(project.Audio, audio) == false)
    {
        return PackStatus::AllocationFailed;
    }
    const auto getId = [](const auto& value) noexcept { return value.Id.GetView(); };
    SortByIdentity(pins, getId);
    SortByIdentity(packs, getId);
    SortByIdentity(materials, [](const PackMeshMaterial& value) noexcept { return value.Mesh.View(); });
    SortByIdentity(climates, getId);
    SortByIdentity(audio, getId);
    const auto write = [&](CanonicalWriter& inoutWriter) noexcept {
        inoutWriter.BeginObject();
        inoutWriter.Key("schema");
        inoutWriter.Integer(ENVIRONMENT_PROJECT_SCHEMA_VERSION);
        inoutWriter.Member("profile", project.Profile.GetView());
        inoutWriter.Key("packs");
        inoutWriter.BeginArray();
        for (const PackRequirement& pack : packs)
        {
            const PackVersionText version = FormatPackVersion(pack.Minimum);
            inoutWriter.BeginObject();
            inoutWriter.Member("id", pack.Id.GetView());
            inoutWriter.Member("version", version.GetView());
            inoutWriter.EndObject();
        }
        inoutWriter.EndArray();
        if (pins.IsEmpty() == false)
        {
            inoutWriter.Key("pins");
            inoutWriter.BeginArray();
            for (const EnvironmentPackPin& pin : pins)
            {
                const PackVersionText version = FormatPackVersion(pin.Version);
                const DigestText digest = FormatDigest(pin.PackDigest);
                inoutWriter.BeginObject();
                inoutWriter.Member("id", pin.Id.GetView());
                inoutWriter.Member("version", version.GetView());
                inoutWriter.Member("sha256", digest.GetView());
                inoutWriter.EndObject();
            }
            inoutWriter.EndArray();
        }
        if (project.RecipeSource.IsEmpty() == false)
        {
            inoutWriter.Member("recipe_source", project.RecipeSource.GetView());
            inoutWriter.Key("seed");
            inoutWriter.Integer(project.Seed);
        }
        if (project.PaletteSource.IsEmpty() == false)
        {
            inoutWriter.Member("palette_source", project.PaletteSource.GetView());
        }
        if (project.Palette.Length > 0)
        {
            inoutWriter.Member("palette", project.Palette.View());
        }
        if (materials.IsEmpty() == false)
        {
            inoutWriter.Key("materials");
            inoutWriter.BeginArray();
            for (const PackMeshMaterial& entry : materials)
            {
                inoutWriter.BeginObject();
                inoutWriter.Member("mesh", entry.Mesh.View());
                inoutWriter.Member("material", entry.Material.View());
                inoutWriter.EndObject();
            }
            inoutWriter.EndArray();
        }
        if (climates.IsEmpty() == false)
        {
            inoutWriter.Key("climates");
            inoutWriter.BeginArray();
            for (const PackClimate& climate : climates)
            {
                inoutWriter.BeginObject();
                inoutWriter.Member("id", climate.Id.GetView());
                inoutWriter.Member("path", climate.Path.View());
                inoutWriter.EndObject();
            }
            inoutWriter.EndArray();
        }
        if (audio.IsEmpty() == false)
        {
            inoutWriter.Key("audio");
            inoutWriter.BeginArray();
            for (const PackAudio& cue : audio)
            {
                inoutWriter.BeginObject();
                inoutWriter.Member("id", cue.Id.GetView());
                inoutWriter.Member("resource", cue.Resource.View());
                inoutWriter.EndObject();
            }
            inoutWriter.EndArray();
        }
        inoutWriter.EndObject();
    };
    foundation::Array<uint8> bytes;
    const PackStatus status = TryWriteCanonical(write, bytes);
    if (status != PackStatus::Success || bytes.GetSize() > MAX_ENVIRONMENT_SOURCE_BYTES)
    {
        return status == PackStatus::Success ? PackStatus::InvalidArgument : status;
    }
    outBytes.Swap(bytes);
    return PackStatus::Success;
}
} // namespace ludus::content::environment_pack
