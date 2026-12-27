// The contact solver of a RigidWorld: resting contact, sticking and sliding on an incline, stacks at two substep
// settings, stress cases, restitution, materials and their mixing, row and island capacity before any state
// changes, faults, the contact export's impulses, the private solver trace and same-build replay.

#include "../src/internal/rigid_world_solver.h"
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
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <bit>
#include <limits>

using namespace ludus::physics::rigid;
using namespace ludus::physics::rigid::test;
namespace collision = ludus::physics::collision;
using ludus::foundation::Array;
using ludus::foundation::StaticArray;

namespace
{
constexpr uint32 SHAPE_CAPACITY = 16;
constexpr uint32 BODY_CAPACITY = 64;
constexpr uint32 PAIR_CAPACITY = 256;
constexpr uint32 POINT_CAPACITY = 1024;
constexpr uint32 MATERIAL_CAPACITY = 8;
/// Rows of one resting box patch.
constexpr usize PATCH_ROW_COUNT = static_cast<usize>(collision::MAX_CONTACT_PATCH_POINTS) * CONTACT_POINT_ROW_COUNT;
/// Rows the fixture's trace buffers hold.
constexpr usize TRACE_ROW_CAPACITY = static_cast<usize>(POINT_CAPACITY) * CONTACT_POINT_ROW_COUNT;
constexpr float64 CUBE_HALF = 0.5;
/// A 1 m cube of water.
constexpr float64 CUBE_MASS_KILOGRAMS = 1000.0;
constexpr float64 GRAVITY = STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED;
constexpr uint32 SECOND_TICKS = 60;
/// Gap between stacked cubes when they are created, meters.
constexpr float64 STACK_GAP_METERS = 0.001;
constexpr float64 DEGREE = math::kPi / 180.0;

/// Wide, low block for the incline: no tipping in the measured interval.
constexpr float64 SLAB_HALF_WIDTH = 1.0;
constexpr float64 SLAB_HALF_HEIGHT = 0.25;
constexpr uint32 SLAB_MATERIAL = 1;
constexpr uint32 INCLINE_MATERIAL = 2;
constexpr float64 INCLINE_FRICTION = 0.5;

struct SolverOptions final
{
    uint32 SubstepCount = DEFAULT_SUBSTEP_COUNT;
    uint32 MaxContactPairs = PAIR_CAPACITY;
    uint32 MaxContactPoints = POINT_CAPACITY;
    uint32 MaxSolverRows = POINT_CAPACITY * CONTACT_POINT_ROW_COUNT;
    uint32 MaxIslands = BODY_CAPACITY;
    ContactSolverSettings Solver{};
};

/// A world that solves contacts, with a floor whose top face is y = 0.
struct SolverFixture final
{
    collision::GeometryStore Store;
    collision::ShapeHandle Cube{};
    collision::ShapeHandle Sphere{};
    collision::ShapeHandle Slab{};
    collision::ShapeHandle FloorBox{};
    collision::ShapeHandle Incline{};
    RigidWorld World;

    explicit SolverFixture(const SolverOptions& options = {})
    {
        REQUIRE(Store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}), Cube) ==
                collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeSphereShape(0.5), Sphere) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({SLAB_HALF_WIDTH, SLAB_HALF_HEIGHT, SLAB_HALF_WIDTH}),
                                      Slab) == collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({8.0, 0.5, 8.0}), FloorBox) ==
                collision::Status::Success);
        REQUIRE(Store.TryAddPrimitive(collision::MakeBoxShape({20.0, 0.5, 6.0}), Incline) ==
                collision::Status::Success);
        REQUIRE(World.TryInitialize(Store,
                                    {
                                        .MaxBodies = BODY_CAPACITY,
                                        .MaxColliders = BODY_CAPACITY,
                                        .MaxPendingCommands = TEST_COMMAND_CAPACITY,
                                        .SubstepCount = options.SubstepCount,
                                        .MaxContactPairs = options.MaxContactPairs,
                                        .MaxContactPoints = options.MaxContactPoints,
                                        .MaxSolverRows = options.MaxSolverRows,
                                        .MaxIslands = options.MaxIslands,
                                        .MaxSurfaceMaterials = MATERIAL_CAPACITY,
                                        .MaxMaterialPairOverrides = MATERIAL_CAPACITY,
                                        .Solver = options.Solver,
                                    }) == Status::Success);
    }

    BodyHandle Create(MotionType motion,
                      collision::ShapeHandle shape,
                      Vector3d position,
                      Quaternion orientation = {},
                      uint32 material = 0,
                      float64 densityKilogramsPerCubicMeter = DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER)
    {
        const BodyColliderDescription collider
        {
            .Shape = shape,
            .DensityKilogramsPerCubicMeter = densityKilogramsPerCubicMeter,
            .Material = material,
        };
        BodyHandle body;
        REQUIRE(World.TryCreateBody(
                    {
                        .Motion = motion,
                        .Pose = { .PositionWorld = position, .OrientationWorld = orientation },
                        .Colliders = BorrowedView<const BodyColliderDescription>(&collider, 1),
                    },
                    body) == Status::Success);
        return body;
    }

    BodyHandle CreateFloor()
    {
        return Create(MotionType::Static, FloorBox, {0.0, -0.5, 0.0});
    }

    [[nodiscard]] BodyState GetState(BodyHandle body) const
    {
        BodyState state;
        REQUIRE(World.TryGetBodyState(body, state) == Status::Success);
        return state;
    }

    [[nodiscard]] Array<ContactPointState> ExportContacts() const
    {
        ContactExportResult counted;
        REQUIRE(World.TryExportContacts({}, counted) == Status::Success);
        Array<ContactPointState> points;
        REQUIRE(points.TryResize(counted.PointCount) == true);
        ContactExportResult exported;
        REQUIRE(World.TryExportContacts(BorrowedView<ContactPointState>(points.GetData(), points.GetSize()),
                                        exported) == Status::Success);
        REQUIRE(exported.IsComplete == true);
        return points;
    }

    void StepOrFail()
    {
        const StepResult step = World.Step();
        REQUIRE(step.Result == Status::Success);
    }

    void StepTicks(uint32 tickCount)
    {
        for (uint32 tick = 0; tick < tickCount; ++tick)
        {
            StepOrFail();
        }
    }
};

/// Net normal impulse the last tick applied to `body` from contacts with `other`, newton seconds, pushing `body`
/// away from `other`.
float64 GetNormalLoad(const Array<ContactPointState>& points, BodyHandle body, BodyHandle other)
{
    float64 total = 0.0;
    for (const ContactPointState& point : points)
    {
        // The normal impulse pushes the two bodies apart whichever of them is first.
        if ((point.FirstBody == other && point.SecondBody == body) ||
            (point.FirstBody == body && point.SecondBody == other))
        {
            total += point.NormalImpulse;
        }
    }
    return total;
}

/// Deepest penetration of the last tick's contacts, meters: zero when nothing overlaps.
float64 GetMaxPenetration(const Array<ContactPointState>& points)
{
    float64 deepest = 0.0;
    for (const ContactPointState& point : points)
    {
        deepest = math::Max(deepest, -point.SeparationMeters);
    }
    return deepest;
}

/// FNV-1a over named fields, by their bit patterns: the tick hash of replay tests.
struct TickHasher final
{
    static constexpr uint64 OFFSET_BASIS = 14695981039346656037ULL;
    static constexpr uint64 PRIME = 1099511628211ULL;
    static constexpr uint32 BITS_PER_BYTE = 8;
    static constexpr uint64 BYTE_MASK = 0xFFU;
    uint64 Value = OFFSET_BASIS;

    void Add(uint64 word)
    {
        for (uint32 byte = 0; byte < sizeof(uint64); ++byte)
        {
            Value ^= (word >> (byte * BITS_PER_BYTE)) & BYTE_MASK;
            Value *= PRIME;
        }
    }
    void Add(float64 value)
    {
        Add(std::bit_cast<uint64>(value));
    }
    void Add(float32 value)
    {
        Add(static_cast<uint64>(std::bit_cast<uint32>(value)));
    }
    void Add(Vector3d value)
    {
        Add(value.X);
        Add(value.Y);
        Add(value.Z);
    }
    void Add(Quaternion value)
    {
        Add(value.X);
        Add(value.Y);
        Add(value.Z);
        Add(value.W);
    }
};

