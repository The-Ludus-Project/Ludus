#include "workload.h"

#include <ludus/physics/collision/triangle_mesh.h>
#include <ludus/physics/rigid/joints.h>

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
#    include "../../../modules/physics/benchmarks/workload.h"
#endif

namespace ludus::workload
{
namespace
{
constexpr uint32 MOVERS = 24;
constexpr uint32 WARMUP = 3 * SECOND_TICKS;
constexpr float64 SETTLED_DEPTH_METERS = 0.01;
constexpr float64 SETTLED_SPEED_METERS_PER_SECOND = 0.05;
constexpr float64 SETTLED_DRIFT_METERS = 0.01;
constexpr float64 DRIVEN_DEPTH_METERS = 0.05;
constexpr float64 JOINT_ERROR_METERS = 0.035;
constexpr float64 IMPULSE_ROUNDING_NEWTON_SECONDS = 1e-8;
constexpr float64 TILT_RADIANS = 0.15;
constexpr float64 TILT_FREQUENCY_RADIANS_PER_SECOND = 9;
constexpr uint32 TICKS_PER_REPLACEMENT = 10;
using Hashes = StaticArray<uint64, 2 * (WARMUP + SAMPLES)>;
enum class SceneKind
{
    Stack,
    Sleeping,
    Pile,
    Driven,
    Chain,
    Terrain
};

struct Fixture final
{
    Scene Simulation;
    rigid::BodyHandle Floor{};
    collision::ShapeHandle Tile{};

    bool Build(SceneKind kind, uint32 rate, uint32 substeps) noexcept
    {
        const bool isChain = kind == SceneKind::Chain;
        if (Simulation.Initialize(
        {
            .SubstepCount = substeps,
            .MaxJoints = isChain ? MOVERS : 0U,
            .TickSeconds = TICK / rate,
            .Sleep = { .IsEnabled = kind == SceneKind::Sleeping },
        }) == false)
        {
            return false;
        }
        const collision::ShapeHandle cube = Simulation.AddShape(collision::MakeBoxShape({0.5, 0.5, 0.5}));
        const collision::ShapeHandle ball = Simulation.AddShape(collision::MakeSphereShape(0.5));
        if (isChain == true)
        {
            rigid::BodyHandle previous = Simulation.Add({ .Motion = rigid::MotionType::Kinematic, .Shape = ball });
            for (uint32 i = 0; i < MOVERS; ++i)
            {
                const rigid::BodyHandle link =
                    Simulation.Add({ .Shape = ball, .Pose = { .PositionWorld = {0, -1.25 * (i + 1), 0} } });
                rigid::JointHandle joint;
                if (Simulation.World.TryEnqueueCreateJoint(
                        {
                            .Key = { .Sequence = i },
                            .Description =
                            {
                                .Kind = rigid::JointKind::Distance,
                                .FirstBody = previous,
                                .SecondBody = link,
                                .DistanceMeters = 1.25,
                            },
                        },
                        joint) != rigid::Status::Success)
                {
                    return false;
                }
                previous = link;
            }
            return Simulation.IsHealthy();
        }
        if (kind == SceneKind::Terrain)
        {
            constexpr usize CORNERS = 4;
            constexpr usize INDICES = 6;
            const StaticArray<math::Vector3, CORNERS> vertices{math::Vector3{-8, 0, -8},
                                                               math::Vector3{-8, 0, 8},
                                                               math::Vector3{8, 0, 8},
                                                               math::Vector3{8, 0, -8}};
            const StaticArray<uint32, INDICES> indices{0, 1, 2, 0, 2, 3};
            collision::TriangleMesh mesh;
            if (collision::TriangleMesh::TryCook({{vertices.GetData(), CORNERS}, {indices.GetData(), INDICES}},
                                                 {},
                                                 mesh)
                        .Result != collision::Status::Success ||
                Simulation.Store.TryAddTriangleMesh(foundation::Move(mesh), Tile) != collision::Status::Success)
            {
                return false;
            }
            Floor = Simulation.Add({ .Motion = rigid::MotionType::Static, .Shape = Tile });
        }
        else
        {
            const collision::ShapeHandle floor = Simulation.AddShape(collision::MakeBoxShape({12, 0.5, 12}));
            Floor = Simulation.Add(
            {
                .Motion = kind == SceneKind::Driven ? rigid::MotionType::Kinematic : rigid::MotionType::Static,
                .Shape = floor,
                .Pose = { .PositionWorld = {0, -0.5, 0} },
            });
        }
        const uint32 count = kind == SceneKind::Stack ? 4 : MOVERS;
        for (uint32 i = 0; i < count; ++i)
        {
            Vector3d positionWorld{0, 0.5 + i, 0};
            if (kind == SceneKind::Pile || kind == SceneKind::Driven)
            {
                positionWorld = {static_cast<float64>(i % 3) - 1, 0.5 + i / 6, static_cast<float64>((i / 3) % 2) - 0.5};
            }
            if (kind == SceneKind::Sleeping || kind == SceneKind::Terrain)
            {
                positionWorld = {2.0 * (i % 6) - 5, 0.5, 2.0 * (i / 6) - 3};
            }
            Simulation.Add(
            {
                .Shape = kind == SceneKind::Terrain && i % 2 == 0 ? ball : cube,
                .Pose = { .PositionWorld = positionWorld },
            });
        }
        return Simulation.IsHealthy();
    }

