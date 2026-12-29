#include "terrain_physics_fixture.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/physics/terrain_simulation.h>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/debug_overlay.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/triangle_mesh.h>

namespace
{
using namespace terrain_physics_fixture;
using namespace ludus::gameplay::terrain;
namespace world = ludus::gameplay::world;
namespace collision = ludus::physics::collision;
using Status = TerrainStreamStatus;
constexpr usize PAGE = 0;
constexpr math::Vector3d ORIGIN{2, START, 2};
constexpr usize LINE_BUDGET = 128;

// A sibling particle simulation owns its integration and only borrows a pinned collision shape.
// One ballistic segment per tick, sticking at the first contact.
struct Particle final
{
    math::Vector3d PositionMesh = ORIGIN;

    bool Advance(const collision::TriangleMesh& mesh, float64 velocityMetresPerSecond) noexcept
    {
        const math::Vector3d translationMesh{0, velocityMetresPerSecond / world::DEFAULT_TICKS_PER_SECOND, 0};
        collision::ConvexCastResult hit;
        if (mesh.CastConvexClosest(
                {
                    .Shape = collision::MakeSphereShape(RADIUS),
                    .PositionMesh = PositionMesh,
                    .TranslationMesh = translationMesh,
                },
                hit) != collision::Status::Success)
        {
            return false;
        }
        PositionMesh = PositionMesh + translationMesh * (hit.HasHit == true ? hit.Fraction : 1.0);
        return true;
    }
};

struct Session final
{
    world::EntityRegistry Registry;
    world::EntityId Entity;
    TerrainSimulation Simulation;
    world::TickDriver Driver;

    static world::Status Run(void* contextOrNull, world::TickInput) noexcept
    {
        Session& session = *static_cast<Session*>(contextOrNull);
        session.Registry.SetStructuralPhase(false);
        const world::Status result = session.Simulation.TryStep(session.Registry);
        session.Registry.SetStructuralPhase(true);
        return result;
    }

    bool Initialize(TerrainStream& inoutStream, const TerrainMotion& motion) noexcept
    {
        Driver.SetMode(world::TickMode::Paused);
        return Registry.TryInitialize(1) == world::Status::Success &&
               Registry.TryCreate(Entity) == world::Status::Success &&
               Simulation.TryInstall(Registry, Entity, inoutStream, PAGE, motion) == Status::Success;
    }

    bool CheckFrozen(TerrainStream& inoutStream) noexcept
    {
        TerrainCoverage coverage;
        if (inoutStream.TryPin({&PAGE, 1}, coverage) != Status::Success)
        {
            return false;
        }
        const collision::TriangleMesh* meshOrNull = coverage.GetMeshOrNull(PAGE);
        const TerrainFrame before = Simulation.GetFrame();
        StaticArray<collision::DebugLine, LINE_BUDGET> storage;
        collision::DebugLineBuffer lines(storage);
        TerrainProbe probe;
        Particle particle;
        if (meshOrNull == nullptr ||
            Simulation.TryProbe(ORIGIN, {2, HIT_END, 2}, RADIUS, lines, probe) != Status::Success ||
            probe.Revision != INITIAL_PAGE.Revision || probe.Tick != before.Motion.Tick || probe.Hit.HasHit == false ||
            probe.Hit.HasNormal == false || probe.Hit.NormalWorld.Y < 1 - METRE_TOLERANCE ||
            math::Abs(probe.Hit.DistanceMeters - HIT_DISTANCE) > METRE_TOLERANCE ||
            particle.Advance(*meshOrNull, (HIT_END - START) * world::DEFAULT_TICKS_PER_SECOND) == false ||
            math::Abs(particle.PositionMesh.Y - RADIUS) > METRE_TOLERANCE)
        {
            return false;
        }
        bool hasNormal = false;
        bool hasPoint = false;
        for (const collision::DebugLine& line : lines.GetLines())
        {
            hasPoint = hasPoint == true || line.Kind == collision::DebugLineKind::HitPoint;
            hasNormal = hasNormal == true || line.Kind == collision::DebugLineKind::HitNormal;
        }
        const uint64 epoch = probe.Epoch;
        lines.Clear();
        Particle shortPath;
        if (hasPoint == false || hasNormal == false ||
            Simulation.TryProbe(ORIGIN, {2, MISS_END, 2}, RADIUS, lines, probe) != Status::Success ||
            probe.Epoch != epoch || probe.Hit.HasHit == true ||
            shortPath.Advance(*meshOrNull, (MISS_END - START) * world::DEFAULT_TICKS_PER_SECOND) == false ||
            shortPath.PositionMesh.Y != MISS_END)
        {
            return false;
        }
        lines.Clear();
        collision::DebugLineBuffer small({storage.GetData(), 1});
        return Simulation.TryProbe(ORIGIN, {0, 0, 0}, RADIUS, lines, probe) == Status::NotResident &&
               Simulation.TryProbe(ORIGIN, {2, HIT_END, 2}, RADIUS, small, probe) == Status::BudgetExceeded &&
               small.IsComplete() == false && probe.Hit.HasHit == false &&
               Simulation.GetFrame().Motion.Tick == before.Motion.Tick &&
               Simulation.GetFrame().StateHash == before.StateHash;
    }
};

bool Prepare(TerrainStream& inoutStream, FlatPage page, uint64& outGeneration) noexcept
{
    surface::TerrainCookedRevision cooked;
    TerrainPageRequest request;
    if (TryCook(page, cooked) == false ||
        inoutStream.TryBegin(cooked.GetManifestBytes(), {{}, {&PAGE, 1}}, outGeneration) != Status::Success ||
        inoutStream.GetNext(request) != Status::Pending || request.Offset != 0 ||
        request.Bytes != cooked.GetPagePackBytes().GetSize())
    {
        return false;
    }
    return inoutStream.TrySupply(request, cooked.GetPagePackBytes()) == Status::Success;
}
} // namespace