/// Hash of every body's state and every exported contact, with handles replaced by their slots.
uint64 HashTick(const SolverFixture& fixture)
{
    TickHasher hasher;
    StaticArray<BodyState, BODY_CAPACITY> states{};
    BodyExportResult exported;
    REQUIRE(fixture.World.TryExportBodyStates(BorrowedView<BodyState>(states.GetData(), states.GetSize()), exported) ==
            Status::Success);
    for (usize index = 0; index < exported.WrittenCount; ++index)
    {
        const BodyState& state = states[index];
        hasher.Add(static_cast<uint64>(state.Body.Slot));
        hasher.Add(state.Pose.PositionWorld);
        hasher.Add(state.Pose.OrientationWorld);
        hasher.Add(state.CenterOfMassWorld);
        hasher.Add(state.LinearVelocityWorld);
        hasher.Add(state.AngularVelocityWorld);
    }
    for (const ContactPointState& point : fixture.ExportContacts())
    {
        hasher.Add(static_cast<uint64>(point.FirstCollider.Slot));
        hasher.Add(static_cast<uint64>(point.SecondCollider.Slot));
        hasher.Add(static_cast<uint64>(point.FirstFeature));
        hasher.Add(static_cast<uint64>(point.SecondFeature));
        hasher.Add(point.PositionWorld);
        hasher.Add(point.SeparationMeters);
        hasher.Add(point.NormalImpulse);
        hasher.Add(point.TangentImpulseWorld);
        hasher.Add(point.CachedNormalImpulse);
        hasher.Add(point.CachedTangentImpulseWorld);
    }
    return hasher.Value;
}

/// A stack of `count` unit cubes on the floor, the lowest resting on it, each slightly above the one below.
Array<BodyHandle> CreateStack(SolverFixture& inoutFixture, uint32 count)
{
    Array<BodyHandle> bodies;
    for (uint32 index = 0; index < count; ++index)
    {
        bodies.Add(inoutFixture.Create(
            MotionType::Dynamic,
            inoutFixture.Cube,
            {0.0, CUBE_HALF + static_cast<float64>(index) * (2.0 * CUBE_HALF + STACK_GAP_METERS), 0.0}));
    }
    return bodies;
}

/// Unit normal of an incline turned by `angle` about +z: its up-slope axis is (cos, sin, 0).
Vector3d GetInclineNormal(float64 angle)
{
    return {-math::Sin(angle), math::Cos(angle), 0.0};
}

/// A static incline through the origin and a slab resting on it, centred on the slope.
BodyHandle CreateInclineWithSlab(SolverFixture& inoutFixture, float64 angle)
{
    const Quaternion orientation = MakeAxisAngle({0.0, 0.0, 1.0}, angle);
    const Vector3d normal = GetInclineNormal(angle);
    inoutFixture.Create(MotionType::Static, inoutFixture.Incline, normal * -0.5, orientation, INCLINE_MATERIAL);
    return inoutFixture.Create(MotionType::Dynamic,
                               inoutFixture.Slab,
                               normal * (SLAB_HALF_HEIGHT - 0.001),
                               orientation,
                               SLAB_MATERIAL);
}

float64 GetDownSlopeSpeed(const BodyState& state, float64 angle)
{
    return -math::Dot(state.LinearVelocityWorld, {math::Cos(angle), math::Sin(angle), 0.0});
}
} // namespace

TEST_CASE("A box dropped on a floor comes to rest and carries its weight", "[rigid][solver]")
{
    const uint32 substepCount = GENERATE(DEFAULT_SUBSTEP_COUNT, 2 * DEFAULT_SUBSTEP_COUNT);
    INFO("substeps " << substepCount);
    SolverFixture fixture({ .SubstepCount = substepCount });
    const BodyHandle floor = fixture.CreateFloor();
    const BodyHandle cube = fixture.Create(MotionType::Dynamic, fixture.Cube, {0.3, CUBE_HALF + 0.1, -0.2});
    constexpr uint32 SETTLE_TICKS = 3 * SECOND_TICKS;
    fixture.StepTicks(SETTLE_TICKS);

    const BodyState state = fixture.GetState(cube);
    CHECK(math::Length(state.LinearVelocityWorld) < 1.0e-3);
    CHECK(math::Length(state.AngularVelocityWorld) < 1.0e-3);
    CHECK(GetMaxDifference(state.Pose.PositionWorld, {0.3, CUBE_HALF, -0.2}) <
          DEFAULT_ALLOWED_PENETRATION_METERS + 1.0e-3);
    const Array<ContactPointState> points = fixture.ExportContacts();
    REQUIRE(points.GetSize() == collision::MAX_CONTACT_PATCH_POINTS);
    // The floor carries the cube's weight over the tick: m g T, shared by the four corners.
    const float64 weightImpulse = CUBE_MASS_KILOGRAMS * GRAVITY * fixture.World.GetSettings().TickSeconds;
    CHECK(math::Abs(GetNormalLoad(points, cube, floor) - weightImpulse) < 1.0e-3 * weightImpulse);
    // How four coplanar supports share the load is undetermined for a rigid body; their sum and balance are not.
    // Friction may hold internal stresses left by the landing, but its net is zero at rest.
    Vector3d netFriction{};
    for (const ContactPointState& point : points)
    {
        netFriction = netFriction + point.TangentImpulseWorld;
        CHECK(point.NormalImpulse >= 0.0);
        CHECK(math::Length(point.TangentImpulseWorld) <=
              DEFAULT_FRICTION_COEFFICIENT * point.NormalImpulse * (1.0 + 1.0e-9));
        CHECK(math::Abs(math::Dot(point.TangentImpulseWorld, point.NormalWorld)) < 1.0e-9);
        CHECK(point.Friction == DEFAULT_FRICTION_COEFFICIENT);
        CHECK(point.Restitution == 0.0);
        // The cache holds the last substep's impulse, a substep's share of the tick's.
        CHECK(math::Abs(point.CachedNormalImpulse * substepCount - point.NormalImpulse) < 1.0e-3 * weightImpulse);
        CHECK(point.PersistedTickCount > 0);
        CHECK(-point.SeparationMeters < DEFAULT_ALLOWED_PENETRATION_METERS + 1.0e-3);
    }
    CHECK(math::Length(netFriction) < 1.0e-6 * weightImpulse);
    ContactExportResult exported;
    REQUIRE(fixture.World.TryExportContacts({}, exported) == Status::Success);
    CHECK(exported.TickSeconds == fixture.World.GetSettings().TickSeconds);

    const SolverDiagnostics& diagnostics = fixture.World.GetSolverDiagnostics();
    CHECK(diagnostics.HasSolved == true);
    CHECK(diagnostics.Tick == SETTLE_TICKS - 1);
    CHECK(diagnostics.IslandCount == 1);
    CHECK(diagnostics.ManifoldCount == 1);
    CHECK(diagnostics.PointCount == collision::MAX_CONTACT_PATCH_POINTS);
    CHECK(diagnostics.RowCount == PATCH_ROW_COUNT);
    CHECK(diagnostics.WarmStartedPointCount == collision::MAX_CONTACT_PATCH_POINTS);
    CHECK(diagnostics.SubstepSeconds == fixture.World.GetSettings().TickSeconds / substepCount);
    CHECK(diagnostics.ContactHertz == DEFAULT_CONTACT_HERTZ);
    CHECK(diagnostics.InfiniteMassContactHertz == 2.0 * DEFAULT_CONTACT_HERTZ);
    CHECK(diagnostics.SeparatingNormalRowCount == 0);
    CHECK(diagnostics.SaturatedFrictionRowCount == 0);
    // At rest the relaxed rows ask for almost nothing more.
    CHECK(diagnostics.MaxNormalResidualNewtonSeconds < 1.0e-3 * weightImpulse);
    CHECK(diagnostics.MaxFrictionResidualNewtonSeconds < 1.0e-3 * weightImpulse);
}

