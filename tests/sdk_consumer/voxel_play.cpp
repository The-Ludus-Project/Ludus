// A saved, two-material voxel scene exercised through installed physics and gameplay APIs.
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/triangle_mesh.h>
#include <ludus/physics/rigid/rigid_world.h>

namespace
{
using namespace ludus;
using namespace foundation;
using namespace content::voxel;
using namespace gameplay::traversal;
using StartStatus = WalkingController::StartStatus;

constexpr float32 CELL_METRES = 0.25F;
constexpr math::Vector3d SPAWN{4, 1.85, 1.5};
constexpr usize CHUNKS = 2;
constexpr float64 TICK_SECONDS = 0.1;
constexpr float64 TOLERANCE_METRES = 0.01;
constexpr VoxelCellBox SUPPORT{{14, 0, 4}, {17, 0, 7}};
constexpr VoxelCellBox ENCLOSURE{{12, 1, 2}, {19, 10, 10}};

struct Scene final
{
    VoxelGrid Grid;
    VoxelChunkMeshCache Cache;
    WalkingController Walk;

    bool Load() noexcept
    {
        VoxelGrid source;
        Array<uint8> saved;
        return TryParseVoxelSource(R"({
            "format":"ludus.voxel-source","version":1,"cellSizeMetres":0.25,"size":[32,12,16],
            "palette":[{"baseColor":[180,170,160]},{"baseColor":[60,130,220]}],
            "boxes":[
                {"minimum":[0,0,0],"maximum":[32,1,16],"material":1},
                {"minimum":[20,1,0],"maximum":[32,2,16],"material":2},
                {"minimum":[26,2,0],"maximum":[27,11,16],"material":2}
            ]})",
                                   source)
                       .IsSuccess() == true &&
               TryCookVoxelGrid(source, saved).IsSuccess() == true &&
               TryDecodeVoxelAsset(saved.AsView(), Grid).IsSuccess() == true &&
               Cache.TryBuild(Grid).IsSuccess() == true && Publish(true) == StartStatus::Ready;
    }

    StartStatus Publish(bool isInitial) noexcept
    {
        StaticArray<Array<math::Vector3>, CHUNKS> positions;
        Array<StaticColliderInstance> instances;
        math::Affine3 transform;
        transform.Columns[0].X = CELL_METRES;
        transform.Columns[1].Y = CELL_METRES;
        transform.Columns[2].Z = CELL_METRES;
        for (uint32 x = 0; x < CHUNKS; ++x)
        {
            const VoxelChunkMesh* chunkOrNull = Cache.GetChunkMeshOrNull({x, 0, 0});
            if (chunkOrNull == nullptr)
            {
                return StartStatus::GeometryUnavailable;
            }
            for (const VoxelMeshVertex& vertex : chunkOrNull->Vertices)
            {
                if (positions[x].TryAdd(vertex.PositionGrid) == false)
                {
                    return StartStatus::GeometryUnavailable;
                }
            }
            for (const VoxelMeshSection& section : chunkOrNull->Sections)
            {
                if (instances.TryAdd(
                {
                    .PositionsMesh = positions[x].AsView(),
                    .TriangleIndices = {chunkOrNull->Indices.GetData() + section.FirstIndex, section.IndexCount},
                    .MeshToWorld = transform,
                    .VoxelGrid = 1,
                }) == false)
                {
                    return StartStatus::GeometryUnavailable;
                }
            }
        }
        return isInitial == true ? Walk.Start(instances.AsView(), SPAWN)
                                 : Walk.ReplaceStaticGeometry(instances.AsView());
    }

    bool Edit(const VoxelEditRequest& request) noexcept
    {
        VoxelEditPatch patch;
        VoxelEditReport report;
        return TryApplyVoxelEdit(Grid, request, patch).IsSuccess() == true &&
               Cache.TryApplyPatchAndUpdate(Grid, patch, report).IsSuccess() == true;
    }

    // Bracket the first occupied cell with two finite visibility queries on the actual controller.
    bool MatchesOracle(math::Vector3d directionWorld) const noexcept
    {
        constexpr float64 RANGE_METRES = 10;
        VoxelRayHit hit;
        const VoxelRay ray{SPAWN * (1 / CELL_METRES), directionWorld * (1 / CELL_METRES), RANGE_METRES};
        if (RaycastVoxelCells(Grid, ray, hit) != VoxelStatus::Success)
        {
            return false;
        }
        if (hit.IsHit == false)
        {
            return Walk.HasLineOfSight(SPAWN + directionWorld * RANGE_METRES);
        }
        return Walk.HasLineOfSight(SPAWN + directionWorld * (hit.Distance - TOLERANCE_METRES)) == true &&
               Walk.HasLineOfSight(SPAWN + directionWorld * (hit.Distance + TOLERANCE_METRES)) == false;
    }
};

