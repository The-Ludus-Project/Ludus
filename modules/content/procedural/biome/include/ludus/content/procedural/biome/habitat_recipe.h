#pragma once

// World building slice WB08: data-driven species profiles for habitat planning.
//
// A habitat recipe lists species with suitability curves over the EG0 shared fields and the optional water and cover
// channels, optional preferences over EG2 biomes, refuge and feeding site rules, movement limits and seasonal
// corridors. Authored sites, no-spawn regions, barriers and removed proposals sit beside the species, so a new
// derivation never overwrites them. The recipe holds no population state and starts no simulation; HabitatPlanner
// (habitat_plan.h) derives the plan. Contract:
// docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Current schema version of habitat recipe sources.
inline constexpr uint32 HABITAT_RECIPE_SCHEMA_VERSION = 1;
/// File name suffix of a habitat recipe source.
inline constexpr std::string_view HABITAT_RECIPE_SUFFIX = ".habitat.json";
/// Most species in one recipe.
inline constexpr usize MAX_HABITAT_SPECIES = 16;
/// Most suitability curves in one species profile or site rule: one per EG0 channel, water distance and cover.
inline constexpr usize MAX_HABITAT_CURVES = ENVIRONMENT_FIELD_CHANNEL_COUNT + 2;
/// Most biome preferences in one species profile or site rule.
inline constexpr usize MAX_HABITAT_BIOME_PREFERENCES = 64;
/// Most refuge and feeding rules in one species profile.
inline constexpr usize MAX_HABITAT_SITE_RULES = 8;
/// Most corridor rules in one species profile.
inline constexpr usize MAX_HABITAT_CORRIDOR_RULES = 8;
/// Most authored sites in one recipe.
inline constexpr usize MAX_HABITAT_AUTHORED_SITES = 256;
/// Most no-spawn regions in one recipe.
inline constexpr usize MAX_HABITAT_NO_SPAWN_REGIONS = 256;
/// Most barriers in one recipe.
inline constexpr usize MAX_HABITAT_BARRIERS = 64;
/// Most points in one barrier polyline.
inline constexpr usize MAX_HABITAT_BARRIER_POINTS = 256;
/// Most removed proposals in one recipe.
inline constexpr usize MAX_HABITAT_REMOVED_SITES = 1024;
/// Largest number of proposed sites one rule may keep.
inline constexpr uint32 MAX_HABITAT_SITES_PER_RULE = 256;
/// Largest step between planning nodes, in terrain samples.
inline constexpr uint32 MAX_HABITAT_SAMPLE_STRIDE = 256;
/// Largest site spacing, gathering radius or corridor length, in metres.
inline constexpr float64 MAX_HABITAT_DISTANCE_METRES = 100000.0;
/// Largest population density, in animals per hectare.
inline constexpr float64 MAX_HABITAT_DENSITY_PER_HECTARE = 100000.0;
/// Largest authored capacity or population limit, in animals.
inline constexpr uint32 MAX_HABITAT_POPULATION = 1000000;
/// Largest extra cost of crossing unsuitable ground, as a multiple of the distance.
inline constexpr float64 MAX_HABITAT_RELUCTANCE = 100.0;
/// Density of a new site rule, in animals per hectare.
inline constexpr float64 DEFAULT_HABITAT_DENSITY_PER_HECTARE = 1;
/// Spacing of a new site rule, in metres.
inline constexpr float64 DEFAULT_HABITAT_SPACING_METRES = 100;
/// Radius of a new site rule, in metres.
inline constexpr float64 DEFAULT_HABITAT_RADIUS_METRES = 50;
/// Proposed sites a new rule may keep.
inline constexpr uint32 DEFAULT_HABITAT_SITES_PER_RULE = 16;
/// Steepest slope a new species climbs, in degrees.
inline constexpr float64 DEFAULT_HABITAT_SLOPE_DEGREES = 45;
/// Extra cost of unsuitable ground for a new species, as a multiple of its length.
inline constexpr float64 DEFAULT_HABITAT_RELUCTANCE = 3;
/// Longest route of a new corridor rule, in metres.
inline constexpr float64 DEFAULT_HABITAT_CORRIDOR_METRES = 5000;
/// Maximum population of a new species.
inline constexpr uint32 DEFAULT_HABITAT_POPULATION = 100;
/// Mask of every season, for a rule that applies all year.
inline constexpr uint8 HABITAT_ALL_SEASONS = (1U << BIOME_SEASON_COUNT) - 1U;

