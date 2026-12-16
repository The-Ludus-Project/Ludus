// EG1 biome definitions: spellings, unit conversion, suitability evaluation, base resolution, canonical order and
// digests. Validation and repairs live in biome_validation.cpp; JSON in biome_source.cpp.
#include <ludus/content/procedural/biome/biome_definition.h>

#include "internal/biome_order.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;

/// Degrees in a half turn, for degree and radian conversion.
constexpr float64 DEGREES_PER_HALF_TURN = 180.0;
/// Percent per unit fraction.
constexpr float64 PERCENT_PER_UNIT = 100.0;

struct CurveUnitsEntry final
{
    BiomeCurveUnits Units;
    std::string_view Name;
    EnvironmentFieldUnits Dimension;
};

constexpr CurveUnitsEntry CURVE_UNITS[] = {
    { .Units = BiomeCurveUnits::Metres, .Name = "metres", .Dimension = EnvironmentFieldUnits::Metres },
    { .Units = BiomeCurveUnits::RiseOverRun, .Name = "rise_over_run", .Dimension = EnvironmentFieldUnits::RiseOverRun },
    {
        .Units = BiomeCurveUnits::SlopeDegrees,
        .Name = "slope_degrees",
        .Dimension = EnvironmentFieldUnits::RiseOverRun,
    },
    {
        .Units = BiomeCurveUnits::RadiansClockwiseFromNorth,
        .Name = "radians_clockwise_from_north",
        .Dimension = EnvironmentFieldUnits::RadiansClockwiseFromNorth,
    },
    {
        .Units = BiomeCurveUnits::DegreesClockwiseFromNorth,
        .Name = "degrees_clockwise_from_north",
        .Dimension = EnvironmentFieldUnits::RadiansClockwiseFromNorth,
    },
    {
        .Units = BiomeCurveUnits::InverseMetres,
        .Name = "inverse_metres",
        .Dimension = EnvironmentFieldUnits::InverseMetres,
    },
    {
        .Units = BiomeCurveUnits::UnitFraction,
        .Name = "unit_fraction",
        .Dimension = EnvironmentFieldUnits::UnitFraction,
    },
    { .Units = BiomeCurveUnits::Percent, .Name = "percent", .Dimension = EnvironmentFieldUnits::UnitFraction },
    { .Units = BiomeCurveUnits::SampleCount, .Name = "sample_count", .Dimension = EnvironmentFieldUnits::SampleCount },
    {
        .Units = BiomeCurveUnits::DegreesCelsius,
        .Name = "degrees_celsius",
        .Dimension = EnvironmentFieldUnits::DegreesCelsius,
    },
    {
        .Units = BiomeCurveUnits::MillimetresPerHour,
        .Name = "millimetres_per_hour",
        .Dimension = EnvironmentFieldUnits::MillimetresPerHour,
    },
    {
        .Units = BiomeCurveUnits::MetresPerSecond,
        .Name = "metres_per_second",
        .Dimension = EnvironmentFieldUnits::MetresPerSecond,
    },
};
static_assert(sizeof(CURVE_UNITS) / sizeof(CURVE_UNITS[0]) == BIOME_CURVE_UNITS_COUNT, "every unit is spelled");

constexpr std::string_view ASSET_KIND_NAMES[] = {"material", "species", "rock_variant", "seasonal_appearance"};
static_assert(sizeof(ASSET_KIND_NAMES) / sizeof(ASSET_KIND_NAMES[0]) == BIOME_ASSET_KIND_COUNT, "every kind");

constexpr std::string_view SEASON_NAMES[] = {"spring", "summer", "autumn", "winter"};
static_assert(sizeof(SEASON_NAMES) / sizeof(SEASON_NAMES[0]) == BIOME_SEASON_COUNT, "every season is spelled");

/// Catalog kinds of the project asset catalog that slots accept.
constexpr std::string_view CATALOG_MATERIAL = "material";
constexpr std::string_view CATALOG_MESH = "mesh";
constexpr std::string_view CATALOG_SPECIES = "species";

