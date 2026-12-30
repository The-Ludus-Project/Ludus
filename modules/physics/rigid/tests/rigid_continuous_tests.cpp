// Selective continuous collision of a RigidWorld: thin walls, initial overlap, repeated impacts, a spinning capsule
// against analytic first contact, the earliest of several obstacles, pass-budget exhaustion and the capability
// matrix.

#include "rigid_test_support.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/triangle_mesh.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <limits>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
namespace collision = ludus::physics::collision;
using ludus::foundation::Array;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Vector3;

namespace
{
constexpr uint32 SHAPE_CAPACITY = 16;
constexpr uint32 BODY_CAPACITY = 16;
constexpr uint32 PAIR_CAPACITY = 64;
constexpr uint32 POINT_CAPACITY = 256;
constexpr uint32 CONTINUOUS_CAPACITY = 4;
constexpr float64 BALL_RADIUS = 0.1;
constexpr float64 WALL_HALF_THICKNESS = 0.01;
constexpr float64 TARGET = DEFAULT_CONTINUOUS_TARGET_SEPARATION_METERS;
/// The sweep stops once a surface is within the target gap plus a quarter of it.
constexpr float64 HIT_THRESHOLD = 1.25 * TARGET;

/// Spinning-capsule fixture: a capsule along body +Y spinning about +Z through its center, which stays put.
constexpr float64 CAPSULE_HALF_HEIGHT = 1.0;
constexpr float64 CAPSULE_RADIUS = 0.05;
constexpr float64 POST_RADIUS = 0.05;
/// Turn per tick of the spinning capsule, radians: a fifth of a turn, so the endpoint poses skip over the posts.
constexpr float64 TURN_PER_TICK = 1.2;

struct ContinuousOptions final
{
    uint32 PassBudget = DEFAULT_CONTINUOUS_PASS_BUDGET;
    ContactResponse Response = ContactResponse::Solve;
};

/// A world without gravity that solves contacts and admits continuous bodies.
struct ContinuousFixture final
{
    collision::GeometryStore Store;
    collision::ShapeHandle Ball{};
    collision::ShapeHandle Wall{};
    collision::ShapeHandle Floor{};
    collision::ShapeHandle Capsule{};
    collision::ShapeHandle Post{};
    collision::ShapeHandle MeshFloor{};
    RigidWorld World;

    explicit ContinuousFixture(const ContinuousOptions& options = {})
    {
        REQUIRE(Store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeSphereShape(BALL_RADIUS), Ball) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({WALL_HALF_THICKNESS, 2.0, 2.0}), Wall) ==
                collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({8.0, 0.5, 8.0}), Floor) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeCapsuleShape(CAPSULE_HALF_HEIGHT, CAPSULE_RADIUS), Capsule) ==
                collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeSphereShape(POST_RADIUS), Post) == collision::Status::Success);
        MeshFloor = AddQuad();
        const bool isSolving = options.Response == ContactResponse::Solve;
        REQUIRE(
            World.TryInitialize(Store,
                                {
                                    .MaxBodies = BODY_CAPACITY,
                                    .MaxColliders = BODY_CAPACITY,
                                    .MaxPendingCommands = TEST_COMMAND_CAPACITY,
                                    .GravityWorld = {},
                                    .MaxContactPairs = PAIR_CAPACITY,
                                    .MaxContactPoints = POINT_CAPACITY,
                                    .MaxSolverRows = isSolving == true ? POINT_CAPACITY * CONTACT_POINT_ROW_COUNT : 0U,
                                    .MaxIslands = isSolving == true ? BODY_CAPACITY : 0U,
                                    .MaxSurfaceMaterials = 4,
                                    .Solver = { .Response = options.Response },
                                    .MaxContinuousBodies = CONTINUOUS_CAPACITY,
                                    .Continuous = { .PassBudget = options.PassBudget },
                                }) == Status::Success);
    }

    /// A 4 x 4 m two-triangle quad at y = 0, facing +y.
    collision::ShapeHandle AddQuad()
    {
        const StaticArray<Vector3, 4> positions{Vector3{-2.0f, 0.0f, -2.0f},
                                                Vector3{-2.0f, 0.0f, 2.0f},
                                                Vector3{2.0f, 0.0f, 2.0f},
                                                Vector3{2.0f, 0.0f, -2.0f}};
        const StaticArray<uint32, 6> indices{0, 1, 2, 0, 2, 3};
        collision::TriangleMesh mesh;
        REQUIRE(collision::TriangleMesh::TryCook(
                    {
                        .PositionsMesh = BorrowedView<const Vector3>(positions.GetData(), positions.GetSize()),
                        .Indices = BorrowedView<const uint32>(indices.GetData(), indices.GetSize()),
                    },
                    {},
                    mesh)
                    .Result == collision::Status::Success);
        collision::ShapeHandle shape;
        REQUIRE(Store.TryAddTriangleMesh(ludus::foundation::Move(mesh), shape) == collision::Status::Success);
        return shape;
    }

    BodyHandle Create(const BodyDescription& description, const BodyColliderDescription& collider)
    {
        BodyDescription withCollider = description;
        withCollider.Colliders = BorrowedView<const BodyColliderDescription>(&collider, 1);
        BodyHandle body;
        REQUIRE(World.TryCreateBody(withCollider, body) == Status::Success);
        return body;
    }

    BodyHandle CreateStatic(collision::ShapeHandle shape, Vector3d position, uint32 material = 0)
    {
        return Create({ .Motion = MotionType::Static, .Pose = { .PositionWorld = position } },
                      { .Shape = shape, .Material = material });
    }

    BodyHandle CreateBall(Vector3d position, Vector3d velocity, ContinuousMode mode, uint32 material = 0)
    {
        return Create(
            {
                .Pose = { .PositionWorld = position },
                .LinearVelocityWorld = velocity,
                .Continuous = mode,
            },
            { .Shape = Ball, .Material = material });
    }

    /// The spinning capsule: centered at the origin, along +Y at the start, turning about +Z.
    BodyHandle CreateSpinningCapsule(ContinuousMode mode)
    {
        return Create(
            {
                .AngularVelocityWorld = {0.0, 0.0, TURN_PER_TICK / DEFAULT_TICK_SECONDS},
                .Continuous = mode,
            },
            { .Shape = Capsule });
    }

    [[nodiscard]] BodyState GetState(BodyHandle body) const
    {
        BodyState state;
        REQUIRE(World.TryGetBodyState(body, state) == Status::Success);
        return state;
    }

    [[nodiscard]] Array<SweepState> ExportSweeps() const
    {
        SweepExportResult counted;
        REQUIRE(World.TryExportSweeps({}, counted) == Status::Success);
        Array<SweepState> sweeps;
        REQUIRE(sweeps.TryResize(counted.SweepCount) == true);
        SweepExportResult exported;
        REQUIRE(World.TryExportSweeps(BorrowedView<SweepState>(sweeps.GetData(), sweeps.GetSize()), exported) ==
                Status::Success);
        REQUIRE(exported.IsComplete == true);
        return sweeps;
    }

    void StepOrFail()
    {
        const StepResult step = World.Step();
        REQUIRE(step.Result == Status::Success);
    }
};

