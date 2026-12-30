#include "voxel_physics_fixture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/physics/voxel_simulation.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/rigid/body.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

bool ExerciseInstalledVoxelPhysics() noexcept;

namespace
{
using namespace voxel_physics_fixture;
using namespace ludus::gameplay::voxel;
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
using Status = VoxelSimulationStatus;
using Operation = voxel::VoxelEditOperation;

constexpr float64 HALF_BOX = 0.2;
constexpr float64 REST_TOLERANCE = 0.02;
constexpr uint32 SETTLE_TICKS = 180;
constexpr float64 LANE_Z = 2.125;

/// Deterministic generator for fixed ray and edit sets (Numerical Recipes' 32-bit constants).
struct Sequence final
{
    uint32 State = 1;

    uint32 GetNext() noexcept
    {
        constexpr uint32 MULTIPLIER = 1664525;
        constexpr uint32 INCREMENT = 1013904223;
        constexpr uint32 HIGH_BITS = 16;
        State = State * MULTIPLIER + INCREMENT;
        return State >> HIGH_BITS;
    }
    uint32 GetBelow(uint32 bound) noexcept
    {
        return GetNext() % bound;
    }
    float64 GetBetween(float64 minimum, float64 maximum) noexcept
    {
        constexpr float64 RANGE = 65536.0;
        return minimum + (maximum - minimum) * (GetNext() / RANGE);
    }
};

void Start(VoxelSimulation& inoutSimulation, const VoxelSimulationSettings& settings = {})
{
    voxel::VoxelGrid grid;
    REQUIRE(MakeCourse(grid) == true);
    REQUIRE(inoutSimulation.TryInitialize(Move(grid), settings) == Status::Success);
}

rigid::BodyHandle
AddBox(VoxelSimulation& inoutSimulation, math::Vector3d positionWorld, math::Vector3d velocityWorld = {})
{
    rigid::BodyHandle body;
    REQUIRE(inoutSimulation.TryAddBody(
                {
                    .Shape = collision::MakeBoxShape({HALF_BOX, HALF_BOX, HALF_BOX}),
                    .PositionWorld = positionWorld,
                    .VelocityWorld = velocityWorld,
                },
                body) == Status::Success);
    return body;
}

void StepMany(VoxelSimulation& inoutSimulation, uint32 ticks)
{
    for (uint32 tick = 0; tick < ticks; ++tick)
    {
        REQUIRE(inoutSimulation.TryStep() == Status::Success);
    }
}

rigid::BodyState GetState(const VoxelSimulation& simulation, rigid::BodyHandle body)
{
    rigid::BodyState state;
    REQUIRE(simulation.TryGetBody(body, state) == Status::Success);
    return state;
}

voxel::VoxelEditRequest MakeEdit(Operation operation,
                                 const voxel::VoxelCellCoordinate& minimum,
                                 const voxel::VoxelCellCoordinate& maximum,
                                 uint16 material = 0)
{
    return { .Operation = operation, .Box = { .Minimum = minimum, .Maximum = maximum }, .Material = material };
}

/// Compares every chunk collider with one cooked from scratch for the same cells.
void RequireSurfacesMatchFreshBuild(const VoxelSimulation& simulation, const VoxelSimulationSettings& settings)
{
    voxel::VoxelGrid copy;
    const voxel::VoxelGrid& grid = simulation.GetGrid();
    copy.SizeX = grid.SizeX;
    copy.SizeY = grid.SizeY;
    copy.SizeZ = grid.SizeZ;
    copy.CellSizeMicrometres = grid.CellSizeMicrometres;
    REQUIRE(copy.Palette.TryAddRange(grid.Palette.AsView()) == true);
    REQUIRE(copy.Cells.TryAddRange(grid.Cells.AsView()) == true);
    VoxelSimulation fresh;
    REQUIRE(fresh.TryInitialize(Move(copy), settings) == Status::Success);
    for (usize chunk = 0; chunk < simulation.GetMeshes().GetLinearChunkCount(); ++chunk)
    {
        VoxelChunkSurface edited;
        VoxelChunkSurface rebuilt;
        REQUIRE(simulation.TryBuildSurface(chunk, edited) == Status::Success);
        REQUIRE(fresh.TryBuildSurface(chunk, rebuilt) == Status::Success);
        REQUIRE(edited.PositionsWorld.GetSize() == rebuilt.PositionsWorld.GetSize());
        REQUIRE(edited.Indices.GetSize() == rebuilt.Indices.GetSize());
        REQUIRE(edited.NeighbourIndices.GetSize() == rebuilt.NeighbourIndices.GetSize());
        bool isEqual = true;
        for (usize index = 0; index < edited.PositionsWorld.GetSize(); ++index)
        {
            isEqual = isEqual == true && edited.PositionsWorld[index] == rebuilt.PositionsWorld[index];
        }
        for (usize index = 0; index < edited.Indices.GetSize(); ++index)
        {
            isEqual = isEqual == true && edited.Indices[index] == rebuilt.Indices[index];
        }
        for (usize index = 0; index < edited.NeighbourIndices.GetSize(); ++index)
        {
            isEqual = isEqual == true && edited.NeighbourIndices[index] == rebuilt.NeighbourIndices[index];
        }
        REQUIRE(isEqual == true);
    }
}

/// Fires a fixed ray set through the colliders and the V1 cell oracle.
void RequireRaysMatchOracle(VoxelSimulation& inoutSimulation, const math::Affine3& objectToWorld)
{
    constexpr uint32 RAY_COUNT = 2000;
    constexpr float64 MARGIN_CELLS = 4.0;
    constexpr float64 DISTANCE_TOLERANCE_METRES = 1.0e-4;
    constexpr float64 REACH_CELLS = 128.0;
    const voxel::VoxelGrid& grid = inoutSimulation.GetGrid();
    const float64 cellMetres = CELL_METRES;
    const auto toWorld = [&](math::Vector3d pointGrid, float64 translation) {
        const auto widen = [](math::Vector3 value) {
            return math::Vector3d{static_cast<float64>(value.X),
                                  static_cast<float64>(value.Y),
                                  static_cast<float64>(value.Z)};
        };
        return widen(objectToWorld.Columns[0]) * (pointGrid.X * cellMetres) +
               widen(objectToWorld.Columns[1]) * (pointGrid.Y * cellMetres) +
               widen(objectToWorld.Columns[2]) * (pointGrid.Z * cellMetres) +
               widen(objectToWorld.Translation) * translation;
    };
    Sequence random;
    uint32 hitCount = 0;
    for (uint32 ray = 0; ray < RAY_COUNT; ++ray)
    {
        // Start above the grid or beside it, always in empty space, and aim at a random point inside.
        const math::Vector3d originGrid{random.GetBetween(-MARGIN_CELLS, grid.SizeX + MARGIN_CELLS),
                                        random.GetBetween(grid.SizeY + 0.5, grid.SizeY + MARGIN_CELLS),
                                        random.GetBetween(-MARGIN_CELLS, grid.SizeZ + MARGIN_CELLS)};
        const math::Vector3d targetGrid{random.GetBetween(0, grid.SizeX),
                                        random.GetBetween(0, grid.SizeY),
                                        random.GetBetween(0, grid.SizeZ)};
        const math::Vector3d directionGrid = targetGrid - originGrid;
        const math::Vector3d pathWorld = toWorld(directionGrid, 0);
        const float64 metresPerUnit = math::Length(pathWorld);
        voxel::VoxelRayHit expected;
        REQUIRE(voxel::RaycastVoxelCells(grid,
                                         {
                                             .Origin = originGrid,
                                             .Direction = directionGrid,
                                             .MaxDistance = REACH_CELLS / math::Length(directionGrid),
                                         },
                                         expected) == voxel::VoxelStatus::Success);
        VoxelSurfaceHit actual;
        REQUIRE(inoutSimulation.Raycast(toWorld(originGrid, 1),
                                        pathWorld * (1 / metresPerUnit),
                                        metresPerUnit * REACH_CELLS / math::Length(directionGrid),
                                        actual) == Status::Success);
        CAPTURE(ray);
        REQUIRE(actual.IsHit == expected.IsHit);
        if (expected.IsHit == true)
        {
            ++hitCount;
            REQUIRE(actual.Cell == voxel::VoxelCellCoordinate{expected.CellX, expected.CellY, expected.CellZ});
            REQUIRE(actual.Face == expected.EnteredFace);
            REQUIRE(actual.Material == expected.Material);
            REQUIRE(math::Abs(actual.DistanceMetres - expected.Distance * metresPerUnit) < DISTANCE_TOLERANCE_METRES);
        }
    }
    REQUIRE(hitCount > RAY_COUNT / 2);
}
} // namespace