/// Convert a canonical EG0 sample into the curve's authored units.
[[nodiscard]] float64 ConvertToAuthoredUnits(BiomeCurveUnits units, float64 canonicalValue) noexcept
{
    switch (units)
    {
        case BiomeCurveUnits::SlopeDegrees:
            return math::Atan2(canonicalValue, 1.0) * DEGREES_PER_HALF_TURN / math::kPi;
        case BiomeCurveUnits::DegreesClockwiseFromNorth:
            return canonicalValue * DEGREES_PER_HALF_TURN / math::kPi;
        case BiomeCurveUnits::Percent:
            return canonicalValue * PERCENT_PER_UNIT;
        default:
            return canonicalValue;
    }
}

void WriteText(GenerationByteWriter& inoutWriter, std::string_view text) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(text.size()));
    for (const char character : text)
    {
        inoutWriter.WriteUInt8(static_cast<uint8>(character));
    }
}

void WriteNumber(GenerationByteWriter& inoutWriter, float64 value) noexcept
{
    // Negative zero encodes as positive zero so equal authored values digest equally.
    const float64 normalized = value == 0.0 ? 0.0 : value;
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(normalized));
}

void EncodeDefinition(const BiomeDefinition& definition, GenerationByteWriter& inoutWriter) noexcept
{
    BiomeDefinition canonical = definition;
    SortBiomeDefinition(canonical);
    inoutWriter.WriteUInt32(BIOME_DIGEST_ENCODING_VERSION);
    WriteText(inoutWriter, canonical.Id.GetView());
    inoutWriter.WriteUInt32(canonical.Revision);
    WriteText(inoutWriter, canonical.DisplayName.GetView());
    WriteText(inoutWriter, canonical.Base.GetView());
    WriteNumber(inoutWriter, canonical.Weight);
    WriteNumber(inoutWriter, canonical.TransitionWidthMetres);
    inoutWriter.WriteUInt32(static_cast<uint32>(canonical.Suitability.GetSize()));
    for (const BiomeSuitabilityCurve& curve : canonical.Suitability)
    {
        WriteText(inoutWriter, GetEnvironmentFieldChannelName(curve.Channel));
        WriteText(inoutWriter, GetBiomeCurveUnitsName(curve.Units));
        inoutWriter.WriteUInt32(static_cast<uint32>(curve.Points.GetSize()));
        for (const BiomeCurvePoint& point : curve.Points)
        {
            WriteNumber(inoutWriter, point.Value);
            WriteNumber(inoutWriter, point.Suitability);
        }
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(canonical.Transitions.GetSize()));
    for (const BiomeTransition& transition : canonical.Transitions)
    {
        WriteText(inoutWriter, transition.Neighbour.GetView());
        WriteNumber(inoutWriter, transition.WidthMetres);
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(canonical.Slots.GetSize()));
    for (const BiomePaletteSlot& slot : canonical.Slots)
    {
        WriteText(inoutWriter, slot.Id.GetView());
        WriteText(inoutWriter, GetBiomeAssetKindName(slot.Kind));
        WriteNumber(inoutWriter, slot.DensityLimitPerSquareMetre);
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(canonical.Seasons.GetSize()));
    for (const BiomeSeasonalVariant& variant : canonical.Seasons)
    {
        WriteText(inoutWriter, GetBiomeSeasonName(variant.Season));
        WriteText(inoutWriter, variant.Slot.GetView());
    }
}

[[nodiscard]] GenerationDigest GetFailedDigest() noexcept
{
    return ComputeGenerationDigest({});
}

/// Index of the definition with this ID, or BIOME_NO_INDEX.
[[nodiscard]] usize FindDefinition(foundation::BorrowedView<const BiomeDefinition> definitions,
                                   std::string_view id) noexcept
{
    for (usize i = 0; i < definitions.GetSize(); ++i)
    {
        if (definitions[i].Id.GetView() == id)
        {
            return i;
        }
    }
    return BIOME_NO_INDEX;
}

template <typename ElementType, usize Capacity, typename MatchType>
[[nodiscard]] bool MergeEntry(foundation::FixedArray<ElementType, Capacity>& inoutEntries,
                              const ElementType& entry,
                              const MatchType& isSame) noexcept
{
    for (ElementType& existing : inoutEntries)
    {
        if (isSame(existing, entry) == true)
        {
            existing = entry;
            return true;
        }
    }
    return inoutEntries.TryAdd(entry);
}
} // namespace

std::string_view GetBiomeCurveUnitsName(BiomeCurveUnits units) noexcept
{
    const usize index = static_cast<usize>(units);
    return index < BIOME_CURVE_UNITS_COUNT ? CURVE_UNITS[index].Name : std::string_view{"unknown"};
}