    bool ApplyInputs(SceneKind kind, uint32 tick, uint32 rate) noexcept
    {
        if (kind == SceneKind::Terrain && tick % TICKS_PER_REPLACEMENT == 0)
        {
            // Replace the resident support at the same boundary, alternating two translated tile placements.
            if (Simulation.World.TryDestroyBody(Floor) != rigid::Status::Success)
            {
                return false;
            }
            Floor = Simulation.Add(
            {
                .Motion = rigid::MotionType::Static,
                .Shape = Tile,
                .Pose = { .PositionWorld = {tick % (2 * TICKS_PER_REPLACEMENT) == 0 ? 1.0 : 0.0, 0, 0} },
            });
            return Simulation.IsHealthy();
        }
        if (kind == SceneKind::Driven && tick >= WARMUP * rate)
        {
            const float64 elapsed = static_cast<float64>(tick - WARMUP * rate) * TICK / rate;
            return Simulation.World.TrySetKinematicTarget(
            {
                .Key = { .TargetTick = tick },
                .Body = Floor,
                .TargetPose =
                {
                    .PositionWorld = {0, -0.5, 0},
                    .OrientationWorld =
                        MakeAxisAngle({0, 0, 1},
                                      TILT_RADIANS * math::Sin(TILT_FREQUENCY_RADIANS_PER_SECOND * elapsed)),
                },
            }) == rigid::Status::Success;
        }
        return true;
    }
};

struct Measurements final
{
    Distribution Step;
    Distribution Capture;
    Distribution Combined;
    usize Candidates = 0;
    usize Tested = 0;
    usize Manifolds = 0;
    usize Rows = 0;
    usize Points = 0;
    usize Persisted = 0;
    usize Active = 0;
    usize Bodies = 0;
    usize Islands = 0;
    usize Triangles = 0;
    float64 Penetration = 0;
    float64 Speed = 0;
    float64 Drift = 0;
    float64 Error = 0;
    float64 NormalResidual = 0;
    float64 FrictionResidual = 0;
    StaticArray<Vector3d, SCENE_BODIES> Initial{};
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    physics::benchmark::Stages Stages{};
#endif

    StaticArray<rigid::BodyState, SCENE_BODIES> States{};
    StaticArray<rigid::ContactPointState, SCENE_POINTS> Contacts{};
    StaticArray<rigid::JointState, MOVERS> Joints{};

