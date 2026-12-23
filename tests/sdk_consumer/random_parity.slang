#include "complex.slang"
#include "double_float.slang"
#include "math.slang"
#include "multiple_importance.slang"
#include "random_parity_layout.h"
#include "raster_bindings.slang"
#include "ray_triangle.slang"
#include "stochastic_pairwise_mis.slang"
#include "wave_polarization.slang"
#include "weighted_reservoir.slang"

// Test-only kernel for the native renderer test (gpu_random_tests.cpp) and the
// WebGPU browser fixture (random_parity.cpp): evaluates FoundationMath's shader
// addressed-random and weighted-reservoir ports for host-supplied cases so the
// host can compare every word with the CPU reference. random_parity_layout.h owns the case ABI and
// random_parity_corpus.h the cases.

LUDUS_SHADER_BINDING(0) StructuredBuffer<uint4> Cases;
LUDUS_SHADER_BINDING(1) RWStructuredBuffer<uint4> Results;

// Rejects every attempt in the budget and would accept one extra attempt, so an
// off-by-one loop reports success instead of exhaustion.
struct ExhaustingAttemptSource : IRandomAttemptSource
{
    uint Draw(uint attempt)
    {
        return attempt >= RANDOM_ATTEMPT_COUNT ? 1 : 0;
    }
};

// Accepts only the final attempt of the budget.
struct LastAttemptSource : IRandomAttemptSource
{
    uint Draw(uint attempt)
    {
        return attempt == RANDOM_ATTEMPT_COUNT - 1 ? 1 : 0;
    }
};

struct ConstantAttemptSource : IRandomAttemptSource
{
    uint Value;
    uint Draw(uint attempt)
    {
        return Value;
    }
};

uint4 BoundedResult(bool isSampled, uint value)
{
    return uint4(value, isSampled ? LUDUS_RANDOM_PARITY_IS_SAMPLED : 0, 0, 0);
}

// Streams the candidate cases that follow a reservoir case, stopping at the
// first rejected candidate, as the CPU corpus builder does.
uint4 EvaluateReservoir(uint index, uint candidateCount, float selectedTarget)
{
    WeightedReservoir reservoir = MakeWeightedReservoir();
    uint flags = 0;
    uint count = min(candidateCount, LUDUS_RANDOM_PARITY_MAX_RESERVOIR_CANDIDATES);
    for (uint i = 0; i < count; ++i)
    {
        uint4 candidate = Cases[(index + 1 + i) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE + 1];
        bool isSelected;
        if (TryAddReservoirCandidate(reservoir, asfloat(candidate.x), asfloat(candidate.y), isSelected) == false)
        {
            flags |= LUDUS_RANDOM_PARITY_RESERVOIR_IS_REJECTED;
            break;
        }
        if (isSelected == true)
            flags |= 1u << (LUDUS_RANDOM_PARITY_RESERVOIR_SELECTED_SHIFT + i);
    }
    flags |= reservoir.CandidateCount;
    if (HasReservoirSelection(reservoir) == true)
        flags |= LUDUS_RANDOM_PARITY_RESERVOIR_HAS_SELECTION;
    float contribution = 0;
    if ((flags & LUDUS_RANDOM_PARITY_RESERVOIR_IS_REJECTED) == 0 &&
        TryComputeReservoirContributionWeight(reservoir, selectedTarget, contribution) == true)
        flags |= LUDUS_RANDOM_PARITY_RESERVOIR_HAS_CONTRIBUTION;
    return uint4(reservoir.SelectedIndex, asuint(reservoir.WeightSum), asuint(contribution), flags);
}

