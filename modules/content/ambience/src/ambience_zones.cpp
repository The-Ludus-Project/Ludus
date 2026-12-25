#include <ludus/content/ambience/ambience_zones.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::ambience
{
namespace math = foundation::math;

namespace
{
/// A periodic remainder in [0, period).
[[nodiscard]] float64 WrapPeriod(float64 value, float64 period) noexcept
{
    const float64 wrapped = value - (math::Floor(value / period) * period);
    // Rounding can return the period itself for a tiny negative value.
    return wrapped >= period || wrapped < 0 ? 0 : wrapped;
}

/// Distance outside an interval; zero inside.
[[nodiscard]] float64 ComputeDistanceOutside(float64 value, float64 minimum, float64 maximum) noexcept
{
    return math::Max(0.0, math::Max(minimum - value, value - maximum));
}

[[nodiscard]] float64 SampleBox(const AmbienceBox& box, const math::Vector3d& positionWorld) noexcept
{
    const float64 distanceX = ComputeDistanceOutside(positionWorld.X, box.MinimumWorld.X, box.MaximumWorld.X);
    const float64 distanceY = ComputeDistanceOutside(positionWorld.Y, box.MinimumWorld.Y, box.MaximumWorld.Y);
    const float64 distanceZ = ComputeDistanceOutside(positionWorld.Z, box.MinimumWorld.Z, box.MaximumWorld.Z);
    const float64 distance = math::Sqrt((distanceX * distanceX) + (distanceY * distanceY) + (distanceZ * distanceZ));
    if (distance <= 0)
    {
        return 1;
    }
    if (box.FadeMetres <= 0)
    {
        return 0;
    }
    return math::SmoothStep01(1 - (distance / box.FadeMetres));
}

/// Coverage sample, zero outside the grid so that coverage fades out over one spacing.
[[nodiscard]] float64 GetSample(const AmbienceGrid& grid, float64 column, float64 row) noexcept
{
    if (column < 0 || row < 0 || column >= grid.Columns || row >= grid.Rows)
    {
        return 0;
    }
    const usize index = (static_cast<usize>(row) * grid.Columns) + static_cast<usize>(column);
    return static_cast<float64>(grid.Coverage[index]) / AMBIENCE_FULL_COVERAGE;
}

[[nodiscard]] float64 SampleGrid(const AmbienceGrid& grid, const math::Vector3d& positionWorld) noexcept
{
    if (grid.Coverage.IsEmpty() == true || grid.Coverage.GetSize() != static_cast<usize>(grid.Columns) * grid.Rows)
    {
        return 0;
    }
    const float64 columnPosition = (positionWorld.X - grid.OriginXWorld) / grid.SpacingXMetres;
    const float64 rowPosition = (positionWorld.Z - grid.OriginZWorld) / grid.SpacingZMetres;
    if (columnPosition <= -1 || rowPosition <= -1 || columnPosition >= grid.Columns || rowPosition >= grid.Rows)
    {
        return 0;
    }
    const float64 column = math::Floor(columnPosition);
    const float64 row = math::Floor(rowPosition);
    const float64 columnShare = columnPosition - column;
    const float64 rowShare = rowPosition - row;
    const float64 near = math::Lerp(GetSample(grid, column, row), GetSample(grid, column + 1, row), columnShare);
    const float64 far = math::Lerp(GetSample(grid, column, row + 1), GetSample(grid, column + 1, row + 1), columnShare);
    return math::Clamp(math::Lerp(near, far, rowShare), 0.0, 1.0);
}
} // namespace

std::string_view GetAmbiencePropertyName(AmbienceZoneProperty property) noexcept
{
    constexpr foundation::StaticArray<std::string_view, AMBIENCE_ZONE_PROPERTY_COUNT> NAMES{
        "name",
        "enabled",
        "silence",
        "cue",
        "gain",
        "priority",
        "fadeMilliseconds",
        "transmission",
        "hours",
        "weather",
        "shape",
    };
    const usize index = static_cast<usize>(property);
    return index < NAMES.GetSize() ? NAMES[index] : std::string_view{};
}

std::string_view GetAmbienceOriginName(AmbienceZoneOrigin origin) noexcept
{
    switch (origin)
    {
        case AmbienceZoneOrigin::Author:
            return "author";
        case AmbienceZoneOrigin::Biome:
            return "biome";
        case AmbienceZoneOrigin::Water:
            return "water";
    }
    return {};
}

bool IsAmbienceZoneIdValid(std::string_view zoneId) noexcept
{
    for (const char character : zoneId)
    {
        const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
        const bool isDigit = character >= '0' && character <= '9';
        const bool isMark = character == '.' || character == '_' || character == '-' || character == '/';
        if (isLetter == false && isDigit == false && isMark == false)
        {
            return false;
        }
    }
    return zoneId.empty() == false && zoneId.size() <= MAX_AMBIENCE_ZONE_ID_BYTES;
}

float64 SampleAmbienceCoverage(const AmbienceZone& zone, const math::Vector3d& positionWorld) noexcept
{
    if (math::IsFinite(positionWorld.X) == false || math::IsFinite(positionWorld.Y) == false ||
        math::IsFinite(positionWorld.Z) == false)
    {
        return 0;
    }
    return zone.Shape == AmbienceShapeKind::Grid ? SampleGrid(zone.Grid, positionWorld)
                                                 : SampleBox(zone.Box, positionWorld);
}

float64 SampleAmbienceHours(const AmbienceHours& hours, float64 solarHour) noexcept
{
    if (hours.IsEnabled == false)
    {
        return 1;
    }
    if (math::IsFinite(solarHour) == false)
    {
        return 0;
    }
    const float64 duration = WrapPeriod(hours.EndHour - hours.StartHour, AMBIENCE_HOURS_PER_DAY);
    const float64 elapsed = WrapPeriod(solarHour - hours.StartHour, AMBIENCE_HOURS_PER_DAY);
    // Signed hours to the nearest boundary, positive inside the range.
    const float64 margin = elapsed < duration ? math::Min(elapsed, duration - elapsed)
                                              : -math::Min(AMBIENCE_HOURS_PER_DAY - elapsed, elapsed - duration);
    if (hours.FadeHours <= 0)
    {
        return elapsed < duration ? 1.0 : 0.0;
    }
    return math::SmoothStep01(0.5 + (margin / hours.FadeHours));
}

float64 SampleAmbienceWeather(const AmbienceWeather& weather, const AmbienceConditions& conditions) noexcept
{
    if (weather.IsEnabled == false)
    {
        return 1;
    }
    const float64 value =
        weather.Channel == AmbienceWeatherChannel::Wind ? conditions.WindSpeed : conditions.Precipitation;
    if (math::IsFinite(value) == false || weather.From == weather.To)
    {
        return 0;
    }
    return math::SmoothStep01((value - weather.From) / (weather.To - weather.From));
}

float64 ComputeAmbienceSolarHour(float64 utcDaysSinceJ2000, float64 longitudeDegrees) noexcept
{
    constexpr float64 DEGREES_PER_DAY = 360;
    constexpr float64 NOON_EPOCH_DAYS = 0.5;
    if (math::IsFinite(utcDaysSinceJ2000) == false || math::IsFinite(longitudeDegrees) == false)
    {
        return DEFAULT_AMBIENCE_SOLAR_HOUR;
    }
    const float64 days = WrapPeriod(utcDaysSinceJ2000 + NOON_EPOCH_DAYS + (longitudeDegrees / DEGREES_PER_DAY), 1);
    const float64 hour = days * AMBIENCE_HOURS_PER_DAY;
    return hour < AMBIENCE_HOURS_PER_DAY ? hour : 0;
}

AmbienceStatus TryCopyAmbienceZone(const AmbienceZone& zone, AmbienceZone& outZone) noexcept
{
    foundation::Array<uint8> coverage;
    if (coverage.TryAddRange(zone.Grid.Coverage.AsView()) == false)
    {
        return AmbienceStatus::AllocationFailed;
    }
    outZone.Id = zone.Id;
    outZone.Name = zone.Name;
    outZone.Origin = zone.Origin;
    outZone.Overrides = zone.Overrides;
    outZone.IsEnabled = zone.IsEnabled;
    outZone.IsSilence = zone.IsSilence;
    outZone.Cue = zone.Cue;
    outZone.Gain = zone.Gain;
    outZone.Priority = zone.Priority;
    outZone.FadeMilliseconds = zone.FadeMilliseconds;
    outZone.Transmission = zone.Transmission;
    outZone.Hours = zone.Hours;
    outZone.Weather = zone.Weather;
    outZone.Shape = zone.Shape;
    outZone.Box = zone.Box;
    outZone.Grid.OriginXWorld = zone.Grid.OriginXWorld;
    outZone.Grid.OriginZWorld = zone.Grid.OriginZWorld;
    outZone.Grid.SpacingXMetres = zone.Grid.SpacingXMetres;
    outZone.Grid.SpacingZMetres = zone.Grid.SpacingZMetres;
    outZone.Grid.Columns = zone.Grid.Columns;
    outZone.Grid.Rows = zone.Grid.Rows;
    outZone.Grid.Coverage.Swap(coverage);
    return AmbienceStatus::Success;
}

AmbienceStatus TryCopyAmbienceZones(const AmbienceZones& zones, AmbienceZones& outZones) noexcept
{
    AmbienceZones copy;
    if (copy.Zones.TryResize(zones.Zones.GetSize()) == false ||
        copy.Generation.Removed.TryAddRange(zones.Generation.Removed.AsView()) == false)
    {
        return AmbienceStatus::AllocationFailed;
    }
    for (usize i = 0; i < zones.Zones.GetSize(); ++i)
    {
        if (TryCopyAmbienceZone(zones.Zones[i], copy.Zones[i]) != AmbienceStatus::Success)
        {
            return AmbienceStatus::AllocationFailed;
        }
    }
    copy.Generation.IsPresent = zones.Generation.IsPresent;
    copy.Generation.Terrain = zones.Generation.Terrain;
    copy.Generation.Recipe = zones.Generation.Recipe;
    copy.Generation.ShouldIncludeWater = zones.Generation.ShouldIncludeWater;
    copy.Generation.WaterReachMetres = zones.Generation.WaterReachMetres;
    outZones = foundation::Move(copy);
    return AmbienceStatus::Success;
}
} // namespace ludus::content::ambience