    bool CaptureTick(const Scene& scene, SceneKind kind, usize index, uint64 start, uint64 stepped) noexcept
    {
        const rigid::RigidWorld& world = scene.World;
        rigid::BodyExportResult bodies;
        rigid::ContactExportResult detail;
        rigid::JointExportResult constraints;
        if (world.TryExportBodyStates({States.GetData(), States.GetSize()}, bodies) != rigid::Status::Success ||
            bodies.IsComplete == false ||
            world.TryExportContacts({Contacts.GetData(), Contacts.GetSize()}, detail) != rigid::Status::Success ||
            detail.IsComplete == false ||
            world.TryExportJoints({Joints.GetData(), Joints.GetSize()}, constraints) != rigid::Status::Success ||
            constraints.IsComplete == false)
        {
            return false;
        }
        const uint64 end = NowTicks();
        Step.Nanoseconds[index] = stepped - start;
        Capture.Nanoseconds[index] = end - stepped;
        Combined.Nanoseconds[index] = end - start;
        const rigid::ContactDiagnostics& detection = world.GetContactDiagnostics();
        const rigid::SolverDiagnostics& solver = world.GetSolverDiagnostics();
        Candidates += detection.CandidatePairCount;
        Tested += detection.TestedPairCount;
        Manifolds += solver.ManifoldCount;
        Rows += solver.RowCount;
        Points += detail.PointCount;
        Persisted += detection.PersistedPointCount;
        Triangles += detection.TriangleTestCount;
        Islands += solver.IslandCount;
        NormalResidual = math::Max(NormalResidual, solver.MaxNormalResidualNewtonSeconds);
        FrictionResidual = math::Max(FrictionResidual, solver.MaxFrictionResidualNewtonSeconds);
        for (usize i = 0; i < bodies.WrittenCount; ++i)
        {
            const rigid::BodyState& state = States[i];
            if (state.Motion != rigid::MotionType::Dynamic)
            {
                continue;
            }
            if (index == 0)
            {
                Initial[i] = state.Pose.PositionWorld;
            }
            ++Bodies;
            if (state.IsSleeping == false)
            {
                ++Active;
            }
            Speed = math::Max(Speed, math::Length(state.LinearVelocityWorld));
            Drift = math::Max(Drift, math::Length(state.Pose.PositionWorld - Initial[i]));
        }
        for (usize i = 0; i < detail.WrittenCount; ++i)
        {
            const rigid::ContactPointState& point = Contacts[i];
            Penetration = math::Max(Penetration, -point.SeparationMeters);
            if (point.NormalImpulse < 0 ||
                math::Length(point.TangentImpulseWorld) >
                    point.Friction * point.NormalImpulse + IMPULSE_ROUNDING_NEWTON_SECONDS ||
                (kind == SceneKind::Terrain && point.TriangleIndex >= 2))
            {
                return false;
            }
        }
        if (kind == SceneKind::Chain && constraints.JointCount != MOVERS)
        {
            return false;
        }
        for (usize i = 0; i < constraints.WrittenCount; ++i)
        {
            Error = math::Max(Error, Joints[i].MaximumLinearErrorMeters);
        }
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
        const physics::benchmark::Stages& tick = physics::benchmark::Times;
        Stages.Detection += tick.Detection;
        Stages.Simulation += tick.Simulation;
        Stages.Publication += tick.Publication;
        Stages.SphereClosest += tick.SphereClosest;
        Stages.SphereCalls += tick.SphereCalls;
#endif
        return math::IsFinite(Penetration) == true && math::IsFinite(NormalResidual) == true &&
               math::IsFinite(FrictionResidual) == true && math::IsFinite(Speed) == true &&
               math::IsFinite(Drift) == true;
    }