TEST_CASE("A block on an incline sticks below the friction threshold and slides above it", "[rigid][solver][friction]")
{
    SolverFixture fixture;
    REQUIRE(fixture.World.TrySetMaterialPairOverride(INCLINE_MATERIAL,
                                                     SLAB_MATERIAL,
                                                     {
                                                         .Friction = INCLINE_FRICTION,
                                                     }) == Status::Success);
    // tan(threshold) = mu: 26.6 degrees for mu = 0.5.
    const float64 threshold = math::Atan2(INCLINE_FRICTION, 1.0);

    SECTION("below the threshold the block stays where it was put")
    {
        const float64 angle = threshold - 5.0 * DEGREE;
        const BodyHandle slab = CreateInclineWithSlab(fixture, angle);
        const Vector3d start = fixture.GetState(slab).Pose.PositionWorld;
        fixture.StepTicks(2 * SECOND_TICKS);
        const BodyState state = fixture.GetState(slab);
        // The block settles by at most the allowed penetration and does not creep down the slope.
        CHECK(GetMaxDifference(state.Pose.PositionWorld, start) < 0.01);
        CHECK(math::Abs(GetDownSlopeSpeed(state, angle)) < 1.0e-3);
        const SolverDiagnostics& diagnostics = fixture.World.GetSolverDiagnostics();
        CHECK(diagnostics.SaturatedFrictionRowCount == 0);
        // Every friction impulse stays inside its Coulomb bound.
        for (const ContactPointState& point : fixture.ExportContacts())
        {
            CHECK(point.Friction == INCLINE_FRICTION);
            CHECK(math::Length(point.TangentImpulseWorld) <= INCLINE_FRICTION * point.NormalImpulse * (1.0 + 1.0e-9));
        }
    }
    SECTION("above the threshold it accelerates at g (sin - mu cos)")
    {
        const float64 angle = threshold + 8.0 * DEGREE;
        const BodyHandle slab = CreateInclineWithSlab(fixture, angle);
        fixture.StepTicks(SECOND_TICKS / 2);
        const float64 earlySpeed = GetDownSlopeSpeed(fixture.GetState(slab), angle);
        fixture.StepTicks(SECOND_TICKS);
        const float64 lateSpeed = GetDownSlopeSpeed(fixture.GetState(slab), angle);
        const float64 expected = GRAVITY * (math::Sin(angle) - INCLINE_FRICTION * math::Cos(angle));
        CHECK(math::Abs((lateSpeed - earlySpeed) - expected) < 0.02 * expected);
        // Sliding friction sits on its bound: each point's tangent impulse equals mu times its normal impulse.
        float64 normalTotal = 0.0;
        float64 tangentTotal = 0.0;
        for (const ContactPointState& point : fixture.ExportContacts())
        {
            CHECK(math::Length(point.TangentImpulseWorld) <= INCLINE_FRICTION * point.NormalImpulse * (1.0 + 1.0e-9));
            normalTotal += point.NormalImpulse;
            tangentTotal += math::Length(point.TangentImpulseWorld);
        }
        CHECK(math::Abs(tangentTotal - INCLINE_FRICTION * normalTotal) < 1.0e-6 * normalTotal);
        CHECK(fixture.World.GetSolverDiagnostics().SaturatedFrictionRowCount ==
              static_cast<usize>(collision::MAX_CONTACT_PATCH_POINTS) * 2);
    }
    SECTION("without friction it accelerates at g sin")
    {
        REQUIRE(fixture.World.TrySetMaterialPairOverride(INCLINE_MATERIAL, SLAB_MATERIAL, { .Friction = 0.0 }) ==
                Status::Success);
        const float64 angle = threshold - 5.0 * DEGREE;
        const BodyHandle slab = CreateInclineWithSlab(fixture, angle);
        fixture.StepTicks(SECOND_TICKS / 2);
        const float64 earlySpeed = GetDownSlopeSpeed(fixture.GetState(slab), angle);
        fixture.StepTicks(SECOND_TICKS);
        const float64 lateSpeed = GetDownSlopeSpeed(fixture.GetState(slab), angle);
        CHECK(math::Abs((lateSpeed - earlySpeed) - GRAVITY * math::Sin(angle)) < 0.01 * GRAVITY * math::Sin(angle));
        for (const ContactPointState& point : fixture.ExportContacts())
        {
            CHECK(point.Friction == 0.0);
            CHECK(math::Length(point.TangentImpulseWorld) == 0.0);
        }
    }
    SECTION("a lower friction clamps the cached impulse and the block starts to slide")
    {
        const float64 angle = threshold - 5.0 * DEGREE;
        const BodyHandle slab = CreateInclineWithSlab(fixture, angle);
        fixture.StepTicks(SECOND_TICKS);
        REQUIRE(math::Abs(GetDownSlopeSpeed(fixture.GetState(slab), angle)) < 1.0e-3);
        constexpr float64 SLIPPERY = 0.1;
        REQUIRE(fixture.World.TrySetMaterialPairOverride(SLAB_MATERIAL, INCLINE_MATERIAL, { .Friction = SLIPPERY }) ==
                Status::Success);
        fixture.StepOrFail();
        // The cache was not retired, only clamped: every point warm started within the new bound.
        CHECK(fixture.World.GetContactDiagnostics().PersistedPointCount == collision::MAX_CONTACT_PATCH_POINTS);
        CHECK(fixture.World.GetSolverDiagnostics().ClampedWarmStartCount == collision::MAX_CONTACT_PATCH_POINTS);
        for (const ContactPointState& point : fixture.ExportContacts())
        {
            CHECK(point.Friction == SLIPPERY);
            CHECK(math::Length(point.CachedTangentImpulseWorld) <=
                  SLIPPERY * point.CachedNormalImpulse * (1.0 + 1.0e-9));
            CHECK(math::Length(point.TangentImpulseWorld) <= SLIPPERY * point.NormalImpulse * (1.0 + 1.0e-9));
        }
        fixture.StepTicks(SECOND_TICKS / 2);
        CHECK(GetDownSlopeSpeed(fixture.GetState(slab), angle) > 0.5);
    }
}

TEST_CASE("A box stack settles without jitter at two substep settings", "[rigid][solver][stack]")
{
    const uint32 substepCount = GENERATE(DEFAULT_SUBSTEP_COUNT, 2 * DEFAULT_SUBSTEP_COUNT);
    INFO("substeps " << substepCount);
    constexpr uint32 STACK_HEIGHT = 5;
    SolverFixture fixture({ .SubstepCount = substepCount });
    const BodyHandle floor = fixture.CreateFloor();
    const Array<BodyHandle> stack = CreateStack(fixture, STACK_HEIGHT);
    fixture.StepTicks(4 * SECOND_TICKS);

    // Over the last second no box moves by more than a tenth of a millimeter per tick.
    StaticArray<Vector3d, STACK_HEIGHT> previous{};
    for (uint32 index = 0; index < STACK_HEIGHT; ++index)
    {
        previous[index] = fixture.GetState(stack[index]).Pose.PositionWorld;
    }
    float64 largestStep = 0.0;
    for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
    {
        fixture.StepOrFail();
        for (uint32 index = 0; index < STACK_HEIGHT; ++index)
        {
            const Vector3d position = fixture.GetState(stack[index]).Pose.PositionWorld;
            largestStep = math::Max(largestStep, GetMaxDifference(position, previous[index]));
            previous[index] = position;
        }
    }
    CHECK(largestStep < 1.0e-4);
    for (uint32 index = 0; index < STACK_HEIGHT; ++index)
    {
        const BodyState state = fixture.GetState(stack[index]);
        INFO("box " << index);
        // The landing impacts shift the boxes sideways by a fraction of a millimeter, not more.
        CHECK(math::Abs(state.Pose.PositionWorld.X) < 1.0e-3);
        CHECK(math::Abs(state.Pose.PositionWorld.Z) < 1.0e-3);
        CHECK(math::Abs(state.Pose.PositionWorld.Y - (CUBE_HALF + 2.0 * CUBE_HALF * index)) < 0.01 * (index + 1));
    }
    // The floor carries the whole stack.
    const float64 stackImpulse = STACK_HEIGHT * CUBE_MASS_KILOGRAMS * GRAVITY * fixture.World.GetSettings().TickSeconds;
    CHECK(math::Abs(GetNormalLoad(fixture.ExportContacts(), stack[0], floor) - stackImpulse) < 0.01 * stackImpulse);
    CHECK(fixture.World.GetSolverDiagnostics().IslandCount == 1);
}

