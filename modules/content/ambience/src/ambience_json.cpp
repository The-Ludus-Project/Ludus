// The JSON form of ambience zones, used by World sources and prepared Worlds.

#include "internal/ambience_text.h"

#include <ludus/content/ambience/ambience_zones.h>

#include <ludus/foundation/containers/array.hpp>

#include <initializer_list>
#include <span>
#include <string_view>

namespace ludus::content::ambience
{
namespace parsing = foundation::parsing;
using parsing::JsonValue;

namespace
{
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
constexpr uint32 HEX_DIGIT_BITS = 4;
constexpr uint32 HEX_DIGIT_MASK = 0xF;
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr usize INITIAL_DOCUMENT_BYTES = usize{16} * 1024;
constexpr std::string_view SCHEMA_REPAIR = "Correct the World source, or restore it from version control.";

constexpr std::string_view BOX_NAME = "box";
constexpr std::string_view GRID_NAME = "grid";
constexpr std::string_view PRECIPITATION_NAME = "precipitation";
constexpr std::string_view WIND_NAME = "wind";

/// Value of a lowercase hexadecimal digit, or HEX_DIGITS.size() for any other character.
[[nodiscard]] uint32 GetHexValue(char character) noexcept
{
    const usize found = HEX_DIGITS.find(character);
    return static_cast<uint32>(found == std::string_view::npos ? HEX_DIGITS.size() : found);
}

/// Reads one document and keeps the first problem.
class ZonesReader final
{
public:
    explicit ZonesReader(AmbienceDiagnostic& outDiagnostic) noexcept : mDiagnostic(outDiagnostic) {}

    [[nodiscard]] AmbienceStatus Read(JsonValue root, AmbienceZones& outZones) noexcept
    {
        uint64 schema = 0;
        if (root.Object() == false || root.Get("schema").Integer(schema) == false)
        {
            return FailAmbience(mDiagnostic, {"The ambience zones have no schema version."}, SCHEMA_REPAIR);
        }
        if (schema != AMBIENCE_ZONES_SCHEMA_VERSION)
        {
            return FailAmbience(mDiagnostic,
                                {"The ambience zones were written by another Ludus version."},
                                "Open the World with the Ludus version that wrote it.");
        }
        const JsonValue list = root.Get("zones");
        if (hasOnly(root, {"schema", "zones", "generation"}) == false || list.Array() == false)
        {
            return FailAmbience(mDiagnostic, {"The ambience zones do not match their schema."}, SCHEMA_REPAIR);
        }
        if (list.Count() > MAX_AMBIENCE_ZONES)
        {
            return FailAmbience(mDiagnostic,
                                {"The World has more than 32 ambience zones."},
                                "Remove zones, or use fewer biomes in the recipe.");
        }
        AmbienceZones zones;
        parsing::JsonArrayReader reader(list);
        for (JsonValue value = reader.ReadNext(); value.Valid() == true; value = reader.ReadNext())
        {
            AmbienceZone zone;
            const AmbienceStatus status = readZone(value, zones.Zones.GetSize(), zone);
            if (status != AmbienceStatus::Success)
            {
                return status;
            }
            if (zones.Zones.TryAdd(foundation::Move(zone)) == false)
            {
                return AmbienceStatus::AllocationFailed;
            }
        }
        AmbienceStatus status = readGeneration(root.Get("generation"), zones.Generation);
        status = status == AmbienceStatus::Success ? ValidateAmbienceZones(zones, mDiagnostic) : status;
        if (status == AmbienceStatus::Success)
        {
            outZones = foundation::Move(zones);
        }
        return status;
    }

private:
    [[nodiscard]] static bool hasOnly(JsonValue value, std::initializer_list<std::string_view> allowed) noexcept
    {
        for (usize i = 0; i < value.MemberCount(); ++i)
        {
            std::string_view key;
            JsonValue member;
            bool isAllowed = false;
            if (value.MemberAt(i, key, member) == true)
            {
                for (const std::string_view name : allowed)
                {
                    isAllowed = isAllowed == true || name == key;
                }
            }
            if (isAllowed == false)
            {
                return false;
            }
        }
        return value.Object();
    }

