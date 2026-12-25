#pragma once

// Environment generation slice EG1: data-only biome definitions and project palettes.
//
// A biome definition names a stable identity and revision, unit-aware suitability curves over the EG0 shared fields,
// transition widths to neighbouring biomes and typed palette slots (materials, species, rock variants and optional
// seasonal appearances). A project palette binds those slots to the project's own resource IDs, so the same
// definition can drive different art without a fork. Definitions hold no placement: the foliage cooker keeps it.
// Contract: docs/architecture/environment-generation.md#biome-definitions-eg1-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Current schema version of biome definition sources; readers upgrade every older supported schema.
inline constexpr uint32 BIOME_DEFINITION_SCHEMA_VERSION = 2;
/// Oldest biome definition schema the reader upgrades.
inline constexpr uint32 BIOME_DEFINITION_OLDEST_SCHEMA_VERSION = 1;
/// Current schema version of project biome palette sources.
inline constexpr uint32 BIOME_PALETTE_SCHEMA_VERSION = 1;
/// Version of the canonical digest encoding of definitions, libraries and palettes.
inline constexpr uint32 BIOME_DIGEST_ENCODING_VERSION = 1;

/// Most suitability curves in one definition: one per EG0 channel.
inline constexpr usize MAX_BIOME_CURVES = ENVIRONMENT_FIELD_CHANNEL_COUNT;
/// Most control points in one suitability curve.
inline constexpr usize MAX_BIOME_CURVE_POINTS = 16;
/// Most neighbour transitions in one definition.
inline constexpr usize MAX_BIOME_TRANSITIONS = 16;
/// Most palette slots in one definition.
inline constexpr usize MAX_BIOME_SLOTS = 16;
/// Seasons a definition can vary its appearance over.
inline constexpr usize BIOME_SEASON_COUNT = 4;
/// Most definitions in one library or project.
inline constexpr usize MAX_BIOME_LIBRARY_DEFINITIONS = 256;
/// Most slot bindings in one project palette.
inline constexpr usize MAX_BIOME_PALETTE_BINDINGS = 1024;
/// Most weighted assets bound to one slot.
inline constexpr usize MAX_BIOME_BINDING_ASSETS = 8;
/// Most project resources one palette check considers.
inline constexpr usize MAX_BIOME_INVENTORY_ASSETS = usize{1} << 16;
/// Most diagnostics one validation reports; later findings are counted but not stored.
inline constexpr usize MAX_BIOME_DIAGNOSTICS = 256;
/// Index value of a diagnostic field that names no element.
inline constexpr usize BIOME_NO_INDEX = static_cast<usize>(-1);
/// Largest transition width, in metres (100 km).
inline constexpr float64 MAX_BIOME_TRANSITION_WIDTH_METRES = 100000.0;
/// Largest authored relative weight of a definition.
inline constexpr float64 MAX_BIOME_WEIGHT = 1000000.0;
/// Largest density limit of a placed slot, in placements per square metre.
inline constexpr float64 MAX_BIOME_DENSITY_PER_SQUARE_METRE = 1000.0;
/// Largest relative weight of one bound asset.
inline constexpr uint32 MAX_BIOME_ASSET_WEIGHT = 1000000;

/// Bytes of a biome, slot or palette identifier.
inline constexpr usize MAX_BIOME_IDENTIFIER_BYTES = MAX_ENVIRONMENT_IDENTIFIER_BYTES;
/// Bytes of a definition's display name.
inline constexpr usize MAX_BIOME_DISPLAY_NAME_BYTES = 128;
/// Bytes of a diagnostic's property path.
inline constexpr usize MAX_BIOME_PROPERTY_PATH_BYTES = 192;
/// Bytes of a project catalog kind name, for example "material" or "mesh".
inline constexpr usize MAX_BIOME_CATALOG_KIND_BYTES = 32;

/// @brief Stable lowercase identifier: a letter, then letters, digits, '_', '.' or '-'.
///
/// Shares the EG0 identifier capacity, so field rule names and biome IDs use one instantiation.
using BiomeIdentifier = EnvironmentIdentifier;
/// Human-readable definition name; never used for identity.
using BiomeDisplayName = foundation::StaticString<MAX_BIOME_DISPLAY_NAME_BYTES>;
/// Path of the offending property inside a definition or palette, for example "suitability[terrain.slope]".
using BiomePropertyPath = foundation::StaticString<MAX_BIOME_PROPERTY_PATH_BYTES>;
/// Kind of a project catalog resource as the project's asset catalog spells it.
using BiomeCatalogKind = foundation::StaticString<MAX_BIOME_CATALOG_KIND_BYTES>;

