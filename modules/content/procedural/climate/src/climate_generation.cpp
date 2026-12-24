// EG5 climate generation: presets, a full-year schedule per zone and feathered regions from a profile, a start season
// and terrain zones. The weather cooker owns the channel ranges; this file translates its findings to the season,
// state and zone that caused them.
#include <ludus/content/procedural/climate/climate_generation.h>

#include "internal/climate_response.h"
#include "internal/climate_text.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
namespace format = weather_format;
using format::WeatherChannel;
using foundation::uint64;

/// Steps per unit of the decimals that the Environment panel edits, so a generated value survives an edit unchanged.
constexpr float64 HUNDREDTHS = 100;
constexpr float64 THOUSANDTHS = 1000;
constexpr float64 MILLIONTHS = 1000000;
constexpr std::string_view NAME_SEPARATOR = " · ";

[[nodiscard]] float64 RoundToStep(float64 value, float64 stepsPerUnit) noexcept
{
    // Adding zero turns a negative zero, such as the X wind of a north wind, into zero.
    return (math::Floor((value * stepsPerUnit) + 0.5) / stepsPerUnit) + 0.0;
}

/// Fails with a message and a repair that name the record at fault.
class GenerationReport final
{
public:
    explicit GenerationReport(ClimateGenerationFailure& outFailure) noexcept : mFailure(outFailure)
    {
        mFailure = {};
    }
    [[nodiscard]] ClimateGenerationFailure& GetFailure() noexcept
    {
        return mFailure;
    }
    [[nodiscard]] ClimateGenerationStatus Fail(ClimateGenerationStatus status,
                                               const ClimateMessageBuffer& message,
                                               const ClimateMessageBuffer& repair) noexcept
    {
        SetClimateMessage(mFailure.Message, message);
        SetClimateMessage(mFailure.Repair, repair);
        return status;
    }
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): message and repair are distinct named sentences.
    [[nodiscard]] ClimateGenerationStatus
    Fail(ClimateGenerationStatus status, std::string_view message, std::string_view repair) noexcept
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        ClimateMessageBuffer messageText{};
        AppendClimateText(messageText, message);
        ClimateMessageBuffer repairText{};
        AppendClimateText(repairText, repair);
        return Fail(status, messageText, repairText);
    }

private:
    ClimateGenerationFailure& mFailure;
};

/// Display name, unit and admitted range of a channel, in the units the profile uses.
struct ChannelDescription final
{
    std::string_view Name;
    std::string_view Unit;
    float64 Minimum = 0;
    float64 Maximum = 0;
};

[[nodiscard]] constexpr float64 ConvertCode(foundation::int32 code, foundation::int32 codesPerUnit) noexcept
{
    return static_cast<float64>(code) / static_cast<float64>(codesPerUnit);
}

[[nodiscard]] ChannelDescription DescribeChannel(WeatherChannel channel) noexcept
{
    constexpr float64 MAX_WIND = ConvertCode(format::MAX_WIND_COMPONENT_CODE, format::LENGTH_CODES_PER_METRE);
    switch (channel)
    {
        case WeatherChannel::Temperature:
            return {"temperature",
                    " °C",
                    ConvertCode(format::MIN_TEMPERATURE_CODE, format::TEMPERATURE_CODES_PER_DEGREE),
                    ConvertCode(format::MAX_TEMPERATURE_CODE, format::TEMPERATURE_CODES_PER_DEGREE)};
        case WeatherChannel::RelativeHumidity:
            return {"humidity", "", 0, 1};
        case WeatherChannel::GroundWindX:
        case WeatherChannel::GroundWindY:
        case WeatherChannel::GroundWindZ:
            return {"ground wind component", " m/s", -MAX_WIND, MAX_WIND};
        case WeatherChannel::CloudWindX:
        case WeatherChannel::CloudWindY:
        case WeatherChannel::CloudWindZ:
            return {"cloud wind component", " m/s", -MAX_WIND, MAX_WIND};
        case WeatherChannel::CloudCoverage:
            return {"cloud coverage", "", 0, 1};
        case WeatherChannel::CloudType:
            return {"cloud type", "", 0, 1};
        case WeatherChannel::CloudDensityScale:
            return {"cloud density", "", 0, ConvertCode(format::MAX_CLOUD_DENSITY_SCALE_CODE, format::FRACTION_ONE)};
        case WeatherChannel::FogExtinction:
            return {"fog extinction",
                    " per metre",
                    0,
                    ConvertCode(format::MAX_FOG_EXTINCTION_CODE, format::FOG_EXTINCTION_CODES_PER_INVERSE_METRE)};
        case WeatherChannel::FogScaleHeight:
            return {"fog scale height",
                    " m",
                    0,
                    ConvertCode(format::MAX_FOG_SCALE_HEIGHT_CODE, format::LENGTH_CODES_PER_METRE)};
        case WeatherChannel::Precipitation:
            return {"precipitation",
                    " mm/h",
                    0,
                    ConvertCode(format::MAX_PRECIPITATION_CODE, format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR)};
    }
    return {};
}