    template <usize CAPACITY>
    [[nodiscard]] static bool readText(JsonValue value, foundation::StaticString<CAPACITY>& outText) noexcept
    {
        std::string_view text;
        return value.String(text) == true && outText.TryAssign(text) == foundation::StringStatus::Ok;
    }

    [[nodiscard]] static bool readUnsigned(JsonValue value, uint32& outNumber) noexcept
    {
        constexpr uint64 MAX_VALUE = 0xffffffffU;
        uint64 number = 0;
        if (value.Integer(number) == false || number > MAX_VALUE)
        {
            return false;
        }
        outNumber = static_cast<uint32>(number);
        return true;
    }

    [[nodiscard]] static bool readVector(JsonValue value, foundation::math::Vector3d& outVector) noexcept
    {
        constexpr usize AXES = 3;
        return value.Array() == true && value.Count() == AXES && value.At(0).Number(outVector.X) == true &&
               value.At(1).Number(outVector.Y) == true && value.At(2).Number(outVector.Z) == true;
    }

    [[nodiscard]] static bool readOrigin(JsonValue value, AmbienceZoneOrigin& outOrigin) noexcept
    {
        std::string_view name;
        if (value.String(name) == false)
        {
            return false;
        }
        for (const AmbienceZoneOrigin origin :
             {AmbienceZoneOrigin::Author, AmbienceZoneOrigin::Biome, AmbienceZoneOrigin::Water})
        {
            if (GetAmbienceOriginName(origin) == name)
            {
                outOrigin = origin;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] static bool readOverrides(JsonValue value, uint32& outOverrides) noexcept
    {
        if (value.Array() == false)
        {
            return false;
        }
        uint32 overrides = 0;
        parsing::JsonArrayReader reader(value);
        for (JsonValue entry = reader.ReadNext(); entry.Valid() == true; entry = reader.ReadNext())
        {
            std::string_view name;
            uint32 property = 0;
            if (entry.String(name) == false)
            {
                return false;
            }
            while (property < AMBIENCE_ZONE_PROPERTY_COUNT &&
                   GetAmbiencePropertyName(static_cast<AmbienceZoneProperty>(property)) != name)
            {
                ++property;
            }
            if (property == AMBIENCE_ZONE_PROPERTY_COUNT)
            {
                return false;
            }
            overrides |= uint32{1} << property;
        }
        outOverrides = overrides;
        return true;
    }

    [[nodiscard]] static bool readHours(JsonValue value, AmbienceHours& outHours) noexcept
    {
        if (value.Null() == true)
        {
            return true;
        }
        outHours.IsEnabled = true;
        return hasOnly(value, {"start", "end", "fade"}) == true &&
               value.Get("start").Number(outHours.StartHour) == true &&
               value.Get("end").Number(outHours.EndHour) == true &&
               value.Get("fade").Number(outHours.FadeHours) == true;
    }

    [[nodiscard]] static bool readWeather(JsonValue value, AmbienceWeather& outWeather) noexcept
    {
        if (value.Null() == true)
        {
            return true;
        }
        std::string_view channel;
        if (hasOnly(value, {"channel", "from", "to"}) == false || value.Get("channel").String(channel) == false ||
            (channel != WIND_NAME && channel != PRECIPITATION_NAME))
        {
            return false;
        }
        outWeather.IsEnabled = true;
        outWeather.Channel =
            channel == WIND_NAME ? AmbienceWeatherChannel::Wind : AmbienceWeatherChannel::Precipitation;
        return value.Get("from").Number(outWeather.From) == true && value.Get("to").Number(outWeather.To) == true;
    }

    [[nodiscard]] static bool readBox(JsonValue value, AmbienceBox& outBox) noexcept
    {
        return hasOnly(value, {"minimum", "maximum", "fadeMetres"}) == true &&
               readVector(value.Get("minimum"), outBox.MinimumWorld) == true &&
               readVector(value.Get("maximum"), outBox.MaximumWorld) == true &&
               value.Get("fadeMetres").Number(outBox.FadeMetres) == true;
    }

    [[nodiscard]] static AmbienceStatus readGrid(JsonValue value, AmbienceGrid& outGrid) noexcept
    {
        const JsonValue coverage = value.Get("coverage");
        const bool isRead =
            hasOnly(value, {"originX", "originZ", "spacingX", "spacingZ", "columns", "rows", "coverage"}) == true &&
            value.Get("originX").Number(outGrid.OriginXWorld) == true &&
            value.Get("originZ").Number(outGrid.OriginZWorld) == true &&
            value.Get("spacingX").Number(outGrid.SpacingXMetres) == true &&
            value.Get("spacingZ").Number(outGrid.SpacingZMetres) == true &&
            readUnsigned(value.Get("columns"), outGrid.Columns) == true &&
            readUnsigned(value.Get("rows"), outGrid.Rows) == true && coverage.Array() == true;
        // Bound the grid before its product sizes an allocation.
        if (isRead == false || outGrid.Columns > MAX_AMBIENCE_GRID_SAMPLES || outGrid.Rows > MAX_AMBIENCE_GRID_SAMPLES)
        {
            return AmbienceStatus::Invalid;
        }
        if (coverage.Count() != outGrid.Rows)
        {
            return AmbienceStatus::Invalid;
        }
        if (outGrid.Coverage.TryResize(static_cast<usize>(outGrid.Columns) * outGrid.Rows) == false)
        {
            return AmbienceStatus::AllocationFailed;
        }
        for (usize row = 0; row < outGrid.Rows; ++row)
        {
            std::string_view text;
            if (coverage.At(row).String(text) == false || text.size() != outGrid.Columns * HEX_DIGITS_PER_BYTE)
            {
                return AmbienceStatus::Invalid;
            }
            for (usize column = 0; column < outGrid.Columns; ++column)
            {
                const uint32 high = GetHexValue(text[column * HEX_DIGITS_PER_BYTE]);
                const uint32 low = GetHexValue(text[(column * HEX_DIGITS_PER_BYTE) + 1]);
                if (high >= HEX_DIGITS.size() || low >= HEX_DIGITS.size())
                {
                    return AmbienceStatus::Invalid;
                }
                outGrid.Coverage[(row * outGrid.Columns) + column] = static_cast<uint8>((high << HEX_DIGIT_BITS) | low);
            }
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] AmbienceStatus readShape(JsonValue value, AmbienceZone& inoutZone) noexcept
    {
        const JsonValue box = value.Get(BOX_NAME);
        const JsonValue grid = value.Get(GRID_NAME);
        if (hasOnly(value, {BOX_NAME, GRID_NAME}) == false || box.Valid() == grid.Valid())
        {
            return AmbienceStatus::Invalid;
        }
        if (box.Valid() == true)
        {
            inoutZone.Shape = AmbienceShapeKind::Box;
            return readBox(box, inoutZone.Box) == true ? AmbienceStatus::Success : AmbienceStatus::Invalid;
        }
        inoutZone.Shape = AmbienceShapeKind::Grid;
        return readGrid(grid, inoutZone.Grid);
    }

    [[nodiscard]] AmbienceStatus
    failField(usize zoneIndex, const AmbienceZone& zone, AmbienceZoneProperty property) noexcept
    {
        return FailAmbienceZone(mDiagnostic,
                                zoneIndex,
                                zone,
                                property,
                                {"Ambience zone \"",
                                 zone.Id.GetView(),
                                 "\" has a missing or malformed \"",
                                 GetAmbiencePropertyName(property),
                                 "\"."},
                                SCHEMA_REPAIR);
    }

    [[nodiscard]] AmbienceStatus readZone(JsonValue value, usize zoneIndex, AmbienceZone& outZone) noexcept
    {
        std::string_view cue;
        const bool isIdentified = hasOnly(value,
                                          {"id",
                                           "name",
                                           "origin",
                                           "overrides",
                                           "enabled",
                                           "silence",
                                           "cue",
                                           "gain",
                                           "priority",
                                           "fadeMilliseconds",
                                           "transmission",
                                           "hours",
                                           "weather",
                                           "shape"}) == true &&
                                  readText(value.Get("id"), outZone.Id) == true &&
                                  readOrigin(value.Get("origin"), outZone.Origin) == true &&
                                  readOverrides(value.Get("overrides"), outZone.Overrides) == true;
        if (isIdentified == false || readText(value.Get("name"), outZone.Name) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Name);
        }
        if (value.Get("enabled").Boolean(outZone.IsEnabled) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Enabled);
        }
        if (value.Get("silence").Boolean(outZone.IsSilence) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Silence);
        }
        if (value.Get("cue").String(cue) == false || outZone.Cue.Set(cue) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Cue);
        }
        if (value.Get("gain").Number(outZone.Gain) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Gain);
        }
        if (readUnsigned(value.Get("priority"), outZone.Priority) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Priority);
        }
        if (readUnsigned(value.Get("fadeMilliseconds"), outZone.FadeMilliseconds) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Fade);
        }
        if (value.Get("transmission").Number(outZone.Transmission) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Transmission);
        }
        if (readHours(value.Get("hours"), outZone.Hours) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Hours);
        }
        if (readWeather(value.Get("weather"), outZone.Weather) == false)
        {
            return failField(zoneIndex, outZone, AmbienceZoneProperty::Weather);
        }
        const AmbienceStatus status = readShape(value.Get("shape"), outZone);
        return status == AmbienceStatus::Invalid ? failField(zoneIndex, outZone, AmbienceZoneProperty::Shape) : status;
    }

    [[nodiscard]] AmbienceStatus readGeneration(JsonValue value, AmbienceGeneration& outGeneration) noexcept
    {
        if (value.Null() == true)
        {
            return AmbienceStatus::Success;
        }
        const JsonValue removed = value.Get("removed");
        outGeneration.IsPresent = true;
        if (hasOnly(value, {"terrain", "recipe", "water", "waterReachMetres", "removed"}) == false ||
            readText(value.Get("terrain"), outGeneration.Terrain) == false ||
            readText(value.Get("recipe"), outGeneration.Recipe) == false ||
            value.Get("water").Boolean(outGeneration.ShouldIncludeWater) == false ||
            value.Get("waterReachMetres").Number(outGeneration.WaterReachMetres) == false || removed.Array() == false ||
            removed.Count() > MAX_AMBIENCE_ZONES)
        {
            return FailAmbience(mDiagnostic,
                                {"The inputs of the generated ambience zones are malformed."},
                                SCHEMA_REPAIR);
        }
        parsing::JsonArrayReader reader(removed);
        for (JsonValue entry = reader.ReadNext(); entry.Valid() == true; entry = reader.ReadNext())
        {
            AmbienceZoneId zoneId;
            if (readText(entry, zoneId) == false)
            {
                return FailAmbience(mDiagnostic, {"A removed ambience zone has no valid ID."}, SCHEMA_REPAIR);
            }
            if (outGeneration.Removed.TryAdd(zoneId) == false)
            {
                return AmbienceStatus::AllocationFailed;
            }
        }
        return AmbienceStatus::Success;
    }

    AmbienceDiagnostic& mDiagnostic;
};

