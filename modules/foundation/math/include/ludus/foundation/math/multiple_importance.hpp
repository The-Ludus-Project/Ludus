#pragma once
#include <ludus/foundation/base/core.h>

// Thanks to Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling Techniques for Monte Carlo
// Rendering", SIGGRAPH 1995, pp. 419-428, https://doi.org/10.1145/218380.218498 : the balance heuristic and
// its power, cutoff and maximum variants (section 4). Eric Veach, "Robust Monte Carlo Methods for Light
// Transport Simulation", Ph.D. dissertation, Stanford University, 1997, section 9.2.4, generalizes them to any
// number of strategies. Independently implemented; densities are rescaled by the largest before the power so
// neither overflow nor underflow removes a strategy. See docs/modules/foundation/math.md.

namespace ludus::foundation::math
{
using core::float32;
using core::uint32;

/// Version of the shared multiple importance sampling weights and input contracts.
inline constexpr uint32 MULTIPLE_IMPORTANCE_VERSION = 1;

/// Exponent beta of the power heuristic that Veach and Guibas recommend.
inline constexpr float32 MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT = 2;

/// Heuristic that turns strategy densities into weights; the values are stable shader and setting values.
// NOLINTNEXTLINE(performance-enum-size): mirrors the shader's uint enum and UInt32 Graph settings.
enum class MultipleImportanceHeuristic : uint32
{
    Balance = 0, ///< w_i = p_i / sum_k p_k.
    Power = 1,   ///< w_i = p_i^beta / sum_k p_k^beta.
    Cutoff = 2,  ///< Balance among the strategies whose density is at least alpha times the largest.
    Maximum = 3, ///< All weight to the largest density; equal largest densities share it evenly.
};

/// A heuristic and its parameter. Exponent is read only by Power, CutoffThreshold only by Cutoff.
struct MultipleImportanceRule final
{
    MultipleImportanceHeuristic Heuristic; ///< Combination heuristic.
    float32 Exponent;                      ///< Power heuristic beta; finite and positive.
    float32 CutoffThreshold;               ///< Cutoff heuristic alpha, in [0, 1].
};

/// Make a rule for Heuristic with the default power exponent and no cutoff.
/// @param heuristic The heuristic; Power uses MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT.
/// @return A valid rule.
[[nodiscard]] MultipleImportanceRule MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic) noexcept;

/// Report whether a rule names a known heuristic and its parameter is in range: a finite positive exponent for
/// Power, a cutoff threshold in [0, 1] for Cutoff. Unused parameters are not checked.
/// @param rule The rule to check.
/// @return True when ComputeMultipleImportanceWeight accepts the rule.
[[nodiscard]] bool IsMultipleImportanceRuleValid(const MultipleImportanceRule& rule) noexcept;

/// Weight of the strategy that drew a sample against one other strategy that could have drawn it.
/// Densities are effective sample densities n_i p_i in one common measure. A nonfinite or nonpositive sampled
/// density, a nonfinite other density or an invalid rule returns 0. A zero or negative other density, for a
/// delta light or a direction the other strategy never proposes, drops that strategy and returns 1. For finite
/// positive p and q, ComputeMultipleImportanceWeight(rule, p, q) + ComputeMultipleImportanceWeight(rule, q, p)
/// is 1 within FP32 rounding, so the summed weighted estimates stay unbiased.
/// @param rule The heuristic and its parameter.
/// @param sampledDensity Density of the strategy that drew the sample, evaluated at the sample.
/// @param otherDensity Density of the other strategy at the same sample.
/// @return The weight in [0, 1]. No allocation or thread affinity.
/// @note The shader port in multiple_importance.slang returns the same values; backends may round FP32
/// division and pow differently. An exponent of 2 squares exactly instead of calling pow.
[[nodiscard]] float32 ComputeMultipleImportanceWeight(const MultipleImportanceRule& rule,
                                                      float32 sampledDensity,
                                                      float32 otherDensity) noexcept;

/// Weight of the strategy that drew a sample against two other strategies, with the same contracts as the
/// two-strategy overload. A zero or negative other density drops that strategy, so a pass without a third
/// strategy passes 0 for it. The three weights of one sample sum to 1 within FP32 rounding.
/// @param rule The heuristic and its parameter.
/// @param sampledDensity Density of the strategy that drew the sample, evaluated at the sample.
/// @param otherDensity0 Density of the first other strategy at the same sample.
/// @param otherDensity1 Density of the second other strategy at the same sample.
/// @return The weight in [0, 1]. No allocation or thread affinity.
[[nodiscard]] float32 ComputeMultipleImportanceWeight(const MultipleImportanceRule& rule,
                                                      float32 sampledDensity,
                                                      float32 otherDensity0,
                                                      float32 otherDensity1) noexcept;

/// Weight under the power heuristic with beta = 2, the heuristic most estimators use: shorthand for
/// ComputeMultipleImportanceWeight(MakeMultipleImportanceRule(MultipleImportanceHeuristic::Power), ...).
/// @param sampledDensity Density of the strategy that drew the sample, evaluated at the sample.
/// @param otherDensity Density of the other strategy at the same sample.
/// @return The weight in [0, 1]. No allocation or thread affinity.
[[nodiscard]] float32 ComputeMultipleImportancePowerWeight(float32 sampledDensity, float32 otherDensity) noexcept;
} // namespace ludus::foundation::math
