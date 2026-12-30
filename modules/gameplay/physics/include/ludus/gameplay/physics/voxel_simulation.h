#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/content/voxel/voxel_mesh.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/rigid_world.h>

#include <string_view>

/// @file
/// Rigid bodies on one editable voxel grid: per-chunk static triangle-mesh colliders cooked from the chunk mesh
/// product, and edits that publish cells, meshes and colliders together.
///
/// The design is in docs/architecture/voxel-worlds.md, "Collide in Play"; usage is in
/// docs/modules/content/voxel.md, "Collide with edited cells".

namespace ludus::gameplay::voxel
{
/// Most bodies a VoxelSimulation admits.
inline constexpr foundation::uint32 MAX_VOXEL_BODIES = 4096;
/// Default body capacity of a VoxelSimulation.
inline constexpr foundation::uint32 DEFAULT_VOXEL_BODIES = 64;

/// Outcome of a VoxelSimulation operation. Every failure except Faulted leaves the simulation unchanged.
enum class VoxelSimulationStatus : foundation::uint8
{
    Success,         ///< The operation completed.
    InvalidArgument, ///< A setting, body description or ray is outside its documented range.
    InvalidGrid,     ///< The voxel grid fails content::voxel::ValidateVoxelGrid.
    /// The grid's placement is singular, sheared, or reaches beyond physics::collision::MAX_COORDINATE_METERS.
    UnsupportedPlacement,
    /// The call does not fit the current phase: not initialized, initialized twice, or an edit is staged.
    InvalidPhase,
    InvalidEdit,      ///< The edit request changes nothing or fails; VoxelEditOutcome::Edit says why.
    Occupied,         ///< Filled cells would overlap a body or the character, or a new body would overlap a surface.
    CapacityExceeded, ///< The body capacity or a physics limit is reached.
    InvalidBody,      ///< The handle names no live body.
    AllocationFailed, ///< Storage could not be allocated.
    CollisionFailed,  ///< The collision world refused geometry or a query.
    Faulted,          ///< A tick failed after it began. Only reads remain; initialize a new simulation.
};

/// Cause and next step for a failure, in one sentence for a player or tool. Empty for Success.
[[nodiscard]] std::string_view DescribeVoxelSimulationFailure(VoxelSimulationStatus status) noexcept;

/// Fixed settings of a VoxelSimulation.
struct VoxelSimulationSettings final
{
    /// Object space of the grid, in metres, to world metres. Rotation, mirroring and per-axis scale are accepted;
    /// shear is not, because a sheared cell is not a box.
    foundation::math::Affine3 ObjectToWorld{};
    /// Bodies that can exist at once, in [1, MAX_VOXEL_BODIES].
    foundation::uint32 MaxBodies = DEFAULT_VOXEL_BODIES;
    /// Fixed tick in seconds, within RigidWorld's limits. Match it to the loop that calls TryStep.
    foundation::float64 TickSeconds = physics::rigid::DEFAULT_TICK_SECONDS;
};

/// A dynamic body to drop into the grid.
struct VoxelBodyDescription final
{
    /// Sphere, box or capsule, in metres. Hulls are not accepted.
    physics::collision::ConvexShape Shape{};
    foundation::math::Vector3d PositionWorld{};      ///< Body origin in world metres.
    foundation::math::Quaternion OrientationWorld{}; ///< Unit rotation from body to world axes.
    foundation::math::Vector3d VelocityWorld{};      ///< Initial linear velocity in metres per second.
    /// Uniform density in kilograms per cubic metre; positive.
    foundation::float64 DensityKilogramsPerCubicMetre = physics::rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    foundation::uint64 Binding = 0; ///< Opaque game value copied into the body's state.
};

/// World-axis-aligned box of a character that edits must not fill, for example WalkingController::GetBodyBox.
struct VoxelCharacterBox final
{
    foundation::math::Vector3d CenterWorld{};       ///< Box centre in world metres.
    foundation::math::Vector3d HalfExtentsMetres{}; ///< Positive half size along each world axis.
};

/// What an edit did, or why it was refused.
struct VoxelEditOutcome final
{
    VoxelSimulationStatus Status = VoxelSimulationStatus::Success; ///< Overall result.
    content::voxel::VoxelResult Edit{};                            ///< Cell edit result, for InvalidEdit.
    foundation::uint64 Revision = 0;                ///< Revision the edit has, or would have, once published.
    foundation::usize ChangedCellCount = 0;         ///< Cells whose material changed.
    foundation::usize RebuiltMeshCount = 0;         ///< Chunk meshes rebuilt for drawing.
    foundation::usize RebuiltColliderCount = 0;     ///< Chunk colliders rebuilt; zero when only materials change.
    foundation::usize RebuiltColliderTriangles = 0; ///< Triangles in the rebuilt colliders.
};

/// Collision surface of one chunk in world space, for a consumer that keeps its own static geometry, such as a
/// traversal::WalkingController group per chunk.
struct VoxelChunkSurface final
{
    foundation::usize Chunk = 0; ///< Linear chunk index (content::voxel::GetVoxelChunkLinearIndex).
    /// Chunk corners, welded by lattice position; corners of neighbouring chunks follow the chunk's own.
    foundation::Array<foundation::math::Vector3> PositionsWorld;
    /// The chunk's triangles, outward faces counter-clockwise. Empty when the chunk has no exposed face.
    foundation::Array<foundation::uint32> Indices;
    /// Triangles of neighbouring chunks that touch this one, for physics::collision::TriangleMeshSource.
    foundation::Array<foundation::uint32> NeighbourIndices;
};

/// First voxel face along a ray, from the published colliders.
struct VoxelSurfaceHit final
{
    bool IsHit = false;                         ///< Whether a face lies within the distance limit.
    content::voxel::VoxelCellCoordinate Cell{}; ///< Cell that owns the face; zero without a hit.
    content::voxel::VoxelFace Face = content::voxel::VoxelFace::None; ///< The face hit.
    foundation::uint16 Material = 0;            ///< Palette index of the cell; zero without a hit.
    foundation::float64 DistanceMetres = 0;     ///< Distance along the ray.
    foundation::math::Vector3d PositionWorld{}; ///< Hit point in world metres.
};

/// Bodies over one editable voxel grid, advanced by a fixed tick.
///
/// Each chunk with exposed faces is one static triangle-mesh collider. Chunk borders are cooked with their
/// neighbours' triangles, so a body slides over a chunk seam as over any interior cell edge.
///
/// An edit has two steps. TryStageEdit changes the cells, builds the touched chunk meshes and cooks the touched
/// colliders without publishing them; PublishEdit then shows all of them under one revision, or DiscardEdit restores
/// the cells. Bodies that rested on a replaced chunk wake, so removing their support lets them fall.
///
/// The declared rule for adding cells where something stands is rejection: an edit whose filled cells would overlap a
/// body or the character fails with Occupied and changes nothing. Bodies are never pushed.
///
/// Bodies collide with the grid and each other. They do not collide with the character or with other World geometry.
/// A body more than VOXEL_FALL_LIMIT_METRES below the grid is removed.
///
/// All calls happen on one owner thread, between ticks. The simulation owns the grid.
class VoxelSimulation final
{
public:
    /// Start empty. Nothing is allocated before TryInitialize.
    VoxelSimulation() noexcept;
    /// Release bodies, then colliders and geometry.
    ~VoxelSimulation() noexcept;
    /// Not copyable: the grid and its bodies have one owner.
    VoxelSimulation(const VoxelSimulation&) = delete;
    /// Not copyable: the grid and its bodies have one owner.
    VoxelSimulation& operator=(const VoxelSimulation&) = delete;