/// Writes one document as a single line with a fixed member order.
class ZonesWriter final
{
public:
    ZonesWriter(std::span<uint8> output, AmbienceDocumentKind kind) noexcept
        : mWriter(output), mIsAuthored(kind == AmbienceDocumentKind::Authored)
    {
    }

    [[nodiscard]] parsing::ParseStatus Write(const AmbienceZones& zones, std::span<const uint8>& outBytes) noexcept
    {
        mWriter.Raw("{\"schema\":");
        mWriter.Integer(AMBIENCE_ZONES_SCHEMA_VERSION);
        mWriter.Raw(",\"zones\":[");
        bool isFirst = true;
        for (const AmbienceZone& zone : zones.Zones)
        {
            if (mIsAuthored == false && zone.IsHeard() == false)
            {
                continue;
            }
            mWriter.Raw(isFirst == true ? "" : ",");
            isFirst = false;
            writeZone(zone);
        }
        mWriter.Raw("],\"generation\":");
        writeGeneration(zones.Generation);
        mWriter.Raw("}");
        return mWriter.Finish(outBytes);
    }

private:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a JSON key, then its value.
    void writeText(std::string_view key, std::string_view value) noexcept
    {
        mWriter.Raw(key);
        mWriter.String(value);
    }
    void writeNumber(std::string_view key, float64 value) noexcept
    {
        mWriter.Raw(key);
        // One spelling for both zeros.
        mWriter.Number(value == 0 ? 0 : value);
    }
    void writeInteger(std::string_view key, uint64 value) noexcept
    {
        mWriter.Raw(key);
        mWriter.Integer(value);
    }
    void writeBoolean(std::string_view key, bool isSet) noexcept
    {
        mWriter.Raw(key);
        mWriter.Boolean(isSet);
    }
    void writeVector(std::string_view key, const foundation::math::Vector3d& value) noexcept
    {
        mWriter.Raw(key);
        writeNumber("[", value.X);
        writeNumber(",", value.Y);
        writeNumber(",", value.Z);
        mWriter.Raw("]");
    }

