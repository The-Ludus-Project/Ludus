// EG5 climate profiles: the strict *.climateprofile.json reader and the profile rules.
#include <ludus/content/procedural/climate/climate_profile.h>

#include "internal/climate_text.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <initializer_list>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
namespace parsing = foundation::parsing;
using parsing::JsonValue;

/// Members of the largest source object: one weather state.
constexpr usize MAX_PROFILE_OBJECT_MEMBERS = 16;
constexpr std::string_view SCHEMA_REPAIR = "Compare the file with the climate profile schema in the documentation.";

[[nodiscard]] ClimatePropertyPath MakePath(const ClimatePropertyPath& parent, std::string_view member) noexcept
{
    ClimatePropertyPath path = parent;
    AppendClimateTexts(path, {path.IsEmpty() == true ? "" : ".", member});
    return path;
}

[[nodiscard]] ClimatePropertyPath MakePath(const ClimatePropertyPath& parent, usize index) noexcept
{
    ClimatePropertyPath path = parent;
    AppendClimateText(path, "[");
    AppendClimateNumber(path, static_cast<float64>(index));
    AppendClimateText(path, "]");
    return path;
}

/// Records the first problem of a profile.
class FailureRecorder final
{
public:
    explicit FailureRecorder(ClimateProfileFailure& inoutFailure) noexcept : mFailure(inoutFailure)
    {
        mFailure = {};
    }

    // NOLINTBEGIN(bugprone-easily-swappable-parameters): message and repair are distinct named sentences.
    [[nodiscard]] ClimateProfileStatus Fail(ClimateProfileStatus status,
                                            const ClimatePropertyPath& path,
                                            std::string_view message,
                                            std::string_view repair) noexcept
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        ClimateMessageBuffer messageText{};
        AppendClimateText(messageText, message);
        ClimateMessageBuffer repairText{};
        AppendClimateText(repairText, repair);
        mFailure.Property = path;
        SetClimateMessage(mFailure.Message, messageText);
        SetClimateMessage(mFailure.Repair, repairText);
        return status;
    }

    /// Report a list or name beyond its limit.
    [[nodiscard]] ClimateProfileStatus
    FailCapacity(const ClimatePropertyPath& path, usize limit, std::string_view unit) noexcept
    {
        ClimateMessageBuffer message{};
        AppendClimateTexts(message, {"'", path.GetView(), "' holds at most "});
        AppendClimateNumber(message, static_cast<float64>(limit));
        AppendClimateTexts(message, {" ", unit, "."});
        ClimateMessageBuffer repair{};
        AppendClimateTexts(repair, {"Shorten '", path.GetView(), "'."});
        return Fail(ClimateProfileStatus::CapacityExceeded, path, message.GetView(), repair.GetView());
    }

private:
    ClimateProfileFailure& mFailure;
};

/// One required number of a source object.
struct NumberMember final
{
    std::string_view Key;
    float64* Destination;
};

/// Whether every member of value is in the list.
[[nodiscard]] ClimateProfileStatus CheckMembers(JsonValue value,
                                                std::initializer_list<std::string_view> allowed,
                                                const ClimatePropertyPath& path,
                                                FailureRecorder& inoutFailure) noexcept
{
    if (value.Object() == false)
    {
        return inoutFailure.Fail(ClimateProfileStatus::MalformedSource, path, "Expected an object.", SCHEMA_REPAIR);
    }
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
            ClimateMessageBuffer repair{};
            AppendClimateTexts(repair, {"Remove '", key, "' or correct its spelling."});
            return inoutFailure.Fail(ClimateProfileStatus::MalformedSource,
                                     MakePath(path, key),
                                     "Unknown member.",
                                     repair.GetView());
        }
    }
    return ClimateProfileStatus::Success;
}