/// @brief Units in which a suitability curve's control-point values are authored.
///
/// Each unit measures one EG0 dimension. A curve is compatible with a channel when the unit's dimension equals
/// GetEnvironmentFieldChannelUnits; non-canonical units (degrees, percent) are converted exactly at evaluation.
enum class BiomeCurveUnits : uint8
{
    Metres,                    ///< Metres; canonical for elevation and relief.
    RiseOverRun,               ///< Rise over run; canonical for slope.
    SlopeDegrees,              ///< Slope angle in degrees in [0, 90); converts to rise over run.
    RadiansClockwiseFromNorth, ///< Radians clockwise from North in [0, 2*pi]; canonical for aspect.
    DegreesClockwiseFromNorth, ///< Degrees clockwise from North in [0, 360]; converts to radians.
    InverseMetres,             ///< Inverse metres; canonical for curvature.
    UnitFraction,              ///< Fraction in [0, 1]; canonical for exposure, wetness, humidity and cloud cover.
    Percent,                   ///< Percent in [0, 100]; converts to a fraction.
    SampleCount,               ///< Upslope sample count, at least one; canonical for drainage accumulation.
    DegreesCelsius,            ///< Degrees Celsius; canonical for temperature.
    MillimetresPerHour,        ///< Millimetres per hour, nonnegative; canonical for precipitation.
    MetresPerSecond,           ///< Metres per second; canonical for wind components.
};

/// Number of values declared by BiomeCurveUnits.
inline constexpr usize BIOME_CURVE_UNITS_COUNT = static_cast<usize>(BiomeCurveUnits::MetresPerSecond) + 1;

/// @brief Kind of project asset a palette slot accepts.
enum class BiomeAssetKind : uint8
{
    Material,           ///< A ground surface material; catalog kind "material".
    Species,            ///< A vegetation species; catalog kind "species" or, until species assets exist, "mesh".
    RockVariant,        ///< A rock or scree mesh; catalog kind "mesh".
    SeasonalAppearance, ///< A material that replaces the ground appearance in one season; catalog kind "material".
};

/// Number of values declared by BiomeAssetKind.
inline constexpr usize BIOME_ASSET_KIND_COUNT = static_cast<usize>(BiomeAssetKind::SeasonalAppearance) + 1;

/// @brief Season of an optional appearance variant.
enum class BiomeSeason : uint8
{
    Spring, ///< "spring".
    Summer, ///< "summer".
    Autumn, ///< "autumn".
    Winter, ///< "winter".
};

/// @brief One control point: suitability in [0, 1] at a value in the curve's units.
struct BiomeCurvePoint final
{
    float64 Value = 0;       ///< Field value in the curve's units; points ascend, with at most two equal (a step).
    float64 Suitability = 0; ///< Suitability multiplier in [0, 1].
};

/// @brief Piecewise-linear suitability over one EG0 field channel.
///
/// Between points the suitability is linear in the authored units. Below the first and above the last point it
/// holds the end value. A pair of points with equal values is a step; at the step the larger suitability applies,
/// so a range written with hard edges includes both bounds.
struct BiomeSuitabilityCurve final
{
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;   ///< Field the curve reads.
    BiomeCurveUnits Units = BiomeCurveUnits::Metres;                        ///< Units of every point value.
    foundation::FixedArray<BiomeCurvePoint, MAX_BIOME_CURVE_POINTS> Points; ///< Two or more points.
};

/// @brief Blend width toward one compatible neighbouring biome.
///
/// When two definitions name each other with different widths, the classifier uses the larger.
struct BiomeTransition final
{
    BiomeIdentifier Neighbour{}; ///< Neighbouring definition ID.
    float64 WidthMetres = 0;     ///< Blend width in metres, in [0, MAX_BIOME_TRANSITION_WIDTH_METRES].
};

/// @brief A typed palette reference; a project palette binds it to project assets.
struct BiomePaletteSlot final
{
    BiomeIdentifier Id{};                           ///< Slot ID, unique within the definition.
    BiomeAssetKind Kind = BiomeAssetKind::Material; ///< Accepted asset kind.
    /// Most placements per square metre for Species and RockVariant slots; zero means no limit. Material and
    /// SeasonalAppearance slots place nothing and must keep zero.
    float64 DensityLimitPerSquareMetre = 0;
};

