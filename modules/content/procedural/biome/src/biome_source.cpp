// JSON spelling of EG1 biome definitions and palettes. The reader checks structure and upgrades schema 1; the
// writer emits the canonical schema shared by the Editor and ludus-cook.
#include <ludus/content/procedural/biome/biome_source.h>

#include "internal/biome_domain.h"
#include "internal/biome_order.h"
#include "internal/biome_text.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>
#include <span>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
namespace parsing = foundation::parsing;
using parsing::JsonValue;

/// Members of the largest source object: a schema-2 definition root.
constexpr usize MAX_SOURCE_OBJECT_MEMBERS = 16;
/// Initial canonical writer buffer; doubled until the document fits.
constexpr usize INITIAL_WRITE_BYTES = usize{64} * 1024;
/// Largest canonical document the writer produces.
constexpr usize MAX_WRITE_BYTES = usize{64} * 1024 * 1024;
/// Elements of a schema-2 curve point: [value, suitability].
constexpr usize POINT_ELEMENTS = 2;
/// Largest integer a revision or weight member holds.
constexpr uint64 MAX_UINT32_VALUE = 0xffffffffU;

using PathBuffer = BiomePropertyPath;

/// Records the first structural failure with its JSON path.
class SourceFailure final
{
public:
    explicit SourceFailure(BiomeSourceReport& inoutReport) noexcept : mReport(inoutReport) {}

    // NOLINTBEGIN(bugprone-easily-swappable-parameters): message and repair are distinct named sentences.
    [[nodiscard]] BiomeStatus Fail(BiomeDiagnosticCode code,
                                   const PathBuffer& path,
                                   std::string_view message,
                                   std::string_view repair,
                                   BiomeStatus status = BiomeStatus::InvalidSource) noexcept
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        BiomeDiagnostic& failure = mReport.Failure;
        failure = {};
        failure.Code = code;
        failure.Property = path;
        BiomeMessageBuffer text{};
        AppendBiomeText(text, message);
        SetBiomeMessage(failure.Message, text);
        BiomeMessageBuffer next{};
        AppendBiomeText(next, repair);
        SetBiomeMessage(failure.Repair.Description, next);
        return status;
    }

    [[nodiscard]] BiomeStatus Malformed(const PathBuffer& path, std::string_view message) noexcept
    {
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Correct '");
        AppendBiomeText(repair, path.GetView());
        AppendBiomeText(repair, "' to match the documented biome source schema.");
        return Fail(BiomeDiagnosticCode::MalformedSource, path, message, repair.GetView());
    }

    [[nodiscard]] BiomeStatus Capacity(const PathBuffer& path, usize limit) noexcept
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "More than ");
        AppendBiomeUnsigned(message, limit);
        AppendBiomeText(message, " entries.");
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Remove entries from '");
        AppendBiomeText(repair, path.GetView());
        AppendBiomeText(repair, "' or split the definition.");
        return Fail(BiomeDiagnosticCode::InvalidValue,
                    path,
                    message.GetView(),
                    repair.GetView(),
                    BiomeStatus::CapacityExceeded);
    }

private:
    BiomeSourceReport& mReport;
};

[[nodiscard]] PathBuffer MakePath(const PathBuffer& parent, std::string_view member) noexcept
{
    PathBuffer path = parent;
    if (path.IsEmpty() == false)
    {
        AppendBiomeText(path, ".");
    }
    AppendBiomeText(path, member);
    return path;
}

[[nodiscard]] PathBuffer MakePath(const PathBuffer& parent, usize index) noexcept
{
    PathBuffer path = parent;
    BiomeMessageBuffer digits{};
    AppendBiomeUnsigned(digits, index);
    AppendBiomeText(path, "[");
    AppendBiomeText(path, digits.GetView());
    AppendBiomeText(path, "]");
    return path;
}

