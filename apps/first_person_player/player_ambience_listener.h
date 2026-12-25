#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

namespace ludus::first_person
{
class PlayerSimulation;
struct PlayableSnapshot;

/// Local solar hour that the World shows: the running sky's, or the authored one without a day and night cycle.
[[nodiscard]] foundation::float64 ComputeAmbienceHour(const PlayableSnapshot& snapshot,
                                                      foundation::float64 utcDays) noexcept;
/// The ambience listener at the player's eye, with the weather of the current tick there.
/// @param eyeWorld The player's eye. Pass neither an Editor camera nor a debug camera.
[[nodiscard]] gameplay::ambience::AmbienceListener MakeAmbienceListener(const PlayerSimulation& simulation,
                                                                        const foundation::math::Vector3d& eyeWorld,
                                                                        foundation::float64 solarHour) noexcept;
} // namespace ludus::first_person