/// @brief A seasonal appearance: the SeasonalAppearance slot used in one season.
struct BiomeSeasonalVariant final
{
    BiomeSeason Season = BiomeSeason::Spring; ///< Season, unique within the definition.
    BiomeIdentifier Slot{};                   ///< A SeasonalAppearance slot of the (resolved) definition.
};

/// @brief One data-only biome definition. Copyable and allocation-free.
///
/// Curves, transitions, slots and seasons are sets: their order carries no meaning, and the canonical writer and
/// digests order them by channel, neighbour, slot ID and season. Curve points are ordered by value.
struct BiomeDefinition final
{
    BiomeIdentifier Id{};           ///< Stable identity, unique within a library.
    uint32 Revision = 1;            ///< Author revision, at least one; increases with every published change.
    BiomeDisplayName DisplayName{}; ///< Optional display name.
    /// Optional base definition. The base's curves, transitions, slots and seasons apply unless this definition
    /// names the same channel, neighbour, slot or season. Bases must not form a cycle.
    BiomeIdentifier Base{};
    float64 Weight = 1;                ///< Nonnegative relative weight, at most MAX_BIOME_WEIGHT.
    float64 TransitionWidthMetres = 0; ///< Default blend width toward a neighbour not listed in Transitions.
    foundation::FixedArray<BiomeSuitabilityCurve, MAX_BIOME_CURVES> Suitability; ///< One curve per channel.
    foundation::FixedArray<BiomeTransition, MAX_BIOME_TRANSITIONS> Transitions;  ///< Compatible neighbours.
    foundation::FixedArray<BiomePaletteSlot, MAX_BIOME_SLOTS> Slots;             ///< Typed palette references.
    foundation::FixedArray<BiomeSeasonalVariant, BIOME_SEASON_COUNT> Seasons;    ///< Optional seasonal appearances.
};

/// @brief One weighted project asset bound to a slot.
struct BiomePaletteAsset final
{
    content::ResourceId Resource{}; ///< Project catalog resource ID, for example "mesh/<uuid>".
    uint32 Weight = 1;              ///< Relative weight in [1, MAX_BIOME_ASSET_WEIGHT].
};

/// @brief The project assets bound to one slot of one definition.
struct BiomePaletteBinding final
{
    BiomeIdentifier Biome{};                                                    ///< Definition ID.
    BiomeIdentifier Slot{};                                                     ///< Slot ID of the resolved definition.
    foundation::FixedArray<BiomePaletteAsset, MAX_BIOME_BINDING_ASSETS> Assets; ///< One or more assets.
};

/// @brief A project's art for a biome library. Bindings are a set ordered canonically by (biome, slot).
struct BiomePalette final
{
    BiomeIdentifier Id{};                            ///< Palette identity.
    uint32 Revision = 1;                             ///< Author revision, at least one.
    foundation::Array<BiomePaletteBinding> Bindings; ///< Up to MAX_BIOME_PALETTE_BINDINGS bindings.
};

/// @brief One resource of the project's asset catalog, as a palette check sees it.
struct BiomeAssetRecord final
{
    content::ResourceId Resource{}; ///< Catalog resource ID.
    BiomeCatalogKind Kind{};        ///< Catalog kind, for example "material" or "mesh".
};

/// @brief Status of biome operations.
enum class BiomeStatus : uint8
{
    Success,          ///< Completed; the outputs are written.
    InvalidArgument,  ///< A view, index or argument violates its contract; outputs unchanged.
    CapacityExceeded, ///< A bounded capacity would be exceeded; outputs unchanged.
    InvalidSource,    ///< A source is malformed or semantically invalid; see the diagnostics.
    AllocationFailed, ///< Storage could not be allocated; outputs unchanged.
};