TEST_CASE("A large mass ratio and a long stack settle with more substeps or iterations", "[rigid][solver][stress]")
{
    // At the default four substeps and one iteration both cases stay up but keep moving; docs/architecture/
    // physics-rigid.md records those measurements. Eight substeps, or four iterations, settle them.
    const bool isSubstepped = GENERATE(true, false);
    const SolverOptions options
    {
        .SubstepCount = isSubstepped == true ? 2 * DEFAULT_SUBSTEP_COUNT : DEFAULT_SUBSTEP_COUNT,
        .Solver = { .IterationCount = isSubstepped == true ? DEFAULT_SOLVER_ITERATION_COUNT : 4U },
    };
    INFO("substeps " << options.SubstepCount << ", iterations " << options.Solver.IterationCount);
    constexpr uint32 SETTLE_TICKS = 5 * SECOND_TICKS;

    SECTION("a cube one hundred times heavier on a light one")
    {
        constexpr float64 HEAVY_DENSITY = 100.0 * DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
        SolverFixture fixture(options);
        fixture.CreateFloor();
        const BodyHandle light = fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, CUBE_HALF, 0.0});
        const BodyHandle heavy = fixture.Create(MotionType::Dynamic,
                                                fixture.Cube,
                                                {0.0, 3.0 * CUBE_HALF + 0.001, 0.0},
                                                {},
                                                0,
                                                HEAVY_DENSITY);
        fixture.StepTicks(SETTLE_TICKS);
        // The soft contacts compress under the hundredfold load: about three centimeters.
        const BodyState top = fixture.GetState(heavy);
        CHECK(GetMaxPenetration(fixture.ExportContacts()) < 0.035);
        CHECK(math::Abs(top.Pose.PositionWorld.Y - 3.0 * CUBE_HALF) < 0.045);
        CHECK(math::Max(math::Abs(top.Pose.PositionWorld.X), math::Abs(top.Pose.PositionWorld.Z)) < 0.025);
        CHECK(math::Length(top.LinearVelocityWorld) < 1.0e-4);
        CHECK(math::Length(fixture.GetState(light).LinearVelocityWorld) < 1.0e-4);
    }
    SECTION("a stack of twelve cubes")
    {
        constexpr uint32 STACK_HEIGHT = 12;
        SolverFixture fixture(options);
        fixture.CreateFloor();
        const Array<BodyHandle> stack = CreateStack(fixture, STACK_HEIGHT);
        fixture.StepTicks(SETTLE_TICKS);
        const BodyState top = fixture.GetState(stack[STACK_HEIGHT - 1]);
        // Eleven soft interfaces compress the column by about four centimeters.
        CHECK(GetMaxPenetration(fixture.ExportContacts()) < 0.008);
        CHECK(math::Abs(top.Pose.PositionWorld.Y - (CUBE_HALF + 2.0 * CUBE_HALF * (STACK_HEIGHT - 1))) < 0.045);
        CHECK(math::Max(math::Abs(top.Pose.PositionWorld.X), math::Abs(top.Pose.PositionWorld.Z)) < 0.015);
        CHECK(math::Length(top.LinearVelocityWorld) < 0.01);
    }
}

TEST_CASE("Restitution bounces fast impacts and leaves slow ones at rest", "[rigid][solver][restitution]")
{
    constexpr uint32 BALL_MATERIAL = 3;
    constexpr float64 RESTITUTION = 0.5;
    SolverFixture fixture;
    REQUIRE(fixture.World.TrySetSurfaceMaterial(BALL_MATERIAL, { .Friction = 0.0, .Restitution = RESTITUTION }) ==
            Status::Success);
    fixture.CreateFloor();

    SECTION("a ball dropped from two meters rebounds at half its impact speed")
    {
        const BodyHandle ball =
            fixture.Create(MotionType::Dynamic, fixture.Sphere, {0.0, 0.5 + 2.0, 0.0}, {}, BALL_MATERIAL);
        float64 impactSpeed = 0.0;
        float64 reboundSpeed = 0.0;
        for (uint32 tick = 0; tick < 2 * SECOND_TICKS && reboundSpeed == 0.0; ++tick)
        {
            const float64 before = fixture.GetState(ball).LinearVelocityWorld.Y;
            fixture.StepOrFail();
            const float64 after = fixture.GetState(ball).LinearVelocityWorld.Y;
            if (before < 0.0 && after > 0.0)
            {
                impactSpeed = -before;
                reboundSpeed = after;
            }
        }
        REQUIRE(reboundSpeed > 0.0);
        CHECK(fixture.World.GetSolverDiagnostics().RestitutionPointCount == 1);
        // The pre-impact speed was sampled up to one tick early; allow that tick of gravity.
        CHECK(math::Abs(reboundSpeed - RESTITUTION * impactSpeed) < GRAVITY / SECOND_TICKS);
        for (const ContactPointState& point : fixture.ExportContacts())
        {
            CHECK(point.Restitution == RESTITUTION);
        }
    }
    SECTION("an approach slower than the threshold does not bounce")
    {
        const BodyHandle ball =
            fixture.Create(MotionType::Dynamic, fixture.Sphere, {0.0, 0.5 + 0.02, 0.0}, {}, BALL_MATERIAL);
        float64 highest = 0.0;
        for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
        {
            fixture.StepOrFail();
            CHECK(fixture.World.GetSolverDiagnostics().RestitutionPointCount == 0);
            if (tick > SECOND_TICKS / 4)
            {
                highest = math::Max(highest, fixture.GetState(ball).Pose.PositionWorld.Y);
            }
        }
        CHECK(highest < 0.5 + 1.0e-3);
    }
}

TEST_CASE("Coupled inelastic impacts converge before separation in either order", "[rigid][solver][impact]")
{
    const float64 direction = GENERATE(1.0, -1.0);
    const uint32 iterations = GENERATE(DEFAULT_SOLVER_ITERATION_COUNT, MIN_IMPACT_SOLVE_PASSES);
    constexpr float64 SPEED = 2.0;
    constexpr float64 SPEED_TOLERANCE = 0.01 * SPEED;
    SolverFixture fixture({ .Solver = { .IterationCount = iterations, .DefaultMaterial = { .Friction = 0.0 } } });

    // A separate landing has four closing points but only one manifold. It must cost no extra passes.
    fixture.CreateFloor();
    const BodyHandle cube = fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, CUBE_HALF, 0.0});
    REQUIRE(fixture.World.TrySetBodyVelocity(cube, {0.0, -SPEED, 0.0}, {}) == Status::Success);

    // Start touching so we check the impact tick itself. All three fall equally along Y.
    const BodyHandle first = fixture.Create(MotionType::Dynamic, fixture.Sphere, {-direction, 2.0, 0.0});
    const BodyHandle middle = fixture.Create(MotionType::Dynamic, fixture.Sphere, {0.0, 2.0, 0.0});
    const BodyHandle last = fixture.Create(MotionType::Dynamic, fixture.Sphere, {direction, 2.0, 0.0});
    const float64 firstSpeed = direction * SPEED;
    REQUIRE(fixture.World.TrySetBodyVelocity(first, {firstSpeed, 0.0, 0.0}, {}) == Status::Success);
    REQUIRE(fixture.World.TrySetBodyVelocity(last, {-firstSpeed, 0.0, 0.0}, {}) == Status::Success);
    fixture.StepOrFail();

    const SolverDiagnostics& diagnostics = fixture.World.GetSolverDiagnostics();
    CHECK(diagnostics.IslandCount == 2);
    const usize extraPassesPerSubstep = MIN_IMPACT_SOLVE_PASSES - iterations;
    CHECK(diagnostics.ExtraImpactPassCount == extraPassesPerSubstep * DEFAULT_SUBSTEP_COUNT);
    CHECK(diagnostics.RestitutionPointCount == 0);
    CHECK(math::Abs(fixture.GetState(first).LinearVelocityWorld.X) <= SPEED_TOLERANCE);
    CHECK(math::Abs(fixture.GetState(middle).LinearVelocityWorld.X) <= SPEED_TOLERANCE);
    CHECK(math::Abs(fixture.GetState(last).LinearVelocityWorld.X) <= SPEED_TOLERANCE);

    fixture.StepOrFail();
    CHECK(fixture.World.GetSolverDiagnostics().ExtraImpactPassCount == 0);
}

