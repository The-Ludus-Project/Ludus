#include "internal/world_environment_comparison.h"

#include "internal/world_weather_start.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/world/celestial_transform.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::usize;

constexpr QLatin1StringView VERSION{"version"};
constexpr QLatin1StringView STATES{"states"};
constexpr QLatin1StringView ROUTE{"route"};
constexpr QLatin1StringView NAME{"name"};
constexpr QLatin1StringView CALENDAR{"calendar"};
constexpr QLatin1StringView WEATHER{"weather"};
constexpr QLatin1StringView CAMERA{"camera"};
constexpr QLatin1StringView CLIMATE{"climate"};
/// A state whose weather is the default start stores null, so the member keeps one shape.
constexpr qsizetype STATE_MEMBER_COUNT = 5;
constexpr qsizetype COMPARISON_MEMBER_COUNT = 3;
constexpr qsizetype CAMERA_MEMBER_COUNT = 4;
constexpr int FINGERPRINT_DIGITS = 16;
constexpr int HEXADECIMAL = 16;

bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}

bool TryReadCamera(const QJsonValue& value, PreviewStartView& outCamera)
{
    return value.isObject() == true && value.toObject().size() == CAMERA_MEMBER_COUNT &&
           TryParseStartView(value.toObject(), outCamera) == true;
}

bool IsFingerprintText(const QString& text)
{
    if (text.isEmpty() == true)
    {
        return true;
    }
    for (const QChar character : text)
    {
        const bool isDigit = character >= u'0' && character <= u'9';
        const bool isLetter = character >= u'a' && character <= u'f';
        if (isDigit == false && isLetter == false)
        {
            return false;
        }
    }
    return text.size() == qsizetype{FINGERPRINT_DIGITS} * 2;
}

bool TryReadState(const QJsonValue& value, const QString& label, WorldEnvironmentState& outState, QString& outError)
{
    const QJsonObject record = value.toObject();
    WorldEnvironmentState state;
    state.Name = record.value(NAME).toString();
    state.UtcDays = record.value(CALENDAR).toDouble();
    state.ClimateFingerprint = record.value(CLIMATE).toString();
    if (value.isObject() == false || record.size() != STATE_MEMBER_COUNT || record.value(NAME).isString() == false ||
        state.Name.trimmed().isEmpty() == true || state.Name.size() > MAX_ENVIRONMENT_STATE_NAME_LENGTH ||
        record.value(CALENDAR).isDouble() == false || math::IsFinite(state.UtcDays) == false ||
        math::Abs(state.UtcDays) > gameplay::world::MAX_EARTH_CELESTIAL_DAYS ||
        TryReadCamera(record.value(CAMERA), state.Camera) == false || record.value(CLIMATE).isString() == false ||
        IsFingerprintText(state.ClimateFingerprint) == false || record.contains(WEATHER) == false)
    {
        return Fail(outError,
                    QStringLiteral("Comparison state %1 needs a name of 1 to %2 characters, a calendar within the "
                                   "supported Earth dates, a weather start, a camera and a climate fingerprint. Save "
                                   "the state again in the Compare tab, or remove the environment_comparison member.")
                        .arg(label)
                        .arg(MAX_ENVIRONMENT_STATE_NAME_LENGTH));
    }
    const QJsonValue weather = record.value(WEATHER);
    QString weatherError;
    if (weather.isNull() == false && TryReadWorldWeatherStart(weather, state.Weather, weatherError) == false)
    {
        return Fail(outError, QStringLiteral("Comparison state %1: %2").arg(label, weatherError));
    }
    outState = foundation::Move(state);
    return true;
}
} // namespace

