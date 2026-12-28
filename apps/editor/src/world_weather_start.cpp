#include "internal/world_weather_start.h"

#include "internal/world_climate.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/playable_world/playable_rain.h>
#include <ludus/graphics/renderer/rain.hpp>

#include <QJsonDocument>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace weather = gameplay::weather;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;

constexpr QLatin1StringView VERSION{"version"};
constexpr QLatin1StringView TICK{"tick"};
constexpr QLatin1StringView PRESET{"preset"};
constexpr QLatin1StringView REGION{"region"};
constexpr qsizetype MEMBER_COUNT = 4;

bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}

/// Read a whole number in [0, maximum].
bool TryReadWhole(const QJsonValue& value, uint64 maximum, uint64& outValue)
{
    const qint64 read = value.toInteger(-1);
    if (read < 0 || static_cast<uint64>(read) > maximum)
    {
        return false;
    }
    outValue = static_cast<uint64>(read);
    return true;
}
} // namespace

bool TryReadWorldRain(const QJsonValue& member, first_person::PlayableRain& outRain, QString& outError)
{
    if (member.isUndefined() == true)
    {
        outRain = {};
        return true;
    }
    const QByteArray bytes = QJsonDocument(member.toObject()).toJson(QJsonDocument::Compact);
    foundation::parsing::JsonDocument document;
    foundation::parsing::ParseError error;
    if (document.Read({bytes.constData(), static_cast<foundation::usize>(bytes.size())}, error) !=
            foundation::parsing::ParseStatus::Ok ||
        first_person::TryReadPlayableRain(document.Root(), outRain) == false)
    {
        return Fail(outError,
                    QStringLiteral("Check the World rain object. Set groundY in metres, particles from 0 to %1, "
                                   "heightMap to true or false and optional porosity from 0 to 1. Set roof to null "
                                   "or give west < east, north < south and height above groundY.")
                        .arg(graphics::renderer::MAX_RAIN_PARTICLES));
    }
    return true;
}

bool TryReadWorldWeatherStart(const QJsonValue& member, weather::WeatherStart& outStart, QString& outError)
{
    if (member.isUndefined() == true)
    {
        outStart = {};
        return true;
    }
    const QJsonObject record = member.toObject();
    uint64 tick = 0;
    uint64 presetId = 0;
    uint64 regionId = 0;
    if (member.isObject() == false || record.size() != MEMBER_COUNT ||
        record.value(VERSION).toInt() != WORLD_WEATHER_START_VERSION ||
        TryReadWhole(record.value(TICK), weather::MAX_WEATHER_START_TICK, tick) == false ||
        TryReadWhole(record.value(PRESET), UINT32_MAX, presetId) == false ||
        TryReadWhole(record.value(REGION), UINT32_MAX, regionId) == false)
    {
        return Fail(outError,
                    QStringLiteral("The starting weather needs version %1, a tick from 0 to %2, a preset ID (0 follows "
                                   "the schedule) and a region ID (0 is the whole World). Choose it again in the "
                                   "Compare tab, or remove the weather_start member.")
                        .arg(WORLD_WEATHER_START_VERSION)
                        .arg(weather::MAX_WEATHER_START_TICK));
    }
    outStart =
    {
        .Tick = tick,
        .HeldPresetId = static_cast<uint32>(presetId),
        .RegionId = static_cast<uint32>(regionId),
    };
    return true;
}

QJsonValue MakeWorldWeatherStart(const weather::WeatherStart& start)
{
    if (start == weather::WeatherStart{})
    {
        return QJsonValue::Undefined;
    }
    return QJsonObject{{VERSION, WORLD_WEATHER_START_VERSION},
                       {TICK, static_cast<qint64>(start.Tick)},
                       {PRESET, static_cast<qint64>(start.HeldPresetId)},
                       {REGION, static_cast<qint64>(start.RegionId)}};
}

bool TryMountWorldWeather(const QJsonObject& world,
                          const weather::WeatherStart& start,
                          weather::WeatherSimulation& outSimulation,
                          QString& outError)
{
    const QJsonValue authored = world.value(WORLD_CLIMATE);
    if (authored.isUndefined() == true)
    {
        return Fail(outError,
                    QStringLiteral("This World has no climate. Add one in the Environment tab, then choose its "
                                   "weather."));
    }
    foundation::Array<uint8> bytes;
    weather::Climate climate;
    if (TryCookWorldClimate(authored, bytes, outError) == false)
    {
        return false;
    }
    if (weather::TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) !=
        content::weather_format::WeatherFormatStatus::Success)
    {
        return Fail(outError, QStringLiteral("The climate cannot be loaded. Edit it in the Environment tab."));
    }
    const weather::WeatherSimulationStatus status =
        weather::WeatherSimulation::TryMountAt(climate,
                                               content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
                                               0,
                                               start,
                                               outSimulation);
    if (status == weather::WeatherSimulationStatus::Success)
    {
        return true;
    }
    if (status == weather::WeatherSimulationStatus::UnknownPreset)
    {
        return Fail(outError,
                    QStringLiteral("The climate no longer has weather preset %1. Choose another preset, or follow the "
                                   "schedule.")
                        .arg(start.HeldPresetId));
    }
    if (status == weather::WeatherSimulationStatus::InvalidArgument && start.Tick <= weather::MAX_WEATHER_START_TICK)
    {
        return Fail(outError,
                    QStringLiteral("The climate no longer has region %1. Choose another region, or the whole World.")
                        .arg(start.RegionId));
    }
    return Fail(outError,
                QStringLiteral("The weather cannot be simulated to tick %1. Choose a tick up to %2.")
                    .arg(start.Tick)
                    .arg(weather::MAX_WEATHER_START_TICK));
}

bool TryMountWorldStartWeather(const QJsonObject& world, weather::WeatherSimulation& outSimulation, QString& outError)
{
    weather::WeatherStart start;
    return TryReadWorldWeatherStart(world.value(WORLD_WEATHER_START), start, outError) == true &&
           TryMountWorldWeather(world, start, outSimulation, outError) == true;
}
} // namespace ludus::editor