bool TryParseBiomeCurveUnits(std::string_view name, BiomeCurveUnits& outUnits) noexcept
{
    for (const CurveUnitsEntry& entry : CURVE_UNITS)
    {
        if (entry.Name == name)
        {
            outUnits = entry.Units;
            return true;
        }
    }
    return false;
}

EnvironmentFieldUnits GetBiomeCurveUnitsDimension(BiomeCurveUnits units) noexcept
{
    const usize index = static_cast<usize>(units);
    return index < BIOME_CURVE_UNITS_COUNT ? CURVE_UNITS[index].Dimension : EnvironmentFieldUnits::Metres;
}

bool TryGetBiomeCanonicalCurveUnits(EnvironmentFieldUnits dimension, BiomeCurveUnits& outUnits) noexcept
{
    if (dimension == EnvironmentFieldUnits::CategoricalFlowDirection)
    {
        return false;
    }
    // The first spelling of each dimension is its canonical unit.
    for (const CurveUnitsEntry& entry : CURVE_UNITS)
    {
        if (entry.Dimension == dimension)
        {
            outUnits = entry.Units;
            return true;
        }
    }
    return false;
}

bool IsBiomeCurveUnitsCompatible(EnvironmentFieldChannel channel, BiomeCurveUnits units) noexcept
{
    const EnvironmentFieldUnits dimension = GetEnvironmentFieldChannelUnits(channel);
    return dimension != EnvironmentFieldUnits::CategoricalFlowDirection &&
           GetBiomeCurveUnitsDimension(units) == dimension;
}

bool TryParseEnvironmentFieldChannelName(std::string_view name, EnvironmentFieldChannel& outChannel) noexcept
{
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
        if (GetEnvironmentFieldChannelName(channel) == name)
        {
            outChannel = channel;
            return true;
        }
    }
    return false;
}

std::string_view GetBiomeAssetKindName(BiomeAssetKind kind) noexcept
{
    const usize index = static_cast<usize>(kind);
    return index < BIOME_ASSET_KIND_COUNT ? ASSET_KIND_NAMES[index] : std::string_view{"unknown"};
}

bool TryParseBiomeAssetKind(std::string_view name, BiomeAssetKind& outKind) noexcept
{
    for (usize index = 0; index < BIOME_ASSET_KIND_COUNT; ++index)
    {
        if (ASSET_KIND_NAMES[index] == name)
        {
            outKind = static_cast<BiomeAssetKind>(index);
            return true;
        }
    }
    return false;
}

bool IsBiomeCatalogKindAccepted(BiomeAssetKind kind, std::string_view catalogKind) noexcept
{
    switch (kind)
    {
        case BiomeAssetKind::Material:
        case BiomeAssetKind::SeasonalAppearance:
            return catalogKind == CATALOG_MATERIAL;
        case BiomeAssetKind::Species:
            return catalogKind == CATALOG_SPECIES || catalogKind == CATALOG_MESH;
        case BiomeAssetKind::RockVariant:
            return catalogKind == CATALOG_MESH;
    }
    return false;
}

std::string_view GetBiomeSeasonName(BiomeSeason season) noexcept
{
    const usize index = static_cast<usize>(season);
    return index < BIOME_SEASON_COUNT ? SEASON_NAMES[index] : std::string_view{"unknown"};
}

bool TryParseBiomeSeason(std::string_view name, BiomeSeason& outSeason) noexcept
{
    for (usize index = 0; index < BIOME_SEASON_COUNT; ++index)
    {
        if (SEASON_NAMES[index] == name)
        {
            outSeason = static_cast<BiomeSeason>(index);
            return true;
        }
    }
    return false;
}

bool IsBiomeIdentifier(std::string_view text) noexcept
{
    if (text.empty() == true || text.size() > MAX_BIOME_IDENTIFIER_BYTES || text[0] < 'a' || text[0] > 'z')
    {
        return false;
    }
    for (const char character : text)
    {
        const bool isLetter = character >= 'a' && character <= 'z';
        const bool isDigit = character >= '0' && character <= '9';
        if (isLetter == false && isDigit == false && character != '_' && character != '.' && character != '-')
        {
            return false;
        }
    }
    return true;
}

