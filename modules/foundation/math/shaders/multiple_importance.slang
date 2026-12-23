// Generated from multiple_importance.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Multiple importance sampling (MIS) weights: a port of FoundationMath's
// ludus/foundation/math/multiple_importance.hpp with the same heuristics, input contracts and
// arithmetic order. tests/sdk_consumer/random_parity_corpus.h compares it with the CPU reference.
// Thanks to Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling Techniques for Monte
// Carlo Rendering", SIGGRAPH 1995, pp. 419-428, https://doi.org/10.1145/218380.218498 , section 4,
// for the balance, power, cutoff and maximum heuristics, and Eric Veach's dissertation, Stanford
// University 1997, section 9.2.4, for their form with any number of strategies.
// Metal compiles render stages with fast math and GPUs may flush subnormals, so densities are
// classified on their bits, never through isfinite or NaN compares.
#line 14 "multiple_importance.lusl"
static const uint MULTIPLE_IMPORTANCE_VERSION = 1u;
#line 16 "multiple_importance.lusl"
static const float MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT = 2.0f;
static const uint MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK = 2139095040u;
#line 21 "multiple_importance.lusl"
enum class MultipleImportanceHeuristic : uint
{
    Balance = 0u,
    Power = 1u,
    Cutoff = 2u,
    Maximum = 3u,
};
#line 30 "multiple_importance.lusl"
struct MultipleImportanceRule
{
    MultipleImportanceHeuristic Heuristic;
    float Exponent;
    float CutoffThreshold;
};
#line 38 "multiple_importance.lusl"
MultipleImportanceRule MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic)
{
    MultipleImportanceRule rule;
    rule.Heuristic = heuristic;
    rule.Exponent = MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT;
    rule.CutoffThreshold = 0.0f;
    return rule;
}
#line 48 "multiple_importance.lusl"
MultipleImportanceRule MakeMultipleImportanceRule(MultipleImportanceHeuristic heuristic, float exponent, float cutoffThreshold)
{
#line 51 "multiple_importance.lusl"
    MultipleImportanceRule rule;
    rule.Heuristic = heuristic;
    rule.Exponent = exponent;
    rule.CutoffThreshold = cutoffThreshold;
    return rule;
}
#line 58 "multiple_importance.lusl"
bool IsMultipleImportanceFinite(float value)
{
    return (asuint(value) & MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK) != MULTIPLE_IMPORTANCE_FLOAT_EXPONENT_MASK;
}
#line 65 "multiple_importance.lusl"
bool IsMultipleImportanceRuleValid(MultipleImportanceRule rule)
{
    switch (rule.Heuristic)
    {
    case MultipleImportanceHeuristic::Balance:
        {
#line 70 "multiple_importance.lusl"
            return true;
        }
#line 71 "multiple_importance.lusl"
    case MultipleImportanceHeuristic::Maximum:
        {
#line 72 "multiple_importance.lusl"
            return true;
        }
#line 73 "multiple_importance.lusl"
    case MultipleImportanceHeuristic::Power:
        {
#line 74 "multiple_importance.lusl"
            return (IsMultipleImportanceFinite(rule.Exponent) == true) && (rule.Exponent > 0.0f);
        }
#line 75 "multiple_importance.lusl"
    case MultipleImportanceHeuristic::Cutoff:
        {
#line 76 "multiple_importance.lusl"
            return (rule.CutoffThreshold >= 0.0f) && (rule.CutoffThreshold <= 1.0f);
        }
#line 77 "multiple_importance.lusl"
    default:
        {
#line 78 "multiple_importance.lusl"
            return false;
        }
    }
}
float RaiseMultipleImportanceTerm(float value, float exponent)
{
#line 86 "multiple_importance.lusl"
    if (value <= 0.0f)
    {
#line 87 "multiple_importance.lusl"
        return 0.0f;
    }
#line 88 "multiple_importance.lusl"
    if (exponent == MULTIPLE_IMPORTANCE_DEFAULT_POWER_EXPONENT)
    {
#line 89 "multiple_importance.lusl"
        return value * value;
    }
#line 90 "multiple_importance.lusl"
    return pow(value, exponent);
}
#line 93 "multiple_importance.lusl"
float KeepMultipleImportanceAboveCutoff(float value, float threshold)
{
    return (value < threshold) ? 0.0f : value;
}
#line 104 "multiple_importance.lusl"
float ComputeMultipleImportanceWeight(MultipleImportanceRule rule, float sampledDensity, float otherDensity0, float otherDensity1)
{
#line 109 "multiple_importance.lusl"
    if (((((IsMultipleImportanceRuleValid(rule) == false) || (IsMultipleImportanceFinite(sampledDensity) == false)) || (sampledDensity <= 0.0f)) || (IsMultipleImportanceFinite(otherDensity0) == false)) || (IsMultipleImportanceFinite(otherDensity1) == false))
    {
#line 112 "multiple_importance.lusl"
        return 0.0f;
    }
#line 113 "multiple_importance.lusl"
    float other0Density = max(otherDensity0, 0.0f);
    float other1Density = max(otherDensity1, 0.0f);
#line 116 "multiple_importance.lusl"
    float largestDensity = max(sampledDensity, max(other0Density, other1Density));
    float sampled = sampledDensity / largestDensity;
    float other0 = other0Density / largestDensity;
    float other1 = other1Density / largestDensity;
    switch (rule.Heuristic)
    {
    case MultipleImportanceHeuristic::Power:
        {
#line 123 "multiple_importance.lusl"
            sampled = RaiseMultipleImportanceTerm(sampled, rule.Exponent);
            other0 = RaiseMultipleImportanceTerm(other0, rule.Exponent);
            other1 = RaiseMultipleImportanceTerm(other1, rule.Exponent);
            break;
        }
#line 127 "multiple_importance.lusl"
    case MultipleImportanceHeuristic::Cutoff:
        {
            sampled = KeepMultipleImportanceAboveCutoff(sampled, rule.CutoffThreshold);
            other0 = KeepMultipleImportanceAboveCutoff(other0, rule.CutoffThreshold);
            other1 = KeepMultipleImportanceAboveCutoff(other1, rule.CutoffThreshold);
            break;
        }
#line 133 "multiple_importance.lusl"
    case MultipleImportanceHeuristic::Maximum:
        {
            sampled = (sampled == 1.0f) ? 1.0f : 0.0f;
            other0 = (other0 == 1.0f) ? 1.0f : 0.0f;
            other1 = (other1 == 1.0f) ? 1.0f : 0.0f;
            break;
        }
#line 139 "multiple_importance.lusl"
    default:
        {
#line 140 "multiple_importance.lusl"
            break;
        }
    }
#line 142 "multiple_importance.lusl"
    if (sampled <= 0.0f)
    {
#line 143 "multiple_importance.lusl"
        return 0.0f;
    }
#line 144 "multiple_importance.lusl"
    return sampled / ((sampled + other0) + other1);
}
#line 150 "multiple_importance.lusl"
float ComputeMultipleImportanceWeight(MultipleImportanceRule rule, float sampledDensity, float otherDensity)
{
    return ComputeMultipleImportanceWeight(rule, sampledDensity, otherDensity, 0.0f);
}
#line 157 "multiple_importance.lusl"
float ComputeMultipleImportancePowerWeight(float sampledDensity, float otherDensity)
{
    return ComputeMultipleImportanceWeight(MakeMultipleImportanceRule(MultipleImportanceHeuristic::Power), sampledDensity, otherDensity);
}
// clang-format on
