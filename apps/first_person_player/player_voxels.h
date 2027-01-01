#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/content/voxel/voxel_material_mesh_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/physics/voxel_simulation.h>
#include <ludus/gameplay/playable_world/playable_voxel.h>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "../cooked_scene/cooked_scene.h"

namespace ludus::first_person
{
/// What one edit of a Play voxel grid did and how long its stages took.
struct PlayerVoxelEdit final
{
    foundation::uint64 Tick = 0;             ///< Session tick the edit was made on.
    foundation::usize Grid = 0;              ///< Grid index in snapshot order.
    gameplay::voxel::VoxelEditOutcome Edit;  ///< Status, revision and rebuilt chunk counts.
    foundation::float64 RebuildSeconds = 0;  ///< Cell edit, chunk meshes and body colliders, up to the staged edit.
    foundation::float64 ColliderSeconds = 0; ///< Request to published colliders of both the bodies and the player,
                                             ///< including the draw faces staged between them.
    foundation::float64 DrawSeconds = 0;     ///< Draw geometry published after the colliders. The whole edit takes
                                             ///< ColliderSeconds + DrawSeconds.
    foundation::float64 RendererSeconds = 0; ///< The renderer's next Update, which PlayerVoxelRecord::RecordUpdate
                                             ///< adds. Edits of one tick share it.
};

/// Collidable voxel grids of one mounted Play World: cells, colliders, draw geometry and dropped boxes.
///
/// An edit publishes the cells, the colliders of the player and the boxes, and the draw geometry under one revision,
/// on the simulation thread and before the next tick. An edit that would fill cells a body or the player occupies is
/// rejected and changes nothing. See docs/architecture/voxel-worlds.md, "Collide in Play".
class PlayerVoxels final
{
public:
    /// Boxes a World can hold at once.
    static constexpr foundation::usize MAX_BOXES = 16;

    /// Take the cells of the snapshot's grids and cook their colliders. Call once, before Open.
    /// @param inoutGrids Grids of the decoded snapshot. Their cells move here; entities and placements stay.
    /// @param firstColliderGroup First free nonzero collider group of the player's walking controller.
    /// @return False for a grid the physics cannot place or without memory; GetFailure then names the cause.
    [[nodiscard]] bool TryInitialize(foundation::Array<PlayerVoxelGrid>& inoutGrids,
                                     foundation::uint32 firstColliderGroup) noexcept;
    /// Append every chunk's surface as player collision, one collider group per chunk.
    /// The appended views borrow this object until ReleaseColliders.
    [[nodiscard]] bool
    TryAppendColliders(foundation::Array<gameplay::traversal::StaticColliderInstance>& inoutInstances) noexcept;
    /// Free the surfaces that TryAppendColliders lent once the walking controller has cooked them.
    void ReleaseColliders() noexcept;
    /// Reserve draw items and materials for palette entries that no cell uses yet and for dropped boxes, so an edit
    /// never changes the size of the scene's tables. The scene then borrows the meshes of colliding grids from this
    /// object. Call after the scene is built and before its first frame.
    [[nodiscard]] bool Open(foundation::BorrowedView<const PlayerVoxelGrid> grids,
                            cooked_scene::CookedSceneInputs& inoutScene) noexcept;

    /// Step every box by one session tick. False after a physics fault; the World must be prepared again.
    [[nodiscard]] bool AdvanceTick() noexcept;
    /// Apply one box edit to a grid and publish it to the boxes, the player and the scene.
    /// @param tick Session tick, recorded with the outcome.
    /// @param grid Grid index in snapshot order.
    /// @param request Cells and palette index to change.
    /// @param inoutWalk The player's walking controller, which holds this object's collider groups.
    /// @param inoutScene The scene passed to Open. Its geometry changes together with GetRevision.
    /// @return The outcome. Every status other than Success leaves collision, cells and the scene unchanged, except
    /// Faulted, after which AdvanceTick returns false.
    [[nodiscard]] PlayerVoxelEdit TryEdit(foundation::uint64 tick,
                                          foundation::usize grid,
                                          const content::voxel::VoxelEditRequest& request,
                                          gameplay::traversal::WalkingController& inoutWalk,
                                          cooked_scene::CookedSceneInputs& inoutScene) noexcept;
    /// Drop a box that collides with one grid and with that grid's other boxes. It does not meet the player or other
    /// Static Colliders.
    /// @param grid Grid index in snapshot order.
    /// @param centerWorld Box centre in World metres.
    /// @param halfExtentsMetres Half the box size along each axis.
    /// @param velocityWorld Initial velocity in metres per second.
    [[nodiscard]] gameplay::voxel::VoxelSimulationStatus
    TryDropBox(foundation::usize grid,
               foundation::math::Vector3d centerWorld,
               foundation::math::Vector3d halfExtentsMetres,
               foundation::math::Vector3d velocityWorld = {}) noexcept;
    /// Place the boxes' draw items at their simulated poses.
    /// @return True when an item moved, appeared or disappeared, so the renderer needs new instances.
    [[nodiscard]] bool SyncBoxes(cooked_scene::CookedSceneInputs& inoutScene) noexcept;