    /// Take a grid, build every chunk mesh and cook every chunk collider as revision 1.
    /// @param grid Grid to own; moved from only on success.
    /// @param settings Placement, body capacity and tick.
    /// @return Success; InvalidPhase when already initialized; InvalidArgument for the settings; InvalidGrid;
    /// UnsupportedPlacement; CapacityExceeded; AllocationFailed; or CollisionFailed.
    [[nodiscard]] VoxelSimulationStatus TryInitialize(content::voxel::VoxelGrid&& grid,
                                                      const VoxelSimulationSettings& settings) noexcept;

    /// Apply an edit to the cells and prepare its chunk meshes and colliders without publishing them.
    ///
    /// Until PublishEdit or DiscardEdit, bodies, rays and GetMeshes keep the published revision, GetGrid holds the
    /// edited cells, and TryStep, body changes and another edit fail with InvalidPhase.
    /// @param request Cells to add, remove or paint.
    /// @param characterOrNull Character that filled cells must not overlap, or null.
    /// @return Success, or why the edit was refused with nothing changed: InvalidPhase, InvalidEdit, Occupied,
    /// InvalidArgument for the character box, AllocationFailed or CollisionFailed.
    [[nodiscard]] VoxelEditOutcome TryStageEdit(const content::voxel::VoxelEditRequest& request,
                                                const VoxelCharacterBox* characterOrNull = nullptr) noexcept;
    /// Surfaces of the staged edit's rebuilt colliders, in ascending chunk index. Empty when no edit is staged or
    /// only materials changed. The view expires at PublishEdit or DiscardEdit.
    [[nodiscard]] foundation::BorrowedView<const VoxelChunkSurface> GetStagedSurfaces() const noexcept;
    /// Chunk meshes of the staged edit, or null when no edit is staged. Give them to a
    /// content::voxel::VoxelMaterialMeshCache to draw the edit with the revision that PublishEdit publishes. The
    /// pointer expires at PublishEdit or DiscardEdit.
    [[nodiscard]] const content::voxel::VoxelChunkMeshUpdate* GetStagedMeshesOrNull() const noexcept;
    /// Publish the staged cells, meshes and colliders under the next revision.
    /// @return Success; InvalidPhase without a staged edit; or Faulted if a collision world is unusable.
    [[nodiscard]] VoxelSimulationStatus PublishEdit() noexcept;
    /// Restore the cells of the staged edit. The published revision never changed.
    /// @return Success, or InvalidPhase without a staged edit.
    VoxelSimulationStatus DiscardEdit() noexcept;
    /// Stage and publish in one call, for a grid whose colliders have no other consumer.
    [[nodiscard]] VoxelEditOutcome TryEdit(const content::voxel::VoxelEditRequest& request,
                                           const VoxelCharacterBox* characterOrNull = nullptr) noexcept;