TEST_CASE("Simultaneous elastic impacts are symmetric and keep their energy", "[rigid][solver][restitution]")
{
    // Two balls strike a resting middle one at the same time. A single sequential restitution pass bounces the
    // first contact against a neighbour that has not yet bounced: the outcome follows creation order and loses
    // energy. Repeated passes meet both bounce targets together: the outer balls leave at the approach speed and
    // the middle one stays.
    const uint32 passes = GENERATE(1U, DEFAULT_RESTITUTION_ITERATION_COUNT);
    INFO("restitution passes " << passes);
    constexpr uint32 ELASTIC = 5;
    constexpr float64 SPEED = 2.0;
    SolverFixture fixture({ .Solver = { .RestitutionIterationCount = passes } });
    REQUIRE(fixture.World.TrySetSurfaceMaterial(ELASTIC, { .Friction = 0.0, .Restitution = 1.0 }) == Status::Success);
    // Gravity pulls all three equally; the impact happens along X.
    const BodyHandle left = fixture.Create(MotionType::Dynamic, fixture.Sphere, {-1.5, 5.0, 0.0}, {}, ELASTIC);
    const BodyHandle middle = fixture.Create(MotionType::Dynamic, fixture.Sphere, {0.0, 5.0, 0.0}, {}, ELASTIC);
    const BodyHandle right = fixture.Create(MotionType::Dynamic, fixture.Sphere, {1.5, 5.0, 0.0}, {}, ELASTIC);
    REQUIRE(fixture.World.TrySetBodyVelocity(left, {SPEED, 0.0, 0.0}, {}) == Status::Success);
    REQUIRE(fixture.World.TrySetBodyVelocity(right, {-SPEED, 0.0, 0.0}, {}) == Status::Success);
    fixture.StepTicks(SECOND_TICKS / 2);
    const float64 leftSpeed = fixture.GetState(left).LinearVelocityWorld.X;
    const float64 middleSpeed = fixture.GetState(middle).LinearVelocityWorld.X;
    const float64 rightSpeed = fixture.GetState(right).LinearVelocityWorld.X;
    // Momentum is conserved either way.
    CHECK(math::Abs(leftSpeed + middleSpeed + rightSpeed) < 1.0e-9);
    if (passes == 1)
    {
        CHECK(math::Abs(middleSpeed) > 0.1 * SPEED);
    }
    else
    {
        CHECK(math::Abs(middleSpeed) < 1.0e-3 * SPEED);
        CHECK(math::Abs(leftSpeed + SPEED) < 1.0e-3 * SPEED);
        CHECK(math::Abs(rightSpeed - SPEED) < 1.0e-3 * SPEED);
    }
}

TEST_CASE("Surface materials mix by geometric mean and maximum, with pair overrides", "[rigid][solver][material]")
{
    SolverFixture fixture;
    SurfaceMaterial mixed;
    REQUIRE(fixture.World.TryGetMixedMaterial(7, 9, mixed) == Status::Success);
    CHECK(mixed.Friction == DEFAULT_FRICTION_COEFFICIENT);
    CHECK(mixed.Restitution == 0.0);

    REQUIRE(fixture.World.TrySetSurfaceMaterial(7, { .Friction = 0.9, .Restitution = 0.2 }) == Status::Success);
    REQUIRE(fixture.World.TrySetSurfaceMaterial(9, { .Friction = 0.1, .Restitution = 0.7 }) == Status::Success);
    REQUIRE(fixture.World.TryGetMixedMaterial(7, 9, mixed) == Status::Success);
    CHECK(math::Abs(mixed.Friction - 0.3) < 1.0e-15);
    CHECK(mixed.Restitution == 0.7);
    // A zero-friction surface stays slippery against anything.
    REQUIRE(fixture.World.TrySetSurfaceMaterial(4, { .Friction = 0.0 }) == Status::Success);
    REQUIRE(fixture.World.TryGetMixedMaterial(4, 7, mixed) == Status::Success);
    CHECK(mixed.Friction == 0.0);

    // An override applies in either order and replaces the mixing.
    REQUIRE(fixture.World.TrySetMaterialPairOverride(9, 7, { .Friction = 1.5, .Restitution = 0.0 }) == Status::Success);
    REQUIRE(fixture.World.TryGetMixedMaterial(7, 9, mixed) == Status::Success);
    CHECK(mixed.Friction == 1.5);
    CHECK(mixed.Restitution == 0.0);
    REQUIRE(fixture.World.TryGetMixedMaterial(9, 7, mixed) == Status::Success);
    CHECK(mixed.Friction == 1.5);

    // Replacing an entry needs no new slot; new identifiers fill the table, then fail without changing it.
    REQUIRE(fixture.World.TrySetSurfaceMaterial(7, { .Friction = 0.4 }) == Status::Success);
    for (uint32 material = 10; material < 10 + MATERIAL_CAPACITY - 3; ++material)
    {
        REQUIRE(fixture.World.TrySetSurfaceMaterial(material, {}) == Status::Success);
    }
    CHECK(fixture.World.TrySetSurfaceMaterial(100, {}) == Status::CapacityExceeded);
    CHECK(fixture.World.TrySetSurfaceMaterial(7, { .Friction = 0.5 }) == Status::Success);

    CHECK(fixture.World.TrySetSurfaceMaterial(1, { .Friction = -0.1 }) == Status::OutOfRange);
    CHECK(fixture.World.TrySetSurfaceMaterial(1, { .Friction = MAX_FRICTION_COEFFICIENT * 2.0 }) == Status::OutOfRange);
    CHECK(fixture.World.TrySetSurfaceMaterial(1, { .Restitution = 1.5 }) == Status::OutOfRange);
    CHECK(fixture.World.TrySetSurfaceMaterial(1, { .Friction = std::numeric_limits<float64>::quiet_NaN() }) ==
          Status::NonFiniteInput);
    CHECK(fixture.World.TrySetMaterialPairOverride(1, 2, { .Restitution = -1.0 }) == Status::OutOfRange);
    RigidWorld uninitialized;
    CHECK(uninitialized.TrySetSurfaceMaterial(1, {}) == Status::InvalidPhase);
    CHECK(uninitialized.TryGetMixedMaterial(1, 2, mixed) == Status::InvalidPhase);
}

TEST_CASE("The export reports the current material mix whether or not contacts are solved", "[rigid][solver][material]")
{
    constexpr uint32 GRIPPY = 5;
    constexpr uint32 BOUNCY = 6;
    const bool isSolving = GENERATE(true, false);
    INFO((isSolving == true ? "solving" : "detect only"));
    SolverFixture fixture(
    {
        .MaxSolverRows = isSolving == true ? POINT_CAPACITY * CONTACT_POINT_ROW_COUNT : 0U,
        .MaxIslands = isSolving == true ? BODY_CAPACITY : 0U,
        .Solver = { .Response = isSolving == true ? ContactResponse::Solve : ContactResponse::DetectOnly },
    });
    REQUIRE(fixture.World.TrySetSurfaceMaterial(GRIPPY, { .Friction = 0.9 }) == Status::Success);
    REQUIRE(fixture.World.TrySetSurfaceMaterial(BOUNCY, { .Friction = 0.4, .Restitution = 0.8 }) == Status::Success);
    fixture.Create(MotionType::Static, fixture.FloorBox, {0.0, -0.5, 0.0}, {}, GRIPPY);
    fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, CUBE_HALF, 0.0}, {}, BOUNCY);
    fixture.StepOrFail();
    Array<ContactPointState> points = fixture.ExportContacts();
    REQUIRE(points.IsEmpty() == false);
    for (const ContactPointState& point : points)
    {
        CHECK(math::Abs(point.Friction - math::Sqrt(0.9 * 0.4)) < 1.0e-15);
        CHECK(point.Restitution == 0.8);
    }
    // A pair override set between ticks applies to the next tick's contacts.
    REQUIRE(fixture.World.TrySetMaterialPairOverride(BOUNCY, GRIPPY, { .Friction = 0.2, .Restitution = 0.1 }) ==
            Status::Success);
    fixture.StepOrFail();
    points = fixture.ExportContacts();
    REQUIRE(points.IsEmpty() == false);
    for (const ContactPointState& point : points)
    {
        CHECK(point.Friction == 0.2);
        CHECK(point.Restitution == 0.1);
    }
}