/// @brief What a diagnostic found.
enum class BiomeDiagnosticCode : uint8
{
    MalformedSource,     ///< The source text is not a valid definition or palette document.
    UnsupportedSchema,   ///< The source schema is newer than this build or older than the oldest upgrade.
    InvalidIdentifier,   ///< An identifier is empty, too long or uses characters outside the identifier set.
    DuplicateIdentifier, ///< Two definitions, curves, points, transitions, slots, seasons or bindings collide.
    MissingReference,    ///< A base, neighbour, slot or biome names nothing in the library.
    DependencyCycle,     ///< Base definitions form a cycle.
    InvalidCurve,        ///< A curve has too few points, unordered points or suitability outside [0, 1].
    IncompatibleUnits,   ///< A curve's units measure a different dimension from its field.
    InvalidValue,        ///< A number is not finite or lies outside its documented range.
    MissingBinding,      ///< A palette leaves a slot of a covered biome unbound.
    MissingAsset,        ///< A bound resource is absent from the project's asset catalog.
    IncompatibleAsset,   ///< A bound resource or seasonal slot has a kind the slot does not accept.
};

/// @brief A concrete repair. TryApplyBiomeDefinitionRepair and TryApplyBiomePaletteRepair perform it.
enum class BiomeRepairKind : uint8
{
    None,             ///< No automatic repair; the message names the next step.
    SortCurvePoints,  ///< Order the curve's points by value. Loses no authored data.
    ClampValue,       ///< Clamp the named number into its range.
    ConvertUnits,     ///< Set the curve's units to Replacement, keeping its point values for the author to check.
    RenameIdentifier, ///< Rename the named definition or slot to Replacement.
    RemoveEntry,      ///< Remove the named curve, point, transition, slot, season or binding.
    ClearBase,        ///< Remove the definition's base reference.
    SetReference,     ///< Set the named base, neighbour, slot or biome reference to Replacement.
    ReplaceAsset,     ///< Bind Replacement in place of the named resource.
    BindSlot,         ///< Add a binding of the named slot to Replacement.
};

/// @brief The property a diagnostic names; a repair changes exactly this property.
enum class BiomePropertyKind : uint8
{
    Definition,            ///< A whole definition, for example a duplicate ID across the library.
    Id,                    ///< BiomeDefinition::Id.
    Revision,              ///< BiomeDefinition::Revision.
    Base,                  ///< BiomeDefinition::Base.
    Weight,                ///< BiomeDefinition::Weight.
    TransitionWidth,       ///< BiomeDefinition::TransitionWidthMetres.
    Curve,                 ///< One suitability curve (Item).
    CurveUnits,            ///< A curve's units (Item).
    CurvePoints,           ///< A curve's point order or count (Item).
    CurvePointValue,       ///< One point's value (Item, SubItem).
    CurvePointSuitability, ///< One point's suitability (Item, SubItem).
    Transition,            ///< One transition (Item).
    TransitionWidthEntry,  ///< One transition's width (Item).
    Slot,                  ///< One slot's ID (Item).
    SlotDensity,           ///< One slot's density limit (Item).
    Season,                ///< One seasonal variant (Item).
    SeasonSlot,            ///< One seasonal variant's slot reference (Item).
    Recipe,                ///< A property of a classification or habitat recipe; the diagnostic's Property names it.
    PaletteId,             ///< BiomePalette::Id.
    PaletteRevision,       ///< BiomePalette::Revision.
    Binding,               ///< One binding (Element), or a missing binding of (Biome, Slot).
    BindingBiome,          ///< One binding's biome reference (Element).
    BindingSlot,           ///< One binding's slot reference (Element).
    Asset,                 ///< One bound asset's resource (Element, Item).
    AssetWeight,           ///< One bound asset's weight (Element, Item).
};

/// @brief Offered repair of one diagnostic.
struct BiomeRepair final
{
    BiomeRepairKind Kind = BiomeRepairKind::None; ///< What the repair does.
    /// Whether the repair changes or removes authored data. An editor confirms such a repair, naming what changes,
    /// with Cancel as the default; a repair without this flag may be applied automatically.
    bool IsConfirmationRequired = false;
    content::ResourceId Replacement{};  ///< New identifier, units name or resource, depending on Kind.
    content::MessageText Description{}; ///< One sentence naming exactly what the repair changes.
};