    bool Report(SceneKind kind, const char* name, usize bytes, uint64 hash, uint32 rate) noexcept
    {
        std::cout << "P5 scene=" << name << " ticks=" << rate * SAMPLES << " hash=" << hash << " bytes=" << bytes
                  << " candidates=" << Candidates << " tested=" << Tested << " islands=" << Islands
                  << " manifolds=" << Manifolds << " rows=" << Rows << " triangles=" << Triangles
                  << " retained=" << Persisted << '/' << Points << " active=" << Active << '/' << Bodies
                  << " depth=" << Penetration << " speed=" << Speed << " drift=" << Drift << " joint_error=" << Error
                  << " residuals=" << NormalResidual << '/' << FrictionResidual;
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
        std::cout << " mean_stages_ns=" << Stages.Detection / (rate * SAMPLES) << '/'
                  << Stages.Simulation / (rate * SAMPLES) << '/' << Stages.Publication / (rate * SAMPLES)
                  << " sphere_ns_calls=" << Stages.SphereClosest / (rate * SAMPLES) << '/'
                  << Stages.SphereCalls / (rate * SAMPLES);
#endif
        Step.Print("step", rate * SAMPLES);
        Capture.Print("capture", rate * SAMPLES);
        Combined.Print("combined", rate * SAMPLES);
        std::cout << '\n';
        if (kind == SceneKind::Chain)
        {
            return Error <= JOINT_ERROR_METERS;
        }
        if ((kind == SceneKind::Pile && (Islands != SAMPLES || Active != MOVERS * SAMPLES)) || Points == 0 ||
            (kind == SceneKind::Sleeping && Active != 0) || (kind == SceneKind::Terrain && Triangles == 0))
        {
            return false;
        }
        // Keep the 60 Hz stress observations in the report even when they miss quality.
        // Only the 120 Hz trace is proposed as an admitted driven profile.
        if (kind == SceneKind::Driven && rate == 1)
        {
            std::cout << "P5 " << name
                      << " quality=" << (Penetration <= DRIVEN_DEPTH_METERS ? "accepted" : "over-budget") << "\n";
            return Persisted < Points;
        }
        if (kind == SceneKind::Driven)
        {
            return Penetration <= DRIVEN_DEPTH_METERS && Persisted < Points;
        }
        return Penetration <= SETTLED_DEPTH_METERS && Speed <= SETTLED_SPEED_METERS_PER_SECOND &&
               Drift <= SETTLED_DRIFT_METERS;
    }
};

bool Run(SceneKind kind, const char* name, uint32 rate, uint32 substeps) noexcept
{
    Hashes hashes{};
    Measurements metrics;
    usize bytes = 0;
    for (uint32 replay = 0; replay < 2; ++replay)
    {
        const AllocationStatistics initial = ReadMemory();
        Fixture fixture;
        if (fixture.Build(kind, rate, substeps) == false)
        {
            return false;
        }
        if (kind == SceneKind::Pile || kind == SceneKind::Driven)
        {
            rigid::RigidWorld& world = fixture.Simulation.World;
            const uint64 original = world.ComputeStateHash();
            const rigid::StepResult rejected = world.Step();
            if (rejected.Result != rigid::Status::CapacityExceeded || rejected.Phase != rigid::WorldPhase::Idle ||
                rejected.ExhaustedTable != rigid::ContactTable::Pairs || rejected.RequiredCount <= SCENE_PAIRS ||
                world.ComputeStateHash() != original || world.GetNextTick() != 0 ||
                world.TryGrowContactCapacity({ .Pairs = 2 * SCENE_PAIRS }) != rigid::Status::Success)
            {
                return false;
            }
            if (replay == 0)
            {
                std::cout << "P5 rollback=" << name << " required=" << rejected.RequiredCount << " retry=0\n";
            }
        }
        const AllocationStatistics before = ReadMemory();
        bytes = before.LiveRequestedBytes - initial.LiveRequestedBytes;
        for (uint32 tick = 0; tick < (WARMUP + SAMPLES) * rate; ++tick)
        {
            const uint64 start = NowTicks();
            if (fixture.ApplyInputs(kind, tick, rate) == false)
            {
                return false;
            }
            const rigid::StepResult result = fixture.Simulation.World.Step();
            const uint64 stepped = NowTicks();
            if (result.Result != rigid::Status::Success || result.Tick != tick)
            {
                std::cout << "P5 failure=" << name << " tick=" << tick
                          << " result=" << static_cast<uint32>(result.Result)
                          << " table=" << rigid::GetContactTableName(result.ExhaustedTable)
                          << " required=" << result.RequiredCount << '\n';
                return false;
            }
            if (replay == 0 && tick >= WARMUP * rate &&
                metrics.CaptureTick(fixture.Simulation, kind, tick - WARMUP * rate, start, stepped) == false)
            {
                return false;
            }
            const uint64 hash = fixture.Simulation.World.ComputeStateHash();
            if (replay == 0)
            {
                hashes[tick] = hash;
            }
            else if (hashes[tick] != hash)
            {
                return false;
            }
        }
        if (HasNoGrowth(before) == false)
        {
            return false;
        }
    }
    return metrics.Report(kind, name, bytes, hashes[(WARMUP + SAMPLES) * rate - 1], rate);
}
} // namespace

bool CheckDynamics() noexcept
{
    bool isPassing = true;
    const auto check =
        [&](SceneKind kind, const char* name, uint32 rate = 1, uint32 substeps = rigid::DEFAULT_SUBSTEP_COUNT) {
            if (Run(kind, name, rate, substeps) == false)
            {
                std::cout << "P5 failed scene=" << name << '\n';
                isPassing = false;
            }
        };
    check(SceneKind::Stack, "stack");
    check(SceneKind::Sleeping, "sleep");
    check(SceneKind::Pile, "pile");
    check(SceneKind::Driven, "rocker4");
    check(SceneKind::Driven, "rocker8", 1, DOUBLE_SUBSTEPS);
    check(SceneKind::Driven, "rocker120", 2);
    check(SceneKind::Chain, "chain");
    check(SceneKind::Terrain, "tiles");
    return isPassing;
}
} // namespace ludus::workload
