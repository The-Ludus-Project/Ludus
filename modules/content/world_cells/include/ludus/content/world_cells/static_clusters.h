#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/world_cells/world_cells.h>

namespace ludus::content::world_cells
{
/// Opt-in opaque, noninteractive scenery. Omit dynamic objects and always-loaded content.
struct StaticScenery final
{
    uint32 Object = 0;       ///< Object index in the validated manifest, never an intersecting entry.
    uint64 SourceId = 0;     ///< Unique nonzero renderer picking ID, stable across cooks.
    float64 ErrorMetres = 0; ///< Finite nonnegative world-space deviation bound of the authored mesh LOD.

    /// Whether identity and error agree.
    [[nodiscard]] constexpr bool operator==(const StaticScenery&) const noexcept = default;
};

/// One replacement dependency shared by every cluster containing this member.
struct StaticClusterMember final
{
    StaticScenery Source{};        ///< Resolves a pick back to the manifest's persistent object ID.
    uint64 CellKey = 0;            ///< Interleaved, sign-biased X and Z of the owning cell.
    math::Vector3d MinimumWorld{}; ///< Inclusive minimum of both representations in metres.
    math::Vector3d MaximumWorld{}; ///< Inclusive maximum of both representations in metres.
    Digest SourceDigest{};         ///< Authored revision for incremental invalidation.

    /// Whether all cook inputs agree.
    [[nodiscard]] constexpr bool operator==(const StaticClusterMember&) const noexcept = default;
};

/// A complete replacement group. Children partition the member run exactly.
struct StaticCluster final
{
    uint32 First = 0;              ///< First member in the tree's spatial order.
    uint32 Count = 0;              ///< Number of coarse instances or corresponding detail dependencies.
    uint32 Left = 0;               ///< First child index, zero for a single cell.
    uint32 Right = 0;              ///< Second child index, zero for a single cell.
    math::Vector3d MinimumWorld{}; ///< Inclusive lower bound in metres.
    math::Vector3d MaximumWorld{}; ///< Inclusive upper bound in metres.
    float64 ErrorMetres = 0;       ///< Largest member deviation in metres.

    /// Whether splitting selects the cell's individual full meshes.
    [[nodiscard]] LUDUS_INLINE bool IsLeaf() const noexcept
    {
        return Right == 0;
    }
    /// Whether topology, coverage and error agree.
    [[nodiscard]] constexpr bool operator==(const StaticCluster&) const noexcept = default;
};

/// Owned visual hierarchy independent of cell activation, gameplay and collision.
/// Read-only views expire at the next successful cook or destruction.
class StaticClusterTree final
{
public:
    /// Cook or update against a validated manifest. The caller guarantees that each object's
    /// World bounds enclose its full and coarse geometry. Inputs are borrowed for this call only.
    /// Reuses unchanged cell and ancestor aggregates, including across owner changes.
    /// Returns InvalidArgument for missing, duplicate, always-loaded or malformed inputs,
    /// OutOfMemory on allocation failure, or Ok. Failure preserves the tree and outRebuilt.
    [[nodiscard]] WorldCellStatus Cook(const WorldCellManifestView& manifest,
                                       foundation::BorrowedView<const StaticScenery> scenery,
                                       uint32& outRebuilt) noexcept;
    /// Dependencies in spatial order, then manifest object order within a cell.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const StaticClusterMember> GetMembers() const noexcept
    {
        return mMembers;
    }
    /// Postorder nodes, root last. Empty for no scenery.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const StaticCluster> GetNodes() const noexcept
    {
        return mNodes;
    }
    /// Identifies the manifest whose object indices the members reference.
    [[nodiscard]] LUDUS_INLINE const Digest& GetManifestDigest() const noexcept
    {
        return mManifestDigest;
    }
    /// Reserved member and node storage in bytes, excluding allocator overhead.
    [[nodiscard]] LUDUS_INLINE usize GetStorageBytes() const noexcept
    {
        return mMembers.GetCapacity() * sizeof(StaticClusterMember) + mNodes.GetCapacity() * sizeof(StaticCluster);
    }

private:
    foundation::Array<StaticClusterMember> mMembers;
    foundation::Array<StaticCluster> mNodes;
    Digest mManifestDigest{};
};
} // namespace ludus::content::world_cells
