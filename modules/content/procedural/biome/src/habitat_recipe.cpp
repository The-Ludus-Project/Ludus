// WB08 habitat recipes: spellings and the canonical JSON source (*.habitat.json).
#include <ludus/content/procedural/biome/habitat_recipe.h>

#include "internal/biome_curve_json.h"
#include "internal/biome_json.h"
#include "internal/habitat_order.h"

#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>

namespace ludus::content::procedural
{
namespace
{
using namespace biome_json;
using foundation::Array;

constexpr std::string_view WATER_DISTANCE_NAME = "water.distance";
constexpr std::string_view COVER_FRACTION_NAME = "cover.fraction";
constexpr std::string_view SITE_KIND_NAMES = "refuge, feeding";
constexpr std::string_view HABITAT_SEASON_NAMES = "spring, summer, autumn, winter";
constexpr std::string_view HEXADECIMAL_DIGITS = "0123456789abcdef";
constexpr uint32 HEXADECIMAL_DIGIT_BITS = 4;
constexpr uint64 HEXADECIMAL_DIGIT_MASK = 0xF;

/// Reads the members of one object, keeping the first failure and skipping every later read.
class ObjectReader final
{
public:
    ObjectReader(JsonValue value,
                 const PathBuffer& path,
                 std::initializer_list<std::string_view> members,
                 SourceFailure& inoutFailure) noexcept
        : mValue(value), mPath(path), mFailure(inoutFailure), mStatus(CheckMembers(value, members, path, inoutFailure))
    {
    }

    [[nodiscard]] BiomeStatus GetStatus() const noexcept
    {
        return mStatus;
    }

    template <usize CAPACITY>
    void ReadString(std::string_view member, bool isRequired, foundation::StaticString<CAPACITY>& outText) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return ReadBoundedText(value, path, isRequired, mFailure, outText);
        });
    }

    /// Keeps the current value of an absent member.
    void ReadFloat(std::string_view member, float64& inoutNumber) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return ReadNumber(value, path, inoutNumber, mFailure, inoutNumber);
        });
    }

    /// Keeps the current value of an absent member.
    void ReadInteger(std::string_view member, uint32& inoutNumber) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return ReadUnsigned(value, path, inoutNumber, mFailure, inoutNumber);
        });
    }

    /// Keeps the current value of an absent member.
    void ReadFlag(std::string_view member, bool& inoutFlag) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return value.Valid() == true && value.Boolean(inoutFlag) == false
                       ? mFailure.Malformed(path, "Expected true or false.")
                       : BiomeStatus::Success;
        });
    }

    void ReadPosition(std::string_view member, float64& outX, float64& outZ) noexcept
    {
        read(member,
             [&](JsonValue value, const PathBuffer& path) { return ReadCorner(value, path, mFailure, outX, outZ); });
    }

    template <typename ParseType, typename ValueType>
    void
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the key, then what it accepts.
    ReadChoice(std::string_view member, std::string_view expected, const ParseType& parse, ValueType& outValue) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return ReadName(value, path, expected, parse, mFailure, outValue);
        });
    }

    /// Reads an optional array; readElement(value, path, outElement) reads one element.
    template <typename ElementType, typename ReadType>
    void ReadArray(std::string_view member,
                   usize capacity,
                   const ReadType& readElement,
                   Array<ElementType>& inoutElements) noexcept
    {
        read(member, [&](JsonValue value, const PathBuffer& path) {
            return ReadSet(value, path, capacity, mFailure, [&](JsonValue entry, const PathBuffer& entryPath) {
                ElementType element{};
                const BiomeStatus status = readElement(entry, entryPath, element);
                if (status == BiomeStatus::Success && inoutElements.TryAdd(foundation::Move(element)) == false)
                {
                    return BiomeStatus::AllocationFailed;
                }
                return status;
            });
        });
    }

    /// Runs readMember(value, path) on a member that may be absent.
    template <typename ReadType>
    void ReadMember(std::string_view member, const ReadType& readMember) noexcept
    {
        read(member, readMember);
    }

    [[nodiscard]] bool HasMember(std::string_view member) const noexcept
    {
        return mValue.Get(member).Valid();
    }

