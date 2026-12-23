#pragma once
// Slang-only aliases, 8-bit and unsigned maximum constants and generic type/value parameters.
/// A linear RGB color. The alias names a float3 value as a color: the code editor shows a color
/// swatch and picker for its literals (`ColorRgb tint = float3(1, 0.5, 0.25);`). LUSL tags the
/// same values `float32x3<LinearRgb>` (foundation_math.luslh).
typealias ColorRgb = float3;
/// A linear RGB color with alpha in w, as ColorRgb; LUSL writes `float32x4<LinearRgb>`.
typealias ColorRgba = float4;

/// Least signed 8-bit integer. Available in Slang.
static const int8_t INT8_MIN = -128;
/// Greatest signed 8-bit integer. Available in Slang.
static const int8_t INT8_MAX = 127;
/// Greatest unsigned 8-bit integer. Available in Slang.
static const uint8_t UINT8_MAX = 255;
/// Greatest unsigned 64-bit integer.
static const uint64_t UINT64_MAX = 0xffffffffffffffffull;

// Raw word for one rejection attempt; lets tests force rejection and exhaustion
// through the same loop that production sampling uses.
interface IRandomAttemptSource
{
    uint Draw(uint attempt);
};

struct AddressedRandomAttemptSource : IRandomAttemptSource
{
    uint2 Key;
    RandomAddress Address;
    uint Draw(uint attempt)
    {
        return Philox4x32(PackRandomCounter(Address, attempt), Key)[Address.Dimension & 3];
    }
};

// Thanks to Daniel Lemire, "Fast Random Integer Generation in an Interval",
// ACM TOMACS 29(1), 2019, Algorithm 5 (https://arxiv.org/abs/1805.10941), as in
// the CPU mapper. Returns false for bound zero or after RANDOM_ATTEMPT_COUNT
// rejected attempts, and outValue is then zero; callers must branch on the result
// rather than treat any value as a sentinel.
bool TrySampleRandomBoundedFrom<Source : IRandomAttemptSource>(Source source, uint bound, out uint outValue)
{
    outValue = 0;
    if (bound == 0)
        return false;
    uint threshold = (0u - bound) % bound;
    for (uint attempt = 0; attempt < RANDOM_ATTEMPT_COUNT; ++attempt)
    {
        uint productLow;
        uint productHigh;
        MultiplyWide(source.Draw(attempt), bound, productLow, productHigh);
        if (productLow >= threshold)
        {
            outValue = productHigh;
            return true;
        }
    }
    return false;
}

/// Sample a zero-based index from finite, nonnegative weights and a uniform draw in [0, 1).
/// Returns false and sets outIndex to zero if the draw or weights are invalid or the total is zero.
bool TrySampleWeightedIndex<let WeightCount : int>(in float weights[WeightCount], float randomValue, out uint outIndex)
{
    outIndex = 0;
    const uint randomBits = asuint(randomValue);
    if (randomBits >= asuint(1.0f) && (randomBits & FLOAT_MAGNITUDE_BITS) != 0)
        return false;

    uint largestWeightBits = 0;
    for (int index = 0; index < WeightCount; ++index)
    {
        const uint weightBits = asuint(weights[index]);
        const uint magnitudeBits = weightBits & FLOAT_MAGNITUDE_BITS;
        if (IsFiniteBits(weights[index]) == false || (weightBits != magnitudeBits && magnitudeBits != 0))
            return false;
        largestWeightBits = max(largestWeightBits, magnitudeBits);
    }
    if (largestWeightBits == 0)
        return false;

    const int exponentOffset = ComputeWeightExponentOffset(largestWeightBits);
    const float subnormalScale = ComputeSubnormalWeightScale(exponentOffset);
    float totalWeight = 0;
    for (int index = 0; index < WeightCount; ++index)
        totalWeight += ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);

    // As in SelectTileEmitter, the first inclusive prefix strictly above the draw owns the sample.
    const float target = randomValue * totalWeight;
    float cumulativeWeight = 0;
    for (int index = 0; index < WeightCount; ++index)
    {
        const float previousWeight = cumulativeWeight;
        cumulativeWeight += ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);
        if (cumulativeWeight > previousWeight)
        {
            // Keep the last nonempty interval if the target rounds up to the total.
            outIndex = uint(index);
            if (cumulativeWeight > target)
                break;
        }
    }
    return true;
}