TEST_CASE("The installed voxel scene rests, rejects an occupied edit and falls when dug out", "[physics][voxel]")
{
    REQUIRE(ExerciseInstalledVoxelPhysics() == true);
}

TEST_CASE("A sliding body crosses a chunk seam exactly as it crosses an interior cell edge", "[physics][voxel]")
{
    // Cells 16 and 8 are a chunk seam and an interior edge. Bodies start one box and a half before each.
    constexpr float64 RUN_UP = 0.6;
    constexpr float64 SPEED = 4.0;
    constexpr float64 PATH_TOLERANCE = 0.001;
    constexpr float64 SEAM_X = 16 * CELL_METRES;
    constexpr float64 INTERIOR_X = 8 * CELL_METRES;
    const auto slide = [&](float64 edgeX, math::Vector3d& outEnd, float64& outHighest) {
        VoxelSimulation simulation;
        Start(simulation);
        const rigid::BodyHandle body =
            AddBox(simulation, {edgeX - RUN_UP, FLOOR_METRES + HALF_BOX + 0.001, LANE_Z}, {SPEED, 0, 0});
        outHighest = 0;
        for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
        {
            StepMany(simulation, 1);
            outHighest = math::Max(outHighest, GetState(simulation, body).Pose.PositionWorld.Y);
        }
        outEnd = GetState(simulation, body).Pose.PositionWorld - math::Vector3d{edgeX, 0, 0};
    };
    math::Vector3d seamEnd;
    math::Vector3d interiorEnd;
    float64 seamHighest = 0;
    float64 interiorHighest = 0;
    slide(SEAM_X, seamEnd, seamHighest);
    slide(INTERIOR_X, interiorEnd, interiorHighest);
    REQUIRE(seamEnd.X > HALF_BOX); // It crossed completely.
    REQUIRE(math::Length(seamEnd - interiorEnd) < PATH_TOLERANCE);
    REQUIRE(math::Abs(seamHighest - interiorHighest) < PATH_TOLERANCE);
    REQUIRE(seamHighest < FLOOR_METRES + HALF_BOX + REST_TOLERANCE);
}

