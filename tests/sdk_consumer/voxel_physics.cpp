#include "voxel_physics_fixture.h"

#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/physics/voxel_simulation.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/rigid/body.h>

namespace
{
using namespace voxel_physics_fixture;
using namespace ludus::gameplay::voxel;
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
using Status = VoxelSimulationStatus;

constexpr float64 HALF_BOX = 0.2;
constexpr float64 REST_TOLERANCE = 0.02;
constexpr uint32 SETTLE_TICKS = 180;
constexpr uint32 BODY_X = 15;
constexpr uint32 BODY_Z = 8;

bool StepMany(VoxelSimulation& inoutSimulation, uint32 ticks) noexcept
{
    for (uint32 tick = 0; tick < ticks; ++tick)
    {
        if (inoutSimulation.TryStep() != Status::Success)
        {
            return false;
        }
    }
    return true;
}
} // namespace

// A box rests across a chunk seam, an edit that would fill its cells is refused, and removing its support lets it
// fall to the next layer. The same source runs against the source build and the installed SDK.
bool ExerciseInstalledVoxelPhysics() noexcept
{
    voxel::VoxelGrid grid;
    VoxelSimulation simulation;
    rigid::BodyHandle body;
    if (MakeCourse(grid) == false || simulation.TryInitialize(Move(grid), {}) != Status::Success)
    {
        return false;
    }
    const math::Vector3d startWorld{(BODY_X + 1) * CELL_METRES, FLOOR_METRES + 1, (BODY_Z + 0.5) * CELL_METRES};
    if (simulation.TryAddBody(
            {
                .Shape = collision::MakeBoxShape({HALF_BOX, HALF_BOX, HALF_BOX}),
                .PositionWorld = startWorld,
            },
            body) != Status::Success ||
        StepMany(simulation, SETTLE_TICKS) == false)
    {
        return false;
    }
    rigid::BodyState state;
    if (simulation.TryGetBody(body, state) != Status::Success ||
        math::Abs(state.Pose.PositionWorld.Y - FLOOR_METRES - HALF_BOX) > REST_TOLERANCE)
    {
        return false;
    }
    const voxel::VoxelCellBox bodyCell = voxel::VoxelCellBox::Single(BODY_X, FLOOR_CELLS, BODY_Z);
    const uint64 stateHash = simulation.ComputeStateHash();
    const VoxelEditOutcome refused =
        simulation.TryEdit({ .Operation = voxel::VoxelEditOperation::Add, .Box = bodyCell, .Material = 1 });
    if (refused.Status != Status::Occupied || simulation.GetRevision() != 1 ||
        simulation.ComputeStateHash() != stateHash)
    {
        return false;
    }
    // Dig one layer out of the floor on both sides of the seam below the box.
    constexpr uint32 PIT_HALF_CELLS = 3;
    const voxel::VoxelEditRequest dig
    {
        .Operation = voxel::VoxelEditOperation::Remove,
        .Box =
        {
            .Minimum = { .X = BODY_X - PIT_HALF_CELLS, .Y = FLOOR_CELLS - 1, .Z = BODY_Z - PIT_HALF_CELLS },
            .Maximum = { .X = BODY_X + PIT_HALF_CELLS + 1, .Y = FLOOR_CELLS - 1, .Z = BODY_Z + PIT_HALF_CELLS },
        },
    };
    const VoxelEditOutcome dug = simulation.TryEdit(dig);
    VoxelSurfaceHit hit;
    if (dug.Status != Status::Success || dug.Revision != 2 || simulation.GetRevision() != 2 ||
        StepMany(simulation, SETTLE_TICKS) == false || simulation.TryGetBody(body, state) != Status::Success ||
        math::Abs(state.Pose.PositionWorld.Y - FLOOR_METRES + CELL_METRES - HALF_BOX) > REST_TOLERANCE ||
        simulation.Raycast(startWorld + math::Vector3d{0.01, 0, 0.01}, {0, -1, 0}, 2, hit) != Status::Success)
    {
        return false;
    }
    return hit.IsHit == true && hit.Cell.X == BODY_X + 1 && hit.Cell.Y == FLOOR_CELLS - 2 && hit.Cell.Z == BODY_Z &&
           hit.Face == voxel::VoxelFace::PositiveY && hit.Material == FLOOR_MATERIAL;
}