[[nodiscard]] float64 GetChannelValue(const weather::WeatherPresetSource& preset, WeatherChannel channel) noexcept
{
    switch (channel)
    {
        case WeatherChannel::Temperature:
            return preset.TemperatureCelsius;
        case WeatherChannel::RelativeHumidity:
            return preset.RelativeHumidity;
        case WeatherChannel::GroundWindX:
            return preset.GroundWindWorld.X;
        case WeatherChannel::GroundWindY:
            return preset.GroundWindWorld.Y;
        case WeatherChannel::GroundWindZ:
            return preset.GroundWindWorld.Z;
        case WeatherChannel::CloudWindX:
            return preset.CloudWindWorld.X;
        case WeatherChannel::CloudWindY:
            return preset.CloudWindWorld.Y;
        case WeatherChannel::CloudWindZ:
            return preset.CloudWindWorld.Z;
        case WeatherChannel::CloudCoverage:
            return preset.CloudCoverage;
        case WeatherChannel::CloudType:
            return preset.CloudType;
        case WeatherChannel::CloudDensityScale:
            return preset.CloudDensityScale;
        case WeatherChannel::FogExtinction:
            return preset.FogExtinctionPerMetre;
        case WeatherChannel::FogScaleHeight:
            return preset.FogScaleHeightMetres;
        case WeatherChannel::Precipitation:
            return preset.PrecipitationMillimetresPerHour;
    }
    return 0;
}

[[nodiscard]] uint32 CountStates(const ClimateProfile& profile) noexcept
{
    usize count = 0;
    for (const ClimateSeason& season : profile.Seasons)
    {
        count += season.States.GetSize();
    }
    return static_cast<uint32>(count);
}

/// Report a climate whose presets or schedule entries do not fit, with the zone count that would.
[[nodiscard]] ClimateGenerationStatus
CheckCounts(const ClimateProfile& profile, const ClimateZones& zones, GenerationReport& inoutReport) noexcept
{
    const uint32 stateCount = CountStates(profile);
    const uint32 zoneCount = static_cast<uint32>(zones.GetSize());
    const uint32 required = stateCount * zoneCount;
    // Every state is one preset and one schedule entry, so the smaller limit decides.
    constexpr uint32 LIMIT = math::Min(format::MAX_WEATHER_PRESETS, format::MAX_WEATHER_SCHEDULE_ENTRIES);
    if (required <= LIMIT)
    {
        return ClimateGenerationStatus::Success;
    }
    ClimateMessageBuffer message{};
    AppendClimateTexts(message, {"\"", profile.Name.GetView(), "\" has "});
    AppendClimateNumber(message, stateCount);
    AppendClimateText(message, " weather states over its seasons; with ");
    AppendClimateNumber(message, zoneCount - 1);
    AppendClimateText(message, " regions it needs ");
    AppendClimateNumber(message, required);
    AppendClimateText(message, " presets. The weather format holds ");
    AppendClimateNumber(message, LIMIT);
    AppendClimateText(message, ".");
    ClimateMessageBuffer repair{};
    const uint32 possibleZones = LIMIT / stateCount;
    if (possibleZones > 0)
    {
        const uint32 possibleStates = LIMIT / zoneCount;
        AppendClimateText(repair, "Set the region limit to ");
        AppendClimateNumber(repair, possibleZones - 1);
        AppendClimateText(repair,
                          possibleZones == 1 ? ", or reduce the profile to " : " or less, or reduce the profile to ");
        AppendClimateNumber(repair, possibleStates);
        AppendClimateText(repair, " states.");
    }
    else
    {
        AppendClimateText(repair, "Reduce the profile to ");
        AppendClimateNumber(repair, LIMIT);
        AppendClimateText(repair, " states or fewer.");
    }
    inoutReport.GetFailure().Required = required;
    inoutReport.GetFailure().Limit = LIMIT;
    return inoutReport.Fail(ClimateGenerationStatus::LimitExceeded, message, repair);
}

