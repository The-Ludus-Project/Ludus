#pragma once

// The cell lattice shared by plans and their cooked products.

#include <ludus/foundation/base/core.h>

namespace ludus::content::plan_format
{
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// Most cells along one axis of a plan.
inline constexpr uint16 MAX_PLAN_AXIS = 32;
/// Most cells of a plan.
inline constexpr usize MAX_PLAN_CELLS = static_cast<usize>(MAX_PLAN_AXIS) * MAX_PLAN_AXIS;

/// A terrain cell relative to the plan's origin.
struct PlanPoint final
{
    /// Column from the west.
    uint16 X = 0;
    /// Row from the north.
    uint16 Z = 0;
    /// Compare both coordinates.
    [[nodiscard]] bool operator==(const PlanPoint&) const noexcept = default;
};

/// @brief Persistent number of a cell, in row order.
/// @param point A cell with both coordinates below MAX_PLAN_AXIS.
/// @return MAX_PLAN_AXIS * Z + X.
[[nodiscard]] LUDUS_INLINE constexpr uint16 GetPlanSlot(PlanPoint point) noexcept
{
    return static_cast<uint16>(point.Z * MAX_PLAN_AXIS + point.X);
}

/// @brief The cell of a slot; the inverse of GetPlanSlot.
/// @param slot A value returned by GetPlanSlot.
/// @return The cell.
[[nodiscard]] LUDUS_INLINE constexpr PlanPoint GetPlanPoint(uint16 slot) noexcept
{
    return {static_cast<uint16>(slot % MAX_PLAN_AXIS), static_cast<uint16>(slot / MAX_PLAN_AXIS)};
}
} // namespace ludus::content::plan_format
