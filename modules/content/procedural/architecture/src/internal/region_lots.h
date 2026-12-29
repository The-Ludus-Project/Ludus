#pragma once

// Lots along a street, authored assignments and the encoded tile product. See region_plan.h.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/architecture/region_plan.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::procedural::internal
{
/// Cell flag of the lot parameters: the cell belongs to the block.
inline constexpr uint8 REGION_CELL_BLOCK = 1;
/// Cell flag of the lot parameters: the cell may stay without street access.
inline constexpr uint8 REGION_CELL_INTERIOR = 2;
/// Cell flag of the lot parameters: the cell is street.
inline constexpr uint8 REGION_CELL_STREET = 4;

/// The persistent slot of a cell.
[[nodiscard]] LUDUS_INLINE constexpr uint16 GetRegionSlot(PlanPoint point) noexcept
{
    return static_cast<uint16>(point.Z * MAX_BUILDING_AXIS + point.X);
}

/// Stage kernels. Each reads its stage's parameters and appends its canonical product.
[[nodiscard]] GenerationStatus SplitRegionBlock(foundation::BorrowedView<const uint8> parameters,
                                                GenerationByteWriter& outProduct) noexcept;
[[nodiscard]] GenerationStatus ResolveRegionAssignments(foundation::BorrowedView<const uint8> parameters,
                                                        foundation::BorrowedView<const uint8> lots,
                                                        GenerationByteWriter& outProduct) noexcept;
/// @param inputs Ports, route, lots and assignments.
[[nodiscard]] GenerationStatus CookRegionTile(foundation::BorrowedView<const uint8> parameters,
                                              GenerationInputProducts inputs,
                                              GenerationByteWriter& outProduct) noexcept;

/// @brief Copy a split into a plan's lots and failure fields.
/// @return False for malformed bytes or an allocation failure.
[[nodiscard]] bool TryReadRegionLots(foundation::BorrowedView<const uint8> product, RegionPlan& inoutPlan) noexcept;
/// @brief Copy resolutions into a plan, bind its lots and set the failure fields.
/// @return False for malformed bytes or an allocation failure.
[[nodiscard]] bool TryReadRegionResolutions(foundation::BorrowedView<const uint8> product,
                                            RegionPlan& inoutPlan) noexcept;
} // namespace ludus::content::procedural::internal
