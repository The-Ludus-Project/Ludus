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
    void Start(foundation::float64 utcDays, foundation::float64 dayLengthSeconds) noexcept;
    [[nodiscard]] foundation::float64 GetUtcDays(foundation::float64 simulationSeconds) const noexcept;
    [[nodiscard]] foundation::float64 GetSpeed() const noexcept;
    [[nodiscard]] bool TryScrub(foundation::float64 simulationSeconds, foundation::float64 utcDays) noexcept;
    [[nodiscard]] bool TrySetSpeed(foundation::float64 simulationSeconds, foundation::float64 speed) noexcept;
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