template <usize CAPACITY>
[[nodiscard]] ClimateProfileStatus ReadText(JsonValue value,
                                            const ClimatePropertyPath& path,
                                            bool isRequired,
                                            foundation::StaticString<CAPACITY>& outText,
                                            FailureRecorder& inoutFailure) noexcept
{
    if (value.Valid() == false && isRequired == false)
    {
        outText.Clear();
        return ClimateProfileStatus::Success;
    }
    std::string_view text;
    if (value.Valid() == false || value.String(text) == false)
    {
        return inoutFailure.Fail(ClimateProfileStatus::MalformedSource, path, "Expected text.", SCHEMA_REPAIR);
    }
    if (outText.TryAssign(text) != foundation::StringStatus::Ok)
    {
        return inoutFailure.FailCapacity(path, CAPACITY, "bytes of text");
    }
    return ClimateProfileStatus::Success;
}

[[nodiscard]] ClimateProfileStatus ReadNumbers(JsonValue object,
                                               const ClimatePropertyPath& path,
                                               std::initializer_list<NumberMember> members,
                                               FailureRecorder& inoutFailure) noexcept
{
    for (const NumberMember& member : members)
    {
        const JsonValue value = object.Get(member.Key);
        if (value.Valid() == false || value.Number(*member.Destination) == false)
        {
            return inoutFailure.Fail(ClimateProfileStatus::MalformedSource,
                                     MakePath(path, member.Key),
                                     "Expected a number.",
                                     SCHEMA_REPAIR);
        }
    }
    return ClimateProfileStatus::Success;
}

[[nodiscard]] ClimateProfileStatus ReadState(JsonValue value,
                                             const ClimatePropertyPath& path,
                                             ClimateSeasonState& outState,
                                             FailureRecorder& inoutFailure) noexcept
{
    ClimateProfileStatus status = CheckMembers(value,
                                               {"name",
                                                "share",
                                                "temperature",
                                                "humidity",
                                                "groundWind",
                                                "cloudWind",
                                                "cloudCoverage",
                                                "cloudType",
                                                "cloudDensity",
                                                "fogExtinction",
                                                "fogScaleHeight",
                                                "precipitation"},
                                               path,
                                               inoutFailure);
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadText(value.Get("name"), MakePath(path, "name"), true, outState.Name, inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadNumbers(value,
                             path,
                             {
                                 {"share", &outState.Share},
                                 {"temperature", &outState.TemperatureCelsius},
                                 {"humidity", &outState.RelativeHumidity},
                                 {"groundWind", &outState.GroundWindMetresPerSecond},
                                 {"cloudWind", &outState.CloudWindMetresPerSecond},
                                 {"cloudCoverage", &outState.CloudCoverage},
                                 {"cloudType", &outState.CloudType},
                                 {"cloudDensity", &outState.CloudDensityScale},
                                 {"fogExtinction", &outState.FogExtinctionPerMetre},
                                 {"fogScaleHeight", &outState.FogScaleHeightMetres},
                                 {"precipitation", &outState.PrecipitationMillimetresPerHour},
                             },
                             inoutFailure);
    }
    return status;
}

[[nodiscard]] ClimateProfileStatus ReadSeason(JsonValue value,
                                              const ClimatePropertyPath& path,
                                              ClimateSeason& outSeason,
                                              FailureRecorder& inoutFailure) noexcept
{
    ClimateProfileStatus status = CheckMembers(value, {"name", "windFrom", "states"}, path, inoutFailure);
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadText(value.Get("name"), MakePath(path, "name"), true, outSeason.Name, inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadNumbers(value, path, {{"windFrom", &outSeason.WindFromDegrees}}, inoutFailure);
    }
    if (status != ClimateProfileStatus::Success)
    {
        return status;
    }
    const JsonValue states = value.Get("states");
    const ClimatePropertyPath statesPath = MakePath(path, "states");
    if (states.Array() == false)
    {
        return inoutFailure.Fail(ClimateProfileStatus::MalformedSource, statesPath, "Expected a list.", SCHEMA_REPAIR);
    }
    if (states.Count() > MAX_CLIMATE_SEASON_STATES)
    {
        return inoutFailure.FailCapacity(statesPath, MAX_CLIMATE_SEASON_STATES, "states");
    }
    for (usize i = 0; i < states.Count(); ++i)
    {
        ClimateSeasonState state{};
        status = ReadState(states.At(i), MakePath(statesPath, i), state, inoutFailure);
        if (status != ClimateProfileStatus::Success)
        {
            return status;
        }
        const bool isAdded = outSeason.States.TryAdd(state);
        LUDUS_ASSERT(isAdded == true);
        static_cast<void>(isAdded);
    }
    return ClimateProfileStatus::Success;
}