TEST_CASE("A one-cell step and a wall block bodies, and a body rests on the step", "[physics][voxel]")
{
    VoxelSimulation simulation;
    Start(simulation);
    constexpr float64 STEP_X = STEP_FIRST_X * CELL_METRES;
    constexpr float64 WALL_X = WALL_FIRST_X * CELL_METRES;
    constexpr float64 STEP_TOP = FLOOR_METRES + CELL_METRES;
    const rigid::BodyHandle blocked = AddBox(simulation, {STEP_X - 1, FLOOR_METRES + HALF_BOX + 0.001, 1}, {4, 0, 0});
    const rigid::BodyHandle resting = AddBox(simulation, {STEP_X + 1, STEP_TOP + 1, 1});
    // Fast enough to cross the wall in one tick without continuous collision.
    const rigid::BodyHandle fast = AddBox(simulation, {WALL_X - 1, STEP_TOP + 1, 3}, {60, 0, 0});
    float64 farthestBlocked = 0;
    float64 farthestFast = 0;
    for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        StepMany(simulation, 1);
        farthestBlocked = math::Max(farthestBlocked, GetState(simulation, blocked).Pose.PositionWorld.X);
        farthestFast = math::Max(farthestFast, GetState(simulation, fast).Pose.PositionWorld.X);
    }
    REQUIRE(farthestBlocked > STEP_X - HALF_BOX - REST_TOLERANCE);
    REQUIRE(farthestBlocked < STEP_X - HALF_BOX + REST_TOLERANCE);
    REQUIRE(math::Abs(GetState(simulation, resting).Pose.PositionWorld.Y - STEP_TOP - HALF_BOX) < REST_TOLERANCE);
    REQUIRE(farthestFast < WALL_X - HALF_BOX + REST_TOLERANCE);
}