    void writeOverrides(uint32 overrides) noexcept
    {
        mWriter.Raw(",\"overrides\":[");
        bool isFirst = true;
        for (uint32 property = 0; property < AMBIENCE_ZONE_PROPERTY_COUNT; ++property)
        {
            if (mIsAuthored == true && ((overrides >> property) & 1U) != 0)
            {
                writeText(isFirst == true ? "" : ",",
                          GetAmbiencePropertyName(static_cast<AmbienceZoneProperty>(property)));
                isFirst = false;
            }
        }
        mWriter.Raw("]");
    }

    void writeResponses(const AmbienceZone& zone) noexcept
    {
        mWriter.Raw(",\"hours\":");
        if (zone.Hours.IsEnabled == true)
        {
            writeNumber("{\"start\":", zone.Hours.StartHour);
            writeNumber(",\"end\":", zone.Hours.EndHour);
            writeNumber(",\"fade\":", zone.Hours.FadeHours);
            mWriter.Raw("}");
        }
        else
        {
            mWriter.Raw("null");
        }
        mWriter.Raw(",\"weather\":");
        if (zone.Weather.IsEnabled == true)
        {
            writeText("{\"channel\":",
                      zone.Weather.Channel == AmbienceWeatherChannel::Wind ? WIND_NAME : PRECIPITATION_NAME);
            writeNumber(",\"from\":", zone.Weather.From);
            writeNumber(",\"to\":", zone.Weather.To);
            mWriter.Raw("}");
        }
        else
        {
            mWriter.Raw("null");
        }
    }

