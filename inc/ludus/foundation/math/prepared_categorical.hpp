#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/detail/prepared_categorical_layout.h>
#include <ludus/foundation/math/status.hpp>

namespace ludus::foundation::math
{
/// Version of the prepared table upload layout and ticket interpretation.
inline constexpr uint32 PREPARED_CATEGORICAL_VERSION = LUDUS_PREPARED_CATEGORICAL_VERSION;
/// Maximum number of ordered categories admitted in one table.
inline constexpr uint32 PREPARED_CATEGORICAL_CAPACITY = LUDUS_PREPARED_CATEGORICAL_CAPACITY;
/// Exclusive upper bound on the uniformly distributed ticket.
inline constexpr uint32 PREPARED_CATEGORICAL_TICKET_COUNT = LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;

/// Immutable between successful preparations. Stores one versioned categorical distribution by value.
class PreparedCategoricalTable final
{
public:
    /// Read-only uint32 shader upload words. The view is valid for this table's lifetime and sees any replacement.
    [[nodiscard]] LUDUS_INLINE BorrowedView<const uint32> GetWords() const noexcept
    {
        return mWords;
    }

    /// Probability mass for a zero-based category. Returns zero for an unprepared table or an index outside it.
    [[nodiscard]] float32 EvaluatePmf(uint32 index) const noexcept;

    /// Select from a uniformly distributed integer ticket in [0, PREPARED_CATEGORICAL_TICKET_COUNT).
    /// Consumes no RNG state. Invalid tickets and unprepared tables return false and preserve outIndex.
    [[nodiscard]] bool TrySelect(uint32 ticket, uint32& outIndex) const noexcept;

private:
    friend MathStatus TryPrepareCategorical(BorrowedView<const float32> weights,
                                            PreparedCategoricalTable& inoutTable) noexcept;

    // Raw uint32 array matches the shader upload ABI; unused upper bounds are zero.
    uint32 mWords[LUDUS_PREPARED_CATEGORICAL_WORD_COUNT]{};
};

/// Prepare a table from up to PREPARED_CATEGORICAL_CAPACITY finite nonnegative binary32 weights.
/// Each positive weight receives at least one ticket, and zero weights receive none. PMFs describe the
/// resulting ticket intervals. Input storage need only remain alive during preparation.
/// Returns Degenerate for empty or all-zero input, NonFiniteInput for NaN or infinity, and InvalidArgument
/// for negative weights, an invalid view or excess entries. Failure preserves the previously prepared table.
/// The caller owns replacement and synchronization with any readers.
[[nodiscard]] MathStatus TryPrepareCategorical(BorrowedView<const float32> weights,
                                               PreparedCategoricalTable& inoutTable) noexcept;

static_assert(sizeof(PreparedCategoricalTable) == LUDUS_PREPARED_CATEGORICAL_WORD_COUNT * sizeof(uint32));
} // namespace ludus::foundation::math