TEST_CASE("A box that slides into a step or a wall stops there and comes to rest", "[physics][voxel]")
{
    // The centre of a box on the floor is below the top of the step, and the wall is taller than the box.
    constexpr float64 STEP_X = STEP_FIRST_X * CELL_METRES;
    constexpr float64 RUN_UP = 1.2;
    constexpr float64 REST_SPEED = 0.001;
    constexpr float64 REST_HEIGHT = FLOOR_METRES + HALF_BOX;
    constexpr float64 LIFT_TOLERANCE = 0.1;
    constexpr float64 TIPPING_SPEED = 10.0; // Faster, the box may tip over against the low step.
    const float64 speed = GENERATE(4.5, 6.0, 8.0, 12.0, 20.0);
    const float64 laneZ = GENERATE(1.0, 2.125, 3.2);
    const bool isWall = GENERATE(false, true);
    CAPTURE(speed, laneZ, isWall);
    voxel::VoxelGrid grid;
    REQUIRE(MakeCourse(grid) == true);
    if (isWall == true)
    {
        FillCells(grid,
                  {
                      .Minimum = { .X = STEP_FIRST_X, .Y = FLOOR_CELLS },
                      .Maximum = { .X = STEP_FIRST_X, .Y = WALL_CELLS - 1, .Z = SIZE_Z - 1 },
                  },
                  WALL_MATERIAL);
    }
    VoxelSimulation simulation;
    REQUIRE(simulation.TryInitialize(Move(grid), {}) == Status::Success);
    const rigid::BodyHandle body = AddBox(simulation, {STEP_X - RUN_UP, REST_HEIGHT + 0.05, laneZ}, {speed, 0, 0});
    float64 highest = 0;
    float64 farthest = 0;
    for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        StepMany(simulation, 1);
        const math::Vector3d position = GetState(simulation, body).Pose.PositionWorld;
        farthest = math::Max(farthest, position.X);
        highest = math::Max(highest, position.Y);
        REQUIRE(position.X < STEP_X);
    }
    const rigid::BodyState rest = GetState(simulation, body);
    REQUIRE(math::Length(rest.LinearVelocityWorld) < REST_SPEED);
    REQUIRE(math::Abs(rest.Pose.PositionWorld.Y - REST_HEIGHT) < REST_TOLERANCE);
    // A fast box tips against the step, which is lower than its top, and lands behind where it hit.
    REQUIRE(farthest > STEP_X - HALF_BOX - REST_TOLERANCE);
    REQUIRE(rest.Pose.PositionWorld.X > STEP_X - RUN_UP);
    if (isWall == true || speed < TIPPING_SPEED)
    {
        REQUIRE(highest < REST_HEIGHT + LIFT_TOLERANCE);
    }
}

TEST_CASE("Removing the cells under a resting body lets it fall out of the grid", "[physics][voxel]")
{
    VoxelSimulation simulation;
    Start(simulation);
    const rigid::BodyHandle body = AddBox(simulation, {4, FLOOR_METRES + HALF_BOX + 0.01, LANE_Z});
    const rigid::BodyHandle other = AddBox(simulation, {1, FLOOR_METRES + HALF_BOX + 0.01, LANE_Z});
    StepMany(simulation, SETTLE_TICKS);
    REQUIRE(math::Length(GetState(simulation, body).LinearVelocityWorld) < 0.001);
    const VoxelEditOutcome removed =
        simulation.TryEdit(MakeEdit(Operation::Remove, {12, 0, 4}, {20, FLOOR_CELLS - 1, 12}));
    REQUIRE(removed.Status == Status::Success);
    StepMany(simulation, SETTLE_TICKS / 2);
    REQUIRE(GetState(simulation, body).Pose.PositionWorld.Y < 0);
    REQUIRE(math::Abs(GetState(simulation, other).Pose.PositionWorld.Y - FLOOR_METRES - HALF_BOX) < REST_TOLERANCE);
    // It keeps falling until it is removed; the other body stays.
    constexpr uint32 FALL_TICKS = 300;
    StepMany(simulation, FALL_TICKS);
    rigid::BodyState state;
    REQUIRE(simulation.TryGetBody(body, state) == Status::InvalidBody);
    REQUIRE(simulation.GetBodies().GetSize() == 1);
    REQUIRE(simulation.GetBodies()[0] == other);
}