/// @brief One finding of a validation or read, with the offending property and a compatible repair.
struct BiomeDiagnostic final
{
    BiomeDiagnosticCode Code = BiomeDiagnosticCode::MalformedSource; ///< What was found.
    BiomePropertyKind Target = BiomePropertyKind::Definition;        ///< Offending property kind.
    BiomeIdentifier Biome{};        ///< Owning definition, or the binding's biome; empty for a palette-wide finding.
    BiomeIdentifier Slot{};         ///< Slot the finding concerns, when any.
    BiomePropertyPath Property{};   ///< Offending property, for example "suitability[terrain.slope].points[2]".
    content::MessageText Message{}; ///< What is wrong, with the counts or inputs involved.
    BiomeRepair Repair{};           ///< Offered repair.
    /// Index of the definition in the validated view or of the binding in the palette; BIOME_NO_INDEX when none.
    usize Element = BIOME_NO_INDEX;
    usize Item =
        BIOME_NO_INDEX; ///< Index of the curve, transition, slot, season or asset within it; BIOME_NO_INDEX when none.
    usize SubItem = BIOME_NO_INDEX; ///< Index of the curve point; BIOME_NO_INDEX when none.
};

/// @brief Bounded diagnostics of one validation, sorted canonically so their order never depends on authoring order.
struct BiomeDiagnostics final
{
    foundation::Array<BiomeDiagnostic> Items; ///< At most MAX_BIOME_DIAGNOSTICS findings.
    usize OmittedCount = 0;                   ///< Findings beyond the bound.
};

/// Canonical source spelling of a curve unit, for example "slope_degrees".
[[nodiscard]] std::string_view GetBiomeCurveUnitsName(BiomeCurveUnits units) noexcept;
/// Parse a canonical curve unit spelling; false and outUnits unchanged for an unknown name.
[[nodiscard]] bool TryParseBiomeCurveUnits(std::string_view name, BiomeCurveUnits& outUnits) noexcept;
/// EG0 units a curve unit measures after conversion.
[[nodiscard]] EnvironmentFieldUnits GetBiomeCurveUnitsDimension(BiomeCurveUnits units) noexcept;
/// The canonical curve unit of an EG0 dimension; false for categorical flow directions, which take no curve.
[[nodiscard]] bool TryGetBiomeCanonicalCurveUnits(EnvironmentFieldUnits dimension, BiomeCurveUnits& outUnits) noexcept;
/// Whether a curve in these units may read the channel.
[[nodiscard]] bool IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel channel, BiomeCurveUnits units) noexcept;
/// Parse an EG0 channel name such as "terrain.slope"; false and outChannel unchanged for an unknown name.
[[nodiscard]] bool TryParseEnvironmentFieldChannelName(std::string_view name,
                                                       EnvironmentFieldChannel& outChannel) noexcept;
/// Source spelling of an asset kind, for example "rock_variant".
[[nodiscard]] std::string_view GetBiomeAssetKindName(BiomeAssetKind kind) noexcept;
/// Parse an asset kind spelling; false and outKind unchanged for an unknown name.
[[nodiscard]] bool TryParseBiomeAssetKind(std::string_view name, BiomeAssetKind& outKind) noexcept;
/// Whether a project catalog kind can fill a slot of this kind.
[[nodiscard]] bool IsBiomeCatalogKindAccepted(BiomeAssetKind kind, std::string_view catalogKind) noexcept;
/// Source spelling of a season, for example "winter".
[[nodiscard]] std::string_view GetBiomeSeasonName(BiomeSeason season) noexcept;
/// Parse a season spelling; false and outSeason unchanged for an unknown name.
[[nodiscard]] bool TryParseBiomeSeason(std::string_view name, BiomeSeason& outSeason) noexcept;
/// Whether text is a valid biome, slot or palette identifier.
[[nodiscard]] bool IsBiomeIdentifier(std::string_view text) noexcept;

/// @brief Suitability of a curve at a field sample.
/// @param curve A curve that passes validation.
/// @param canonicalValue The sample in the channel's EG0 units, as EnvironmentFieldSet produces it.
/// @return Suitability in [0, 1]; zero for an empty curve or a non-finite sample.
[[nodiscard]] float64 EvaluateBiomeSuitability(const BiomeSuitabilityCurve& curve, float64 canonicalValue) noexcept;

/// @brief Flatten a definition over its base chain.
///
/// Applies each base from the root of the chain outward; a definition's own curve, transition, slot or season
/// replaces the base's entry with the same channel, neighbour, slot ID or season. Id, revision, name, weight and
/// width are the definition's own. Base of the result is empty.
/// @param definitions Library in any order; the IDs must be unique and the chain finite.
/// @param index Definition to flatten.
/// @param outResolved Written only on success.
/// @return InvalidArgument for a bad index; InvalidSource for a missing base or a cycle; CapacityExceeded when the
/// merged sets exceed a bound.
[[nodiscard]] BiomeStatus TryResolveBiomeDefinition(foundation::BorrowedView<const BiomeDefinition> definitions,
                                                    usize index,
                                                    BiomeDefinition& outResolved) noexcept;