/// Point at `distance` from the spin axis and `angle` radians past body +Y in the direction of the spin.
Vector3d GetPostPosition(float64 distance, float64 angle)
{
    return {-distance * math::Sin(angle), distance * math::Cos(angle), 0.0};
}

/// Analytic first time, as a fraction of the tick, at which the spinning capsule's axis comes within `gap` of the
/// surface of a post at `distance` and `angle`: the axis at angle theta is `distance * sin(angle - theta)` from the
/// post's center, and the surfaces touch when that equals both radii plus the gap.
/// Where a post stands: its distance from the spin axis and its angle past body +Y in the direction of the spin.
struct PostPlacement final
{
    float64 Distance = 0.0;
    float64 Angle = 0.0;
};

float64 GetContactFraction(const PostPlacement& post, float64 gap)
{
    const float64 distance = post.Distance;
    const float64 angle = post.Angle;
    const float64 sine = (CAPSULE_RADIUS + POST_RADIUS + gap) / distance;
    const float64 turn = angle - math::Atan2(sine, math::Sqrt(1.0 - sine * sine));
    return turn / TURN_PER_TICK;
}

/// Independent gap between the spinning capsule, turned by `turn`, and a post: the distance from the post's center
/// to the capsule's axis segment, minus both radii.
float64 GetCapsuleGap(float64 turn, Vector3d postCenter)
{
    const Vector3d axis{-math::Sin(turn), math::Cos(turn), 0.0};
    const float64 along = math::Max(-CAPSULE_HALF_HEIGHT, math::Min(CAPSULE_HALF_HEIGHT, math::Dot(postCenter, axis)));
    return math::Length(postCenter - axis * along) - CAPSULE_RADIUS - POST_RADIUS;
}

/// Angle the capsule has turned, from its exported orientation about +Z.
float64 GetTurn(const collision::RigidPose& pose)
{
    return 2.0 *
           math::Atan2(static_cast<float64>(pose.OrientationWorld.Z), static_cast<float64>(pose.OrientationWorld.W));
}
} // namespace

