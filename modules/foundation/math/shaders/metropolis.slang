// Generated from metropolis.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU counterpart of metropolis.hpp/metropolis.cpp. Thanks to Sascha Holl,
// Gurprit Singh and Hans-Peter Seidel, "Rao-Blackwellized Markov chain Monte
// Carlo Light Transport", arXiv v1 2026, section 5.4, Algorithm 5.2,
// https://arxiv.org/abs/2605.09117 . Include the accepting proposal in P and
// HoldingWeight; preserve an unfinished tour across dispatch boundaries.
// Holl, Singh and Seidel (2026), sections 6.1/6.3 and Appendix C; see metropolis.cpp.
// Preserve precise arithmetic across compiler targets for compensated summation.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"

// LUSL does not yet express precise. Keep the intermediate rounding of the compensated addition.
void AccumulateMetropolisRadiance(float3 radiance,
                                  float weight,
                                  float4 sum,
                                  float4 compensation,
                                  out float4 outContribution,
                                  out float4 outCombined,
                                  out float4 outCompensation)
{
    precise float4 contribution = float4(radiance * weight, weight);
    precise float4 adjusted = contribution - compensation;
    precise float4 combined = sum + adjusted;
    precise float4 residual = (combined - sum) - adjusted;
    outContribution = contribution;
    outCombined = combined;
    outCompensation = residual;
}
JumpRestoreRates LudusMetropolisZero0()
{
    JumpRestoreRates value;
    value.RestoreProbability = 0.0f;
    value.MeanHoldingTime = 0.0f;
    return value;
}
#line 4 "metropolis.lusl"
bool IsMetropolisFinite(float4 value)
{
    return (IsFiniteBits(value.xyz) == true) && (IsFiniteBits(value.w) == true);
}
#line 14 "metropolis.lusl"
static const uint METROPOLIS_VERSION = 1u;
static const float METROPOLIS_MINIMUM_NORMAL = 1.1754943508222875e-38f;
#line 17 "metropolis.lusl"
struct MetropolisTour
{
    float RejectionProduct;
    float HoldingWeight;
};
struct WeightedRadiance
{
    float4 Sum;
    float4 Compensation;
};
#line 29 "metropolis.lusl"
struct JumpRestoreRates
{
    float RestoreProbability;
    float MeanHoldingTime;
};
bool TryComputeJumpRestoreRates(float target, float restorationScale, out JumpRestoreRates outRates)
{
    outRates = LudusMetropolisZero0();
    if ((((IsFiniteBits(target) == false) || (IsFiniteBits(restorationScale) == false)) || (target < METROPOLIS_MINIMUM_NORMAL)) || (restorationScale < METROPOLIS_MINIMUM_NORMAL))
    {
        return false;
    }
#line 40 "metropolis.lusl"
    if (target >= restorationScale)
    {
        float ratio = restorationScale / target;
        outRates.MeanHoldingTime = 1.0f / (1.0f + ratio);
        outRates.RestoreProbability = ratio * outRates.MeanHoldingTime;
    }
    else
    {
        float ratio = target / restorationScale;
        outRates.RestoreProbability = 1.0f / (1.0f + ratio);
        outRates.MeanHoldingTime = ratio * outRates.RestoreProbability;
    }
    return (outRates.MeanHoldingTime > 0.0f) && (outRates.RestoreProbability > 0.0f);
}
bool TrySampleJumpRestoreHoldingTime(float ticket, float meanHoldingTime, out float outTime)
{
    outTime = 0.0f;
    if ((((((IsFiniteBits(ticket) == false) || (IsFiniteBits(meanHoldingTime) == false)) || (ticket < 0.0f)) || (ticket >= 1.0f)) || (meanHoldingTime <= 0.0f)) || (meanHoldingTime > 1.0f))
    {
        return false;
    }
#line 60 "metropolis.lusl"
    outTime = (-log(1.0f - ticket)) * meanHoldingTime;
    return IsFiniteBits(outTime);
}
#line 64 "metropolis.lusl"
bool TryComputeSymmetricMetropolisAcceptance(float currentTarget, float proposedTarget, out float outAcceptance)
{
    outAcceptance = 0.0f;
    if ((((IsFiniteBits(currentTarget) == false) || (IsFiniteBits(proposedTarget) == false)) || (currentTarget < METROPOLIS_MINIMUM_NORMAL)) || (proposedTarget < METROPOLIS_MINIMUM_NORMAL))
    {
        return false;
    }
#line 70 "metropolis.lusl"
    outAcceptance = (proposedTarget >= currentTarget) ? 1.0f : (proposedTarget / currentTarget);
    return true;
}
#line 74 "metropolis.lusl"
bool TryMutateMetropolisPrimary(float current, float ticket, float radius, bool isLargeStep, out float outSample)
{
    outSample = 0.0f;
    if (((((((((IsFiniteBits(current) == false) || (IsFiniteBits(ticket) == false)) || (IsFiniteBits(radius) == false)) || (current < 0.0f)) || (current >= 1.0f)) || (ticket < 0.0f)) || (ticket >= 1.0f)) || (radius <= 0.0f)) || (radius > 0.5f))
    {
        return false;
    }
#line 83 "metropolis.lusl"
    float offset = ((2.0f * ticket) - 1.0f) * radius;
    if (IsFiniteBits(offset) == false)
    {
#line 85 "metropolis.lusl"
        return false;
    }
#line 86 "metropolis.lusl"
    float wrappedSample = (isLargeStep == true) ? ticket : (current + offset);
    if (wrappedSample < 0.0f)
    {
#line 88 "metropolis.lusl"
        wrappedSample += 1.0f;
    }
#line 89 "metropolis.lusl"
    if (wrappedSample >= 1.0f)
    {
#line 90 "metropolis.lusl"
        wrappedSample -= 1.0f;
    }
#line 91 "metropolis.lusl"
    outSample = wrappedSample;
    return true;
}
#line 95 "metropolis.lusl"
bool TryAdvanceMetropolisTour(float acceptance, inout MetropolisTour inoutTour)
{
    if ((((((((IsFiniteBits(acceptance) == false) || (IsFiniteBits(inoutTour.RejectionProduct) == false)) || (IsFiniteBits(inoutTour.HoldingWeight) == false)) || (acceptance < 0.0f)) || (acceptance > 1.0f)) || (inoutTour.RejectionProduct < 0.0f)) || (inoutTour.RejectionProduct > 1.0f)) || (inoutTour.HoldingWeight < 1.0f))
    {
#line 100 "metropolis.lusl"
        return false;
    }
#line 101 "metropolis.lusl"
    MetropolisTour candidate = inoutTour;
    candidate.RejectionProduct *= 1.0f - acceptance;
    candidate.HoldingWeight += candidate.RejectionProduct;
    if (IsFiniteBits(candidate.HoldingWeight) == false)
    {
#line 105 "metropolis.lusl"
        return false;
    }
#line 106 "metropolis.lusl"
    inoutTour = candidate;
    return true;
}
#line 117 "metropolis.lusl"
bool TryAddWeightedRadiance(float3 radiance, float weight, inout WeightedRadiance inoutAccumulation)
{
    if (((((((IsFiniteBits(radiance) == false) || (IsFiniteBits(weight) == false)) || (any(radiance < float3(0.0f)) == true)) || (weight < 0.0f)) || (IsMetropolisFinite(inoutAccumulation.Sum) == false)) || (IsMetropolisFinite(inoutAccumulation.Compensation) == false)) || (any(inoutAccumulation.Sum < float4(0.0f)) == true))
    {
#line 122 "metropolis.lusl"
        return false;
    }
#line 123 "metropolis.lusl"
    if (weight == 0.0f)
    {
#line 124 "metropolis.lusl"
        return true;
    }
#line 125 "metropolis.lusl"
    float4 contribution;
    float4 combined;
    float4 compensation;
    AccumulateMetropolisRadiance(radiance, weight, inoutAccumulation.Sum, inoutAccumulation.Compensation, contribution, combined, compensation);
#line 130 "metropolis.lusl"
    if ((((IsMetropolisFinite(contribution) == false) || (IsMetropolisFinite(combined) == false)) || (IsMetropolisFinite(compensation) == false)) || (any(combined < float4(0.0f)) == true))
    {
        return false;
    }
#line 133 "metropolis.lusl"
    inoutAccumulation.Sum = combined;
    inoutAccumulation.Compensation = compensation;
    return true;
}
#line 138 "metropolis.lusl"
bool TryResolveWeightedRadiance(WeightedRadiance accumulation, out float3 outRadiance)
{
    outRadiance = float3(0.0f);
    if ((((IsMetropolisFinite(accumulation.Sum) == false) || (IsMetropolisFinite(accumulation.Compensation) == false)) || (any(accumulation.Sum < float4(0.0f)) == true)) || ((accumulation.Sum.w == 0.0f) && (any(accumulation.Sum.xyz != float3(0.0f)) == true)))
    {
        return false;
    }
#line 144 "metropolis.lusl"
    float3 result = (accumulation.Sum.w > 0.0f) ? (accumulation.Sum.xyz / accumulation.Sum.w) : float3(0.0f);
    if (IsFiniteBits(result) == false)
    {
#line 146 "metropolis.lusl"
        return false;
    }
#line 147 "metropolis.lusl"
    outRadiance = result;
    return true;
}
// clang-format on
