#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/gameplay/playable_world/playable_rain.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>

// Weather a World starts Play in: the optional root member "weather_start". See
// docs/modules/gameplay/weather.md#choose-the-starting-weather.
namespace ludus::editor
{
/// World-space rain settings. Absent means an open ground plane.
inline constexpr QLatin1StringView WORLD_RAIN{"rain"};
/// Validate with the same reader the installed player uses.
[[nodiscard]] bool TryReadWorldRain(const QJsonValue& member, first_person::PlayableRain& outRain, QString& outError);

/// World root member holding the starting weather. Absent means Play starts at tick 0 of the climate's schedules.
inline constexpr QLatin1StringView WORLD_WEATHER_START{"weather_start"};
/// Layout version of a "weather_start" member.
inline constexpr foundation::int32 WORLD_WEATHER_START_VERSION = 1;

/// Read a "weather_start" member. Whether its preset and region exist is checked by TryMountWorldWeather.
/// @param member The member's value; undefined reads as the default start.
/// @param outStart Replaced only on success.
/// @param outError On failure, the cause and its repair.
[[nodiscard]] bool
TryReadWorldWeatherStart(const QJsonValue& member, gameplay::weather::WeatherStart& outStart, QString& outError);

/// The member that stores start, or an undefined value for the default start, which needs no member.
[[nodiscard]] QJsonValue MakeWorldWeatherStart(const gameplay::weather::WeatherStart& start);

/// Mount a World's climate at Play's tick rate and replay it to a start.
/// @param world Complete World document.
/// @param start Tick, held preset and region.
/// @param outSimulation Replaced only on success.
/// @param outError On failure, the cause and its repair: no climate, an invalid climate, or a preset or region that the
/// climate does not have.
[[nodiscard]] bool TryMountWorldWeather(const QJsonObject& world,
                                        const gameplay::weather::WeatherStart& start,
                                        gameplay::weather::WeatherSimulation& outSimulation,
                                        QString& outError);

/// Mount a World's climate in the weather its "weather_start" member selects.
[[nodiscard]] bool TryMountWorldStartWeather(const QJsonObject& world,
                                             gameplay::weather::WeatherSimulation& outSimulation,
                                             QString& outError);
} // namespace ludus::editor