TEST_CASE("A fast ball stops at a thin wall that discrete collision misses", "[rigid][continuous]")
{
    const bool isContinuous = GENERATE(true, false);
    INFO((isContinuous == true ? "continuous" : "discrete control"));
    ContinuousFixture fixture;
    constexpr float64 WALL_X = 1.0;
    // Eighty meters per second: more than a meter per tick, far beyond the contact offset.
    constexpr float64 SPEED = 80.0;
    fixture.CreateStatic(fixture.Wall, {WALL_X, 0.0, 0.0});
    const BodyHandle ball =
        fixture.CreateBall({},
                           {SPEED, 0.0, 0.0},
                           isContinuous == true ? ContinuousMode::AgainstStatic : ContinuousMode::Discrete);
    fixture.StepOrFail();
    const BodyState state = fixture.GetState(ball);
    if (isContinuous == false)
    {
        // The control tunnels: one tick carries the ball past the wall.
        CHECK(state.Pose.PositionWorld.X > WALL_X + WALL_HALF_THICKNESS + BALL_RADIUS);
        CHECK(fixture.World.GetContinuousDiagnostics().HasSwept == false);
        return;
    }
    // Stopped at the target gap before the wall's near face, within the hit threshold.
    const float64 gap = WALL_X - WALL_HALF_THICKNESS - BALL_RADIUS - state.Pose.PositionWorld.X;
    CHECK(gap >= TARGET * (1.0 - 1.0e-6));
    CHECK(gap <= HIT_THRESHOLD);
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    const SweepState& sweep = sweeps[0];
    CHECK(sweep.Body == ball);
    CHECK(sweep.Route == ContinuousRoute::ConservativeAdvancementStatic);
    CHECK(sweep.Outcome == SweepOutcome::Hit);
    CHECK(sweep.CandidateCount == 1);
    CHECK(math::Abs(sweep.StopSeconds - (WALL_X - WALL_HALF_THICKNESS - BALL_RADIUS - gap) / SPEED) < 1.0e-9);
    CHECK(GetMaxDifference(sweep.HitNormalWorld, {-1.0, 0.0, 0.0}) < 1.0e-9);
    CHECK(sweep.StopPose.PositionWorld == state.Pose.PositionWorld);
    const ContinuousDiagnostics& diagnostics = fixture.World.GetContinuousDiagnostics();
    CHECK(diagnostics.HasSwept == true);
    CHECK(diagnostics.BodyCount == 1);
    CHECK(diagnostics.HitCount == 1);
    // On the following ticks the contact solver takes over: the ball never reaches the wall's far side.
    for (uint32 tick = 0; tick < 30; ++tick)
    {
        fixture.StepOrFail();
        CHECK(fixture.GetState(ball).Pose.PositionWorld.X < WALL_X - WALL_HALF_THICKNESS);
    }
}

TEST_CASE("A ball bouncing between two walls never escapes", "[rigid][continuous]")
{
    constexpr uint32 BOUNCY = 1;
    constexpr float64 HALF_GAP = 1.0;
    ContinuousFixture fixture;
    REQUIRE(fixture.World.TrySetSurfaceMaterial(BOUNCY, { .Friction = 0.0, .Restitution = 1.0 }) == Status::Success);
    fixture.CreateStatic(fixture.Wall, {-HALF_GAP, 0.0, 0.0}, BOUNCY);
    fixture.CreateStatic(fixture.Wall, {HALF_GAP, 0.0, 0.0}, BOUNCY);
    const BodyHandle ball = fixture.CreateBall({}, {90.0, 0.0, 0.0}, ContinuousMode::AgainstStatic, BOUNCY);
    usize hitCount = 0;
    float64 previousDirection = 1.0;
    usize reversals = 0;
    for (uint32 tick = 0; tick < 120; ++tick)
    {
        fixture.StepOrFail();
        const BodyState state = fixture.GetState(ball);
        // At most touching a wall's near face: the speculative contact closes the sweep's gap exactly.
        CHECK(math::Abs(state.Pose.PositionWorld.X) <= HALF_GAP - WALL_HALF_THICKNESS - BALL_RADIUS + 1.0e-9);
        hitCount += fixture.World.GetContinuousDiagnostics().HitCount;
        const float64 direction = state.LinearVelocityWorld.X >= 0.0 ? 1.0 : -1.0;
        reversals += direction != previousDirection ? 1U : 0U;
        previousDirection = direction;
    }
    // The sweep stops the ball before each wall and the contact solver turns it back.
    CHECK(hitCount > 10);
    CHECK(reversals > 10);
}