TEST_CASE("Solver settings are validated", "[rigid][solver]")
{
    collision::GeometryStore store;
    REQUIRE(store.TryInitialize({ .MaxShapes = SHAPE_CAPACITY }) == collision::Status::Success);
    const RigidWorldSettings valid
    {
        .MaxBodies = BODY_CAPACITY,
        .MaxColliders = BODY_CAPACITY,
        .MaxPendingCommands = TEST_COMMAND_CAPACITY,
        .MaxContactPairs = PAIR_CAPACITY,
        .MaxContactPoints = POINT_CAPACITY,
        .MaxSolverRows = POINT_CAPACITY * CONTACT_POINT_ROW_COUNT,
        .MaxIslands = BODY_CAPACITY,
    };
    const auto initialize = [&](const RigidWorldSettings& settings) {
        RigidWorld world;
        return world.TryInitialize(store, settings);
    };
    REQUIRE(initialize(valid) == Status::Success);
    RigidWorldSettings settings = valid;
    // Rows and islands are reserved exactly when contacts are solved.
    settings.MaxSolverRows = 0;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings = valid;
    settings.MaxIslands = 0;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings = valid;
    settings.Solver.Response = ContactResponse::DetectOnly;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings.MaxSolverRows = 0;
    settings.MaxIslands = 0;
    CHECK(initialize(settings) == Status::Success);
    settings = valid;
    settings.MaxContactPairs = 0;
    settings.MaxContactPoints = 0;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings = valid;
    settings.Solver.Response = static_cast<ContactResponse>(7);
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings = valid;
    settings.MaxSolverRows = MAX_RIGID_WORLD_SOLVER_ROWS + 1;
    CHECK(initialize(settings) == Status::CapacityExceeded);
    settings = valid;
    settings.MaxSurfaceMaterials = MAX_SURFACE_MATERIALS + 1;
    CHECK(initialize(settings) == Status::CapacityExceeded);
    settings = valid;
    settings.Solver.IterationCount = 0;
    CHECK(initialize(settings) == Status::InvalidArgument);
    settings = valid;
    settings.Solver.RelaxIterationCount = MAX_SOLVER_ITERATION_COUNT + 1;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Solver.ContactHertz = 0.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings.Solver.ContactHertz = std::numeric_limits<float64>::infinity();
    CHECK(initialize(settings) == Status::NonFiniteInput);
    settings = valid;
    settings.Solver.ContactDampingRatio = -1.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Solver.MaxCorrectionSpeedMetersPerSecond = 0.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Solver.AllowedPenetrationMeters = MAX_ALLOWED_PENETRATION_METERS * 2.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Solver.RestitutionThresholdMetersPerSecond = -1.0;
    CHECK(initialize(settings) == Status::OutOfRange);
    settings = valid;
    settings.Solver.DefaultMaterial.Friction = std::numeric_limits<float64>::quiet_NaN();
    CHECK(initialize(settings) == Status::NonFiniteInput);

    SECTION("a stiffness above a quarter of the substep rate is clamped")
    {
        SolverFixture fixture({ .Solver = { .ContactHertz = MAX_CONTACT_HERTZ } });
        fixture.CreateFloor();
        fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, CUBE_HALF, 0.0});
        fixture.StepOrFail();
        const float64 substepRate = DEFAULT_SUBSTEP_COUNT / DEFAULT_TICK_SECONDS;
        CHECK(math::Abs(fixture.World.GetSolverDiagnostics().ContactHertz - 0.25 * substepRate) < 1.0e-9);
    }
}

TEST_CASE("Row and island exhaustion is reported before anything changes", "[rigid][solver][capacity]")
{
    // One cube on the floor needs twelve rows and one island.
    constexpr uint32 ONE_CUBE_ROWS = collision::MAX_CONTACT_PATCH_POINTS * CONTACT_POINT_ROW_COUNT;
    const bool isRowLimit = GENERATE(true, false);
    INFO((isRowLimit == true ? "rows" : "islands"));
    SolverFixture fixture(
    {
        .MaxSolverRows = isRowLimit == true ? ONE_CUBE_ROWS : 2 * ONE_CUBE_ROWS,
        .MaxIslands = isRowLimit == true ? 2U : 1U,
    });
    fixture.CreateFloor();
    const BodyHandle first = fixture.Create(MotionType::Dynamic, fixture.Cube, {-2.0, CUBE_HALF, 0.0});
    fixture.StepTicks(2);
    const BodyHandle second = fixture.Create(MotionType::Dynamic, fixture.Cube, {2.0, CUBE_HALF, 0.0});
    const uint64 tick = fixture.World.GetNextTick();
    // Ten meters per second squared of push against six of static friction.
    constexpr float64 PUSH = 10.0 * CUBE_MASS_KILOGRAMS;
    REQUIRE(fixture.World.TryEnqueueForce(
                { .Key = { .TargetTick = tick }, .Body = first, .ForceInFrame = {PUSH, 0.0, 0.0} }) == Status::Success);
    const BodyState firstBefore = fixture.GetState(first);
    const BodyState secondBefore = fixture.GetState(second);
    const Array<ContactPointState> contactsBefore = fixture.ExportContacts();
    const SolverDiagnostics solverBefore = fixture.World.GetSolverDiagnostics();

    for (uint32 attempt = 0; attempt < 2; ++attempt)
    {
        const StepResult step = fixture.World.Step();
        REQUIRE(step.Result == Status::CapacityExceeded);
        CHECK(step.Phase == WorldPhase::Idle);
        CHECK(step.ExhaustedTable == (isRowLimit == true ? ContactTable::Rows : ContactTable::Islands));
        CHECK(step.RequiredCount == (isRowLimit == true ? 2 * ONE_CUBE_ROWS : 2U));
        CHECK(step.AppliedCommandCount == 0);
        CHECK(fixture.World.GetContactDiagnostics().ExhaustedTable == step.ExhaustedTable);
        // A failed tick matched nothing, so its cache counts are zero.
        CHECK(fixture.World.GetContactDiagnostics().PersistedPointCount == 0);
        CHECK(fixture.World.GetNextTick() == tick);
        CHECK(fixture.World.GetDiagnostics().PendingCommandCount == 1);
        const BodyState firstAfter = fixture.GetState(first);
        const BodyState secondAfter = fixture.GetState(second);
        CHECK(firstAfter.Pose.PositionWorld == firstBefore.Pose.PositionWorld);
        CHECK(firstAfter.LinearVelocityWorld == firstBefore.LinearVelocityWorld);
        CHECK(secondAfter.Pose.PositionWorld == secondBefore.Pose.PositionWorld);
        CHECK(secondAfter.LinearVelocityWorld == secondBefore.LinearVelocityWorld);
        // The last published contacts, impulses included, and the solver diagnostics of the last tick remain.
        const Array<ContactPointState> contactsAfter = fixture.ExportContacts();
        REQUIRE(contactsAfter.GetSize() == contactsBefore.GetSize());
        for (usize index = 0; index < contactsAfter.GetSize(); ++index)
        {
            CHECK(contactsAfter[index].NormalImpulse == contactsBefore[index].NormalImpulse);
            CHECK(contactsAfter[index].CachedNormalImpulse == contactsBefore[index].CachedNormalImpulse);
        }
        CHECK(fixture.World.GetSolverDiagnostics().Tick == solverBefore.Tick);
        CHECK(fixture.World.GetSolverDiagnostics().PointCount == solverBefore.PointCount);
    }
    CHECK((isRowLimit == true ? fixture.World.GetSolverDiagnostics().RowHighWater
                              : fixture.World.GetSolverDiagnostics().IslandHighWater) ==
          (isRowLimit == true ? 2 * ONE_CUBE_ROWS : 2U));

    // Removing the load lets the same tick run with its force applied once.
    REQUIRE(fixture.World.TryDestroyBody(second) == Status::Success);
    const StepResult step = fixture.World.Step();
    REQUIRE(step.Result == Status::Success);
    CHECK(step.Tick == tick);
    CHECK(step.AppliedCommandCount == 1);
    CHECK(fixture.World.GetContactDiagnostics().PersistedPointCount == collision::MAX_CONTACT_PATCH_POINTS);
    // The push beats friction for one tick: the cube moved, slower than an unopposed push would make it.
    const float64 speed = fixture.GetState(first).LinearVelocityWorld.X;
    CHECK(speed > 0.0);
    CHECK(speed < PUSH / CUBE_MASS_KILOGRAMS * DEFAULT_TICK_SECONDS);
}