float64 EvaluateBiomeSuitability(const BiomeSuitabilityCurve& curve, float64 canonicalValue) noexcept
{
    const usize count = curve.Points.GetSize();
    if (count == 0 || math::IsFinite(canonicalValue) == false)
    {
        return 0;
    }
    const float64 value = ConvertToAuthoredUnits(curve.Units, canonicalValue);
    if (value <= curve.Points[0].Value)
    {
        // At a leading step the larger suitability applies.
        const bool isStep =
            count > 1 && curve.Points[1].Value == curve.Points[0].Value && value == curve.Points[0].Value;
        return isStep == true ? math::Max(curve.Points[0].Suitability, curve.Points[1].Suitability)
                              : curve.Points[0].Suitability;
    }
    for (usize i = 1; i < count; ++i)
    {
        const BiomeCurvePoint& left = curve.Points[i - 1];
        const BiomeCurvePoint& right = curve.Points[i];
        if (value == right.Value)
        {
            const bool isStep = i + 1 < count && curve.Points[i + 1].Value == right.Value;
            return isStep == true ? math::Max(right.Suitability, curve.Points[i + 1].Suitability) : right.Suitability;
        }
        if (value < right.Value)
        {
            const float64 t = (value - left.Value) / (right.Value - left.Value);
            return math::Clamp(left.Suitability + (right.Suitability - left.Suitability) * t, 0.0, 1.0);
        }
    }
    return curve.Points[count - 1].Suitability;
}

BiomeStatus TryResolveBiomeDefinition(foundation::BorrowedView<const BiomeDefinition> definitions,
                                      usize index,
                                      BiomeDefinition& outResolved) noexcept
{
    if (index >= definitions.GetSize() || definitions.GetSize() > MAX_BIOME_LIBRARY_DEFINITIONS)
    {
        return BiomeStatus::InvalidArgument;
    }
    // Collect the chain from the definition to its root; a chain longer than the library is a cycle.
    foundation::FixedArray<usize, MAX_BIOME_LIBRARY_DEFINITIONS> chain;
    usize current = index;
    while (current != BIOME_NO_INDEX)
    {
        for (const usize visited : chain)
        {
            if (visited == current)
            {
                return BiomeStatus::InvalidSource;
            }
        }
        if (chain.TryAdd(current) == false)
        {
            return BiomeStatus::InvalidSource;
        }
        const std::string_view base = definitions[current].Base.GetView();
        if (base.empty() == true)
        {
            break;
        }
        current = FindDefinition(definitions, base);
        if (current == BIOME_NO_INDEX)
        {
            return BiomeStatus::InvalidSource;
        }
    }
    BiomeDefinition resolved;
    for (usize step = chain.GetSize(); step > 0; --step)
    {
        const BiomeDefinition& layer = definitions[chain[step - 1]];
        for (const BiomeSuitabilityCurve& curve : layer.Suitability)
        {
            if (MergeEntry(resolved.Suitability,
                           curve,
                           [](const BiomeSuitabilityCurve& left, const BiomeSuitabilityCurve& right) {
                               return left.Channel == right.Channel;
                           }) == false)
            {
                return BiomeStatus::CapacityExceeded;
            }
        }
        for (const BiomeTransition& transition : layer.Transitions)
        {
            if (MergeEntry(resolved.Transitions,
                           transition,
                           [](const BiomeTransition& left, const BiomeTransition& right) {
                               return left.Neighbour.GetView() == right.Neighbour.GetView();
                           }) == false)
            {
                return BiomeStatus::CapacityExceeded;
            }
        }
        for (const BiomePaletteSlot& slot : layer.Slots)
        {
            if (MergeEntry(resolved.Slots, slot, [](const BiomePaletteSlot& left, const BiomePaletteSlot& right) {
                    return left.Id.GetView() == right.Id.GetView();
                }) == false)
            {
                return BiomeStatus::CapacityExceeded;
            }
        }
        for (const BiomeSeasonalVariant& variant : layer.Seasons)
        {
            if (MergeEntry(resolved.Seasons,
                           variant,
                           [](const BiomeSeasonalVariant& left, const BiomeSeasonalVariant& right) {
                               return left.Season == right.Season;
                           }) == false)
            {
                return BiomeStatus::CapacityExceeded;
            }
        }
    }
    const BiomeDefinition& own = definitions[index];
    resolved.Id = own.Id;
    resolved.Revision = own.Revision;
    resolved.DisplayName = own.DisplayName;
    resolved.Weight = own.Weight;
    resolved.TransitionWidthMetres = own.TransitionWidthMetres;
    SortBiomeDefinition(resolved);
    outResolved = foundation::Move(resolved);
    return BiomeStatus::Success;
}