/// Fails on a member outside the allowed list; required members are checked by their readers.
[[nodiscard]] BiomeStatus CheckMembers(JsonValue value,
                                       std::initializer_list<std::string_view> allowed,
                                       const PathBuffer& path,
                                       SourceFailure& inoutFailure) noexcept
{
    if (value.Object() == false)
    {
        return inoutFailure.Malformed(path, "Expected an object.");
    }
    for (usize i = 0; i < value.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue member;
        if (value.MemberAt(i, key, member) == false)
        {
            return inoutFailure.Malformed(path, "Unreadable member.");
        }
        bool isAllowed = false;
        for (const std::string_view name : allowed)
        {
            isAllowed = isAllowed == true || name == key;
        }
        if (isAllowed == false)
        {
            BiomeMessageBuffer message{};
            AppendBiomeText(message, "Unknown member '");
            AppendBiomeText(message, key);
            AppendBiomeText(message, "'.");
            BiomeMessageBuffer repair{};
            AppendBiomeText(repair, "Remove '");
            AppendBiomeText(repair, key);
            AppendBiomeText(repair, "' or correct its spelling.");
            return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                     MakePath(path, key),
                                     message.GetView(),
                                     repair.GetView());
        }
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadText(JsonValue value,
                                   const PathBuffer& path,
                                   bool isRequired,
                                   SourceFailure& inoutFailure,
                                   std::string_view& outText) noexcept
{
    if (value.Valid() == false)
    {
        if (isRequired == true)
        {
            return inoutFailure.Malformed(path, "Missing required text.");
        }
        outText = {};
        return BiomeStatus::Success;
    }
    if (value.String(outText) == false)
    {
        return inoutFailure.Malformed(path, "Expected text.");
    }
    return BiomeStatus::Success;
}

template <usize CAPACITY>
[[nodiscard]] BiomeStatus ReadBoundedText(JsonValue value,
                                          const PathBuffer& path,
                                          bool isRequired,
                                          SourceFailure& inoutFailure,
                                          foundation::StaticString<CAPACITY>& outText) noexcept
{
    std::string_view text;
    const BiomeStatus status = ReadText(value, path, isRequired, inoutFailure, text);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (outText.TryAssign(text) != foundation::StringStatus::Ok)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Text is longer than ");
        AppendBiomeUnsigned(message, CAPACITY);
        AppendBiomeText(message, " bytes.");
        return inoutFailure.Fail(BiomeDiagnosticCode::InvalidIdentifier, path, message.GetView(), "Shorten the text.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadNumber(JsonValue value,
                                     const PathBuffer& path,
                                     float64 fallback,
                                     SourceFailure& inoutFailure,
                                     float64& outNumber) noexcept
{
    if (value.Valid() == false)
    {
        outNumber = fallback;
        return BiomeStatus::Success;
    }
    if (value.Number(outNumber) == false || math::IsFinite(outNumber) == false)
    {
        return inoutFailure.Malformed(path, "Expected a finite number.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadUnsigned(JsonValue value,
                                       const PathBuffer& path,
                                       uint64 fallback,
                                       SourceFailure& inoutFailure,
                                       uint32& outNumber) noexcept
{
    uint64 number = fallback;
    if (value.Valid() == true && value.Integer(number) == false)
    {
        return inoutFailure.Malformed(path, "Expected a nonnegative integer.");
    }
    if (number > MAX_UINT32_VALUE)
    {
        return inoutFailure.Malformed(path, "Integer exceeds 4294967295.");
    }
    outNumber = static_cast<uint32>(number);
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadChannel(JsonValue value,
                                      const PathBuffer& path,
                                      SourceFailure& inoutFailure,
                                      EnvironmentFieldChannel& outChannel) noexcept
{
    std::string_view name;
    const BiomeStatus status = ReadText(value, path, true, inoutFailure, name);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (TryParseEnvironmentFieldChannelName(name, outChannel) == false)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Unknown field '");
        AppendBiomeText(message, name);
        AppendBiomeText(message, "'.");
        return inoutFailure.Fail(BiomeDiagnosticCode::MissingReference,
                                 path,
                                 message.GetView(),
                                 "Use an EG0 field name such as terrain.elevation, terrain.slope or "
                                 "climate.temperature_normal.");
    }
    return BiomeStatus::Success;
}

template <typename ParseType, typename ValueType>
[[nodiscard]] BiomeStatus ReadName(JsonValue value,
                                   const PathBuffer& path,
                                   std::string_view expected,
                                   const ParseType& parse,
                                   SourceFailure& inoutFailure,
                                   ValueType& outValue) noexcept
{
    std::string_view name;
    const BiomeStatus status = ReadText(value, path, true, inoutFailure, name);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (parse(name, outValue) == false)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Unknown value '");
        AppendBiomeText(message, name);
        AppendBiomeText(message, "'.");
        BiomeMessageBuffer repair{};
        AppendBiomeText(repair, "Use one of: ");
        AppendBiomeText(repair, expected);
        AppendBiomeText(repair, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource, path, message.GetView(), repair.GetView());
    }
    return BiomeStatus::Success;
}

constexpr std::string_view UNIT_NAMES = "metres, rise_over_run, slope_degrees, radians_clockwise_from_north, "
                                        "degrees_clockwise_from_north, inverse_metres, unit_fraction, percent, "
                                        "sample_count, degrees_celsius, millimetres_per_hour, metres_per_second";
constexpr std::string_view KIND_NAMES = "material, species, rock_variant, seasonal_appearance";
constexpr std::string_view SEASON_NAMES = "spring, summer, autumn, winter";

[[nodiscard]] BiomeStatus ReadCurve(JsonValue value,
                                    const PathBuffer& path,
                                    SourceFailure& inoutFailure,
                                    BiomeSuitabilityCurve& outCurve) noexcept
{
    BiomeStatus status = CheckMembers(value, {"field", "units", "points"}, path, inoutFailure);
    if (status == BiomeStatus::Success)
    {
        status = ReadChannel(value.Get("field"), MakePath(path, "field"), inoutFailure, outCurve.Channel);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadName(
            value.Get("units"),
            MakePath(path, "units"),
            UNIT_NAMES,
            [](std::string_view name, BiomeCurveUnits& outUnits) { return TryParseBiomeCurveUnits(name, outUnits); },
            inoutFailure,
            outCurve.Units);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    const PathBuffer pointsPath = MakePath(path, "points");
    const JsonValue points = value.Get("points");
    if (points.Array() == false)
    {
        return inoutFailure.Malformed(pointsPath, "Expected an array of [value, suitability] pairs.");
    }
    if (points.Count() > MAX_BIOME_CURVE_POINTS)
    {
        return inoutFailure.Capacity(pointsPath, MAX_BIOME_CURVE_POINTS);
    }
    for (usize i = 0; i < points.Count(); ++i)
    {
        const JsonValue pair = points.At(i);
        const PathBuffer pointPath = MakePath(pointsPath, i);
        BiomeCurvePoint point{};
        if (pair.Array() == false || pair.Count() != POINT_ELEMENTS ||
            ReadNumber(pair.At(0), pointPath, 0, inoutFailure, point.Value) != BiomeStatus::Success ||
            ReadNumber(pair.At(1), pointPath, 0, inoutFailure, point.Suitability) != BiomeStatus::Success)
        {
            return inoutFailure.Malformed(pointPath, "Expected [value, suitability] with two finite numbers.");
        }
        if (outCurve.Points.TryAdd(point) == false)
        {
            return inoutFailure.Capacity(pointsPath, MAX_BIOME_CURVE_POINTS);
        }
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus
ReadDefinitionHeader(JsonValue root, SourceFailure& inoutFailure, BiomeDefinition& inoutDefinition) noexcept
{
    const PathBuffer rootPath{};
    BiomeStatus status =
        ReadBoundedText(root.Get("id"), MakePath(rootPath, "id"), true, inoutFailure, inoutDefinition.Id);
    if (status == BiomeStatus::Success)
    {
        status = ReadUnsigned(root.Get("revision"),
                              MakePath(rootPath, "revision"),
                              1,
                              inoutFailure,
                              inoutDefinition.Revision);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(root.Get("name"),
                                 MakePath(rootPath, "name"),
                                 false,
                                 inoutFailure,
                                 inoutDefinition.DisplayName);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(root.Get("weight"), MakePath(rootPath, "weight"), 1, inoutFailure, inoutDefinition.Weight);
    }
    return status;
}

[[nodiscard]] BiomeStatus
ReadSchema2(JsonValue root, SourceFailure& inoutFailure, BiomeDefinition& outDefinition) noexcept
{
    const PathBuffer rootPath{};
    BiomeStatus status = CheckMembers(root,
                                      {"schema",
                                       "id",
                                       "revision",
                                       "name",
                                       "base",
                                       "weight",
                                       "transition_width_metres",
                                       "suitability",
                                       "transitions",
                                       "slots",
                                       "seasons"},
                                      rootPath,
                                      inoutFailure);
    if (status == BiomeStatus::Success)
    {
        status = ReadDefinitionHeader(root, inoutFailure, outDefinition);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(root.Get("base"), MakePath(rootPath, "base"), false, inoutFailure, outDefinition.Base);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(root.Get("transition_width_metres"),
                            MakePath(rootPath, "transition_width_metres"),
                            0,
                            inoutFailure,
                            outDefinition.TransitionWidthMetres);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    const auto readArray = [&root, &rootPath, &inoutFailure]( // ludus-style: inferred-type: closure
                               std::string_view member,
                               usize capacity,
                               const auto& readElement) -> BiomeStatus {
        const PathBuffer path = MakePath(rootPath, member);
        const JsonValue array = root.Get(member);
        if (array.Valid() == false)
        {
            return BiomeStatus::Success;
        }
        if (array.Array() == false)
        {
            return inoutFailure.Malformed(path, "Expected an array.");
        }
        if (array.Count() > capacity)
        {
            return inoutFailure.Capacity(path, capacity);
        }
        for (usize i = 0; i < array.Count(); ++i)
        {
            const BiomeStatus elementStatus = readElement(array.At(i), MakePath(path, i));
            if (elementStatus != BiomeStatus::Success)
            {
                return elementStatus;
            }
        }
        return BiomeStatus::Success;
    };
    status = readArray("suitability", MAX_BIOME_CURVES, [&](JsonValue value, const PathBuffer& path) {
        BiomeSuitabilityCurve curve{};
        const BiomeStatus curveStatus = ReadCurve(value, path, inoutFailure, curve);
        if (curveStatus == BiomeStatus::Success && outDefinition.Suitability.TryAdd(curve) == false)
        {
            return inoutFailure.Capacity(path, MAX_BIOME_CURVES);
        }
        return curveStatus;
    });
    if (status == BiomeStatus::Success)
    {
        status = readArray("transitions", MAX_BIOME_TRANSITIONS, [&](JsonValue value, const PathBuffer& path) {
            BiomeTransition transition{};
            BiomeStatus entryStatus = CheckMembers(value, {"neighbour", "width_metres"}, path, inoutFailure);
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadBoundedText(value.Get("neighbour"),
                                              MakePath(path, "neighbour"),
                                              true,
                                              inoutFailure,
                                              transition.Neighbour);
            }
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadNumber(value.Get("width_metres"),
                                         MakePath(path, "width_metres"),
                                         outDefinition.TransitionWidthMetres,
                                         inoutFailure,
                                         transition.WidthMetres);
            }
            if (entryStatus == BiomeStatus::Success && outDefinition.Transitions.TryAdd(transition) == false)
            {
                return inoutFailure.Capacity(path, MAX_BIOME_TRANSITIONS);
            }
            return entryStatus;
        });
    }
    if (status == BiomeStatus::Success)
    {
        status = readArray("slots", MAX_BIOME_SLOTS, [&](JsonValue value, const PathBuffer& path) {
            BiomePaletteSlot slot{};
            BiomeStatus entryStatus =
                CheckMembers(value, {"id", "kind", "density_limit_per_square_metre"}, path, inoutFailure);
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadBoundedText(value.Get("id"), MakePath(path, "id"), true, inoutFailure, slot.Id);
            }
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadName(
                    value.Get("kind"),
                    MakePath(path, "kind"),
                    KIND_NAMES,
                    [](std::string_view name, BiomeAssetKind& outKind) {
                        return TryParseBiomeAssetKind(name, outKind);
                    },
                    inoutFailure,
                    slot.Kind);
            }
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadNumber(value.Get("density_limit_per_square_metre"),
                                         MakePath(path, "density_limit_per_square_metre"),
                                         0,
                                         inoutFailure,
                                         slot.DensityLimitPerSquareMetre);
            }
            if (entryStatus == BiomeStatus::Success && outDefinition.Slots.TryAdd(slot) == false)
            {
                return inoutFailure.Capacity(path, MAX_BIOME_SLOTS);
            }
            return entryStatus;
        });
    }
    if (status == BiomeStatus::Success)
    {
        status = readArray("seasons", BIOME_SEASON_COUNT, [&](JsonValue value, const PathBuffer& path) {
            BiomeSeasonalVariant variant{};
            BiomeStatus entryStatus = CheckMembers(value, {"season", "slot"}, path, inoutFailure);
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus = ReadName(
                    value.Get("season"),
                    MakePath(path, "season"),
                    SEASON_NAMES,
                    [](std::string_view name, BiomeSeason& outSeason) { return TryParseBiomeSeason(name, outSeason); },
                    inoutFailure,
                    variant.Season);
            }
            if (entryStatus == BiomeStatus::Success)
            {
                entryStatus =
                    ReadBoundedText(value.Get("slot"), MakePath(path, "slot"), true, inoutFailure, variant.Slot);
            }
            if (entryStatus == BiomeStatus::Success && outDefinition.Seasons.TryAdd(variant) == false)
            {
                return inoutFailure.Capacity(path, BIOME_SEASON_COUNT);
            }
            return entryStatus;
        });
    }
    return status;
}

/// Most points of a schema-1 range before clipping: two steps of two points.
constexpr usize RANGE_POINTS = 4;

/// Convert a schema-1 range {minimum, maximum, feather} into the equivalent schema-2 curve.
///
/// Hard edges become steps and a feather becomes a linear ramp to zero. The trapezoid is then clipped to the
/// unit's domain, inserting the interpolated point where a ramp crosses a bound, so the upgraded curve evaluates
/// identically everywhere inside the domain and passes validation.
[[nodiscard]] BiomeStatus ConvertRange(JsonValue value,
                                       const PathBuffer& path,
                                       SourceFailure& inoutFailure,
                                       BiomeSuitabilityCurve& inoutCurve) noexcept
{
    float64 minimum = 0;
    float64 maximum = 0;
    float64 feather = 0;
    BiomeStatus status = CheckMembers(value, {"minimum", "maximum", "feather"}, path, inoutFailure);
    if (status == BiomeStatus::Success &&
        (value.Get("minimum").Valid() == false || value.Get("maximum").Valid() == false))
    {
        return inoutFailure.Malformed(path, "A schema-1 range needs 'minimum' and 'maximum'.");
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(value.Get("minimum"), MakePath(path, "minimum"), 0, inoutFailure, minimum);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(value.Get("maximum"), MakePath(path, "maximum"), 0, inoutFailure, maximum);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(value.Get("feather"), MakePath(path, "feather"), 0, inoutFailure, feather);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    if (minimum > maximum || feather < 0 || (minimum == maximum && feather == 0))
    {
        return inoutFailure.Malformed(path,
                                      "A range needs minimum <= maximum, a nonnegative feather, and a feather when "
                                      "minimum equals maximum.");
    }
    foundation::FixedArray<BiomeCurvePoint, RANGE_POINTS> trapezoid;
    bool isBuilt = trapezoid.TryAdd({ .Value = minimum - feather, .Suitability = 0 });
    isBuilt = isBuilt == true && trapezoid.TryAdd({ .Value = minimum, .Suitability = 1 });
    if (maximum != minimum)
    {
        isBuilt = isBuilt == true && trapezoid.TryAdd({ .Value = maximum, .Suitability = 1 });
    }
    isBuilt = isBuilt == true && trapezoid.TryAdd({ .Value = maximum + feather, .Suitability = 0 });
    const ValueDomain domain = GetValueDomain(inoutCurve.Units);
    const auto isInside = [&domain](float64 x) { // ludus-style: inferred-type: closure
        return (domain.HasMinimum == false || x >= domain.Minimum) &&
               (domain.HasMaximum == false || x <= domain.Maximum);
    };
    for (usize i = 0; i < trapezoid.GetSize() && isBuilt == true; ++i)
    {
        const BiomeCurvePoint& point = trapezoid[i];
        if (i > 0)
        {
            const BiomeCurvePoint& previous = trapezoid[i - 1];
            for (usize boundIndex = 0; boundIndex < 2; ++boundIndex)
            {
                const bool hasBound = boundIndex == 0 ? domain.HasMinimum : domain.HasMaximum;
                const float64 bound = boundIndex == 0 ? domain.Minimum : domain.Maximum;
                if (hasBound == true && previous.Value < bound && bound < point.Value)
                {
                    const float64 t = (bound - previous.Value) / (point.Value - previous.Value);
                    const float64 suitability = previous.Suitability + (point.Suitability - previous.Suitability) * t;
                    isBuilt = inoutCurve.Points.TryAdd({ .Value = bound, .Suitability = suitability });
                }
            }
        }
        if (isBuilt == true && isInside(point.Value) == true)
        {
            isBuilt = inoutCurve.Points.TryAdd(point);
        }
    }
    if (isBuilt == false)
    {
        return inoutFailure.Capacity(path, MAX_BIOME_CURVE_POINTS);
    }
    if (inoutCurve.Points.GetSize() < 2)
    {
        return inoutFailure.Malformed(path, "The range lies outside the values its field can take.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus
ReadSchema1(JsonValue root, SourceFailure& inoutFailure, BiomeDefinition& outDefinition) noexcept
{
    const PathBuffer rootPath{};
    BiomeStatus status = CheckMembers(
        root,
        {"schema", "id", "revision", "name", "weight", "blend_width_metres", "suitability", "neighbours", "slots"},
        rootPath,
        inoutFailure);
    if (status == BiomeStatus::Success)
    {
        status = ReadDefinitionHeader(root, inoutFailure, outDefinition);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadNumber(root.Get("blend_width_metres"),
                            MakePath(rootPath, "blend_width_metres"),
                            0,
                            inoutFailure,
                            outDefinition.TransitionWidthMetres);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    const JsonValue suitability = root.Get("suitability");
    const PathBuffer suitabilityPath = MakePath(rootPath, "suitability");
    if (suitability.Valid() == true)
    {
        if (suitability.Object() == false)
        {
            return inoutFailure.Malformed(suitabilityPath, "Schema 1 maps field names to ranges.");
        }
        for (usize i = 0; i < suitability.MemberCount(); ++i)
        {
            std::string_view field;
            JsonValue range;
            if (suitability.MemberAt(i, field, range) == false)
            {
                return inoutFailure.Malformed(suitabilityPath, "Unreadable range.");
            }
            const PathBuffer rangePath = MakePath(suitabilityPath, field);
            BiomeSuitabilityCurve curve{};
            if (TryParseEnvironmentFieldChannelName(field, curve.Channel) == false)
            {
                return inoutFailure.Fail(BiomeDiagnosticCode::MissingReference,
                                         rangePath,
                                         "Unknown field name.",
                                         "Use an EG0 field name such as terrain.elevation or terrain.slope.");
            }
            // Schema 1 ranges are in the channel's canonical units; categorical fields keep metres and fail
            // validation with a repair instead of failing the upgrade.
            BiomeCurveUnits units = BiomeCurveUnits::Metres;
            curve.Units = TryGetBiomeCanonicalCurveUnits(GetEnvironmentFieldChannelUnits(curve.Channel), units) == true
                              ? units
                              : BiomeCurveUnits::Metres;
            status = ConvertRange(range, rangePath, inoutFailure, curve);
            if (status != BiomeStatus::Success)
            {
                return status;
            }
            if (outDefinition.Suitability.TryAdd(curve) == false)
            {
                return inoutFailure.Capacity(suitabilityPath, MAX_BIOME_CURVES);
            }
        }
    }
    const JsonValue neighbours = root.Get("neighbours");
    const PathBuffer neighboursPath = MakePath(rootPath, "neighbours");
    if (neighbours.Valid() == true)
    {
        if (neighbours.Array() == false)
        {
            return inoutFailure.Malformed(neighboursPath, "Expected an array of biome IDs.");
        }
        for (usize i = 0; i < neighbours.Count(); ++i)
        {
            BiomeTransition transition{ .Neighbour = {}, .WidthMetres = outDefinition.TransitionWidthMetres };
            status = ReadBoundedText(neighbours.At(i),
                                     MakePath(neighboursPath, i),
                                     true,
                                     inoutFailure,
                                     transition.Neighbour);
            if (status != BiomeStatus::Success)
            {
                return status;
            }
            if (outDefinition.Transitions.TryAdd(transition) == false)
            {
                return inoutFailure.Capacity(neighboursPath, MAX_BIOME_TRANSITIONS);
            }
        }
    }
    const JsonValue slots = root.Get("slots");
    const PathBuffer slotsPath = MakePath(rootPath, "slots");
    if (slots.Valid() == true)
    {
        if (slots.Object() == false)
        {
            return inoutFailure.Malformed(slotsPath, "Schema 1 maps slot IDs to kinds.");
        }
        for (usize i = 0; i < slots.MemberCount(); ++i)
        {
            std::string_view slotId;
            JsonValue kind;
            BiomePaletteSlot slot{};
            if (slots.MemberAt(i, slotId, kind) == false || slot.Id.TryAssign(slotId) != foundation::StringStatus::Ok)
            {
                return inoutFailure.Malformed(slotsPath, "Unreadable or overlong slot ID.");
            }
            status = ReadName(
                kind,
                MakePath(slotsPath, slotId),
                KIND_NAMES,
                [](std::string_view name, BiomeAssetKind& outKind) { return TryParseBiomeAssetKind(name, outKind); },
                inoutFailure,
                slot.Kind);
            if (status != BiomeStatus::Success)
            {
                return status;
            }
            if (outDefinition.Slots.TryAdd(slot) == false)
            {
                return inoutFailure.Capacity(slotsPath, MAX_BIOME_SLOTS);
            }
        }
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadSchema(JsonValue root,
                                     uint32 newest,
                                     uint32 oldest,
                                     SourceFailure& inoutFailure,
                                     BiomeSourceReport& inoutReport) noexcept
{
    const PathBuffer schemaPath = MakePath({}, "schema");
    if (root.Object() == false)
    {
        return inoutFailure.Malformed({}, "The document root must be an object.");
    }
    uint64 schema = 0;
    if (root.Get("schema").Integer(schema) == false)
    {
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 schemaPath,
                                 "Missing integer 'schema'.",
                                 "Add \"schema\" with the version the document was written for.");
    }
    inoutReport.SourceSchemaVersion = schema > MAX_UINT32_VALUE ? 0 : static_cast<uint32>(schema);
    if (schema > newest || schema < oldest)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "Schema ");
        AppendBiomeUnsigned(message, schema);
        AppendBiomeText(message, " is not supported; this Ludus reads schemas ");
        AppendBiomeUnsigned(message, oldest);
        AppendBiomeText(message, " to ");
        AppendBiomeUnsigned(message, newest);
        AppendBiomeText(message, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::UnsupportedSchema,
                                 schemaPath,
                                 message.GetView(),
                                 schema > newest ? "Open the file with the newer Ludus that wrote it."
                                                 : "Re-export the file from a supported tool.");
    }
    return BiomeStatus::Success;
}

[[nodiscard]] BiomeStatus ReadDocument(std::string_view text,
                                       usize maximumBytes,
                                       parsing::JsonDocument& inoutDocument,
                                       SourceFailure& inoutFailure) noexcept
{
    if (text.size() > maximumBytes)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The source exceeds ");
        AppendBiomeUnsigned(message, maximumBytes);
        AppendBiomeText(message, " bytes.");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 {},
                                 message.GetView(),
                                 "Split the content into smaller files.",
                                 BiomeStatus::CapacityExceeded);
    }
    parsing::JsonLimits limits{};
    limits.MaxInputBytes = maximumBytes;
    limits.MaxObjectMembers = MAX_SOURCE_OBJECT_MEMBERS;
    parsing::ParseError error{};
    if (inoutDocument.Read(text, error, limits) != parsing::ParseStatus::Ok)
    {
        BiomeMessageBuffer message{};
        AppendBiomeText(message, "The text is not valid JSON near byte ");
        AppendBiomeUnsigned(message, error.Offset == parsing::UNKNOWN_BYTE_OFFSET ? 0 : error.Offset);
        AppendBiomeText(message, ".");
        return inoutFailure.Fail(BiomeDiagnosticCode::MalformedSource,
                                 {},
                                 message.GetView(),
                                 "Fix the JSON syntax at that position.");
    }
    return BiomeStatus::Success;
}

/// Canonical JSON writer with two-space indentation over a growing buffer.
class CanonicalWriter final
{
public:
    explicit CanonicalWriter(std::span<uint8> storage) noexcept : mWriter(storage) {}

    void Raw(std::string_view text) noexcept
    {
        mWriter.Raw(text);
    }
    void Indent(usize depth) noexcept
    {
        mWriter.Raw("\n");
        for (usize i = 0; i < depth; ++i)
        {
            mWriter.Raw("  ");
        }
    }
    void Key(usize depth, std::string_view key, bool isFirst) noexcept
    {
        if (isFirst == false)
        {
            mWriter.Raw(",");
        }
        Indent(depth);
        mWriter.String(key);
        mWriter.Raw(": ");
    }
    void Text(std::string_view text) noexcept
    {
        mWriter.String(text);
    }
    void Number(float64 value) noexcept
    {
        mWriter.Number(value == 0.0 ? 0.0 : value);
    }
    void Integer(uint64 value) noexcept
    {
        mWriter.Integer(value);
    }
    [[nodiscard]] parsing::ParseStatus Finish(std::span<const uint8>& outBytes) noexcept
    {
        return mWriter.Finish(outBytes);
    }

private:
    parsing::JsonWriter mWriter;
};

template <typename WriteType>
[[nodiscard]] BiomeStatus TryWriteCanonical(const WriteType& write, foundation::Array<uint8>& outBytes) noexcept
{
    foundation::Array<uint8> storage;
    for (usize capacity = INITIAL_WRITE_BYTES; capacity <= MAX_WRITE_BYTES; capacity *= 2)
    {
        if (storage.TryResize(capacity) == false)
        {
            return BiomeStatus::AllocationFailed;
        }
        CanonicalWriter writer(std::span<uint8>(storage.GetData(), storage.GetSize()));
        write(writer);
        std::span<const uint8> output;
        const parsing::ParseStatus status = writer.Finish(output);
        if (status == parsing::ParseStatus::Ok)
        {
            foundation::Array<uint8> bytes;
            if (bytes.TryAddRange({output.data(), output.size()}) == false)
            {
                return BiomeStatus::AllocationFailed;
            }
            outBytes.Swap(bytes);
            return BiomeStatus::Success;
        }
        if (status != parsing::ParseStatus::LimitExceeded)
        {
            return BiomeStatus::InvalidArgument;
        }
    }
    return BiomeStatus::CapacityExceeded;
}

void WriteDefinition(const BiomeDefinition& definition, CanonicalWriter& inoutWriter) noexcept
{
    constexpr usize ROOT_DEPTH = 1;
    constexpr usize ENTRY_DEPTH = 2;
    constexpr usize MEMBER_DEPTH = 3;
    inoutWriter.Raw("{");
    inoutWriter.Key(ROOT_DEPTH, "schema", true);
    inoutWriter.Integer(BIOME_DEFINITION_SCHEMA_VERSION);
    inoutWriter.Key(ROOT_DEPTH, "id", false);
    inoutWriter.Text(definition.Id.GetView());
    inoutWriter.Key(ROOT_DEPTH, "revision", false);
    inoutWriter.Integer(definition.Revision);
    if (definition.DisplayName.IsEmpty() == false)
    {
        inoutWriter.Key(ROOT_DEPTH, "name", false);
        inoutWriter.Text(definition.DisplayName.GetView());
    }
    if (definition.Base.IsEmpty() == false)
    {
        inoutWriter.Key(ROOT_DEPTH, "base", false);
        inoutWriter.Text(definition.Base.GetView());
    }
    inoutWriter.Key(ROOT_DEPTH, "weight", false);
    inoutWriter.Number(definition.Weight);
    inoutWriter.Key(ROOT_DEPTH, "transition_width_metres", false);
    inoutWriter.Number(definition.TransitionWidthMetres);

    inoutWriter.Key(ROOT_DEPTH, "suitability", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < definition.Suitability.GetSize(); ++i)
    {
        const BiomeSuitabilityCurve& curve = definition.Suitability[i];
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{");
        inoutWriter.Key(MEMBER_DEPTH, "field", true);
        inoutWriter.Text(GetEnvironmentFieldChannelName(curve.Channel));
        inoutWriter.Key(MEMBER_DEPTH, "units", false);
        inoutWriter.Text(GetBiomeCurveUnitsName(curve.Units));
        inoutWriter.Key(MEMBER_DEPTH, "points", false);
        inoutWriter.Raw("[");
        for (usize point = 0; point < curve.Points.GetSize(); ++point)
        {
            inoutWriter.Raw(point == 0 ? "[" : ", [");
            inoutWriter.Number(curve.Points[point].Value);
            inoutWriter.Raw(", ");
            inoutWriter.Number(curve.Points[point].Suitability);
            inoutWriter.Raw("]");
        }
        inoutWriter.Raw("]");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("}");
    }
    if (definition.Suitability.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");

    inoutWriter.Key(ROOT_DEPTH, "transitions", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < definition.Transitions.GetSize(); ++i)
    {
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{\"neighbour\": ");
        inoutWriter.Text(definition.Transitions[i].Neighbour.GetView());
        inoutWriter.Raw(", \"width_metres\": ");
        inoutWriter.Number(definition.Transitions[i].WidthMetres);
        inoutWriter.Raw("}");
    }
    if (definition.Transitions.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");

    inoutWriter.Key(ROOT_DEPTH, "slots", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < definition.Slots.GetSize(); ++i)
    {
        const BiomePaletteSlot& slot = definition.Slots[i];
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{\"id\": ");
        inoutWriter.Text(slot.Id.GetView());
        inoutWriter.Raw(", \"kind\": ");
        inoutWriter.Text(GetBiomeAssetKindName(slot.Kind));
        if (slot.DensityLimitPerSquareMetre != 0)
        {
            inoutWriter.Raw(", \"density_limit_per_square_metre\": ");
            inoutWriter.Number(slot.DensityLimitPerSquareMetre);
        }
        inoutWriter.Raw("}");
    }
    if (definition.Slots.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");

    inoutWriter.Key(ROOT_DEPTH, "seasons", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < definition.Seasons.GetSize(); ++i)
    {
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{\"season\": ");
        inoutWriter.Text(GetBiomeSeasonName(definition.Seasons[i].Season));
        inoutWriter.Raw(", \"slot\": ");
        inoutWriter.Text(definition.Seasons[i].Slot.GetView());
        inoutWriter.Raw("}");
    }
    if (definition.Seasons.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");
    inoutWriter.Raw("\n}");
}

void WritePalette(const BiomePalette& palette, CanonicalWriter& inoutWriter) noexcept
{
    constexpr usize ROOT_DEPTH = 1;
    constexpr usize ENTRY_DEPTH = 2;
    constexpr usize MEMBER_DEPTH = 3;
    constexpr usize ASSET_DEPTH = 4;
    inoutWriter.Raw("{");
    inoutWriter.Key(ROOT_DEPTH, "schema", true);
    inoutWriter.Integer(BIOME_PALETTE_SCHEMA_VERSION);
    inoutWriter.Key(ROOT_DEPTH, "id", false);
    inoutWriter.Text(palette.Id.GetView());
    inoutWriter.Key(ROOT_DEPTH, "revision", false);
    inoutWriter.Integer(palette.Revision);
    inoutWriter.Key(ROOT_DEPTH, "bindings", false);
    inoutWriter.Raw("[");
    for (usize i = 0; i < palette.Bindings.GetSize(); ++i)
    {
        const BiomePaletteBinding& binding = palette.Bindings[i];
        inoutWriter.Raw(i == 0 ? "" : ",");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("{");
        inoutWriter.Key(MEMBER_DEPTH, "biome", true);
        inoutWriter.Text(binding.Biome.GetView());
        inoutWriter.Key(MEMBER_DEPTH, "slot", false);
        inoutWriter.Text(binding.Slot.GetView());
        inoutWriter.Key(MEMBER_DEPTH, "assets", false);
        inoutWriter.Raw("[");
        for (usize asset = 0; asset < binding.Assets.GetSize(); ++asset)
        {
            inoutWriter.Raw(asset == 0 ? "" : ",");
            inoutWriter.Indent(ASSET_DEPTH);
            inoutWriter.Raw("{\"resource\": ");
            inoutWriter.Text(binding.Assets[asset].Resource.View());
            inoutWriter.Raw(", \"weight\": ");
            inoutWriter.Integer(binding.Assets[asset].Weight);
            inoutWriter.Raw("}");
        }
        if (binding.Assets.IsEmpty() == false)
        {
            inoutWriter.Indent(MEMBER_DEPTH);
        }
        inoutWriter.Raw("]");
        inoutWriter.Indent(ENTRY_DEPTH);
        inoutWriter.Raw("}");
    }
    if (palette.Bindings.IsEmpty() == false)
    {
        inoutWriter.Indent(ROOT_DEPTH);
    }
    inoutWriter.Raw("]");
    inoutWriter.Raw("\n}");
}
} // namespace

BiomeStatus TryReadBiomeDefinitionSource(std::string_view text,
                                         BiomeDefinition& outDefinition,
                                         BiomeSourceReport& outReport) noexcept
{
    outReport = {};
    SourceFailure failure(outReport);
    parsing::JsonDocument document;
    BiomeStatus status = ReadDocument(text, MAX_BIOME_SOURCE_BYTES, document, failure);
    if (status == BiomeStatus::Success)
    {
        status = ReadSchema(document.Root(),
                            BIOME_DEFINITION_SCHEMA_VERSION,
                            BIOME_DEFINITION_OLDEST_SCHEMA_VERSION,
                            failure,
                            outReport);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    BiomeDefinition definition{};
    status = outReport.SourceSchemaVersion == BIOME_DEFINITION_SCHEMA_VERSION
                 ? ReadSchema2(document.Root(), failure, definition)
                 : ReadSchema1(document.Root(), failure, definition);
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    outReport.WasUpgraded = outReport.SourceSchemaVersion != BIOME_DEFINITION_SCHEMA_VERSION;
    outDefinition = foundation::Move(definition);
    return BiomeStatus::Success;
}

BiomeStatus TryWriteBiomeDefinitionSource(const BiomeDefinition& definition,
                                          foundation::Array<uint8>& outBytes) noexcept
{
    BiomeDefinition canonical = definition;
    SortBiomeDefinition(canonical);
    return TryWriteCanonical([&canonical](CanonicalWriter& inoutWriter) { WriteDefinition(canonical, inoutWriter); },
                             outBytes);
}

BiomeStatus
TryReadBiomePaletteSource(std::string_view text, BiomePalette& outPalette, BiomeSourceReport& outReport) noexcept
{
    outReport = {};
    SourceFailure failure(outReport);
    parsing::JsonDocument document;
    BiomeStatus status = ReadDocument(text, MAX_BIOME_SOURCE_BYTES, document, failure);
    if (status == BiomeStatus::Success)
    {
        status =
            ReadSchema(document.Root(), BIOME_PALETTE_SCHEMA_VERSION, BIOME_PALETTE_SCHEMA_VERSION, failure, outReport);
    }
    const JsonValue root = document.Root();
    const PathBuffer rootPath{};
    if (status == BiomeStatus::Success)
    {
        status = CheckMembers(root, {"schema", "id", "revision", "bindings"}, rootPath, failure);
    }
    BiomePalette palette{};
    if (status == BiomeStatus::Success)
    {
        status = ReadBoundedText(root.Get("id"), MakePath(rootPath, "id"), true, failure, palette.Id);
    }
    if (status == BiomeStatus::Success)
    {
        status = ReadUnsigned(root.Get("revision"), MakePath(rootPath, "revision"), 1, failure, palette.Revision);
    }
    if (status != BiomeStatus::Success)
    {
        return status;
    }
    const PathBuffer bindingsPath = MakePath(rootPath, "bindings");
    const JsonValue bindings = root.Get("bindings");
    if (bindings.Valid() == true && bindings.Array() == false)
    {
        return failure.Malformed(bindingsPath, "Expected an array of bindings.");
    }
    const usize count = bindings.Valid() == true ? bindings.Count() : 0;
    if (count > MAX_BIOME_PALETTE_BINDINGS)
    {
        return failure.Capacity(bindingsPath, MAX_BIOME_PALETTE_BINDINGS);
    }
    if (palette.Bindings.TryEnsureCapacity(count) == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    for (usize i = 0; i < count; ++i)
    {
        const JsonValue value = bindings.At(i);
        const PathBuffer path = MakePath(bindingsPath, i);
        BiomePaletteBinding binding{};
        status = CheckMembers(value, {"biome", "slot", "assets"}, path, failure);
        if (status == BiomeStatus::Success)
        {
            status = ReadBoundedText(value.Get("biome"), MakePath(path, "biome"), true, failure, binding.Biome);
        }
        if (status == BiomeStatus::Success)
        {
            status = ReadBoundedText(value.Get("slot"), MakePath(path, "slot"), true, failure, binding.Slot);
        }
        if (status != BiomeStatus::Success)
        {
            return status;
        }
        const PathBuffer assetsPath = MakePath(path, "assets");
        const JsonValue assets = value.Get("assets");
        if (assets.Array() == false)
        {
            return failure.Malformed(assetsPath, "Expected an array of {resource, weight}.");
        }
        if (assets.Count() > MAX_BIOME_BINDING_ASSETS)
        {
            return failure.Capacity(assetsPath, MAX_BIOME_BINDING_ASSETS);
        }
        for (usize asset = 0; asset < assets.Count(); ++asset)
        {
            const JsonValue entry = assets.At(asset);
            const PathBuffer assetPath = MakePath(assetsPath, asset);
            BiomePaletteAsset bound{};
            std::string_view resource;
            status = CheckMembers(entry, {"resource", "weight"}, assetPath, failure);
            if (status == BiomeStatus::Success)
            {
                status = ReadText(entry.Get("resource"), MakePath(assetPath, "resource"), true, failure, resource);
            }
            if (status == BiomeStatus::Success && bound.Resource.Set(resource) == false)
            {
                status = failure.Malformed(MakePath(assetPath, "resource"), "Resource ID exceeds 128 bytes.");
            }
            if (status == BiomeStatus::Success)
            {
                status = ReadUnsigned(entry.Get("weight"), MakePath(assetPath, "weight"), 1, failure, bound.Weight);
            }
            if (status != BiomeStatus::Success)
            {
                return status;
            }
            if (binding.Assets.TryAdd(bound) == false)
            {
                return failure.Capacity(assetsPath, MAX_BIOME_BINDING_ASSETS);
            }
        }
        if (palette.Bindings.TryAdd(binding) == false)
        {
            return BiomeStatus::AllocationFailed;
        }
    }
    outPalette.Id = palette.Id;
    outPalette.Revision = palette.Revision;
    outPalette.Bindings.Swap(palette.Bindings);
    return BiomeStatus::Success;
}

BiomeStatus TryWriteBiomePaletteSource(const BiomePalette& palette, foundation::Array<uint8>& outBytes) noexcept
{
    BiomePalette canonical{};
    canonical.Id = palette.Id;
    canonical.Revision = palette.Revision;
    if (canonical.Bindings.TryAddRange({palette.Bindings.GetData(), palette.Bindings.GetSize()}) == false)
    {
        return BiomeStatus::AllocationFailed;
    }
    SortBiomePalette(canonical);
    return TryWriteCanonical([&canonical](CanonicalWriter& inoutWriter) { WritePalette(canonical, inoutWriter); },
                             outBytes);
}

} // namespace ludus::content::procedural
