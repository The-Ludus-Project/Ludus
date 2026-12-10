#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::first_person
{
/// Largest session multiplier offered by the sky controls.
inline constexpr foundation::float64 MAX_SKY_SPEED = 8;

/// Play owns the elapsed gameplay time. This clock maps it to one Earth instant for the next frame.
class PlayerSkyClock final
{
public:
    struct StartSettings final
    {
        foundation::float64 UtcDays = 0;
        foundation::float64 DayLengthSeconds = 1;
    };

    struct ScrubRequest final
    {
        foundation::float64 SimulationSeconds = 0;
        foundation::float64 UtcDays = 0;
    };

    struct SpeedChange final
    {
        foundation::float64 SimulationSeconds = 0;
        foundation::float64 Multiplier = 1;
    };

    void Start(StartSettings settings) noexcept;
    [[nodiscard]] foundation::float64 GetUtcDays(foundation::float64 simulationSeconds) const noexcept;
    [[nodiscard]] foundation::float64 GetSpeed() const noexcept;
    [[nodiscard]] bool TryScrub(ScrubRequest request) noexcept;
    [[nodiscard]] bool TrySetSpeed(SpeedChange change) noexcept;
    /// Restore authored speed and the instant an uninterrupted cycle would show at the same gameplay time.
    void ResetToWorld() noexcept;

private:
    foundation::float64 mStartingUtcDays = 0;
    foundation::float64 mDayLengthSeconds = 1;
    foundation::float64 mAnchorUtcDays = 0;
    foundation::float64 mAnchorSimulationSeconds = 0;
    foundation::float64 mSpeed = 1;
};
} // namespace ludus::first_person
