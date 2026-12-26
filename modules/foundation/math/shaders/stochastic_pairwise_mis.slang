// Generated from stochastic_pairwise_mis.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Trevor Hedstrom, Markus Kettunen, Daqi Lin, Chris Wyman and Tzu-Mao Li,
// "Stochastic Pairwise MIS for Unbiased Large-Kernel Reuse in Real-Time",
// Computer Graphics Forum 45(2), 2026, equations 10/11/14/15/18/19 and section 4.3:
// https://doi.org/10.1111/cgf.70391
// Independently implemented scalar arithmetic, with caller-owned samples, shifts,
// probability distributions and storage. See docs/architecture/randomness.md.
// Bit classification remains valid with Metal finite/fast-math compilation.
// Every Try function mirrors stochastic_pairwise_mis.hpp. False preserves outputs;
// true writes the finite nonnegative result. All arithmetic is FP32; backend
// division, rounding and subnormal flushing can differ from the CPU implementation.
#line 11 "stochastic_pairwise_mis.lusl"
static const uint STOCHASTIC_PAIRWISE_MIS_VERSION = 1u;
static const uint PAIRWISE_FLOAT_EXPONENT_MASK = 2139095040u;
#line 14 "stochastic_pairwise_mis.lusl"
bool IsPairwiseFinite(float value)
{
    return (asuint(value) & PAIRWISE_FLOAT_EXPONENT_MASK) != PAIRWISE_FLOAT_EXPONENT_MASK;
}
bool ArePairwiseInputsValid(float neighborConfidence, float confidenceSum, float canonicalConfidence, float sourceTarget, float destinationTarget)
{
#line 24 "stochastic_pairwise_mis.lusl"
    return (((((((((IsPairwiseFinite(neighborConfidence) == true) && (IsPairwiseFinite(confidenceSum) == true)) && (IsPairwiseFinite(canonicalConfidence) == true)) && (IsPairwiseFinite(sourceTarget) == true)) && (IsPairwiseFinite(destinationTarget) == true)) && (neighborConfidence >= 0.0f)) && (neighborConfidence <= confidenceSum)) && (canonicalConfidence > 0.0f)) && (sourceTarget >= 0.0f)) && (destinationTarget >= 0.0f);
}
#line 39 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseConfidenceScale(uint drawCount, uint neighborCount, inout float inoutScale)
{
    if (drawCount == 0u)
    {
        return false;
    }
    float value = (neighborCount == 0u) ? 0.0f : min(float(drawCount) / float(neighborCount), 1.0f);
    inoutScale = value;
    return true;
}
#line 55 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseCanonicalBase(float confidenceSum, float canonicalConfidence, inout float inoutWeight)
{
    if (ArePairwiseInputsValid(0.0f, confidenceSum, canonicalConfidence, 0.0f, 0.0f) == false)
    {
        return false;
    }
    float scale = max(confidenceSum, canonicalConfidence);
    float value = (canonicalConfidence / scale) / ((confidenceSum / scale) + (canonicalConfidence / scale));
    inoutWeight = value;
    return true;
}
#line 77 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseNeighborMis(float neighborConfidence, float confidenceSum, float canonicalConfidence, float sourceTargetInDestinationMeasure, float destinationTarget, inout float inoutWeight)
{
#line 84 "stochastic_pairwise_mis.lusl"
    if (ArePairwiseInputsValid(neighborConfidence, confidenceSum, canonicalConfidence, sourceTargetInDestinationMeasure, destinationTarget) == false)
    {
#line 90 "stochastic_pairwise_mis.lusl"
        return false;
    }
    float value = 0.0f;
    float targetScale = max(sourceTargetInDestinationMeasure, destinationTarget);
    if ((neighborConfidence > 0.0f) && (targetScale > 0.0f))
    {
        float confidenceScale = max(confidenceSum, canonicalConfidence);
        float source = sourceTargetInDestinationMeasure / targetScale;
        float destination = destinationTarget / targetScale;
        float sum = confidenceSum / confidenceScale;
        float canonical = canonicalConfidence / confidenceScale;
        float neighbor = neighborConfidence / confidenceScale;
        float denominator = (sum * source) + (canonical * destination);
        if (denominator > 0.0f)
        {
            value = (sum / (sum + canonical)) * ((neighbor * source) / denominator);
        }
    }
    inoutWeight = value;
    return true;
}
#line 119 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseCanonicalTerm(float neighborConfidence, float confidenceSum, float canonicalConfidence, float sourceTargetInDestinationMeasure, float destinationTarget, inout float inoutWeight)
{
#line 126 "stochastic_pairwise_mis.lusl"
    if (ArePairwiseInputsValid(neighborConfidence, confidenceSum, canonicalConfidence, sourceTargetInDestinationMeasure, destinationTarget) == false)
    {
#line 132 "stochastic_pairwise_mis.lusl"
        return false;
    }
    float value = 0.0f;
    float targetScale = max(sourceTargetInDestinationMeasure, destinationTarget);
    if ((neighborConfidence > 0.0f) && (targetScale > 0.0f))
    {
        float confidenceScale = max(confidenceSum, canonicalConfidence);
        float source = sourceTargetInDestinationMeasure / targetScale;
        float destination = destinationTarget / targetScale;
        float sum = confidenceSum / confidenceScale;
        float canonical = canonicalConfidence / confidenceScale;
        float neighbor = neighborConfidence / confidenceScale;
        float denominator = (sum * source) + (canonical * destination);
        if (denominator > 0.0f)
        {
            value = (neighbor / (sum + canonical)) * ((canonical * destination) / denominator);
        }
    }
    inoutWeight = value;
    return true;
}
#line 162 "stochastic_pairwise_mis.lusl"
bool TryComputeStochasticMisWeight(float misWeight, float selectionPmf, uint drawCount, inout float inoutWeight)
{
    if ((IsPairwiseFinite(misWeight) == false) || (IsPairwiseFinite(selectionPmf) == false))
    {
        return false;
    }
    if ((((misWeight < 0.0f) || (selectionPmf <= 0.0f)) || (selectionPmf > 1.0f)) || (drawCount == 0u))
    {
        return false;
    }
    float value = (misWeight / float(drawCount)) / selectionPmf;
    if (IsPairwiseFinite(value) == false)
    {
        return false;
    }
    inoutWeight = value;
    return true;
}
#line 187 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseShiftedTarget(float sourceTarget, float forwardJacobian, inout float inoutTarget)
{
    if ((IsPairwiseFinite(sourceTarget) == false) || (IsPairwiseFinite(forwardJacobian) == false))
    {
        return false;
    }
    if ((sourceTarget < 0.0f) || (forwardJacobian < 0.0f))
    {
        return false;
    }
    float value = (forwardJacobian == 0.0f) ? 0.0f : (sourceTarget / forwardJacobian);
    if (IsPairwiseFinite(value) == false)
    {
        return false;
    }
    inoutTarget = value;
    return true;
}
#line 213 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseResamplingWeight(float misWeight, float destinationTarget, float sourceContributionWeight, float forwardJacobian, inout float inoutWeight)
{
#line 219 "stochastic_pairwise_mis.lusl"
    if ((((IsPairwiseFinite(misWeight) == false) || (IsPairwiseFinite(destinationTarget) == false)) || (IsPairwiseFinite(sourceContributionWeight) == false)) || (IsPairwiseFinite(forwardJacobian) == false))
    {
#line 222 "stochastic_pairwise_mis.lusl"
        return false;
    }
    if ((((misWeight < 0.0f) || (destinationTarget < 0.0f)) || (sourceContributionWeight < 0.0f)) || (forwardJacobian < 0.0f))
    {
        return false;
    }
    float value = ((misWeight * destinationTarget) * sourceContributionWeight) * forwardJacobian;
    if (IsPairwiseFinite(value) == false)
    {
        return false;
    }
    inoutWeight = value;
    return true;
}
#line 244 "stochastic_pairwise_mis.lusl"
bool TryComputePairwiseContributionWeight(float weightSum, float selectedTarget, inout float inoutWeight)
{
    if (IsPairwiseFinite(weightSum) == false)
    {
        return false;
    }
    if (weightSum < 0.0f)
    {
        return false;
    }
    float value = 0.0f;
    if (weightSum > 0.0f)
    {
        if (IsPairwiseFinite(selectedTarget) == false)
        {
            return false;
        }
        if (selectedTarget <= 0.0f)
        {
            return false;
        }
        value = weightSum / selectedTarget;
        if (IsPairwiseFinite(value) == false)
        {
            return false;
        }
    }
    inoutWeight = value;
    return true;
}
// clang-format on
