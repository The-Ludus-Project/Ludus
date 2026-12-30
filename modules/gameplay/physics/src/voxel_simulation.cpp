#include <ludus/gameplay/physics/voxel_simulation.h>

#include <ludus/foundation/base/core.h>

#include <ludus/content/voxel_format/limits.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/triangle_mesh.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/solver.h>

#include <new>

namespace ludus::gameplay::voxel
{
using namespace foundation;
namespace collision = physics::collision;
namespace rigid = physics::rigid;
namespace content_voxel = content::voxel;
namespace voxel_format = content::voxel_format;
using content_voxel::VoxelCellChange;
using content_voxel::VoxelCellCoordinate;
using content_voxel::VoxelChunkCoordinate;
using content_voxel::VoxelChunkMesh;
using content_voxel::VoxelFace;
using content_voxel::VoxelGrid;
using Status = VoxelSimulationStatus;

namespace
{
constexpr uint32 VOXEL_CATEGORY = 1U << 0U;
constexpr uint32 BODY_CATEGORY = 1U << 1U;
constexpr uint32 CHARACTER_CATEGORY = 1U << 2U;

constexpr uint32 TRIANGLE_CORNER_COUNT = 3;
constexpr uint32 BOX_CORNER_COUNT = 8;
constexpr int32 CHUNK_EDGE = static_cast<int32>(voxel_format::CHUNK_EDGE_CELLS);
/// Lattice corners along one edge of a chunk and one cell beyond it on both sides.
constexpr usize LATTICE_EDGE_CORNERS = static_cast<usize>(CHUNK_EDGE) + 3;
constexpr usize LATTICE_CORNERS = LATTICE_EDGE_CORNERS * LATTICE_EDGE_CORNERS * LATTICE_EDGE_CORNERS;
constexpr uint32 NO_VERTEX = ~uint32{0};
constexpr uint32 NO_STAGED_MESH = ~uint32{0};
constexpr uint32 NO_CELL = ~uint32{0};

/// A filled cell may reach this far into an occupant before the edit is rejected, in metres: more than the
/// character's collision skin and a resting contact's penetration, so cells beside an occupant stay editable.
constexpr float64 OCCUPANCY_TOLERANCE_METRES = 0.01;
/// Bound of the same tolerance as a fraction of the cell, so that small cells still count.
constexpr float64 OCCUPANCY_TOLERANCE_CELLS = 0.25;
/// Largest deviation of the placement's axes from right angles, as a cosine.
constexpr float32 MAX_PLACEMENT_SHEAR = 1.0e-4F;

/// Contact pairs reserved per body: a box corner region can touch eight chunks. TryStep grows them when needed.
constexpr uint32 INITIAL_PAIRS_PER_BODY = 8;
constexpr uint32 INITIAL_POINTS_PER_PAIR = 4;
/// Each step can exhaust the pair, point, row and island tables in turn.
constexpr uint32 MAX_CONTACT_GROWTH_ATTEMPTS = 8;

/// Inclusive cell range still to be tested for occupants.
struct CellRange final
{
    VoxelCellCoordinate Minimum{};
    VoxelCellCoordinate Maximum{};
};
/// Halving the longest axis of a 2048³ grid ends after 33 levels, with one pending sibling per level.
constexpr usize MAX_PENDING_RANGES = 64;

struct LatticeCorner final
{
    int32 X = 0;
    int32 Y = 0;
    int32 Z = 0;
};

LatticeCorner GetLatticeCorner(math::Vector3 positionGrid) noexcept
{
    return
    {
        .X = static_cast<int32>(positionGrid.X),
        .Y = static_cast<int32>(positionGrid.Y),
        .Z = static_cast<int32>(positionGrid.Z),
    };
}

bool IsInRange(int32 value, int32 minimum, int32 maximum) noexcept
{
    return value >= minimum && value <= maximum;
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

Status ConvertStatus(rigid::Status status) noexcept
{
    switch (status)
    {
        case rigid::Status::Success:
            return Status::Success;
        case rigid::Status::InvalidArgument:
        case rigid::Status::NonFiniteInput:
        case rigid::Status::OutOfRange:
        case rigid::Status::InvalidMassProperties:
        case rigid::Status::DegenerateShape:
        case rigid::Status::Unsupported:
            return Status::InvalidArgument;
        case rigid::Status::CapacityExceeded:
        case rigid::Status::IdentityExhausted:
            return Status::CapacityExceeded;
        case rigid::Status::AllocationFailure:
            return Status::AllocationFailed;
        case rigid::Status::InvalidHandle:
            return Status::InvalidBody;
        case rigid::Status::Faulted:
            return Status::Faulted;
        default:
            return Status::CollisionFailed;
    }
}

Status ConvertStatus(collision::Status status) noexcept
{
    switch (status)
    {
        case collision::Status::Success:
            return Status::Success;
        case collision::Status::InvalidArgument:
        case collision::Status::NonFiniteInput:
        case collision::Status::OutOfRange:
            return Status::InvalidArgument;
        case collision::Status::CapacityExceeded:
            return Status::CapacityExceeded;
        case collision::Status::AllocationFailure:
            return Status::AllocationFailed;
        default:
            return Status::CollisionFailed;
    }
}

VoxelFace GetFace(math::Vector3 normalGrid) noexcept
{
    if (normalGrid.X != 0.0F)
    {
        return normalGrid.X < 0.0F ? VoxelFace::NegativeX : VoxelFace::PositiveX;
    }
    if (normalGrid.Y != 0.0F)
    {
        return normalGrid.Y < 0.0F ? VoxelFace::NegativeY : VoxelFace::PositiveY;
    }
    return normalGrid.Z < 0.0F ? VoxelFace::NegativeZ : VoxelFace::PositiveZ;
}
} // namespace

std::string_view DescribeVoxelSimulationFailure(VoxelSimulationStatus status) noexcept
{
    switch (status)
    {
        case Status::Success:
            return {};
        case Status::InvalidArgument:
            return "A value is outside its documented range. Correct the body, ray or settings and try again.";
        case Status::InvalidGrid:
            return "The voxel grid is not valid. Cook the voxel asset again.";
        case Status::UnsupportedPlacement:
            return "The Voxel Grid's transform is singular, sheared or too far from the World origin. Remove the shear "
                   "from its parents, use a nonzero scale, or move it closer.";
        case Status::InvalidPhase:
            return "The voxel simulation is not ready for this call. Publish or discard the staged edit first.";
        case Status::InvalidEdit:
            return "The edit changes no cell or is not valid. Choose other cells or another material.";
        case Status::Occupied:
            return "A body or the character stands where cells would be filled. Move it away or choose other cells.";
        case Status::CapacityExceeded:
            return "The voxel simulation is full. Remove a body or raise MaxBodies.";
        case Status::InvalidBody:
            return "The body no longer exists.";
        case Status::AllocationFailed:
            return "There is not enough memory for the collision data. Close other work or use a smaller grid.";
        case Status::CollisionFailed:
            return "The collision surfaces could not be built. Use a larger cell size or move the grid closer to the "
                   "World origin.";
        case Status::Faulted:
            return "A physics tick failed. Restart Play.";
    }
    return "Unknown voxel simulation failure.";
}

struct VoxelSimulation::State final
{
    /// A cooked chunk collider waiting for PublishEdit. An uncooked mesh means that the chunk has no exposed face.
    struct StagedCollider final
    {
        usize Chunk = 0;
        collision::TriangleMesh Mesh;
        Array<uint32> TriangleVertices; ///< Becomes the chunk's entry in ColliderTriangles.
    };