TEST_CASE("Grow all contact tables once and retry with the same handles and warm cache", "[rigid][solver][capacity]")
{
    constexpr uint32 POINTS = collision::MAX_CONTACT_PATCH_POINTS;
    SolverFixture fixture(
    {
        .MaxContactPairs = 1,
        .MaxContactPoints = POINTS,
        .MaxSolverRows = POINTS * CONTACT_POINT_ROW_COUNT,
        .MaxIslands = 1,
    });
    RigidWorld& world = fixture.World;
    fixture.CreateFloor();
    const BodyHandle first = fixture.Create(MotionType::Dynamic, fixture.Cube, {-2.0, CUBE_HALF, 0.0});
    fixture.StepTicks(2);
    const BodyHandle second = fixture.Create(MotionType::Dynamic, fixture.Cube, {2.0, CUBE_HALF, 0.0});
    const uint64 tick = world.GetNextTick();
    REQUIRE(world.TryEnqueueImpulse(
                { .Key = { .TargetTick = tick }, .Body = second, .LinearImpulseInFrame = {0.0, 1.0, 0.0} }) ==
            Status::Success);
    RigidWorldCheckpoint checkpoint;
    REQUIRE(checkpoint.TryReserve(world) == Status::Success);
    REQUIRE(checkpoint.TryCapture(world) == Status::Success);
    const StepResult failed = world.Step();
    REQUIRE(failed.Result == Status::CapacityExceeded);
    REQUIRE(failed.ExhaustedTable == ContactTable::Pairs);
    const ContactDiagnostics& contacts = world.GetContactDiagnostics();
    REQUIRE(contacts.PairCount == 2);
    REQUIRE(contacts.PointCount == 2 * static_cast<usize>(POINTS));
    const ContactCapacity needed
    {
        .Pairs = contacts.PairCount,
        .Points = contacts.PointCount,
        .Rows = contacts.PointCount * CONTACT_POINT_ROW_COUNT,
        .Islands = 2,
    };
    {
        collision::CollisionReadView view;
        REQUIRE(world.TryAcquireCollisionReadView(view) == Status::Success);
        REQUIRE(world.TryGrowContactCapacity(needed) == Status::InvalidPhase);
    }
    REQUIRE(world.TryGrowContactCapacity({ .Pairs = 2, .Points = MAX_RIGID_WORLD_CONTACT_POINTS + 1 }) ==
            Status::CapacityExceeded);
    REQUIRE(world.GetSettings().MaxContactPairs == 1);
    REQUIRE(world.TryGrowContactCapacity(needed) == Status::Success);
    REQUIRE(world.ComputeStateHash() == checkpoint.GetStateHash());
    REQUIRE(world.GetNextTick() == tick);
    REQUIRE(world.GetDiagnostics().PendingCommandCount == 1);
    const StepResult retry = world.Step();
    REQUIRE(retry.Result == Status::Success);
    CHECK(retry.Tick == tick);
    CHECK(retry.AppliedCommandCount == 1);
    CHECK(contacts.PersistedPointCount == POINTS);
    CHECK(contacts.NewPointCount == POINTS);
    CHECK(fixture.GetState(first).Pose.PositionWorld.X < 0.0);
    CHECK(fixture.GetState(second).Pose.PositionWorld.X > 0.0);
    const uint64 after = world.ComputeStateHash();

    // An older reservation must not overwrite even its collision capture on overflow.
    REQUIRE(checkpoint.TryCapture(world) == Status::CapacityExceeded);
    REQUIRE(checkpoint.TryRestore(world) == Status::Success);
    REQUIRE(world.GetNextTick() == tick);
    REQUIRE(world.Step().Result == Status::Success);
    CHECK(world.ComputeStateHash() == after);
    RigidWorldCheckpoint larger;
    REQUIRE(larger.TryReserve(world) == Status::Success);
    REQUIRE(larger.TryCapture(world) == Status::Success);
    REQUIRE(world.Step().AppliedCommandCount == 0);
    REQUIRE(larger.TryRestore(world) == Status::Success);
    CHECK(world.ComputeStateHash() == after);
}

TEST_CASE("A nonfinite solver result faults the world", "[rigid][solver][fault]")
{
    SolverFixture fixture;
    fixture.CreateFloor();
    const BodyHandle cube = fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, CUBE_HALF, 0.0});
    fixture.StepTicks(2);
    // Corrupt the cache the next tick warm starts from: the only way to make validated inputs produce NaN.
    RigidWorldSolver::InjectCachedNormalImpulse(fixture.World, std::numeric_limits<float64>::infinity());
    const StepResult step = fixture.World.Step();
    CHECK(step.Result == Status::Faulted);
    CHECK(step.Phase == WorldPhase::Faulted);
    CHECK(step.Fault == FaultReason::NonFiniteState);
    CHECK(step.FaultBody == cube);
    CHECK(fixture.World.Step().Result == Status::Faulted);
    CHECK(fixture.World.TryGrowContactCapacity({}) == Status::Faulted);
    CHECK(fixture.World.TrySetSurfaceMaterial(1, {}) == Status::Faulted);
}

TEST_CASE("Same-build replay produces identical tick hashes, with or without the private trace",
          "[rigid][solver][replay]")
{
    const auto run = [](internal::SolverTrace* traceOrNull, Array<uint64>& outHashes) {
        SolverFixture fixture;
        RigidWorldSolver::SetTrace(fixture.World, traceOrNull);
        fixture.CreateFloor();
        const Array<BodyHandle> stack = CreateStack(fixture, 4);
        fixture.Create(MotionType::Dynamic, fixture.Sphere, {2.0, 3.0, 0.3});
        fixture.Create(MotionType::Dynamic, fixture.Cube, {-2.0, 2.0, 0.0}, MakeAxisAngle({1.0, 1.0, 0.0}, 0.7));
        constexpr uint32 TICK_COUNT = 2 * SECOND_TICKS;
        for (uint32 tick = 0; tick < TICK_COUNT; ++tick)
        {
            if (tick % 20 == 0)
            {
                REQUIRE(fixture.World.TryEnqueueImpulse(
                {
                    .Key = { .TargetTick = tick },
                    .Body = stack[3],
                    .LinearImpulseInFrame = {300.0, 0.0, 100.0},
                }) == Status::Success);
            }
            fixture.StepOrFail();
            outHashes.Add(HashTick(fixture));
        }
        RigidWorldSolver::SetTrace(fixture.World, nullptr);
    };
    Array<uint64> first;
    Array<uint64> second;
    Array<uint64> traced;
    run(nullptr, first);
    run(nullptr, second);
    StaticArray<internal::SolverTraceManifold, POINT_CAPACITY> manifolds{};
    StaticArray<internal::SolverTraceIsland, BODY_CAPACITY> islands{};
    StaticArray<internal::SolverTraceRow, TRACE_ROW_CAPACITY> rows{};
    internal::SolverTrace trace
    {
        .ManifoldBuffer = BorrowedView<internal::SolverTraceManifold>(manifolds.GetData(), manifolds.GetSize()),
        .IslandBuffer = BorrowedView<internal::SolverTraceIsland>(islands.GetData(), islands.GetSize()),
        .RowBuffer = BorrowedView<internal::SolverTraceRow>(rows.GetData(), rows.GetSize()),
        .SampledSubstep = 1,
        .SampledPhase = internal::SolverPhase::Solve,
    };
    run(&trace, traced);
    REQUIRE(first.GetSize() == second.GetSize());
    REQUIRE(first.GetSize() == traced.GetSize());
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        INFO("tick " << index);
        REQUIRE(first[index] == second[index]);
        REQUIRE(first[index] == traced[index]);
    }
    CHECK(trace.HasSampled == true);
    CHECK(trace.IsComplete == true);
}

