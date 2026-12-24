#pragma once

// JSON source of EG1 biome definitions (*.biome.json), project palettes (*.biomepalette.json) and EG2 classification
// recipes (*.biomerecipe.json): bounded reading, schema upgrade and the canonical writer shared by the Editor and
// ludus-cook. Contract: docs/architecture/environment-generation.md#biome-definitions-eg1-implemented and
// docs/architecture/environment-generation.md#biome-classification-eg2-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Largest definition or palette source a reader accepts, in bytes.
inline constexpr usize MAX_BIOME_SOURCE_BYTES = usize{4} * 1024 * 1024;
/// Largest project asset catalog TryReadBiomeAssetInventory accepts, in bytes.
inline constexpr usize MAX_BIOME_CATALOG_SOURCE_BYTES = usize{256} * 1024 * 1024;
/// File name suffix of a definition source.
inline constexpr std::string_view BIOME_DEFINITION_SUFFIX = ".biome.json";
/// File name suffix of a project palette source.
inline constexpr std::string_view BIOME_PALETTE_SUFFIX = ".biomepalette.json";
/// File name suffix of a classification recipe source.
inline constexpr std::string_view BIOME_RECIPE_SUFFIX = ".biomerecipe.json";
/// Current schema version of classification recipe sources.
inline constexpr uint32 BIOME_RECIPE_SCHEMA_VERSION = 1;

/// @brief Outcome of reading one source.
struct BiomeSourceReport final
{
    uint32 SourceSchemaVersion = 0; ///< Schema the text declared; zero when it declared none readable.
    bool WasUpgraded = false;       ///< Whether the text used an older schema that the reader upgraded.
    BiomeDiagnostic Failure{};      ///< When the read fails: the offending property and the next step.
};

/// @brief Read a definition source, upgrading schema 1.
///
/// Schema 1 is the compact range form: "suitability" maps a channel name to {minimum, maximum, feather} in the
/// channel's canonical units, "blend_width_metres" is the default transition width, "neighbours" lists IDs at that
/// width and "slots" maps a slot ID to its kind. Each range becomes the equivalent curve: hard edges become steps.
/// Structure is checked here; semantic rules (identifiers, curve order, units, references) are left to
/// ValidateBiomeLibrary so an Editor can load, show and repair an invalid definition.
/// @param text UTF-8 JSON, at most MAX_BIOME_SOURCE_BYTES.
/// @param outDefinition Written only on success, with its sets in source order.
/// @param outReport Always written; Failure names the JSON property and a repair on failure.
/// @return InvalidSource for malformed text, an unknown member or an unsupported schema; CapacityExceeded when a set
/// exceeds its bound.
[[nodiscard]] BiomeStatus TryReadBiomeDefinitionSource(std::string_view text,
                                                       BiomeDefinition& outDefinition,
                                                       BiomeSourceReport& outReport) noexcept;

/// @brief Write a definition as canonical schema-2 JSON: sets in canonical order, two-space indentation and a final
/// newline. Equal definitions up to set order produce equal bytes, and reading the bytes back is exact.
/// @param definition Any definition with finite numbers.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for a non-finite number or invalid UTF-8; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus TryWriteBiomeDefinitionSource(const BiomeDefinition& definition,
                                                        foundation::Array<uint8>& outBytes) noexcept;

/// @brief Read a project palette source.
/// @param text UTF-8 JSON, at most MAX_BIOME_SOURCE_BYTES.
/// @param outPalette Written only on success, with bindings in source order.
/// @param outReport Always written; Failure names the JSON property on failure.
/// @return InvalidSource for malformed text or an unsupported schema; CapacityExceeded beyond a bound;
/// AllocationFailed when binding storage is unavailable.
[[nodiscard]] BiomeStatus
TryReadBiomePaletteSource(std::string_view text, BiomePalette& outPalette, BiomeSourceReport& outReport) noexcept;

/// @brief Write a palette as canonical JSON with bindings ordered by (biome, slot) and assets by resource.
/// @param palette Any palette with finite weights; equal palettes up to binding and asset order produce equal bytes.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for a non-finite weight or invalid UTF-8; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus TryWriteBiomePaletteSource(const BiomePalette& palette,
                                                     foundation::Array<uint8>& outBytes) noexcept;

/// @brief Read a classification recipe source.
///
/// Structure is checked here; references, ranges and duplicates are left to ValidateBiomeClassificationRecipe.
/// @param text UTF-8 JSON, at most MAX_BIOME_SOURCE_BYTES.
/// @param outRecipe Written only on success, with its sets in source order.
/// @param outReport Always written; Failure names the JSON property on failure.
/// @return InvalidSource for malformed text, an unknown member or an unsupported schema; CapacityExceeded beyond a
/// bound; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus TryReadBiomeRecipeSource(std::string_view text,
                                                   BiomeClassificationRecipe& outRecipe,
                                                   BiomeSourceReport& outReport) noexcept;

/// @brief Write a recipe as canonical JSON with biomes and constraints ordered by ID.
/// @param recipe Any recipe with finite numbers; equal recipes up to set order produce equal bytes.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for a non-finite number or invalid UTF-8; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus TryWriteBiomeRecipeSource(const BiomeClassificationRecipe& recipe,
                                                    foundation::Array<uint8>& outBytes) noexcept;

/// @brief Read the resources of a project asset catalog (assets/catalog.json) for a palette check.
///
/// Reads each entry of "resources" as (resource ID, "kind"); other members are ignored, so newer catalog fields do
/// not fail the check.
/// @param text UTF-8 JSON catalog, at most MAX_BIOME_CATALOG_SOURCE_BYTES.
/// @param outInventory Replaced on success, ordered by resource ID.
/// @param outReport Always written; Failure names the entry on failure.
[[nodiscard]] BiomeStatus TryReadBiomeAssetInventory(std::string_view text,
                                                     foundation::Array<BiomeAssetRecord>& outInventory,
                                                     BiomeSourceReport& outReport) noexcept;
} // namespace ludus::content::procedural