[[nodiscard]] ClimateGenerationStatus CheckArguments(const ClimateProfile& profile,
                                                     const ClimateZones& zones,
                                                     const ClimateGenerationParameters& parameters,
                                                     GenerationReport& inoutReport) noexcept
{
    ClimateProfileFailure profileFailure{};
    if (ValidateClimateProfile(profile, profileFailure) != ClimateProfileStatus::Success)
    {
        return inoutReport.Fail(ClimateGenerationStatus::InvalidProfile,
                                profileFailure.Message.View(),
                                profileFailure.Repair.View());
    }
    if (parameters.StartSeason >= profile.Seasons.GetSize())
    {
        return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument,
                                "The start season does not exist in the profile.",
                                "Choose one of the profile's seasons.");
    }
    if (parameters.SeasonTicks == 0)
    {
        return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument,
                                "A season lasts zero ticks.",
                                "Enter a season length of at least one tick.");
    }
    bool areZonesValid = zones.IsEmpty() == false && zones[0].Key == 0;
    for (usize i = 1; i < zones.GetSize(); ++i)
    {
        areZonesValid = areZonesValid == true && zones[i].Key > 0 && zones[i].Key < MAX_CLIMATE_ZONES;
        for (usize other = 0; other < i; ++other)
        {
            areZonesValid = areZonesValid == true && zones[other].Key != zones[i].Key;
        }
    }
    if (areZonesValid == false)
    {
        return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument,
                                "The climate zones do not start with the surroundings or repeat a key.",
                                "Derive the zones again from the terrain.");
    }
    return CheckCounts(profile, zones, inoutReport);
}

/// Velocity of the season's wind at a speed, toward which the air moves.
[[nodiscard]] foundation::math::Vector3d ComputeWind(const ClimateSeason& season, float64 speed) noexcept
{
    const float64 bearing = math::DegreesToRadians(season.WindFromDegrees);
    // From north (-Z) the air moves toward +Z, and from east (+X) toward -X.
    return {RoundToStep(-math::Sin(bearing) * speed, HUNDREDTHS),
            0,
            RoundToStep(math::Cos(bearing) * speed, HUNDREDTHS)};
}

/// Factor of a relative change per kilometre; never negative.
[[nodiscard]] float64
ComputeHeightFactor(const ClimateProfile& profile, float64 gainPerKilometre, const ClimateZone& zone) noexcept
{
    const float64 kilometres = (zone.HeightMetres - profile.ReferenceHeightMetres) / METRES_PER_KILOMETRE;
    return math::Max(1 + (gainPerKilometre * kilometres), 0.0);
}

/// Append parts as one label, separated by a middle dot.
[[nodiscard]] ClimateLabelText MakeLabel(std::initializer_list<std::string_view> parts) noexcept
{
    ClimateLabelText label{};
    for (const std::string_view part : parts)
    {
        AppendClimateTexts(label, {label.IsEmpty() == true ? "" : NAME_SEPARATOR, part});
    }
    return label;
}

/// Indices of the zone, season and weather state that one preset describes.
struct PresetAddress final
{
    uint32 Zone = 0;
    uint32 Season = 0;
    uint32 State = 0;
};