/// @brief Input one habitat curve reads.
enum class HabitatFactorSource : uint8
{
    Field,         ///< An EG0 channel, named as in a biome definition ("terrain.slope").
    WaterDistance, ///< "water.distance": metres to the nearest water sample. Ignored while no water is bound.
    CoverFraction, ///< "cover.fraction": vegetation cover in [0, 1]. Ignored while no cover is bound.
    Biome,         ///< The profile's biome preferences; never the source of a curve.
};

/// @brief What animals use a site for.
enum class HabitatSiteKind : uint8
{
    Refuge,  ///< "refuge": shelter. Habitat counts as reachable when it connects to a refuge.
    Feeding, ///< "feeding": forage.
};

/// Number of values declared by HabitatSiteKind.
inline constexpr usize HABITAT_SITE_KIND_COUNT = static_cast<usize>(HabitatSiteKind::Feeding) + 1;

/// @brief One suitability curve of a species or site rule.
struct HabitatCurve final
{
    HabitatFactorSource Source = HabitatFactorSource::Field; ///< Input; never Biome.
    /// Units and points. Channel names the field for Source Field and is meaningless otherwise. Water distance is
    /// authored in metres; cover in unit_fraction or percent.
    BiomeSuitabilityCurve Curve{};
};

/// @brief How suitable one biome is for a species. Biomes that a nonempty list omits have suitability zero.
struct HabitatBiomePreference final
{
    BiomeIdentifier Biome{}; ///< Biome enabled by the bound classification.
    float64 Suitability = 1; ///< Suitability in [0, 1].
};

/// @brief Factors of a species or site rule. The smallest factor is the score, so it always names the limit.
struct HabitatSuitability final
{
    foundation::Array<HabitatCurve> Curves;           ///< At most one curve per input.
    foundation::Array<HabitatBiomePreference> Biomes; ///< Empty when biomes do not matter.
};

/// @brief Where a species shelters or feeds, and how many animals that ground supports.
struct HabitatSiteRule final
{
    BiomeIdentifier Id{};                           ///< Stable identity within the species; part of every site key.
    HabitatSiteKind Kind = HabitatSiteKind::Refuge; ///< Use of the site.
    uint8 Seasons = HABITAT_ALL_SEASONS;            ///< Bit per BiomeSeason in which the site is used; nonzero.
    /// Smallest score of a site's ground, in (0, 1]. The species minimum applies as well.
    float64 MinimumSuitability = 0.5;
    HabitatSuitability Suitability{}; ///< Extra factors beyond the species' own.
    float64 DensityPerHectare =
        DEFAULT_HABITAT_DENSITY_PER_HECTARE;                ///< Animals one hectare of fully suitable ground supports.
    float64 SpacingMetres = DEFAULT_HABITAT_SPACING_METRES; ///< Smallest distance between two sites of this rule.
    float64 RadiusMetres = DEFAULT_HABITAT_RADIUS_METRES;   ///< Distance from which a site draws its ground.
    uint32 MaximumSites =
        DEFAULT_HABITAT_SITES_PER_RULE; ///< Most proposed sites, at least one. Authored sites are not counted.
};

/// @brief Ground a species can cross.
struct HabitatMovement final
{
    float64 MaximumSlopeDegrees = DEFAULT_HABITAT_SLOPE_DEGREES; ///< Steepest slope it climbs, in (0, 90).
    bool CanCrossWater = false;                                  ///< Whether water blocks it.
    /// Extra cost of ground with score zero, as a multiple of its length, in [0, MAX_HABITAT_RELUCTANCE]. Zero finds
    /// the shortest route; larger values keep routes on suitable ground.
    float64 Reluctance = DEFAULT_HABITAT_RELUCTANCE;
};