bool ExerciseInstalledTerrainPhysics() noexcept
{
    TerrainStream stream;
    Session session;
    uint64 generation = 0;
    const TerrainMotion spawn{ .PositionWorld = ORIGIN, .RadiusMetres = RADIUS };
    if (stream.TryInitialize(2, CELLS) != Status::Success || Prepare(stream, INITIAL_PAGE, generation) == false ||
        stream.TryCommit(generation) != Status::Success || session.Initialize(stream, spawn) == false ||
        session.Simulation.TryStep(session.Registry) != world::Status::InvalidPhase ||
        session.CheckFrozen(stream) == false)
    {
        return false;
    }
    constexpr usize TICKS = 2 * world::DEFAULT_TICKS_PER_SECOND;
    StaticArray<TerrainFrame, TICKS> recording{};
    Session replay;
    if (replay.Initialize(stream, spawn) == false)
    {
        return false;
    }
    for (usize tick = 0; tick < TICKS; ++tick)
    {
        if (session.Driver.Step({Session::Run, &session}) != world::Status::Success ||
            replay.Driver.Step({Session::Run, &replay}) != world::Status::Success)
        {
            return false;
        }
        recording[tick] = session.Simulation.GetFrame();
        if (recording[tick].Motion.Tick != tick + 1 || recording[tick].Entity != session.Entity ||
            recording[tick].StateHash != replay.Simulation.GetFrame().StateHash)
        {
            return false;
        }
    }
    const TerrainFrame& last = recording[TICKS - 1];
    if (last.Contacts == 0 || math::Abs(last.Motion.PositionWorld.Y - RADIUS) > 0.02 ||
        Prepare(stream, LOWER_PAGE, generation) == false || session.CheckFrozen(stream) == false ||
        stream.TryCommit(generation) != Status::Success)
    {
        return false;
    }
    TerrainMotion invalid = last.Motion;
    invalid.PositionWorld.X = 0;
    TerrainSimulation& simulation = session.Simulation;
    Session reloaded;
    if (simulation.TryInstall(session.Registry, session.Entity, stream, PAGE, invalid) != Status::NotResident ||
        simulation.GetFrame().Revision != INITIAL_PAGE.Revision || simulation.GetFrame().StateHash != last.StateHash ||
        simulation.TryInstall(session.Registry, session.Entity, stream, PAGE, last.Motion) != Status::Success ||
        simulation.TryInstall(session.Registry, session.Entity, stream, PAGE, last.Motion) != Status::Stale ||
        simulation.GetFrame().Revision != LOWER_PAGE.Revision || simulation.GetFrame().Motion.Tick != TICKS ||
        reloaded.Initialize(stream, last.Motion) == false || reloaded.Entity == session.Entity ||
        session.Driver.Step({Session::Run, &session}) != world::Status::Success ||
        reloaded.Driver.Step({Session::Run, &reloaded}) != world::Status::Success ||
        simulation.GetFrame().StateHash != reloaded.Simulation.GetFrame().StateHash ||
        simulation.GetFrame().Motion.PositionWorld.Y >= last.Motion.PositionWorld.Y)
    {
        return false;
    }
    world::EntityId replacement;
    return session.Registry.TryRelease(session.Entity) == world::Status::Success &&
           session.Registry.TryCreate(replacement) == world::Status::Success &&
           session.Driver.Step({Session::Run, &session}) == world::Status::InvalidEntity &&
           simulation.GetFrame().Motion.Tick == TICKS + 1;
}