// Install the actual chunk meshes into PhysicsRigid, then replace both seam neighbours while
// the same dynamic body remains in flight. The edited hole must remove its support.
struct Drop final
{
    static constexpr uint32 CAPACITY = 8;
    static constexpr uint32 POINTS = 32;
    static constexpr float64 RADIUS_METRES = 0.125;

    physics::collision::GeometryStore Store;
    physics::rigid::RigidWorld World;
    StaticArray<physics::rigid::BodyHandle, CHUNKS> Floors{};
    StaticArray<physics::collision::ShapeHandle, CHUNKS> Shapes{};
    physics::rigid::BodyHandle Ball;

    bool CheckCells(const VoxelGrid& grid) const noexcept
    {
        using namespace physics;
        // Probe each side of the seam, the hole, both materials, the tread and the wall.
        constexpr uint32 WIDTH = 32;
        constexpr float64 HEIGHT_METRES = 4;
        constexpr float64 RAY_TOLERANCE_METRES = 0.000001;
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const math::Vector3d originWorld{(x + 0.5) * CELL_METRES, HEIGHT_METRES, SPAWN.Z + CELL_METRES * 0.5};
            const collision::RaycastInput ray{originWorld, {0, -1, 0}, HEIGHT_METRES};
            VoxelRayHit cell;
            if (RaycastVoxelCells(
                    grid,
                    {originWorld * (1 / CELL_METRES), ray.DirectionMesh * (1 / CELL_METRES), HEIGHT_METRES},
                    cell) != VoxelStatus::Success)
            {
                return false;
            }
            collision::RaycastResult closest;
            for (const collision::ShapeHandle shape : Shapes)
            {
                const collision::TriangleMesh* meshOrNull = nullptr;
                collision::RaycastResult hit;
                if (Store.TryGetTriangleMesh(shape, meshOrNull) != collision::Status::Success ||
                    meshOrNull == nullptr || meshOrNull->RaycastClosest(ray, hit) != collision::Status::Success)
                {
                    return false;
                }
                if (hit.HasHit == true && (closest.HasHit == false || hit.DistanceMeters < closest.DistanceMeters))
                {
                    closest = hit;
                }
            }
            if (closest.HasHit != cell.IsHit ||
                (cell.IsHit == true &&
                 (closest.IsFrontFace == false || cell.CellX != x || cell.EnteredFace != VoxelFace::PositiveY ||
                  math::Abs(cell.Distance - closest.DistanceMeters) > RAY_TOLERANCE_METRES ||
                  math::Abs(closest.PositionMesh.Y - (cell.CellY + 1) * static_cast<float64>(CELL_METRES)) >
                      RAY_TOLERANCE_METRES)))
            {
                return false;
            }
        }
        return true;
    }

    bool Install(const VoxelChunkMeshCache& cache, bool isReplacing) noexcept
    {
        using namespace physics;
        for (uint32 x = 0; x < CHUNKS; ++x)
        {
            const VoxelChunkMesh* chunkOrNull = cache.GetChunkMeshOrNull({x, 0, 0});
            if (chunkOrNull == nullptr)
            {
                return false;
            }
            Array<math::Vector3> positions;
            for (const VoxelMeshVertex& vertex : chunkOrNull->Vertices)
            {
                if (positions.TryAdd(vertex.PositionGrid * CELL_METRES) == false)
                {
                    return false;
                }
            }
            collision::TriangleMesh mesh;
            collision::ShapeHandle shape;
            if (collision::TriangleMesh::TryCook(
                    { .PositionsMesh = positions.AsView(), .Indices = chunkOrNull->Indices.AsView() },
                    {},
                    mesh)
                        .Result != collision::Status::Success ||
                Store.TryAddTriangleMesh(Move(mesh), shape) != collision::Status::Success ||
                (isReplacing == true && World.TryDestroyBody(Floors[x]) != rigid::Status::Success))
            {
                return false;
            }
            Shapes[x] = shape;
            const rigid::BodyColliderDescription floor{ .Shape = shape, .ShouldContributeMass = false };
            if (World.TryCreateBody({ .Motion = rigid::MotionType::Static, .Colliders = {&floor, 1} }, Floors[x]) !=
                rigid::Status::Success)
            {
                return false;
            }
        }
        return true;
    }

    bool Start(const VoxelChunkMeshCache& cache) noexcept
    {
        using namespace physics;
        collision::ShapeHandle sphere;
        if (Store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
            Store.TryAddPrimitive(collision::MakeSphereShape(RADIUS_METRES), sphere) != collision::Status::Success ||
            World.TryInitialize(Store,
                                {
                                    .MaxBodies = CAPACITY,
                                    .MaxColliders = CAPACITY,
                                    .MaxPendingCommands = CAPACITY,
                                    .MaxContactPairs = CAPACITY,
                                    .MaxContactPoints = POINTS,
                                    .MaxSolverRows = POINTS * rigid::CONTACT_POINT_ROW_COUNT,
                                    .MaxIslands = CAPACITY,
                                    .MaxJoints = 1,
                                }) != rigid::Status::Success ||
            Install(cache, false) == false)
        {
            return false;
        }
        const rigid::BodyColliderDescription ball{ .Shape = sphere };
        return World.TryCreateBody({ .Pose = { .PositionWorld = {SPAWN.X, 0.5, SPAWN.Z} }, .Colliders = {&ball, 1} },
                                   Ball) == rigid::Status::Success;
    }

    bool CheckHeight(bool shouldRest) noexcept
    {
        using namespace physics;
        constexpr uint32 STEPS = 60;
        for (uint32 step = 0; step < STEPS; ++step)
        {
            if (World.Step().Result != rigid::Status::Success)
            {
                return false;
            }
        }
        rigid::BodyState state;
        if (World.TryGetBodyState(Ball, state) != rigid::Status::Success)
        {
            return false;
        }
        return shouldRest == true
                   ? math::Abs(state.Pose.PositionWorld.Y - CELL_METRES - RADIUS_METRES) < TOLERANCE_METRES
                   : state.Pose.PositionWorld.Y < 0;
    }
};
} // namespace