/// @brief A seasonal movement between two kinds of site.
struct HabitatCorridorRule final
{
    BiomeIdentifier Id{};                     ///< Stable identity within the species.
    BiomeSeason Season = BiomeSeason::Autumn; ///< Season the movement takes place in.
    BiomeIdentifier From{};                   ///< Site rule the movement starts from.
    BiomeIdentifier To{};                     ///< Site rule it leads to; the cheapest site to reach is chosen.
    float64 MaximumLengthMetres = DEFAULT_HABITAT_CORRIDOR_METRES; ///< Longest acceptable route.
};

/// @brief One species profile. Site and corridor rules are sets.
struct HabitatSpecies final
{
    BiomeIdentifier Id{};             ///< Stable identity within the recipe; part of every site key.
    BiomeDisplayName DisplayName{};   ///< Optional display name.
    float64 MinimumSuitability = 0.5; ///< Smallest score that counts as habitat, in (0, 1].
    HabitatSuitability Suitability{}; ///< General habitat factors.
    uint32 MaximumPopulation = DEFAULT_HABITAT_POPULATION; ///< Upper bound of the species' population limit.
    HabitatMovement Movement{};                            ///< Ground the species can cross.
    foundation::Array<HabitatSiteRule> Sites;              ///< Refuge and feeding rules; at least one refuge.
    foundation::Array<HabitatCorridorRule> Corridors;      ///< Seasonal movements.
};

/// @brief A site placed by hand. It survives every derivation, however the ground scores.
struct HabitatAuthoredSite final
{
    BiomeIdentifier Id{};      ///< Stable identity within the recipe; determines the site key.
    BiomeIdentifier Species{}; ///< Species that uses the site.
    BiomeIdentifier Site{};    ///< Site rule it belongs to.
    float64 XMetres = 0;       ///< World X.
    float64 ZMetres = 0;       ///< World Z.
    bool HasCapacity = false;  ///< Whether Capacity replaces the derived capacity.
    uint32 Capacity = 0;       ///< Authored capacity in animals.
};

/// @brief A rectangle in which no species, or none of the listed species, may be placed.
struct HabitatNoSpawnRegion final
{
    BiomeIdentifier Id{};                       ///< Stable identity within the recipe.
    foundation::Array<BiomeIdentifier> Species; ///< Affected species; empty means every species.
    float64 MinimumXMetres = 0;                 ///< Western bound, inclusive.
    float64 MinimumZMetres = 0;                 ///< Northern bound (World North is -Z), inclusive.
    float64 MaximumXMetres = 0;                 ///< Eastern bound, inclusive.
    float64 MaximumZMetres = 0;                 ///< Southern bound, inclusive.
};

/// @brief A World XZ position in metres.
struct HabitatPoint final
{
    float64 XMetres = 0; ///< World X.
    float64 ZMetres = 0; ///< World Z.
};

/// @brief A line that no species, or none of the listed species, may cross, such as a wall or a motorway.
struct HabitatBarrier final
{
    BiomeIdentifier Id{};                       ///< Stable identity within the recipe.
    foundation::Array<BiomeIdentifier> Species; ///< Blocked species; empty means every species.
    foundation::Array<HabitatPoint> Points;     ///< Two or more points of an open polyline.
};

/// @brief How water is found in the terrain's drainage. A recipe without it leaves water to the caller.
struct HabitatDrainageWater final
{
    float64 MinimumUpslopeHectares = 0; ///< A stream runs where at least this area drains through; zero for none.
    float64 MinimumDepthMetres = 0;     ///< A lake stands where the filled ground is this much higher; zero for none.
};

/// @brief Authored species, sites and constraints of one terrain. Every array is a set ordered by ID when written.
struct HabitatRecipe final
{
    BiomeIdentifier Id{};          ///< Recipe identity.
    uint32 Revision = 1;           ///< Author revision, at least one; not part of the plan digest.
    uint32 Seed = 0;               ///< Chooses among equally suitable sites and derives the site keys.
    uint32 SampleStride = 1;       ///< Terrain samples between planning nodes, in [1, MAX_HABITAT_SAMPLE_STRIDE].
    bool HasDrainageWater = false; ///< Whether Water is authored.
    HabitatDrainageWater DrainageWater{};                 ///< Water derived from drainage.
    foundation::Array<HabitatSpecies> Species;            ///< Profiles; an empty recipe yields an empty plan.
    foundation::Array<HabitatAuthoredSite> AuthoredSites; ///< Sites placed by hand.
    foundation::Array<HabitatNoSpawnRegion> NoSpawn;      ///< Regions kept free of sites.
    foundation::Array<HabitatBarrier> Barriers;           ///< Lines that block movement.
    foundation::Array<uint64> RemovedSites;               ///< Keys of proposals the author removed.
};

