#pragma once

// The kits and assemblies of the selected packs with the project's overrides applied.

#include "kit_source.h"
#include "pack_contents.h"

namespace ludus::content::environment_pack
{
/// A merged kit with the provider of every definition: a pack index, or PROJECT_OWNER.
struct MergedKit final
{
    ConstructionKit Kit{};
    foundation::Array<usize> ConnectorProviders; ///< Parallel to Kit.Connectors.
    foundation::Array<usize> SurfaceProviders;   ///< Parallel to Kit.Surfaces.
    foundation::Array<usize> PieceProviders;     ///< Parallel to Kit.Pieces.
    foundation::Array<KitAssembly> Assemblies;
    foundation::Array<usize> AssemblyProviders; ///< Parallel to Assemblies.
};

/// Merge the packs' kits, apply the project's and check the result, including the placement of every assembly.
///
/// Two packs may state the same connector with equal dimensions, which is how their pieces fit together; every other
/// definition has one provider. A project definition replaces a pack's surface, piece or assembly of the same ID.
/// @param inoutPacks Selected packs; their kit definitions are moved out.
/// @param projectKits The project's kit definitions; moved out.
/// @param outKit Written when no finding blocks.
[[nodiscard]] bool MergeKits(foundation::Array<PackContents>& inoutPacks,
                             KitSources projectKits,
                             MergedKit& outKit,
                             FindingCollector& inoutFindings) noexcept;
} // namespace ludus::content::environment_pack
