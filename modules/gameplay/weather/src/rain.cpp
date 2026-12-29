#include <ludus/gameplay/weather/rain.h>

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::weather
{
bool IsValidRainShelter(const RainShelter& shelter) noexcept
{
    using foundation::math::IsFinite;
    return shelter.IsEnabled == false ||
           (IsFinite(shelter.MinimumXWorld) == true && IsFinite(shelter.MinimumZWorld) == true &&
            IsFinite(shelter.MaximumXWorld) == true && IsFinite(shelter.MaximumZWorld) == true &&
            IsFinite(shelter.RoofYWorld) == true && shelter.MinimumXWorld < shelter.MaximumXWorld &&
            shelter.MinimumZWorld < shelter.MaximumZWorld);
}

bool IsRainSheltered(const RainShelter& shelter, foundation::math::Vector3d positionWorld) noexcept
{
    return shelter.IsEnabled == true && positionWorld.Y < shelter.RoofYWorld &&
           positionWorld.X >= shelter.MinimumXWorld && positionWorld.X < shelter.MaximumXWorld &&
           positionWorld.Z >= shelter.MinimumZWorld && positionWorld.Z < shelter.MaximumZWorld;
}

PrecipitationRates ResolvePrecipitation(const weather_format::WeatherChannelCodes& channels) noexcept
{
    using namespace weather_format;
    constexpr int32 RAIN_THRESHOLD = TEMPERATURE_CODES_PER_DEGREE;
    constexpr int32 SNOW_THRESHOLD = -TEMPERATURE_CODES_PER_DEGREE;
    constexpr uint32 TRANSITION_WIDTH = RAIN_THRESHOLD - SNOW_THRESHOLD;
    constexpr uint32 MELT_PER_DEGREE = 10 * PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    const int32 temperature = channels.Get(WeatherChannel::Temperature);
    const uint32 total = static_cast<uint32>(channels.Get(WeatherChannel::Precipitation));
    const uint32 frozen =
        static_cast<uint32>(RAIN_THRESHOLD - foundation::math::Clamp(temperature, SNOW_THRESHOLD, RAIN_THRESHOLD));
    const uint32 snow = static_cast<uint32>((uint64{total} * frozen + TRANSITION_WIDTH / 2) / TRANSITION_WIDTH);
    const uint32 warmth = static_cast<uint32>(foundation::math::Max(0, temperature - RAIN_THRESHOLD));
    return { .Rain = total - snow, .Snow = snow, .Melt = warmth * MELT_PER_DEGREE / TEMPERATURE_CODES_PER_DEGREE };
}

uint32 GetSnowCapacity(uint32 ticksPerSecond) noexcept
{
    constexpr uint32 SECONDS_PER_HOUR = 3600;
    constexpr uint32 CAPACITY_PER_HERTZ =
        SECONDS_PER_HOUR * weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    static_assert(uint64{CAPACITY_PER_HERTZ} * weather_format::MAX_TICKS_PER_SECOND <= UINT32_MAX);
    LUDUS_ASSERT(ticksPerSecond >= weather_format::MIN_TICKS_PER_SECOND &&
                 ticksPerSecond <= weather_format::MAX_TICKS_PER_SECOND);
    return ticksPerSecond * CAPACITY_PER_HERTZ;
}

SnowBalance AdvanceSnow(uint32 snow, PrecipitationRates rates, WeatherTickInterval interval) noexcept
{
    const uint32 capacity = GetSnowCapacity(interval.TicksPerSecond);
    const uint64 tickCount = interval.TickCount;
    LUDUS_ASSERT(snow <= capacity && tickCount <= MAX_WEATHER_START_TICK && (rates.Snow == 0 || rates.Melt == 0));
    // Sum rate codes directly. Even a single micrometre/hour survives a high-frequency tick.
    const uint32 melted = static_cast<uint32>(foundation::math::Min(uint64{snow}, tickCount * rates.Melt));
    const uint64 available = snow - melted + tickCount * rates.Snow;
    const uint32 retained = static_cast<uint32>(foundation::math::Min(available, uint64{capacity}));
    return { .Retained = retained, .Melted = melted, .Overflow = available - retained };
}

WeatherSimulationStatus TrySampleRain(const WeatherSimulation& simulation,
                                      const RainShelter& shelter,
                                      foundation::math::Vector3d positionWorld,
                                      RainSample& outSample) noexcept
{
    if (IsValidRainShelter(shelter) == false)
    {
        return WeatherSimulationStatus::InvalidArgument;
    }
    WindSample wind;
    WeatherSample weather;
    WeatherSimulationStatus status = simulation.TrySampleWind(positionWorld, wind);
    if (status == WeatherSimulationStatus::Success)
    {
        status = simulation.TrySample(positionWorld.X, positionWorld.Z, weather);
    }
    if (status == WeatherSimulationStatus::Success)
    {
        const PrecipitationRates rates = ResolvePrecipitation(weather.Channels);
        const bool isSheltered = IsRainSheltered(shelter, positionWorld);
        const PrecipitationRates exposed = isSheltered == true ? PrecipitationRates{ .Melt = rates.Melt } : rates;
        outSample =
        {
            .OutdoorRate = rates.Rain,
            .ExposedRate = exposed.Rain,
            .WindWorld = wind.Velocity,
            .OutdoorSnowRate = rates.Snow,
            .Exposed = exposed,
        };
    }
    return status;
}

// Thanks to Colin Weick and Emily Zhou, "Simulating Tropical Weather in Far Cry 6", GDC 2022,
// https://www.gdcvault.com/play/1027725, for separating regional precipitation and retained surface film.
// Thanks to Square Enix, "How to Build a Fantasy World based on Reality", SIGGRAPH Asia 2017, Part I,
// Wet Materials, https://sa2017.siggraph.org/attendees/courses/session/14.htm, for the moving shelter case.
// The fixed-point rates here are Ludus policy. A moving receiver carries its own value across the boundary.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): stored value, rate, clock, duration
uint32 AdvanceWetness(uint32 wetness, uint32 exposedRate, uint32 ticksPerSecond, uint64 tickCount) noexcept
{
    // A thin film fills in one second at 25 mm/h and drains in eight seconds after interception or cessation.
    // Round the single-tick change up so a schedule seek and a sequence of individual steps agree exactly.
    constexpr uint64 FILL_RATE = uint64{25} * weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    constexpr uint64 DRY_SECONDS = 8;
    LUDUS_ASSERT(wetness <= SATURATED_WETNESS && exposedRate <= weather_format::MAX_PRECIPITATION_CODE);
    LUDUS_ASSERT(ticksPerSecond >= weather_format::MIN_TICKS_PER_SECOND &&
                 ticksPerSecond <= weather_format::MAX_TICKS_PER_SECOND && tickCount <= MAX_WEATHER_START_TICK);
    const uint64 denominator = ticksPerSecond * (exposedRate == 0 ? DRY_SECONDS : FILL_RATE);
    const uint64 numerator = uint64{SATURATED_WETNESS} * (exposedRate == 0 ? 1U : exposedRate);
    const uint64 change = ((numerator + denominator - 1) / denominator) * tickCount;
    if (exposedRate == 0)
    {
        return change >= wetness ? 0U : wetness - static_cast<uint32>(change);
    }
    return change >= SATURATED_WETNESS - wetness ? SATURATED_WETNESS : wetness + static_cast<uint32>(change);
}
} // namespace ludus::gameplay::weather
