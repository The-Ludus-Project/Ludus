#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/world_cell_cook/world_cell_cook.h>

namespace ludus::content::world_cell_cook
{
/// Contiguous run of records owned by one object.
struct RecordRun final
{
    usize First = 0;
    usize Count = 0;
};

/// A reference whose target was looked up.
struct ResolvedReference final
{
    std::string_view Relation;
    std::string_view Target;
    world_cells::WorldCellReferenceKind Kind = world_cells::WorldCellReferenceKind::Required;
    uint32 Object = world_cell_format::NO_INDEX; ///< Resolved object; NO_INDEX when external.
};

/// A dependency whose asset was looked up.
struct ResolvedUse final
{
    uint32 Asset = 0; ///< Input asset index.
    world_cells::WorldCellDependencyLevel Level = world_cells::WorldCellDependencyLevel::Required;
};

/// One object of a resolved World. Its index is its rank by ID, independent of source order.
struct ResolvedObject final
{
    uint32 Input = 0;     ///< Input object index.
    RecordRun References; ///< Run in ResolvedWorld::References, ordered by relation, target then kind.
    RecordRun Uses;       ///< Run in ResolvedWorld::Uses, one use per asset, ordered by asset ID.
};

/// A World with unique IDs, valid bounds and resolved links, in canonical order.
struct ResolvedWorld final
{
    foundation::Array<ResolvedObject> Objects;
    foundation::Array<ResolvedReference> References;
    foundation::Array<ResolvedUse> Uses;
};

/// Checks and orders the input. Problems go to the report, which keeps the first MAX_REPORTED_PROBLEMS.
[[nodiscard]] WorldCellCookStatus
ResolveWorld(const WorldCellCookInput& input, ResolvedWorld& outWorld, WorldCellCookReport& inoutReport) noexcept;

/// Records a problem. @return False when memory ran out.
[[nodiscard]] bool TryReportProblem(const WorldCellProblem& problem, WorldCellCookReport& inoutReport) noexcept;
} // namespace ludus::content::world_cell_cook
