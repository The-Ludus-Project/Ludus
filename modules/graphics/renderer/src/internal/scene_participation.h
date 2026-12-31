#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_participation.hpp>

#include "mesh_changes.h"

namespace ludus::graphics::renderer::internal
{
/// Whether every scene pass has admitted domain words and all of them carry the plan's one intent, or none has words.
[[nodiscard]] bool
AreSceneDomainsConsistent(foundation::BorrowedView<const content::render_graph_format::Pass> passes) noexcept;

/// The per-role rules of one plan: the Scene's intent, each pass's service and the classes the shared ray scene omits.
/// Immutable after Resolve, which RenderGraph calls once with its admitted plan.
class SceneRoleRules final
{
public:
    /// Take the cooked words, or derive the service of a plan that has none from its techniques and programs.
    /// @param passes Admitted passes whose words are consistent.
    /// @param programs Programs of the same plan; only their capability flags are read.
    /// @param hasForwardProfile The raster color passes light opaque members with shadow maps.
    void Resolve(foundation::BorrowedView<const content::render_graph_format::Pass> passes,
                 const RenderGraphPrograms& programs,
                 bool hasForwardProfile) noexcept;
    /// The Scene's intent word; zero when it declares nothing.
    [[nodiscard]] foundation::uint32 GetIntent() const noexcept;
    /// Service word of a pass below the plan's pass count.
    [[nodiscard]] foundation::uint32 GetService(foundation::usize pass) const noexcept;
    /// Whether the Scene leaves the class out of what the camera sees. No raster pass of an admitted build serves it.
    [[nodiscard]] bool IsReceiverExcluded(content::render_graph_format::SceneClass sceneClass) const noexcept;
    /// Whether every role the ray passes use excludes the class, so their one shared scene leaves it out.
    [[nodiscard]] bool IsRaySceneExcluded(content::render_graph_format::SceneClass sceneClass) const noexcept;
    /// Outcome of one class in one role before the member's own state is considered.
    [[nodiscard]] SceneParticipationRecord Classify(content::render_graph_format::SceneRole role,
                                                    content::render_graph_format::SceneClass sceneClass) const noexcept;

private:
    foundation::StaticArray<foundation::uint32, content::render_graph_format::MAX_PASSES> mServices{};
    foundation::StaticArray<bool, content::render_graph_format::MAX_PASSES> mIsRayPass{};
    foundation::usize mPassCount = 0;
    foundation::uint32 mIntent = 0;
};
/// One World member copied from an extraction, without its content.
struct SceneMember final
{
    foundation::uint64 SourceId = 0;
    foundation::math::Aabb3 BoundsWorld{};
    content::render_graph_format::SceneClass Class = content::render_graph_format::SceneClass::Opaque;
    bool HasBounds = false;
    bool IsSupported = true; ///< False for a layout or material no pass family can read.
    bool IsExcluded = false;
    bool IsBoundaryExcluded = false; ///< The World states that the member supplies no edges.
    bool IsDuplicate = false;
    bool IsPending = false;
};
/// Immutable members of one extraction. The drawing scene and the latest update share a table while they are the same.
struct SceneMemberTable final
{
    foundation::Array<SceneMember> Members;
    /// Mesh-space bounds by mesh slot, reused while the caller's geometry revision is unchanged.
    foundation::Array<foundation::math::Aabb3> MeshBounds;
    /// Block boxes of identified meshes by mesh slot, so that the next extraction reads only their changes.
    foundation::Array<KeptMeshBounds> KeptBounds;
    foundation::uint64 GeometryRevision = 0;
};
using SceneMemberTablePtr = foundation::SharedPtr<SceneMemberTable>;

/// Copy the members of an extraction whose items name valid meshes.
/// @param inputsOrNull Scene inputs holding analytic surfaces, voxel grids, fields and pending members, or null.
/// @param geometryRevision Nonzero revision promise that lets the table reuse the bounds of previous.
/// @param previous Earlier table, or empty.
/// @param outTable Replaced on success; unchanged on failure.
/// @return False when allocation failed.
[[nodiscard]] bool TryMakeSceneMembers(foundation::BorrowedView<const RenderGraphMesh> meshes,
                                       foundation::BorrowedView<const RenderGraphItem> items,
                                       const SceneShaderInputs* inputsOrNull,
                                       foundation::uint64 geometryRevision,
                                       const SceneMemberTablePtr& previous,
                                       SceneMemberTablePtr& outTable) noexcept;
/// Participation of one member in one role, seen from the given cameras.
[[nodiscard]] SceneParticipationRecord
GetMemberParticipation(const SceneRoleRules& rules,
                       const SceneMember& member,
                       content::render_graph_format::SceneRole role,
                       foundation::BorrowedView<const ViewDescription> cameras) noexcept;
/// Count a table's members by role and outcome. Fills every field except SceneRevision and the pass activities.
[[nodiscard]] SceneParticipationReport MakeParticipationReport(const SceneRoleRules& rules,
                                                               const SceneMemberTable& table,
                                                               foundation::BorrowedView<const ViewDescription> cameras,
                                                               foundation::usize passCount) noexcept;

/// Which exclusions ApplySceneExclusions adds to the items' own.
enum class SceneExclusionScope : foundation::uint8
{
    Raster,   ///< Classes the camera must not see.
    RayScene, ///< Classes that no role of the ray passes uses.
};
/// Mark the items of excluded classes as intentionally excluded.
/// @param inoutStorage Holds the marked copy; untouched when the Scene excludes no item's class.
/// @param outItems The original view, or the copy in inoutStorage, valid until that storage changes.
/// @return False when allocation failed; outItems is then unchanged.
[[nodiscard]] bool ApplySceneExclusions(const SceneRoleRules& rules,
                                        SceneExclusionScope scope,
                                        foundation::BorrowedView<const RenderGraphItem> items,
                                        foundation::Array<RenderGraphItem>& inoutStorage,
                                        foundation::BorrowedView<const RenderGraphItem>& outItems) noexcept;
/// Classify an empty raster operation against the entire extraction before any camera test.
[[nodiscard]] ScenePassDecision ClassifyEmptyPass(const SceneRoleRules& rules,
                                                  const SceneMemberTable& table,
                                                  foundation::usize index,
                                                  const content::render_graph_format::Pass& pass) noexcept;
/// Whether a raster pass without draws leaves every attachment as it found it, so skipping it is unobservable: each
/// aspect either loads its contents or is discarded afterwards. A clear is work and always runs.
[[nodiscard]] bool IsDeadWithoutDraws(const content::render_graph_format::Pass& pass) noexcept;
} // namespace ludus::graphics::renderer::internal
