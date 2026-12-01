#include <ludus/foundation/math/multiple_importance.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Thanks to Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling Techniques for Monte Carlo
// Rendering", SIGGRAPH 1995, pp. 419-428, https://doi.org/10.1145/218380.218498 , section 4, and Eric Veach's
// dissertation, Stanford University 1997, section 9.2.4. multiple_importance.slang is the shader port.

namespace ludus::foundation::math
{
namespace
{
using core::float64;

/// Strategy terms after the heuristic; the largest density is 1 before it is applied.
struct StrategyTerms final
{
    float32 Sampled;
    float32 Other0;
    float32 Other1;
};

float32 RaiseToExponent(float32 value, float32 exponent) noexcept
{
    // A dropped strategy stays dropped, and beta = 2 squares exactly on every backend.
    if (value <= 0)
    {
        return 0;
    }
    if (exponent == MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT)
    {
        return value * value;
    }
    return static_cast<float32>(Pow(static_cast<float64>(value), static_cast<float64>(exponent)));
}

float32 KeepAboveCutoff(float32 value, float32 threshold) noexcept
{
    return value < threshold ? 0 : value;
}

float32 ComputeWeight(const MultipleImportanceRule& rule,
                      float32 sampledDensity,
                      float32 otherDensity0,
                      float32 otherDensity1) noexcept
{
    if (IsMultipleImportanceRuleValid(rule) == false || IsFinite(sampledDensity) == false || sampledDensity <= 0 ||
        IsFinite(otherDensity0) == false || IsFinite(otherDensity1) == false)
    {
        return 0;
    }
    const float32 other0Density = Max(otherDensity0, 0.0F);
    const float32 other1Density = Max(otherDensity1, 0.0F);
    // Scale every density by the largest, so the heuristic neither overflows nor flushes every term to zero.
    const float32 largestDensity = Max(sampledDensity, Max(other0Density, other1Density));
    StrategyTerms terms
    {
        .Sampled = sampledDensity / largestDensity,
        .Other0 = other0Density / largestDensity,
        .Other1 = other1Density / largestDensity,
    };
    switch (rule.Heuristic)
    {
        case MultipleImportanceHeuristic::Balance:
            break;
        case MultipleImportanceHeuristic::Power:
            terms.Sampled = RaiseToExponent(terms.Sampled, rule.Exponent);
            terms.Other0 = RaiseToExponent(terms.Other0, rule.Exponent);
            terms.Other1 = RaiseToExponent(terms.Other1, rule.Exponent);
            break;
        case MultipleImportanceHeuristic::Cutoff:
            // The largest scaled density is 1, so at least one strategy always remains.
            terms.Sampled = KeepAboveCutoff(terms.Sampled, rule.CutoffThreshold);
            terms.Other0 = KeepAboveCutoff(terms.Other0, rule.CutoffThreshold);
            terms.Other1 = KeepAboveCutoff(terms.Other1, rule.CutoffThreshold);
            break;
        case MultipleImportanceHeuristic::Maximum:
            // Equal largest densities split the sample evenly, which keeps the weights summing to one.
            terms.Sampled = terms.Sampled == 1 ? 1.0F : 0.0F;
            terms.Other0 = terms.Other0 == 1 ? 1.0F : 0.0F;
            terms.Other1 = terms.Other1 == 1 ? 1.0F : 0.0F;
            break;
    }
    if (terms.Sampled <= 0)
    {
        return 0;
    }
    return terms.Sampled / (terms.Sampled + terms.Other0 + terms.Other1);
}
} // namespace

MultipleImportanceRule MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic) noexcept
{
    return
    {
        .Heuristic = heuristic,
        .Exponent = MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT,
        .CutoffThreshold = 0,
    };
}

bool IsMultipleImportanceRuleValid(const MultipleImportanceRule& rule) noexcept
{
    switch (rule.Heuristic)
    {
        case MultipleImportanceHeuristic::Balance:
        case MultipleImportanceHeuristic::Maximum:
            return true;
        case MultipleImportanceHeuristic::Power:
            return IsFinite(rule.Exponent) == true && rule.Exponent > 0;
        case MultipleImportanceHeuristic::Cutoff:
            return rule.CutoffThreshold >= 0 && rule.CutoffThreshold <= 1;
    }
    return false;
}

float32 ComputeMultipleImportanceWeight(const MultipleImportanceRule& rule,
                                        float32 sampledDensity,
                                        float32 otherDensity) noexcept
{
    return ComputeWeight(rule, sampledDensity, otherDensity, 0);
}

float32 ComputeMultipleImportanceWeight(const MultipleImportanceRule& rule,
                                        float32 sampledDensity,
                                        float32 otherDensity0,
                                        float32 otherDensity1) noexcept
{
    return ComputeWeight(rule, sampledDensity, otherDensity0, otherDensity1);
}

float32 ComputeMultipleImportancePowerWeight(float32 sampledDensity, float32 otherDensity) noexcept
{
    return ComputeWeight(MakeMultipleImportanceRule(MultipleImportanceHeuristic::Power),
                         sampledDensity,
                         otherDensity,
                         0);
}
} // namespace ludus::foundation::math