    /// Everything one edit prepared.
    struct StagedEdit final
    {
        content_voxel::VoxelEditPatch Patch;
        content_voxel::VoxelChunkMeshUpdate Meshes;
        Array<StagedCollider> Colliders;
        Array<VoxelChunkSurface> Surfaces;
    };

    VoxelGrid Grid;
    content_voxel::VoxelChunkMeshCache Meshes;
    math::Affine3 GridToWorld{};
    /// Rotation of a cell's box; a mirrored placement flips one axis, which leaves the box unchanged.
    math::Quaternion CellOrientationWorld{};
    /// Edge lengths of one cell in world metres.
    math::Vector3d CellMetres{};
    float64 LowestWorldY = 0;
    bool IsMirrored = false;
    bool IsFaulted = false;
    bool IsEditStaged = false;

    // The world refers to the store, so it is declared later and destroyed first.
    collision::GeometryStore Store;
    rigid::RigidWorld World;
    Array<rigid::BodyHandle> ChunkBodies; ///< Static body per chunk; a null handle for a chunk without faces.
    /// Per chunk, the chunk mesh's indices when its collider was cooked. Painting groups the drawn triangles by their
    /// new materials but keeps the vertices and the collider, so a ray hit reads its triangle here.
    Array<Array<uint32>> ColliderTriangles;
    Array<rigid::BodyHandle> Bodies; ///< Dynamic bodies in creation order.
    uint32 MaxBodies = 0;
    uint64 Revision = 0;
    uint64 Tick = 0;

    StagedEdit Staged;
    Array<uint32> StagedMeshSlots; ///< Per chunk, its entry in Staged.Meshes, or NO_STAGED_MESH.