[[nodiscard]] GeneratedClimatePreset MakePreset(const ClimateProfile& profile,
                                                const ClimateZones& zones,
                                                const ClimateGenerationParameters& parameters,
                                                const PresetAddress& address) noexcept
{
    const ClimateZone& zone = zones[address.Zone];
    const ClimateSeason& season = profile.Seasons[address.Season];
    const ClimateSeasonState& state = season.States[address.State];
    const float64 windFactor = ComputeHeightFactor(profile, profile.WindGainPerKilometre, zone);
    const float64 rainFactor = ComputeHeightFactor(profile, profile.PrecipitationGainPerKilometre, zone);
    GeneratedClimatePreset preset{};
    preset.Zone = address.Zone;
    preset.Season = address.Season;
    preset.State = address.State;
    preset.Name = address.Zone == 0 ? MakeLabel({season.Name.GetView(), state.Name.GetView()})
                                    : MakeLabel({season.Name.GetView(), state.Name.GetView(), zone.Name.GetView()});
    preset.NormalTemperatureCelsius = state.TemperatureCelsius;
    preset.HeightTemperatureCelsius = ComputeHeightTemperature(profile, zone.HeightMetres);
    preset.ExposureTemperatureCelsius = ComputeExposureTemperature(profile, zone.ExposureDeparture);
    const float64 temperature =
        preset.NormalTemperatureCelsius + preset.HeightTemperatureCelsius + preset.ExposureTemperatureCelsius;
    preset.Source =
    {
        .Id = GetGeneratedClimatePresetId(zone.Key, address.Season, address.State),
        .Revision = parameters.Revision,
        .TemperatureCelsius = RoundToStep(temperature, HUNDREDTHS),
        .RelativeHumidity = RoundToStep(state.RelativeHumidity, THOUSANDTHS),
        .GroundWindWorld = ComputeWind(season, state.GroundWindMetresPerSecond * windFactor),
        .CloudWindWorld = ComputeWind(season, state.CloudWindMetresPerSecond * windFactor),
        .CloudCoverage = RoundToStep(state.CloudCoverage, THOUSANDTHS),
        .CloudType = RoundToStep(state.CloudType, THOUSANDTHS),
        .CloudDensityScale = RoundToStep(state.CloudDensityScale, THOUSANDTHS),
        .FogExtinctionPerMetre = RoundToStep(state.FogExtinctionPerMetre, MILLIONTHS),
        .FogScaleHeightMetres = RoundToStep(state.FogScaleHeightMetres, HUNDREDTHS),
        .PrecipitationMillimetresPerHour = RoundToStep(state.PrecipitationMillimetresPerHour * rainFactor, HUNDREDTHS),
    };
    return preset;
}

/// Add the entries of one season. Cumulative rounding makes the states fill the season exactly.
[[nodiscard]] ClimateGenerationStatus AddSeasonEntries(const ClimateProfile& profile,
                                                       uint32 zoneIndex,
                                                       uint32 seasonIndex,
                                                       GeneratedClimate& inoutClimate,
                                                       GenerationReport& inoutReport) noexcept
{
    const ClimateGenerationParameters& parameters = inoutClimate.Parameters;
    const ClimateSeason& season = profile.Seasons[seasonIndex];
    float64 totalShare = 0;
    for (const ClimateSeasonState& state : season.States)
    {
        totalShare += state.Share;
    }
    const float64 seasonTicks = static_cast<float64>(parameters.SeasonTicks);
    float64 share = 0;
    uint32 start = 0;
    for (uint32 i = 0; i < season.States.GetSize(); ++i)
    {
        share += season.States[i].Share;
        const bool isLast = i + 1 == season.States.GetSize();
        const uint32 end = isLast == true
                               ? parameters.SeasonTicks
                               : static_cast<uint32>(math::Floor((seasonTicks * (share / totalShare)) + 0.5));
        const uint32 length = end - start;
        start = end;
        if (length == 0 || length < parameters.BlendTicks)
        {
            ClimateMessageBuffer message{};
            AppendClimateTexts(message,
                               {"\"", season.States[i].Name.GetView(), "\" in ", season.Name.GetView(), " lasts "});
            AppendClimateNumber(message, length);
            AppendClimateText(message, " ticks, shorter than the transition of ");
            AppendClimateNumber(message, parameters.BlendTicks);
            AppendClimateText(message, " ticks.");
            ClimateMessageBuffer repair{};
            AppendClimateText(repair, "Lengthen the season, shorten the transition or raise the state's share.");
            ClimateGenerationFailure& failure = inoutReport.GetFailure();
            failure.HasRecord = true;
            failure.Zone = zoneIndex;
            failure.Season = seasonIndex;
            failure.State = i;
            return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument, message, repair);
        }
        const bool isAdded = inoutClimate.Entries.TryAdd(
        {
            .PresetId = GetGeneratedClimatePresetId(inoutClimate.Zones[zoneIndex].Key, seasonIndex, i),
            .HoldTicks = length - parameters.BlendTicks,
            .BlendTicks = parameters.BlendTicks,
        });
        LUDUS_ASSERT(isAdded == true);
        static_cast<void>(isAdded);
    }
    return ClimateGenerationStatus::Success;
}