bool TryReadWorldEnvironmentComparison(const QJsonValue& member,
                                       WorldEnvironmentComparison& outComparison,
                                       QString& outError)
{
    WorldEnvironmentComparison comparison;
    if (member.isUndefined() == true)
    {
        outComparison = foundation::Move(comparison);
        return true;
    }
    const QJsonObject record = member.toObject();
    const QJsonArray states = record.value(STATES).toArray();
    const QJsonArray route = record.value(ROUTE).toArray();
    if (member.isObject() == false || record.size() != COMPARISON_MEMBER_COUNT ||
        record.value(VERSION).toInt() != WORLD_ENVIRONMENT_COMPARISON_VERSION ||
        states.size() != static_cast<qsizetype>(ENVIRONMENT_COMPARISON_STATE_COUNT) ||
        record.value(ROUTE).isArray() == false || route.size() > MAX_ENVIRONMENT_ROUTE_POINTS)
    {
        return Fail(outError,
                    QStringLiteral("The environment comparison needs version %1, two states and a route of at most %2 "
                                   "viewpoints. Remove the environment_comparison member and save the states again.")
                        .arg(WORLD_ENVIRONMENT_COMPARISON_VERSION)
                        .arg(MAX_ENVIRONMENT_ROUTE_POINTS));
    }
    for (usize i = 0; i < ENVIRONMENT_COMPARISON_STATE_COUNT; ++i)
    {
        const QJsonValue state = states[static_cast<qsizetype>(i)];
        comparison.HasState[i] = state.isNull() == false;
        if (comparison.HasState[i] == true &&
            TryReadState(state, i == 0 ? u"A"_s : u"B"_s, comparison.States[i], outError) == false)
        {
            return false;
        }
    }
    for (const QJsonValue value : route)
    {
        PreviewStartView point;
        if (TryReadCamera(value, point) == false)
        {
            return Fail(outError,
                        QStringLiteral("Route viewpoint %1 needs an eye, a target, an up direction and a field of "
                                       "view. Clear the route in the Compare tab and add its viewpoints again.")
                            .arg(comparison.Route.size() + 1));
        }
        comparison.Route.append(point);
    }
    outComparison = foundation::Move(comparison);
    return true;
}

QJsonValue MakeWorldEnvironmentComparison(const WorldEnvironmentComparison& comparison)
{
    QJsonArray states;
    bool hasContent = comparison.Route.isEmpty() == false;
    for (usize i = 0; i < ENVIRONMENT_COMPARISON_STATE_COUNT; ++i)
    {
        if (comparison.HasState[i] == false)
        {
            states.append(QJsonValue::Null);
            continue;
        }
        hasContent = true;
        const WorldEnvironmentState& state = comparison.States[i];
        const QJsonValue weather = MakeWorldWeatherStart(state.Weather);
        states.append(QJsonObject{{NAME, state.Name},
                                  {CALENDAR, state.UtcDays},
                                  {WEATHER, weather.isUndefined() == true ? QJsonValue(QJsonValue::Null) : weather},
                                  {CAMERA, MakeStartViewJson(state.Camera)},
                                  {CLIMATE, state.ClimateFingerprint}});
    }
    if (hasContent == false)
    {
        return QJsonValue::Undefined;
    }
    QJsonArray route;
    for (const PreviewStartView& point : comparison.Route)
    {
        route.append(MakeStartViewJson(point));
    }
    return QJsonObject{{VERSION, WORLD_ENVIRONMENT_COMPARISON_VERSION}, {STATES, states}, {ROUTE, route}};
}

QString MakeClimateFingerprintText(const gameplay::weather::Climate& climate)
{
    const foundation::Fingerprint128 fingerprint = climate.GetFingerprint();
    return QStringLiteral("%1%2")
        .arg(static_cast<qulonglong>(fingerprint.High), FINGERPRINT_DIGITS, HEXADECIMAL, QChar(u'0'))
        .arg(static_cast<qulonglong>(fingerprint.Low), FINGERPRINT_DIGITS, HEXADECIMAL, QChar(u'0'));
}

float64 MeasureEnvironmentRoute(const QList<PreviewStartView>& route)
{
    float64 length = 0;
    for (qsizetype i = 1; i < route.size(); ++i)
    {
        length += math::Length(route[i].EyeWorld - route[i - 1].EyeWorld);
    }
    return length;
}

PreviewStartView EvaluateEnvironmentRoute(const QList<PreviewStartView>& route, float64 distanceMetres)
{
    float64 remaining = distanceMetres;
    for (qsizetype i = 1; i < route.size(); ++i)
    {
        const PreviewStartView& from = route[i - 1];
        const PreviewStartView& to = route[i];
        const float64 length = math::Length(to.EyeWorld - from.EyeWorld);
        if (remaining >= length)
        {
            remaining -= length;
            continue;
        }
        const float64 weight = math::Max(remaining, 0.0) / length;
        const float32 blend = static_cast<float32>(weight);
        PreviewStartView view
        {
            .EyeWorld = from.EyeWorld + (to.EyeWorld - from.EyeWorld) * weight,
            .TargetWorld = from.TargetWorld + (to.TargetWorld - from.TargetWorld) * weight,
            .UpWorld = from.UpWorld + (to.UpWorld - from.UpWorld) * blend,
            .VerticalFov = from.VerticalFov + (to.VerticalFov - from.VerticalFov) * blend,
        };
        // Opposite view directions can blend into a view without a direction; hold the nearer viewpoint there.
        PreviewStartView checked;
        return TryParseStartView(MakeStartViewJson(view), checked) == true ? view : weight < 0.5 ? from : to;
    }
    return route.last();
}
} // namespace ludus::editor