[[nodiscard]] ClimateProfileStatus
ReadProfile(JsonValue root, ClimateProfile& outProfile, FailureRecorder& inoutFailure) noexcept
{
    const ClimatePropertyPath rootPath{};
    ClimateProfileStatus status = CheckMembers(root,
                                               {"schema",
                                                "name",
                                                "normalsSource",
                                                "terrainResponseSource",
                                                "referenceHeight",
                                                "temperaturePerKilometre",
                                                "temperaturePerExposure",
                                                "precipitationGainPerKilometre",
                                                "windGainPerKilometre",
                                                "seasons"},
                                               rootPath,
                                               inoutFailure);
    if (status != ClimateProfileStatus::Success)
    {
        return status;
    }
    foundation::uint64 schema = 0;
    if (root.Get("schema").Integer(schema) == false || schema != CLIMATE_PROFILE_SCHEMA_VERSION)
    {
        return inoutFailure.Fail(ClimateProfileStatus::UnsupportedSchema,
                                 MakePath(rootPath, "schema"),
                                 "This Ludus reads climate profile schema 1.",
                                 "Set \"schema\": 1 after checking the file against the documented schema.");
    }
    status = ReadText(root.Get("name"), MakePath(rootPath, "name"), true, outProfile.Name, inoutFailure);
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadText(root.Get("normalsSource"),
                          MakePath(rootPath, "normalsSource"),
                          false,
                          outProfile.NormalsSource,
                          inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadText(root.Get("terrainResponseSource"),
                          MakePath(rootPath, "terrainResponseSource"),
                          false,
                          outProfile.TerrainResponseSource,
                          inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = ReadNumbers(root,
                             rootPath,
                             {
                                 {"referenceHeight", &outProfile.ReferenceHeightMetres},
                                 {"temperaturePerKilometre", &outProfile.TemperaturePerKilometre},
                                 {"temperaturePerExposure", &outProfile.TemperaturePerExposure},
                                 {"precipitationGainPerKilometre", &outProfile.PrecipitationGainPerKilometre},
                                 {"windGainPerKilometre", &outProfile.WindGainPerKilometre},
                             },
                             inoutFailure);
    }
    if (status != ClimateProfileStatus::Success)
    {
        return status;
    }
    const JsonValue seasons = root.Get("seasons");
    const ClimatePropertyPath seasonsPath = MakePath(rootPath, "seasons");
    if (seasons.Array() == false)
    {
        return inoutFailure.Fail(ClimateProfileStatus::MalformedSource, seasonsPath, "Expected a list.", SCHEMA_REPAIR);
    }
    if (seasons.Count() > MAX_CLIMATE_PROFILE_SEASONS)
    {
        return inoutFailure.FailCapacity(seasonsPath, MAX_CLIMATE_PROFILE_SEASONS, "seasons");
    }
    for (usize i = 0; i < seasons.Count(); ++i)
    {
        ClimateSeason season{};
        status = ReadSeason(seasons.At(i), MakePath(seasonsPath, i), season, inoutFailure);
        if (status != ClimateProfileStatus::Success)
        {
            return status;
        }
        const bool isAdded = outProfile.Seasons.TryAdd(season);
        LUDUS_ASSERT(isAdded == true);
        static_cast<void>(isAdded);
    }
    return ClimateProfileStatus::Success;
}

[[nodiscard]] ClimateProfileStatus CheckFinite(const ClimatePropertyPath& path,
                                               std::initializer_list<NumberMember> members,
                                               bool isNonnegative,
                                               FailureRecorder& inoutFailure) noexcept
{
    for (const NumberMember& member : members)
    {
        const float64 value = *member.Destination;
        if (math::IsFinite(value) == false || (isNonnegative == true && value < 0))
        {
            return inoutFailure.Fail(ClimateProfileStatus::InvalidValue,
                                     MakePath(path, member.Key),
                                     isNonnegative == true ? "The value must be zero or more."
                                                           : "The value must be a finite number.",
                                     "Enter a value in the documented unit.");
        }
    }
    return ClimateProfileStatus::Success;
}

template <usize CAPACITY>
[[nodiscard]] ClimateProfileStatus CheckName(const foundation::StaticString<CAPACITY>& name,
                                             const ClimatePropertyPath& path,
                                             FailureRecorder& inoutFailure) noexcept
{
    if (name.IsEmpty() == true || name.GetView().front() == ' ' || name.GetView().back() == ' ')
    {
        return inoutFailure.Fail(ClimateProfileStatus::InvalidValue,
                                 MakePath(path, "name"),
                                 "A name needs text without spaces at its ends.",
                                 "Enter a short name.");
    }
    return ClimateProfileStatus::Success;
}

/// Reject a name that an earlier item of the same list uses.
template <typename ItemList>
[[nodiscard]] ClimateProfileStatus CheckNameIsUnique(const ItemList& items,
                                                     usize index,
                                                     const ClimatePropertyPath& path,
                                                     FailureRecorder& inoutFailure) noexcept
{
    for (usize i = 0; i < index; ++i)
    {
        if (items[i].Name.GetView() == items[index].Name.GetView())
        {
            return inoutFailure.Fail(ClimateProfileStatus::InvalidValue,
                                     MakePath(path, "name"),
                                     "Two entries of this list share the name.",
                                     "Give each season, and each state in a season, its own name.");
        }
    }
    return ClimateProfileStatus::Success;
}

[[nodiscard]] ClimateProfileStatus CheckState(const ClimateSeason& season,
                                              usize index,
                                              const ClimatePropertyPath& path,
                                              FailureRecorder& inoutFailure) noexcept
{
    ClimateSeasonState state = season.States[index];
    ClimateProfileStatus status = CheckName(state.Name, path, inoutFailure);
    if (status == ClimateProfileStatus::Success)
    {
        status = CheckNameIsUnique(season.States, index, path, inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = CheckFinite(path,
                             {
                                 {"temperature", &state.TemperatureCelsius},
                                 {"humidity", &state.RelativeHumidity},
                                 {"cloudCoverage", &state.CloudCoverage},
                                 {"cloudType", &state.CloudType},
                                 {"cloudDensity", &state.CloudDensityScale},
                                 {"fogExtinction", &state.FogExtinctionPerMetre},
                                 {"fogScaleHeight", &state.FogScaleHeightMetres},
                             },
                             false,
                             inoutFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        status = CheckFinite(path,
                             {
                                 {"share", &state.Share},
                                 {"groundWind", &state.GroundWindMetresPerSecond},
                                 {"cloudWind", &state.CloudWindMetresPerSecond},
                                 {"precipitation", &state.PrecipitationMillimetresPerHour},
                             },
                             true,
                             inoutFailure);
    }
    if (status == ClimateProfileStatus::Success && state.Share == 0)
    {
        return inoutFailure.Fail(ClimateProfileStatus::InvalidValue,
                                 MakePath(path, "share"),
                                 "A share must be greater than zero.",
                                 "Enter a positive share or remove the state.");
    }
    return status;
}
} // namespace

ClimateProfileStatus ValidateClimateProfile(const ClimateProfile& profile, ClimateProfileFailure& outFailure) noexcept
{
    FailureRecorder failure(outFailure);
    const ClimatePropertyPath rootPath{};
    ClimateProfile numbers = profile;
    ClimateProfileStatus status = CheckName(profile.Name, rootPath, failure);
    if (status == ClimateProfileStatus::Success)
    {
        status = CheckFinite(rootPath,
                             {
                                 {"referenceHeight", &numbers.ReferenceHeightMetres},
                                 {"temperaturePerKilometre", &numbers.TemperaturePerKilometre},
                                 {"temperaturePerExposure", &numbers.TemperaturePerExposure},
                                 {"precipitationGainPerKilometre", &numbers.PrecipitationGainPerKilometre},
                                 {"windGainPerKilometre", &numbers.WindGainPerKilometre},
                             },
                             false,
                             failure);
    }
    const ClimatePropertyPath seasonsPath = MakePath(rootPath, "seasons");
    if (status == ClimateProfileStatus::Success && profile.Seasons.IsEmpty() == true)
    {
        return failure.Fail(ClimateProfileStatus::InvalidValue,
                            seasonsPath,
                            "A profile needs at least one season.",
                            "Add a season with at least one state.");
    }
    for (usize i = 0; i < profile.Seasons.GetSize() && status == ClimateProfileStatus::Success; ++i)
    {
        const ClimateSeason& season = profile.Seasons[i];
        const ClimatePropertyPath path = MakePath(seasonsPath, i);
        const ClimatePropertyPath statesPath = MakePath(path, "states");
        status = CheckName(season.Name, path, failure);
        if (status == ClimateProfileStatus::Success)
        {
            status = CheckNameIsUnique(profile.Seasons, i, path, failure);
        }
        if (status == ClimateProfileStatus::Success)
        {
            status = CheckFinite(path, {{"windFrom", &numbers.Seasons[i].WindFromDegrees}}, false, failure);
        }
        if (status == ClimateProfileStatus::Success && season.States.IsEmpty() == true)
        {
            return failure.Fail(ClimateProfileStatus::InvalidValue,
                                statesPath,
                                "A season needs at least one state.",
                                "Add a state to the season or remove the season.");
        }
        float64 totalShare = 0;
        for (usize state = 0; state < season.States.GetSize() && status == ClimateProfileStatus::Success; ++state)
        {
            status = CheckState(season, state, MakePath(statesPath, state), failure);
            totalShare += season.States[state].Share;
        }
        if (status == ClimateProfileStatus::Success && math::IsFinite(totalShare) == false)
        {
            return failure.Fail(ClimateProfileStatus::InvalidValue,
                                statesPath,
                                "The shares of the season add up to more than a number can hold.",
                                "Enter shares between 0 and 1.");
        }
    }
    return status;
}

ClimateProfileStatus
TryReadClimateProfile(std::string_view text, ClimateProfile& outProfile, ClimateProfileFailure& outFailure) noexcept
{
    FailureRecorder failure(outFailure);
    if (text.size() > MAX_CLIMATE_PROFILE_BYTES)
    {
        return failure.Fail(ClimateProfileStatus::CapacityExceeded,
                            {},
                            "The climate profile is larger than 64 KiB.",
                            "Remove the content that does not belong to the profile.");
    }
    parsing::JsonLimits limits{};
    limits.MaxInputBytes = MAX_CLIMATE_PROFILE_BYTES;
    limits.MaxObjectMembers = MAX_PROFILE_OBJECT_MEMBERS;
    parsing::JsonDocument document;
    parsing::ParseError error{};
    if (document.Read(text, error, limits) != parsing::ParseStatus::Ok)
    {
        ClimateMessageBuffer message{};
        AppendClimateText(message, "The climate profile is not valid JSON near byte ");
        AppendClimateNumber(message,
                            error.Offset == parsing::UNKNOWN_BYTE_OFFSET ? 0 : static_cast<float64>(error.Offset));
        AppendClimateText(message, ".");
        return failure.Fail(ClimateProfileStatus::MalformedSource,
                            {},
                            message.GetView(),
                            "Fix the JSON syntax at that position.");
    }
    ClimateProfile profile{};
    ClimateProfileStatus status = ReadProfile(document.Root(), profile, failure);
    if (status == ClimateProfileStatus::Success)
    {
        status = ValidateClimateProfile(profile, outFailure);
    }
    if (status == ClimateProfileStatus::Success)
    {
        outProfile = foundation::Move(profile);
    }
    return status;
}
} // namespace ludus::content::procedural