    [[nodiscard]] Status SetPlacement(const math::Affine3& objectToWorld) noexcept;
    [[nodiscard]] VoxelChunkCoordinate GetCoordinate(usize chunk) const noexcept;
    [[nodiscard]] const VoxelChunkMesh& GetMesh(const VoxelChunkCoordinate& chunk) const noexcept;
    [[nodiscard]] Status BuildSurface(usize chunk, VoxelChunkSurface& outSurface) const noexcept;
    [[nodiscard]] static Status CookSurface(const VoxelChunkSurface& surface,
                                            collision::TriangleMesh& outMesh) noexcept;
    /// Build and cook the collider of inoutCollider.Chunk from the current or staged cells.
    [[nodiscard]] Status PrepareCollider(StagedCollider& inoutCollider, VoxelChunkSurface& outSurface) const noexcept;
    [[nodiscard]] Status PublishCollider(StagedCollider& inoutCollider) noexcept;
    [[nodiscard]] Status CollectColliderChunks(Array<usize>& outChunks) const noexcept;
    [[nodiscard]] Status PrepareEdit(VoxelEditOutcome& inoutOutcome) noexcept;
    [[nodiscard]] Status FindOccupant(const content_voxel::VoxelEditRequest& request,
                                      const VoxelCharacterBox* characterOrNull) noexcept;
    [[nodiscard]] Status
    FindOverlap(const collision::CollisionReadView& view, const CellRange& range, bool& outHasOverlap) const noexcept;
    [[nodiscard]] Status TestCells(const content_voxel::VoxelCellBox& box) noexcept;
    [[nodiscard]] VoxelCellCoordinate FindCell(math::Vector3d positionWorld) const noexcept;
    void ClearStaged() noexcept;
    void RemoveFallenBodies() noexcept;
};

Status VoxelSimulation::State::SetPlacement(const math::Affine3& objectToWorld) noexcept
{
    if (math::IsFinite(objectToWorld) == false)
    {
        return Status::UnsupportedPlacement;
    }
    // Matches the mesh-to-world transform that draws the chunk meshes, so surfaces and pictures share corners.
    const float32 cellMetres =
        static_cast<float32>(static_cast<float64>(Grid.CellSizeMicrometres) / voxel_format::CELL_SIZE_UNITS_PER_METRE);
    math::Affine3 scale{};
    scale.Columns[0].X = cellMetres;
    scale.Columns[1].Y = cellMetres;
    scale.Columns[2].Z = cellMetres;
    GridToWorld = math::Compose(objectToWorld, scale);
    CellMetres = {math::Length(Widen(GridToWorld.Columns[0])),
                  math::Length(Widen(GridToWorld.Columns[1])),
                  math::Length(Widen(GridToWorld.Columns[2]))};
    if (math::IsFinite(CellMetres) == false || CellMetres.X <= 0 || CellMetres.Y <= 0 || CellMetres.Z <= 0)
    {
        return Status::UnsupportedPlacement;
    }
    const math::Vector3 axisX = GridToWorld.Columns[0] * static_cast<float32>(1.0 / CellMetres.X);
    const math::Vector3 axisY = GridToWorld.Columns[1] * static_cast<float32>(1.0 / CellMetres.Y);
    const math::Vector3 axisZ = GridToWorld.Columns[2] * static_cast<float32>(1.0 / CellMetres.Z);
    IsMirrored = math::Dot(math::Cross(axisX, axisY), axisZ) < 0.0F;
    const math::Matrix3 basis{{IsMirrored == true ? axisX * -1.0F : axisX, axisY, axisZ}};
    if (math::TryToRotation(basis, { .OrthoTolerance = MAX_PLACEMENT_SHEAR }, CellOrientationWorld) !=
        math::MathStatus::Success)
    {
        return Status::UnsupportedPlacement;
    }
    LowestWorldY = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    for (uint32 corner = 0; corner < BOX_CORNER_COUNT; ++corner)
    {
        const math::Vector3 cornerGrid{(corner & 1U) != 0 ? static_cast<float32>(Grid.SizeX) : 0.0F,
                                       (corner & 2U) != 0 ? static_cast<float32>(Grid.SizeY) : 0.0F,
                                       (corner >> 2U) != 0 ? static_cast<float32>(Grid.SizeZ) : 0.0F};
        const math::Vector3 cornerWorld = math::TransformPoint(GridToWorld, cornerGrid);
        if (math::IsFinite(cornerWorld) == false || math::Abs(cornerWorld.X) > collision::MAX_COORDINATE_METERS ||
            math::Abs(cornerWorld.Y) > collision::MAX_COORDINATE_METERS ||
            math::Abs(cornerWorld.Z) > collision::MAX_COORDINATE_METERS)
        {
            return Status::UnsupportedPlacement;
        }
        LowestWorldY = math::Min(LowestWorldY, static_cast<float64>(cornerWorld.Y));
    }
    return Status::Success;
}

VoxelChunkCoordinate VoxelSimulation::State::GetCoordinate(usize chunk) const noexcept
{
    const VoxelChunkCoordinate counts = Meshes.GetChunkCounts();
    const usize layer = usize{counts.X} * counts.Y;
    return
    {
        .X = static_cast<uint32>(chunk % counts.X),
        .Y = static_cast<uint32>(chunk % layer / counts.X),
        .Z = static_cast<uint32>(chunk / layer),
    };
}

const VoxelChunkMesh& VoxelSimulation::State::GetMesh(const VoxelChunkCoordinate& chunk) const noexcept
{
    const usize index = content_voxel::GetVoxelChunkLinearIndex(Meshes.GetChunkCounts(), chunk);
    const uint32 slot = StagedMeshSlots[index];
    if (slot != NO_STAGED_MESH)
    {
        return Staged.Meshes.Meshes[slot];
    }
    return *Meshes.GetChunkMeshOrNull(chunk);
}

// Triangles of the 26 neighbours that touch the chunk's closed box join the surface as neighbour triangles. Every
// face at a corner of the chunk belongs to a cell beside that corner, so each of the chunk's edges and corners is
// classified with all the faces that meet there.
Status VoxelSimulation::State::BuildSurface(usize chunk, VoxelChunkSurface& outSurface) const noexcept
{
    const VoxelChunkCoordinate counts = Meshes.GetChunkCounts();
    const VoxelChunkCoordinate center = GetCoordinate(chunk);
    VoxelChunkSurface surface;
    surface.Chunk = chunk;
    const VoxelChunkMesh& own = GetMesh(center);
    if (own.Indices.IsEmpty() == true)
    {
        outSurface = Move(surface);
        return Status::Success;
    }
    if (surface.Indices.TryEnsureCapacity(own.Indices.GetSize()) == false ||
        surface.PositionsWorld.TryEnsureCapacity(own.Vertices.GetSize()) == false)
    {
        return Status::AllocationFailed;
    }
    const LatticeCorner minimum
    {
        .X = static_cast<int32>(center.X) * CHUNK_EDGE,
        .Y = static_cast<int32>(center.Y) * CHUNK_EDGE,
        .Z = static_cast<int32>(center.Z) * CHUNK_EDGE,
    };
    StaticArray<uint32, LATTICE_CORNERS> vertices;
    for (uint32& vertex : vertices)
    {
        vertex = NO_VERTEX;
    }
    const auto addMesh = [&](const VoxelChunkMesh& mesh, bool isOwn) noexcept -> bool {
        Array<uint32>& indices = isOwn == true ? surface.Indices : surface.NeighbourIndices;
        for (usize first = 0; first < mesh.Indices.GetSize(); first += TRIANGLE_CORNER_COUNT)
        {
            StaticArray<math::Vector3, TRIANGLE_CORNER_COUNT> cornersGrid{};
            StaticArray<usize, TRIANGLE_CORNER_COUNT> slots{};
            bool isTouching = isOwn;
            bool isInLattice = true;
            for (uint32 corner = 0; corner < TRIANGLE_CORNER_COUNT; ++corner)
            {
                // Swap two corners of a mirrored grid's triangles so that their fronts stay outward.
                const uint32 source =
                    IsMirrored == true ? (TRIANGLE_CORNER_COUNT - corner) % TRIANGLE_CORNER_COUNT : corner;
                cornersGrid[corner] = mesh.Vertices[mesh.Indices[first + source]].PositionGrid;
                const LatticeCorner lattice = GetLatticeCorner(cornersGrid[corner]);
                const int32 x = lattice.X - minimum.X;
                const int32 y = lattice.Y - minimum.Y;
                const int32 z = lattice.Z - minimum.Z;
                isTouching =
                    isTouching == true || (IsInRange(x, 0, CHUNK_EDGE) == true && IsInRange(y, 0, CHUNK_EDGE) == true &&
                                           IsInRange(z, 0, CHUNK_EDGE) == true);
                isInLattice = isInLattice == true && IsInRange(x, -1, CHUNK_EDGE + 1) == true &&
                              IsInRange(y, -1, CHUNK_EDGE + 1) == true && IsInRange(z, -1, CHUNK_EDGE + 1) == true;
                if (isInLattice == true)
                {
                    slots[corner] = (static_cast<usize>(z + 1) * LATTICE_EDGE_CORNERS + static_cast<usize>(y + 1)) *
                                        LATTICE_EDGE_CORNERS +
                                    static_cast<usize>(x + 1);
                }
            }
            if (isTouching == false || isInLattice == false)
            {
                continue;
            }
            for (uint32 corner = 0; corner < TRIANGLE_CORNER_COUNT; ++corner)
            {
                uint32& vertex = vertices[slots[corner]];
                if (vertex == NO_VERTEX)
                {
                    vertex = static_cast<uint32>(surface.PositionsWorld.GetSize());
                    if (surface.PositionsWorld.TryAdd(math::TransformPoint(GridToWorld, cornersGrid[corner])) == false)
                    {
                        return false;
                    }
                }
                if (indices.TryAdd(vertex) == false)
                {
                    return false;
                }
            }
        }
        return true;
    };
    if (addMesh(own, true) == false)
    {
        return Status::AllocationFailed;
    }
    for (uint32 z = center.Z == 0 ? 0 : center.Z - 1; z <= center.Z + 1 && z < counts.Z; ++z)
    {
        for (uint32 y = center.Y == 0 ? 0 : center.Y - 1; y <= center.Y + 1 && y < counts.Y; ++y)
        {
            for (uint32 x = center.X == 0 ? 0 : center.X - 1; x <= center.X + 1 && x < counts.X; ++x)
            {
                const bool isCenter = x == center.X && y == center.Y && z == center.Z;
                if (isCenter == false && addMesh(GetMesh({ .X = x, .Y = y, .Z = z }), false) == false)
                {
                    return Status::AllocationFailed;
                }
            }
        }
    }
    outSurface = Move(surface);
    return Status::Success;
}

Status VoxelSimulation::State::CookSurface(const VoxelChunkSurface& surface, collision::TriangleMesh& outMesh) noexcept
{
    const collision::TriangleMeshCookResult cooked = collision::TriangleMesh::TryCook(
        {
            .PositionsMesh = surface.PositionsWorld.AsView(),
            .Indices = surface.Indices.AsView(),
            .NeighbourIndices = surface.NeighbourIndices.AsView(),
        },
        // Occupied cells are solid: the top of a step must not push down a body that stands beside the step.
        { .Sidedness = collision::TriangleSidedness::SolidBoundary },
        outMesh);
    if (cooked.Result == collision::Status::Success)
    {
        return Status::Success;
    }
    return cooked.Result == collision::Status::AllocationFailure ? Status::AllocationFailed : Status::CollisionFailed;
}

Status VoxelSimulation::State::PrepareCollider(StagedCollider& inoutCollider,
                                               VoxelChunkSurface& outSurface) const noexcept
{
    const Status built = BuildSurface(inoutCollider.Chunk, outSurface);
    if (built != Status::Success || outSurface.Indices.IsEmpty() == true)
    {
        return built;
    }
    if (inoutCollider.TriangleVertices.TryAddRange(GetMesh(GetCoordinate(inoutCollider.Chunk)).Indices.AsView()) ==
        false)
    {
        return Status::AllocationFailed;
    }
    return CookSurface(outSurface, inoutCollider.Mesh);
}

// The chunk's old collider is removed first, so its body, collider and shape slots are free for the new one.
Status VoxelSimulation::State::PublishCollider(StagedCollider& inoutCollider) noexcept
{
    const usize chunk = inoutCollider.Chunk;
    rigid::BodyHandle& body = ChunkBodies[chunk];
    ColliderTriangles[chunk].Swap(inoutCollider.TriangleVertices);
    if (body != rigid::BodyHandle{})
    {
        const rigid::Status destroyed = World.TryDestroyBody(body);
        if (destroyed != rigid::Status::Success)
        {
            return ConvertStatus(destroyed);
        }
        body = {};
    }
    if (inoutCollider.Mesh.IsCooked() == false)
    {
        return Status::Success;
    }
    collision::ShapeHandle shape;
    const collision::Status added = Store.TryAddTriangleMesh(Move(inoutCollider.Mesh), shape);
    if (added != collision::Status::Success)
    {
        return ConvertStatus(added);
    }
    const rigid::BodyColliderDescription collider
    {
        .Shape = shape,
        .Filter = { .CategoryBits = VOXEL_CATEGORY },
        .Binding = chunk,
    };
    const rigid::Status created =
        World.TryCreateBody({ .Motion = rigid::MotionType::Static, .Colliders = {&collider, 1} }, body);
    // The collider holds its own lease, so the shape goes away with the body.
    const collision::Status released = Store.TryRelease(shape);
    return created != rigid::Status::Success ? ConvertStatus(created) : ConvertStatus(released);
}

// A changed cell can add, remove or reclassify faces, edges and corners on its own boundary only, so it concerns the
// chunks whose closed boxes hold one of its corners: those of the cells up to one step away on every axis.
Status VoxelSimulation::State::CollectColliderChunks(Array<usize>& outChunks) const noexcept
{
    const VoxelChunkCoordinate counts = Meshes.GetChunkCounts();
    constexpr uint32 EDGE = voxel_format::CHUNK_EDGE_CELLS;
    // Only the chunks around the edit are marked and visited, so a large grid does not add to the cost.
    const auto getFirst = [](uint32 cell) noexcept -> uint32 { return cell == 0 ? 0 : (cell - 1) / EDGE; };
    const auto getLast = [](uint32 cell, uint32 count) noexcept -> uint32 {
        return math::Min((cell + 1) / EDGE, count - 1);
    };
    VoxelChunkCoordinate first = counts;
    VoxelChunkCoordinate last;
    for (const VoxelCellChange& change : Staged.Patch.Changes)
    {
        first =
        {
            .X = math::Min(first.X, getFirst(change.X)),
            .Y = math::Min(first.Y, getFirst(change.Y)),
            .Z = math::Min(first.Z, getFirst(change.Z)),
        };
        last =
        {
            .X = math::Max(last.X, getLast(change.X, counts.X)),
            .Y = math::Max(last.Y, getLast(change.Y, counts.Y)),
            .Z = math::Max(last.Z, getLast(change.Z, counts.Z)),
        };
    }
    if (Staged.Patch.Changes.IsEmpty() == true)
    {
        return Status::Success;
    }
    const VoxelChunkCoordinate extent
    {
        .X = last.X - first.X + 1,
        .Y = last.Y - first.Y + 1,
        .Z = last.Z - first.Z + 1,
    };
    const auto getLocal = [&](const VoxelChunkCoordinate& chunk) noexcept -> usize {
        return content_voxel::GetVoxelChunkLinearIndex(
            extent,
            { .X = chunk.X - first.X, .Y = chunk.Y - first.Y, .Z = chunk.Z - first.Z });
    };
    Array<uint8> marks;
    if (marks.TryResize(usize{extent.X} * extent.Y * extent.Z, uint8{0}) == false)
    {
        return Status::AllocationFailed;
    }
    for (const VoxelCellChange& change : Staged.Patch.Changes)
    {
        if ((change.PreviousMaterial == voxel_format::EMPTY_CELL) == (change.NewMaterial == voxel_format::EMPTY_CELL))
        {
            continue; // Painting changes no surface.
        }
        for (uint32 z = getFirst(change.Z); z <= getLast(change.Z, counts.Z); ++z)
        {
            for (uint32 y = getFirst(change.Y); y <= getLast(change.Y, counts.Y); ++y)
            {
                for (uint32 x = getFirst(change.X); x <= getLast(change.X, counts.X); ++x)
                {
                    marks[getLocal({ .X = x, .Y = y, .Z = z })] = 1;
                }
            }
        }
    }
    for (uint32 z = first.Z; z <= last.Z; ++z)
    {
        for (uint32 y = first.Y; y <= last.Y; ++y)
        {
            for (uint32 x = first.X; x <= last.X; ++x)
            {
                const VoxelChunkCoordinate coordinate{ .X = x, .Y = y, .Z = z };
                const usize chunk = content_voxel::GetVoxelChunkLinearIndex(counts, coordinate);
                const bool hasSurface =
                    ChunkBodies[chunk] != rigid::BodyHandle{} || GetMesh(coordinate).Indices.IsEmpty() == false;
                if (marks[getLocal(coordinate)] != 0 && hasSurface == true && outChunks.TryAdd(chunk) == false)
                {
                    return Status::AllocationFailed;
                }
            }
        }
    }
    return Status::Success;
}

Status VoxelSimulation::State::PrepareEdit(VoxelEditOutcome& inoutOutcome) noexcept
{
    Array<VoxelChunkCoordinate> touched;
    inoutOutcome.Edit = content_voxel::GetTouchedVoxelChunks(Grid, Staged.Patch, touched);
    if (inoutOutcome.Edit.IsSuccess() == true)
    {
        inoutOutcome.Edit = Meshes.TryPrepareUpdate(Grid, touched.AsView(), Staged.Meshes);
    }
    if (inoutOutcome.Edit.IsSuccess() == false)
    {
        return inoutOutcome.Edit.Status == content_voxel::VoxelStatus::AllocationFailed ? Status::AllocationFailed
                                                                                        : Status::InvalidEdit;
    }
    for (usize slot = 0; slot < touched.GetSize(); ++slot)
    {
        StagedMeshSlots[content_voxel::GetVoxelChunkLinearIndex(Meshes.GetChunkCounts(), touched[slot])] =
            static_cast<uint32>(slot);
    }
    Array<usize> chunks;
    const Status collected = CollectColliderChunks(chunks);
    if (collected != Status::Success)
    {
        return collected;
    }
    if (Staged.Colliders.TryResize(chunks.GetSize()) == false || Staged.Surfaces.TryResize(chunks.GetSize()) == false)
    {
        return Status::AllocationFailed;
    }
    usize triangleCount = 0;
    for (usize index = 0; index < chunks.GetSize(); ++index)
    {
        VoxelChunkSurface& surface = Staged.Surfaces[index];
        Staged.Colliders[index].Chunk = chunks[index];
        const Status status = PrepareCollider(Staged.Colliders[index], surface);
        if (status != Status::Success)
        {
            return status;
        }
        triangleCount += surface.Indices.GetSize() / TRIANGLE_CORNER_COUNT;
    }
    inoutOutcome.ChangedCellCount = Staged.Patch.Changes.GetSize();
    inoutOutcome.RebuiltMeshCount = touched.GetSize();
    inoutOutcome.RebuiltColliderCount = chunks.GetSize();
    inoutOutcome.RebuiltColliderTriangles = triangleCount;
    return Status::Success;
}

Status VoxelSimulation::State::FindOverlap(const collision::CollisionReadView& view,
                                           const CellRange& range,
                                           bool& outHasOverlap) const noexcept
{
    const math::Vector3 minimumGrid{static_cast<float32>(range.Minimum.X),
                                    static_cast<float32>(range.Minimum.Y),
                                    static_cast<float32>(range.Minimum.Z)};
    const math::Vector3 maximumGrid{static_cast<float32>(range.Maximum.X + 1),
                                    static_cast<float32>(range.Maximum.Y + 1),
                                    static_cast<float32>(range.Maximum.Z + 1)};
    const math::Vector3d centerWorld = (Widen(math::TransformPoint(GridToWorld, minimumGrid)) +
                                        Widen(math::TransformPoint(GridToWorld, maximumGrid))) *
                                       0.5;
    const auto shrink = [](float32 cells, float64 cellMetres) noexcept -> float64 {
        const float64 tolerance = math::Min(OCCUPANCY_TOLERANCE_METRES, OCCUPANCY_TOLERANCE_CELLS * cellMetres);
        return 0.5 * static_cast<float64>(cells) * cellMetres - tolerance;
    };
    const math::Vector3 cells = maximumGrid - minimumGrid;
    const collision::WorldOverlapInput input
    {
        .Shape = collision::MakeBoxShape(
            {shrink(cells.X, CellMetres.X), shrink(cells.Y, CellMetres.Y), shrink(cells.Z, CellMetres.Z)}),
        .PositionWorld = centerWorld,
        .OrientationWorld = CellOrientationWorld,
        .Mode = collision::OverlapMode::Any,
        .Filter = { .CategoryMask = BODY_CATEGORY | CHARACTER_CATEGORY },
    };
    collision::ColliderOverlap record;
    collision::WorldOverlapResult result;
    const collision::Status status = view.Overlap(input, {&record, 1}, result);
    if (status != collision::Status::Success)
    {
        return Status::CollisionFailed;
    }
    outHasOverlap = result.HasOverlap;
    return Status::Success;
}

// Tests the whole box first and halves only the parts that something overlaps, so a large edit far from every
// occupant costs one query.
Status VoxelSimulation::State::TestCells(const content_voxel::VoxelCellBox& box) noexcept
{
    collision::CollisionReadView view;
    if (World.TryAcquireCollisionReadView(view) != rigid::Status::Success)
    {
        return Status::CollisionFailed;
    }
    StaticArray<CellRange, MAX_PENDING_RANGES> pending{};
    usize pendingCount = 1;
    pending[0] = { .Minimum = box.Minimum, .Maximum = box.Maximum };
    while (pendingCount > 0)
    {
        const CellRange range = pending[--pendingCount];
        const VoxelCellCoordinate extent
        {
            .X = range.Maximum.X - range.Minimum.X,
            .Y = range.Maximum.Y - range.Minimum.Y,
            .Z = range.Maximum.Z - range.Minimum.Z,
        };
        const uint32 longest = math::Max(extent.X, math::Max(extent.Y, extent.Z));
        if (longest == 0 && content_voxel::GetVoxelCell(Grid, range.Minimum.X, range.Minimum.Y, range.Minimum.Z) !=
                                voxel_format::EMPTY_CELL)
        {
            continue; // Already filled: the edit does not change this cell.
        }
        bool hasOverlap = false;
        const Status status = FindOverlap(view, range, hasOverlap);
        if (status != Status::Success)
        {
            return status;
        }
        if (hasOverlap == false)
        {
            continue;
        }
        if (longest == 0)
        {
            return Status::Occupied;
        }
        CellRange lower = range;
        CellRange upper = range;
        if (longest == extent.X)
        {
            lower.Maximum.X = range.Minimum.X + extent.X / 2;
            upper.Minimum.X = lower.Maximum.X + 1;
        }
        else if (longest == extent.Y)
        {
            lower.Maximum.Y = range.Minimum.Y + extent.Y / 2;
            upper.Minimum.Y = lower.Maximum.Y + 1;
        }
        else
        {
            lower.Maximum.Z = range.Minimum.Z + extent.Z / 2;
            upper.Minimum.Z = lower.Maximum.Z + 1;
        }
        LUDUS_ASSERT(pendingCount + 2 <= pending.GetSize());
        pending[pendingCount++] = upper;
        pending[pendingCount++] = lower;
    }
    return Status::Success;
}

Status VoxelSimulation::State::FindOccupant(const content_voxel::VoxelEditRequest& request,
                                            const VoxelCharacterBox* characterOrNull) noexcept
{
    const content_voxel::VoxelCellBox& box = request.Box;
    const bool isInside = box.Minimum.X <= box.Maximum.X && box.Minimum.Y <= box.Maximum.Y &&
                          box.Minimum.Z <= box.Maximum.Z && box.Maximum.X < Grid.SizeX && box.Maximum.Y < Grid.SizeY &&
                          box.Maximum.Z < Grid.SizeZ;
    if (request.Operation != content_voxel::VoxelEditOperation::Add || isInside == false)
    {
        return Status::Success; // Nothing is filled, or the edit itself reports the invalid box.
    }
    if (characterOrNull == nullptr)
    {
        return TestCells(box);
    }
    // The character is simulated elsewhere. It joins the collision world as a query-only box for this test.
    collision::ShapeHandle shape;
    const collision::Status added =
        Store.TryAddPrimitive(collision::MakeBoxShape(characterOrNull->HalfExtentsMetres), shape);
    if (added != collision::Status::Success)
    {
        return ConvertStatus(added);
    }
    const rigid::BodyColliderDescription collider
    {
        .Shape = shape,
        .Participation = { .IsSolid = false },
        .Filter = { .CategoryBits = CHARACTER_CATEGORY },
        .ShouldContributeMass = false,
    };
    rigid::BodyHandle character;
    const rigid::Status created = World.TryCreateBody(
        {
            .Motion = rigid::MotionType::Static,
            .Pose = { .PositionWorld = characterOrNull->CenterWorld },
            .Colliders = {&collider, 1},
        },
        character);
    const collision::Status released = Store.TryRelease(shape);
    if (created != rigid::Status::Success || released != collision::Status::Success)
    {
        return created != rigid::Status::Success ? ConvertStatus(created) : ConvertStatus(released);
    }
    const Status tested = TestCells(box);
    const rigid::Status destroyed = World.TryDestroyBody(character);
    return destroyed != rigid::Status::Success ? ConvertStatus(destroyed) : tested;
}

VoxelCellCoordinate VoxelSimulation::State::FindCell(math::Vector3d positionWorld) const noexcept
{
    const math::Vector3d offsetWorld = positionWorld - Widen(GridToWorld.Translation);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an axis and that axis's cells.
    const auto findIndex = [&](uint32 axis, float64 cellMetres, uint32 size) noexcept -> uint32 {
        const float64 position = math::Dot(offsetWorld, Widen(GridToWorld.Columns[axis])) / (cellMetres * cellMetres);
        return position >= 0 && position < static_cast<float64>(size) ? static_cast<uint32>(position) : NO_CELL;
    };
    return
    {
        .X = findIndex(0, CellMetres.X, Grid.SizeX),
        .Y = findIndex(1, CellMetres.Y, Grid.SizeY),
        .Z = findIndex(2, CellMetres.Z, Grid.SizeZ),
    };
}

void VoxelSimulation::State::ClearStaged() noexcept
{
    for (const VoxelChunkCoordinate& chunk : Staged.Meshes.Chunks)
    {
        StagedMeshSlots[content_voxel::GetVoxelChunkLinearIndex(Meshes.GetChunkCounts(), chunk)] = NO_STAGED_MESH;
    }
    Staged = {};
    IsEditStaged = false;
}

void VoxelSimulation::State::RemoveFallenBodies() noexcept
{
    usize kept = 0;
    for (usize index = 0; index < Bodies.GetSize(); ++index)
    {
        const rigid::BodyHandle body = Bodies[index];
        rigid::BodyState state;
        const bool isLive = World.TryGetBodyState(body, state) == rigid::Status::Success;
        if (isLive == true && state.Pose.PositionWorld.Y < LowestWorldY - VOXEL_FALL_LIMIT_METRES &&
            World.TryDestroyBody(body) == rigid::Status::Success)
        {
            continue;
        }
        Bodies[kept] = body;
        ++kept;
    }
    Bodies.RemoveRange(kept, Bodies.GetSize());
}

VoxelSimulation::VoxelSimulation() noexcept = default;
VoxelSimulation::~VoxelSimulation() noexcept = default;

Status VoxelSimulation::TryInitialize(VoxelGrid&& grid, const VoxelSimulationSettings& settings) noexcept
{
    if (mStateOrNull.Get() != nullptr)
    {
        return Status::InvalidPhase;
    }
    if (settings.MaxBodies == 0 || settings.MaxBodies > MAX_VOXEL_BODIES)
    {
        return Status::InvalidArgument;
    }
    UniquePtr<State> candidate;
    candidate.Reset(new (std::nothrow) State);
    if (candidate.Get() == nullptr)
    {
        return Status::AllocationFailed;
    }
    State& state = *candidate;
    const content_voxel::VoxelResult built = state.Meshes.TryBuild(grid);
    if (built.IsSuccess() == false)
    {
        return built.Status == content_voxel::VoxelStatus::AllocationFailed ? Status::AllocationFailed
                                                                            : Status::InvalidGrid;
    }
    // Only sizes are needed until every fallible step has succeeded; the caller keeps the cells on failure.
    state.Grid.SizeX = grid.SizeX;
    state.Grid.SizeY = grid.SizeY;
    state.Grid.SizeZ = grid.SizeZ;
    state.Grid.CellSizeMicrometres = grid.CellSizeMicrometres;
    const Status placed = state.SetPlacement(settings.ObjectToWorld);
    if (placed != Status::Success)
    {
        return placed;
    }
    const usize chunkCount = state.Meshes.GetLinearChunkCount();
    // One slot per chunk and body, and one for the character box of an edit.
    const uint32 slotCount = static_cast<uint32>(chunkCount) + settings.MaxBodies + 1;
    const uint32 pairCount = settings.MaxBodies * INITIAL_PAIRS_PER_BODY;
    const uint32 pointCount = pairCount * INITIAL_POINTS_PER_PAIR;
    if (state.ChunkBodies.TryResize(chunkCount) == false || state.ColliderTriangles.TryResize(chunkCount) == false ||
        state.StagedMeshSlots.TryResize(chunkCount, NO_STAGED_MESH) == false ||
        state.Bodies.TryEnsureCapacity(settings.MaxBodies) == false)
    {
        return Status::AllocationFailed;
    }
    const collision::Status stored = state.Store.TryInitialize({ .MaxShapes = slotCount });
    if (stored != collision::Status::Success)
    {
        return ConvertStatus(stored);
    }
    const rigid::Status initialized =
        state.World.TryInitialize(state.Store,
                                  {
                                      .MaxBodies = slotCount,
                                      .MaxColliders = slotCount,
                                      .MaxPendingCommands = 1,
                                      .TickSeconds = settings.TickSeconds,
                                      .MaxContactPairs = pairCount,
                                      .MaxContactPoints = pointCount,
                                      .MaxSolverRows = pointCount * rigid::CONTACT_POINT_ROW_COUNT,
                                      .MaxIslands = settings.MaxBodies,
                                      .MaxContinuousBodies = settings.MaxBodies,
                                  });
    if (initialized != rigid::Status::Success)
    {
        return ConvertStatus(initialized);
    }
    for (usize chunk = 0; chunk < chunkCount; ++chunk)
    {
        VoxelChunkSurface surface;
        State::StagedCollider collider;
        collider.Chunk = chunk;
        Status status = state.PrepareCollider(collider, surface);
        if (status == Status::Success)
        {
            status = state.PublishCollider(collider);
        }
        if (status != Status::Success)
        {
            return status;
        }
    }
    state.MaxBodies = settings.MaxBodies;
    state.Revision = 1;
    state.Grid = Move(grid);
    mStateOrNull = Move(candidate);
    return Status::Success;
}

VoxelEditOutcome VoxelSimulation::TryStageEdit(const content_voxel::VoxelEditRequest& request,
                                               const VoxelCharacterBox* characterOrNull) noexcept
{
    VoxelEditOutcome outcome;
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        outcome.Status = Status::InvalidPhase;
        return outcome;
    }
    State& state = *mStateOrNull;
    if (state.IsFaulted == true)
    {
        outcome.Status = Status::Faulted;
        return outcome;
    }
    outcome.Status = state.FindOccupant(request, characterOrNull);
    if (outcome.Status != Status::Success)
    {
        return outcome;
    }
    outcome.Edit = content_voxel::TryApplyVoxelEdit(state.Grid, request, state.Staged.Patch);
    if (outcome.Edit.IsSuccess() == false)
    {
        outcome.Status = outcome.Edit.Status == content_voxel::VoxelStatus::AllocationFailed ? Status::AllocationFailed
                                                                                             : Status::InvalidEdit;
        return outcome;
    }
    state.IsEditStaged = true;
    outcome.Status = state.PrepareEdit(outcome);
    if (outcome.Status != Status::Success)
    {
        DiscardEdit();
        return outcome;
    }
    outcome.Revision = state.Revision + 1;
    return outcome;
}

BorrowedView<const VoxelChunkSurface> VoxelSimulation::GetStagedSurfaces() const noexcept
{
    if (HasStagedEdit() == false)
    {
        return {};
    }
    return mStateOrNull->Staged.Surfaces.AsView();
}

const content_voxel::VoxelChunkMeshUpdate* VoxelSimulation::GetStagedMeshesOrNull() const noexcept
{
    return HasStagedEdit() == true ? &mStateOrNull->Staged.Meshes : nullptr;
}

Status VoxelSimulation::PublishEdit() noexcept
{
    if (HasStagedEdit() == false)
    {
        return Status::InvalidPhase;
    }
    State& state = *mStateOrNull;
    // Every slot a replacement needs is freed by the collider it replaces or was reserved per chunk, so only an
    // unusable world can refuse here. Colliders would then disagree with the cells, so the simulation stops.
    for (State::StagedCollider& collider : state.Staged.Colliders)
    {
        if (state.PublishCollider(collider) != Status::Success)
        {
            state.IsFaulted = true;
        }
    }
    state.Meshes.CommitUpdate(state.Staged.Meshes);
    ++state.Revision;
    state.ClearStaged();
    return state.IsFaulted == true ? Status::Faulted : Status::Success;
}

Status VoxelSimulation::DiscardEdit() noexcept
{
    if (HasStagedEdit() == false)
    {
        return Status::InvalidPhase;
    }
    [[maybe_unused]] const content_voxel::VoxelResult undone =
        content_voxel::TryUndoVoxelEdit(mStateOrNull->Grid, mStateOrNull->Staged.Patch);
    LUDUS_ASSERT(undone.IsSuccess() == true);
    mStateOrNull->ClearStaged();
    return Status::Success;
}

VoxelEditOutcome VoxelSimulation::TryEdit(const content_voxel::VoxelEditRequest& request,
                                          const VoxelCharacterBox* characterOrNull) noexcept
{
    VoxelEditOutcome outcome = TryStageEdit(request, characterOrNull);
    if (outcome.Status == Status::Success)
    {
        outcome.Status = PublishEdit();
    }
    return outcome;
}

Status VoxelSimulation::TryAddBody(const VoxelBodyDescription& description, rigid::BodyHandle& outBody) noexcept
{
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        return Status::InvalidPhase;
    }
    State& state = *mStateOrNull;
    if (state.IsFaulted == true)
    {
        return Status::Faulted;
    }
    if (description.Shape.Kind == collision::ConvexShapeKind::Hull)
    {
        return Status::InvalidArgument;
    }
    if (state.Bodies.GetSize() >= state.MaxBodies)
    {
        return Status::CapacityExceeded;
    }
    {
        collision::CollisionReadView view;
        const collision::WorldOverlapInput input
        {
            .Shape = description.Shape,
            .PositionWorld = description.PositionWorld,
            .OrientationWorld = description.OrientationWorld,
            .Mode = collision::OverlapMode::Any,
        };
        collision::ColliderOverlap record;
        collision::WorldOverlapResult result;
        if (state.World.TryAcquireCollisionReadView(view) != rigid::Status::Success)
        {
            return Status::CollisionFailed;
        }
        const collision::Status overlapped = view.Overlap(input, {&record, 1}, result);
        if (overlapped != collision::Status::Success)
        {
            return ConvertStatus(overlapped);
        }
        // A body wholly inside filled cells touches no surface, so its centre is tested as well.
        const VoxelCellCoordinate cell = state.FindCell(description.PositionWorld);
        if (result.HasOverlap == true ||
            content_voxel::GetVoxelCell(state.Grid, cell.X, cell.Y, cell.Z) != voxel_format::EMPTY_CELL)
        {
            return Status::Occupied;
        }
    }
    collision::ShapeHandle shape;
    const collision::Status added = state.Store.TryAddPrimitive(description.Shape, shape);
    if (added != collision::Status::Success)
    {
        return ConvertStatus(added);
    }
    const rigid::BodyColliderDescription collider
    {
        .Shape = shape,
        .Filter = { .CategoryBits = BODY_CATEGORY },
        .DensityKilogramsPerCubicMeter = description.DensityKilogramsPerCubicMetre,
        .Binding = description.Binding,
    };
    rigid::BodyHandle body;
    const rigid::Status created = state.World.TryCreateBody(
        {
            .Pose = { .PositionWorld = description.PositionWorld, .OrientationWorld = description.OrientationWorld },
            .LinearVelocityWorld = description.VelocityWorld,
            .Colliders = {&collider, 1},
            .Binding = description.Binding,
            // Chunk colliders are thin shells: a fast body must stop at the surface, not beyond it.
            .Continuous = rigid::ContinuousMode::AgainstStatic,
        },
        body);
    const collision::Status released = state.Store.TryRelease(shape);
    if (created != rigid::Status::Success || released != collision::Status::Success)
    {
        return created != rigid::Status::Success ? ConvertStatus(created) : ConvertStatus(released);
    }
    // Capacity for MaxBodies was reserved at initialization, so this never allocates.
    [[maybe_unused]] const bool isListed = state.Bodies.TryAdd(body);
    LUDUS_ASSERT(isListed == true);
    outBody = body;
    return Status::Success;
}

