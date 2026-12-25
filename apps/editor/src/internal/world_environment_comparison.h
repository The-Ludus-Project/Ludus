#pragma once

#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <QJsonValue>
#include <QLatin1StringView>
#include <QList>
#include <QString>

// Two saved environments a World compares at fixed cameras or along one route: the optional root member
// "environment_comparison". Play and the cookers ignore it. See
// docs/modules/gameplay/weather.md#compare-seasons-and-weather.
namespace ludus::editor
{
/// World root member holding the comparison. Absent means nothing is saved.
inline constexpr QLatin1StringView WORLD_ENVIRONMENT_COMPARISON{"environment_comparison"};
/// Layout version of an "environment_comparison" member.
inline constexpr foundation::int32 WORLD_ENVIRONMENT_COMPARISON_VERSION = 1;
/// States a comparison holds: A and B.
inline constexpr foundation::usize ENVIRONMENT_COMPARISON_STATE_COUNT = 2;
/// Longest state name, in UTF-16 code units.
inline constexpr qsizetype MAX_ENVIRONMENT_STATE_NAME_LENGTH = 64;
/// Most viewpoints a comparison route holds.
inline constexpr qsizetype MAX_ENVIRONMENT_ROUTE_POINTS = 64;

/// One environment to compare: when, in which weather and from where.
struct WorldEnvironmentState final
{
    QString Name;
    /// Earth date and time at Weather.Tick, in fractional UTC days since 2000-01-01 12:00 UTC.
    foundation::float64 UtcDays = 0;
    /// Climate tick, held preset (zero follows the schedules) and region.
    gameplay::weather::WeatherStart Weather;
    PreviewStartView Camera;
    /// Fingerprint of the cooked climate the state was saved with; empty for a World without a climate. Accumulated
    /// weather is reconstructed only from the same climate.
    QString ClimateFingerprint;
};

/// A World's saved comparison.
struct WorldEnvironmentComparison final
{
    foundation::StaticArray<WorldEnvironmentState, ENVIRONMENT_COMPARISON_STATE_COUNT> States{};
    foundation::StaticArray<bool, ENVIRONMENT_COMPARISON_STATE_COUNT> HasState{};
    /// Viewpoints walked in order with either state, so both show the same landmarks.
    QList<PreviewStartView> Route;
};

/// Read an "environment_comparison" member. A climate that changed since is not an error; opening the state reports it.
/// @param member The member's value; undefined reads as an empty comparison.
/// @param outComparison Replaced only on success.
/// @param outError On failure, the failing part and its repair.
[[nodiscard]] bool TryReadWorldEnvironmentComparison(const QJsonValue& member,
                                                     WorldEnvironmentComparison& outComparison,
                                                     QString& outError);

/// The member that stores comparison, or an undefined value for an empty one.
[[nodiscard]] QJsonValue MakeWorldEnvironmentComparison(const WorldEnvironmentComparison& comparison);

/// Text a state records for the climate it was saved with.
[[nodiscard]] QString MakeClimateFingerprintText(const gameplay::weather::Climate& climate);

/// Length of a route in metres, along the straight segments between its viewpoints.
[[nodiscard]] foundation::float64 MeasureEnvironmentRoute(const QList<PreviewStartView>& route);

/// Viewpoint at a distance along a route, blending the two viewpoints around it.
/// @param route At least one viewpoint.
/// @param distanceMetres Clamped to the route.
[[nodiscard]] PreviewStartView EvaluateEnvironmentRoute(const QList<PreviewStartView>& route,
                                                        foundation::float64 distanceMetres);
} // namespace ludus::editor
