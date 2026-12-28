#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/world_data/session.hpp>

namespace ludus::runtime::world_data::internal
{
/// Ranges that one replica tracks. More fragments merge across the smallest gaps that fit.
inline constexpr usize MAX_ROW_RANGES = 64;

/// Superset of the rows in which one replica differs from the newest observed version. The bound keeps tracking
/// free of allocation, and a merge only ever adds rows.
class RowRanges final
{
public:
    void Clear() noexcept;
    /// Track every row, for example after a skipped version or another layout.
    void SetAll() noexcept;
    /// Add ascending ranges. Unordered input marks every row.
    void Add(BorrowedView<const WorldDataRange> ranges) noexcept;
    void Add(const RowRanges& other) noexcept;
    [[nodiscard]] bool IsAll() const noexcept
    {
        return mIsAll;
    }
    /// Ascending, disjoint ranges. Empty when IsAll.
    [[nodiscard]] BorrowedView<const WorldDataRange> GetRanges() const noexcept
    {
        return {mRanges.GetData(), mCount};
    }

private:
    foundation::StaticArray<WorldDataRange, MAX_ROW_RANGES> mRanges{};
    usize mCount = 0;
    bool mIsAll = false;
};
} // namespace ludus::runtime::world_data::internal