uint4 EvaluateCase(uint index, uint4 header, uint4 operand)
{
    uint2 key = header.yz;
    uint bound = header.w;
    uint value;
    switch (header.x)
    {
        case LUDUS_RANDOM_PARITY_CASE_PAIRWISE_MIS: {
            float neighbor = -1;
            float canonical = -1;
            float base = -1;
            uint flags = 0;
            if (TryComputePairwiseNeighborMis(asfloat(header.y),
                                              asfloat(header.z),
                                              asfloat(header.w),
                                              asfloat(operand.x),
                                              asfloat(operand.y),
                                              neighbor) == true)
                flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
            if (TryComputePairwiseCanonicalTerm(asfloat(header.y),
                                                asfloat(header.z),
                                                asfloat(header.w),
                                                asfloat(operand.x),
                                                asfloat(operand.y),
                                                canonical) == true)
                flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
            if (TryComputePairwiseCanonicalBase(asfloat(header.z), asfloat(header.w), base) == true)
                flags |= LUDUS_PAIRWISE_PARITY_THIRD_SUCCESS;
            return uint4(asuint(neighbor), asuint(canonical), asuint(base), flags);
        }
        case LUDUS_RANDOM_PARITY_CASE_PAIRWISE_WEIGHT: {
            float corrected = -1;
            float weight = -1;
            float contribution = -1;
            uint flags = 0;
            if (TryComputeStochasticMisWeight(asfloat(header.y), asfloat(header.z), operand.z, corrected) == true)
                flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
            if (TryComputePairwiseResamplingWeight(asfloat(header.y),
                                                   asfloat(operand.x),
                                                   asfloat(operand.y),
                                                   asfloat(header.w),
                                                   weight) == true)
                flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
            if (TryComputePairwiseContributionWeight(asfloat(operand.x), asfloat(operand.w), contribution) == true)
                flags |= LUDUS_PAIRWISE_PARITY_THIRD_SUCCESS;
            return uint4(asuint(corrected), asuint(weight), asuint(contribution), flags);
        }
        case LUDUS_RANDOM_PARITY_CASE_PAIRWISE_SHIFT: {
            float target = -1;
            float scale = -1;
            uint flags = 0;
            if (TryComputePairwiseShiftedTarget(asfloat(operand.x), asfloat(operand.y), target) == true)
                flags |= LUDUS_PAIRWISE_PARITY_FIRST_SUCCESS;
            if (TryComputePairwiseConfidenceScale(header.z, header.w, scale) == true)
                flags |= LUDUS_PAIRWISE_PARITY_SECOND_SUCCESS;
            return uint4(asuint(target), asuint(scale), STOCHASTIC_PAIRWISE_MIS_VERSION, flags);
        }
        case LUDUS_RANDOM_PARITY_CASE_MULTIPLE_IMPORTANCE: {
            MultipleImportanceRule rule = MakeMultipleImportanceRule(MultipleImportanceHeuristic(operand.x),
                                                                     asfloat(operand.y),
                                                                     asfloat(operand.z));
            float pair = ComputeMultipleImportanceWeight(rule, asfloat(header.y), asfloat(header.z));
            float triple =
                ComputeMultipleImportanceWeight(rule, asfloat(header.y), asfloat(header.z), asfloat(header.w));
            return uint4(asuint(pair),
                         asuint(triple),
                         MULTIPLE_IMPORTANCE_VERSION,
                         IsMultipleImportanceRuleValid(rule) == true ? 1 : 0);
        }

        case LUDUS_RANDOM_PARITY_CASE_COMPLEX_SUM: {
            Complex32 first = MakeComplex32(asfloat(operand.x), asfloat(operand.y));
            Complex32 second = MakeComplex32(asfloat(operand.z), asfloat(operand.w));
            Complex32 left = AddComplex32(first, second);
            Complex32 right = SubtractComplex32(first, second);
            return asuint(float4(left.Real, left.Imaginary, right.Real, right.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_COMPLEX_PRODUCT: {
            Complex32 first = MakeComplex32(asfloat(operand.x), asfloat(operand.y));
            Complex32 second = MakeComplex32(asfloat(operand.z), asfloat(operand.w));
            Complex32 left = MultiplyComplex32(first, second);
            Complex32 right = DivideComplex32(first, second);
            return asuint(float4(left.Real, left.Imaginary, right.Real, right.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_COMPLEX_POLAR: {
            Complex32 first = MakeComplex32(asfloat(operand.x), asfloat(operand.y));
            Complex32 second = MakeComplex32(asfloat(operand.z), asfloat(operand.w));
            Complex32 left = MakeComplexPolar32(second.Real, first.Imaginary);
            Complex32 right = MakeComplex32(ComputeComplexMagnitude32(first), ComputeComplexPhase32(first));
            return asuint(float4(left.Real, left.Imaginary, right.Real, right.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_COMPLEX_FUNCTIONS: {
            Complex32 first = MakeComplex32(asfloat(operand.x), asfloat(operand.y));
            Complex32 left = ComputeComplexExponential32(first);
            Complex32 right = ComputeComplexSquareRoot32(first);
            return asuint(float4(left.Real, left.Imaginary, right.Real, right.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_COMPLEX_SCALE: {
            Complex32 first = MakeComplex32(asfloat(operand.x), asfloat(operand.y));
            Complex32 second = MakeComplex32(asfloat(operand.z), asfloat(operand.w));
            Complex32 left = ScaleComplex32(first, second.Real);
            Complex32 right =
                MakeComplex32(ComputeComplexSquaredMagnitude32(first), ConjugateComplex32(first).Imaginary);
            return asuint(float4(left.Real, left.Imaginary, right.Real, right.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_WAVE_TRANSMISSION: {
            float cosine = asfloat(header.y);
            float2 eta = asfloat(operand.xy);
            float2 transmittedCosine = ComputeWaveTransmittedCosine(cosine, eta);
            return asuint(float4(transmittedCosine, ComputeWaveReducedTransmittances(cosine, eta)));
        }
        case LUDUS_RANDOM_PARITY_CASE_WAVE_FRESNEL:
            return asuint(ComputeWaveFresnelCoefficients(asfloat(header.y), asfloat(operand.xy)));
        case LUDUS_RANDOM_PARITY_CASE_WAVE_CONDUCTOR:
            return asuint(MakeWaveConductorMueller(asfloat(header.y), asfloat(operand.xy)));
        case LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_ADD_SUB: {
            DoubleFloat first = MakeDoubleFloat(asfloat(operand.x), asfloat(operand.y));
            DoubleFloat second = MakeDoubleFloat(asfloat(operand.z), asfloat(operand.w));
            DoubleFloat sum = AddDoubleFloat(first, second);
            DoubleFloat difference = SubtractDoubleFloat(first, second);
            return asuint(float4(sum.High, sum.Low, difference.High, difference.Low));
        }
        case LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_MUL_DIV: {
            DoubleFloat first = MakeDoubleFloat(asfloat(operand.x), asfloat(operand.y));
            DoubleFloat second = MakeDoubleFloat(asfloat(operand.z), asfloat(operand.w));
            DoubleFloat product = MultiplyDoubleFloat(first, second);
            DoubleFloat quotient = DivideDoubleFloat(first, second);
            return asuint(float4(product.High, product.Low, quotient.High, quotient.Low));
        }
        case LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_SQRT_COMPARE: {
            DoubleFloat first = MakeDoubleFloat(asfloat(operand.x), asfloat(operand.y));
            DoubleFloat second = MakeDoubleFloat(asfloat(operand.z), asfloat(operand.w));
            DoubleFloat root = ComputeDoubleFloatSquareRoot(ComputeDoubleFloatAbs(first));
            uint compared = uint(CompareDoubleFloat(first, second));
            DoubleFloat magnitude = ComputeDoubleFloatAbs(second);
            return uint4(asuint(root.High), asuint(root.Low), compared, asuint(magnitude.High));
        }
        case LUDUS_RANDOM_PARITY_CASE_DOUBLE_FLOAT_PHASE: {
            DoubleFloat distance = ComputeDoubleFloatDistance(asfloat(operand.xyz), asfloat(header.yzw));
            DoubleFloat fractional = ComputeDoubleFloatFractionalCycles(distance, MakeDoubleFloat(asfloat(operand.w)));
            Complex32 phase = EvaluateDoubleFloatPhase(NegateDoubleFloat(fractional));
            return asuint(float4(fractional.High, fractional.Low, phase.Real, phase.Imaginary));
        }
        case LUDUS_RANDOM_PARITY_CASE_PHILOX:
            return Philox4x32(operand, key);
        case LUDUS_RANDOM_PARITY_CASE_SAMPLE: {
            RandomAddress address = MakeRandomAddress(operand.xy, operand.z, operand.w);
            bool isSampled = TrySampleRandomBounded(key, address, bound, value);
            return uint4(SampleRandomUInt32(key, address),
                         asuint(SampleRandomFloat01(key, address)),
                         value,
                         (isSampled ? LUDUS_RANDOM_PARITY_IS_SAMPLED : 0) |
                             (IsRandomAddressInRange(address) ? LUDUS_RANDOM_PARITY_IS_IN_RANGE : 0));
        }
        case LUDUS_RANDOM_PARITY_CASE_MULTIPLY: {
            uint productLow;
            uint productHigh;
            MultiplyWide(operand.y, operand.x, productLow, productHigh);
            return uint4(productLow, productHigh, 0, 0);
        }
        case LUDUS_RANDOM_PARITY_CASE_CONSTANTS:
            return uint4(RANDOM_ADDRESS_LAYOUT_VERSION,
                         RANDOM_BOUNDED_MAPPING_VERSION,
                         RANDOM_MAX_DIMENSION,
                         RANDOM_ATTEMPT_COUNT);
        case LUDUS_RANDOM_PARITY_CASE_FORCED_EXHAUSTION: {
            ExhaustingAttemptSource source;
            bool isSampled = TrySampleRandomBoundedFrom(source, bound, value);
            return BoundedResult(isSampled, value);
        }
        case LUDUS_RANDOM_PARITY_CASE_FORCED_LAST_ATTEMPT: {
            LastAttemptSource source;
            bool isSampled = TrySampleRandomBoundedFrom(source, bound, value);
            return BoundedResult(isSampled, value);
        }
        case LUDUS_RANDOM_PARITY_CASE_FORCED_CONSTANT: {
            ConstantAttemptSource source;
            source.Value = operand.x;
            bool isSampled = TrySampleRandomBoundedFrom(source, bound, value);
            return BoundedResult(isSampled, value);
        }
        case LUDUS_RANDOM_PARITY_CASE_FLOAT:
            return uint4(asuint(RandomFloat01(operand.x)), 0, 0, 0);
        case LUDUS_RANDOM_PARITY_CASE_RESERVOIR:
            return EvaluateReservoir(index, bound, asfloat(operand.x));
        case LUDUS_RANDOM_PARITY_CASE_RAY_TRIANGLE: {
            uint4 vertexHeader = Cases[(index + 1) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE];
            uint4 vertexOperand = Cases[(index + 1) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE + 1];
            uint4 lastVertexHeader = Cases[(index + 2) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE];
            float distance = -1;
            float2 barycentric = float2(-1);
            bool isHit = TryIntersectRayTriangle(asfloat(header.yzw),
                                                 asfloat(operand.xyz),
                                                 asfloat(vertexHeader.yzw),
                                                 asfloat(vertexOperand.xyz),
                                                 asfloat(lastVertexHeader.yzw),
                                                 distance,
                                                 barycentric);
            return uint4(asuint(distance), asuint(barycentric.x), asuint(barycentric.y), isHit == true ? 1 : 0);
        }
        case LUDUS_RANDOM_PARITY_CASE_TRIANGLE_OFFSET: {
            uint4 vertexHeader = Cases[(index + 1) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE];
            uint4 vertexOperand = Cases[(index + 1) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE + 1];
            uint4 lastVertexHeader = Cases[(index + 2) * LUDUS_RANDOM_PARITY_WORDS_PER_CASE];
            float3 offset = ComputeTriangleOffset(asfloat(header.yzw),
                                                  asfloat(vertexHeader.yzw),
                                                  asfloat(vertexOperand.xyz),
                                                  asfloat(lastVertexHeader.yzw));
            return uint4(asuint(offset), 0);
        }
        case LUDUS_RANDOM_PARITY_CASE_RESERVOIR_CONSTANTS:
            return uint4(WEIGHTED_RESERVOIR_SELECTION_VERSION, WEIGHTED_RESERVOIR_MINIMUM_WEIGHT_BITS, 0, 0);
        default:
            return uint4(0);
    }
}

[shader("compute")][numthreads(LUDUS_RANDOM_PARITY_GROUP_SIZE, 1, 1)] void
ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint index = dispatchThreadId.x;
    Results[index] = EvaluateCase(index,
                                  Cases[index * LUDUS_RANDOM_PARITY_WORDS_PER_CASE],
                                  Cases[index * LUDUS_RANDOM_PARITY_WORDS_PER_CASE + 1]);
}