/// @brief Validate a library of definitions together, including bases, neighbours and seasonal slots.
///
/// Every finding names its definition, property and an offered repair. The order of the definitions and of their
/// sets does not affect the findings or their order.
/// @param definitions Library; at most MAX_BIOME_LIBRARY_DEFINITIONS.
/// @param outDiagnostics Replaced on success; empty when the library is valid.
/// @return Success when validation ran (inspect the diagnostics); InvalidArgument or AllocationFailed otherwise.
[[nodiscard]] BiomeStatus ValidateBiomeLibrary(foundation::BorrowedView<const BiomeDefinition> definitions,
                                               BiomeDiagnostics& outDiagnostics) noexcept;

/// @brief Validate a project palette against its library and the project's asset catalog.
///
/// A palette covers a biome when it binds at least one of its slots; every slot of a covered biome's resolved
/// definition must then be bound to existing assets of an accepted kind. A missing or incompatible asset offers the
/// first compatible catalog resource in resource ID order.
/// @param definitions A library; library findings are reported by ValidateBiomeLibrary, not here.
/// @param palette The project palette.
/// @param inventory The project's catalog resources; at most MAX_BIOME_INVENTORY_ASSETS.
/// @param outDiagnostics Replaced on success; empty when the palette is valid.
/// @return Success when validation ran; InvalidArgument or AllocationFailed otherwise.
[[nodiscard]] BiomeStatus ValidateBiomePalette(foundation::BorrowedView<const BiomeDefinition> definitions,
                                               const BiomePalette& palette,
                                               foundation::BorrowedView<const BiomeAssetRecord> inventory,
                                               BiomeDiagnostics& outDiagnostics) noexcept;

/// @brief Apply a definition diagnostic's repair.
/// @param diagnostic A diagnostic from ValidateBiomeLibrary over the same, unchanged library.
/// @param inoutDefinitions The library the diagnostic indexes.
/// @return InvalidArgument when the repair is None, belongs to a palette or no longer matches; the library is then
/// unchanged.
[[nodiscard]] BiomeStatus TryApplyBiomeDefinitionRepair(const BiomeDiagnostic& diagnostic,
                                                        foundation::Array<BiomeDefinition>& inoutDefinitions) noexcept;

/// @brief Apply a palette diagnostic's repair.
/// @param diagnostic A diagnostic from ValidateBiomePalette over the same, unchanged palette.
/// @param inoutPalette The palette the diagnostic indexes.
/// @return InvalidArgument when the repair is None, belongs to a definition or no longer matches; CapacityExceeded
/// when a binding cannot be added. The palette is unchanged on failure.
[[nodiscard]] BiomeStatus TryApplyBiomePaletteRepair(const BiomeDiagnostic& diagnostic,
                                                     BiomePalette& inoutPalette) noexcept;

/// @brief Order a definition's sets canonically: curves by channel, transitions by neighbour, slots by ID and seasons
/// by season. Curve points keep their order, which is meaningful.
void SortBiomeDefinition(BiomeDefinition& inoutDefinition) noexcept;
/// @brief Order a palette's bindings by (biome, slot) and each binding's assets by resource ID.
void SortBiomePalette(BiomePalette& inoutPalette) noexcept;

/// @brief Digest of a definition's canonical encoding; independent of the order of its sets.
/// @return SHA-256 of BIOME_DIGEST_ENCODING_VERSION and every field in canonical order, or the empty-sequence digest
/// if encoding storage cannot be allocated.
[[nodiscard]] GenerationDigest ComputeBiomeDefinitionDigest(const BiomeDefinition& definition) noexcept;
/// @brief Digest of a library: definition digests ordered by ID. Independent of definition order.
[[nodiscard]] GenerationDigest
ComputeBiomeLibraryDigest(foundation::BorrowedView<const BiomeDefinition> definitions) noexcept;
/// @brief Digest of a palette's canonical encoding; independent of binding and asset order.
[[nodiscard]] GenerationDigest ComputeBiomePaletteDigest(const BiomePalette& palette) noexcept;
} // namespace ludus::content::procedural
