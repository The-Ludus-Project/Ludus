#pragma once

// Multiple importance sampling (MIS) weights: a port of FoundationMath's
// ludus/foundation/math/multiple_importance.hpp with the same heuristics, input contracts and
// arithmetic order. tests/sdk_consumer/random_parity_corpus.h compares it with the CPU reference.
// Thanks to Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling Techniques for Monte
// Carlo Rendering", SIGGRAPH 1995, pp. 419-428, https://doi.org/10.1145/218380.218498 , section 4,
// for the balance, power, cutoff and maximum heuristics, and Eric Veach's dissertation, Stanford
// University 1997, section 9.2.4, for their form with any number of strategies.
// Metal compiles render stages with fast math and GPUs may flush subnormals, so densities are
// classified on their bits, never through isfinite or NaN compares.

/// Version of the shared MIS weights and input contracts, matching the C++ API.
static const uint MULTIPLE_IMPORTANCE_VERSION = 1;
/// Exponent beta of the power heuristic that Veach and Guibas recommend.
static const float MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT = 2;
static const uint MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK = 0x7f800000u;

/// Heuristic that turns strategy densities into weights. The values match the C++ enum, so a
/// uint Graph setting converts with MultipleImportanceHeuristic(setting).
enum MultipleImportanceHeuristic : uint
{
    Balance = 0, ///< w_i = p_i / sum_k p_k.
    Power = 1,   ///< w_i = p_i^beta / sum_k p_k^beta.
    Cutoff = 2,  ///< Balance among the strategies whose density is at least alpha times the largest.
    Maximum = 3, ///< All weight to the largest density; equal largest densities share it evenly.
};

/// A heuristic and its parameter. Exponent is read only by Power, CutoffThreshold only by Cutoff.
struct MultipleImportanceRule
{
    MultipleImportanceHeuristic Heuristic;
    float Exponent;        ///< Power heuristic beta; finite and positive.
    float CutoffThreshold; ///< Cutoff heuristic alpha, in [0, 1].
};

/// A rule for heuristic with the default power exponent and no cutoff.
MultipleImportanceRule MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic)
{
    MultipleImportanceRule rule;
    rule.Heuristic = heuristic;
    rule.Exponent = MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT;
    rule.CutoffThreshold = 0;
    return rule;
}

/// A rule with explicit parameters, for example from validated Graph settings.
MultipleImportanceRule
MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic, float exponent, float cutoffThreshold)
{
    MultipleImportanceRule rule;
    rule.Heuristic = heuristic;
    rule.Exponent = exponent;
    rule.CutoffThreshold = cutoffThreshold;
    return rule;
}

bool IsMultipleImportanceFinite(float value)
{
    return (asuint(value) & MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK) != MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK;
}

/// True for a known heuristic whose parameter is in range: a finite positive exponent for Power, a
/// cutoff threshold in [0, 1] for Cutoff.
bool IsMultipleImportanceRuleValid(MultipleImportanceRule rule)
{
    switch (rule.Heuristic)
    {
        case MultipleImportanceHeuristic::Balance:
        case MultipleImportanceHeuristic::Maximum:
            return true;
        case MultipleImportanceHeuristic::Power:
            return IsMultipleImportanceFinite(rule.Exponent) == true && rule.Exponent > 0;
        case MultipleImportanceHeuristic::Cutoff:
            return rule.CutoffThreshold >= 0 && rule.CutoffThreshold <= 1;
        default:
            return false;
    }
}

float RaiseMultipleImportanceTerm(float value, float exponent)
{
    // A dropped strategy stays dropped without pow(0, beta), which fast math need not keep exact,
    // and beta = 2 squares exactly on every backend.
    if (value <= 0)
        return 0;
    if (exponent == MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT)
        return value * value;
    return pow(value, exponent);
}

float KeepMultipleImportanceAboveCutoff(float value, float threshold)
{
    return value < threshold ? 0 : value;
}

/// Weight of the strategy that drew a sample against two other strategies that could have drawn it.
/// Densities are effective sample densities n_i p_i in one common measure. A nonfinite or nonpositive
/// sampled density, a nonfinite other density or an invalid rule returns 0. A zero or negative other
/// density drops that strategy: pass 0 for a strategy a pass does not have, or one that never proposes the
/// sample (a delta light for BSDF sampling). The weights of one sample sum to 1 within FP32 rounding,
/// so the summed weighted estimates stay unbiased.
float ComputeMultipleImportanceWeight(MultipleImportanceRule rule,
                                      float sampledDensity,
                                      float otherDensity0,
                                      float otherDensity1)
{
    if (IsMultipleImportanceRuleValid(rule) == false || IsMultipleImportanceFinite(sampledDensity) == false ||
        sampledDensity <= 0 || IsMultipleImportanceFinite(otherDensity0) == false ||
        IsMultipleImportanceFinite(otherDensity1) == false)
        return 0;
    float other0Density = max(otherDensity0, 0);
    float other1Density = max(otherDensity1, 0);
    // Scale every density by the largest, so the heuristic neither overflows nor flushes every term to zero.
    float largestDensity = max(sampledDensity, max(other0Density, other1Density));
    float sampled = sampledDensity / largestDensity;
    float other0 = other0Density / largestDensity;
    float other1 = other1Density / largestDensity;
    switch (rule.Heuristic)
    {
        case MultipleImportanceHeuristic::Power:
            sampled = RaiseMultipleImportanceTerm(sampled, rule.Exponent);
            other0 = RaiseMultipleImportanceTerm(other0, rule.Exponent);
            other1 = RaiseMultipleImportanceTerm(other1, rule.Exponent);
            break;
        case MultipleImportanceHeuristic::Cutoff:
            // The largest scaled density is 1, so at least one strategy always remains.
            sampled = KeepMultipleImportanceAboveCutoff(sampled, rule.CutoffThreshold);
            other0 = KeepMultipleImportanceAboveCutoff(other0, rule.CutoffThreshold);
            other1 = KeepMultipleImportanceAboveCutoff(other1, rule.CutoffThreshold);
            break;
        case MultipleImportanceHeuristic::Maximum:
            // Equal largest densities split the sample evenly, which keeps the weights summing to one.
            sampled = sampled == 1 ? 1 : 0;
            other0 = other0 == 1 ? 1 : 0;
            other1 = other1 == 1 ? 1 : 0;
            break;
        default:
            break;
    }
    if (sampled <= 0)
        return 0;
    return sampled / (sampled + other0 + other1);
}

/// Weight of the strategy that drew a sample against one other strategy that could have drawn it, with
/// the contracts of the three-strategy overload. A zero other density, for a delta light or a direction
/// the other strategy never proposes, returns 1; a nonfinite one returns 0.
float ComputeMultipleImportanceWeight(MultipleImportanceRule rule, float sampledDensity, float otherDensity)
{
    return ComputeMultipleImportanceWeight(rule, sampledDensity, otherDensity, 0);
}

/// Weight under the power heuristic with beta = 2, the heuristic most estimators use: shorthand for
/// ComputeMultipleImportanceWeight(MakeMultipleImportanceRule(MultipleImportanceHeuristic::Power), ...).
float ComputeMultipleImportancePowerWeight(float sampledDensity, float otherDensity)
{
    return ComputeMultipleImportanceWeight(MakeMultipleImportanceRule(MultipleImportanceHeuristic::Power),
                                           sampledDensity,
                                           otherDensity);
}