    void writeShape(const AmbienceZone& zone) noexcept
    {
        if (zone.Shape == AmbienceShapeKind::Box)
        {
            writeVector(",\"shape\":{\"box\":{\"minimum\":", zone.Box.MinimumWorld);
            writeVector(",\"maximum\":", zone.Box.MaximumWorld);
            writeNumber(",\"fadeMetres\":", zone.Box.FadeMetres);
            mWriter.Raw("}}");
            return;
        }
        const AmbienceGrid& grid = zone.Grid;
        writeNumber(",\"shape\":{\"grid\":{\"originX\":", grid.OriginXWorld);
        writeNumber(",\"originZ\":", grid.OriginZWorld);
        writeNumber(",\"spacingX\":", grid.SpacingXMetres);
        writeNumber(",\"spacingZ\":", grid.SpacingZMetres);
        writeInteger(",\"columns\":", grid.Columns);
        writeInteger(",\"rows\":", grid.Rows);
        // One string for each row stays inside the string limit of every World reader.
        mWriter.Raw(",\"coverage\":[");
        for (usize i = 0; i < grid.Coverage.GetSize(); ++i)
        {
            const usize column = i % grid.Columns;
            if (column == 0)
            {
                mWriter.Raw(i == 0 ? "\"" : ",\"");
            }
            const uint8 coverage = grid.Coverage[i];
            mWriter.Raw(HEX_DIGITS.substr(static_cast<usize>(coverage) >> HEX_DIGIT_BITS, 1));
            mWriter.Raw(HEX_DIGITS.substr(coverage & HEX_DIGIT_MASK, 1));
            if (column + 1 == grid.Columns)
            {
                mWriter.Raw("\"");
            }
        }
        mWriter.Raw("]}}");
    }