private:
    template <typename ReadType>
    void read(std::string_view member, const ReadType& readMember) noexcept
    {
        if (mStatus == BiomeStatus::Success)
        {
            mStatus = readMember(mValue.Get(member), MakePath(mPath, member));
        }
    }

    JsonValue mValue;
    PathBuffer mPath;
    SourceFailure& mFailure;
    BiomeStatus mStatus;
};

[[nodiscard]] bool TryParseCurveName(std::string_view name, HabitatCurve& inoutCurve) noexcept
{
    if (name == WATER_DISTANCE_NAME)
    {
        inoutCurve.Source = HabitatFactorSource::WaterDistance;
        return true;
    }
    if (name == COVER_FRACTION_NAME)
    {
        inoutCurve.Source = HabitatFactorSource::CoverFraction;
        return true;
    }
    inoutCurve.Source = HabitatFactorSource::Field;
    return TryParseEnvironmentFieldChannelName(name, inoutCurve.Curve.Channel);
}

[[nodiscard]] BiomeStatus ReadIdentifiers(ObjectReader& inoutReader,
                                          std::string_view member,
                                          usize capacity,
                                          SourceFailure& inoutFailure,
                                          Array<BiomeIdentifier>& inoutIdentifiers) noexcept
{
    inoutReader.ReadArray(
        member,
        capacity,
        [&](JsonValue value, const PathBuffer& path, BiomeIdentifier& outIdentifier) {
            return ReadBoundedText(value, path, true, inoutFailure, outIdentifier);
        },
        inoutIdentifiers);
    return inoutReader.GetStatus();
}

[[nodiscard]] BiomeStatus
ReadHabitatCurve(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, HabitatCurve& outCurve) noexcept
{
    ObjectReader reader(value, path, {"field", "units", "points"}, inoutFailure);
    reader.ReadChoice(
        "field",
        "an EG0 field name such as terrain.elevation or terrain.slope, water.distance, cover.fraction",
        [&](std::string_view name, HabitatCurve& inoutCurve) { return TryParseCurveName(name, inoutCurve); },
        outCurve);
    reader.ReadChoice(
        "units",
        UNIT_NAMES,
        [](std::string_view name, BiomeCurveUnits& outUnits) { return TryParseBiomeCurveUnits(name, outUnits); },
        outCurve.Curve.Units);
    reader.ReadMember("points", [&](JsonValue points, const PathBuffer& pointsPath) {
        return ReadCurvePoints(points, pointsPath, inoutFailure, outCurve.Curve);
    });
    return reader.GetStatus();
}

/// Reads the "suitability" and "biomes" members a species and a site rule share.
void ReadSuitability(ObjectReader& inoutReader,
                     SourceFailure& inoutFailure,
                     HabitatSuitability& inoutSuitability) noexcept
{
    inoutReader.ReadArray(
        "suitability",
        MAX_HABITAT_CURVES,
        [&](JsonValue value, const PathBuffer& path, HabitatCurve& outCurve) {
            return ReadHabitatCurve(value, path, inoutFailure, outCurve);
        },
        inoutSuitability.Curves);
    inoutReader.ReadArray(
        "biomes",
        MAX_HABITAT_BIOME_PREFERENCES,
        [&](JsonValue value, const PathBuffer& path, HabitatBiomePreference& outPreference) {
            ObjectReader reader(value, path, {"biome", "suitability"}, inoutFailure);
            reader.ReadString("biome", true, outPreference.Biome);
            reader.ReadFloat("suitability", outPreference.Suitability);
            return reader.GetStatus();
        },
        inoutSuitability.Biomes);
}

