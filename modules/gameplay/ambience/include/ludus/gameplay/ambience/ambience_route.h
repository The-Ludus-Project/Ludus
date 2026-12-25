#pragma once

// Walks a route through the ambience zones of a World without audio, forward and back, and measures the gain curves
// and the distance over which the heard cue changes. The Editor's audition and the acceptance tests share it.

#include <ludus/foundation/base/core.h>

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

namespace ludus::gameplay::ambience
{
/// Most points of a route.
inline constexpr usize MAX_AMBIENCE_ROUTE_POINTS = 64;
/// Most ticks walked in one direction.
inline constexpr uint64 MAX_AMBIENCE_ROUTE_TICKS = 100000;
/// Walking speed of a route in metres per second, unless set.
inline constexpr float64 DEFAULT_AMBIENCE_ROUTE_SPEED = 3;
/// Seconds the listener stands at each end, so that fades settle before the walk.
inline constexpr uint32 AMBIENCE_ROUTE_SETTLE_SECONDS = 10;
/// Share of a transition that counts as begun, and as complete when subtracted from one.
inline constexpr float64 AMBIENCE_TRANSITION_EDGE = 0.1;

/// @brief How a route is walked.
struct AmbienceRouteOptions final
{
    float64 SpeedMetresPerSecond = DEFAULT_AMBIENCE_ROUTE_SPEED;                    ///< Positive walking speed.
    uint32 TicksPerSecond = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND; ///< Positive tick rate.
    uint32 VoiceLimit = MAX_AMBIENCE_ZONE_VOICES;                                   ///< Voices the zones may hold.
    content::ambience::AmbienceConditions Conditions{};                             ///< Constant time and weather.
};

/// @brief One tick of the walk. Its gains are GetGains(sample) of the trace.
struct AmbienceRouteSample final
{
    float64 DistanceMetres = 0;           ///< Distance along the route from its first point, in both directions.
    math::Vector3d PositionWorld{};       ///< Listener position.
    uint32 DominantCue = AMBIENCE_NO_CUE; ///< Loudest audible cue; AMBIENCE_NO_CUE in silence.
    uint32 VoiceCount = 0;                ///< Voices held.
};

/// @brief A change of the loudest cue along the route.
struct AmbienceTransition final
{
    uint32 FromCue = AMBIENCE_NO_CUE; ///< Loudest cue before the change; AMBIENCE_NO_CUE from silence.
    uint32 ToCue = AMBIENCE_NO_CUE;   ///< Loudest cue after the change; AMBIENCE_NO_CUE to silence.
    float64 StartMetres = 0;          ///< Route distance where a tenth of the change has happened.
    float64 CrossoverMetres = 0;      ///< Route distance where the loudest cue changes.
    float64 EndMetres = 0;            ///< Route distance where nine tenths of the change have happened.

    /// Length of the transition along the route in metres, in either direction.
    [[nodiscard]] LUDUS_INLINE float64 GetLengthMetres() const noexcept
    {
        return math::Abs(EndMetres - StartMetres);
    }
};

/// @brief One direction of a walk.
struct AmbienceRouteLeg final
{
    Array<AmbienceRouteSample> Samples;    ///< Every tick of the walk, without the standing time.
    Array<float64> Gains;                  ///< Gains per sample, one per cue.
    Array<AmbienceTransition> Transitions; ///< Changes of the loudest cue, in walking order.
    Array<AmbienceEvent> Events;           ///< Events of the walk and of the standing time before it.
};

/// @brief A walk forward and back.
struct AmbienceRouteTrace final
{
    Array<content::ResourceId> Cues; ///< Cues in the order of every gain row and cue index.
    AmbienceRouteLeg Forward;        ///< From the first point to the last.
    AmbienceRouteLeg Reverse;        ///< From the last point to the first, continuing the same session.
    float64 LengthMetres = 0;        ///< Length of the route.
    uint32 MaximumVoices = 0;        ///< Most voices held at once.
    /// Largest difference between the gains heard at one place in the two directions. Fades that are slow for the
    /// walking speed increase it.
    float64 MaximumDirectionDifference = 0;
};

/// @brief Outcome of a route walk.
enum class AmbienceRouteStatus : uint8
{
    Success,          ///< The route was walked.
    InvalidRoute,     ///< Fewer than two points, too many, a nonfinite point, or no length.
    InvalidOptions,   ///< The speed, tick rate or voice limit is not usable.
    InvalidZones,     ///< The zones do not pass ValidateAmbienceZones.
    TooLong,          ///< One direction takes more than MAX_AMBIENCE_ROUTE_TICKS.
    AllocationFailed, ///< Storage could not be allocated.
};

/// @brief Walk a route forward and back with every cue available and started without delay.
/// @param zones Zones of the World.
/// @param pointsWorld Route points in World metres, borrowed for the call.
/// @param options Speed, time, weather and voices.
/// @param outTrace Replaced only on Success.
[[nodiscard]] AmbienceRouteStatus TryTraceAmbienceRoute(const content::ambience::AmbienceZones& zones,
                                                        BorrowedView<const math::Vector3d> pointsWorld,
                                                        const AmbienceRouteOptions& options,
                                                        AmbienceRouteTrace& outTrace) noexcept;
/// Gains of one sample of a leg, one per cue of its trace.
[[nodiscard]] BorrowedView<const float64>
GetAmbienceRouteGains(const AmbienceRouteTrace& trace, const AmbienceRouteLeg& leg, usize sample) noexcept;
} // namespace ludus::gameplay::ambience
