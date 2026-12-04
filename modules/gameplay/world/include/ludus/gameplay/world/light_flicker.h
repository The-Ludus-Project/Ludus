#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::gameplay::world
{
/// An authored outcome in a weighted light-flicker distribution.
struct LightFlickerVariant final
{
    foundation::uint32 Weight = 0;               ///< Relative chance. Zero excludes this outcome.
    foundation::uint32 MinimumPercent = 0;       ///< Intensity at the bottom of the dip, as a percent of base.
    foundation::uint32 FadeDownMilliseconds = 0; ///< Time from full intensity to the minimum.
    foundation::uint32 HoldMilliseconds = 0;     ///< Time at the minimum.
    foundation::uint32 RecoveryMilliseconds = 0; ///< Time returning to full intensity.
};

/// One brightness level in a sampled light-intensity distribution.
struct LightFlickerIntensityOutcome final
{
    foundation::uint32 IntensityPercent = 0; ///< Brightness as a percentage of the light's authored intensity.
    foundation::uint32 ChancePercent = 0;    ///< Probability of selecting this brightness, as a whole percentage.
};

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
    /// Maximum percentage for the intensity, probability and irregularity controls.
    static constexpr foundation::uint32 MAX_PERCENT = 100;
    /// Highest dip rate, in dips per minute. The minimum accepted rate is one.
    static constexpr foundation::uint32 MAX_DIPS_PER_MINUTE = 60;
    /// Maximum duration of any individual envelope segment in milliseconds.
    static constexpr foundation::uint32 MAX_SEGMENT_MILLISECONDS = 500;
    /// Largest authored seed. Zero is a valid seed.
    static constexpr foundation::uint32 MAX_SEED = 65535;
    /// Number of editable outcomes in a weighted light-flicker distribution.
    static constexpr foundation::usize VARIANT_COUNT = 3;
    /// Maximum relative weight per outcome. The probability is weight divided by the total.
    static constexpr foundation::uint32 MAX_VARIANT_WEIGHT = 100;
    /// Number of editable brightness levels in an intensity distribution.
    static constexpr foundation::usize INTENSITY_OUTCOME_COUNT = 3;
    /// Fixed number of independent brightness draws per simulation second in random intensity mode.
    static constexpr foundation::uint32 INTENSITY_SAMPLES_PER_SECOND = 10;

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
    bool HasWeightedDips = false; ///< Use Variants for new dip envelopes instead of the single authored envelope.
    /// Outcomes in stable draw order. An admitted zero-duration outcome leaves the light steady for its window.
    foundation::core::StaticArray<LightFlickerVariant, VARIANT_COUNT> Variants{};
    /// Whether the light samples IntensityOutcomes. Mutually exclusive with HasWeightedDips.
    bool HasIntensityDistribution = false;
    /// Brightness levels in stable draw order. Unassigned probability uses 100% of authored intensity.
    foundation::core::StaticArray<LightFlickerIntensityOutcome, INTENSITY_OUTCOME_COUNT> IntensityOutcomes{};
};

/// Absolute World simulation times in seconds and minimum intensity for a selected linear dip envelope.
struct LightFlickerDip final
{
    foundation::float64 StartSeconds = 0;         ///< Start of fade-down.
    foundation::float64 HoldStartSeconds = 0;     ///< End of fade-down and beginning of hold.
    foundation::float64 RecoveryStartSeconds = 0; ///< End of hold and beginning of recovery.
    foundation::float64 EndSeconds = 0;           ///< End of recovery.
    foundation::uint32 MinimumPercent = 0; ///< Intensity at the bottom of the selected dip, as a percent of base.
};

/// Whether fields and mode are valid. Dip modes require selectable envelopes to fit inside their window.
/// Weighted dips require a positive total weight. Brightness chances must total at most 100%.
[[nodiscard]] bool IsLightFlickerValid(const LightFlicker& flicker) noexcept;

/// Find the envelope in a zero-based scheduling window of this stable, nonzero light ID.
/// Returns false and preserves outDip for intensity distributions, windows without a dip, disabled or invalid settings,
/// a zero light ID, and failed draws. Each window is independent.
[[nodiscard]] bool TryGetLightFlickerDip(const LightFlicker& flicker,
                                         foundation::uint64 lightId,
                                         foundation::uint32 windowIndex,
                                         LightFlickerDip& outDip) noexcept;

/// Evaluate the multiplier at absolute World simulation seconds using the nonzero light ID.
/// Random intensity holds the sampled level for 1 / INTENSITY_SAMPLES_PER_SECOND seconds. Dip modes return one
/// between dips. Invalid or disabled settings and times beyond the uint32 sample index range return one.
[[nodiscard]] foundation::float32 EvaluateLightFlicker(const LightFlicker& flicker,
                                                       foundation::uint64 lightId,
                                                       foundation::float64 simulationSeconds) noexcept;
} // namespace ludus::gameplay::world