    void writeZone(const AmbienceZone& zone) noexcept
    {
        writeText("{\"id\":", zone.Id.GetView());
        writeText(",\"name\":", zone.Name.GetView());
        writeText(",\"origin\":", GetAmbienceOriginName(zone.Origin));
        writeOverrides(zone.Overrides);
        writeBoolean(",\"enabled\":", zone.IsEnabled);
        writeBoolean(",\"silence\":", zone.IsSilence);
        // A silent zone keeps its cue for the author, but a prepared World must not stage it.
        writeText(",\"cue\":", mIsAuthored == false && zone.IsSilence == true ? std::string_view{} : zone.Cue.View());
        writeNumber(",\"gain\":", zone.Gain);
        writeInteger(",\"priority\":", zone.Priority);
        writeInteger(",\"fadeMilliseconds\":", zone.FadeMilliseconds);
        writeNumber(",\"transmission\":", zone.Transmission);
        writeResponses(zone);
        writeShape(zone);
        mWriter.Raw("}");
    }

    void writeGeneration(const AmbienceGeneration& generation) noexcept
    {
        if (mIsAuthored == false || generation.IsPresent == false)
        {
            mWriter.Raw("null");
            return;
        }
        writeText("{\"terrain\":", generation.Terrain.GetView());
        writeText(",\"recipe\":", generation.Recipe.GetView());
        writeBoolean(",\"water\":", generation.ShouldIncludeWater);
        writeNumber(",\"waterReachMetres\":", generation.WaterReachMetres);
        mWriter.Raw(",\"removed\":[");
        for (usize i = 0; i < generation.Removed.GetSize(); ++i)
        {
            writeText(i == 0 ? "" : ",", generation.Removed[i].GetView());
        }
        mWriter.Raw("]}");
    }

    parsing::JsonWriter mWriter;
    bool mIsAuthored;
};
} // namespace

AmbienceStatus TryReadAmbienceZones(JsonValue root, AmbienceZones& outZones, AmbienceDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    return ZonesReader(outDiagnostic).Read(root, outZones);
}

AmbienceStatus
TryParseAmbienceZones(std::string_view text, AmbienceZones& outZones, AmbienceDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    parsing::JsonDocument document;
    parsing::ParseError error{};
    parsing::JsonLimits limits{};
    limits.MaxInputBytes = MAX_AMBIENCE_DOCUMENT_BYTES;
    const parsing::ParseStatus status = document.Read(text, error, limits);
    if (status == parsing::ParseStatus::OutOfMemory)
    {
        return AmbienceStatus::AllocationFailed;
    }
    if (status != parsing::ParseStatus::Ok)
    {
        return FailAmbience(outDiagnostic, {"The ambience zones are not valid JSON."}, SCHEMA_REPAIR);
    }
    return TryReadAmbienceZones(document.Root(), outZones, outDiagnostic);
}

AmbienceStatus TryWriteAmbienceZones(const AmbienceZones& zones,
                                     AmbienceDocumentKind kind,
                                     foundation::Array<uint8>& outBytes) noexcept
{
    AmbienceDiagnostic diagnostic{};
    if (ValidateAmbienceZones(zones, diagnostic) != AmbienceStatus::Success)
    {
        return AmbienceStatus::Invalid;
    }
    foundation::Array<uint8> storage;
    for (usize capacity = INITIAL_DOCUMENT_BYTES; capacity <= MAX_AMBIENCE_DOCUMENT_BYTES; capacity *= 2)
    {
        if (storage.TryResize(capacity) == false)
        {
            return AmbienceStatus::AllocationFailed;
        }
        std::span<const uint8> output;
        const parsing::ParseStatus status =
            ZonesWriter(std::span<uint8>(storage.GetData(), storage.GetSize()), kind).Write(zones, output);
        if (status == parsing::ParseStatus::Ok)
        {
            // Finish appends a newline that the document does not need.
            foundation::Array<uint8> bytes;
            if (bytes.TryAddRange({output.data(), output.size() - 1}) == false)
            {
                return AmbienceStatus::AllocationFailed;
            }
            outBytes.Swap(bytes);
            return AmbienceStatus::Success;
        }
        if (status != parsing::ParseStatus::LimitExceeded)
        {
            return AmbienceStatus::Invalid;
        }
    }
    return AmbienceStatus::Invalid;
}
} // namespace ludus::content::ambience