/// Add one zone's presets, its schedule from the start season and its region.
[[nodiscard]] ClimateGenerationStatus AddZone(const ClimateProfile& profile,
                                              uint32 zoneIndex,
                                              GeneratedClimate& inoutClimate,
                                              GenerationReport& inoutReport) noexcept
{
    const ClimateZone& zone = inoutClimate.Zones[zoneIndex];
    const uint32 seasonCount = static_cast<uint32>(profile.Seasons.GetSize());
    bool isAdded = true;
    for (uint32 season = 0; season < seasonCount; ++season)
    {
        for (uint32 state = 0; state < profile.Seasons[season].States.GetSize(); ++state)
        {
            isAdded =
                isAdded == true &&
                inoutClimate.Presets.TryAdd(
                    MakePreset(profile, inoutClimate.Zones, inoutClimate.Parameters, {zoneIndex, season, state})) ==
                    true;
        }
    }
    GeneratedClimateSchedule schedule{};
    schedule.Id = GetGeneratedClimateZoneId(zone.Key);
    schedule.Name = MakeLabel({"Seasons", zone.Name.GetView()});
    schedule.Zone = zoneIndex;
    schedule.FirstEntry = static_cast<uint32>(inoutClimate.Entries.GetSize());
    for (uint32 offset = 0; offset < seasonCount; ++offset)
    {
        const uint32 season = (inoutClimate.Parameters.StartSeason + offset) % seasonCount;
        const ClimateGenerationStatus status = AddSeasonEntries(profile, zoneIndex, season, inoutClimate, inoutReport);
        if (status != ClimateGenerationStatus::Success)
        {
            return status;
        }
    }
    schedule.EntryCount = static_cast<uint32>(inoutClimate.Entries.GetSize()) - schedule.FirstEntry;
    isAdded = isAdded == true && inoutClimate.Schedules.TryAdd(schedule) == true;
    if (zone.Key != 0)
    {
        const weather::WeatherBoundsMetres& domain = inoutClimate.Parameters.DomainWorld;
        GeneratedClimateRegion region{};
        region.Name = zone.Name;
        region.Zone = zoneIndex;
        region.Source.Id = schedule.Id;
        region.Source.ScheduleId = schedule.Id;
        region.Source.BoundsWorld =
        {
            .MinimumX = math::Max(RoundToStep(zone.BoundsWorld.MinimumX, HUNDREDTHS), domain.MinimumX),
            .MinimumZ = math::Max(RoundToStep(zone.BoundsWorld.MinimumZ, HUNDREDTHS), domain.MinimumZ),
            .MaximumX = math::Min(RoundToStep(zone.BoundsWorld.MaximumX, HUNDREDTHS), domain.MaximumX),
            .MaximumZ = math::Min(RoundToStep(zone.BoundsWorld.MaximumZ, HUNDREDTHS), domain.MaximumZ),
        };
        region.Source.FeatherMetres = RoundToStep(zone.FeatherMetres, HUNDREDTHS);
        isAdded = isAdded == true && inoutClimate.Regions.TryAdd(region) == true;
    }
    LUDUS_ASSERT(isAdded == true);
    static_cast<void>(isAdded);
    return ClimateGenerationStatus::Success;
}

void AddAssumptions(const ClimateProfile& profile, GeneratedClimate& inoutClimate) noexcept
{
    bool hasTerrain = false;
    for (const ClimateZone& zone : inoutClimate.Zones)
    {
        hasTerrain = hasTerrain == true || zone.HasTerrainEvidence == true;
    }
    foundation::StaticArray<bool, CLIMATE_ASSUMPTION_COUNT> applies{};
    applies[static_cast<usize>(ClimateAssumption::SeasonalNormals)] = profile.NormalsSource.IsEmpty();
    applies[static_cast<usize>(ClimateAssumption::TerrainResponse)] =
        hasTerrain == true && profile.TerrainResponseSource.IsEmpty() == true;
    applies[static_cast<usize>(ClimateAssumption::NoTerrain)] = hasTerrain == false;
    applies[static_cast<usize>(ClimateAssumption::EqualSeasons)] = true;
    applies[static_cast<usize>(ClimateAssumption::UniformMoisture)] = hasTerrain;
    applies[static_cast<usize>(ClimateAssumption::ReferenceSun)] =
        hasTerrain == true && profile.TemperaturePerExposure != 0;
    for (usize i = 0; i < CLIMATE_ASSUMPTION_COUNT; ++i)
    {
        if (applies[i] == true)
        {
            const bool isAdded = inoutClimate.Assumptions.TryAdd(static_cast<ClimateAssumption>(i));
            LUDUS_ASSERT(isAdded == true);
            static_cast<void>(isAdded);
        }
    }
}

