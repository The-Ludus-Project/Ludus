#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::gameplay::world
{
/// Intermittent dips below a light's authored intensity. Defaults describe the Faulty fixture preset.
struct LightFlicker final
{
private:
    static constexpr foundation::uint32 DEFAULT_MINIMUM_PERCENT = 20;
    static constexpr foundation::uint32 DEFAULT_DIPS_PER_MINUTE = 9;
    static constexpr foundation::uint32 DEFAULT_FADE_DOWN_MILLISECONDS = 80;
    static constexpr foundation::uint32 DEFAULT_HOLD_MILLISECONDS = 110;
    static constexpr foundation::uint32 DEFAULT_RECOVERY_MILLISECONDS = 180;
    static constexpr foundation::uint32 DEFAULT_IRREGULARITY_PERCENT = 70;
    static constexpr foundation::uint32 DEFAULT_SEED = 4;

public:
    /// Maximum percentage for the intensity and irregularity controls.
    static constexpr foundation::uint32 MAX_PERCENT = 100;
    /// Highest dip rate, in dips per minute. The minimum accepted rate is one.
    static constexpr foundation::uint32 MAX_DIPS_PER_MINUTE = 60;
    /// Maximum duration of any individual envelope segment in milliseconds.
    static constexpr foundation::uint32 MAX_SEGMENT_MILLISECONDS = 500;
    /// Largest authored seed. Zero is a valid seed.
    static constexpr foundation::uint32 MAX_SEED = 65535;

    bool IsEnabled = false; ///< Whether this light opts into flicker.
    foundation::uint32 MinimumPercent =
        DEFAULT_MINIMUM_PERCENT; ///< Intensity multiplier at the bottom of a dip, in percent.
    foundation::uint32 DipsPerMinute = DEFAULT_DIPS_PER_MINUTE; ///< Number of equal scheduling windows per minute.
    foundation::uint32 FadeDownMilliseconds =
        DEFAULT_FADE_DOWN_MILLISECONDS;                              ///< Time from full intensity to the minimum.
    foundation::uint32 HoldMilliseconds = DEFAULT_HOLD_MILLISECONDS; ///< Time at the minimum.
    foundation::uint32 RecoveryMilliseconds = DEFAULT_RECOVERY_MILLISECONDS; ///< Time returning to full intensity.
    foundation::uint32 IrregularityPercent =
        DEFAULT_IRREGULARITY_PERCENT;       ///< Fraction of available window slack used for start jitter.
    foundation::uint32 Seed = DEFAULT_SEED; ///< Artist-controlled variation combined with light identity.
};

/// Absolute World simulation times delimiting one dip's linear envelope, in seconds.
struct LightFlickerDip final
{
    foundation::float64 StartSeconds = 0;         ///< Start of fade-down.
    foundation::float64 HoldStartSeconds = 0;     ///< End of fade-down and beginning of hold.
    foundation::float64 RecoveryStartSeconds = 0; ///< End of hold and beginning of recovery.
    foundation::float64 EndSeconds = 0;           ///< End of recovery.
};

/// Whether all fields are in range and their combined envelope fits strictly inside one scheduling window.
[[nodiscard]] bool IsLightFlickerValid(const LightFlicker& flicker) noexcept;

/// Find the envelope in a zero-based scheduling window of this stable, nonzero light ID.
/// Returns false and preserves outDip for disabled/invalid settings, zero-length envelopes, or a zero ID.
[[nodiscard]] bool TryGetLightFlickerDip(const LightFlicker& flicker,
                                         foundation::uint64 lightId,
                                         foundation::uint32 windowIndex,
                                         LightFlickerDip& outDip) noexcept;

/// Evaluate the multiplier at absolute World simulation seconds using the nonzero light ID.
/// Returns one outside a dip, for invalid/disabled settings, or beyond the uint32 scheduling window range.
[[nodiscard]] foundation::float32 EvaluateLightFlicker(const LightFlicker& flicker,
                                                       foundation::uint64 lightId,
                                                       foundation::float64 simulationSeconds) noexcept;
} // namespace ludus::gameplay::world
