#include <ludus/foundation/math/prepared_categorical.hpp>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::foundation::math
{
MathStatus TryPrepareCategorical(BorrowedView<const float32> weights, PreparedCategoricalTable& inoutTable) noexcept
{
    if (weights.IsValid() == false || weights.GetSize() > LUDUS_PREPARED_CATEGORICAL_CAPACITY)
    {
        return MathStatus::InvalidArgument;
    }
    // The largest possible sum of this bounded number of binary32 inputs fits in binary64.
    float64 total = 0;
    uint32 positiveCount = 0;
    for (const float32 weight : weights)
    {
        if (IsFinite(weight) == false)
        {
            return MathStatus::NonFiniteInput;
        }
        if (weight < 0)
        {
            return MathStatus::InvalidArgument;
        }
        total += static_cast<float64>(weight);
        positiveCount += weight > 0 ? 1u : 0u;
    }
    if (positiveCount == 0)
    {
        return MathStatus::Degenerate;
    }
    // Thanks to Pharr, Jakob and Humphreys, PBRT 4e, Appendix A.4, "Sampling 1D Functions",
    // https://www.pbr-book.org/4ed/Sampling_Algorithms/Sampling_1D_Functions
    // Adapt tabulated CDF inversion to integer intervals, reserving a ticket per positive weight.
    const float64 proportionalTickets = LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT - positiveCount;
    const uint32 count = static_cast<uint32>(weights.GetSize());
    PreparedCategoricalTable table;
    table.mWords[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] = LUDUS_PREPARED_CATEGORICAL_VERSION;
    table.mWords[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD] = count;
    float64 cumulative = 0;
    uint32 reserved = 0;
    for (uint32 index = 0; index < count; ++index)
    {
        cumulative += static_cast<float64>(weights[index]);
        reserved += weights[index] > 0 ? 1u : 0u;
        table.mWords[LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index] =
            static_cast<uint32>((cumulative / total) * proportionalTickets) + reserved;
    }
    inoutTable = table;
    return MathStatus::Success;
}

bool PreparedCategoricalTable::TrySelect(uint32 ticket, uint32& outIndex) const noexcept
{
    if (mWords[LUDUS_PREPARED_CATEGORICAL_VERSION_WORD] != LUDUS_PREPARED_CATEGORICAL_VERSION ||
        ticket >= LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT)
    {
        return false;
    }
    uint32 first = 0;
    uint32 last = mWords[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD] - 1;
    while (first < last)
    {
        const uint32 middle = first + (last - first) / 2;
        if (ticket < mWords[LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + middle])
        {
            last = middle;
        }
        else
        {
            first = middle + 1;
        }
    }
    outIndex = first;
    return true;
}

float32 PreparedCategoricalTable::EvaluatePmf(uint32 index) const noexcept
{
    if (index >= mWords[LUDUS_PREPARED_CATEGORICAL_COUNT_WORD])
    {
        return 0;
    }
    const uint32 word = LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + index;
    const uint32 lower = index == 0 ? 0 : mWords[word - 1];
    return static_cast<float32>(mWords[word] - lower) / LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;
}
} // namespace ludus::foundation::math