TEST_CASE("Filling cells is rejected exactly where a body or the character stands", "[physics][voxel]")
{
    VoxelSimulation simulation;
    Start(simulation);
    // Centred in cell (8, 2, 8) and smaller than it, so that filling all 27 cells around it encloses it completely.
    constexpr float64 SMALL_RADIUS = 0.1;
    const math::Vector3d centerWorld{8.5 * CELL_METRES, FLOOR_METRES + SMALL_RADIUS + 0.001, 8.5 * CELL_METRES};
    rigid::BodyHandle body;
    REQUIRE(simulation.TryAddBody({ .Shape = collision::MakeSphereShape(SMALL_RADIUS), .PositionWorld = centerWorld },
                                  body) == Status::Success);
    StepMany(simulation, SETTLE_TICKS);
    const uint64 stateHash = simulation.ComputeStateHash();
    const auto requireOccupied = [&](const voxel::VoxelEditRequest& request, const VoxelCharacterBox* characterOrNull) {
        const VoxelEditOutcome outcome = simulation.TryEdit(request, characterOrNull);
        REQUIRE(outcome.Status == Status::Occupied);
        REQUIRE(DescribeVoxelSimulationFailure(outcome.Status).empty() == false);
        REQUIRE(simulation.HasStagedEdit() == false);
        REQUIRE(simulation.GetRevision() == 1);
        REQUIRE(voxel::GetVoxelCell(simulation.GetGrid(), 8, FLOOR_CELLS, 8) == 0);
    };
    requireOccupied(MakeEdit(Operation::Add, {8, 2, 8}, {8, 2, 8}, 1), nullptr);
    requireOccupied(MakeEdit(Operation::Add, {7, 2, 7}, {9, 4, 9}, 1), nullptr);
    requireOccupied(MakeEdit(Operation::Add, {0, 2, 0}, {SIZE_X - 1, SIZE_Y - 1, SIZE_Z - 1}, 1), nullptr);
    REQUIRE(simulation.ComputeStateHash() == stateHash);

    // The character's box is 0.48 m wide: it covers cells 27 to 29 and reaches cell 30 only within its skin.
    const VoxelCharacterBox character
    {
        .CenterWorld = {28.5 * CELL_METRES, 1.625, 2},
        .HalfExtentsMetres = {0.24, 0.875, 0.24},
    };
    requireOccupied(MakeEdit(Operation::Add, {28, 3, 8}, {28, 3, 8}, 1), &character);
    requireOccupied(MakeEdit(Operation::Add, {24, 3, 4}, {33, 12, 12}, 1), &character);

    // Cells beside the sphere and the character are free to fill, and painting occupied cells never conflicts.
    REQUIRE(simulation.TryEdit(MakeEdit(Operation::Add, {9, 2, 8}, {9, 2, 8}, 1)).Status == Status::Success);
    REQUIRE(simulation.TryEdit(MakeEdit(Operation::Add, {31, 3, 8}, {31, 3, 8}, 1), &character).Status ==
            Status::Success);
    const VoxelEditOutcome painted =
        simulation.TryEdit(MakeEdit(Operation::Paint, {8, 1, 8}, {8, 1, 8}, 3), &character);
    REQUIRE(painted.Status == Status::Success);
    REQUIRE(painted.RebuiltMeshCount > 0);
    REQUIRE(painted.RebuiltColliderCount == 0);
}

