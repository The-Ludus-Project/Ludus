// Generated from prepared_categorical.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off

#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "prepared_categorical_layout.h"
// The pinned Slang compiler emits the HLSL precise qualifier verbatim for Metal. Metal compute
// libraries already use safe math. Keep precise on the other targets to preserve ticket boundaries.
static float AccumulateCategoricalWeight(float total, float weight)
{
    __target_switch
    {
        case metal:
            return total + weight;
        default:
            precise float sum = total + weight;
            return sum;
    }
}

static float ScaleCategoricalTicketBound(float cumulative, float total, uint proportionalTickets)
{
    __target_switch
    {
        case metal:
            return (cumulative / total) * float(proportionalTickets);
        default:
            precise float scaled = (cumulative / total) * float(proportionalTickets);
            return scaled;
    }
}
typealias LudusPreparedCategoricalArray139 = uint[18];
LudusPreparedCategoricalArray139 LudusPreparedCategoricalZero0()
{
    LudusPreparedCategoricalArray139 value;
    for (uint i = 0u; i < 18u; ++i)
    {
        value[i] = 0u;
    }
    return value;
}
PreparedCategoricalTable LudusPreparedCategoricalZero1()
{
    PreparedCategoricalTable value;
    value.Words = LudusPreparedCategoricalZero0();
    return value;
}
#line 9 "prepared_categorical.lusl"
static const uint CATEGORY_CAPACITY = 16u;
#line 12 "prepared_categorical.lusl"
struct PreparedCategoricalTable
{
    uint Words[18];
};
#line 18 "prepared_categorical.lusl"
enum class PreparedCategoricalStatus : uint
{
    Ready = 0u,
    Empty = 1u,
    Invalid = 2u,
};
#line 40 "prepared_categorical.lusl"
PreparedCategoricalStatus TryPrepareCategorical(float weights[16], uint count, inout PreparedCategoricalTable inoutTable)
{
#line 44 "prepared_categorical.lusl"
    if (count > 16u)
    {
        return PreparedCategoricalStatus::Invalid;
    }
    uint largestWeightBits = 0u;
    uint positiveCount = 0u;
    [loop]
    for (uint index = 0u; index < count; index++)
    {
#line 52 "prepared_categorical.lusl"
        uint weightBits = asuint(weights[index]);
        uint magnitudeBits = weightBits & FLOAT_MAGNITUDE_BITS;
        if ((IsFiniteBits(weights[index]) == false) || ((weightBits != magnitudeBits) && (magnitudeBits != 0u)))
        {
            return PreparedCategoricalStatus::Invalid;
        }
        largestWeightBits = max(largestWeightBits, magnitudeBits);
        positiveCount += (magnitudeBits != 0u) ? 1u : 0u;
    }
    if (positiveCount == 0u)
    {
        return PreparedCategoricalStatus::Empty;
    }
#line 67 "prepared_categorical.lusl"
    int exponentOffset = ComputeWeightExponentOffset(largestWeightBits);
    float subnormalScale = ComputeSubnormalWeightScale(exponentOffset);
    PreparedCategoricalTable preparedTable = LudusPreparedCategoricalZero1();
    float total = 0.0f;
    [loop]
    for (uint index = 0u; index < count; index++)
    {
#line 73 "prepared_categorical.lusl"
        float weight = ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);
        total = AccumulateCategoricalWeight(total, weight);
        preparedTable.Words[2u + index] = asuint(total);
    }
#line 78 "prepared_categorical.lusl"
    uint proportionalTickets = 16777216u - positiveCount;
    uint reserved = 0u;
    [loop]
    for (uint index = 0u; index < count; index++)
    {
#line 82 "prepared_categorical.lusl"
        uint word = 2u + index;
        uint magnitudeBits = asuint(weights[index]) & FLOAT_MAGNITUDE_BITS;
        reserved += (magnitudeBits != 0u) ? 1u : 0u;
        float cumulative = asfloat(preparedTable.Words[word]);
        float scaled = ScaleCategoricalTicketBound(cumulative, total, proportionalTickets);
#line 88 "prepared_categorical.lusl"
        uint share = (cumulative == total) ? proportionalTickets : min(uint(scaled), proportionalTickets);
        preparedTable.Words[word] = share + reserved;
    }
    preparedTable.Words[0u] = 1u;
    preparedTable.Words[1u] = count;
    inoutTable = preparedTable;
    return PreparedCategoricalStatus::Ready;
}
#line 97 "prepared_categorical.lusl"
bool IsPreparedCategorical(PreparedCategoricalTable table, uint count)
{
    return ((table.Words[0u] == 1u) && (count > 0u)) && (count <= 16u);
}
#line 105 "prepared_categorical.lusl"
float EvaluatePreparedCategoricalPmf(PreparedCategoricalTable table, uint index)
{
    uint count = table.Words[1u];
    if ((IsPreparedCategorical(table, count) == false) || (index >= count))
    {
        return 0.0f;
    }
    uint word = 2u + index;
    uint lower = (index == 0u) ? 0u : table.Words[word - 1u];
    return float(table.Words[word] - lower) / 16777216.0f;
}
#line 119 "prepared_categorical.lusl"
bool TrySelectPreparedCategorical(PreparedCategoricalTable table, uint ticket, inout uint inoutIndex)
{
    uint count = table.Words[1u];
    if ((IsPreparedCategorical(table, count) == false) || (ticket >= 16777216u))
    {
        return false;
    }
    uint first = 0u;
    uint last = count - 1u;
    [loop]
    while (first < last)
    {
#line 130 "prepared_categorical.lusl"
        uint middle = first + ((last - first) / 2u);
        if (ticket < table.Words[2u + middle])
        {
            last = middle;
        }
        else
        {
            first = middle + 1u;
        }
    }
    inoutIndex = first;
    return true;
}
// clang-format on
