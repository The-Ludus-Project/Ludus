#pragma once

// Turns the biome weights and the water of a terrain into editable ambience zones. Regeneration follows the terrain
// and the recipe, and keeps every field an author changed. The contract is
// docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// ID prefix of a zone generated from a biome; the biome's ID follows.
inline constexpr std::string_view AMBIENCE_BIOME_ZONE_PREFIX = "biome.";
/// ID of the zone generated from water.
inline constexpr std::string_view AMBIENCE_WATER_ZONE_ID = "water";
/// ID prefix of a zone added by hand; a number follows.
inline constexpr std::string_view AMBIENCE_AUTHOR_ZONE_PREFIX = "author.";
/// Priority of a new water zone, above the biomes around it.
inline constexpr uint32 AMBIENCE_WATER_PRIORITY = 10;
/// Share of the biomes still heard beside the water of a new water zone.
inline constexpr float64 AMBIENCE_WATER_TRANSMISSION = 0.5;
/// Priority of a new shelter zone, above biomes and water.
inline constexpr uint32 AMBIENCE_SHELTER_PRIORITY = 50;
/// Share of the outside still heard in a new shelter zone.
inline constexpr float64 AMBIENCE_SHELTER_TRANSMISSION = 0.15;
/// Most lattice samples along one axis that a generation reads.
inline constexpr uint32 MAX_AMBIENCE_LATTICE_SAMPLES = 8193;
/// Distance reported when no sample is marked, in metres.
inline constexpr float64 AMBIENCE_UNREACHABLE_METRES = 1.0e30;

/// @brief World placement of the terrain samples that a generation reads, in rows of +X.
struct AmbienceTerrainLattice final
{
    float64 OriginXWorld = 0;   ///< World X of the first sample, in metres.
    float64 OriginZWorld = 0;   ///< World Z of the first sample, in metres.
    float64 SpacingXMetres = 1; ///< Positive distance between columns.
    float64 SpacingZMetres = 1; ///< Positive distance between rows.
    uint32 Columns = 0;         ///< Samples along X, from 2 to MAX_AMBIENCE_LATTICE_SAMPLES.
    uint32 Rows = 0;            ///< Samples along Z, from 2 to MAX_AMBIENCE_LATTICE_SAMPLES.
};

/// @brief Inputs of a generation. Everything is borrowed for the call.
struct AmbienceGenerationInputs final
{
    AmbienceTerrainLattice Lattice{}; ///< Placement of every sample below.
    /// Biome weights over the whole lattice, or null without biomes.
    const BiomeClassification* ClassificationOrNull = nullptr;
    /// Definitions that give the zones their names; a biome that is missing here is named after its ID.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const BiomeDefinition> Definitions{};
    /// One nonzero entry per lattice sample under water; empty without water.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const uint8> WetSamples{};
    /// Inputs to record in the zones. ShouldIncludeWater, WaterReachMetres and Removed affect the result.
    const ambience::AmbienceGeneration* SettingsOrNull = nullptr;
};

/// @brief What a generation did with one source or existing zone.
enum class AmbienceGenerationAction : uint8
{
    Created,        ///< A new zone. Its cue is not bound yet.
    Updated,        ///< An existing zone without author changes was generated again.
    KeptOverrides,  ///< An existing zone was generated again, except for the fields an author changed.
    Empty,          ///< The source covers no part of the terrain and nothing was made from it.
    SourceMissing,  ///< The source is gone, but the zone has author changes and was kept without coverage.
    Dropped,        ///< The source is gone and so is its unchanged zone.
    SkippedRemoved, ///< The author removed this zone before; it was not made again.
};
/// Display spelling of an action, for example "Kept overrides".
[[nodiscard]] std::string_view GetAmbienceActionName(AmbienceGenerationAction action) noexcept;

/// @brief One line of a generation report.
struct AmbienceGenerationEntry final
{
    ambience::AmbienceZoneId Zone{};                                     ///< Zone the line is about.
    AmbienceGenerationAction Action = AmbienceGenerationAction::Created; ///< What happened.
    float64 CoveredSquareMetres = 0; ///< Area the zone covers, each part weighted by its coverage.
};
/// @brief Every source and zone a generation considered, in zone order.
struct AmbienceGenerationReport final
{
    foundation::Array<AmbienceGenerationEntry> Entries; ///< One line per source or removed zone.
    MessageText Message{};                              ///< On failure, what is wrong.
    MessageText Repair{};                               ///< On failure, the next step.
};

/// @brief Outcome of a generation.
enum class AmbienceGenerationStatus : uint8
{
    Success,          ///< The zones were replaced.
    InvalidArgument,  ///< An input does not match the lattice, or the previous zones are invalid.
    NoSource,         ///< Neither biomes nor water were given.
    LimitExceeded,    ///< The result would have more than MAX_AMBIENCE_ZONES zones.
    AllocationFailed, ///< Storage could not be allocated.
};

/// @brief Generate zones from biomes and water.
///
/// Generated zones come first, biomes in ID order and then water, followed by the author's own zones in their
/// previous order. A generated zone that exists already keeps each field marked in Overrides. Coverage is averaged
/// over the area each stored sample stands for, so a narrow biome is not missed between samples.
/// @param inputs Terrain, biomes, water and the settings to record.
/// @param previous Zones of the World before this generation.
/// @param outZones Replaced only on Success; may not alias previous.
/// @param outReport Replaced; explains the result, or the failure and its repair.
[[nodiscard]] AmbienceGenerationStatus TryGenerateAmbienceZones(const AmbienceGenerationInputs& inputs,
                                                                const ambience::AmbienceZones& previous,
                                                                ambience::AmbienceZones& outZones,
                                                                AmbienceGenerationReport& outReport) noexcept;

/// @brief Make a shelter: an author's zone that quiets the outside inside a box.
///
/// The zone has no cue and is silent on purpose; bind a cue and clear IsSilence for a room tone.
/// @param minimumWorld Smallest corner in World metres.
/// @param maximumWorld Largest corner in World metres.
/// @param zones Zones the new ID must differ from.
/// @return The zone, named "Shelter". It is not added to zones.
[[nodiscard]] ambience::AmbienceZone MakeAmbienceShelter(const foundation::math::Vector3d& minimumWorld,
                                                         const foundation::math::Vector3d& maximumWorld,
                                                         const ambience::AmbienceZones& zones) noexcept;

/// @brief Distance from each sample to the nearest marked one, in metres.
/// @param lattice Sample placement; only the spacing and size matter.
/// @param marked One entry per sample; nonzero marks it.
/// @param outMetres Replaced only on success with one distance per sample; AMBIENCE_UNREACHABLE_METRES when
/// nothing is marked.
/// @return False for a lattice or view of the wrong size, or when storage cannot be allocated.
[[nodiscard]] bool TryComputeAmbienceDistances(const AmbienceTerrainLattice& lattice,
                                               foundation::BorrowedView<const uint8> marked,
                                               foundation::Array<float64>& outMetres) noexcept;
} // namespace ludus::content::procedural
