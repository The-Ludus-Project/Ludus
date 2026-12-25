#include <ludus/content/world_cell_cook/world_cell_cook.h>

#include "internal/world_cell_assembly.h"
#include "internal/world_cell_grouping.h"
#include "internal/world_cell_resolution.h"

// Original implementation of docs/architecture/world-partition.md, "Cook a World into cells": resolve
// and order the input, spread always-loaded residency, group what must activate together, check the
// groups against the settings, then collect each cell's activation set.

namespace ludus::content::world_cell_cook
{
namespace
{
bool IsInputValid(const WorldCellCookInput& input, const WorldCellCookSettings& settings) noexcept
{
    if (input.WorldId.empty() == true || input.WorldId.size() > world_cell_format::MAX_STRING_BYTES ||
        input.Objects.IsValid() == false || input.Assets.IsValid() == false || settings.MaximumGroupCells == 0 ||
        settings.MaximumGroupCells > LARGEST_MAXIMUM_GROUP_CELLS)
    {
        return false;
    }
    for (const WorldCellObjectInput& object : input.Objects)
    {
        if (object.References.IsValid() == false || object.Dependencies.IsValid() == false)
        {
            return false;
        }
    }
    return true;
}

/// Reports spatial objects that the partition cannot address.
WorldCellCookStatus CheckRange(const WorldCellCookInput& input,
                               const ResolvedWorld& world,
                               const WorldCellPartition& partition,
                               WorldCellCookReport& inoutReport) noexcept
{
    foundation::Array<world_cells::WorldCellAddress> cells;
    for (const ResolvedObject& object : world.Objects)
    {
        const WorldCellObjectInput& authored = input.Objects[object.Input];
        if (authored.Scope != WorldCellObjectScope::Spatial)
        {
            continue;
        }
        uint64 count = 0;
        const WorldCellPartitionStatus status = partition.TryCollect(GetRectangle(authored), 0, count, cells);
        if (status == WorldCellPartitionStatus::OutOfMemory ||
            (status == WorldCellPartitionStatus::OutOfRange && TryReportProblem(
                                                                   {
                                                                       .Kind = WorldCellProblemKind::ObjectOutOfRange,
                                                                       .Object = object.Input,
                                                                   },
                                                                   inoutReport) == false))
        {
            return WorldCellCookStatus::OutOfMemory;
        }
    }
    return inoutReport.ProblemCount == 0 ? WorldCellCookStatus::Ok : WorldCellCookStatus::InvalidWorld;
}

WorldCellCookStatus RunCook(const WorldCellCookInput& input,
                            const WorldCellPartition& partition,
                            const WorldCellCookSettings& settings,
                            foundation::Array<uint8>& outManifest,
                            WorldCellCookReport& inoutReport) noexcept
{
    if (IsInputValid(input, settings) == false)
    {
        return WorldCellCookStatus::InvalidArgument;
    }
    ResolvedWorld world;
    WorldCellCookStatus status = ResolveWorld(input, world, inoutReport);
    if (status == WorldCellCookStatus::Ok)
    {
        status = CheckRange(input, world, partition, inoutReport);
    }
    foundation::Array<WorldCellObjectScope> scopes;
    if (status == WorldCellCookStatus::Ok && TryReadScopes(input, world, scopes) == false)
    {
        status = WorldCellCookStatus::OutOfMemory;
    }
    GroupPlan plan;
    if (status == WorldCellCookStatus::Ok)
    {
        status = PlanGroups(input, world, scopes, partition, plan);
    }
    if (status == WorldCellCookStatus::Ok)
    {
        status = CheckGroupSizes(input, world, partition, settings, plan, inoutReport);
    }
    if (status == WorldCellCookStatus::Ok)
    {
        status = AssembleManifest(input, world, plan, partition, settings, outManifest, inoutReport);
    }
    return status;
}
} // namespace

WorldCellCookStatus CookWorldCells(const WorldCellCookInput& input,
                                   const WorldCellPartition& partition,
                                   const WorldCellCookSettings& settings,
                                   foundation::Array<uint8>& outManifest,
                                   WorldCellCookReport& outReport) noexcept
{
    WorldCellCookReport report;
    report.Status = RunCook(input, partition, settings, outManifest, report);
    outReport = Move(report);
    return outReport.Status;
}
} // namespace ludus::content::world_cell_cook