void SortBiomeDefinition(BiomeDefinition& inoutDefinition) noexcept
{
    foundation::Sort(inoutDefinition.Suitability.GetData(), inoutDefinition.Suitability.GetSize(), IsCurveBefore);
    foundation::Sort(inoutDefinition.Transitions.GetData(), inoutDefinition.Transitions.GetSize(), IsTransitionBefore);
    foundation::Sort(inoutDefinition.Slots.GetData(), inoutDefinition.Slots.GetSize(), IsSlotBefore);
    foundation::Sort(inoutDefinition.Seasons.GetData(), inoutDefinition.Seasons.GetSize(), IsSeasonBefore);
}

void SortBiomePalette(BiomePalette& inoutPalette) noexcept
{
    for (BiomePaletteBinding& binding : inoutPalette.Bindings)
    {
        foundation::Sort(binding.Assets.GetData(), binding.Assets.GetSize(), IsAssetBefore);
    }
    foundation::Sort(inoutPalette.Bindings.GetData(), inoutPalette.Bindings.GetSize(), IsBindingBefore);
}

GenerationDigest ComputeBiomeDefinitionDigest(const BiomeDefinition& definition) noexcept
{
    GenerationByteWriter writer;
    EncodeDefinition(definition, writer);
    return writer.HasFailed() == true ? GetFailedDigest() : writer.ComputeDigest();
}

GenerationDigest ComputeBiomeLibraryDigest(foundation::BorrowedView<const BiomeDefinition> definitions) noexcept
{
    struct Entry final
    {
        BiomeIdentifier Id;
        GenerationDigest Digest;
    };
    foundation::Array<Entry> entries;
    if (entries.TryEnsureCapacity(definitions.GetSize()) == false)
    {
        return GetFailedDigest();
    }
    for (const BiomeDefinition& definition : definitions)
    {
        if (entries.TryAdd({ .Id = definition.Id, .Digest = ComputeBiomeDefinitionDigest(definition) }) == false)
        {
            return GetFailedDigest();
        }
    }
    foundation::Sort(entries.GetData(), entries.GetSize(), [](const Entry& left, const Entry& right) {
        if (left.Id.GetView() != right.Id.GetView())
        {
            return left.Id.GetView() < right.Id.GetView();
        }
        return GenerationDigestLess{}(left.Digest, right.Digest);
    });
    GenerationByteWriter writer;
    writer.WriteUInt32(BIOME_DIGEST_ENCODING_VERSION);
    writer.WriteUInt32(static_cast<uint32>(entries.GetSize()));
    for (const Entry& entry : entries)
    {
        writer.WriteDigest(entry.Digest);
    }
    return writer.HasFailed() == true ? GetFailedDigest() : writer.ComputeDigest();
}

GenerationDigest ComputeBiomePaletteDigest(const BiomePalette& palette) noexcept
{
    BiomePalette canonical;
    canonical.Id = palette.Id;
    canonical.Revision = palette.Revision;
    if (canonical.Bindings.TryAddRange({palette.Bindings.GetData(), palette.Bindings.GetSize()}) == false)
    {
        return GetFailedDigest();
    }
    SortBiomePalette(canonical);
    GenerationByteWriter writer;
    writer.WriteUInt32(BIOME_DIGEST_ENCODING_VERSION);
    WriteText(writer, canonical.Id.GetView());
    writer.WriteUInt32(canonical.Revision);
    writer.WriteUInt32(static_cast<uint32>(canonical.Bindings.GetSize()));
    for (const BiomePaletteBinding& binding : canonical.Bindings)
    {
        WriteText(writer, binding.Biome.GetView());
        WriteText(writer, binding.Slot.GetView());
        writer.WriteUInt32(static_cast<uint32>(binding.Assets.GetSize()));
        for (const BiomePaletteAsset& asset : binding.Assets)
        {
            WriteText(writer, asset.Resource.View());
            writer.WriteUInt32(asset.Weight);
        }
    }
    return writer.HasFailed() == true ? GetFailedDigest() : writer.ComputeDigest();
}
} // namespace ludus::content::procedural
