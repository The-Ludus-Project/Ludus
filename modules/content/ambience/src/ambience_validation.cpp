// Checks of authored ambience zones. Each failure names the zone, the field and the next step.

#include "internal/ambience_text.h"

#include <ludus/content/ambience/ambience_zones.h>

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::content::ambience
{
namespace math = foundation::math;

namespace
{
[[nodiscard]] bool IsWithin(float64 value, float64 minimum, float64 maximum) noexcept
{
    return math::IsFinite(value) == true && value >= minimum && value <= maximum;
}

[[nodiscard]] bool IsUtf8(std::string_view text) noexcept
{
    foundation::Utf8View view;
    usize errorOffset = 0;
    return foundation::ValidateUtf8(text, view, errorOffset) == foundation::StringStatus::Ok;
}

/// Reports problems of one zone.
class ZoneCheck final
{
public:
    ZoneCheck(const AmbienceZone& zone, usize zoneIndex, AmbienceDiagnostic& outDiagnostic) noexcept
        : mZone(zone), mZoneIndex(zoneIndex), mDiagnostic(outDiagnostic)
    {
    }

    [[nodiscard]] AmbienceStatus CheckAll() noexcept
    {
        AmbienceStatus status = checkIdentity();
        status = status == AmbienceStatus::Success ? checkMix() : status;
        status = status == AmbienceStatus::Success ? checkHours() : status;
        status = status == AmbienceStatus::Success ? checkWeather() : status;
        if (status != AmbienceStatus::Success)
        {
            return status;
        }
        return mZone.Shape == AmbienceShapeKind::Grid ? checkGrid() : checkBox();
    }

private:
    [[nodiscard]] AmbienceStatus
    fail(AmbienceZoneProperty property, std::string_view problem, std::string_view repair) noexcept
    {
        return FailAmbienceZone(
            mDiagnostic,
            mZoneIndex,
            mZone,
            property,
            {"Zone \"", mZone.Name.IsEmpty() == true ? mZone.Id.GetView() : mZone.Name.GetView(), "\" ", problem},
            repair);
    }

    [[nodiscard]] AmbienceStatus checkIdentity() noexcept
    {
        if (IsAmbienceZoneIdValid(mZone.Id.GetView()) == false)
        {
            return fail(
                AmbienceZoneProperty::Name,
                "has no valid ID.",
                "Remove the zone and add it again, or give it an ID of letters, digits, '.', '_', '-' and '/'.");
        }
        if (mZone.Name.IsEmpty() == true || IsUtf8(mZone.Name.GetView()) == false)
        {
            return fail(AmbienceZoneProperty::Name, "has no readable name.", "Enter a name.");
        }
        if ((mZone.Overrides >> AMBIENCE_ZONE_PROPERTY_COUNT) != 0)
        {
            return fail(AmbienceZoneProperty::Name,
                        "keeps an unknown field through regeneration.",
                        "Open the World with the newer Ludus that wrote it.");
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] AmbienceStatus checkMix() noexcept
    {
        if (mZone.Cue.Length > 0 && ValidId(mZone.Cue.View()) == false)
        {
            return fail(AmbienceZoneProperty::Cue,
                        "names a cue that is not an AudioContent ID.",
                        "Choose a music cue of the project.");
        }
        if (IsWithin(mZone.Gain, 0, 1) == false)
        {
            return fail(AmbienceZoneProperty::Gain, "has a gain outside 0 to 1.", "Set a gain from 0 to 1.");
        }
        if (mZone.Priority > MAX_AMBIENCE_PRIORITY)
        {
            return fail(AmbienceZoneProperty::Priority, "has a priority above 100.", "Set a priority from 0 to 100.");
        }
        if (mZone.FadeMilliseconds < MIN_AMBIENCE_ZONE_FADE_MILLISECONDS ||
            mZone.FadeMilliseconds > MAX_AMBIENCE_ZONE_FADE_MILLISECONDS)
        {
            return fail(AmbienceZoneProperty::Fade,
                        "has a fade outside 20 to 60000 milliseconds.",
                        "Set a fade from 20 to 60000 milliseconds.");
        }
        if (IsWithin(mZone.Transmission, 0, 1) == false)
        {
            return fail(AmbienceZoneProperty::Transmission,
                        "lets through a share outside 0 to 1.",
                        "Set the share of covered zones that is still heard from 0 to 1.");
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] AmbienceStatus checkHours() noexcept
    {
        const AmbienceHours& hours = mZone.Hours;
        if (hours.IsEnabled == false)
        {
            return AmbienceStatus::Success;
        }
        if (IsWithin(hours.StartHour, 0, AMBIENCE_HOURS_PER_DAY) == false ||
            IsWithin(hours.EndHour, 0, AMBIENCE_HOURS_PER_DAY) == false || hours.StartHour == AMBIENCE_HOURS_PER_DAY ||
            hours.EndHour == AMBIENCE_HOURS_PER_DAY || hours.StartHour == hours.EndHour)
        {
            return fail(AmbienceZoneProperty::Hours,
                        "has hours that do not name a part of the day.",
                        "Choose two different hours from 0:00 to 23:59, or turn the time of day response off.");
        }
        const float64 span = math::Abs(hours.EndHour - hours.StartHour);
        if (IsWithin(hours.FadeHours, 0, math::Min(span, AMBIENCE_HOURS_PER_DAY - span)) == false)
        {
            return fail(AmbienceZoneProperty::Hours,
                        "fades for longer than its hours, or than the rest of the day.",
                        "Shorten the fade or move the hours apart.");
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] AmbienceStatus checkWeather() noexcept
    {
        const AmbienceWeather& weather = mZone.Weather;
        if (weather.IsEnabled == false)
        {
            return AmbienceStatus::Success;
        }
        const bool isWind = weather.Channel == AmbienceWeatherChannel::Wind;
        const float64 maximum = isWind == true ? MAX_AMBIENCE_WIND_SPEED : MAX_AMBIENCE_PRECIPITATION;
        if (IsWithin(weather.From, 0, maximum) == false || IsWithin(weather.To, 0, maximum) == false ||
            weather.From == weather.To)
        {
            return fail(AmbienceZoneProperty::Weather,
                        "has a weather range that cannot be used.",
                        isWind == true ? "Choose two different wind speeds from 0 to 100 m/s."
                                       : "Choose two different precipitation rates from 0 to 500 mm/h.");
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] static bool isAxisValid(float64 minimum, float64 maximum) noexcept
    {
        return IsWithin(minimum, -MAX_AMBIENCE_COORDINATE_METRES, MAX_AMBIENCE_COORDINATE_METRES) == true &&
               IsWithin(maximum, -MAX_AMBIENCE_COORDINATE_METRES, MAX_AMBIENCE_COORDINATE_METRES) == true &&
               minimum < maximum;
    }

    [[nodiscard]] AmbienceStatus checkBox() noexcept
    {
        const AmbienceBox& box = mZone.Box;
        if (isAxisValid(box.MinimumWorld.X, box.MaximumWorld.X) == false ||
            isAxisValid(box.MinimumWorld.Y, box.MaximumWorld.Y) == false ||
            isAxisValid(box.MinimumWorld.Z, box.MaximumWorld.Z) == false)
        {
            return fail(AmbienceZoneProperty::Shape,
                        "has a box without volume, or one outside the World's range.",
                        "Give the box a positive size on every axis.");
        }
        if (IsWithin(box.FadeMetres, 0, MAX_AMBIENCE_BOX_FADE_METRES) == false)
        {
            return fail(AmbienceZoneProperty::Shape,
                        "has a fade distance outside 0 to 1000 metres.",
                        "Set a fade distance from 0 to 1000 metres.");
        }
        return AmbienceStatus::Success;
    }

    [[nodiscard]] AmbienceStatus checkGrid() noexcept
    {
        const AmbienceGrid& grid = mZone.Grid;
        const bool isSized = grid.Columns >= MIN_AMBIENCE_GRID_SAMPLES && grid.Columns <= MAX_AMBIENCE_GRID_SAMPLES &&
                             grid.Rows >= MIN_AMBIENCE_GRID_SAMPLES && grid.Rows <= MAX_AMBIENCE_GRID_SAMPLES &&
                             grid.Coverage.GetSize() == static_cast<usize>(grid.Columns) * grid.Rows;
        const bool isPlaced =
            math::IsFinite(grid.SpacingXMetres) == true && math::IsFinite(grid.SpacingZMetres) == true &&
            isAxisValid(grid.OriginXWorld, grid.OriginXWorld + (grid.SpacingXMetres * grid.Columns)) == true &&
            isAxisValid(grid.OriginZWorld, grid.OriginZWorld + (grid.SpacingZMetres * grid.Rows)) == true;
        if (isSized == false || isPlaced == false)
        {
            return fail(AmbienceZoneProperty::Shape,
                        "has a coverage grid that cannot be read.",
                        "Regenerate the zones, or replace this region with a box.");
        }
        return AmbienceStatus::Success;
    }

    const AmbienceZone& mZone;
    usize mZoneIndex;
    AmbienceDiagnostic& mDiagnostic;
};

[[nodiscard]] AmbienceStatus CheckGeneration(const AmbienceGeneration& generation,
                                             AmbienceDiagnostic& outDiagnostic) noexcept
{
    if (generation.IsPresent == false)
    {
        return AmbienceStatus::Success;
    }
    if (generation.WaterReachMetres <= 0 ||
        IsWithin(generation.WaterReachMetres, 0, MAX_AMBIENCE_WATER_REACH_METRES) == false)
    {
        return FailAmbience(outDiagnostic,
                            {"Water is heard over a distance outside 0 to 1000 metres."},
                            "Set a water distance above 0 and up to 1000 metres.");
    }
    if (IsUtf8(generation.Terrain.GetView()) == false || IsUtf8(generation.Recipe.GetView()) == false)
    {
        return FailAmbience(outDiagnostic,
                            {"The terrain or biome recipe of the generated zones is unreadable."},
                            "Choose the terrain and recipe again, then regenerate.");
    }
    if (generation.Removed.GetSize() > MAX_AMBIENCE_ZONES)
    {
        return FailAmbience(outDiagnostic,
                            {"Too many removed zones are remembered."},
                            "Regenerate with removed zones restored.");
    }
    for (const AmbienceZoneId& removed : generation.Removed)
    {
        if (IsAmbienceZoneIdValid(removed.GetView()) == false)
        {
            return FailAmbience(outDiagnostic,
                                {"A removed zone has no valid ID."},
                                "Regenerate with removed zones restored.");
        }
    }
    return AmbienceStatus::Success;
}
} // namespace

AmbienceStatus ValidateAmbienceZones(const AmbienceZones& zones, AmbienceDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (zones.Zones.GetSize() > MAX_AMBIENCE_ZONES)
    {
        return FailAmbience(outDiagnostic,
                            {"The World has more than 32 ambience zones."},
                            "Remove zones, or use fewer biomes in the recipe.");
    }
    foundation::FixedArray<usize, MAX_AMBIENCE_CUES> cues;
    for (usize i = 0; i < zones.Zones.GetSize(); ++i)
    {
        const AmbienceZone& zone = zones.Zones[i];
        const AmbienceStatus status = ZoneCheck(zone, i, outDiagnostic).CheckAll();
        if (status != AmbienceStatus::Success)
        {
            return status;
        }
        for (usize previous = 0; previous < i; ++previous)
        {
            if (zones.Zones[previous].Id.GetView() == zone.Id.GetView())
            {
                return FailAmbienceZone(outDiagnostic,
                                        i,
                                        zone,
                                        AmbienceZoneProperty::Name,
                                        {"Two ambience zones have the ID \"", zone.Id.GetView(), "\"."},
                                        "Remove one of them.");
            }
        }
        bool isCounted = zone.Cue.Length == 0;
        for (const usize cueZone : cues)
        {
            isCounted = isCounted == true || zones.Zones[cueZone].Cue.View() == zone.Cue.View();
        }
        if (isCounted == false && cues.TryAdd(i) == false)
        {
            return FailAmbienceZone(outDiagnostic,
                                    i,
                                    zone,
                                    AmbienceZoneProperty::Cue,
                                    {"The ambience zones bind more than 16 different cues."},
                                    "Bind this zone to a cue that another zone already uses.");
        }
    }
    return CheckGeneration(zones.Generation, outDiagnostic);
}
} // namespace ludus::content::ambience
