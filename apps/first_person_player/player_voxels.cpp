#include "player_voxels.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/content/voxel_format/limits.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/collision/convex_shape.h>

#include <new>

namespace ludus::first_person
{
using namespace foundation;
using gameplay::traversal::StaticColliderInstance;
using gameplay::traversal::WalkingController;
using gameplay::voxel::VoxelChunkSurface;
using gameplay::voxel::VoxelSimulation;
using gameplay::voxel::VoxelSimulationStatus;
namespace rr = graphics::renderer;
namespace voxel = content::voxel;
namespace graph_format = content::render_graph_format;

namespace
{
constexpr usize CUBE_FACES = 6;
constexpr usize FACE_CORNERS = 4;
constexpr usize FACE_INDICES = 6;
constexpr usize AXES = 3;

/// Cube of edge 1 m about the origin: four corners and an outward normal per face.
struct UnitCube final
{
    StaticArray<math::Vector3, CUBE_FACES * FACE_CORNERS> PositionsMesh{};
    StaticArray<math::Vector3, CUBE_FACES * FACE_CORNERS> NormalsMesh{};
    StaticArray<math::Vector2, CUBE_FACES * FACE_CORNERS> Texcoords{};
    StaticArray<uint32, CUBE_FACES * FACE_INDICES> Indices{};
};

constexpr math::Vector3 MakeAxis(usize axis, float32 length) noexcept
{
    return {axis == 0 ? length : 0.0F, axis == 1 ? length : 0.0F, axis == 2 ? length : 0.0F};
}

constexpr UnitCube MakeUnitCube() noexcept
{
    constexpr StaticArray<uint32, FACE_INDICES> CORNER_ORDER{{0, 1, 2, 2, 1, 3}};
    UnitCube cube;
    for (usize face = 0; face < CUBE_FACES; ++face)
    {
        const usize axis = face / 2;
        const float32 side = face % 2 == 0 ? 1.0F : -1.0F;
        const math::Vector3 normal = MakeAxis(axis, side);
        // The first tangent turns with the side, so the winding stays counter-clockwise from outside.
        const math::Vector3 first = MakeAxis((axis + 1) % AXES, side * 0.5F);
        const math::Vector3 second = MakeAxis((axis + 2) % AXES, 0.5F);
        for (usize corner = 0; corner < FACE_CORNERS; ++corner)
        {
            const float32 along = corner % 2 == 0 ? -1.0F : 1.0F;
            const float32 across = corner / 2 == 0 ? -1.0F : 1.0F;
            const usize vertex = face * FACE_CORNERS + corner;
            cube.PositionsMesh[vertex] = normal * 0.5F + first * along + second * across;
            cube.NormalsMesh[vertex] = normal;
            cube.Texcoords[vertex] = {(along + 1.0F) * 0.5F, (across + 1.0F) * 0.5F};
        }
        for (usize index = 0; index < FACE_INDICES; ++index)
        {
            cube.Indices[face * FACE_INDICES + index] = static_cast<uint32>(face * FACE_CORNERS) + CORNER_ORDER[index];
        }
    }
    return cube;
}
constexpr UnitCube UNIT_CUBE = MakeUnitCube();

rr::MeshDescription GetCubeGeometry() noexcept
{
    rr::MeshDescription geometry;
    geometry.Positions = UNIT_CUBE.PositionsMesh.GetData();
    geometry.VertexCount = UNIT_CUBE.PositionsMesh.GetSize();
    geometry.Normals = UNIT_CUBE.NormalsMesh.GetData();
    geometry.Texcoords = UNIT_CUBE.Texcoords.GetData();
    geometry.Indices = UNIT_CUBE.Indices.GetData();
    geometry.IndexCount = UNIT_CUBE.Indices.GetSize();
    return geometry;
}

rr::SceneShaderMaterial MakePaletteMaterial(const voxel::VoxelMaterial& entry) noexcept
{
    // Admission ranges of SceneShaderMaterial.
    constexpr float32 MIN_ROUGHNESS = 0.045F;
    constexpr float32 MAX_EMISSION = 10000.0F;
    const voxel::VoxelSurface surface = voxel::ResolveVoxelSurface(entry);
    rr::SceneShaderMaterial material;
    material.BaseColor = surface.BaseColor;
    material.Metallic = surface.Metallic;
    material.Roughness = math::Max(surface.Roughness, MIN_ROUGHNESS);
    material.Emission = {math::Min(surface.EmissionNits.X, MAX_EMISSION),
                         math::Min(surface.EmissionNits.Y, MAX_EMISSION),
                         math::Min(surface.EmissionNits.Z, MAX_EMISSION)};
    return material;
}

rr::SceneShaderMaterial MakeBoxMaterial() noexcept
{
    // Orange stands out on stone, soil and leaves. The finish is satin.
    constexpr math::Vector3 BOX_COLOR{0.8F, 0.35F, 0.05F};
    constexpr float32 BOX_ROUGHNESS = 0.6F;
    rr::SceneShaderMaterial material;
    material.BaseColor = BOX_COLOR;
    material.Roughness = BOX_ROUGHNESS;
    return material;
}

math::Affine3 ComputeCellToWorld(const math::Affine3& objectToWorld, const voxel::VoxelGrid& grid) noexcept
{
    const float32 cellMetres = static_cast<float32>(static_cast<float64>(grid.CellSizeMicrometres) /
                                                    content::voxel_format::CELL_SIZE_UNITS_PER_METRE);
    math::Affine3 scale{};
    scale.Columns[0].X = cellMetres;
    scale.Columns[1].Y = cellMetres;
    scale.Columns[2].Z = cellMetres;
    return math::Compose(objectToWorld, scale);
}

math::Affine3 ComputeBoxToWorld(const physics::collision::RigidPose& pose, math::Vector3d halfExtentsMetres) noexcept
{
    math::TransformTRS transform;
    transform.Translation = {static_cast<float32>(pose.PositionWorld.X),
                             static_cast<float32>(pose.PositionWorld.Y),
                             static_cast<float32>(pose.PositionWorld.Z)};
    transform.Rotation = pose.OrientationWorld;
    transform.Scale = {static_cast<float32>(2 * halfExtentsMetres.X),
                       static_cast<float32>(2 * halfExtentsMetres.Y),
                       static_cast<float32>(2 * halfExtentsMetres.Z)};
    return math::ToAffine3(transform);
}

uint64 FindFreeSourceId(const Array<rr::RenderGraphItem>& items) noexcept
{
    uint64 candidate = ~uint64{0};
    bool isUsed = true;
    while (isUsed == true)
    {
        isUsed = false;
        for (const rr::RenderGraphItem& item : items)
        {
            if (item.SourceId == candidate)
            {
                isUsed = true;
                --candidate;
                break;
            }
        }
    }
    return candidate;
}

/// Copy the changed runs of a voxel mesh for the renderer. False without memory.
bool TryCopyRuns(const Array<voxel::VoxelMeshRange>& source, Array<rr::RenderGraphMeshRange>& outRuns) noexcept
{
    outRuns.Clear();
    if (outRuns.TryEnsureCapacity(source.GetSize()) == false)
    {
        return false;
    }
    for (const voxel::VoxelMeshRange& run : source)
    {
        outRuns.Add({ .First = run.First, .Count = run.Count, .Revision = run.Revision });
    }
    return true;
}

float64 ToSeconds(uint64 ticks) noexcept
{
    return static_cast<float64>(ticks) / static_cast<float64>(time::NANOSECONDS_PER_SECOND);
}
} // namespace

bool PlayerVoxels::TryInitialize(Array<PlayerVoxelGrid>& inoutGrids, uint32 firstColliderGroup) noexcept
{
    LUDUS_ASSERT(firstColliderGroup != 0);
    mFailure = VoxelSimulationStatus::AllocationFailed;
    Array<UniquePtr<Grid>> grids;
    uint32 group = firstColliderGroup;
    for (PlayerVoxelGrid& source : inoutGrids)
    {
        UniquePtr<Grid> grid;
        grid.Reset(new (std::nothrow) Grid);
        if (grid.Get() == nullptr)
        {
            return false;
        }
        grid->CellToWorld = ComputeCellToWorld(source.ObjectToWorld, source.Grid);
        const gameplay::voxel::VoxelSimulationSettings settings
        {
            .ObjectToWorld = source.ObjectToWorld,
            .MaxBodies = static_cast<uint32>(MAX_BOXES),
            .TickSeconds = 1.0 / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND,
        };
        const VoxelSimulationStatus status = grid->Simulation.TryInitialize(Move(source.Grid), settings);
        if (status != VoxelSimulationStatus::Success)
        {
            mFailure = status;
            return false;
        }
        grid->FirstGroup = group;
        const voxel::VoxelChunkCoordinate counts = grid->Simulation.GetMeshes().GetChunkCounts();
        group += counts.X * counts.Y * counts.Z;
        if (grids.TryAdd(Move(grid)) == false)
        {
            return false;
        }
    }
    mGrids = Move(grids);
    mRevision = mGrids.IsEmpty() == true ? 0 : 1;
    mFailure = VoxelSimulationStatus::Success;
    return true;
}

bool PlayerVoxels::TryAppendColliders(Array<StaticColliderInstance>& inoutInstances) noexcept
{
    ReleaseColliders();
    Array<uint32> groups;
    for (const UniquePtr<Grid>& grid : mGrids)
    {
        const voxel::VoxelChunkCoordinate counts = grid->Simulation.GetMeshes().GetChunkCounts();
        const usize chunkCount = usize{counts.X} * counts.Y * counts.Z;
        for (usize chunk = 0; chunk < chunkCount; ++chunk)
        {
            VoxelChunkSurface surface;
            if (grid->Simulation.TryBuildSurface(chunk, surface) != VoxelSimulationStatus::Success)
            {
                return false;
            }
            if (surface.Indices.IsEmpty() == false &&
                (groups.TryAdd(grid->FirstGroup + static_cast<uint32>(chunk)) == false ||
                 mLentSurfaces.TryAdd(Move(surface)) == false))
            {
                return false;
            }
        }
    }
    for (usize index = 0; index < mLentSurfaces.GetSize(); ++index)
    {
        const VoxelChunkSurface& surface = mLentSurfaces[index];
        if (inoutInstances.TryAdd({surface.PositionsWorld.AsView(), surface.Indices.AsView(), {}, groups[index]}) ==
            false)
        {
            return false;
        }
    }
    return true;
}

void PlayerVoxels::ReleaseColliders() noexcept
{
    mLentSurfaces = {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an item draws a mesh with a material.
bool PlayerVoxels::addItem(usize mesh,
                           uint32 material,
                           cooked_scene::CookedSceneInputs& inoutScene,
                           usize& outItem) noexcept
{
    LUDUS_ASSERT(mUsedBindings < mMaterialBindings.GetSize());
    uint32& binding = mMaterialBindings[mUsedBindings];
    binding = material;
    rr::RenderGraphItem item;
    item.SourceId = FindFreeSourceId(inoutScene.Items);
    item.MeshIndex = static_cast<uint32>(mesh);
    item.MaterialOverrides = {&binding, 1};
    item.IsIntentionallyExcluded = true;
    if (inoutScene.Items.TryAdd(item) == false)
    {
        return false;
    }
    ++mUsedBindings;
    outItem = inoutScene.Items.GetSize() - 1;
    return true;
}

bool PlayerVoxels::addPaletteItems(const PlayerVoxelGrid& source,
                                   Grid& inoutGrid,
                                   cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    for (const PlayerVoxelObject& object : source.Objects)
    {
        rr::RenderGraphItem& item = inoutScene.Items[object.ObjectIndex];
        usize userCount = 0;
        for (const rr::RenderGraphItem& other : inoutScene.Items)
        {
            userCount += other.MeshIndex == item.MeshIndex ? 1U : 0U;
        }
        // An edit replaces this mesh, so an item that shares it gets its own record.
        if (userCount > 1)
        {
            const rr::RenderGraphMesh mesh = inoutScene.Meshes[item.MeshIndex];
            item.MeshIndex = static_cast<uint32>(inoutScene.Meshes.GetSize());
            if (inoutScene.Meshes.TryAdd(mesh) == false)
            {
                return false;
            }
        }
        if (inoutGrid.Items.TryAdd(
        {
            .Material = object.Material,
            .Item = object.ObjectIndex,
            .Mesh = item.MeshIndex,
        }) == false)
        {
            return false;
        }
    }
    const Array<voxel::VoxelMaterial>& palette = inoutGrid.Simulation.GetGrid().Palette;
    for (usize index = 0; index < palette.GetSize(); ++index)
    {
        const uint16 material = static_cast<uint16>(index + 1);
        bool isDrawn = false;
        for (const PlayerVoxelObject& object : source.Objects)
        {
            isDrawn = isDrawn == true || object.Material == material;
        }
        // Leave room for the boxes. An edit to an entry beyond the renderer's tables is rejected by TryEdit.
        if (isDrawn == true || inoutScene.Items.GetSize() + MAX_BOXES >= graph_format::MAX_ITEMS ||
            inoutScene.Materials.GetSize() + 1 >= graph_format::MAX_ITEMS)
        {
            continue;
        }
        rr::RenderGraphMesh mesh;
        mesh.Geometry = GetCubeGeometry();
        PaletteItem item{ .Material = material, .Mesh = inoutScene.Meshes.GetSize() };
        if (inoutScene.Meshes.TryAdd(mesh) == false ||
            inoutScene.Materials.TryAdd(MakePaletteMaterial(palette[index])) == false ||
            addItem(item.Mesh, static_cast<uint32>(inoutScene.Materials.GetSize() - 1), inoutScene, item.Item) ==
                false ||
            inoutGrid.Items.TryAdd(item) == false)
        {
            return false;
        }
        inoutScene.Items[item.Item].MeshToWorld = inoutGrid.CellToWorld;
    }
    for (PaletteItem& item : inoutGrid.Items)
    {
        item.Identity = rr::MakeRenderGraphMeshIdentity();
    }
    return true;
}

bool PlayerVoxels::Open(BorrowedView<const PlayerVoxelGrid> grids, cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    LUDUS_ASSERT(grids.GetSize() == mGrids.GetSize());
    if (mGrids.IsEmpty() == true)
    {
        return true;
    }
    if (mMaterialBindings.TryResize(graph_format::MAX_ITEMS) == false)
    {
        return false;
    }
    for (usize index = 0; index < mGrids.GetSize(); ++index)
    {
        Grid& grid = *mGrids[index];
        if (addPaletteItems(grids[index], grid, inoutScene) == false ||
            grid.Meshes.TryBuild(grid.Simulation.GetMeshes()) == false)
        {
            return false;
        }
        bindMeshes(grid, inoutScene);
    }
    rr::RenderGraphMesh cube;
    cube.Geometry = GetCubeGeometry();
    mCubeMesh = inoutScene.Meshes.GetSize();
    mFirstBoxItem = inoutScene.Items.GetSize();
    if (inoutScene.Meshes.TryAdd(cube) == false || inoutScene.Materials.TryAdd(MakeBoxMaterial()) == false)
    {
        return false;
    }
    const uint32 material = static_cast<uint32>(inoutScene.Materials.GetSize() - 1);
    while (mBoxItemCount < MAX_BOXES && inoutScene.Items.GetSize() < graph_format::MAX_ITEMS)
    {
        usize item = 0;
        if (addItem(mCubeMesh, material, inoutScene, item) == false)
        {
            return false;
        }
        ++mBoxItemCount;
    }
    inoutScene.Inputs.Materials = inoutScene.Materials.AsView();
    return true;
}

bool PlayerVoxels::AdvanceTick() noexcept
{
    for (const UniquePtr<Grid>& grid : mGrids)
    {
        if (mHasFailed == true || grid->Simulation.TryStep() != VoxelSimulationStatus::Success)
        {
            mHasFailed = true;
            return false;
        }
    }
    for (Box& box : mBoxes)
    {
        box.IsAlive = box.IsAlive == true &&
                      mGrids[box.Grid]->Simulation.TryGetBody(box.Body, box.State) == VoxelSimulationStatus::Success;
    }
    return true;
}

void PlayerVoxels::bindMeshes(Grid& inoutGrid, cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    const BorrowedView<const voxel::VoxelMaterialMesh> meshes = inoutGrid.Meshes.GetMeshes();
    const BorrowedView<const voxel::VoxelMaterialMeshChanges> changes = inoutGrid.Meshes.GetChanges();
    for (PaletteItem& item : inoutGrid.Items)
    {
        rr::RenderGraphMesh record;
        record.Geometry = GetCubeGeometry();
        for (usize index = 0; index < meshes.GetSize(); ++index)
        {
            const voxel::VoxelMaterialMesh& mesh = meshes[index];
            if (mesh.Material != item.Material || mesh.Indices.IsEmpty() == true)
            {
                continue;
            }
            record.Geometry.Positions = mesh.PositionGrid.GetData();
            record.Geometry.VertexCount = mesh.PositionGrid.GetSize();
            record.Geometry.Normals = mesh.NormalGrid.GetData();
            record.Geometry.Texcoords = mesh.Uv.GetData();
            record.Geometry.Indices = mesh.Indices.GetData();
            record.Geometry.IndexCount = mesh.Indices.GetSize();
            // Without memory for the runs, the renderer replaces the mesh whole.
            const bool hasRuns = TryCopyRuns(changes[index].Corners, item.Corners) == true &&
                                 TryCopyRuns(changes[index].Indices, item.Indices) == true;
            record.Content.Identity = item.Identity;
            record.Content.Revision = changes[index].Revision;
            record.Content.BaseRevision = hasRuns == true ? changes[index].BaseRevision : changes[index].Revision;
            record.Content.Vertices = item.Corners.AsView();
            record.Content.Indices = item.Indices.AsView();
        }
        inoutScene.Meshes[item.Mesh] = record;
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the time and place of an edit, then the edit.
PlayerVoxelEdit PlayerVoxels::TryEdit(uint64 tick,
                                      usize grid,
                                      const voxel::VoxelEditRequest& request,
                                      WalkingController& inoutWalk,
                                      cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    PlayerVoxelEdit result;
    result.Tick = tick;
    result.Grid = grid;
    if (grid >= mGrids.GetSize() || mHasFailed == true)
    {
        result.Edit.Status =
            mHasFailed == true ? VoxelSimulationStatus::Faulted : VoxelSimulationStatus::InvalidArgument;
        return result;
    }
    Grid& target = *mGrids[grid];
    if (request.Operation != voxel::VoxelEditOperation::Remove)
    {
        bool isDrawable = false;
        for (const PaletteItem& item : target.Items)
        {
            isDrawable = isDrawable == true || item.Material == request.Material;
        }
        if (isDrawable == false)
        {
            result.Edit.Status = VoxelSimulationStatus::InvalidArgument;
            return result;
        }
    }
    const uint64 start = time::NowTicks();
    gameplay::voxel::VoxelCharacterBox character;
    const bool hasCharacter = inoutWalk.GetBodyBox(character.CenterWorld, character.HalfExtentsMetres);
    result.Edit = target.Simulation.TryStageEdit(request, hasCharacter == true ? &character : nullptr);
    result.RebuildSeconds = ToSeconds(time::NowTicks() - start);
    if (result.Edit.Status != VoxelSimulationStatus::Success)
    {
        return result;
    }

    // Staging changes no face, but it can move the storage the scene borrows, also when it fails.
    const bool isDrawStaged = target.Meshes.TryStageUpdate(*target.Simulation.GetStagedMeshesOrNull());
    bindMeshes(target, inoutScene);
    if (isDrawStaged == false)
    {
        static_cast<void>(target.Simulation.DiscardEdit());
        result.Edit.Status = VoxelSimulationStatus::AllocationFailed;
        return result;
    }

    // The player's colliders change first because they can still refuse; publishing a staged edit cannot.
    Array<uint32> groups;
    Array<StaticColliderInstance> instances;
    WalkingController::StartStatus walkStatus = WalkingController::StartStatus::Ready;
    for (const VoxelChunkSurface& surface : target.Simulation.GetStagedSurfaces())
    {
        const uint32 group = target.FirstGroup + static_cast<uint32>(surface.Chunk);
        if (groups.TryAdd(group) == false ||
            (surface.Indices.IsEmpty() == false &&
             instances.TryAdd({surface.PositionsWorld.AsView(), surface.Indices.AsView(), {}, group}) == false))
        {
            walkStatus = WalkingController::StartStatus::GeometryUnavailable;
        }
    }
    if (walkStatus == WalkingController::StartStatus::Ready && groups.IsEmpty() == false)
    {
        walkStatus = inoutWalk.ReplaceGroups(groups.AsView(), instances.AsView());
    }
    if (walkStatus != WalkingController::StartStatus::Ready)
    {
        static_cast<void>(target.Simulation.DiscardEdit());
        target.Meshes.DiscardUpdate();
        result.Edit.Status = walkStatus == WalkingController::StartStatus::BodyObstructed
                                 ? VoxelSimulationStatus::Occupied
                                 : VoxelSimulationStatus::CollisionFailed;
        return result;
    }
    const VoxelSimulationStatus published = target.Simulation.PublishEdit();
    const uint64 collided = time::NowTicks();
    result.ColliderSeconds = ToSeconds(collided - start);
    if (published != VoxelSimulationStatus::Success)
    {
        target.Meshes.DiscardUpdate();
        // The player's surface has changed, so the World can no longer agree with itself.
        mHasFailed = true;
        result.Edit.Status = VoxelSimulationStatus::Faulted;
        return result;
    }
    target.Meshes.PublishUpdate();
    bindMeshes(target, inoutScene);
    for (const PaletteItem& item : target.Items)
    {
        inoutScene.Items[item.Item].IsIntentionallyExcluded = target.Meshes.FindMeshOrNull(item.Material) == nullptr;
    }
    result.DrawSeconds = ToSeconds(time::NowTicks() - collided);
    ++mRevision;
    return result;
}

VoxelSimulationStatus PlayerVoxels::TryDropBox(usize grid,
                                               math::Vector3d centerWorld,
                                               math::Vector3d halfExtentsMetres,
                                               math::Vector3d velocityWorld) noexcept
{
    if (grid >= mGrids.GetSize())
    {
        return VoxelSimulationStatus::InvalidArgument;
    }
    if (mBoxes.GetSize() >= MAX_BOXES)
    {
        return VoxelSimulationStatus::CapacityExceeded;
    }
    // The record comes first, so a body never exists without one.
    if (mBoxes.TryAdd({}) == false)
    {
        return VoxelSimulationStatus::AllocationFailed;
    }
    VoxelSimulation& simulation = mGrids[grid]->Simulation;
    const gameplay::voxel::VoxelBodyDescription description
    {
        .Shape = physics::collision::MakeBoxShape(halfExtentsMetres),
        .PositionWorld = centerWorld,
        .VelocityWorld = velocityWorld,
        .Binding = mBoxes.GetSize() - 1,
    };
    Box box{ .Grid = grid, .HalfExtentsMetres = halfExtentsMetres, .IsAlive = true };
    VoxelSimulationStatus status = simulation.TryAddBody(description, box.Body);
    if (status == VoxelSimulationStatus::Success)
    {
        status = simulation.TryGetBody(box.Body, box.State);
    }
    if (status == VoxelSimulationStatus::Success)
    {
        mBoxes[mBoxes.GetSize() - 1] = box;
    }
    else
    {
        mBoxes.RemoveLast();
    }
    return status;
}

bool PlayerVoxels::SyncBoxes(cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    bool hasChanged = false;
    for (usize index = 0; index < mBoxes.GetSize() && index < mBoxItemCount; ++index)
    {
        const Box& box = mBoxes[index];
        rr::RenderGraphItem& item = inoutScene.Items[mFirstBoxItem + index];
        const math::Affine3 boxToWorld = ComputeBoxToWorld(box.State.Pose, box.HalfExtentsMetres);
        const bool isExcluded = box.IsAlive == false;
        if (item.IsIntentionallyExcluded != isExcluded || (isExcluded == false && item.MeshToWorld != boxToWorld))
        {
            item.IsIntentionallyExcluded = isExcluded;
            item.MeshToWorld = boxToWorld;
            hasChanged = true;
        }
    }
    return hasChanged;
}

uint64 PlayerVoxels::GetRevision() const noexcept
{
    return mRevision;
}

usize PlayerVoxels::GetGridCount() const noexcept
{
    return mGrids.GetSize();
}

VoxelSimulation* PlayerVoxels::GetSimulationOrNull(usize grid) noexcept
{
    return grid < mGrids.GetSize() ? &mGrids[grid]->Simulation : nullptr;
}

VoxelSimulationStatus PlayerVoxels::GetFailure() const noexcept
{
    return mFailure;
}

BorrowedView<const PlayerVoxels::Box> PlayerVoxels::GetBoxes() const noexcept
{
    return mBoxes.AsView();
}
} // namespace ludus::first_person
