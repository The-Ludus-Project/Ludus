#pragma once

// Pack selection and the validated contents of one selected pack.

#include "pack_findings.h"

#include <ludus/content/environment_pack/construction_kit.h>
#include <ludus/content/environment_pack/environment_install.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Audio catalog below a pack or project root; its paths are relative to its folder.
inline constexpr std::string_view CONTENT_CATALOG_FILE = "content/catalog.json";
/// Folder of the audio catalog, with its separator.
inline constexpr std::string_view CONTENT_PREFIX = "content/";
/// Mesh and material catalog below a pack or project root.
inline constexpr std::string_view ASSET_CATALOG_FILE = "assets/catalog.json";
/// Prefix of a climate in credit coverage and binding names.
inline constexpr std::string_view CLIMATE_PREFIX = "climate/";

/// Owner index of the project; packs use their index in the selection.
inline constexpr usize PROJECT_OWNER = ~usize{0};

/// The kit and assembly files of one pack or project.
struct KitSources final
{
    foundation::Array<ConstructionKit> Kits;
    foundation::Array<KitAssembly> Assemblies;
};

/// Everything one selected pack declares, read and checked except for its resource artifacts.
struct PackContents final
{
    const EnvironmentPackEntry* EntryOrNull = nullptr; ///< Borrowed library entry; set by LoadPackContents.
    foundation::Array<procedural::BiomeDefinition> Definitions;
    foundation::Array<procedural::BiomeClassificationRecipe> Recipes;
    procedural::BiomePalette Palette{};
    foundation::Array<procedural::BiomeAssetRecord> Inventory; ///< Mesh and material catalog, by resource ID.
    content::Catalog AudioCatalog;
    foundation::Array<foundation::Array<uint8>> Climates; ///< LUWTH bytes, parallel to the manifest's climates.
    foundation::Array<foundation::Array<uint8>> Notices;  ///< Notice text, parallel to the manifest's credits.
    KitSources Kits{};
    content::Digest PackDigest{};

    /// The library entry. @pre LoadPackContents succeeded.
    [[nodiscard]] const EnvironmentPackEntry& GetEntry() const noexcept
    {
        LUDUS_ASSERT(EntryOrNull != nullptr);
        return *EntryOrNull;
    }
    /// The entry's manifest. @pre LoadPackContents succeeded.
    [[nodiscard]] const EnvironmentPackManifest& GetManifest() const noexcept
    {
        return GetEntry().Manifest;
    }
};

/// Select releases satisfying the declared requirements and any pins in the requested order.
/// @param outSelection Selected entries by pack ID, borrowed from the library; written when no finding blocks.
[[nodiscard]] bool SelectPacks(const EnvironmentProject& project,
                               const EnvironmentPackLibrary& library,
                               foundation::Array<const EnvironmentPackEntry*>& outSelection,
                               EnvironmentVersionPreference preference,
                               FindingCollector& inoutFindings) noexcept;

/// Read and check every file the entry's manifest names.
[[nodiscard]] bool LoadPackContents(const EnvironmentPackEntry& entry,
                                    PackContents& outContents,
                                    FindingCollector& inoutFindings) noexcept;

/// Read the resources of assets/catalog.json below a root; a missing catalog is empty.
[[nodiscard]] bool ReadInventory(std::string_view root,
                                 content::Bytes& outBytes,
                                 foundation::Array<procedural::BiomeAssetRecord>& outInventory,
                                 FindingCollector& inoutFindings) noexcept;

/// Read content/catalog.json below a root; a missing catalog is empty.
[[nodiscard]] bool ReadAudioCatalog(std::string_view root,
                                    content::Bytes& outBytes,
                                    content::Catalog& outCatalog,
                                    FindingCollector& inoutFindings) noexcept;

/// Read a biome palette source below a root and report its problems under "palette".
[[nodiscard]] bool ReadPalette(std::string_view root,
                               std::string_view path,
                               content::Bytes& outBytes,
                               procedural::BiomePalette& outPalette,
                               FindingCollector& inoutFindings) noexcept;

/// Read and validate a cooked climate below a root.
[[nodiscard]] bool ReadClimate(std::string_view root,
                               const PackClimate& climate,
                               foundation::Array<uint8>& outBytes,
                               FindingCollector& inoutFindings) noexcept;

/// Read a project's kits and assemblies.
[[nodiscard]] bool ReadProjectKits(std::string_view root,
                                   const EnvironmentProject& project,
                                   KitSources& outSources,
                                   FindingCollector& inoutFindings) noexcept;

/// Find an inventory record; null when the catalog does not hold the resource.
[[nodiscard]] const procedural::BiomeAssetRecord*
FindInventoryRecord(const foundation::Array<procedural::BiomeAssetRecord>& inventory, std::string_view id) noexcept;

/// Check that the full selected closure matches the exact pins, when present.
[[nodiscard]] bool VerifyPins(const EnvironmentProject& project,
                              const foundation::Array<PackContents>& packs,
                              FindingCollector& inoutFindings) noexcept;

/// Merge embedded palette slots below local overrides and substitute the selected recipe before validation.
[[nodiscard]] bool ApplyPresetSources(const EnvironmentProject& project,
                                      foundation::Array<PackContents>& inoutPacks,
                                      procedural::BiomePalette& inoutOverrides,
                                      PackIdentifier& outRecipe,
                                      FindingCollector& inoutFindings) noexcept;
} // namespace ludus::content::environment_pack