/// Name the preset and channel that the cooker rejected.
[[nodiscard]] ClimateGenerationStatus ReportChannel(const GeneratedClimate& climate,
                                                    const weather::ClimateCookResult& result,
                                                    GenerationReport& inoutReport) noexcept
{
    const GeneratedClimatePreset* presetOrNull = nullptr;
    for (const GeneratedClimatePreset& preset : climate.Presets)
    {
        if (preset.Source.Id == result.SubjectId)
        {
            presetOrNull = &preset;
        }
    }
    LUDUS_ASSERT(presetOrNull != nullptr);
    const WeatherChannel channel = static_cast<WeatherChannel>(result.Detail);
    const ChannelDescription description = DescribeChannel(channel);
    ClimateMessageBuffer message{};
    AppendClimateTexts(message, {"\"", presetOrNull->Name.GetView(), "\": ", description.Name, " is "});
    AppendClimateNumber(message, GetChannelValue(presetOrNull->Source, channel));
    AppendClimateTexts(message, {description.Unit, "; the weather format holds "});
    AppendClimateNumber(message, description.Minimum);
    AppendClimateText(message, " to ");
    AppendClimateNumber(message, description.Maximum);
    AppendClimateTexts(message, {description.Unit, "."});
    ClimateMessageBuffer repair{};
    const float64 terrainChange = presetOrNull->HeightTemperatureCelsius + presetOrNull->ExposureTemperatureCelsius;
    if (channel == WeatherChannel::Temperature && terrainChange != 0)
    {
        AppendClimateText(repair, "The profile states ");
        AppendClimateNumber(repair, presetOrNull->NormalTemperatureCelsius);
        AppendClimateText(repair, " °C and the terrain adds ");
        AppendClimateNumber(repair, RoundToStep(terrainChange, HUNDREDTHS));
        AppendClimateText(repair, " °C. Correct the state's temperature or the terrain response.");
    }
    else
    {
        AppendClimateTexts(repair, {"Correct the ", description.Name, " of this state in the profile."});
    }
    ClimateGenerationFailure& failure = inoutReport.GetFailure();
    failure.HasRecord = true;
    failure.Zone = presetOrNull->Zone;
    failure.Season = presetOrNull->Season;
    failure.State = presetOrNull->State;
    failure.Channel = channel;
    return inoutReport.Fail(ClimateGenerationStatus::ValueOutOfRange, message, repair);
}

/// Cook the climate, so generation accepts exactly what the weather format holds.
[[nodiscard]] ClimateGenerationStatus CheckCook(const GeneratedClimate& climate, GenerationReport& inoutReport) noexcept
{
    foundation::Array<uint8> bytes;
    const weather::ClimateCookResult result = TryCookGeneratedClimate(climate, bytes);
    if (result.Status == weather::ClimateCookStatus::Success)
    {
        return ClimateGenerationStatus::Success;
    }
    if (result.Status == weather::ClimateCookStatus::AllocationFailed)
    {
        return inoutReport.Fail(ClimateGenerationStatus::AllocationFailed,
                                "Memory for the climate could not be allocated.",
                                "Close other documents and try again.");
    }
    if (result.Subject == weather::ClimateCookSubject::Preset &&
        result.Status == weather::ClimateCookStatus::ValueOutOfRange)
    {
        return ReportChannel(climate, result, inoutReport);
    }
    if (result.Subject == weather::ClimateCookSubject::Region)
    {
        return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument,
                                "A climate region is empty, has a negative feather or reaches outside the domain.",
                                "Enlarge the climate domain or derive the regions again.");
    }
    return inoutReport.Fail(ClimateGenerationStatus::InvalidArgument,
                            "The climate needs a nonzero ID and revision, 1 to 1000 ticks per second and a finite, "
                            "nonempty domain.",
                            "Correct the climate's identity, clock or domain.");
}
} // namespace