TEST_CASE("An edit publishes cells, meshes and colliders together or not at all", "[physics][voxel]")
{
    VoxelSimulation simulation;
    REQUIRE(simulation.TryStageEdit(MakeEdit(Operation::Remove, {}, {})).Status == Status::InvalidPhase);
    Start(simulation);
    REQUIRE(simulation.GetRevision() == 1);
    // One cell at the corner where four chunk columns meet in X and Y.
    const voxel::VoxelEditRequest add = MakeEdit(Operation::Add, {16, 5, 0}, {16, 5, 0}, 2);
    const math::Vector3d originWorld{16.5 * CELL_METRES, 3.5, 0.6 * CELL_METRES};
    const auto getHitY = [&]() {
        VoxelSurfaceHit hit;
        REQUIRE(simulation.Raycast(originWorld, {0, -1, 0}, 10, hit) == Status::Success);
        REQUIRE(hit.IsHit == true);
        return hit.Cell.Y;
    };
    REQUIRE(getHitY() == FLOOR_CELLS - 1);
    const usize meshIndices = simulation.GetMeshes().GetChunkMeshOrNull({1, 0, 0})->Indices.GetSize();

    VoxelEditOutcome staged = simulation.TryStageEdit(add);
    REQUIRE(staged.Status == Status::Success);
    REQUIRE(staged.Revision == 2);
    REQUIRE(staged.ChangedCellCount == 1);
    REQUIRE(staged.RebuiltColliderCount == 2);
    REQUIRE(simulation.GetStagedSurfaces().GetSize() == 2);
    REQUIRE(simulation.GetStagedMeshesOrNull() != nullptr);
    REQUIRE(simulation.GetStagedMeshesOrNull()->Chunks.GetSize() == staged.RebuiltMeshCount);
    REQUIRE(simulation.GetRevision() == 1);
    REQUIRE(simulation.GetMeshes().GetChunkMeshOrNull({1, 0, 0})->Indices.GetSize() == meshIndices);
    REQUIRE(simulation.TryStep() == Status::InvalidPhase);
    REQUIRE(simulation.TryStageEdit(add).Status == Status::InvalidPhase);
    REQUIRE(simulation.DiscardEdit() == Status::Success);
    REQUIRE(simulation.DiscardEdit() == Status::InvalidPhase);
    REQUIRE(simulation.GetRevision() == 1);
    REQUIRE(voxel::GetVoxelCell(simulation.GetGrid(), 16, 5, 0) == 0);
    REQUIRE(getHitY() == FLOOR_CELLS - 1);

    REQUIRE(simulation.TryStageEdit(add).Status == Status::Success);
    REQUIRE(simulation.PublishEdit() == Status::Success);
    REQUIRE(simulation.GetRevision() == 2);
    REQUIRE(simulation.GetMeshes().GetChunkMeshOrNull({1, 0, 0})->Indices.GetSize() > meshIndices);
    REQUIRE(getHitY() == 5);
    REQUIRE(simulation.GetStagedSurfaces().GetSize() == 0);
    REQUIRE(simulation.GetStagedMeshesOrNull() == nullptr);
    REQUIRE(simulation.PublishEdit() == Status::InvalidPhase);

    const VoxelEditOutcome unchanged = simulation.TryEdit(add);
    REQUIRE(unchanged.Status == Status::InvalidEdit);
    REQUIRE(unchanged.Edit.Status == voxel::VoxelStatus::DuplicateEntry);
    REQUIRE(simulation.TryEdit(MakeEdit(Operation::Remove, {}, {SIZE_X, 0, 0})).Status == Status::InvalidEdit);
    REQUIRE(simulation.GetRevision() == 2);
}

TEST_CASE("Collider rays agree with the cell oracle before and after edits", "[physics][voxel]")
{
    // Identity; a rotation by the 3-4-5 angle about Y with unequal scale; and a mirrored grid.
    constexpr float32 COSINE = 0.8F;
    constexpr float32 SINE = 0.6F;
    math::Affine3 rotated{};
    rotated.Columns[0] = {COSINE * 2, 0, -SINE * 2};
    rotated.Columns[1] = {0, 0.5F, 0};
    rotated.Columns[2] = {SINE, 0, COSINE};
    rotated.Translation = {-3, 2, 7};
    math::Affine3 mirrored{};
    mirrored.Columns[0] = {-1, 0, 0};
    mirrored.Translation = {12, 0, 0};
    for (const math::Affine3& objectToWorld : {math::Affine3{}, rotated, mirrored})
    {
        VoxelSimulation simulation;
        const VoxelSimulationSettings settings{ .ObjectToWorld = objectToWorld };
        Start(simulation, settings);
        RequireRaysMatchOracle(simulation, objectToWorld);
        Sequence random;
        for (uint32 edit = 0; edit < 40; ++edit)
        {
            const voxel::VoxelCellCoordinate minimum{random.GetBelow(SIZE_X - 4),
                                                     random.GetBelow(SIZE_Y - 4),
                                                     random.GetBelow(SIZE_Z - 4)};
            const voxel::VoxelCellCoordinate maximum{minimum.X + random.GetBelow(4),
                                                     minimum.Y + random.GetBelow(4),
                                                     minimum.Z + random.GetBelow(4)};
            const Operation operation = random.GetBelow(3) == 0 ? Operation::Remove : Operation::Add;
            const VoxelEditOutcome outcome = simulation.TryEdit(MakeEdit(operation, minimum, maximum, 2));
            REQUIRE((outcome.Status == Status::Success || outcome.Status == Status::InvalidEdit));
        }
        REQUIRE(simulation.GetRevision() > 20);
        RequireRaysMatchOracle(simulation, objectToWorld);
        RequireSurfacesMatchFreshBuild(simulation, settings);
        // Painting regroups the drawn triangles by material and keeps the colliders.
        const VoxelEditOutcome painted =
            simulation.TryEdit(MakeEdit(Operation::Paint, {}, {SIZE_X / 2, SIZE_Y - 1, SIZE_Z / 2}, 1));
        REQUIRE(painted.Status == Status::Success);
        REQUIRE(painted.RebuiltMeshCount > 0);
        REQUIRE(painted.RebuiltColliderCount == 0);
        RequireRaysMatchOracle(simulation, objectToWorld);
    }
}