Status VoxelSimulation::TryRemoveBody(rigid::BodyHandle body) noexcept
{
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        return Status::InvalidPhase;
    }
    State& state = *mStateOrNull;
    for (usize index = 0; index < state.Bodies.GetSize(); ++index)
    {
        if (state.Bodies[index] == body)
        {
            const Status destroyed = ConvertStatus(state.World.TryDestroyBody(body));
            if (destroyed == Status::Success)
            {
                state.Bodies.RemoveAt(index);
            }
            return destroyed;
        }
    }
    return Status::InvalidBody;
}

Status VoxelSimulation::TryGetBody(rigid::BodyHandle body, rigid::BodyState& outState) const noexcept
{
    if (IsInitialized() == false || mStateOrNull->World.TryGetBodyState(body, outState) != rigid::Status::Success)
    {
        return Status::InvalidBody;
    }
    return Status::Success;
}

BorrowedView<const rigid::BodyHandle> VoxelSimulation::GetBodies() const noexcept
{
    if (IsInitialized() == false)
    {
        return {};
    }
    return mStateOrNull->Bodies.AsView();
}

Status VoxelSimulation::TryStep() noexcept
{
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        return Status::InvalidPhase;
    }
    State& state = *mStateOrNull;
    if (state.IsFaulted == true)
    {
        return Status::Faulted;
    }
    rigid::StepResult step = state.World.Step();
    for (uint32 attempt = 0; attempt < MAX_CONTACT_GROWTH_ATTEMPTS && step.Result == rigid::Status::CapacityExceeded;
         ++attempt)
    {
        // Half as many again, so a growing pile does not grow the tables on every tick.
        const usize count = step.RequiredCount + step.RequiredCount / 2;
        const rigid::ContactCapacity minimum
        {
            .Pairs = step.ExhaustedTable == rigid::ContactTable::Pairs ? count : 0,
            .Points = step.ExhaustedTable == rigid::ContactTable::Points ? count : 0,
            .Rows = step.ExhaustedTable == rigid::ContactTable::Rows ? count : 0,
            .Islands = step.ExhaustedTable == rigid::ContactTable::Islands ? count : 0,
        };
        const rigid::Status grown = state.World.TryGrowContactCapacity(minimum);
        if (grown != rigid::Status::Success)
        {
            return ConvertStatus(grown);
        }
        step = state.World.Step();
    }
    if (step.Result == rigid::Status::CapacityExceeded)
    {
        return Status::CapacityExceeded;
    }
    if (step.Result != rigid::Status::Success)
    {
        state.IsFaulted = true;
        return Status::Faulted;
    }
    ++state.Tick;
    state.RemoveFallenBodies();
    return Status::Success;
}