/// Source spelling of a curve input, for example "terrain.slope" or "water.distance".
[[nodiscard]] std::string_view GetHabitatCurveName(const HabitatCurve& curve) noexcept;
/// Source spelling of a site kind, for example "refuge".
[[nodiscard]] std::string_view GetHabitatSiteKindName(HabitatSiteKind kind) noexcept;
/// Parse a site kind spelling; false and outKind unchanged for an unknown name.
[[nodiscard]] bool TryParseHabitatSiteKind(std::string_view name, HabitatSiteKind& outKind) noexcept;
/// Whether the mask of a site rule contains a season.
[[nodiscard]] LUDUS_INLINE constexpr bool IsHabitatSeasonIncluded(uint8 seasons, BiomeSeason season) noexcept
{
    return ((static_cast<uint32>(seasons) >> static_cast<uint32>(season)) & 1U) != 0;
}
/// Whether any species reads water: through a curve, or because water blocks its movement.
[[nodiscard]] bool IsHabitatWaterUsed(const HabitatRecipe& recipe) noexcept;

/// Characters of a written site key.
inline constexpr usize HABITAT_SITE_KEY_CHARACTERS = 16;
/// Text of a site key: 16 lowercase hexadecimal digits.
using HabitatSiteKeyText = foundation::StaticString<HABITAT_SITE_KEY_CHARACTERS>;
/// Source spelling of a site key.
[[nodiscard]] HabitatSiteKeyText GetHabitatSiteKeyText(uint64 key) noexcept;
/// Parse a site key spelling; false and outKey unchanged unless text is exactly 16 lowercase hexadecimal digits.
[[nodiscard]] bool TryParseHabitatSiteKey(std::string_view text, uint64& outKey) noexcept;

/// @brief Validate a recipe on its own; biome names are checked when a classification is bound.
///
/// Findings target BiomePropertyKind::Recipe, name the property (for example
/// "species[red_deer].sites[thicket].radius_metres") and describe the next step. Authoring order does not matter.
/// @param recipe Recipe to check.
/// @param outDiagnostics Replaced on success; empty when the recipe is valid.
/// @return Success when validation ran; InvalidArgument when a set exceeds its bound; AllocationFailed otherwise.
[[nodiscard]] BiomeStatus ValidateHabitatRecipe(const HabitatRecipe& recipe, BiomeDiagnostics& outDiagnostics) noexcept;

/// @brief Read a habitat recipe source.
///
/// Structure is checked here; references, ranges and duplicates are left to ValidateHabitatRecipe, so an Editor can
/// load and explain an invalid recipe.
/// @param text UTF-8 JSON, at most MAX_BIOME_SOURCE_BYTES.
/// @param outRecipe Written only on success, with its sets in source order.
/// @param outReport Always written; Failure names the JSON property and a next step on failure.
/// @return InvalidSource for malformed text, an unknown member or an unsupported schema; CapacityExceeded beyond a
/// bound; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus
TryReadHabitatRecipeSource(std::string_view text, HabitatRecipe& outRecipe, BiomeSourceReport& outReport) noexcept;

/// @brief Write a recipe as canonical JSON: sets ordered by ID, two-space indentation and a final newline.
/// @param recipe Any recipe with finite numbers; valid recipes that differ only in set order produce equal bytes.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for a non-finite number or invalid UTF-8; AllocationFailed when storage is unavailable.
[[nodiscard]] BiomeStatus TryWriteHabitatRecipeSource(const HabitatRecipe& recipe,
                                                      foundation::Array<uint8>& outBytes) noexcept;
} // namespace ludus::content::procedural