bool ExerciseVoxelPlay(ludus::foundation::uint64& outRebuildNanoseconds,
                       ludus::foundation::uint64& outEditNanoseconds) noexcept
{
    Scene scene;
    if (scene.Load() == false || scene.MatchesOracle({0, -1, 0}) == false || scene.MatchesOracle({1, 0, 0}) == false ||
        scene.MatchesOracle({-1, 0, 0}) == false || scene.MatchesOracle({0, 1, 0}) == false ||
        scene.MatchesOracle({0, 0, 1}) == false)
    {
        return false;
    }
    Drop drop;
    if (drop.Start(scene.Cache) == false || drop.CheckCells(scene.Grid) == false || drop.CheckHeight(true) == false)
    {
        return false;
    }
    const WalkingUpdate resting = scene.Walk.Advance(WalkingInput{}, TICK_SECONDS);
    if (resting.IsGrounded == false || math::Abs(resting.FeetWorld.Y - CELL_METRES) > TOLERANCE_METRES)
    {
        return false;
    }
    constexpr uint32 WALK_TICKS = 11;
    for (uint32 tick = 0; tick < WALK_TICKS; ++tick)
    {
        const WalkingUpdate moved = scene.Walk.Advance(WalkingInput{ .VelocityWorld = {2, 0, 1} }, TICK_SECONDS);
        if (moved.IsGrounded == false)
        {
            return false;
        }
    }
    const WalkingUpdate blocked = scene.Walk.Advance(WalkingInput{ .VelocityWorld = {2, 0, 1} }, TICK_SECONDS);
    const WalkingUpdate sliding = scene.Walk.Advance(WalkingInput{ .VelocityWorld = {2, 0, 1} }, TICK_SECONDS);
    constexpr float64 WALL_METRES = 6.5;
    if (blocked.FeetWorld.X < WALL_METRES - WalkingBodyDimensions::DEFAULT_HALF_WIDTH_METRES - TOLERANCE_METRES ||
        sliding.FeetWorld.X > WALL_METRES - WalkingBodyDimensions::DEFAULT_HALF_WIDTH_METRES ||
        sliding.FeetWorld.Z <= blocked.FeetWorld.Z ||
        math::Abs(sliding.FeetWorld.Y - 2 * CELL_METRES) > TOLERANCE_METRES ||
        scene.Walk.Place(SPAWN) != StartStatus::Ready)
    {
        return false;
    }
    // The box is wholly inside this addition, so a surface overlap test alone would miss it.
    if (scene.Edit({VoxelEditOperation::Add, ENCLOSURE, 2}) == false ||
        scene.Publish(false) != StartStatus::SpawnObstructed ||
        scene.Walk.Advance(WalkingInput{}, TICK_SECONDS).IsGrounded == false ||
        scene.Walk.HasLineOfSight(SPAWN + math::Vector3d{0, 2, 0}) == false ||
        scene.Edit({VoxelEditOperation::Remove, ENCLOSURE}) == false)
    {
        return false;
    }
    const time::Timestamp start = time::Now();
    if (scene.Edit({VoxelEditOperation::Remove, SUPPORT}) == false)
    {
        return false;
    }
    const time::Timestamp meshed = time::Now();
    if (scene.Publish(false) != StartStatus::Ready)
    {
        return false;
    }
    const time::Timestamp ready = time::Now();
    outRebuildNanoseconds = ready.Nanoseconds - meshed.Nanoseconds;
    outEditNanoseconds = ready.Nanoseconds - start.Nanoseconds;
    if (scene.MatchesOracle({0, -1, 0}) == false || drop.Install(scene.Cache, true) == false ||
        drop.CheckCells(scene.Grid) == false || drop.CheckHeight(false) == false)
    {
        return false;
    }
    const WalkingUpdate falling = scene.Walk.Advance(WalkingInput{}, TICK_SECONDS);
    return falling.IsGrounded == false && falling.FeetWorld.Y < CELL_METRES - TOLERANCE_METRES;
}