Status VoxelSimulation::Raycast(math::Vector3d originWorld,
                                math::Vector3d directionWorld,
                                float64 maxDistanceMetres,
                                VoxelSurfaceHit& outHit) noexcept
{
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        return Status::InvalidPhase;
    }
    State& state = *mStateOrNull;
    collision::CollisionReadView view;
    if (state.World.TryAcquireCollisionReadView(view) != rigid::Status::Success)
    {
        return Status::InvalidPhase;
    }
    collision::WorldRaycastResult result;
    const collision::Status status = view.RaycastClosest(
        {
            .OriginWorld = originWorld,
            .DirectionWorld = directionWorld,
            .MaxDistanceMeters = maxDistanceMetres,
            .FacePolicy = collision::TriangleFacePolicy::FrontFacesOnly,
            .Filter = { .CategoryMask = VOXEL_CATEGORY },
        },
        result);
    if (status != collision::Status::Success)
    {
        return ConvertStatus(status);
    }
    VoxelSurfaceHit hit;
    if (result.HasHit == true)
    {
        const usize chunk = static_cast<usize>(result.Binding);
        const VoxelChunkMesh& mesh = state.GetMesh(state.GetCoordinate(chunk));
        const Array<uint32>& triangles = state.ColliderTriangles[chunk];
        const usize first = usize{result.TriangleIndex} * TRIANGLE_CORNER_COUNT;
        const math::Vector3 normalGrid = mesh.Vertices[triangles[first]].NormalGrid;
        LatticeCorner minimum = GetLatticeCorner(mesh.Vertices[triangles[first]].PositionGrid);
        for (uint32 corner = 1; corner < TRIANGLE_CORNER_COUNT; ++corner)
        {
            const LatticeCorner other = GetLatticeCorner(mesh.Vertices[triangles[first + corner]].PositionGrid);
            minimum =
            {
                .X = math::Min(minimum.X, other.X),
                .Y = math::Min(minimum.Y, other.Y),
                .Z = math::Min(minimum.Z, other.Z),
            };
        }
        // Either triangle of a face spans the whole face, so its lowest corner names the cell beside the face; a
        // positive normal points out of the cell before it.
        hit.IsHit = true;
        hit.Face = GetFace(normalGrid);
        hit.Cell =
        {
            .X = static_cast<uint32>(minimum.X - (normalGrid.X > 0.0F ? 1 : 0)),
            .Y = static_cast<uint32>(minimum.Y - (normalGrid.Y > 0.0F ? 1 : 0)),
            .Z = static_cast<uint32>(minimum.Z - (normalGrid.Z > 0.0F ? 1 : 0)),
        };
        hit.Material = content_voxel::GetVoxelCell(state.Grid, hit.Cell.X, hit.Cell.Y, hit.Cell.Z);
        hit.DistanceMetres = result.DistanceMeters;
        hit.PositionWorld = result.PositionWorld;
    }
    outHit = hit;
    return Status::Success;
}

