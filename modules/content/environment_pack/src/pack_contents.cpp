#include "internal/pack_contents.h"

#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/gameplay/weather/climate.h>

#include <utility>

namespace ludus::content::environment_pack
{
namespace
{
/// Digest of a pack: its manifest, then each file it names as (path, content digest) in manifest order.
class PackDigester final
{
public:
    void Add(std::string_view path, const content::Digest& digest) noexcept
    {
        static constexpr uint8 SEPARATOR = 0;
        const bool isAdded = mHasher.Add({reinterpret_cast<const uint8*>(path.data()), path.size()}) == true &&
                             mHasher.Add({&SEPARATOR, 1}) == true &&
                             mHasher.Add({digest.Data, sizeof(digest.Data)}) == true;
        mIsOk = mIsOk == true && isAdded == true;
    }
    void Add(std::string_view path, std::span<const uint8> bytes) noexcept
    {
        Add(path, content::Hash(bytes));
    }
    /// The digest; false when more bytes were added than SHA-256 admits.
    [[nodiscard]] bool TryFinish(content::Digest& outDigest) const noexcept
    {
        if (mIsOk == true)
        {
            outDigest = mHasher.Finish();
        }
        return mIsOk;
    }

private:
    content::Hasher mHasher;
    bool mIsOk = true;
};

[[nodiscard]] bool ReadNamedFile(std::string_view root,
                                 std::string_view path,
                                 usize maximum,
                                 TextParts binding,
                                 content::Bytes& outBytes,
                                 FindingCollector& inoutFindings) noexcept
{
    const content::Status status = content::ReadFile(root, path, maximum, outBytes);
    if (status == content::Status::Ok)
    {
        return true;
    }
    if (status == content::Status::OutOfMemory)
    {
        inoutFindings.FailAllocation();
    }
    else if (status == content::Status::Limit)
    {
        inoutFindings.Reject(PackFindingCode::InvalidValue,
                             binding,
                             {path, " is larger than ", maximum, " bytes."},
                             {"Reduce the file or split its content."});
    }
    else
    {
        inoutFindings.Reject(status == content::Status::NotFound ? PackFindingCode::MissingReference
                                                                 : PackFindingCode::StorageFailure,
                             binding,
                             {"Cannot read ", path, " in ", root, "."},
                             {"Restore the file, or correct the path that names it."});
    }
    return false;
}

/// Report a failed biome source read under its file.
[[nodiscard]] bool IsBiomeRead(procedural::BiomeStatus status,
                               const procedural::BiomeSourceReport& report,
                               std::string_view path,
                               FindingCollector& inoutFindings) noexcept
{
    if (status == procedural::BiomeStatus::AllocationFailed)
    {
        inoutFindings.FailAllocation();
    }
    else if (status != procedural::BiomeStatus::Success)
    {
        inoutFindings.RejectBiome(path, report.Failure);
    }
    return status == procedural::BiomeStatus::Success;
}

[[nodiscard]] bool TryCopyBytes(const content::Bytes& source, foundation::Array<uint8>& outBytes) noexcept
{
    const std::span<const uint8> data = source.Data();
    outBytes.Clear();
    return outBytes.TryAddRange({data.data(), data.size()});
}

[[nodiscard]] bool
ReadBiomeSources(PackContents& inoutContents, PackDigester& inoutDigester, FindingCollector& inoutFindings) noexcept
{
    const EnvironmentPackManifest& manifest = inoutContents.GetManifest();
    const std::string_view root = inoutContents.GetEntry().Root.GetView();
    bool isOk = true;
    content::Bytes bytes;
    procedural::BiomeSourceReport report{};
    for (const content::ResourcePath& path : manifest.Definitions)
    {
        procedural::BiomeDefinition definition{};
        if (ReadNamedFile(root,
                          path.View(),
                          procedural::MAX_BIOME_SOURCE_BYTES,
                          {"definitions[", path, "]"},
                          bytes,
                          inoutFindings) == false ||
            IsBiomeRead(procedural::TryReadBiomeDefinitionSource(bytes.String(), definition, report),
                        report,
                        path.View(),
                        inoutFindings) == false)
        {
            isOk = false;
            continue;
        }
        inoutDigester.Add(path.View(), bytes.Data());
        if (inoutContents.Definitions.TryAdd(definition) == false)
        {
            inoutFindings.FailAllocation();
            return false;
        }
    }
    for (const content::ResourcePath& path : manifest.Recipes)
    {
        procedural::BiomeClassificationRecipe recipe{};
        if (ReadNamedFile(root,
                          path.View(),
                          procedural::MAX_BIOME_SOURCE_BYTES,
                          {"recipes[", path, "]"},
                          bytes,
                          inoutFindings) == false ||
            IsBiomeRead(procedural::TryReadBiomeRecipeSource(bytes.String(), recipe, report),
                        report,
                        path.View(),
                        inoutFindings) == false)
        {
            isOk = false;
            continue;
        }
        inoutDigester.Add(path.View(), bytes.Data());
        if (inoutContents.Recipes.TryAdd(std::move(recipe)) == false)
        {
            inoutFindings.FailAllocation();
            return false;
        }
    }
    if (manifest.Palette.Length > 0)
    {
        if (ReadPalette(root, manifest.Palette.View(), bytes, inoutContents.Palette, inoutFindings) == true)
        {
            inoutDigester.Add(manifest.Palette.View(), bytes.Data());
        }
        else
        {
            isOk = false;
        }
    }
    return isOk;
}

[[nodiscard]] bool ReadClimatesAndNotices(PackContents& inoutContents,
                                          PackDigester& inoutDigester,
                                          FindingCollector& inoutFindings) noexcept
{
    const EnvironmentPackManifest& manifest = inoutContents.GetManifest();
    const std::string_view root = inoutContents.GetEntry().Root.GetView();
    bool isOk = true;
    for (const PackClimate& climate : manifest.Climates)
    {
        foundation::Array<uint8> bytes;
        isOk = ReadClimate(root, climate, bytes, inoutFindings) == true && isOk == true;
        inoutDigester.Add(climate.Path.View(), std::span<const uint8>(bytes.GetData(), bytes.GetSize()));
        if (inoutContents.Climates.TryAdd(std::move(bytes)) == false)
        {
            inoutFindings.FailAllocation();
            return false;
        }
    }
    for (const PackCredit& credit : manifest.Credits)
    {
        foundation::Array<uint8> notice;
        if (credit.Notice.Length > 0)
        {
            content::Bytes bytes;
            if (ReadNamedFile(root,
                              credit.Notice.View(),
                              MAX_PACK_NOTICE_BYTES,
                              {"credits[", credit.Id, "].notice"},
                              bytes,
                              inoutFindings) == false)
            {
                isOk = false;
            }
            else if (TryCopyBytes(bytes, notice) == false)
            {
                inoutFindings.FailAllocation();
                return false;
            }
            inoutDigester.Add(credit.Notice.View(), bytes.Data());
        }
        if (inoutContents.Notices.TryAdd(std::move(notice)) == false)
        {
            inoutFindings.FailAllocation();
            return false;
        }
    }
    return isOk;
}

/// Read kit and assembly files, passing each path and its bytes to visitFile.
template <typename VisitType>
[[nodiscard]] bool
ReadKitSources(std::string_view root,
               // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): kits come before the assemblies that use them.
               const foundation::Array<content::ResourcePath>& kits,
               const foundation::Array<content::ResourcePath>& assemblies,
               const VisitType& visitFile,
               KitSources& outSources,
               FindingCollector& inoutFindings) noexcept
{
    bool isOk = true;
    const auto readAll = [&](std::string_view member,
                             const foundation::Array<content::ResourcePath>& paths,
                             const auto& tryRead,
                             auto& inoutItems) noexcept {
        for (const content::ResourcePath& path : paths)
        {
            content::Bytes bytes;
            if (ReadNamedFile(root,
                              path.View(),
                              MAX_ENVIRONMENT_SOURCE_BYTES,
                              {member, "[", path, "]"},
                              bytes,
                              inoutFindings) == false)
            {
                isOk = false;
                continue;
            }
            visitFile(path.View(), bytes.Data());
            std::remove_reference_t<decltype(inoutItems[0])> item{};
            PackFindings findings{};
            const PackStatus status = tryRead(bytes.String(), item, findings);
            inoutFindings.Append(findings, path.View());
            if (status == PackStatus::AllocationFailed ||
                (status == PackStatus::Success && inoutItems.TryAdd(std::move(item)) == false))
            {
                inoutFindings.FailAllocation();
                isOk = false;
                return;
            }
            isOk = isOk == true && status == PackStatus::Success;
        }
    };
    readAll("kits", kits, TryReadConstructionKit, outSources.Kits);
    readAll("assemblies", assemblies, TryReadKitAssembly, outSources.Assemblies);
    return isOk;
}

/// Every credited asset must exist in the pack, so a renamed asset cannot silently fall back to the default credit.
[[nodiscard]] bool AreCoversPresent(const PackContents& contents, FindingCollector& inoutFindings) noexcept
{
    bool isOk = true;
    for (const PackCredit& credit : contents.GetManifest().Credits)
    {
        for (const content::ResourceId& cover : credit.Covers)
        {
            const std::string_view name = cover.View();
            bool isPresent =
                FindInventoryRecord(contents.Inventory, name) != nullptr || contents.AudioCatalog.Find(name) != nullptr;
            for (const PackClimate& climate : contents.GetManifest().Climates)
            {
                isPresent = isPresent == true || (name.starts_with(CLIMATE_PREFIX) == true &&
                                                  name.substr(CLIMATE_PREFIX.size()) == climate.Id.GetView());
            }
            if (isPresent == false)
            {
                inoutFindings.Reject(PackFindingCode::MissingReference,
                                     {"credits[", credit.Id, "].covers[", name, "]"},
                                     {name, " is not in the pack's catalogs or climates."},
                                     {"Correct the ID, or remove it from 'covers'."});
                isOk = false;
            }
        }
    }
    return isOk;
}
} // namespace

const procedural::BiomeAssetRecord*
FindInventoryRecord(const foundation::Array<procedural::BiomeAssetRecord>& inventory, std::string_view id) noexcept
{
    usize first = 0;
    usize last = inventory.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (inventory[middle].Resource.View() < id)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first < inventory.GetSize() && inventory[first].Resource.View() == id ? &inventory[first] : nullptr;
}

bool ReadInventory(std::string_view root,
                   content::Bytes& outBytes,
                   foundation::Array<procedural::BiomeAssetRecord>& outInventory,
                   FindingCollector& inoutFindings) noexcept
{
    const content::Status status =
        content::ReadFile(root, ASSET_CATALOG_FILE, procedural::MAX_BIOME_CATALOG_SOURCE_BYTES, outBytes);
    if (status == content::Status::NotFound)
    {
        outInventory.Clear();
        return true;
    }
    if (status != content::Status::Ok)
    {
        inoutFindings.Reject(PackFindingCode::StorageFailure,
                             {ASSET_CATALOG_FILE},
                             {"Cannot read ", ASSET_CATALOG_FILE, " in ", root, "."},
                             {"Restore the catalog from version control and check its permissions."});
        return false;
    }
    procedural::BiomeSourceReport report{};
    return IsBiomeRead(procedural::TryReadBiomeAssetInventory(outBytes.String(), outInventory, report),
                       report,
                       ASSET_CATALOG_FILE,
                       inoutFindings);
}

bool ReadAudioCatalog(std::string_view root,
                      content::Bytes& outBytes,
                      content::Catalog& outCatalog,
                      FindingCollector& inoutFindings) noexcept
{
    const content::Status status = content::ReadFile(root, CONTENT_CATALOG_FILE, content::MAX_DOCUMENT_BYTES, outBytes);
    if (status == content::Status::NotFound)
    {
        return true;
    }
    content::Diagnostic diagnostic{};
    if (status != content::Status::Ok || outCatalog.Read(outBytes.String(), diagnostic) != content::Status::Ok)
    {
        inoutFindings.Reject(PackFindingCode::MalformedSource,
                             {CONTENT_CATALOG_FILE},
                             {"Cannot read the audio catalog in ", root, " ", std::string_view(diagnostic.Field)},
                             {"Restore ", CONTENT_CATALOG_FILE, " from version control."});
        return false;
    }
    return true;
}

bool ReadPalette(std::string_view root,
                 std::string_view path,
                 content::Bytes& outBytes,
                 procedural::BiomePalette& outPalette,
                 FindingCollector& inoutFindings) noexcept
{
    procedural::BiomeSourceReport report{};
    return ReadNamedFile(root, path, procedural::MAX_BIOME_SOURCE_BYTES, {"palette"}, outBytes, inoutFindings) ==
               true &&
           IsBiomeRead(procedural::TryReadBiomePaletteSource(outBytes.String(), outPalette, report),
                       report,
                       path,
                       inoutFindings) == true;
}

bool ReadClimate(std::string_view root,
                 const PackClimate& climate,
                 foundation::Array<uint8>& outBytes,
                 FindingCollector& inoutFindings) noexcept
{
    content::Bytes bytes;
    if (ReadNamedFile(root,
                      climate.Path.View(),
                      weather_format::MAX_CLIMATE_BYTES,
                      {CLIMATE_PREFIX, climate.Id},
                      bytes,
                      inoutFindings) == false)
    {
        return false;
    }
    gameplay::weather::Climate loaded{};
    const std::span<const uint8> data = bytes.Data();
    if (gameplay::weather::TryLoadClimate({data.data(), data.size()}, loaded) !=
        weather_format::WeatherFormatStatus::Success)
    {
        inoutFindings.Reject(PackFindingCode::IncompatibleAsset,
                             {CLIMATE_PREFIX, climate.Id},
                             {climate.Path, " is not a valid LUWTH climate."},
                             {"Cook the climate again with this Ludus version."});
        return false;
    }
    if (TryCopyBytes(bytes, outBytes) == false)
    {
        inoutFindings.FailAllocation();
        return false;
    }
    return true;
}

bool ReadProjectKits(std::string_view root,
                     const EnvironmentProject& project,
                     KitSources& outSources,
                     FindingCollector& inoutFindings) noexcept
{
    const auto ignoreFile = [](std::string_view, std::span<const uint8>) noexcept {};
    return ReadKitSources(root, project.Kits, project.Assemblies, ignoreFile, outSources, inoutFindings);
}

bool LoadPackContents(const EnvironmentPackEntry& entry,
                      PackContents& outContents,
                      FindingCollector& inoutFindings) noexcept
{
    PackContents contents{};
    contents.EntryOrNull = &entry;
    const std::string_view root = entry.Root.GetView();
    inoutFindings.SetPack(entry.Manifest.Id);
    PackDigester digester;
    digester.Add(ENVIRONMENT_PACK_FILE, entry.ManifestDigest);
    content::Bytes assetCatalog;
    content::Bytes audioCatalog;
    bool isOk = ReadBiomeSources(contents, digester, inoutFindings);
    isOk = ReadClimatesAndNotices(contents, digester, inoutFindings) == true && isOk == true;
    isOk = ReadKitSources(
               root,
               entry.Manifest.Kits,
               entry.Manifest.Assemblies,
               [&](std::string_view path, std::span<const uint8> bytes) noexcept { digester.Add(path, bytes); },
               contents.Kits,
               inoutFindings) == true &&
           isOk == true;
    const bool hasCatalogs = ReadInventory(root, assetCatalog, contents.Inventory, inoutFindings) == true &&
                             ReadAudioCatalog(root, audioCatalog, contents.AudioCatalog, inoutFindings) == true;
    // Catalogs hold the digest of every artifact, so the pack digest covers all of its content.
    digester.Add(ASSET_CATALOG_FILE, assetCatalog.Data());
    digester.Add(CONTENT_CATALOG_FILE, audioCatalog.Data());
    isOk = isOk == true && hasCatalogs == true && AreCoversPresent(contents, inoutFindings) == true &&
           digester.TryFinish(contents.PackDigest) == true;
    inoutFindings.SetPack({});
    if (isOk == true)
    {
        outContents = std::move(contents);
    }
    return isOk;
}

bool ApplyPresetSources(const EnvironmentProject& project,
                        foundation::Array<PackContents>& inoutPacks,
                        procedural::BiomePalette& inoutOverrides,
                        PackIdentifier& outRecipe,
                        FindingCollector& inoutFindings) noexcept
{
    outRecipe = {};
    procedural::BiomeSourceReport report{};
    if (project.PaletteSource.IsEmpty() == false)
    {
        procedural::BiomePalette palette{};
        const procedural::BiomeStatus status =
            procedural::TryReadBiomePaletteSource(project.PaletteSource.GetView(), palette, report);
        if (status != procedural::BiomeStatus::Success)
        {
            return IsBiomeRead(status, report, "palette_source", inoutFindings);
        }
        const usize localCount = inoutOverrides.Bindings.GetSize();
        for (const procedural::BiomePaletteBinding& binding : palette.Bindings)
        {
            bool hasLocal = false;
            for (usize i = 0; i < localCount; ++i)
            {
                const procedural::BiomePaletteBinding& local = inoutOverrides.Bindings[i];
                hasLocal = hasLocal == true || (AreSameId(local.Biome, binding.Biome) == true &&
                                                AreSameId(local.Slot, binding.Slot) == true);
            }
            if (hasLocal == false && inoutOverrides.Bindings.TryAdd(binding) == false)
            {
                inoutFindings.FailAllocation();
                return false;
            }
        }
    }
    if (project.RecipeSource.IsEmpty() == true)
    {
        return true;
    }
    procedural::BiomeClassificationRecipe recipe{};
    const procedural::BiomeStatus status =
        procedural::TryReadBiomeRecipeSource(project.RecipeSource.GetView(), recipe, report);
    if (status != procedural::BiomeStatus::Success)
    {
        return IsBiomeRead(status, report, "recipe_source", inoutFindings);
    }
    for (PackContents& pack : inoutPacks)
    {
        for (procedural::BiomeClassificationRecipe& original : pack.Recipes)
        {
            if (AreSameId(original.Id, recipe.Id) == true)
            {
                outRecipe = recipe.Id;
                original = foundation::Move(recipe);
                return true;
            }
        }
    }
    inoutFindings.Reject(PackFindingCode::MissingReference,
                         {"recipe_source"},
                         {"No selected pack supplies recipe '", recipe.Id, "'."},
                         {"Select its pack or choose a recipe from the selected releases."});
    return false;
}
} // namespace ludus::content::environment_pack