std::string_view GetClimateAssumptionText(ClimateAssumption assumption) noexcept
{
    switch (assumption)
    {
        case ClimateAssumption::SeasonalNormals:
            return "Seasonal values are typical figures for this kind of climate, not measurements of a place.";
        case ClimateAssumption::TerrainResponse:
            return "Height and exposure effects use generic coefficients, not local observations.";
        case ClimateAssumption::NoTerrain:
            return "No terrain was sampled; one climate holds everywhere at the profile's reference height.";
        case ClimateAssumption::EqualSeasons:
            return "Every season lasts the same authored time, not a calendar length.";
        case ClimateAssumption::UniformMoisture:
            return "Humidity, cloud and fog do not change with height or exposure.";
        case ClimateAssumption::ReferenceSun:
            return "Exposure uses one fixed sun direction in every season.";
    }
    return {};
}

ClimateGenerationStatus TryGenerateClimate(const ClimateProfile& profile,
                                           const ClimateZones& zones,
                                           const ClimateGenerationParameters& parameters,
                                           GeneratedClimate& outClimate,
                                           ClimateGenerationFailure& outFailure) noexcept
{
    GenerationReport report(outFailure);
    ClimateGenerationStatus status = CheckArguments(profile, zones, parameters, report);
    if (status != ClimateGenerationStatus::Success)
    {
        return status;
    }
    GeneratedClimate climate{};
    climate.Parameters = parameters;
    climate.DefaultScheduleId = GetGeneratedClimateZoneId(0);
    climate.Zones = zones;
    for (uint32 zone = 0; zone < zones.GetSize() && status == ClimateGenerationStatus::Success; ++zone)
    {
        status = AddZone(profile, zone, climate, report);
    }
    if (status == ClimateGenerationStatus::Success)
    {
        status = CheckCook(climate, report);
    }
    if (status == ClimateGenerationStatus::Success)
    {
        AddAssumptions(profile, climate);
        outClimate = foundation::Move(climate);
    }
    return status;
}

weather::ClimateCookResult TryCookGeneratedClimate(const GeneratedClimate& climate,
                                                   foundation::Array<uint8>& outBytes) noexcept
{
    foundation::FixedArray<weather::WeatherPresetSource, format::MAX_WEATHER_PRESETS> presets;
    foundation::FixedArray<weather::WeatherScheduleSource, MAX_CLIMATE_ZONES> schedules;
    foundation::FixedArray<weather::WeatherRegionSource, format::MAX_WEATHER_REGIONS> regions;
    bool isAdded = true;
    for (const GeneratedClimatePreset& preset : climate.Presets)
    {
        isAdded = isAdded == true && presets.TryAdd(preset.Source) == true;
    }
    for (const GeneratedClimateSchedule& schedule : climate.Schedules)
    {
        LUDUS_ASSERT(static_cast<usize>(schedule.FirstEntry) + schedule.EntryCount <= climate.Entries.GetSize());
        isAdded =
            isAdded == true &&
            schedules.TryAdd(
            {
                .Id = schedule.Id,
                .Entries = {climate.Entries.GetData() + schedule.FirstEntry, static_cast<usize>(schedule.EntryCount)},
                .LoopStartEntry = 0,
            }) == true;
    }
    for (const GeneratedClimateRegion& region : climate.Regions)
    {
        isAdded = isAdded == true && regions.TryAdd(region.Source) == true;
    }
    LUDUS_ASSERT(isAdded == true);
    static_cast<void>(isAdded);
    return weather::TryCookClimate(
        {
            .Id = climate.Parameters.ClimateId,
            .Revision = climate.Parameters.Revision,
            .TicksPerSecond = climate.Parameters.TicksPerSecond,
            .DomainWorld = climate.Parameters.DomainWorld,
            .DefaultScheduleId = climate.DefaultScheduleId,
            .Presets = presets.AsView(),
            .Schedules = schedules.AsView(),
            .Regions = regions.AsView(),
        },
        outBytes);
}
} // namespace ludus::content::procedural