    /// Create a dynamic body.
    /// @param description Shape, pose, velocity and density.
    /// @param outBody Receives the handle on success; unchanged on failure.
    /// @return Success; InvalidPhase; InvalidArgument; Occupied when the body would overlap a voxel surface, another
    /// body or the inside of a filled cell; CapacityExceeded; CollisionFailed; or Faulted.
    [[nodiscard]] VoxelSimulationStatus TryAddBody(const VoxelBodyDescription& description,
                                                   physics::rigid::BodyHandle& outBody) noexcept;
    /// Remove a body. @return Success; InvalidPhase; InvalidBody; or Faulted.
    [[nodiscard]] VoxelSimulationStatus TryRemoveBody(physics::rigid::BodyHandle body) noexcept;
    /// Read a body's state after the last tick. @return Success or InvalidBody, which leaves `outState` unchanged.
    [[nodiscard]] VoxelSimulationStatus TryGetBody(physics::rigid::BodyHandle body,
                                                   physics::rigid::BodyState& outState) const noexcept;
    /// Bodies in creation order, without those removed. The view expires at the next body change or tick.
    [[nodiscard]] foundation::BorrowedView<const physics::rigid::BodyHandle> GetBodies() const noexcept;
    /// Advance every body by one fixed tick. Contact storage grows when a tick needs more.
    /// @return Success; InvalidPhase; CapacityExceeded or AllocationFailed when contact storage cannot grow, with the
    /// tick not taken; or Faulted.
    [[nodiscard]] VoxelSimulationStatus TryStep() noexcept;

    /// Find the first voxel face along a ray through the published colliders. Faces are hit from outside their cell.
    /// @param originWorld Finite start in world metres.
    /// @param directionWorld Unit direction.
    /// @param maxDistanceMetres Inclusive limit, within physics::collision::MAX_QUERY_DISTANCE_METERS.
    /// @param outHit Receives the hit or a miss; unchanged on failure.
    /// @return Success; InvalidPhase while an edit is staged or before initialization; InvalidArgument.
    [[nodiscard]] VoxelSimulationStatus Raycast(foundation::math::Vector3d originWorld,
                                                foundation::math::Vector3d directionWorld,
                                                foundation::float64 maxDistanceMetres,
                                                VoxelSurfaceHit& outHit) noexcept;

    /// Build the published collision surface of one chunk.
    /// @param chunk Linear chunk index below GetMeshes().GetLinearChunkCount().
    /// @param outSurface Receives the surface; unchanged on failure.
    /// @return Success; InvalidPhase; InvalidArgument; or AllocationFailed.
    [[nodiscard]] VoxelSimulationStatus TryBuildSurface(foundation::usize chunk,
                                                        VoxelChunkSurface& outSurface) const noexcept;

    /// Whether TryInitialize succeeded.
    [[nodiscard]] bool IsInitialized() const noexcept;
    /// Whether an edit is staged and not yet published or discarded.
    [[nodiscard]] bool HasStagedEdit() const noexcept;
    /// Revision shared by the published cells, meshes and colliders; zero before initialization.
    [[nodiscard]] foundation::uint64 GetRevision() const noexcept;
    /// Completed ticks.
    [[nodiscard]] foundation::uint64 GetTick() const noexcept;
    /// Canonical cells; a staged edit's cells are already applied. @pre IsInitialized.
    [[nodiscard]] const content::voxel::VoxelGrid& GetGrid() const noexcept;
    /// Published chunk meshes, the drawing product of GetRevision. @pre IsInitialized.
    [[nodiscard]] const content::voxel::VoxelChunkMeshCache& GetMeshes() const noexcept;
    /// Fingerprint of the rigid state, for same-build comparison. Zero before initialization.
    [[nodiscard]] foundation::uint64 ComputeStateHash() const noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mStateOrNull;
};

/// Distance below the lowest point of the grid at which VoxelSimulation::TryStep removes a body, in metres.
inline constexpr foundation::float64 VOXEL_FALL_LIMIT_METRES = 100.0;
} // namespace ludus::gameplay::voxel