    /// Geometry generation of the scene, consumed by the render graph. It grows by one with every published edit.
    [[nodiscard]] foundation::uint64 GetRevision() const noexcept;
    [[nodiscard]] foundation::usize GetGridCount() const noexcept;
    /// Simulation of one grid, for ray casts and body states. Null for an index past GetGridCount.
    [[nodiscard]] gameplay::voxel::VoxelSimulation* GetSimulationOrNull(foundation::usize grid) noexcept;
    /// Why TryInitialize failed.
    [[nodiscard]] gameplay::voxel::VoxelSimulationStatus GetFailure() const noexcept;
    /// Boxes in drop order. A box that fell out of the World keeps its last pose and is no longer alive.
    struct Box final
    {
        foundation::usize Grid = 0;
        physics::rigid::BodyHandle Body{};
        foundation::math::Vector3d HalfExtentsMetres{};
        physics::rigid::BodyState State{};
        bool IsAlive = false;
    };
    [[nodiscard]] foundation::BorrowedView<const Box> GetBoxes() const noexcept;

private:
    /// Draw item of one palette material.
    struct PaletteItem final
    {
        foundation::uint16 Material = 0;
        foundation::usize Item = 0;
        foundation::usize Mesh = 0;
        foundation::uint64 Identity = 0; ///< Names the material's mesh to the renderer.
        /// Changed runs of the mesh, which the scene borrows.
        // Explicit defaults keep designated initializers warning-clean.
        // NOLINTNEXTLINE(readability-redundant-member-init)
        foundation::Array<graphics::renderer::RenderGraphMeshRange> Corners{};
        // NOLINTNEXTLINE(readability-redundant-member-init)
        foundation::Array<graphics::renderer::RenderGraphMeshRange> Indices{};
    };
    struct Grid final
    {
        gameplay::voxel::VoxelSimulation Simulation;
        foundation::uint32 FirstGroup = 0;
        foundation::math::Affine3 CellToWorld{};
        foundation::Array<PaletteItem> Items;
        content::voxel::VoxelMaterialMeshCache
            Meshes; ///< Draw meshes of the published revision. The scene borrows them.
    };

    [[nodiscard]] bool addItem(foundation::usize mesh,
                               foundation::uint32 material,
                               cooked_scene::CookedSceneInputs& inoutScene,
                               foundation::usize& outItem) noexcept;
    [[nodiscard]] bool addPaletteItems(const PlayerVoxelGrid& source,
                                       Grid& inoutGrid,
                                       cooked_scene::CookedSceneInputs& inoutScene) noexcept;
    /// Point the scene's meshes at the grid's current ones, which move when their storage grows, and list their recent
    /// changes.
    static void bindMeshes(Grid& inoutGrid, cooked_scene::CookedSceneInputs& inoutScene) noexcept;

    foundation::Array<foundation::UniquePtr<Grid>> mGrids;
    foundation::Array<gameplay::voxel::VoxelChunkSurface> mLentSurfaces;
    /// Material of every added item. Items point here, so its size is fixed before the first one is added.
    foundation::Array<foundation::uint32> mMaterialBindings;
    foundation::usize mUsedBindings = 0;
    foundation::usize mCubeMesh = 0;
    foundation::usize mFirstBoxItem = 0;
    foundation::usize mBoxItemCount = 0;
    foundation::Array<Box> mBoxes;
    foundation::uint64 mRevision = 0;
    bool mHasFailed = false;
    gameplay::voxel::VoxelSimulationStatus mFailure = gameplay::voxel::VoxelSimulationStatus::Success;
};
} // namespace ludus::first_person