TEST_CASE("A body starting within the target gap is not frozen by its sweep", "[rigid][continuous]")
{
    const bool isMesh = GENERATE(false, true);
    INFO((isMesh == true ? "mesh floor" : "box floor"));
    ContinuousFixture fixture;
    if (isMesh == true)
    {
        fixture.CreateStatic(fixture.MeshFloor, {});
    }
    else
    {
        fixture.CreateStatic(fixture.Floor, {0.0, -0.5, 0.0});
    }
    // Sunk a centimeter into the floor and sliding along it.
    const BodyHandle ball =
        fixture.CreateBall({0.0, BALL_RADIUS - 0.01, 0.0}, {30.0, 0.0, 0.0}, ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    CHECK(sweeps[0].Outcome == SweepOutcome::Miss);
    CHECK(sweeps[0].InitialOverlapCount == 1);
    CHECK(fixture.World.GetContinuousDiagnostics().InitialOverlapCount == 1);
    CHECK(fixture.GetState(ball).Pose.PositionWorld.X > 0.4);
}

TEST_CASE("A tumbling body is never stopped twice by the surface it landed on", "[rigid][continuous]")
{
    // A sweep stops a turning body somewhere in a band above the surface. The next tick starts inside that band.
    const bool isMesh = GENERATE(false, true);
    const float64 spin = GENERATE(-9.0, -4.0, 2.0, 7.0, 13.0);
    const float64 fall = GENERATE(-5.0, -11.0, -25.0);
    CAPTURE(isMesh, spin, fall);
    constexpr float64 HEIGHT = 1.5;
    constexpr float64 FAST_FALL = -20.0; // Slower landings can stay inside the contact offset.
    constexpr uint32 TICK_COUNT = 90;
    ContinuousFixture fixture;
    fixture.CreateStatic(isMesh == true ? fixture.MeshFloor : fixture.Floor, {0.0, isMesh == true ? 0.0 : -0.5, 0.0});
    fixture.Create(
        {
            .Pose = { .PositionWorld = {0.0, HEIGHT, 0.0} },
            .LinearVelocityWorld = {0.0, fall, 0.0},
            .AngularVelocityWorld = {1.0, 0.0, spin},
            .Continuous = ContinuousMode::AgainstStatic,
        },
        { .Shape = fixture.Capsule });
    usize hitCount = 0;
    for (uint32 tick = 0; tick < TICK_COUNT; ++tick)
    {
        fixture.StepOrFail();
        const SweepState sweep = fixture.ExportSweeps()[0];
        hitCount += sweep.Outcome == SweepOutcome::Hit ? 1U : 0U;
        REQUIRE(sweep.StopSeconds > 0.0);
    }
    CHECK((hitCount > 0 || fall > FAST_FALL));
}

TEST_CASE("A body sliding on a mesh stops at a wall of the same mesh", "[rigid][continuous]")
{
    // A floor that turns up into a wall at x = 2. The ball touches the floor throughout.
    constexpr float32 HALF_WIDTH = 2.0f;
    constexpr float64 WALL_X = 2.0;
    const float64 speed = GENERATE(20.0, 60.0, 90.0);
    CAPTURE(speed);
    ContinuousFixture fixture;
    const StaticArray<Vector3, 6> positions{Vector3{-HALF_WIDTH, 0.0f, -HALF_WIDTH},
                                            Vector3{-HALF_WIDTH, 0.0f, HALF_WIDTH},
                                            Vector3{HALF_WIDTH, 0.0f, HALF_WIDTH},
                                            Vector3{HALF_WIDTH, 0.0f, -HALF_WIDTH},
                                            Vector3{HALF_WIDTH, HALF_WIDTH, HALF_WIDTH},
                                            Vector3{HALF_WIDTH, HALF_WIDTH, -HALF_WIDTH}};
    const StaticArray<uint32, 12> indices{0, 1, 2, 0, 2, 3, 3, 2, 4, 3, 4, 5};
    collision::TriangleMesh mesh;
    REQUIRE(collision::TriangleMesh::TryCook(
                {
                    .PositionsMesh = BorrowedView<const Vector3>(positions.GetData(), positions.GetSize()),
                    .Indices = BorrowedView<const uint32>(indices.GetData(), indices.GetSize()),
                },
                { .Sidedness = collision::TriangleSidedness::SolidBoundary },
                mesh)
                .Result == collision::Status::Success);
    collision::ShapeHandle corner;
    REQUIRE(fixture.Store.TryAddTriangleMesh(ludus::foundation::Move(mesh), corner) == collision::Status::Success);
    fixture.CreateStatic(corner, {});
    const BodyHandle ball =
        fixture.CreateBall({0.0, BALL_RADIUS, 0.0}, {speed, 0.0, 0.0}, ContinuousMode::AgainstStatic);
    for (uint32 tick = 0; tick < 30; ++tick)
    {
        fixture.StepOrFail();
        REQUIRE(fixture.GetState(ball).Pose.PositionWorld.X < WALL_X);
    }
}

TEST_CASE("A continuous body slides and rolls across the seam of two coplanar meshes", "[rigid][continuous]")
{
    const float64 speed = GENERATE(1.0, 4.0, 10.0, 30.0);
    const bool isRolling = GENERATE(false, true);
    if (isRolling == true && speed > 10.0)
    {
        return; // The ball turns more than a radian per substep: it is swept against every triangle.
    }
    CAPTURE(speed, isRolling);
    ContinuousFixture fixture;
    // Two 4 m quads that meet at x = 2.
    constexpr float64 SEAM_X = 2.0;
    constexpr float64 DISTANCE = 1.0;
    constexpr float64 SUNK = 0.0005;
    fixture.CreateStatic(fixture.MeshFloor, {});
    fixture.CreateStatic(fixture.MeshFloor, {2.0 * SEAM_X, 0.0, 0.0});
    const BodyHandle ball = fixture.Create(
        {
            .Pose = { .PositionWorld = {SEAM_X - 0.5 * DISTANCE, BALL_RADIUS - SUNK, 0.0} },
            .LinearVelocityWorld = {speed, 0.0, 0.0},
            .AngularVelocityWorld = {0.0, 0.0, isRolling == true ? -speed / BALL_RADIUS : 0.0},
            .Continuous = ContinuousMode::AgainstStatic,
        },
        { .Shape = fixture.Ball });
    const uint32 tickCount = static_cast<uint32>(DISTANCE / (speed * DEFAULT_TICK_SECONDS));
    for (uint32 tick = 0; tick < tickCount; ++tick)
    {
        fixture.StepOrFail();
        CHECK(fixture.World.GetContinuousDiagnostics().HitCount == 0);
    }
    CHECK(fixture.GetState(ball).Pose.PositionWorld.X > SEAM_X + 0.1 * DISTANCE);
}

TEST_CASE("A sweep still stops at a mesh it would pass through", "[rigid][continuous]")
{
    // From above, from below, and skimming down across the seam from one coplanar quad onto the next.
    struct Drop final
    {
        Vector3d Position{};
        Vector3d Velocity{};
    };
    const Drop drop = GENERATE(Drop{ .Position = {0.0, 0.5, 0.0}, .Velocity = {0.0, -90.0, 0.0} },
                               Drop{ .Position = {0.0, -0.5, 0.0}, .Velocity = {0.0, 90.0, 0.0} },
                               Drop{ .Position = {1.5, 0.102, 0.0}, .Velocity = {80.0, -40.0, 0.0} });
    ContinuousFixture fixture;
    constexpr float64 SPACING = 4.0;
    fixture.CreateStatic(fixture.MeshFloor, {});
    fixture.CreateStatic(fixture.MeshFloor, {SPACING, 0.0, 0.0});
    const BodyHandle ball = fixture.CreateBall(drop.Position, drop.Velocity, ContinuousMode::AgainstStatic);
    for (uint32 tick = 0; tick < 30; ++tick)
    {
        fixture.StepOrFail();
        const Vector3d position = fixture.GetState(ball).Pose.PositionWorld;
        if (math::Abs(position.X) < SPACING)
        {
            CHECK(position.Y * drop.Position.Y > 0.0);
        }
    }
}

TEST_CASE("A spinning capsule stops at its analytic first contact with a post", "[rigid][continuous][angular]")
{
    const bool isContinuous = GENERATE(true, false);
    INFO((isContinuous == true ? "continuous" : "discrete control"));
    ContinuousFixture fixture;
    constexpr float64 DISTANCE = 0.8;
    constexpr float64 ANGLE = 0.6;
    const BodyHandle post = fixture.CreateStatic(fixture.Post, GetPostPosition(DISTANCE, ANGLE));
    const BodyHandle capsule =
        fixture.CreateSpinningCapsule(isContinuous == true ? ContinuousMode::AgainstStatic : ContinuousMode::Discrete);
    // Both endpoint poses are well clear of the post: only the motion between them passes through it.
    REQUIRE(DISTANCE * math::Sin(ANGLE) > CAPSULE_RADIUS + POST_RADIUS + 0.1);
    REQUIRE(DISTANCE * math::Sin(TURN_PER_TICK - ANGLE) > CAPSULE_RADIUS + POST_RADIUS + 0.1);
    fixture.StepOrFail();
    const float64 turn = GetTurn(fixture.GetState(capsule).Pose);
    if (isContinuous == false)
    {
        CHECK(math::Abs(turn - TURN_PER_TICK) < 1.0e-6);
        return;
    }
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    const SweepState& sweep = sweeps[0];
    REQUIRE(sweep.Outcome == SweepOutcome::Hit);
    // The stop lies between first coming within the hit threshold and first coming within the target gap: never
    // past contact, and not stopped early.
    const float64 earliest = GetContactFraction({DISTANCE, ANGLE}, HIT_THRESHOLD);
    const float64 latest = GetContactFraction({DISTANCE, ANGLE}, TARGET);
    CHECK(sweep.TickFraction >= earliest - 1.0e-9);
    CHECK(sweep.TickFraction <= latest + 1.0e-9);
    CHECK(math::Abs(turn - sweep.TickFraction * TURN_PER_TICK) < 1.0e-5);
    CHECK(sweep.SeparationMeters >= TARGET * (1.0 - 1.0e-6));
    CHECK(sweep.SeparationMeters <= HIT_THRESHOLD);
    // The contact lies on the post's surface toward the capsule axis.
    const Vector3d postCenter = GetPostPosition(DISTANCE, ANGLE);
    CHECK(math::Abs(math::Length(sweep.HitPositionWorld - postCenter) - (POST_RADIUS + 0.5 * sweep.SeparationMeters)) <
          1.0e-6);
    CHECK(fixture.World.GetContinuousDiagnostics().HitCount == 1);
    // Independently of the sweep's own measurements, the stopped capsule keeps at least the target gap.
    CHECK(GetCapsuleGap(turn, postCenter) >= TARGET * (1.0 - 1.0e-3));
    (void)post;

    SECTION("a post just beyond the capsule's tip is a miss")
    {
        ContinuousFixture missFixture;
        missFixture.CreateStatic(missFixture.Post,
                                 GetPostPosition(CAPSULE_HALF_HEIGHT + CAPSULE_RADIUS + POST_RADIUS + 0.05, ANGLE));
        const BodyHandle spinning = missFixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
        missFixture.StepOrFail();
        const Array<SweepState> missSweeps = missFixture.ExportSweeps();
        REQUIRE(missSweeps.GetSize() == 1);
        CHECK(missSweeps[0].Outcome == SweepOutcome::Miss);
        CHECK(math::Abs(GetTurn(missFixture.GetState(spinning).Pose) - TURN_PER_TICK) < 1.0e-6);
    }
}

TEST_CASE("Grazing the tip's circle: within the target gap stops, just beyond it misses",
          "[rigid][continuous][angular]")
{
    // The tip's sphere passes the post with a closest gap of `gap`; endpoint poses are far from it.
    constexpr float64 ANGLE = 0.6;
    const float64 gap = GENERATE(0.5 * TARGET, 3.0 * TARGET);
    const uint32 budget = GENERATE(DEFAULT_CONTINUOUS_PASS_BUDGET, 3U);
    INFO("gap " << gap << " m, budget " << budget);
    ContinuousFixture fixture({ .PassBudget = budget });
    const Vector3d postCenter = GetPostPosition(CAPSULE_HALF_HEIGHT + CAPSULE_RADIUS + POST_RADIUS + gap, ANGLE);
    fixture.CreateStatic(fixture.Post, postCenter);
    const BodyHandle capsule = fixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    const float64 turn = GetTurn(fixture.GetState(capsule).Pose);
    UNSCOPED_INFO("outcome " << static_cast<int>(sweeps[0].Outcome) << " after " << sweeps[0].PassCount
                             << " passes, fraction " << sweeps[0].TickFraction);
    // Never past the target gap, whatever the outcome.
    CHECK(GetCapsuleGap(turn, postCenter) >= TARGET * (1.0 - 1.0e-3));
    if (gap < TARGET)
    {
        // The tip comes within the target gap: a hit, or a conservative stop before it.
        CHECK(sweeps[0].Outcome != SweepOutcome::Miss);
        CHECK(turn < ANGLE);
    }
    else if (budget == DEFAULT_CONTINUOUS_PASS_BUDGET)
    {
        // Three target gaps clear: no stop is needed, and the default budget proves it.
        CHECK(sweeps[0].Outcome == SweepOutcome::Miss);
        CHECK(math::Abs(turn - TURN_PER_TICK) < 1.0e-6);
    }
    else
    {
        CHECK(sweeps[0].Outcome != SweepOutcome::Hit);
    }
}

TEST_CASE("First contact on a substep boundary is found from either side of it", "[rigid][continuous][angular]")
{
    // The sweep advances substep by substep. Place the analytic contact (the axis within the target gap of the
    // post) exactly on the boundary between the second and third of four substeps, and just before and after it.
    constexpr float64 DISTANCE = 0.8;
    constexpr float64 BOUNDARY_FRACTION = 0.5;
    const float64 offset = GENERATE(0.0, -1.0e-3, 1.0e-3);
    const uint32 budget = GENERATE(DEFAULT_CONTINUOUS_PASS_BUDGET, 2U);
    INFO("contact at fraction " << BOUNDARY_FRACTION + offset << ", budget " << budget);
    const float64 sine = (CAPSULE_RADIUS + POST_RADIUS + TARGET) / DISTANCE;
    const float64 angle =
        (BOUNDARY_FRACTION + offset) * TURN_PER_TICK + math::Atan2(sine, math::Sqrt(1.0 - sine * sine));
    const PostPlacement placement{DISTANCE, angle};
    REQUIRE(math::Abs(GetContactFraction(placement, TARGET) - (BOUNDARY_FRACTION + offset)) < 1.0e-12);
    ContinuousFixture fixture({ .PassBudget = budget });
    const Vector3d postCenter = GetPostPosition(DISTANCE, angle);
    const BodyHandle post = fixture.CreateStatic(fixture.Post, postCenter);
    const BodyHandle capsule = fixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    const SweepState& sweep = sweeps[0];
    const float64 turn = GetTurn(fixture.GetState(capsule).Pose);
    // Never past contact, and never a miss: running out of budget before the contact interval is a stop.
    CHECK(sweep.Outcome != SweepOutcome::Miss);
    CHECK(sweep.TickFraction <= GetContactFraction(placement, TARGET) + 1.0e-9);
    CHECK(GetCapsuleGap(turn, postCenter) >= TARGET * (1.0 - 1.0e-3));
    if (budget == DEFAULT_CONTINUOUS_PASS_BUDGET)
    {
        // The same hit identity and bracket on either side of the boundary.
        REQUIRE(sweep.Outcome == SweepOutcome::Hit);
        usize count = 0;
        collision::ColliderHandle postCollider;
        REQUIRE(fixture.World.TryGetBodyColliders(post,
                                                  BorrowedView<collision::ColliderHandle>(&postCollider, 1),
                                                  count) == Status::Success);
        CHECK(sweep.HitCollider == postCollider);
        CHECK(sweep.TickFraction >= GetContactFraction(placement, HIT_THRESHOLD) - 1.0e-9);
    }

    SECTION("the same motion past a post just beyond the tip clears the boundary")
    {
        ContinuousFixture missFixture({ .PassBudget = budget });
        missFixture.CreateStatic(missFixture.Post,
                                 GetPostPosition(CAPSULE_HALF_HEIGHT + CAPSULE_RADIUS + POST_RADIUS + 0.05, angle));
        missFixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
        missFixture.StepOrFail();
        const Array<SweepState> missSweeps = missFixture.ExportSweeps();
        REQUIRE(missSweeps.GetSize() == 1);
        CHECK(missSweeps[0].Outcome != SweepOutcome::Hit);
        if (budget == DEFAULT_CONTINUOUS_PASS_BUDGET)
        {
            CHECK(missSweeps[0].Outcome == SweepOutcome::Miss);
        }
    }
}

TEST_CASE("The earliest of two obstacles stops the sweep, whatever order they are found in",
          "[rigid][continuous][angular]")
{
    const bool isLaterFirst = GENERATE(true, false);
    INFO((isLaterFirst == true ? "later post created first" : "earlier post created first"));
    ContinuousFixture fixture;
    constexpr float64 EARLY_ANGLE = 0.5;
    constexpr float64 LATE_ANGLE = 0.9;
    constexpr float64 EARLY_DISTANCE = 0.6;
    constexpr float64 LATE_DISTANCE = 0.9;
    BodyHandle early;
    if (isLaterFirst == true)
    {
        fixture.CreateStatic(fixture.Post, GetPostPosition(LATE_DISTANCE, LATE_ANGLE));
        early = fixture.CreateStatic(fixture.Post, GetPostPosition(EARLY_DISTANCE, EARLY_ANGLE));
    }
    else
    {
        early = fixture.CreateStatic(fixture.Post, GetPostPosition(EARLY_DISTANCE, EARLY_ANGLE));
        fixture.CreateStatic(fixture.Post, GetPostPosition(LATE_DISTANCE, LATE_ANGLE));
    }
    REQUIRE(GetContactFraction({EARLY_DISTANCE, EARLY_ANGLE}, TARGET) <
            GetContactFraction({LATE_DISTANCE, LATE_ANGLE}, HIT_THRESHOLD));
    fixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    REQUIRE(sweeps[0].Outcome == SweepOutcome::Hit);
    usize colliderCount = 0;
    collision::ColliderHandle earlyCollider;
    REQUIRE(fixture.World.TryGetBodyColliders(early,
                                              BorrowedView<collision::ColliderHandle>(&earlyCollider, 1),
                                              colliderCount) == Status::Success);
    CHECK(sweeps[0].HitCollider == earlyCollider);
    CHECK(sweeps[0].CandidateCount == 2);
    CHECK(sweeps[0].TickFraction >= GetContactFraction({EARLY_DISTANCE, EARLY_ANGLE}, HIT_THRESHOLD) - 1.0e-9);
    CHECK(sweeps[0].TickFraction <= GetContactFraction({EARLY_DISTANCE, EARLY_ANGLE}, TARGET) + 1.0e-9);
}

TEST_CASE("An exhausted pass budget stops the body at the last time proven clear", "[rigid][continuous][budget]")
{
    constexpr float64 DISTANCE = 0.8;
    constexpr float64 ANGLE = 0.6;
    const uint32 budget = GENERATE(1U, 2U);
    INFO("budget " << budget);
    ContinuousFixture fixture({ .PassBudget = budget });
    fixture.CreateStatic(fixture.Post, GetPostPosition(DISTANCE, ANGLE));
    const BodyHandle capsule = fixture.CreateSpinningCapsule(ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    const SweepState& sweep = sweeps[0];
    CHECK(sweep.Outcome == SweepOutcome::BudgetStop);
    CHECK(sweep.PassCount == budget);
    // Stopped conservatively: short of contact, and where the body really is.
    CHECK(sweep.TickFraction > 0.0);
    CHECK(sweep.TickFraction < GetContactFraction({DISTANCE, ANGLE}, TARGET));
    CHECK(math::Abs(GetTurn(fixture.GetState(capsule).Pose) - sweep.TickFraction * TURN_PER_TICK) < 1.0e-5);
    CHECK(fixture.World.GetContinuousDiagnostics().BudgetStopCount == 1);
    CHECK(fixture.World.GetContinuousDiagnostics().PassCount == budget);
}

TEST_CASE("Continuous modes outside the capability matrix are refused at creation", "[rigid][continuous]")
{
    ContinuousFixture fixture;
    BodyHandle body;
    const BodyColliderDescription ball{ .Shape = fixture.Ball };
    const BorrowedView<const BodyColliderDescription> colliders(&ball, 1);
    CHECK(fixture.World.TryCreateBody({ .Colliders = colliders, .Continuous = ContinuousMode::AgainstMoving }, body) ==
          Status::Unsupported);
    CHECK(fixture.World.TryCreateBody(
              { .Motion = MotionType::Kinematic, .Colliders = colliders, .Continuous = ContinuousMode::AgainstStatic },
              body) == Status::Unsupported);
    const StaticArray<BodyColliderDescription, 2> withMesh{
        BodyColliderDescription{ .Shape = fixture.Ball },
        BodyColliderDescription{ .Shape = fixture.MeshFloor, .ShouldContributeMass = false },
    };
    CHECK(fixture.World.TryCreateBody(
              {
                  .Colliders = BorrowedView<const BodyColliderDescription>(withMesh.GetData(), withMesh.GetSize()),
                  .Continuous = ContinuousMode::AgainstStatic,
              },
              body) == Status::Unsupported);
    CHECK(fixture.World.TryCreateBody({ .Colliders = colliders, .Continuous = static_cast<ContinuousMode>(9) }, body) ==
          Status::InvalidArgument);
    CHECK(fixture.World.GetBodyCount() == 0);

    // The continuous table fills, refuses, and frees a slot when a continuous body is destroyed.
    Array<BodyHandle> bodies;
    for (uint32 index = 0; index < CONTINUOUS_CAPACITY; ++index)
    {
        bodies.Add(fixture.CreateBall({3.0 * index, 0.0, 0.0}, {}, ContinuousMode::AgainstStatic));
    }
    CHECK(fixture.World.TryCreateBody(
              {
                  .Pose = { .PositionWorld = {0.0, 5.0, 0.0} },
                  .Colliders = colliders,
                  .Continuous = ContinuousMode::AgainstStatic,
              },
              body) == Status::CapacityExceeded);
    CHECK(fixture.World.TryCreateBody({ .Pose = { .PositionWorld = {0.0, 5.0, 0.0} }, .Colliders = colliders }, body) ==
          Status::Success);
    REQUIRE(fixture.World.TryDestroyBody(bodies[0]) == Status::Success);
    CHECK(fixture.World.TryCreateBody(
              {
                  .Pose = { .PositionWorld = {0.0, 8.0, 0.0} },
                  .Colliders = colliders,
                  .Continuous = ContinuousMode::AgainstStatic,
              },
              body) == Status::Success);
}

TEST_CASE("Moving obstacles are skipped and recorded, not swept against", "[rigid][continuous]")
{
    ContinuousFixture fixture;
    const BodyHandle wall =
        fixture.Create({ .Motion = MotionType::Kinematic, .Pose = { .PositionWorld = {1.0, 0.0, 0.0} } },
                       { .Shape = fixture.Wall });
    (void)wall;
    fixture.CreateBall({}, {80.0, 0.0, 0.0}, ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    const Array<SweepState> sweeps = fixture.ExportSweeps();
    REQUIRE(sweeps.GetSize() == 1);
    CHECK(sweeps[0].Outcome == SweepOutcome::Miss);
    CHECK(sweeps[0].SkippedMovingCount == 1);
    CHECK(fixture.World.GetContinuousDiagnostics().SkippedMovingCount == 1);
}

TEST_CASE("Continuous settings are validated and sweeps export with completion", "[rigid][continuous]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
    const auto initialize = [&](const RigidWorldSettings& settings) {
        RigidWorld world;
        return world.TryInitialize(store, settings);
    };
    const RigidWorldSettings valid
    {
        .MaxBodies = BODY_CAPACITY,
        .MaxColliders = BODY_CAPACITY,
        .MaxPendingCommands = TEST_COMMAND_CAPACITY,
        .MaxContinuousBodies = CONTINUOUS_CAPACITY,
    };
    REQUIRE(initialize(valid) == Status::Success);
    RigidWorldSettings settings = valid;
    settings.MaxContinuousBodies = MAX_RIGID_WORLD_BODIES + 1;
    CHECK(initialize(settings) == Status::CapacityExceeded);
    settings = valid;
    settings.Continuous.PassBudget = 0;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings.Continuous.PassBudget = MAX_CONTINUOUS_PASS_BUDGET + 1;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Continuous.TargetSeparationMeters = 0.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings.Continuous.TargetSeparationMeters = std::numeric_limits<float64>::quiet_NaN();
    CHECK(initialize(settings) == Status::NonFiniteInput);

    ContinuousFixture fixture;
    fixture.CreateBall({}, {}, ContinuousMode::AgainstStatic);
    fixture.CreateBall({5.0, 0.0, 0.0}, {}, ContinuousMode::AgainstStatic);
    fixture.StepOrFail();
    SweepState one;
    SweepExportResult exported;
    REQUIRE(fixture.World.TryExportSweeps(BorrowedView<SweepState>(&one, 1), exported) == Status::Success);
    CHECK(exported.SweepCount == 2);
    CHECK(exported.WrittenCount == 1);
    CHECK(exported.IsComplete == false);
    CHECK(exported.Tick == 0);
    CHECK(fixture.World.TryExportSweeps(BorrowedView<SweepState>(nullptr, 1), exported) == Status::InvalidArgument);
    RigidWorld uninitialized;
    CHECK(uninitialized.TryExportSweeps({}, exported) == Status::InvalidPhase);
}