[[nodiscard]] BiomeStatus
ReadSeasons(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, uint8& inoutSeasons) noexcept
{
    if (value.Valid() == false)
    {
        return BiomeStatus::Success;
    }
    inoutSeasons = 0;
    return ReadSet(value, path, BIOME_SEASON_COUNT, inoutFailure, [&](JsonValue entry, const PathBuffer& entryPath) {
        BiomeSeason season = BiomeSeason::Spring;
        const BiomeStatus status = ReadName(
            entry,
            entryPath,
            HABITAT_SEASON_NAMES,
            [](std::string_view name, BiomeSeason& outSeason) { return TryParseBiomeSeason(name, outSeason); },
            inoutFailure,
            season);
        if (status == BiomeStatus::Success)
        {
            inoutSeasons = static_cast<uint8>(inoutSeasons | (1U << static_cast<uint32>(season)));
        }
        return status;
    });
}

[[nodiscard]] BiomeStatus
ReadSiteRule(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, HabitatSiteRule& outRule) noexcept
{
    ObjectReader reader(value,
                        path,
                        {"id",
                         "kind",
                         "seasons",
                         "minimum_suitability",
                         "suitability",
                         "biomes",
                         "density_per_hectare",
                         "spacing_metres",
                         "radius_metres",
                         "maximum_sites"},
                        inoutFailure);
    reader.ReadString("id", true, outRule.Id);
    reader.ReadChoice(
        "kind",
        SITE_KIND_NAMES,
        [](std::string_view name, HabitatSiteKind& outKind) { return TryParseHabitatSiteKind(name, outKind); },
        outRule.Kind);
    reader.ReadMember("seasons", [&](JsonValue seasons, const PathBuffer& seasonsPath) {
        return ReadSeasons(seasons, seasonsPath, inoutFailure, outRule.Seasons);
    });
    reader.ReadFloat("minimum_suitability", outRule.MinimumSuitability);
    ReadSuitability(reader, inoutFailure, outRule.Suitability);
    reader.ReadFloat("density_per_hectare", outRule.DensityPerHectare);
    reader.ReadFloat("spacing_metres", outRule.SpacingMetres);
    reader.ReadFloat("radius_metres", outRule.RadiusMetres);
    reader.ReadInteger("maximum_sites", outRule.MaximumSites);
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus ReadCorridorRule(JsonValue value,
                                           const PathBuffer& path,
                                           SourceFailure& inoutFailure,
                                           HabitatCorridorRule& outRule) noexcept
{
    ObjectReader reader(value, path, {"id", "season", "from", "to", "maximum_length_metres"}, inoutFailure);
    reader.ReadString("id", true, outRule.Id);
    reader.ReadChoice(
        "season",
        HABITAT_SEASON_NAMES,
        [](std::string_view name, BiomeSeason& outSeason) { return TryParseBiomeSeason(name, outSeason); },
        outRule.Season);
    reader.ReadString("from", true, outRule.From);
    reader.ReadString("to", true, outRule.To);
    reader.ReadFloat("maximum_length_metres", outRule.MaximumLengthMetres);
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus
ReadSpecies(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, HabitatSpecies& outSpecies) noexcept
{
    ObjectReader reader(value,
                        path,
                        {"id",
                         "name",
                         "minimum_suitability",
                         "suitability",
                         "biomes",
                         "maximum_population",
                         "movement",
                         "sites",
                         "corridors"},
                        inoutFailure);
    reader.ReadString("id", true, outSpecies.Id);
    reader.ReadString("name", false, outSpecies.DisplayName);
    reader.ReadFloat("minimum_suitability", outSpecies.MinimumSuitability);
    ReadSuitability(reader, inoutFailure, outSpecies.Suitability);
    reader.ReadInteger("maximum_population", outSpecies.MaximumPopulation);
    if (reader.HasMember("movement") == true)
    {
        reader.ReadMember("movement", [&](JsonValue movement, const PathBuffer& movementPath) {
            ObjectReader movementReader(movement,
                                        movementPath,
                                        {"maximum_slope_degrees", "can_cross_water", "reluctance"},
                                        inoutFailure);
            movementReader.ReadFloat("maximum_slope_degrees", outSpecies.Movement.MaximumSlopeDegrees);
            movementReader.ReadFlag("can_cross_water", outSpecies.Movement.CanCrossWater);
            movementReader.ReadFloat("reluctance", outSpecies.Movement.Reluctance);
            return movementReader.GetStatus();
        });
    }
    reader.ReadArray(
        "sites",
        MAX_HABITAT_SITE_RULES,
        [&](JsonValue site, const PathBuffer& sitePath, HabitatSiteRule& outRule) {
            return ReadSiteRule(site, sitePath, inoutFailure, outRule);
        },
        outSpecies.Sites);
    reader.ReadArray(
        "corridors",
        MAX_HABITAT_CORRIDOR_RULES,
        [&](JsonValue corridor, const PathBuffer& corridorPath, HabitatCorridorRule& outRule) {
            return ReadCorridorRule(corridor, corridorPath, inoutFailure, outRule);
        },
        outSpecies.Corridors);
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus ReadAuthoredSite(JsonValue value,
                                           const PathBuffer& path,
                                           SourceFailure& inoutFailure,
                                           HabitatAuthoredSite& outSite) noexcept
{
    ObjectReader reader(value, path, {"id", "species", "site", "position_metres", "capacity"}, inoutFailure);
    reader.ReadString("id", true, outSite.Id);
    reader.ReadString("species", true, outSite.Species);
    reader.ReadString("site", true, outSite.Site);
    reader.ReadPosition("position_metres", outSite.XMetres, outSite.ZMetres);
    outSite.HasCapacity = reader.GetStatus() == BiomeStatus::Success && reader.HasMember("capacity") == true;
    reader.ReadInteger("capacity", outSite.Capacity);
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus ReadNoSpawnRegion(JsonValue value,
                                            const PathBuffer& path,
                                            SourceFailure& inoutFailure,
                                            HabitatNoSpawnRegion& outRegion) noexcept
{
    ObjectReader reader(value, path, {"id", "species", "minimum_metres", "maximum_metres"}, inoutFailure);
    reader.ReadString("id", true, outRegion.Id);
    if (ReadIdentifiers(reader, "species", MAX_HABITAT_SPECIES, inoutFailure, outRegion.Species) ==
        BiomeStatus::Success)
    {
        reader.ReadPosition("minimum_metres", outRegion.MinimumXMetres, outRegion.MinimumZMetres);
        reader.ReadPosition("maximum_metres", outRegion.MaximumXMetres, outRegion.MaximumZMetres);
    }
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus
ReadBarrier(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, HabitatBarrier& outBarrier) noexcept
{
    ObjectReader reader(value, path, {"id", "species", "points_metres"}, inoutFailure);
    reader.ReadString("id", true, outBarrier.Id);
    if (ReadIdentifiers(reader, "species", MAX_HABITAT_SPECIES, inoutFailure, outBarrier.Species) ==
        BiomeStatus::Success)
    {
        reader.ReadArray(
            "points_metres",
            MAX_HABITAT_BARRIER_POINTS,
            [&](JsonValue point, const PathBuffer& pointPath, HabitatPoint& outPoint) {
                return ReadCorner(point, pointPath, inoutFailure, outPoint.XMetres, outPoint.ZMetres);
            },
            outBarrier.Points);
    }
    return reader.GetStatus();
}

[[nodiscard]] BiomeStatus
ReadSiteKey(JsonValue value, const PathBuffer& path, SourceFailure& inoutFailure, uint64& outKey) noexcept
{
    return ReadName(
        value,
        path,
        "a site key of 16 hexadecimal digits, as a plan lists it",
        [](std::string_view text, uint64& outParsed) { return TryParseHabitatSiteKey(text, outParsed); },
        inoutFailure,
        outKey);
}

[[nodiscard]] BiomeStatus ReadRecipe(JsonValue root, SourceFailure& inoutFailure, HabitatRecipe& outRecipe) noexcept
{
    ObjectReader reader(root,
                        {},
                        {"schema",
                         "id",
                         "revision",
                         "seed",
                         "sample_stride",
                         "drainage_water",
                         "species",
                         "authored_sites",
                         "no_spawn",
                         "barriers",
                         "removed_sites"},
                        inoutFailure);
    reader.ReadString("id", true, outRecipe.Id);
    reader.ReadInteger("revision", outRecipe.Revision);
    reader.ReadInteger("seed", outRecipe.Seed);
    reader.ReadInteger("sample_stride", outRecipe.SampleStride);
    if (reader.GetStatus() == BiomeStatus::Success && reader.HasMember("drainage_water") == true)
    {
        outRecipe.HasDrainageWater = true;
        reader.ReadMember("drainage_water", [&](JsonValue water, const PathBuffer& path) {
            ObjectReader waterReader(water, path, {"minimum_upslope_hectares", "minimum_depth_metres"}, inoutFailure);
            waterReader.ReadFloat("minimum_upslope_hectares", outRecipe.DrainageWater.MinimumUpslopeHectares);
            waterReader.ReadFloat("minimum_depth_metres", outRecipe.DrainageWater.MinimumDepthMetres);
            return waterReader.GetStatus();
        });
    }
    reader.ReadArray(
        "species",
        MAX_HABITAT_SPECIES,
        [&](JsonValue value, const PathBuffer& path, HabitatSpecies& outSpecies) {
            return ReadSpecies(value, path, inoutFailure, outSpecies);
        },
        outRecipe.Species);
    reader.ReadArray(
        "authored_sites",
        MAX_HABITAT_AUTHORED_SITES,
        [&](JsonValue value, const PathBuffer& path, HabitatAuthoredSite& outSite) {
            return ReadAuthoredSite(value, path, inoutFailure, outSite);
        },
        outRecipe.AuthoredSites);
    reader.ReadArray(
        "no_spawn",
        MAX_HABITAT_NO_SPAWN_REGIONS,
        [&](JsonValue value, const PathBuffer& path, HabitatNoSpawnRegion& outRegion) {
            return ReadNoSpawnRegion(value, path, inoutFailure, outRegion);
        },
        outRecipe.NoSpawn);
    reader.ReadArray(
        "barriers",
        MAX_HABITAT_BARRIERS,
        [&](JsonValue value, const PathBuffer& path, HabitatBarrier& outBarrier) {
            return ReadBarrier(value, path, inoutFailure, outBarrier);
        },
        outRecipe.Barriers);
    reader.ReadArray(
        "removed_sites",
        MAX_HABITAT_REMOVED_SITES,
        [&](JsonValue value, const PathBuffer& path, uint64& outKey) {
            return ReadSiteKey(value, path, inoutFailure, outKey);
        },
        outRecipe.RemovedSites);
    return reader.GetStatus();
}

/// Writes one object member by member at a fixed depth.
class ObjectWriter final
{
public:
    ObjectWriter(CanonicalWriter& inoutWriter, usize depth) noexcept : mWriter(inoutWriter), mDepth(depth)
    {
        mWriter.Raw("{");
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the key, then its value.
    void Text(std::string_view key, std::string_view text) noexcept
    {
        beginMember(key);
        mWriter.Text(text);
    }
    void Number(std::string_view key, float64 value) noexcept
    {
        beginMember(key);
        mWriter.Number(value);
    }
    void Integer(std::string_view key, uint64 value) noexcept
    {
        beginMember(key);
        mWriter.Integer(value);
    }
    void Flag(std::string_view key, bool isSet) noexcept
    {
        beginMember(key);
        mWriter.Raw(isSet == true ? "true" : "false");
    }
    void Position(std::string_view key, float64 xMetres, float64 zMetres) noexcept
    {
        beginMember(key);
        WritePosition(mWriter, xMetres, zMetres);
    }
    /// Writes a member whose value writeValue(depth) writes.
    template <typename WriteType>
    void Member(std::string_view key, const WriteType& writeValue) noexcept
    {
        beginMember(key);
        writeValue(mDepth + 1);
    }
    /// Writes an array with one element per line; an empty array is omitted.
    template <typename ElementType, typename WriteType>
    void Set(std::string_view key, const Array<ElementType>& elements, const WriteType& writeElement) noexcept
    {
        if (elements.IsEmpty() == true)
        {
            return;
        }
        beginMember(key);
        mWriter.Raw("[");
        for (usize i = 0; i < elements.GetSize(); ++i)
        {
            mWriter.Raw(i == 0 ? "" : ",");
            mWriter.Indent(mDepth + 1);
            writeElement(elements[i], mDepth + 2);
        }
        mWriter.Indent(mDepth);
        mWriter.Raw("]");
    }
    void Close() noexcept
    {
        mWriter.Indent(mDepth - 1);
        mWriter.Raw("}");
    }

    static void WritePosition(CanonicalWriter& inoutWriter, float64 xMetres, float64 zMetres) noexcept
    {
        inoutWriter.Raw("[");
        inoutWriter.Number(xMetres);
        inoutWriter.Raw(", ");
        inoutWriter.Number(zMetres);
        inoutWriter.Raw("]");
    }

private:
    void beginMember(std::string_view key) noexcept
    {
        mWriter.Key(mDepth, key, mIsFirst);
        mIsFirst = false;
    }

    CanonicalWriter& mWriter;
    usize mDepth;
    bool mIsFirst = true;
};

void WriteIdentifierSet(ObjectWriter& inoutObject,
                        std::string_view key,
                        const Array<BiomeIdentifier>& identifiers,
                        CanonicalWriter& inoutWriter) noexcept
{
    inoutObject.Set(key, identifiers, [&](const BiomeIdentifier& identifier, usize) {
        inoutWriter.Text(identifier.GetView());
    });
}

void WriteSuitability(ObjectWriter& inoutObject,
                      const HabitatSuitability& suitability,
                      CanonicalWriter& inoutWriter) noexcept
{
    inoutObject.Set("suitability", suitability.Curves, [&](const HabitatCurve& curve, usize depth) {
        ObjectWriter object(inoutWriter, depth);
        object.Text("field", GetHabitatCurveName(curve));
        object.Text("units", GetBiomeCurveUnitsName(curve.Curve.Units));
        object.Member("points", [&](usize) { WriteCurvePoints(curve.Curve, inoutWriter); });
        object.Close();
    });
    inoutObject.Set("biomes", suitability.Biomes, [&](const HabitatBiomePreference& preference, usize depth) {
        ObjectWriter object(inoutWriter, depth);
        object.Text("biome", preference.Biome.GetView());
        object.Number("suitability", preference.Suitability);
        object.Close();
    });
}

void WriteSeasons(uint8 seasons, CanonicalWriter& inoutWriter) noexcept
{
    inoutWriter.Raw("[");
    bool isFirst = true;
    for (usize index = 0; index < BIOME_SEASON_COUNT; ++index)
    {
        const BiomeSeason season = static_cast<BiomeSeason>(index);
        if (IsHabitatSeasonIncluded(seasons, season) == true)
        {
            inoutWriter.Raw(isFirst == true ? "" : ", ");
            inoutWriter.Text(GetBiomeSeasonName(season));
            isFirst = false;
        }
    }
    inoutWriter.Raw("]");
}

void WriteSpecies(const HabitatSpecies& species, usize speciesDepth, CanonicalWriter& inoutWriter) noexcept
{
    ObjectWriter object(inoutWriter, speciesDepth);
    object.Text("id", species.Id.GetView());
    if (species.DisplayName.IsEmpty() == false)
    {
        object.Text("name", species.DisplayName.GetView());
    }
    object.Number("minimum_suitability", species.MinimumSuitability);
    WriteSuitability(object, species.Suitability, inoutWriter);
    object.Integer("maximum_population", species.MaximumPopulation);
    object.Member("movement", [&](usize depth) {
        ObjectWriter movement(inoutWriter, depth);
        movement.Number("maximum_slope_degrees", species.Movement.MaximumSlopeDegrees);
        movement.Flag("can_cross_water", species.Movement.CanCrossWater);
        movement.Number("reluctance", species.Movement.Reluctance);
        movement.Close();
    });
    object.Set("sites", species.Sites, [&](const HabitatSiteRule& rule, usize depth) {
        ObjectWriter site(inoutWriter, depth);
        site.Text("id", rule.Id.GetView());
        site.Text("kind", GetHabitatSiteKindName(rule.Kind));
        if (rule.Seasons != HABITAT_ALL_SEASONS)
        {
            site.Member("seasons", [&](usize) { WriteSeasons(rule.Seasons, inoutWriter); });
        }
        site.Number("minimum_suitability", rule.MinimumSuitability);
        WriteSuitability(site, rule.Suitability, inoutWriter);
        site.Number("density_per_hectare", rule.DensityPerHectare);
        site.Number("spacing_metres", rule.SpacingMetres);
        site.Number("radius_metres", rule.RadiusMetres);
        site.Integer("maximum_sites", rule.MaximumSites);
        site.Close();
    });
    object.Set("corridors", species.Corridors, [&](const HabitatCorridorRule& rule, usize depth) {
        ObjectWriter corridor(inoutWriter, depth);
        corridor.Text("id", rule.Id.GetView());
        corridor.Text("season", GetBiomeSeasonName(rule.Season));
        corridor.Text("from", rule.From.GetView());
        corridor.Text("to", rule.To.GetView());
        corridor.Number("maximum_length_metres", rule.MaximumLengthMetres);
        corridor.Close();
    });
    object.Close();
}

void WriteRecipe(const HabitatRecipe& recipe, CanonicalWriter& inoutWriter) noexcept
{
    ObjectWriter root(inoutWriter, 1);
    root.Integer("schema", HABITAT_RECIPE_SCHEMA_VERSION);
    root.Text("id", recipe.Id.GetView());
    root.Integer("revision", recipe.Revision);
    root.Integer("seed", recipe.Seed);
    root.Integer("sample_stride", recipe.SampleStride);
    if (recipe.HasDrainageWater == true)
    {
        root.Member("drainage_water", [&](usize depth) {
            ObjectWriter water(inoutWriter, depth);
            water.Number("minimum_upslope_hectares", recipe.DrainageWater.MinimumUpslopeHectares);
            water.Number("minimum_depth_metres", recipe.DrainageWater.MinimumDepthMetres);
            water.Close();
        });
    }
    root.Set("species", recipe.Species, [&](const HabitatSpecies& species, usize depth) {
        WriteSpecies(species, depth, inoutWriter);
    });
    root.Set("authored_sites", recipe.AuthoredSites, [&](const HabitatAuthoredSite& site, usize depth) {
        ObjectWriter object(inoutWriter, depth);
        object.Text("id", site.Id.GetView());
        object.Text("species", site.Species.GetView());
        object.Text("site", site.Site.GetView());
        object.Position("position_metres", site.XMetres, site.ZMetres);
        if (site.HasCapacity == true)
        {
            object.Integer("capacity", site.Capacity);
        }
        object.Close();
    });
    root.Set("no_spawn", recipe.NoSpawn, [&](const HabitatNoSpawnRegion& region, usize depth) {
        ObjectWriter object(inoutWriter, depth);
        object.Text("id", region.Id.GetView());
        WriteIdentifierSet(object, "species", region.Species, inoutWriter);
        object.Position("minimum_metres", region.MinimumXMetres, region.MinimumZMetres);
        object.Position("maximum_metres", region.MaximumXMetres, region.MaximumZMetres);
        object.Close();
    });
    root.Set("barriers", recipe.Barriers, [&](const HabitatBarrier& barrier, usize depth) {
        ObjectWriter object(inoutWriter, depth);
        object.Text("id", barrier.Id.GetView());
        WriteIdentifierSet(object, "species", barrier.Species, inoutWriter);
        object.Set("points_metres", barrier.Points, [&](const HabitatPoint& point, usize) {
            ObjectWriter::WritePosition(inoutWriter, point.XMetres, point.ZMetres);
        });
        object.Close();
    });
    root.Set("removed_sites", recipe.RemovedSites, [&](uint64 key, usize) {
        const HabitatSiteKeyText text = GetHabitatSiteKeyText(key);
        inoutWriter.Text(text.GetView());
    });
    root.Close();
}

[[nodiscard]] bool HasWaterCurve(const HabitatSuitability& suitability) noexcept
{
    for (const HabitatCurve& curve : suitability.Curves)
    {
        if (curve.Source == HabitatFactorSource::WaterDistance)
        {
            return true;
        }
    }
    return false;
}
} // namespace

std::string_view GetHabitatCurveName(const HabitatCurve& curve) noexcept
{
    switch (curve.Source)
    {
        case HabitatFactorSource::Field:
            return GetEnvironmentFieldChannelName(curve.Curve.Channel);
        case HabitatFactorSource::WaterDistance:
            return WATER_DISTANCE_NAME;
        case HabitatFactorSource::CoverFraction:
            return COVER_FRACTION_NAME;
        case HabitatFactorSource::Biome:
            break;
    }
    return "unknown";
}

std::string_view GetHabitatSiteKindName(HabitatSiteKind kind) noexcept
{
    switch (kind)
    {
        case HabitatSiteKind::Refuge:
            return "refuge";
        case HabitatSiteKind::Feeding:
            return "feeding";
    }
    return "unknown";
}

bool TryParseHabitatSiteKind(std::string_view name, HabitatSiteKind& outKind) noexcept
{
    for (const HabitatSiteKind kind : {HabitatSiteKind::Refuge, HabitatSiteKind::Feeding})
    {
        if (GetHabitatSiteKindName(kind) == name)
        {
            outKind = kind;
            return true;
        }
    }
    return false;
}

bool IsHabitatWaterUsed(const HabitatRecipe& recipe) noexcept
{
    for (const HabitatSpecies& species : recipe.Species)
    {
        if (species.Movement.CanCrossWater == false || HasWaterCurve(species.Suitability) == true)
        {
            return true;
        }
        for (const HabitatSiteRule& rule : species.Sites)
        {
            if (HasWaterCurve(rule.Suitability) == true)
            {
                return true;
            }
        }
    }
    return false;
}

HabitatSiteKeyText GetHabitatSiteKeyText(uint64 key) noexcept
{
    HabitatSiteKeyText text{};
    for (usize i = HABITAT_SITE_KEY_CHARACTERS; i > 0; --i)
    {
        const uint64 digit = (key >> ((i - 1) * HEXADECIMAL_DIGIT_BITS)) & HEXADECIMAL_DIGIT_MASK;
        AppendBiomeText(text, HEXADECIMAL_DIGITS.substr(static_cast<usize>(digit), 1));
    }
    return text;
}

bool TryParseHabitatSiteKey(std::string_view text, uint64& outKey) noexcept
{
    if (text.size() != HABITAT_SITE_KEY_CHARACTERS)
    {
        return false;
    }
    uint64 key = 0;
    for (const char character : text)
    {
        const usize digit = HEXADECIMAL_DIGITS.find(character);
        if (digit == std::string_view::npos)
        {
            return false;
        }
        key = (key << HEXADECIMAL_DIGIT_BITS) | digit;
    }
    outKey = key;
    return true;
}

BiomeStatus
TryReadHabitatRecipeSource(std::string_view text, HabitatRecipe& outRecipe, BiomeSourceReport& outReport) noexcept
{
    outReport = {};
    SourceFailure failure(outReport);
    parsing::JsonDocument document;
    BiomeStatus status = ReadDocument(text, MAX_BIOME_SOURCE_BYTES, document, failure);
    if (status == BiomeStatus::Success)
    {
        status = ReadSchema(document.Root(),
                            HABITAT_RECIPE_SCHEMA_VERSION,
                            HABITAT_RECIPE_SCHEMA_VERSION,
                            failure,
                            outReport);
    }
    HabitatRecipe recipe;
    if (status == BiomeStatus::Success)
    {
        status = ReadRecipe(document.Root(), failure, recipe);
    }
    if (status == BiomeStatus::Success)
    {
        outRecipe = foundation::Move(recipe);
    }
    return status;
}

BiomeStatus TryWriteHabitatRecipeSource(const HabitatRecipe& recipe, Array<uint8>& outBytes) noexcept
{
    HabitatRecipe canonical = recipe;
    SortHabitatRecipe(canonical);
    return TryWriteCanonical([&canonical](CanonicalWriter& inoutWriter) { WriteRecipe(canonical, inoutWriter); },
                             outBytes);
}
} // namespace ludus::content::procedural
