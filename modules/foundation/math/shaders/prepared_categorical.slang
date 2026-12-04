#pragma once

#include "math.slang"
#include "prepared_categorical_layout.h"

/// Receiver-local table or read-only upload of CPU-prepared words of the same version.
struct PreparedCategoricalTable
{
    uint Words[LUDUS_PREPARED_CATEGORICAL_WORD_COUNT];
};

/// Outcome of preparing a categorical table from shader weights.
enum PreparedCategoricalStatus : uint
{
    Ready,
    Empty,
    Invalid,
};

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

/// Prepare up to LUDUS_PREPARED_CATEGORICAL_CAPACITY finite nonnegative weights.
/// Empty and invalid inputs preserve the previous table. Zero weights have no tickets.
PreparedCategoricalStatus TryPrepareCategorical(in float weights[LUDUS_PREPARED_CATEGORICAL_CAPACITY],
                                                uint count,
                                                inout PreparedCategoricalTable inoutTable)
{
    if (count > LUDUS_PREPARED_CATEGORICAL_CAPACITY)
    {
        return PreparedCategoricalStatus::Invalid;
    }
    uint largestWeightBits = 0;
    uint positiveCount = 0;
    [loop] for (uint index = 0; index < count; ++index)
    {
        const uint weightBits = asuint(weights[index]);
        const uint magnitudeBits = weightBits & FLOAT_MAGNITUDE_BITS;
        if (IsFiniteBits(weights[index]) == false || (weightBits != magnitudeBits && magnitudeBits != 0))
        {
            return PreparedCategoricalStatus::Invalid;
        }
        largestWeightBits = max(largestWeightBits, magnitudeBits);
        positiveCount += magnitudeBits != 0 ? 1u : 0u;
    }
    if (positiveCount == 0)
    {
        return PreparedCategoricalStatus::Empty;
    }

    // Use the direct weighted sampler's exponent scaling, including its subnormal decoding.
    const int exponentOffset = ComputeWeightExponentOffset(largestWeightBits);
    const float subnormalScale = ComputeSubnormalWeightScale(exponentOffset);
    PreparedCategoricalTable table = (PreparedCategoricalTable)0;
    float total = 0;
    [loop] for (uint index = 0; index < count; ++index)
    {
        const float weight = ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);
        total = AccumulateCategoricalWeight(total, weight);
        table.Words[LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index] = asuint(total);
    }

    const uint proportionalTickets = LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT - positiveCount;
    uint reserved = 0;
    [loop] for (uint index = 0; index < count; ++index)
    {
        const uint word = LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index;
        const uint magnitudeBits = asuint(weights[index]) & FLOAT_MAGNITUDE_BITS;
        reserved += magnitudeBits != 0 ? 1u : 0u;
        const float cumulative = asfloat(table.Words[word]);
        const float scaled = ScaleCategoricalTicketBound(cumulative, total, proportionalTickets);
        // Clamp the rounded proportional part so the reserved tickets always fit.
        const uint share = cumulative == total ? proportionalTickets : min(uint(scaled), proportionalTickets);
        table.Words[word] = share + reserved;
    }
    table.Words[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] = LUDUS_PREPARED_CATEGORICAL_VERSION;
    table.Words[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD] = count;
    inoutTable = table;
    return PreparedCategoricalStatus::Ready;
}

static bool IsPreparedCategorical(in PreparedCategoricalTable table, uint count)
{
    return table.Words[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] == LUDUS_PREPARED_CATEGORICAL_VERSION && count > 0 &&
           count <= LUDUS_PREPARED_CATEGORICAL_CAPACITY;
}

/// Evaluate the normalized probability mass of an index in a trusted prepared table.
/// Returns zero for an empty or incompatible table, or an index outside the admitted range.
float EvaluatePreparedCategoricalPmf(in PreparedCategoricalTable table, uint index)
{
    const uint count = table.Words[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD];
    if (IsPreparedCategorical(table, count) == false || index >= count)
    {
        return 0;
    }
    const uint word = LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index;
    const uint lower = index == 0 ? 0 : table.Words[word - 1];
    return float(table.Words[word] - lower) / float(LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT);
}

/// Invert the prepared CDF with one equiprobable ticket in [0, LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT).
/// Invalid tickets or an incompatible/empty table preserve inoutIndex. Pass tables from successful preparation.
bool TrySelectPreparedCategorical(in PreparedCategoricalTable table, uint ticket, inout uint inoutIndex)
{
    const uint count = table.Words[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD];
    if (IsPreparedCategorical(table, count) == false || ticket >= LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT)
    {
        return false;
    }
    uint first = 0;
    uint last = count - 1;
    [loop] while (first < last)
    {
        const uint middle = first + (last - first) / 2;
        if (ticket < table.Words[LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + middle])
        {
            last = middle;
        }
        else
        {
            first = middle + 1;
        }
    }
    inoutIndex = first;
    return true;
}
