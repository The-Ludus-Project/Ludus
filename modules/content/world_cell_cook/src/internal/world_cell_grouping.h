#pragma once

#include "world_cell_resolution.h"

namespace ludus::content::world_cell_cook
{
/// Objects that activate together because Required references join them.
struct DependencyGroup final
{
    uint32 Anchor = 0;                     ///< Member that requires no other member; lowest ID on a tie or a cycle.
    RecordRun Members;                     ///< Run in GroupPlan::Members, by ID.
    world_cells::WorldCellAddress Owner{}; ///< Cell that holds the anchor's ownership point.
    uint64 Cells = 0;                      ///< Cells the rectangle around every member touches.
    uint64 Bytes = 0;                      ///< Bytes of the members' distinct dependencies; saturates.
};

/// Where every object lives. Objects are ranks in the ResolvedWorld.
struct GroupPlan final
{
    foundation::Array<world_cells::WorldCellResidency> Residencies; ///< By object.
    foundation::Array<uint32> Anchors;                              ///< By object; an always-loaded object is its own.
    foundation::Array<uint32> Members;                              ///< Cell objects by anchor, then ID.
    foundation::Array<DependencyGroup> Groups;                      ///< Groups by anchor ID.
};

/// Scopes by object, as authored.
[[nodiscard]] bool TryReadScopes(const WorldCellCookInput& input,
                                 const ResolvedWorld& world,
                                 foundation::Array<WorldCellObjectScope>& outScopes) noexcept;

/// Spreads always-loaded residency along Required references, then groups the remaining objects.
/// @param scopes Scopes by object.
[[nodiscard]] WorldCellCookStatus PlanGroups(const WorldCellCookInput& input,
                                             const ResolvedWorld& world,
                                             const foundation::Array<WorldCellObjectScope>& scopes,
                                             const WorldCellPartition& partition,
                                             GroupPlan& outPlan) noexcept;

/// Reports every oversized group and the objects to pin so that all groups fit.
/// @return Ok when every group fits, OversizedGroup, or the reason the report is incomplete.
[[nodiscard]] WorldCellCookStatus CheckGroupSizes(const WorldCellCookInput& input,
                                                  const ResolvedWorld& world,
                                                  const WorldCellPartition& partition,
                                                  const WorldCellCookSettings& settings,
                                                  const GroupPlan& plan,
                                                  WorldCellCookReport& inoutReport) noexcept;

/// Horizontal rectangle of an object.
[[nodiscard]] world_cells::WorldCellBounds GetRectangle(const WorldCellObjectInput& object) noexcept;
/// Maps a partition failure to a cook status.
[[nodiscard]] WorldCellCookStatus GetCookStatus(WorldCellPartitionStatus status) noexcept;
} // namespace ludus::content::world_cell_cook
