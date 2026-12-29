#include <ludus/gameplay/physics/terrain_simulation.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/physics/collision/contacts.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/triangle_mesh.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>

#include <new>

namespace ludus::gameplay::terrain
{
using namespace foundation;
namespace collision = physics::collision;
namespace rigid = physics::rigid;
namespace
{
using Status = TerrainStreamStatus;
constexpr uint32 TERRAIN_CATEGORY = 1;
constexpr uint32 ACTOR_CATEGORY = 2;
constexpr uint32 BODY_COUNT = 2;
constexpr uint32 CONTACT_POINTS = collision::MAX_CONTACT_PAIR_POINTS;

bool IsCovered(math::Vector3d point, float64 radius, float64 edge) noexcept
{
    return point.X >= radius && point.Z >= radius && point.X + radius <= edge && point.Z + radius <= edge;
}
} // namespace

struct TerrainSimulation::State final
{
    collision::GeometryStore Store;
    rigid::RigidWorld World;
    rigid::RigidWorldCheckpoint BeforeStep;
    rigid::BodyHandle Actor;
    float64 EdgeMetres = 0;

    Status Initialize(const collision::TriangleMesh& mesh, const TerrainMotion& motion, uint64 binding) noexcept
    {
        EdgeMetres = static_cast<float64>(mesh.GetBoundsMesh().Max.X);
        if (IsCovered(motion.PositionWorld, motion.RadiusMetres, EdgeMetres) == false)
        {
            return Status::NotResident;
        }
        collision::TriangleMesh owned;
        collision::ShapeHandle ground;
        collision::ShapeHandle sphere;
        if (mesh.TryClone(owned) != collision::Status::Success ||
            Store.TryInitialize({ .MaxShapes = BODY_COUNT }) != collision::Status::Success)
        {
            return Status::AllocationFailed;
        }
        if (Store.TryAddTriangleMesh(Move(owned), ground) != collision::Status::Success ||
            Store.TryAddPrimitive(collision::MakeSphereShape(motion.RadiusMetres), sphere) !=
                collision::Status::Success)
        {
            return Status::CollisionFailed;
        }
        const rigid::RigidWorldSettings settings
        {
            .MaxBodies = BODY_COUNT,
            .MaxColliders = BODY_COUNT,
            .MaxPendingCommands = 1,
            .TickSeconds = 1.0 / world::DEFAULT_TICKS_PER_SECOND,
            .MaxContactPairs = 1,
            .MaxContactPoints = CONTACT_POINTS,
            .MaxSolverRows = CONTACT_POINTS * rigid::CONTACT_POINT_ROW_COUNT,
            .MaxIslands = 1,
        };
        const rigid::BodyColliderDescription terrainCollider
        {
            .Shape = ground,
            .Filter = { .CategoryBits = TERRAIN_CATEGORY },
        };
        const rigid::BodyColliderDescription actorCollider
        {
            .Shape = sphere,
            .Filter = { .CategoryBits = ACTOR_CATEGORY },
            .Binding = binding,
        };
        rigid::BodyHandle terrainBody;
        const rigid::BodyDescription actor
        {
            .Pose = { .PositionWorld = motion.PositionWorld, .OrientationWorld = motion.OrientationWorld },
            .LinearVelocityWorld = motion.VelocityWorld,
            .AngularVelocityWorld = motion.SpinWorld,
            .Colliders = {&actorCollider, 1},
            .Binding = binding,
        };
        if (World.TryInitialize(Store, settings) != rigid::Status::Success ||
            World.TryCreateBody({ .Motion = rigid::MotionType::Static, .Colliders = {&terrainCollider, 1} },
                                terrainBody) != rigid::Status::Success ||
            World.TryCreateBody(actor, Actor) != rigid::Status::Success ||
            BeforeStep.TryReserve(World) != rigid::Status::Success)
        {
            return Status::CollisionFailed;
        }
        return Status::Success;
    }
};

TerrainSimulation::TerrainSimulation() noexcept = default;
TerrainSimulation::~TerrainSimulation() noexcept = default;

Status TerrainSimulation::TryInstall(const world::EntityRegistry& registry,
                                     world::EntityId entity,
                                     TerrainStream& inoutStream,
                                     usize page,
                                     const TerrainMotion& motion) noexcept
{
    if (registry.CanMutateStructure() == false || registry.IsActive(entity) == false ||
        math::IsFinite(motion.PositionWorld) == false || math::IsFinite(motion.RadiusMetres) == false ||
        motion.RadiusMetres <= 0)
    {
        return Status::InvalidArgument;
    }
    if (mStateOrNull.Get() != nullptr &&
        (entity != mFrame.Entity || page != mFrame.Page || inoutStream.GetRevision() <= mFrame.Revision ||
         motion.Tick != mFrame.Motion.Tick))
    {
        return Status::Stale;
    }
    TerrainCoverage coverage;
    const Status pin = inoutStream.TryPin({&page, 1}, coverage);
    if (pin != Status::Success)
    {
        return pin;
    }
    const collision::TriangleMesh* meshOrNull = coverage.GetMeshOrNull(page);
    if (meshOrNull == nullptr)
    {
        return Status::NotResident;
    }
    UniquePtr<State> candidate;
    candidate.Reset(new (std::nothrow) State);
    if (candidate.Get() == nullptr)
    {
        return Status::AllocationFailed;
    }
    const Status prepared = candidate->Initialize(*meshOrNull, motion, registry.GetCreationSequence(entity));
    if (prepared != Status::Success)
    {
        return prepared;
    }
    mFrame =
    {
        .Entity = entity,
        .Revision = coverage.GetRevision(),
        .Page = page,
        .Motion = motion,
        .StateHash = candidate->World.ComputeStateHash(),
    };
    mStateOrNull = Move(candidate);
    return Status::Success;
}

world::Status TerrainSimulation::TryStep(const world::EntityRegistry& registry) noexcept
{
    if (mStateOrNull.Get() == nullptr || registry.CanMutateStructure() == true)
    {
        return world::Status::InvalidPhase;
    }
    if (registry.IsActive(mFrame.Entity) == false)
    {
        return world::Status::InvalidEntity;
    }
    if (mFrame.Motion.Tick == ~uint64{0})
    {
        return world::Status::IdentityExhausted;
    }
    State& state = *mStateOrNull;
    if (state.BeforeStep.TryCapture(state.World) != rigid::Status::Success)
    {
        return world::Status::InvalidPhase;
    }
    const rigid::StepResult step = state.World.Step();
    rigid::BodyState actor;
    if (step.Result != rigid::Status::Success ||
        state.World.TryGetBodyState(state.Actor, actor) != rigid::Status::Success ||
        IsCovered(actor.Pose.PositionWorld, mFrame.Motion.RadiusMetres, state.EdgeMetres) == false)
    {
        if (state.BeforeStep.TryRestore(state.World) != rigid::Status::Success)
        {
            return world::Status::InvalidPhase;
        }
        return step.Result == rigid::Status::CapacityExceeded ? world::Status::CapacityExceeded
                                                              : world::Status::InvalidConfiguration;
    }
    mFrame.Motion.PositionWorld = actor.Pose.PositionWorld;
    mFrame.Motion.OrientationWorld = actor.Pose.OrientationWorld;
    mFrame.Motion.VelocityWorld = actor.LinearVelocityWorld;
    mFrame.Motion.SpinWorld = actor.AngularVelocityWorld;
    ++mFrame.Motion.Tick;
    mFrame.Contacts = state.World.GetContactDiagnostics().PointCount;
    mFrame.StateHash = state.World.ComputeStateHash();
    return world::Status::Success;
}

Status TerrainSimulation::TryProbe(math::Vector3d startWorld,
                                   math::Vector3d endWorld,
                                   float64 radiusMetres,
                                   collision::DebugLineBuffer& inoutLines,
                                   TerrainProbe& outProbe) noexcept
{
    if (math::IsFinite(startWorld) == false || math::IsFinite(endWorld) == false ||
        math::IsFinite(radiusMetres) == false || radiusMetres <= 0 || inoutLines.IsValid() == false ||
        inoutLines.GetRequiredCount() != 0)
    {
        return Status::InvalidArgument;
    }
    if (mStateOrNull.Get() == nullptr || IsCovered(startWorld, radiusMetres, mStateOrNull->EdgeMetres) == false ||
        IsCovered(endWorld, radiusMetres, mStateOrNull->EdgeMetres) == false)
    {
        return Status::NotResident;
    }
    collision::CollisionReadView view;
    const collision::WorldConvexCastInput input
    {
        .Shape = collision::MakeSphereShape(radiusMetres),
        .PositionWorld = startWorld,
        .TranslationWorld = endWorld - startWorld,
        .Filter = { .CategoryMask = TERRAIN_CATEGORY },
    };
    collision::WorldConvexCastResult hit;
    if (mStateOrNull->World.TryAcquireCollisionReadView(view) != rigid::Status::Success ||
        view.CastConvexClosest(input, hit) != collision::Status::Success ||
        collision::AppendConvexCastLines(view, input, hit, {}, inoutLines) != collision::Status::Success)
    {
        return Status::CollisionFailed;
    }
    if (inoutLines.IsComplete() == false)
    {
        return Status::BudgetExceeded;
    }
    outProbe = { .Revision = mFrame.Revision, .Tick = mFrame.Motion.Tick, .Epoch = view.GetEpoch(), .Hit = hit };
    return Status::Success;
}
} // namespace ludus::gameplay::terrain
