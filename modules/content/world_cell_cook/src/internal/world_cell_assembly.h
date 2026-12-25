#pragma once

#include "world_cell_grouping.h"

namespace ludus::content::world_cell_cook
{
/// Collects every cell's activation set and dependencies and encodes the manifest.
/// @pre Every group of `plan` fits `settings`.
[[nodiscard]] WorldCellCookStatus AssembleManifest(const WorldCellCookInput& input,
                                                   const ResolvedWorld& world,
                                                   const GroupPlan& plan,
                                                   const WorldCellPartition& partition,
                                                   const WorldCellCookSettings& settings,
                                                   foundation::Array<uint8>& outManifest,
                                                   WorldCellCookReport& inoutReport) noexcept;
} // namespace ludus::content::world_cell_cook