TEST_CASE("The private trace records serial order, islands and row bounds", "[rigid][solver][trace]")
{
    SolverFixture fixture;
    REQUIRE(fixture.World.TrySetMaterialPairOverride(INCLINE_MATERIAL,
                                                     SLAB_MATERIAL,
                                                     {
                                                         .Friction = INCLINE_FRICTION,
                                                     }) == Status::Success);
    // A sliding slab on a steep incline, and apart from it a two-cube stack on a floor: two islands.
    const float64 angle = math::Atan2(INCLINE_FRICTION, 1.0) + 10.0 * DEGREE;
    const BodyHandle slab = CreateInclineWithSlab(fixture, angle);
    fixture.Create(MotionType::Static, fixture.FloorBox, {0.0, -30.5, 0.0});
    fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, -30.0 + CUBE_HALF, 0.0});
    fixture.Create(MotionType::Dynamic, fixture.Cube, {0.0, -30.0 + 3.0 * CUBE_HALF + 0.001, 0.0});
    fixture.StepTicks(SECOND_TICKS / 2);

    StaticArray<internal::SolverTraceManifold, 8> manifolds{};
    StaticArray<internal::SolverTraceIsland, 8> islands{};
    StaticArray<internal::SolverTraceRow, 64> rows{};
    internal::SolverTrace trace
    {
        .ManifoldBuffer = BorrowedView<internal::SolverTraceManifold>(manifolds.GetData(), manifolds.GetSize()),
        .IslandBuffer = BorrowedView<internal::SolverTraceIsland>(islands.GetData(), islands.GetSize()),
        .RowBuffer = BorrowedView<internal::SolverTraceRow>(rows.GetData(), rows.GetSize()),
        .SampledSubstep = DEFAULT_SUBSTEP_COUNT - 1,
        .SampledPhase = internal::SolverPhase::Relax,
    };
    RigidWorldSolver::SetTrace(fixture.World, &trace);
    fixture.StepOrFail();
    RigidWorldSolver::SetTrace(fixture.World, nullptr);

    REQUIRE(trace.IsComplete == true);
    CHECK(trace.Tick == fixture.World.GetNextTick() - 1);
    CHECK(trace.SubstepSeconds == DEFAULT_TICK_SECONDS / DEFAULT_SUBSTEP_COUNT);
    // The slab's island comes first: its body has the lower slot.
    REQUIRE(trace.IslandCount == 2);
    REQUIRE(trace.ManifoldCount == 3);
    CHECK(trace.IslandBuffer[0].BodyCount == 1);
    CHECK(trace.IslandBuffer[0].ManifoldCount == 1);
    CHECK(trace.IslandBuffer[1].BodyCount == 2);
    CHECK(trace.IslandBuffer[1].FirstManifold == 1);
    CHECK(trace.IslandBuffer[1].ManifoldCount == 2);
    CHECK(trace.ManifoldBuffer[0].Island == 0);
    CHECK((trace.ManifoldBuffer[0].FirstBody == slab.Slot || trace.ManifoldBuffer[0].SecondBody == slab.Slot));
    CHECK((trace.ManifoldBuffer[0].DoesWriteFirst == true) != (trace.ManifoldBuffer[0].DoesWriteSecond == true));
    for (uint32 index = 1; index < 3; ++index)
    {
        CHECK(trace.ManifoldBuffer[index].Island == 1);
    }
    // The stack's cube-on-cube manifold writes both endpoints.
    const bool isBothWritten =
        (trace.ManifoldBuffer[1].DoesWriteFirst == true && trace.ManifoldBuffer[1].DoesWriteSecond == true) ||
        (trace.ManifoldBuffer[2].DoesWriteFirst == true && trace.ManifoldBuffer[2].DoesWriteSecond == true);
    CHECK(isBothWritten == true);

    // Rows: three per point, normal first. The sliding slab's friction rows sit on their bound and ask for no
    // further correction: they are feasibly saturated.
    REQUIRE(trace.RowCount == 3 * PATCH_ROW_COUNT);
    REQUIRE(trace.RowWrittenCount == trace.RowCount);
    for (uint32 index = 0; index < collision::MAX_CONTACT_PATCH_POINTS * CONTACT_POINT_ROW_COUNT; ++index)
    {
        const internal::SolverTraceRow& row = trace.RowBuffer[index];
        CHECK(row.Manifold == 0);
        CHECK(row.Point == index / CONTACT_POINT_ROW_COUNT);
        if (index % CONTACT_POINT_ROW_COUNT == 0)
        {
            CHECK(row.Kind == internal::SolverRowKind::Normal);
            CHECK(row.Bound == internal::SolverRowBound::Interior);
        }
        else
        {
            CHECK(row.Kind == internal::SolverRowKind::Friction);
            CHECK(row.Bound == internal::SolverRowBound::Friction);
        }
    }

    SECTION("a short buffer reports an incomplete trace")
    {
        internal::SolverTrace shortTrace
        {
            .ManifoldBuffer = BorrowedView<internal::SolverTraceManifold>(manifolds.GetData(), 1),
            .IslandBuffer = BorrowedView<internal::SolverTraceIsland>(islands.GetData(), islands.GetSize()),
            .RowBuffer = BorrowedView<internal::SolverTraceRow>(rows.GetData(), 5),
        };
        RigidWorldSolver::SetTrace(fixture.World, &shortTrace);
        fixture.StepOrFail();
        RigidWorldSolver::SetTrace(fixture.World, nullptr);
        CHECK(shortTrace.IsComplete == false);
        CHECK(shortTrace.ManifoldWrittenCount == 1);
        CHECK(shortTrace.ManifoldCount == 3);
        CHECK(shortTrace.RowWrittenCount == 5);
    }
}

TEST_CASE("Contact export identifies the same contacts in the same order under replay", "[rigid][solver][export]")
{
    const auto run = [](Array<ContactPointState>& outPoints) {
        SolverFixture fixture;
        fixture.CreateFloor();
        CreateStack(fixture, 3);
        fixture.StepTicks(SECOND_TICKS);
        outPoints = fixture.ExportContacts();
    };
    Array<ContactPointState> first;
    Array<ContactPointState> second;
    run(first);
    run(second);
    REQUIRE(first.GetSize() == static_cast<usize>(3) * collision::MAX_CONTACT_PATCH_POINTS);
    REQUIRE(first.GetSize() == second.GetSize());
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        // Handles carry each world's owner token; their slots and generations are the replayed identity.
        CHECK(first[index].FirstCollider.Slot == second[index].FirstCollider.Slot);
        CHECK(first[index].FirstCollider.Generation == second[index].FirstCollider.Generation);
        CHECK(first[index].SecondCollider.Slot == second[index].SecondCollider.Slot);
        CHECK(first[index].SecondCollider.Generation == second[index].SecondCollider.Generation);
        CHECK(first[index].FirstFeature == second[index].FirstFeature);
        CHECK(first[index].SecondFeature == second[index].SecondFeature);
        CHECK(first[index].PatchIndex == second[index].PatchIndex);
        CHECK(first[index].NormalImpulse == second[index].NormalImpulse);
        CHECK(first[index].TangentImpulseWorld == second[index].TangentImpulseWorld);
    }
}
