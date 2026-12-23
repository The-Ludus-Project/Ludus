// Generated from weighted_reservoir.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Sequential weighted reservoir v1 for kernels: a port of FoundationMath's
// ludus/foundation/math/weighted_reservoir.hpp with the same selections, status
// classes and weight sums. docs/architecture/randomness.md#sequential-weighted-reservoir
// owns the contract; tests/sdk_consumer/random_parity_corpus.h compares this code
// with the CPU reference on every GPU backend.
// With thanks to Chris Wyman, "Weighted Reservoir Sampling: Randomly Sampling
// Streams", Ray Tracing Gems II, chapter 22, printed pages 345-349 (2021), for the
// single-sample, with-replacement streaming update; no chapter code is copied.
// Metal compiles with fast math and GPUs may flush subnormals, so weights and
// tickets are classified on their bits, never through isfinite or NaN compares.
// Bits of WEIGHTED_RESERVOIR_MINIMUM_WEIGHT, 2^-102: smaller weights count as zero,
// so ticket * sum never loses precision near an accepted weight.
// IEEE binary32 fields, as named in the CPU implementation.
// CPU WeightedReservoir; MakeWeightedReservoir() is the empty state. Treat the
// fields as read-only and update them only through TryAddReservoirCandidate.
// Empty exactly while the weight sum is zero; a zero total contributes zero.
// Strictly negative: -0 is zero, not negative.
// +-0 and every subnormal count as zero.
// CPU TryAddReservoirCandidate: streams the candidate at position
// CandidateCount, adds its weight and selects it when ticket * sum < weight.
// Returns false, leaving the reservoir unchanged and outIsSelected false, for a
// nonfinite, negative or (ticket) out-of-[0,1) input, a weight-sum overflow or
// a full candidate count; callers must branch on the result. The CPU status code
// distinguishes those failures.
// CPU TryComputeReservoirContributionWeight: W = WeightSum / (CandidateCount *
// selectedTarget). An empty reservoir yields true with outWeight zero. Returns
// false, with outWeight zero, for a nonfinite, nonpositive or subnormal target
// or a nonfinite result. The division follows the backend's FP32 division
// accuracy, which may differ from the CPU's correctly rounded quotient.
#line 13 "weighted_reservoir.lusl"
static const uint WEIGHTED_RESERVOIR_SELECTION_VERSION = 1u;
#line 16 "weighted_reservoir.lusl"
static const uint WEIGHTED_RESERVOIR_MINIMUM_WEIGHT_BITS = 209715200u;
#line 18 "weighted_reservoir.lusl"
static const uint RESERVOIR_FLOAT_SIGN_BIT = 2147483648u;
static const uint RESERVOIR_FLOAT_MAGNITUDE_BITS = 2147483647u;
static const uint RESERVOIR_FLOAT_EXPONENT_BITS = 2139095040u;
static const uint RESERVOIR_FLOAT_SMALLEST_NORMAL_BITS = 8388608u;
static const uint RESERVOIR_FLOAT_ONE_BITS = 1065353216u;
static const uint RESERVOIR_MAX_CANDIDATE_COUNT = 4294967295u;
#line 27 "weighted_reservoir.lusl"
struct WeightedReservoir
{
    float WeightSum;
    uint CandidateCount;
    uint SelectedIndex;
};
#line 34 "weighted_reservoir.lusl"
WeightedReservoir MakeWeightedReservoir()
{
    WeightedReservoir reservoir;
    reservoir.WeightSum = 0.0f;
    reservoir.CandidateCount = 0u;
    reservoir.SelectedIndex = 0u;
    return reservoir;
}
#line 44 "weighted_reservoir.lusl"
bool HasReservoirSelection(WeightedReservoir reservoir)
{
    return reservoir.WeightSum > 0.0f;
}
#line 49 "weighted_reservoir.lusl"
bool IsReservoirFiniteBits(uint bits)
{
    return (bits & RESERVOIR_FLOAT_EXPONENT_BITS) != RESERVOIR_FLOAT_EXPONENT_BITS;
}
#line 55 "weighted_reservoir.lusl"
bool IsReservoirNegativeBits(uint bits)
{
    return ((bits & RESERVOIR_FLOAT_SIGN_BIT) != 0u) && ((bits & RESERVOIR_FLOAT_MAGNITUDE_BITS) != 0u);
}
#line 61 "weighted_reservoir.lusl"
bool IsReservoirZeroOrSubnormalBits(uint bits)
{
    return (bits & RESERVOIR_FLOAT_MAGNITUDE_BITS) < RESERVOIR_FLOAT_SMALLEST_NORMAL_BITS;
}
#line 66 "weighted_reservoir.lusl"
bool IsReservoirBelowMinimumWeightBits(uint bits)
{
    return (bits & RESERVOIR_FLOAT_MAGNITUDE_BITS) < WEIGHTED_RESERVOIR_MINIMUM_WEIGHT_BITS;
}
#line 77 "weighted_reservoir.lusl"
bool TryAddReservoirCandidate(inout WeightedReservoir inoutReservoir, float weight, float ticket, out bool outIsSelected)
{
#line 82 "weighted_reservoir.lusl"
    outIsSelected = false;
    uint weightBits = asuint(weight);
    uint ticketBits = asuint(ticket);
    if ((IsReservoirFiniteBits(weightBits) == false) || (IsReservoirFiniteBits(ticketBits) == false))
    {
#line 86 "weighted_reservoir.lusl"
        return false;
    }
#line 87 "weighted_reservoir.lusl"
    if (((IsReservoirNegativeBits(weightBits) == true) || (IsReservoirNegativeBits(ticketBits) == true)) || ((ticketBits & RESERVOIR_FLOAT_MAGNITUDE_BITS) >= RESERVOIR_FLOAT_ONE_BITS))
    {
        return false;
    }
#line 90 "weighted_reservoir.lusl"
    if (inoutReservoir.CandidateCount == RESERVOIR_MAX_CANDIDATE_COUNT)
    {
#line 91 "weighted_reservoir.lusl"
        return false;
    }
#line 92 "weighted_reservoir.lusl"
    float acceptedWeight = (IsReservoirBelowMinimumWeightBits(weightBits) == true) ? 0.0f : weight;
    float acceptedTicket = (IsReservoirZeroOrSubnormalBits(ticketBits) == true) ? 0.0f : ticket;
    float weightSum = inoutReservoir.WeightSum + acceptedWeight;
    if (IsReservoirFiniteBits(asuint(weightSum)) == false)
    {
#line 96 "weighted_reservoir.lusl"
        return false;
    }
#line 97 "weighted_reservoir.lusl"
    bool isAccepted = (acceptedTicket * weightSum) < acceptedWeight;
    if (isAccepted == true)
    {
#line 99 "weighted_reservoir.lusl"
        inoutReservoir.SelectedIndex = inoutReservoir.CandidateCount;
    }
#line 100 "weighted_reservoir.lusl"
    inoutReservoir.WeightSum = weightSum;
    inoutReservoir.CandidateCount += 1u;
    outIsSelected = isAccepted;
    return true;
}
#line 111 "weighted_reservoir.lusl"
bool TryComputeReservoirContributionWeight(WeightedReservoir reservoir, float selectedTarget, out float outWeight)
{
    outWeight = 0.0f;
    if (HasReservoirSelection(reservoir) == false)
    {
#line 115 "weighted_reservoir.lusl"
        return true;
    }
#line 116 "weighted_reservoir.lusl"
    uint targetBits = asuint(selectedTarget);
    if (((IsReservoirFiniteBits(targetBits) == false) || (IsReservoirNegativeBits(targetBits) == true)) || (IsReservoirZeroOrSubnormalBits(targetBits) == true))
    {
        return false;
    }
#line 120 "weighted_reservoir.lusl"
    float denominator = float(reservoir.CandidateCount) * selectedTarget;
    if (IsReservoirFiniteBits(asuint(denominator)) == false)
    {
#line 122 "weighted_reservoir.lusl"
        return false;
    }
#line 123 "weighted_reservoir.lusl"
    float normalizedWeight = reservoir.WeightSum / denominator;
    uint weightBits = asuint(normalizedWeight);
    if (IsReservoirFiniteBits(weightBits) == false)
    {
#line 126 "weighted_reservoir.lusl"
        return false;
    }
#line 127 "weighted_reservoir.lusl"
    outWeight = (IsReservoirZeroOrSubnormalBits(weightBits) == true) ? 0.0f : normalizedWeight;
    return true;
}
// clang-format on