TEST_CASE("Placements, settings and bodies outside the contract are refused", "[physics][voxel]")
{
    voxel::VoxelGrid grid;
    REQUIRE(MakeCourse(grid) == true);
    VoxelSimulation simulation;
    math::Affine3 sheared{};
    sheared.Columns[1] = {0.5F, 1, 0};
    math::Affine3 flat{};
    flat.Columns[2] = {0, 0, 0};
    math::Affine3 distant{};
    distant.Translation = {1.0e6F, 0, 0};
    for (const math::Affine3& objectToWorld : {sheared, flat, distant})
    {
        REQUIRE(simulation.TryInitialize(Move(grid),
                                         {
                                             .ObjectToWorld = objectToWorld,
                                         }) == Status::UnsupportedPlacement);
        REQUIRE(grid.Cells.GetSize() == usize{SIZE_X} * SIZE_Y * SIZE_Z);
    }
    REQUIRE(simulation.TryInitialize(Move(grid), { .MaxBodies = 0 }) == Status::InvalidArgument);
    REQUIRE(simulation.TryInitialize(Move(grid), { .MaxBodies = 1 }) == Status::Success);
    REQUIRE(simulation.TryInitialize(Move(grid), {}) == Status::InvalidPhase);

    rigid::BodyHandle body;
    const auto add = [&](const collision::ConvexShape& shape, math::Vector3d positionWorld) {
        return simulation.TryAddBody({ .Shape = shape, .PositionWorld = positionWorld }, body);
    };
    REQUIRE(add(collision::MakeSphereShape(0), {4, 3, 2}) == Status::InvalidArgument);
    REQUIRE(add(collision::MakeSphereShape(HALF_BOX), {4, FLOOR_METRES, 2}) == Status::Occupied);
    // Wholly inside the two-cell floor: no surface is touched.
    REQUIRE(add(collision::MakeSphereShape(0.05), {4.1, CELL_METRES, 2.1}) == Status::Occupied);
    REQUIRE(add(collision::MakeSphereShape(HALF_BOX), {4, 3, 2}) == Status::Success);
    REQUIRE(add(collision::MakeSphereShape(HALF_BOX), {6, 3, 2}) == Status::CapacityExceeded);
    REQUIRE(simulation.TryRemoveBody(body) == Status::Success);
    REQUIRE(simulation.TryRemoveBody(body) == Status::InvalidBody);
    REQUIRE(add(collision::MakeSphereShape(HALF_BOX), {6, 3, 2}) == Status::Success);
}

TEST_CASE("A pile grows its contact storage instead of failing a tick", "[physics][voxel]")
{
    VoxelSimulation simulation;
    constexpr uint32 BODY_COUNT = 27;
    Start(simulation, { .MaxBodies = BODY_COUNT });
    for (uint32 index = 0; index < BODY_COUNT; ++index)
    {
        const uint32 layer = index / 9;
        const uint32 row = index / 3 % 3;
        AddBox(simulation, {3.6 + 0.41 * (index % 3), FLOOR_METRES + 0.25 + 0.41 * layer, 1.6 + 0.41 * row});
    }
    StepMany(simulation, SETTLE_TICKS);
    REQUIRE(simulation.GetBodies().GetSize() == BODY_COUNT);
    for (const rigid::BodyHandle body : simulation.GetBodies())
    {
        REQUIRE(GetState(simulation, body).Pose.PositionWorld.Y > FLOOR_METRES + HALF_BOX - REST_TOLERANCE);
    }
}