Status VoxelSimulation::TryBuildSurface(usize chunk, VoxelChunkSurface& outSurface) const noexcept
{
    if (IsInitialized() == false || mStateOrNull->IsEditStaged == true)
    {
        return Status::InvalidPhase;
    }
    if (chunk >= mStateOrNull->Meshes.GetLinearChunkCount())
    {
        return Status::InvalidArgument;
    }
    return mStateOrNull->BuildSurface(chunk, outSurface);
}

bool VoxelSimulation::IsInitialized() const noexcept
{
    return mStateOrNull.Get() != nullptr;
}

bool VoxelSimulation::HasStagedEdit() const noexcept
{
    return IsInitialized() == true && mStateOrNull->IsEditStaged == true;
}

uint64 VoxelSimulation::GetRevision() const noexcept
{
    return IsInitialized() == true ? mStateOrNull->Revision : 0;
}

uint64 VoxelSimulation::GetTick() const noexcept
{
    return IsInitialized() == true ? mStateOrNull->Tick : 0;
}

const VoxelGrid& VoxelSimulation::GetGrid() const noexcept
{
    LUDUS_ASSERT(IsInitialized() == true);
    return mStateOrNull->Grid;
}

const content_voxel::VoxelChunkMeshCache& VoxelSimulation::GetMeshes() const noexcept
{
    LUDUS_ASSERT(IsInitialized() == true);
    return mStateOrNull->Meshes;
}

uint64 VoxelSimulation::ComputeStateHash() const noexcept
{
    return IsInitialized() == true ? mStateOrNull->World.ComputeStateHash() : 0;
}
} // namespace ludus::gameplay::voxel
