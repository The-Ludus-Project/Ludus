// Analytic qualification fixtures of PhysicsRigid, run headlessly through the installed SDK (physics gate P2.5).
//
// Every fixture builds its scene through public headers only, steps it at declared settings, compares the solver's
// completed-tick contact export with an independent analytic answer, and prints one evidence line:
//
//   rigid-qualification <fixture> <settings> <measurements> result=pass|FAIL [FAILED:<check> ...]
//
// Tolerances are declared next to each fixture, before any comparison. The evidence lines are recorded on issue
// #1193; docs/architecture/physics-rigid.md summarizes them.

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
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <bit>
#include <iomanip>
#include <iostream>

namespace
{
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
namespace math = ludus::foundation::math;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using math::Quaternion;
using math::Vector3d;

constexpr float64 GRAVITY = rigid::STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED;
constexpr float64 TICK = rigid::DEFAULT_TICK_SECONDS;
constexpr uint32 SECOND_TICKS = 60;
constexpr float64 DEGREE = math::kPi / 180.0;
constexpr uint32 DOUBLE_SUBSTEPS = 2 * rigid::DEFAULT_SUBSTEP_COUNT;
constexpr uint32 SCENE_SHAPES = 32;
constexpr uint32 SCENE_BODIES = 32;
constexpr uint32 SCENE_COMMANDS = 64;
constexpr uint32 SCENE_PAIRS = 128;
constexpr uint32 SCENE_POINTS = 512;
constexpr uint32 SCENE_MATERIALS = 8;
constexpr uint32 EVIDENCE_PRECISION = 7;

/// One evidence line. Checks name their declared tolerance; a failed check is printed on the line.
class Evidence final
{
public:
    explicit Evidence(const char* fixture) noexcept
    {
        std::cout << "rigid-qualification " << fixture << std::setprecision(EVIDENCE_PRECISION);
    }

    Evidence& Set(const char* key, float64 value) noexcept
    {
        std::cout << ' ' << key << '=' << value;
        return *this;
    }

    Evidence& Set(const char* key, const char* text) noexcept
    {
        std::cout << ' ' << key << '=' << text;
        return *this;
    }

    Evidence& Require(const char* check, bool isMet) noexcept
    {
        if (isMet == false)
        {
            mIsPassing = false;
            std::cout << " FAILED:" << check;
        }
        return *this;
    }

    /// A check that a tracked solver defect still fails: reported, not failing the fixture. Once the check is met
    /// the line says so, and the defect's issue can close with this evidence.
    Evidence& RequireTracked(const char* check, bool isMet, const char* issue) noexcept
    {
        std::cout << (isMet == true ? " NOW-PASSES:" : " KNOWN:") << check << ':' << issue;
        return *this;
    }

    [[nodiscard]] bool Finish() noexcept
    {
        std::cout << " result=" << (mIsPassing == true ? "pass" : "FAIL") << '\n';
        return mIsPassing;
    }

private:
    bool mIsPassing = true;
};

Quaternion MakeAxisAngle(Vector3d axis, float64 angle) noexcept
{
    const float64 sine = math::Sin(0.5 * angle) / math::Length(axis);
    return {static_cast<float32>(axis.X * sine),
            static_cast<float32>(axis.Y * sine),
            static_cast<float32>(axis.Z * sine),
            static_cast<float32>(math::Cos(0.5 * angle))};
}

/// Apply `second`, then `first`, renormalized.
Quaternion Compose(Quaternion first, Quaternion second) noexcept
{
    Quaternion composed{};
    const math::MathStatus status = math::TryNormalize(first * second, composed);
    return status == math::MathStatus::Success ? composed : Quaternion{};
}

Vector3d RotateVector(Quaternion rotation, Vector3d value) noexcept
{
    const Vector3d axis{static_cast<float64>(rotation.X),
                        static_cast<float64>(rotation.Y),
                        static_cast<float64>(rotation.Z)};
    const Vector3d twiceCross = math::Cross(axis, value) * 2.0;
    return value + twiceCross * static_cast<float64>(rotation.W) + math::Cross(axis, twiceCross);
}

float64 GetRelativeError(float64 measured, float64 expected) noexcept
{
    return math::Abs(measured - expected) / math::Abs(expected);
}

struct SceneSettings final
{
    uint32 SubstepCount = rigid::DEFAULT_SUBSTEP_COUNT;
    Vector3d GravityWorld{0.0, -GRAVITY, 0.0};
    rigid::ContactSolverSettings Solver{};
};

struct BodyRequest final
{
    rigid::MotionType Motion = rigid::MotionType::Dynamic;
    collision::ShapeHandle Shape{};
    collision::RigidPose Pose{};
    Vector3d LinearVelocityWorld{};
    Vector3d AngularVelocityWorld{};
    float64 DensityKilogramsPerCubicMeter = rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    uint32 Material = 0;
    rigid::BodyLocalPose ColliderPose{};
};

/// A store and a solving world, with every failure remembered rather than reported at each call.
class Scene final
{
public:
    collision::GeometryStore Store;
    rigid::RigidWorld World;

    [[nodiscard]] bool Initialize(const SceneSettings& settings) noexcept
    {
        mIsHealthy = Store.TryInitialize({ .MaxShapes = SCENE_SHAPES }) == collision::Status::Success &&
                     World.TryInitialize(Store,
                                         {
                                             .MaxBodies = SCENE_BODIES,
                                             .MaxColliders = SCENE_BODIES,
                                             .MaxPendingCommands = SCENE_COMMANDS,
                                             .SubstepCount = settings.SubstepCount,
                                             .GravityWorld = settings.GravityWorld,
                                             .MaxContactPairs = SCENE_PAIRS,
                                             .MaxContactPoints = SCENE_POINTS,
                                             .MaxSolverRows = SCENE_POINTS * rigid::CONTACT_POINT_ROW_COUNT,
                                             .MaxIslands = SCENE_BODIES,
                                             .MaxSurfaceMaterials = SCENE_MATERIALS,
                                             .MaxMaterialPairOverrides = SCENE_MATERIALS,
                                             .Solver = settings.Solver,
                                         }) == rigid::Status::Success &&
                     mPoints.TryResize(SCENE_POINTS) == true;
        return mIsHealthy;
    }

    [[nodiscard]] bool IsHealthy() const noexcept
    {
        return mIsHealthy;
    }

    collision::ShapeHandle AddShape(const collision::ConvexShape& shape) noexcept
    {
        collision::ShapeHandle handle;
        mIsHealthy = mIsHealthy == true && Store.TryAddPrimitive(shape, handle) == collision::Status::Success;
        return handle;
    }

    void SetMaterial(uint32 material, const rigid::SurfaceMaterial& surface) noexcept
    {
        mIsHealthy = mIsHealthy == true && World.TrySetSurfaceMaterial(material, surface) == rigid::Status::Success;
    }

    rigid::BodyHandle Add(const BodyRequest& request) noexcept
    {
        const rigid::BodyColliderDescription collider
        {
            .Shape = request.Shape,
            .Pose = request.ColliderPose,
            .DensityKilogramsPerCubicMeter = request.DensityKilogramsPerCubicMeter,
            .Material = request.Material,
        };
        rigid::BodyHandle body;
        mIsHealthy =
            mIsHealthy == true && World.TryCreateBody(
                                      {
                                          .Motion = request.Motion,
                                          .Pose = request.Pose,
                                          .LinearVelocityWorld = request.LinearVelocityWorld,
                                          .AngularVelocityWorld = request.AngularVelocityWorld,
                                          .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&collider, 1),
                                      },
                                      body) == rigid::Status::Success;
        return body;
    }

    /// Hold a force (and torque) on a body for the next tick.
    void
    Push(rigid::BodyHandle body, Vector3d force, Vector3d torque = {}, const Vector3d* pointOrNull = nullptr) noexcept
    {
        mIsHealthy =
            mIsHealthy == true && World.TryEnqueueForce(
            {
                .Key = { .TargetTick = World.GetNextTick(), .Sequence = mSequence++ },
                .Body = body,
                .ForceInFrame = force,
                .TorqueInFrame = torque,
                .HasApplicationPoint = pointOrNull != nullptr,
                .ApplicationPointInFrame = pointOrNull != nullptr ? *pointOrNull : Vector3d{},
            }) == rigid::Status::Success;
    }

    void Step() noexcept
    {
        mIsHealthy = mIsHealthy == true && World.Step().Result == rigid::Status::Success;
        mPointCount = 0;
        rigid::ContactExportResult exported;
        mIsHealthy =
            mIsHealthy == true &&
            World.TryExportContacts(BorrowedView<rigid::ContactPointState>(mPoints.GetData(), mPoints.GetSize()),
                                    exported) == rigid::Status::Success &&
            exported.IsComplete == true;
        mPointCount = exported.WrittenCount;
    }

    void StepTicks(uint32 tickCount) noexcept
    {
        for (uint32 tick = 0; tick < tickCount; ++tick)
        {
            Step();
        }
    }

    [[nodiscard]] rigid::BodyState GetState(rigid::BodyHandle body) noexcept
    {
        rigid::BodyState state;
        mIsHealthy = mIsHealthy == true && World.TryGetBodyState(body, state) == rigid::Status::Success;
        return state;
    }

    [[nodiscard]] BorrowedView<const rigid::ContactPointState> GetContacts() const noexcept
    {
        return {mPoints.GetData(), mPointCount};
    }

    /// Net normal impulse of the last tick between two bodies, newton seconds.
    [[nodiscard]] float64 GetNormalImpulse(rigid::BodyHandle first, rigid::BodyHandle second) const noexcept
    {
        float64 total = 0.0;
        for (const rigid::ContactPointState& point : GetContacts())
        {
            if ((point.FirstBody == first && point.SecondBody == second) ||
                (point.FirstBody == second && point.SecondBody == first))
            {
                total += point.NormalImpulse;
            }
        }
        return total;
    }

    /// Net impulse, normal and friction, the last tick applied to `body` through its contacts, newton seconds.
    [[nodiscard]] Vector3d GetContactImpulseOn(rigid::BodyHandle body) const noexcept
    {
        Vector3d total{};
        for (const rigid::ContactPointState& point : GetContacts())
        {
            const Vector3d impulse = point.NormalWorld * point.NormalImpulse + point.TangentImpulseWorld;
            if (point.SecondBody == body)
            {
                total = total + impulse;
            }
            else if (point.FirstBody == body)
            {
                total = total - impulse;
            }
        }
        return total;
    }

    /// Net moment about `center` of the impulses the last tick applied to `body`, newton meter seconds.
    [[nodiscard]] Vector3d GetContactMomentOn(rigid::BodyHandle body, Vector3d center) const noexcept
    {
        Vector3d total{};
        for (const rigid::ContactPointState& point : GetContacts())
        {
            const Vector3d impulse = point.NormalWorld * point.NormalImpulse + point.TangentImpulseWorld;
            const Vector3d lever = point.PositionWorld - center;
            if (point.SecondBody == body)
            {
                total = total + math::Cross(lever, impulse);
            }
            else if (point.FirstBody == body)
            {
                total = total - math::Cross(lever, impulse);
            }
        }
        return total;
    }

    [[nodiscard]] float64 GetMaxPenetration() const noexcept
    {
        float64 deepest = 0.0;
        for (const rigid::ContactPointState& point : GetContacts())
        {
            deepest = math::Max(deepest, -point.SeparationMeters);
        }
        return deepest;
    }

    [[nodiscard]] bool AreNormalImpulsesCompressive() const noexcept
    {
        bool isCompressive = true;
        for (const rigid::ContactPointState& point : GetContacts())
        {
            isCompressive = isCompressive == true && point.NormalImpulse >= 0.0;
        }
        return isCompressive;
    }

    /// Whether every point's friction impulse lies within its Coulomb bound, to rounding.
    [[nodiscard]] bool AreFrictionImpulsesBounded() const noexcept
    {
        constexpr float64 ROUNDING = 1.0e-9;
        bool isBounded = true;
        for (const rigid::ContactPointState& point : GetContacts())
        {
            isBounded = isBounded == true && math::Length(point.TangentImpulseWorld) <=
                                                 point.Friction * point.NormalImpulse * (1.0 + ROUNDING) + ROUNDING;
        }
        return isBounded;
    }

private:
    Array<rigid::ContactPointState> mPoints;
    usize mPointCount = 0;
    uint32 mSequence = 0;
    bool mIsHealthy = false;
};

constexpr uint32 FRICTIONLESS = 1;
constexpr uint32 BOUNCY = 2;
constexpr uint32 GRIPPY = 3;
constexpr uint32 SLIPPERY = 4;
constexpr float64 CUBE_HALF = 0.5;

// --- Support load at each interface of a resting stack -------------------------------------------------------
//
// Thanks to David Baraff, "Analytical Methods for Dynamic Simulation of Non-Penetrating Rigid Bodies", SIGGRAPH '89,
// pages 223-232, sections 5.1-5.2, https://www.cs.cmu.edu/~baraff/papers/sig89.pdf, for the conditions on resting
// contact reactions and their separation. Statics is the independent check: each interface carries the weight of
// everything above it, compressively, until the body above leaves.
bool RunStackSupportLoad(uint32 substepCount) noexcept
{
    /// Declared tolerances: mean interface load within 0.5% of the weight above; the lifted interface carries
    /// nothing at all.
    constexpr float64 LOAD_TOLERANCE = 0.005;
    constexpr uint32 SETTLE_TICKS = 3 * SECOND_TICKS;
    constexpr uint32 MEASURE_TICKS = SECOND_TICKS;
    constexpr uint32 LIFT_SETTLE_TICKS = SECOND_TICKS;
    constexpr StaticArray<float64, 3> MASSES{4000.0, 2000.0, 1000.0};
    Evidence evidence("stack-support-load");
    evidence.Set("substeps", static_cast<float64>(substepCount));
    Scene scene;
    if (scene.Initialize({ .SubstepCount = substepCount }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(FRICTIONLESS, { .Friction = 0.0 });
    const rigid::BodyHandle floor = scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({5.0, 0.5, 5.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
        .Material = FRICTIONLESS,
    });
    const collision::ShapeHandle cube = scene.AddShape(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}));
    StaticArray<rigid::BodyHandle, 3> boxes{};
    for (usize index = 0; index < boxes.GetSize(); ++index)
    {
        boxes[index] = scene.Add(
        {
            .Shape = cube,
            .Pose = { .PositionWorld = {0.0, CUBE_HALF + static_cast<float64>(index) * 1.001, 0.0} },
            .DensityKilogramsPerCubicMeter = MASSES[index],
            .Material = FRICTIONLESS,
        });
    }
    scene.StepTicks(SETTLE_TICKS);

    // Mean load over a second: impulses summed over every point and substep of each tick, divided by the time.
    const auto measure = [&](StaticArray<float64, 3>& outLoads, float64& outPenetration, bool& outIsCompressive) {
        outLoads = {};
        outPenetration = 0.0;
        outIsCompressive = true;
        for (uint32 tick = 0; tick < MEASURE_TICKS; ++tick)
        {
            scene.Step();
            outLoads[0] += scene.GetNormalImpulse(floor, boxes[0]);
            outLoads[1] += scene.GetNormalImpulse(boxes[0], boxes[1]);
            outLoads[2] += scene.GetNormalImpulse(boxes[1], boxes[2]);
            outPenetration = math::Max(outPenetration, scene.GetMaxPenetration());
            outIsCompressive = outIsCompressive == true && scene.AreNormalImpulsesCompressive() == true;
        }
        for (float64& load : outLoads)
        {
            load /= static_cast<float64>(MEASURE_TICKS) * TICK;
        }
    };
    StaticArray<float64, 3> loads{};
    float64 penetration = 0.0;
    bool isCompressive = true;
    measure(loads, penetration, isCompressive);
    const StaticArray<float64, 3> expected{GRAVITY * (MASSES[0] + MASSES[1] + MASSES[2]),
                                           GRAVITY * (MASSES[1] + MASSES[2]),
                                           GRAVITY * MASSES[2]};
    float64 worstResidual = 0.0;
    for (usize index = 0; index < loads.GetSize(); ++index)
    {
        worstResidual = math::Max(worstResidual, GetRelativeError(loads[index], expected[index]));
    }
    const rigid::BodyState top = scene.GetState(boxes[2]);
    const float64 drift = math::Max(math::Abs(top.Pose.PositionWorld.X), math::Abs(top.Pose.PositionWorld.Z));
    evidence.Set("floor_load_n", loads[0])
        .Set("middle_load_n", loads[1])
        .Set("top_load_n", loads[2])
        .Set("worst_load_residual", worstResidual)
        .Set("max_penetration_m", penetration)
        .Set("top_lateral_drift_m", drift)
        .Require("load_residual<=0.5%", worstResidual <= LOAD_TOLERANCE)
        .Require("compressive", isCompressive);

    // Lift the top box clear with twice its weight, let the rest settle, and measure again.
    const Vector3d lift{0.0, 2.0 * MASSES[2] * GRAVITY, 0.0};
    for (uint32 tick = 0; tick < LIFT_SETTLE_TICKS; ++tick)
    {
        scene.Push(boxes[2], lift);
        scene.Step();
    }
    StaticArray<float64, 3> lifted{};
    bool isLiftedCompressive = true;
    {
        lifted = {};
        for (uint32 tick = 0; tick < MEASURE_TICKS; ++tick)
        {
            scene.Push(boxes[2], lift);
            scene.Step();
            lifted[0] += scene.GetNormalImpulse(floor, boxes[0]);
            lifted[1] += scene.GetNormalImpulse(boxes[0], boxes[1]);
            lifted[2] += scene.GetNormalImpulse(boxes[1], boxes[2]);
            isLiftedCompressive = isLiftedCompressive == true && scene.AreNormalImpulsesCompressive() == true;
        }
        for (float64& load : lifted)
        {
            load /= static_cast<float64>(MEASURE_TICKS) * TICK;
        }
    }
    const float64 liftedResidual = math::Max(GetRelativeError(lifted[0], GRAVITY * (MASSES[0] + MASSES[1])),
                                             GetRelativeError(lifted[1], GRAVITY * MASSES[1]));
    evidence.Set("lifted_floor_load_n", lifted[0])
        .Set("lifted_middle_load_n", lifted[1])
        .Set("lifted_top_load_n", lifted[2])
        .Set("lifted_residual", liftedResidual)
        .Require("lifted_residual<=0.5%", liftedResidual <= LOAD_TOLERANCE)
        .Require("lifted_top_carries_nothing", lifted[2] == 0.0)
        .Require("lifted_compressive", isLiftedCompressive)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Cached curved contacts through motion and separation ----------------------------------------------------
//
// Thanks to David Baraff, "Curved Surfaces and Coherence for Non-Penetrating Rigid Body Simulation", SIGGRAPH '90,
// pages 19-28, https://www.cs.cmu.edu/~baraff/papers/sig90.pdf, for treating a resting curved contact as one that
// persists through coherent motion, and as a new contact once the geometry separates.
bool RunCurvedContactCoherence() noexcept
{
    /// Declared tolerances: mean normal force within 0.5% of the weight; tangential speed of a frictionless slide
    /// unchanged to 1e-9 m/s; normal within 1e-9 of vertical; free fall in the gap exact to 1e-12 m/s per tick.
    constexpr float64 RADIUS = 0.5;
    constexpr float64 SPEED = 2.0;
    constexpr float64 LIFT = 0.5;
    constexpr uint32 MEASURE_TICKS = SECOND_TICKS;
    Evidence evidence("curved-contact-coherence");
    Scene scene;
    if (scene.Initialize({}) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(FRICTIONLESS, { .Friction = 0.0 });
    const rigid::BodyHandle floor = scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({50.0, 0.5, 50.0})),
        .Pose = { .PositionWorld = {-20.0, -0.5, 0.0} },
        .Material = FRICTIONLESS,
    });
    const rigid::BodyHandle ball = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeSphereShape(RADIUS)),
        .Pose = { .PositionWorld = {0.0, RADIUS, 0.0} },
        .LinearVelocityWorld = {SPEED, 0.0, 0.0},
        .Material = FRICTIONLESS,
    });
    const float64 mass =
        4.0 / 3.0 * math::kPi * RADIUS * RADIUS * RADIUS * rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    scene.StepTicks(SECOND_TICKS / 2);
    float64 normalImpulse = 0.0;
    float64 worstSpeedError = 0.0;
    float64 worstNormalError = 0.0;
    float64 penetration = 0.0;
    bool isIdentityStable = true;
    uint32 previousPersisted = 0;
    rigid::ContactPointState first{};
    for (uint32 tick = 0; tick < MEASURE_TICKS; ++tick)
    {
        scene.Step();
        const BorrowedView<const rigid::ContactPointState> points = scene.GetContacts();
        isIdentityStable = isIdentityStable == true && points.GetSize() == 1;
        if (points.GetSize() != 1)
        {
            continue;
        }
        const rigid::ContactPointState& point = points[0];
        if (tick == 0)
        {
            first = point;
        }
        else
        {
            isIdentityStable = isIdentityStable == true && point.FirstFeature == first.FirstFeature &&
                               point.SecondFeature == first.SecondFeature &&
                               point.PersistedTickCount == previousPersisted + 1;
        }
        previousPersisted = point.PersistedTickCount;
        normalImpulse += point.NormalImpulse;
        penetration = math::Max(penetration, -point.SeparationMeters);
        worstNormalError = math::Max(worstNormalError, 1.0 - math::Abs(point.NormalWorld.Y));
        worstSpeedError = math::Max(worstSpeedError, math::Abs(scene.GetState(ball).LinearVelocityWorld.X - SPEED));
    }
    const float64 meanForce = normalImpulse / (static_cast<float64>(MEASURE_TICKS) * TICK);
    const float64 forceResidual = GetRelativeError(meanForce, mass * GRAVITY);
    const rigid::BodyState rolling = scene.GetState(ball);
    evidence.Set("center_height_m", rolling.Pose.PositionWorld.Y)
        .Set("penetration_m", penetration)
        .Set("tangential_speed_error", worstSpeedError)
        .Set("normal_force_residual", forceResidual)
        .Set("persisted_ticks", static_cast<float64>(previousPersisted))
        .Require("normal_force<=0.5%", forceResidual <= 0.005)
        .Require("tangential_speed", worstSpeedError <= 1.0e-9)
        .Require("normal_vertical", worstNormalError <= 1.0e-9)
        .Require("identity_reused", isIdentityStable);

    // Teleport the ball clear of the floor and let it fall back: no impulse in the gap, no cache on return.
    const collision::RigidPose raised
    {
        .PositionWorld = rolling.Pose.PositionWorld + Vector3d{0.0, LIFT, 0.0},
        .OrientationWorld = rolling.Pose.OrientationWorld,
    };
    const bool isTeleported = scene.World.TryTeleportBody(ball, raised) == rigid::Status::Success;
    float64 previousVertical = scene.GetState(ball).LinearVelocityWorld.Y;
    float64 worstFreeFallError = 0.0;
    bool isGapClean = true;
    bool isReturnFresh = false;
    bool hasReturned = false;
    usize retiredOnSeparation = 0;
    for (uint32 tick = 0; tick < SECOND_TICKS && hasReturned == false; ++tick)
    {
        scene.Step();
        if (tick == 0)
        {
            retiredOnSeparation =
                scene.World.GetContactDiagnostics().GetRetiredPointCount(rigid::ContactRetirement::Separated);
        }
        const float64 vertical = scene.GetState(ball).LinearVelocityWorld.Y;
        if (scene.GetContacts().IsEmpty() == true)
        {
            isGapClean = isGapClean == true && scene.GetNormalImpulse(floor, ball) == 0.0;
            worstFreeFallError =
                math::Max(worstFreeFallError, math::Abs((vertical - previousVertical) + GRAVITY * TICK));
        }
        else
        {
            hasReturned = true;
            const rigid::ContactPointState& point = scene.GetContacts()[0];
            isReturnFresh =
                point.PersistedTickCount == 0 && scene.World.GetSolverDiagnostics().WarmStartedPointCount == 0;
        }
        previousVertical = vertical;
    }
    evidence.Set("free_fall_error", worstFreeFallError)
        .Set("retired_on_separation", static_cast<float64>(retiredOnSeparation))
        .Require("teleported", isTeleported)
        .Require("no_impulse_in_gap", isGapClean)
        .Require("free_fall_exact", worstFreeFallError <= 1.0e-12)
        .Require("cache_retired", retiredOnSeparation == 1)
        .Require("returned", hasReturned)
        .Require("return_not_warm_started", isReturnFresh)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Sticking and sliding across the friction threshold ------------------------------------------------------
//
// Thanks to David Baraff, "Coping with Friction for Non-Penetrating Rigid Body Simulation", SIGGRAPH '91, pages
// 31-41, https://graphics.stanford.edu/courses/cs448-01-spring/papers/baraff.pdf, for the Coulomb sticking and
// sliding conditions; the incline's limit tan(theta) = mu is their simplest case.
struct InclineCase final
{
    float64 Angle = 0.0;           ///< Slope, radians.
    float64 Yaw = 0.0;             ///< Turn of the whole fixture about the gravity axis, radians.
    float64 BlockFriction = 0.4;   ///< Authored friction of the block's material.
    float64 InclineFriction = 0.9; ///< Authored friction of the incline's material.
    uint32 SubstepCount = rigid::DEFAULT_SUBSTEP_COUNT;
};

struct InclineResult final
{
    float64 Drift = 0.0;        ///< Displacement along the slope over the run, meters.
    float64 Acceleration = 0.0; ///< Down-slope acceleration after the initial transient, m/s^2.
    float64 Penetration = 0.0;
    float64 NormalImpulse = 0.0;  ///< Of the last tick.
    float64 TangentImpulse = 0.0; ///< Of the last tick.
    bool IsBounded = true;
    bool IsHealthy = false;
};

InclineResult RunIncline(const InclineCase& inclineCase) noexcept
{
    constexpr float64 SLAB_HALF_HEIGHT = 0.25;
    InclineResult result;
    Scene scene;
    if (scene.Initialize({ .SubstepCount = inclineCase.SubstepCount }) == false)
    {
        return result;
    }
    scene.SetMaterial(GRIPPY, { .Friction = inclineCase.InclineFriction });
    scene.SetMaterial(SLIPPERY, { .Friction = inclineCase.BlockFriction });
    const Quaternion orientation =
        Compose(MakeAxisAngle({0.0, 1.0, 0.0}, inclineCase.Yaw), MakeAxisAngle({0.0, 0.0, 1.0}, inclineCase.Angle));
    const Vector3d normal = RotateVector(orientation, {0.0, 1.0, 0.0});
    const Vector3d upSlope = RotateVector(orientation, {1.0, 0.0, 0.0});
    scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({20.0, 0.5, 6.0})),
        .Pose = { .PositionWorld = normal * -0.5, .OrientationWorld = orientation },
        .Material = GRIPPY,
    });
    const rigid::BodyHandle slab = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape({1.0, SLAB_HALF_HEIGHT, 1.0})),
        .Pose = { .PositionWorld = normal * (SLAB_HALF_HEIGHT - 0.001), .OrientationWorld = orientation },
        .Material = SLIPPERY,
    });
    const Vector3d start = scene.GetState(slab).Pose.PositionWorld;
    const auto getSpeed = [&]() { return -math::Dot(scene.GetState(slab).LinearVelocityWorld, upSlope); };
    // A half-second transient, then a one-second slope of the down-slope speed.
    scene.StepTicks(SECOND_TICKS / 2);
    const float64 early = getSpeed();
    for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
    {
        scene.Step();
        result.Penetration = math::Max(result.Penetration, scene.GetMaxPenetration());
        result.IsBounded = result.IsBounded == true && scene.AreFrictionImpulsesBounded() == true;
    }
    result.Acceleration = getSpeed() - early;
    result.Drift = -math::Dot(scene.GetState(slab).Pose.PositionWorld - start, upSlope);
    for (const rigid::ContactPointState& point : scene.GetContacts())
    {
        result.NormalImpulse += point.NormalImpulse;
        result.TangentImpulse += math::Length(point.TangentImpulseWorld);
    }
    result.IsHealthy = scene.IsHealthy();
    return result;
}

bool RunFrictionThreshold(float64 yaw, uint32 substepCount) noexcept
{
    /// Declared tolerances: sticking drift at most 2 mm over 1.5 s; sliding acceleration within 2% of
    /// g (sin - mu cos); frictionless acceleration within 1% of g sin; every friction impulse within its bound.
    constexpr float64 STICKING_DRIFT_METERS = 0.002;
    constexpr float64 SLIDING_TOLERANCE = 0.02;
    constexpr float64 FRICTIONLESS_TOLERANCE = 0.01;
    // The mixed coefficient is the geometric mean of 0.4 and 0.9: 0.6.
    const float64 mixed = math::Sqrt(0.4 * 0.9);
    const float64 threshold = math::Atan2(mixed, 1.0);
    Evidence evidence("friction-threshold");
    evidence.Set("yaw_deg", yaw / DEGREE).Set("substeps", static_cast<float64>(substepCount)).Set("mu", mixed);
    const InclineResult sticking =
        RunIncline({ .Angle = threshold - 4.0 * DEGREE, .Yaw = yaw, .SubstepCount = substepCount });
    const float64 slidingAngle = threshold + 6.0 * DEGREE;
    const InclineResult sliding = RunIncline({ .Angle = slidingAngle, .Yaw = yaw, .SubstepCount = substepCount });
    const float64 slidingExpected = GRAVITY * (math::Sin(slidingAngle) - mixed * math::Cos(slidingAngle));
    const InclineResult frictionless =
        RunIncline({ .Angle = slidingAngle, .Yaw = yaw, .BlockFriction = 0.0, .SubstepCount = substepCount });
    const float64 frictionlessExpected = GRAVITY * math::Sin(slidingAngle);
    evidence.Set("sticking_drift_m", sticking.Drift)
        .Set("sticking_tangent_over_normal", sticking.TangentImpulse / sticking.NormalImpulse)
        .Set("sliding_accel", sliding.Acceleration)
        .Set("sliding_expected", slidingExpected)
        .Set("sliding_tangent_over_normal", sliding.TangentImpulse / sliding.NormalImpulse)
        .Set("frictionless_accel", frictionless.Acceleration)
        .Set("frictionless_expected", frictionlessExpected)
        .Set("max_penetration_m", math::Max(sticking.Penetration, sliding.Penetration))
        .Require("sticking_drift<=2mm", math::Abs(sticking.Drift) <= STICKING_DRIFT_METERS)
        .Require("sliding_accel<=2%", GetRelativeError(sliding.Acceleration, slidingExpected) <= SLIDING_TOLERANCE)
        .Require("frictionless_accel<=1%",
                 GetRelativeError(frictionless.Acceleration, frictionlessExpected) <= FRICTIONLESS_TOLERANCE)
        .Require("friction_bounded", sticking.IsBounded == true && sliding.IsBounded == true)
        .Require("healthy", sticking.IsHealthy == true && sliding.IsHealthy == true && frictionless.IsHealthy == true);
    return evidence.Finish();
}

// --- Force and torque balance across redundant supports ------------------------------------------------------
//
// Thanks to David Baraff, "Fast Contact Force Computation for Nonpenetrating Rigid Bodies", SIGGRAPH '94, pages
// 23-34, sections 3-4, https://www.cs.cmu.edu/~baraff/papers/sig94.pdf, for solving redundant normal contact
// conditions together. Four coplanar supports leave the individual shares undetermined; the force and torque
// balances do not.
bool RunRedundantSupports(bool isReversed, uint32 iterationCount, bool isOffCenter) noexcept
{
    /// Declared tolerances: total support force within 0.5% of the load; residual moment about the COM at most
    /// 0.5% of the load times the support half span.
    constexpr float64 BALANCE_TOLERANCE = 0.005;
    constexpr float64 SPAN = 0.8;
    constexpr float64 POST_RADIUS = 0.1;
    constexpr float64 SLAB_HALF_HEIGHT = 0.1;
    constexpr float64 LOAD = 2000.0;
    constexpr uint32 MEASURE_TICKS = SECOND_TICKS;
    Evidence evidence("redundant-supports");
    evidence.Set("order", isReversed == true ? "reversed" : "forward")
        .Set("iterations", static_cast<float64>(iterationCount))
        .Set("load", isOffCenter == true ? "off-center" : "centered");
    Scene scene;
    if (scene.Initialize({ .Solver = { .IterationCount = iterationCount } }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(FRICTIONLESS, { .Friction = 0.0 });
    const collision::ShapeHandle post = scene.AddShape(collision::MakeSphereShape(POST_RADIUS));
    constexpr StaticArray<float64, 4> CORNER_X{-SPAN, SPAN, SPAN, -SPAN};
    constexpr StaticArray<float64, 4> CORNER_Z{-SPAN, -SPAN, SPAN, SPAN};
    for (usize index = 0; index < CORNER_X.GetSize(); ++index)
    {
        const usize corner = isReversed == true ? CORNER_X.GetSize() - 1 - index : index;
        scene.Add(
        {
            .Motion = rigid::MotionType::Static,
            .Shape = post,
            .Pose = { .PositionWorld = {CORNER_X[corner], -POST_RADIUS, CORNER_Z[corner]} },
            .Material = FRICTIONLESS,
        });
    }
    const rigid::BodyHandle slab = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape({1.0, SLAB_HALF_HEIGHT, 1.0})),
        .Pose = { .PositionWorld = {0.0, SLAB_HALF_HEIGHT, 0.0} },
        .Material = FRICTIONLESS,
    });
    const float64 mass = 2.0 * 2.0 * 2.0 * SLAB_HALF_HEIGHT * rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    const Vector3d loadPoint =
        isOffCenter == true ? Vector3d{0.3, 2.0 * SLAB_HALF_HEIGHT, 0.2} : Vector3d{0.0, 2.0 * SLAB_HALF_HEIGHT, 0.0};
    const Vector3d load{0.0, -LOAD, 0.0};
    const auto pushAndStep = [&]() {
        scene.Push(slab, load, {}, &loadPoint);
        scene.Step();
    };
    for (uint32 tick = 0; tick < 2 * SECOND_TICKS; ++tick)
    {
        pushAndStep();
    }
    Vector3d force{};
    Vector3d moment{};
    float64 penetration = 0.0;
    bool isCompressive = true;
    for (uint32 tick = 0; tick < MEASURE_TICKS; ++tick)
    {
        pushAndStep();
        const Vector3d center = scene.GetState(slab).CenterOfMassWorld;
        force = force + scene.GetContactImpulseOn(slab);
        moment = moment + scene.GetContactMomentOn(slab, center) + math::Cross(loadPoint - center, load) * TICK;
        penetration = math::Max(penetration, scene.GetMaxPenetration());
        isCompressive = isCompressive == true && scene.AreNormalImpulsesCompressive() == true;
    }
    const float64 seconds = static_cast<float64>(MEASURE_TICKS) * TICK;
    const float64 totalLoad = mass * GRAVITY + LOAD;
    const float64 forceResidual = GetRelativeError(force.Y / seconds, totalLoad);
    const float64 momentResidual = math::Length(moment) / seconds / (totalLoad * SPAN);
    const rigid::BodyState state = scene.GetState(slab);
    evidence.Set("support_force_n", force.Y / seconds)
        .Set("expected_n", totalLoad)
        .Set("force_residual", forceResidual)
        .Set("moment_residual", momentResidual)
        .Set("linear_speed", math::Length(state.LinearVelocityWorld))
        .Set("angular_speed", math::Length(state.AngularVelocityWorld))
        .Set("max_penetration_m", penetration)
        .Require("force<=0.5%", forceResidual <= BALANCE_TOLERANCE)
        .Require("moment<=0.5%", momentResidual <= BALANCE_TOLERANCE)
        .Require("compressive", isCompressive)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Bounce sequence against an analytic impact control ------------------------------------------------------
//
// Thanks to Brian Mirtich and John Canny, "Impulse-Based Simulation of Rigid Bodies", Symposium on Interactive 3D
// Graphics 1995, pages 181-188, https://doi.org/10.1145/199404.199436, for separating resolved impacts from the
// sequence of small impulses that make up apparent resting contact. The control is free flight plus an immediate
// normal rebound at the restitution coefficient.
bool RunBounceSequence(uint32 substepCount) noexcept
{
    /// Declared tolerances: each rebound speed within one tick of gravity (g T) of e times its impact speed, since
    /// the impact falls inside a tick; no apex above e^2 times the previous one plus that tick's height; the ball
    /// rests by the end, below 1 mm/s. Apexes are recorded, not bounded from below: discrete collision lets a fast
    /// ball sink into the floor for up to one tick of travel before the contact is found, and it rebounds from
    /// there (impact_penetration_m); continuous collision (P2.4) removes that loss.
    constexpr float64 RADIUS = 0.5;
    constexpr float64 DROP_HEIGHT = 2.0;
    constexpr float64 RESTITUTION = 0.5;
    constexpr uint32 RUN_TICKS = 6 * SECOND_TICKS;
    constexpr usize MAX_BOUNCES = 8;
    constexpr float64 MIN_REBOUND_SPEED = 1.0e-6;
    Evidence evidence("bounce-sequence");
    evidence.Set("substeps", static_cast<float64>(substepCount)).Set("ccd", "discrete").Set("restitution", RESTITUTION);
    Scene scene;
    if (scene.Initialize({ .SubstepCount = substepCount }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(BOUNCY, { .Friction = 0.0, .Restitution = RESTITUTION });
    scene.SetMaterial(FRICTIONLESS, { .Friction = 0.0 });
    scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({5.0, 0.5, 5.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
        .Material = FRICTIONLESS,
    });
    const rigid::BodyHandle ball = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeSphereShape(RADIUS)),
        .Pose = { .PositionWorld = {0.0, RADIUS + DROP_HEIGHT, 0.0} },
        .Material = BOUNCY,
    });
    StaticArray<float64, MAX_BOUNCES> impactSpeeds{};
    StaticArray<float64, MAX_BOUNCES> reboundSpeeds{};
    StaticArray<float64, MAX_BOUNCES + 1> apexes{};
    apexes[0] = DROP_HEIGHT;
    usize bounceCount = 0;
    float64 impactPenetration = 0.0;
    float64 previousVertical = 0.0;
    float64 highest = 0.0;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        scene.Step();
        const rigid::BodyState state = scene.GetState(ball);
        const float64 vertical = state.LinearVelocityWorld.Y;
        // A rebound, not rounding: a landing below the threshold ends at a vertical speed of about 1e-18 m/s.
        if (previousVertical < 0.0 && vertical > MIN_REBOUND_SPEED && bounceCount < MAX_BOUNCES)
        {
            impactPenetration = math::Max(impactPenetration, scene.GetMaxPenetration());
            impactSpeeds[bounceCount] = -previousVertical;
            reboundSpeeds[bounceCount] = vertical;
            ++bounceCount;
            highest = 0.0;
        }
        highest = math::Max(highest, state.Pose.PositionWorld.Y - RADIUS);
        if (bounceCount > 0)
        {
            apexes[bounceCount] = highest;
        }
        previousVertical = vertical;
    }
    const rigid::BodyState rest = scene.GetState(ball);
    bool areReboundsPredicted = bounceCount >= 2;
    bool isEnergyBounded = true;
    for (usize bounce = 0; bounce < bounceCount; ++bounce)
    {
        areReboundsPredicted = areReboundsPredicted == true &&
                               math::Abs(reboundSpeeds[bounce] - RESTITUTION * impactSpeeds[bounce]) <= GRAVITY * TICK;
        const float64 tickHeight = impactSpeeds[bounce] * TICK;
        isEnergyBounded =
            isEnergyBounded == true && apexes[bounce + 1] <= RESTITUTION * RESTITUTION * apexes[bounce] + tickHeight;
    }
    const float64 analyticFirstApex = RESTITUTION * RESTITUTION * DROP_HEIGHT;
    evidence.Set("bounces", static_cast<float64>(bounceCount))
        .Set("impact1_mps", impactSpeeds[0])
        .Set("rebound1_mps", reboundSpeeds[0])
        .Set("apex1_m", apexes[1])
        .Set("apex1_analytic_m", analyticFirstApex)
        .Set("impact2_mps", impactSpeeds[1])
        .Set("rebound2_mps", reboundSpeeds[1])
        .Set("apex2_m", apexes[2])
        .Set("apex2_analytic_m", analyticFirstApex * RESTITUTION * RESTITUTION)
        .Set("impact_penetration_m", impactPenetration)
        .Set("final_speed_mps", math::Length(rest.LinearVelocityWorld))
        .Require("rebounds_within_gT", areReboundsPredicted)
        .Require("no_energy_gain", isEnergyBounded)
        .Require("settled", math::Length(rest.LinearVelocityWorld) < 1.0e-3)
        .Require("healthy", scene.IsHealthy());

    // A slow approach below the restitution threshold lands and stays: no relaunch.
    Scene slow;
    bool isSlowHealthy = slow.Initialize({ .SubstepCount = substepCount });
    slow.SetMaterial(BOUNCY, { .Friction = 0.0, .Restitution = RESTITUTION });
    slow.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = slow.AddShape(collision::MakeBoxShape({5.0, 0.5, 5.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
    });
    // A 1.835 cm drop meets the floor at 0.6 m/s, below the 1 m/s threshold.
    const float64 slowDrop = 0.6 * 0.6 / (2.0 * GRAVITY);
    const rigid::BodyHandle slowBall = slow.Add(
    {
        .Shape = slow.AddShape(collision::MakeSphereShape(RADIUS)),
        .Pose = { .PositionWorld = {0.0, RADIUS + slowDrop, 0.0} },
        .Material = BOUNCY,
    });
    float64 slowHighest = 0.0;
    usize restitutionPoints = 0;
    for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
    {
        slow.Step();
        restitutionPoints += slow.World.GetSolverDiagnostics().RestitutionPointCount;
        if (tick > SECOND_TICKS / 4)
        {
            slowHighest = math::Max(slowHighest, slow.GetState(slowBall).Pose.PositionWorld.Y - RADIUS);
        }
    }
    isSlowHealthy = isSlowHealthy == true && slow.IsHealthy() == true;
    evidence.Set("slow_rebound_height_m", slowHighest)
        .Require("slow_no_bounce", restitutionPoints == 0 && slowHighest <= 1.0e-3)
        .Require("slow_healthy", isSlowHealthy);
    return evidence.Finish();
}

// --- Free asymmetric spin with drift diagnostics -------------------------------------------------------------
bool RunAsymmetricSpin() noexcept
{
    /// Declared tolerances: kinetic energy and |L| within 1e-9 relative over 10 s; direction of L within 5%;
    /// the intermediate-axis spin must flip.
    constexpr uint32 RUN_TICKS = 10 * SECOND_TICKS;
    Evidence evidence("asymmetric-spin");
    Scene scene;
    if (scene.Initialize({ .GravityWorld = {} }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    const rigid::BodyHandle top = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape({0.5, 1.0, 1.5})),
        .AngularVelocityWorld = {0.01, 20.0, 0.01},
    });
    const rigid::BodyState start = scene.GetState(top);
    float64 worstEnergy = 0.0;
    float64 worstMomentum = 0.0;
    float64 worstDirection = 0.0;
    bool hasFlipped = false;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        scene.Step();
        const rigid::BodyState state = scene.GetState(top);
        worstEnergy = math::Max(worstEnergy, GetRelativeError(state.KineticEnergyJoules, start.KineticEnergyJoules));
        worstMomentum = math::Max(
            worstMomentum,
            GetRelativeError(math::Length(state.AngularMomentumWorld), math::Length(start.AngularMomentumWorld)));
        worstDirection = math::Max(worstDirection,
                                   math::Length(state.AngularMomentumWorld - start.AngularMomentumWorld) /
                                       math::Length(start.AngularMomentumWorld));
        // The intermediate axis is the body's Y: watch it turn upside down.
        hasFlipped = hasFlipped == true || RotateVector(state.Pose.OrientationWorld, {0.0, 1.0, 0.0}).Y < 0.0;
    }
    evidence.Set("energy_drift", worstEnergy)
        .Set("momentum_magnitude_drift", worstMomentum)
        .Set("momentum_direction_drift", worstDirection)
        .Require("energy<=1e-9", worstEnergy <= 1.0e-9)
        .Require("momentum<=1e-9", worstMomentum <= 1.0e-9)
        .Require("direction<=5%", worstDirection <= 0.05)
        .Require("flipped", hasFlipped)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Same input at differing presentation rates --------------------------------------------------------------
uint64 HashStates(Scene& inoutScene) noexcept
{
    constexpr uint64 OFFSET_BASIS = 14695981039346656037ULL;
    constexpr uint64 PRIME = 1099511628211ULL;
    StaticArray<rigid::BodyState, SCENE_BODIES> states{};
    rigid::BodyExportResult exported;
    if (inoutScene.World.TryExportBodyStates(BorrowedView<rigid::BodyState>(states.GetData(), states.GetSize()),
                                             exported) != rigid::Status::Success)
    {
        return 0;
    }
    uint64 hash = OFFSET_BASIS;
    const auto add = [&hash](float64 value) { hash = (hash ^ std::bit_cast<uint64>(value)) * PRIME; };
    for (usize index = 0; index < exported.WrittenCount; ++index)
    {
        const rigid::BodyState& state = states[index];
        add(state.CenterOfMassWorld.X);
        add(state.CenterOfMassWorld.Y);
        add(state.CenterOfMassWorld.Z);
        add(state.LinearVelocityWorld.X);
        add(state.LinearVelocityWorld.Y);
        add(state.LinearVelocityWorld.Z);
        add(state.AngularVelocityWorld.X);
        add(state.AngularVelocityWorld.Y);
        add(state.AngularVelocityWorld.Z);
        add(static_cast<float64>(state.Pose.OrientationWorld.W));
    }
    return hash;
}

bool RunPresentationReplay() noexcept
{
    /// Declared tolerance: identical tick hashes, bit for bit, whatever the presentation does between ticks.
    constexpr uint32 RUN_TICKS = 2 * SECOND_TICKS;
    constexpr StaticArray<float64, 2> PRESENTATION_HERTZ{144.0, 30.0};
    StaticArray<Array<uint64>, 2> hashes{};
    bool isHealthy = true;
    for (usize run = 0; run < PRESENTATION_HERTZ.GetSize(); ++run)
    {
        Scene scene;
        isHealthy = isHealthy == true && scene.Initialize({});
        scene.SetMaterial(BOUNCY, { .Restitution = 0.3 });
        scene.Add(
        {
            .Motion = rigid::MotionType::Static,
            .Shape = scene.AddShape(collision::MakeBoxShape({5.0, 0.5, 5.0})),
            .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
        });
        const collision::ShapeHandle cube = scene.AddShape(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}));
        const rigid::BodyHandle lower = scene.Add({ .Shape = cube, .Pose = { .PositionWorld = {0.0, 0.5, 0.0} } });
        const rigid::BodyHandle upper = scene.Add(
        {
            .Shape = cube,
            .Pose =
            {
                .PositionWorld = {0.1, 1.6, 0.0},
                .OrientationWorld = MakeAxisAngle({0.0, 1.0, 0.0}, 0.3),
            },
        });
        scene.Add(
        {
            .Shape = scene.AddShape(collision::MakeSphereShape(0.3)),
            .Pose = { .PositionWorld = {1.5, 2.0, 0.2} },
            .Material = BOUNCY,
        });
        float64 presentedSeconds = 0.0;
        const float64 frame = 1.0 / PRESENTATION_HERTZ[run];
        for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
        {
            if (tick % 20 == 0)
            {
                scene.Push(upper, {300.0, 0.0, 100.0});
            }
            scene.Step();
            isHealthy = isHealthy == true && hashes[run].TryAdd(HashStates(scene)) == true;
            // Present every frame that falls inside this tick: interpolated reads only.
            const float64 tickEnd = static_cast<float64>(tick + 1) * TICK;
            while (presentedSeconds + frame <= tickEnd)
            {
                presentedSeconds += frame;
                const float64 alpha = 1.0 - (tickEnd - presentedSeconds) / TICK;
                collision::RigidPose pose;
                isHealthy = isHealthy == true &&
                            scene.World.TryGetInterpolatedPose(lower, math::Clamp(alpha, 0.0, 1.0), pose) ==
                                rigid::Status::Success;
            }
        }
        isHealthy = isHealthy == true && scene.IsHealthy() == true;
    }
    bool isIdentical = hashes[0].GetSize() == hashes[1].GetSize();
    for (usize index = 0; isIdentical == true && index < hashes[0].GetSize(); ++index)
    {
        isIdentical = hashes[0][index] == hashes[1][index];
    }
    Evidence evidence("presentation-replay");
    return evidence.Set("ticks", static_cast<float64>(RUN_TICKS))
        .Set("rates_hz", "144,30")
        .Require("identical_hashes", isIdentical)
        .Require("healthy", isHealthy)
        .Finish();
}

// --- Slabs on separated pads: shared by the extension controls ------------------------------------------------
constexpr usize MAX_PADS = 3;
constexpr float64 PAD_RADIUS = 0.05;
constexpr float64 SLAB_HALF_HEIGHT = 0.1;

/// A slab lying on capsule pads that run along Z, the whole layout turned by Yaw about gravity.
struct PadLayout final
{
    StaticArray<float64, MAX_PADS> PadX{};
    usize PadCount = 2;
    float64 PadHalfLength = 0.1;
    float64 SlabHalfDepth = 0.3;
    float64 SlabHalfWidth = 1.0;
    float64 Yaw = 0.0;
    uint32 Material = FRICTIONLESS;
};

struct PadScene final
{
    rigid::BodyHandle Slab{};
    StaticArray<rigid::BodyHandle, MAX_PADS> Pads{};
    Quaternion Yaw{};
    float64 SlabMass = 0.0;
};

PadScene BuildPads(Scene& inoutScene, const PadLayout& layout) noexcept
{
    PadScene pads{ .Yaw = MakeAxisAngle({0.0, 1.0, 0.0}, layout.Yaw) };
    const collision::ShapeHandle capsule =
        inoutScene.AddShape(collision::MakeCapsuleShape(layout.PadHalfLength, PAD_RADIUS));
    // A capsule runs along shape +Y; a quarter turn about X lays it along Z.
    const Quaternion alongZ = Compose(pads.Yaw, MakeAxisAngle({1.0, 0.0, 0.0}, 0.5 * math::kPi));
    for (usize index = 0; index < layout.PadCount; ++index)
    {
        pads.Pads[index] = inoutScene.Add(
        {
            .Motion = rigid::MotionType::Static,
            .Shape = capsule,
            .Pose =
            {
                .PositionWorld = RotateVector(pads.Yaw, {layout.PadX[index], -PAD_RADIUS, 0.0}),
                .OrientationWorld = alongZ,
            },
            .Material = layout.Material,
        });
    }
    pads.Slab = inoutScene.Add(
    {
        .Shape = inoutScene.AddShape(
            collision::MakeBoxShape({layout.SlabHalfWidth, SLAB_HALF_HEIGHT, layout.SlabHalfDepth})),
        .Pose = { .PositionWorld = {0.0, SLAB_HALF_HEIGHT - 1.0e-4, 0.0}, .OrientationWorld = pads.Yaw },
        .Material = layout.Material,
    });
    pads.SlabMass = 8.0 * layout.SlabHalfWidth * SLAB_HALF_HEIGHT * layout.SlabHalfDepth *
                    rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    return pads;
}

/// Turn of a body about gravity, radians, from its orientation.
float64 GetYaw(const collision::RigidPose& pose) noexcept
{
    return 2.0 *
           math::Atan2(static_cast<float64>(pose.OrientationWorld.Y), static_cast<float64>(pose.OrientationWorld.W));
}

// --- Redundant rows against a small complementarity oracle ---------------------------------------------------
//
// Thanks to Andreas Enzenhoefer, Nicolas Lefebvre and Sheldon Andrews, "Efficient Block Pivoting for Multibody
// Simulations with Contact", Symposium on Interactive 3D Graphics and Games 2019,
// https://profs.etsmtl.ca/sandrews/publication/bppdowndating/, for checking coupled contact rows against a direct
// active-set answer. Two frictionless line supports determine their loads: the dense 2 x 2 statics below is the
// oracle. A third, nearly dependent support makes them nonunique, leaving the totals, nonnegativity and
// complementarity to check.
bool RunComplementarityOracle() noexcept
{
    /// Declared tolerances: each determinate support load within 1% of the oracle; with the redundant support,
    /// total force and moment within 0.5%, every impulse nonnegative, and no impulse at a point more than 0.1 mm
    /// apart; the relaxed normal residual at most 1e-3 of the weight's impulse.
    constexpr float64 LOAD_TOLERANCE = 0.01;
    constexpr float64 BALANCE_TOLERANCE = 0.005;
    constexpr float64 OPEN_GAP_METERS = 1.0e-4;
    constexpr float64 LEFT = -0.6;
    constexpr float64 RIGHT = 0.8;
    constexpr float64 REDUNDANT = 0.802;
    Evidence evidence("complementarity-oracle");
    Scene scene;
    if (scene.Initialize({}) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(FRICTIONLESS, { .Friction = 0.0 });
    const PadScene pads = BuildPads(scene,
                                    {
                                        .PadX = {LEFT, RIGHT, REDUNDANT},
                                        .PadCount = 3,
                                        .PadHalfLength = 0.4,
                                        .SlabHalfDepth = 0.5,
                                    });
    const float64 weight = pads.SlabMass * GRAVITY;
    // Oracle: N_left + N_right = W and N_left x_left + N_right x_right = 0 about the COM at x = 0.
    const float64 determinant = RIGHT - LEFT;
    const float64 oracleLeft = weight * RIGHT / determinant;
    const float64 oracleRight = -weight * LEFT / determinant;

    const auto measure = [&](StaticArray<float64, MAX_PADS>& outLoads,
                             float64& outMoment,
                             bool& outIsComplementary,
                             float64& outResidual) {
        outLoads = {};
        outMoment = 0.0;
        outIsComplementary = true;
        outResidual = 0.0;
        for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
        {
            scene.Step();
            for (usize index = 0; index < MAX_PADS; ++index)
            {
                outLoads[index] += scene.GetNormalImpulse(pads.Slab, pads.Pads[index]) / (SECOND_TICKS * TICK);
            }
            outMoment += math::Length(scene.GetContactMomentOn(pads.Slab, scene.GetState(pads.Slab).CenterOfMassWorld));
            for (const rigid::ContactPointState& point : scene.GetContacts())
            {
                outIsComplementary = outIsComplementary == true && point.NormalImpulse >= 0.0 &&
                                     (point.SeparationMeters <= OPEN_GAP_METERS || point.NormalImpulse == 0.0);
            }
            outResidual = math::Max(outResidual, scene.World.GetSolverDiagnostics().MaxNormalResidualNewtonSeconds);
        }
        outMoment /= SECOND_TICKS * TICK * weight * RIGHT;
    };
    scene.StepTicks(SECOND_TICKS);
    StaticArray<float64, MAX_PADS> redundantLoads{};
    float64 redundantMoment = 0.0;
    bool isComplementary = true;
    float64 residual = 0.0;
    measure(redundantLoads, redundantMoment, isComplementary, residual);
    const float64 total = redundantLoads[0] + redundantLoads[1] + redundantLoads[2];
    evidence.Set("oracle_left_n", oracleLeft)
        .Set("oracle_right_n", oracleRight)
        .Set("redundant_left_n", redundantLoads[0])
        .Set("redundant_right_n", redundantLoads[1])
        .Set("redundant_extra_n", redundantLoads[2])
        .Set("redundant_total_residual", GetRelativeError(total, weight))
        .Set("redundant_moment_residual", redundantMoment)
        .Set("relaxed_normal_residual_ns", residual)
        .Require("redundant_total<=0.5%", GetRelativeError(total, weight) <= BALANCE_TOLERANCE)
        .Require("redundant_moment<=0.5%", redundantMoment <= BALANCE_TOLERANCE)
        .Require("complementary", isComplementary)
        .Require("residual<=1e-3", residual <= 1.0e-3 * weight * TICK);

    // Remove the redundant support: the remaining two must carry the oracle's determinate loads.
    const bool isRemoved = scene.World.TryDestroyBody(pads.Pads[2]) == rigid::Status::Success;
    scene.StepTicks(SECOND_TICKS);
    StaticArray<float64, MAX_PADS> loads{};
    float64 moment = 0.0;
    measure(loads, moment, isComplementary, residual);
    evidence.Set("left_n", loads[0])
        .Set("right_n", loads[1])
        .Set("left_error", GetRelativeError(loads[0], oracleLeft))
        .Set("right_error", GetRelativeError(loads[1], oracleRight))
        .Require("removed", isRemoved)
        .Require("left<=1%", GetRelativeError(loads[0], oracleLeft) <= LOAD_TOLERANCE)
        .Require("right<=1%", GetRelativeError(loads[1], oracleRight) <= LOAD_TOLERANCE)
        .Require("determinate_complementary", isComplementary)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Stick-slip under a changing normal load ------------------------------------------------------------------
//
// Thanks to Egor Larionov, Andreas Longva, Uri M. Ascher, Jan Bender and Dinesh K. Pai, "Implicit Frictional
// Dynamics With Soft Constraints", IEEE TVCG 30(12), 2024, pages 7776-7787, figure 1, for isolating lagged friction
// near the stick-slip transition, and David Baraff's SIGGRAPH '91 Coulomb model for the piecewise answer.
bool RunStickSlipSchedule(uint32 substepCount, bool isConstantLoad) noexcept
{
    /// Declared tolerances: drift while sticking at most 1 mm; sliding acceleration and deceleration within 2% of
    /// the piecewise Coulomb answer; rest within two ticks of the predicted stop, and at rest afterwards.
    constexpr float64 FRICTION = 0.5;
    // An 800 kg slab: friction holds 0.5 (7845 + 4000) = 5923 N under the heavy load and 3923 N without it.
    constexpr float64 PUSH = 5000.0;
    constexpr float64 HEAVY_LOAD = 4000.0;
    constexpr uint32 PHASE_TICKS = SECOND_TICKS;
    constexpr uint32 RUN_TICKS = 4 * SECOND_TICKS;
    constexpr float64 REST_SPEED = 1.0e-3;
    Evidence evidence("stick-slip-schedule");
    evidence.Set("substeps", static_cast<float64>(substepCount))
        .Set("load", isConstantLoad == true ? "constant" : "changing");
    Scene scene;
    if (scene.Initialize({ .SubstepCount = substepCount }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(GRIPPY, { .Friction = FRICTION });
    scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({20.0, 0.5, 5.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
        .Material = GRIPPY,
    });
    const rigid::BodyHandle slab = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape({1.0, SLAB_HALF_HEIGHT, 1.0})),
        .Pose = { .PositionWorld = {0.0, SLAB_HALF_HEIGHT, 0.0} },
        .Material = GRIPPY,
    });
    const float64 mass = 8.0 * SLAB_HALF_HEIGHT * rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    scene.StepTicks(SECOND_TICKS / 2);
    // Heavy for a second, light for a second, heavy again: stick, slide, slow to a stop.
    const auto getLoad = [&](uint32 tick) {
        return isConstantLoad == false && tick >= PHASE_TICKS && tick < 2 * PHASE_TICKS ? 0.0 : HEAVY_LOAD;
    };
    const float64 slideAcceleration = (PUSH - FRICTION * mass * GRAVITY) / mass;
    const float64 stopAcceleration = (PUSH - FRICTION * (mass * GRAVITY + HEAVY_LOAD)) / mass;
    const float64 slideEndSpeed = slideAcceleration * static_cast<float64>(PHASE_TICKS) * TICK;
    const float64 predictedStopTick = 2.0 * PHASE_TICKS + slideEndSpeed / -stopAcceleration / TICK;
    const float64 startX = scene.GetState(slab).Pose.PositionWorld.X;
    StaticArray<float64, RUN_TICKS> speeds{};
    float64 penetration = 0.0;
    bool isBounded = true;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        scene.Push(slab, {PUSH, -getLoad(tick), 0.0});
        scene.Step();
        speeds[tick] = scene.GetState(slab).LinearVelocityWorld.X;
        penetration = math::Max(penetration, scene.GetMaxPenetration());
        isBounded = isBounded == true && scene.AreFrictionImpulsesBounded() == true;
    }
    const float64 stickDrift = scene.GetState(slab).Pose.PositionWorld.X - startX;
    if (isConstantLoad == true)
    {
        evidence.Set("drift_m", stickDrift)
            .Set("max_penetration_m", penetration)
            .Require("constant_stick<=1mm", math::Abs(stickDrift) <= 0.001);
        return evidence.Require("bounded", isBounded).Require("healthy", scene.IsHealthy()).Finish();
    }
    constexpr uint32 SLIDE_FROM = PHASE_TICKS + 10;
    constexpr uint32 SLIDE_TO = 2 * PHASE_TICKS - 5;
    constexpr uint32 STOP_FROM = 2 * PHASE_TICKS + 5;
    constexpr uint32 STOP_TO = 2 * PHASE_TICKS + 45;
    const float64 measuredSlide = (speeds[SLIDE_TO] - speeds[SLIDE_FROM]) / ((SLIDE_TO - SLIDE_FROM) * TICK);
    const float64 measuredStop = (speeds[STOP_TO] - speeds[STOP_FROM]) / ((STOP_TO - STOP_FROM) * TICK);
    uint32 onsetTick = RUN_TICKS;
    uint32 stopTick = RUN_TICKS;
    float64 stickPhaseSpeed = 0.0;
    float64 afterStopSpeed = 0.0;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        if (tick < PHASE_TICKS)
        {
            stickPhaseSpeed = math::Max(stickPhaseSpeed, math::Abs(speeds[tick]));
        }
        if (onsetTick == RUN_TICKS && tick >= PHASE_TICKS && speeds[tick] > REST_SPEED)
        {
            onsetTick = tick;
        }
        if (stopTick == RUN_TICKS && tick > 2 * PHASE_TICKS && speeds[tick] < REST_SPEED)
        {
            stopTick = tick;
        }
        if (stopTick != RUN_TICKS && tick > stopTick)
        {
            afterStopSpeed = math::Max(afterStopSpeed, math::Abs(speeds[tick]));
        }
    }
    evidence.Set("slide_accel", measuredSlide)
        .Set("slide_expected", slideAcceleration)
        .Set("stop_accel", measuredStop)
        .Set("stop_expected", stopAcceleration)
        .Set("onset_delay_ticks", static_cast<float64>(onsetTick) - PHASE_TICKS)
        .Set("stop_tick", static_cast<float64>(stopTick))
        .Set("stop_predicted", predictedStopTick)
        .Set("stick_phase_speed", stickPhaseSpeed)
        .Set("max_penetration_m", penetration)
        .Require("stick_phase<=1mm/s", stickPhaseSpeed <= REST_SPEED)
        .Require("slide<=2%", GetRelativeError(measuredSlide, slideAcceleration) <= 0.02)
        .Require("stop<=2%", GetRelativeError(measuredStop, stopAcceleration) <= 0.02)
        .Require("stop_tick<=2", math::Abs(static_cast<float64>(stopTick) - predictedStopTick) <= 2.0)
        .Require("rests_after_stop", afterStopSpeed <= REST_SPEED)
        .Require("bounded", isBounded)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Simultaneous impacts independent of contact order --------------------------------------------------------
//
// Thanks to Ziyuan Zhou et al., "A Robust and Generalized Gauss-Seidel Solver for Physically-Correct Simultaneous
// Collisions", Symposium on Interactive 3D Graphics and Games 2025, https://doi.org/10.1145/3728291, for
// separating the outcome of simultaneous impacts from the order a sequential solver visits them. Momentum, symmetry
// and the energy budget are checked independently of any impact law.
struct ImpactCase final
{
    float64 Restitution = 1.0;
    float64 Stagger = 0.0; ///< Extra gap of the right ball, meters: zero is simultaneous.
    bool IsReversed = false;
    uint32 SubstepCount = rigid::DEFAULT_SUBSTEP_COUNT;
    uint32 IterationCount = 1;
};

bool RunSimultaneousImpact(const ImpactCase& impact) noexcept
{
    /// Declared tolerances: total momentum zero within 1e-9 of one ball's; no energy gain beyond 1e-6; no
    /// remaining closing speed; for simultaneous impacts, symmetry within 1% of the approach speed.
    constexpr float64 RADIUS = 0.5;
    constexpr float64 SPEED = 2.0;
    constexpr float64 GAP = 0.5;
    constexpr uint32 RUN_TICKS = SECOND_TICKS;
    Evidence evidence("simultaneous-impact");
    evidence.Set("restitution", impact.Restitution)
        .Set("stagger_m", impact.Stagger)
        .Set("order", impact.IsReversed == true ? "reversed" : "forward")
        .Set("substeps", static_cast<float64>(impact.SubstepCount))
        .Set("iterations", static_cast<float64>(impact.IterationCount));
    Scene scene;
    if (scene.Initialize(
    {
        .SubstepCount = impact.SubstepCount,
        .GravityWorld = {},
        .Solver = { .IterationCount = impact.IterationCount },
    }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(BOUNCY, { .Friction = 0.0, .Restitution = impact.Restitution });
    const collision::ShapeHandle ball = scene.AddShape(collision::MakeSphereShape(RADIUS));
    const float64 mass =
        4.0 / 3.0 * math::kPi * RADIUS * RADIUS * RADIUS * rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    StaticArray<rigid::BodyHandle, 3> balls{};
    const StaticArray<float64, 3> positions{-(2.0 * RADIUS + GAP), 0.0, 2.0 * RADIUS + GAP + impact.Stagger};
    const StaticArray<float64, 3> velocities{SPEED, 0.0, -SPEED};
    for (usize index = 0; index < balls.GetSize(); ++index)
    {
        const usize which = impact.IsReversed == true ? balls.GetSize() - 1 - index : index;
        balls[which] = scene.Add(
        {
            .Shape = ball,
            .Pose = { .PositionWorld = {positions[which], 0.0, 0.0} },
            .LinearVelocityWorld = {velocities[which], 0.0, 0.0},
            .Material = BOUNCY,
        });
    }
    const float64 energyBefore = mass * SPEED * SPEED;
    scene.StepTicks(RUN_TICKS);
    StaticArray<float64, 3> after{};
    float64 momentum = 0.0;
    float64 energyAfter = 0.0;
    for (usize index = 0; index < balls.GetSize(); ++index)
    {
        after[index] = scene.GetState(balls[index]).LinearVelocityWorld.X;
        momentum += mass * after[index];
        energyAfter += 0.5 * mass * after[index] * after[index];
    }
    const float64 closing = math::Max(after[0] - after[1], after[1] - after[2]);
    const float64 asymmetry = math::Max(math::Abs(after[0] + after[2]), math::Abs(after[1]));
    evidence.Set("left_mps", after[0])
        .Set("middle_mps", after[1])
        .Set("right_mps", after[2])
        .Set("momentum_error", math::Abs(momentum) / (mass * SPEED))
        .Set("energy_ratio", energyAfter / energyBefore)
        .Set("closing_mps", closing)
        .Set("asymmetry_mps", asymmetry)
        .Require("momentum<=1e-9", math::Abs(momentum) <= 1.0e-9 * mass * SPEED)
        .Require("no_energy_gain", energyAfter <= energyBefore * (1.0 + 1.0e-6))
        .Require("no_closing", closing <= 1.0e-6);
    if (impact.Stagger == 0.0 && impact.Restitution > 0.0)
    {
        evidence.Require("symmetric<=1%", asymmetry <= 0.01 * SPEED);
    }
    else if (impact.Stagger == 0.0)
    {
        // A perfectly inelastic simultaneous impact depends on contact order at one solver iteration: #2670.
        evidence.RequireTracked("symmetric<=1%", asymmetry <= 0.01 * SPEED, "#2670");
    }
    return evidence.Require("healthy", scene.IsHealthy()).Finish();
}

// --- Energy of an oblique frictional impact -------------------------------------------------------------------
//
// Thanks to Jan Bender, Kenny Erleben and Jeff Trinkle, "Interactive Simulation of Rigid Body Dynamics in Computer
// Graphics", Eurographics 2012 State of the Art Reports, section 2, https://doi.org/10.2312/conf/EG2012/stars/095-134,
// for how combined normal and tangential impact laws can create energy in oblique impacts. The kinetic energy is
// computed here independently, from the admitted mass frame and the exported pose and velocities.
struct ObliqueCase final
{
    const char* Name = "";
    Vector3d Velocity{};
    Vector3d AngularVelocity{};
    Quaternion Orientation{};
    float64 Friction = 0.5;
};

float64 ComputeKineticEnergy(Scene& inoutScene, rigid::BodyHandle body) noexcept
{
    rigid::BodyMassInfo mass;
    if (inoutScene.World.TryGetBodyMass(body, mass) != rigid::Status::Success)
    {
        return 0.0;
    }
    const rigid::BodyState state = inoutScene.GetState(body);
    const Quaternion principal = Compose(state.Pose.OrientationWorld, mass.Frame.BodyFromCenterOfMass.OrientationBody);
    const StaticArray<Vector3d, 3> axes{RotateVector(principal, {1.0, 0.0, 0.0}),
                                        RotateVector(principal, {0.0, 1.0, 0.0}),
                                        RotateVector(principal, {0.0, 0.0, 1.0})};
    const StaticArray<float64, 3> moments{mass.Frame.PrincipalMomentsKilogramMetersSquared.X,
                                          mass.Frame.PrincipalMomentsKilogramMetersSquared.Y,
                                          mass.Frame.PrincipalMomentsKilogramMetersSquared.Z};
    float64 energy = 0.5 * mass.Frame.MassKilograms * math::LengthSquared(state.LinearVelocityWorld);
    for (usize axis = 0; axis < axes.GetSize(); ++axis)
    {
        const float64 spin = math::Dot(state.AngularVelocityWorld, axes[axis]);
        energy += 0.5 * moments[axis] * spin * spin;
    }
    return energy;
}

bool RunObliqueImpact(const ObliqueCase& oblique) noexcept
{
    /// Declared tolerances: no kinetic energy gain beyond 1e-3 of the energy before impact; the independent energy
    /// agrees with the exported one to 1e-9; the centered frictionless control rebounds at e times its approach.
    constexpr float64 RESTITUTION = 0.3;
    constexpr float64 ENERGY_BUDGET = 1.0e-3;
    constexpr float64 CLEARANCE = 0.3;
    constexpr uint32 RUN_TICKS = SECOND_TICKS;
    Evidence evidence("oblique-impact");
    evidence.Set("case", oblique.Name).Set("friction", oblique.Friction).Set("restitution", RESTITUTION);
    Scene scene;
    if (scene.Initialize({ .GravityWorld = {} }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(BOUNCY, { .Friction = oblique.Friction, .Restitution = RESTITUTION });
    scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({20.0, 0.5, 20.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
        .Material = BOUNCY,
    });
    const Vector3d halfExtents{0.4, 0.1, 0.2};
    // Start with the lowest corner CLEARANCE above the floor.
    float64 lowest = 0.0;
    for (uint32 corner = 0; corner < 8; ++corner)
    {
        const Vector3d local{(corner & 1U) == 0 ? -halfExtents.X : halfExtents.X,
                             (corner & 2U) == 0 ? -halfExtents.Y : halfExtents.Y,
                             (corner & 4U) == 0 ? -halfExtents.Z : halfExtents.Z};
        lowest = math::Min(lowest, RotateVector(oblique.Orientation, local).Y);
    }
    const rigid::BodyHandle box = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape(halfExtents)),
        .Pose =
        {
            .PositionWorld = {0.0, CLEARANCE - lowest, 0.0},
            .OrientationWorld = oblique.Orientation,
        },
        .LinearVelocityWorld = oblique.Velocity,
        .AngularVelocityWorld = oblique.AngularVelocity,
        .Material = BOUNCY,
    });
    const float64 before = ComputeKineticEnergy(scene, box);
    const float64 exportedBefore = scene.GetState(box).KineticEnergyJoules;
    bool hasTouched = false;
    float64 slip = 0.0;
    for (uint32 tick = 0; tick < RUN_TICKS; ++tick)
    {
        scene.Step();
        for (const rigid::ContactPointState& point : scene.GetContacts())
        {
            hasTouched = true;
            const rigid::BodyState state = scene.GetState(box);
            const Vector3d velocity =
                state.LinearVelocityWorld +
                math::Cross(state.AngularVelocityWorld, point.PositionWorld - state.CenterOfMassWorld);
            slip = math::Max(slip, math::Length(velocity - point.NormalWorld * math::Dot(velocity, point.NormalWorld)));
        }
    }
    const float64 after = ComputeKineticEnergy(scene, box);
    const rigid::BodyState state = scene.GetState(box);
    const float64 change = (after - before) / before;
    evidence.Set("energy_before_j", before)
        .Set("energy_after_j", after)
        .Set("energy_change", change)
        .Set("max_slip_mps", slip)
        .Set("final_vy_mps", state.LinearVelocityWorld.Y)
        .Require("touched", hasTouched)
        .Require("independent_energy", GetRelativeError(before, exportedBefore) <= 1.0e-9)
        .Require("no_energy_gain", change <= ENERGY_BUDGET)
        .Require("separated_after", scene.GetContacts().IsEmpty());
    if (oblique.Friction == 0.0 && math::Length(oblique.AngularVelocity) == 0.0 && oblique.Velocity.X == 0.0)
    {
        evidence.Require("centered_rebound",
                         math::Abs(state.LinearVelocityWorld.Y + RESTITUTION * oblique.Velocity.Y) <= 1.0e-6);
    }
    return evidence.Require("healthy", scene.IsHealthy()).Finish();
}

bool RunOverlapCorrection() noexcept
{
    /// Recorded, not bounded: the energy an initially overlapping box gains from push-out, with no impact at all.
    /// The correction speed bound (3 m/s) caps it.
    Evidence evidence("oblique-impact");
    evidence.Set("case", "initial-overlap");
    Scene scene;
    if (scene.Initialize({ .GravityWorld = {} }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.Add(
    {
        .Motion = rigid::MotionType::Static,
        .Shape = scene.AddShape(collision::MakeBoxShape({20.0, 0.5, 20.0})),
        .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
    });
    const rigid::BodyHandle box = scene.Add(
    {
        .Shape = scene.AddShape(collision::MakeBoxShape({0.4, 0.1, 0.2})),
        .Pose = { .PositionWorld = {0.0, 0.1 - 0.01, 0.0} },
    });
    float64 peak = 0.0;
    for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
    {
        scene.Step();
        peak = math::Max(peak, ComputeKineticEnergy(scene, box));
    }
    const float64 mass = 8.0 * 0.4 * 0.1 * 0.2 * rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
    const float64 bound = 0.5 * mass * rigid::DEFAULT_MAX_CORRECTION_SPEED_METERS_PER_SECOND *
                          rigid::DEFAULT_MAX_CORRECTION_SPEED_METERS_PER_SECOND;
    return evidence.Set("correction_energy_j", peak)
        .Set("correction_bound_j", bound)
        .Require("within_correction_bound", peak <= bound)
        .Require("healthy", scene.IsHealthy())
        .Finish();
}

// --- Opposing friction under a pure yaw load ------------------------------------------------------------------
//
// Thanks to Ounan Ding and Craig Schroeder, "Penalty Force for Coupling Materials with Coulomb Friction", IEEE
// TVCG 26(7), 2020, https://www.cs.ucr.edu/~craigs/papers/2017-rigid-mpm/paper.pdf, for why friction at separate
// contacts must cooperate to balance a load. About the COM, the static yaw limit of four equally loaded points is
// mu * W * r, with r their distance from the yaw axis.
bool RunYawTorque(uint32 substepCount, float64 yaw) noexcept
{
    /// Declared tolerances: below the limit, yaw drift at most 1e-4 rad over a second, net friction force at most
    /// 1e-3 of the weight, and friction's yaw moment within 1% of the applied torque; above it, the slab turns with
    /// the torque.
    constexpr float64 FRICTION = 0.5;
    constexpr float64 ARM = 0.8;
    constexpr float64 PAD_HALF = 0.1;
    Evidence evidence("yaw-torque");
    evidence.Set("substeps", static_cast<float64>(substepCount)).Set("yaw_deg", yaw / DEGREE);
    Scene scene;
    if (scene.Initialize({ .SubstepCount = substepCount }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(GRIPPY, { .Friction = FRICTION });
    const PadScene pads =
        BuildPads(scene, { .PadX = {-ARM, ARM}, .PadHalfLength = PAD_HALF, .Yaw = yaw, .Material = GRIPPY });
    const float64 weight = pads.SlabMass * GRAVITY;
    const float64 limit = FRICTION * weight * math::Sqrt(ARM * ARM + PAD_HALF * PAD_HALF);
    scene.StepTicks(SECOND_TICKS);
    const float64 startYaw = GetYaw(scene.GetState(pads.Slab).Pose);
    // Below the limit: hold 80% of it for a second.
    const Vector3d holding{0.0, 0.8 * limit, 0.0};
    float64 frictionMoment = 0.0;
    float64 netFriction = 0.0;
    bool isBounded = true;
    for (uint32 tick = 0; tick < SECOND_TICKS; ++tick)
    {
        scene.Push(pads.Slab, {}, holding);
        scene.Step();
        const Vector3d center = scene.GetState(pads.Slab).CenterOfMassWorld;
        frictionMoment += scene.GetContactMomentOn(pads.Slab, center).Y;
        const Vector3d impulse = scene.GetContactImpulseOn(pads.Slab);
        netFriction = math::Max(netFriction, math::Length(Vector3d{impulse.X, 0.0, impulse.Z}) / TICK);
        isBounded = isBounded == true && scene.AreFrictionImpulsesBounded() == true;
    }
    frictionMoment /= SECOND_TICKS * TICK;
    const float64 heldDrift = GetYaw(scene.GetState(pads.Slab).Pose) - startYaw;
    // Above the limit: 130% for half a second turns the slab.
    for (uint32 tick = 0; tick < SECOND_TICKS / 2; ++tick)
    {
        scene.Push(pads.Slab, {}, {0.0, 1.3 * limit, 0.0});
        scene.Step();
    }
    const rigid::BodyState turned = scene.GetState(pads.Slab);
    const float64 turnedYaw = GetYaw(turned.Pose) - startYaw;
    evidence.Set("limit_nm", limit)
        .Set("held_yaw_drift_rad", heldDrift)
        .Set("friction_moment_nm", frictionMoment)
        .Set("applied_moment_nm", holding.Y)
        .Set("net_friction_n", netFriction)
        .Set("turned_yaw_rad", turnedYaw)
        .Set("turning_rate", turned.AngularVelocityWorld.Y)
        .Require("held_drift<=1e-4", math::Abs(heldDrift) <= 1.0e-4)
        .Require("moment<=1%", GetRelativeError(-frictionMoment, holding.Y) <= 0.01)
        .Require("net_friction<=1e-3W", netFriction <= 1.0e-3 * weight)
        .Require("turns_above_limit", turnedYaw > 1.0e-3 && turned.AngularVelocityWorld.Y > 0.0)
        .Require("bounded", isBounded)
        .Require("healthy", scene.IsHealthy());
    return evidence.Finish();
}

// --- Normal and friction coupling under yaw -------------------------------------------------------------------
//
// Thanks to Danny M. Kaufman, Shinjiro Sueda, Doug L. James and Dinesh K. Pai, "Staggered Projections for Frictional
// Contact in Multibody Systems", ACM Transactions on Graphics (SIGGRAPH Asia 2008) 27(5), section 4 and figure 2,
// https://www.cs.ubc.ca/labs/sensorimotor/projects/sp_sigasia08/KSJP08.pdf, for showing that normal and friction
// impulses affect each other even in small systems. A horizontal push above the COM moves load between the two
// pads; statics about the COM gives a (N_right - N_left) = F (h + d) while friction holds, and F h without it.
struct CouplingCase final
{
    const char* Name = "";
    float64 Height = 0.3; ///< Height of the push above the COM, meters.
    float64 Friction = 0.5;
    float64 Yaw = 0.0;
};

bool RunFrictionCoupling(const CouplingCase& coupling) noexcept
{
    /// Declared tolerances: each pad's normal load within 1% of statics; while friction holds, at most 1 mm of
    /// slide over a second and a friction force within 1% of the push, opposed to it.
    constexpr float64 ARM = 0.8;
    constexpr float64 PUSH_FRACTION = 0.3;
    Evidence evidence("friction-coupling");
    evidence.Set("case", coupling.Name).Set("yaw_deg", coupling.Yaw / DEGREE).Set("friction", coupling.Friction);
    Scene scene;
    if (scene.Initialize({}) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    scene.SetMaterial(GRIPPY, { .Friction = coupling.Friction });
    const PadScene pads = BuildPads(scene, { .PadX = {-ARM, ARM}, .Yaw = coupling.Yaw, .Material = GRIPPY });
    const float64 weight = pads.SlabMass * GRAVITY;
    const float64 push = PUSH_FRACTION * weight;
    const Vector3d across = RotateVector(pads.Yaw, {1.0, 0.0, 0.0});
    const Vector3d pushWorld = across * push;
    const bool isHolding = coupling.Friction > 0.0;
    // The contacts lie on the slab's bottom face, SLAB_HALF_HEIGHT below its COM; friction acts there, so it adds
    // that depth to the push's lever. Without friction the slab slides, so measure a third of a second only.
    const float64 lever = isHolding == true ? coupling.Height + SLAB_HALF_HEIGHT : coupling.Height;
    const uint32 measureTicks = isHolding == true ? SECOND_TICKS : SECOND_TICKS / 3;
    scene.StepTicks(SECOND_TICKS);
    const Vector3d start = scene.GetState(pads.Slab).CenterOfMassWorld;
    StaticArray<float64, 2> loads{};
    StaticArray<float64, 2> expected{};
    Vector3d friction{};
    float64 penetration = 0.0;
    const float64 seconds = static_cast<float64>(measureTicks) * TICK;
    for (uint32 tick = 0; tick < measureTicks; ++tick)
    {
        const Vector3d center = scene.GetState(pads.Slab).CenterOfMassWorld;
        const Vector3d point = center + Vector3d{0.0, coupling.Height, 0.0};
        scene.Push(pads.Slab, pushWorld, {}, &point);
        scene.Step();
        loads[0] += scene.GetNormalImpulse(pads.Slab, pads.Pads[0]) / seconds;
        loads[1] += scene.GetNormalImpulse(pads.Slab, pads.Pads[1]) / seconds;
        const Vector3d impulse = scene.GetContactImpulseOn(pads.Slab);
        friction = friction + Vector3d{impulse.X, 0.0, impulse.Z} * (1.0 / seconds);
        penetration = math::Max(penetration, scene.GetMaxPenetration());
        // Statics about the COM, wherever it now is over the pads: N_l + N_r = W and
        // N_l (x_l - c) + N_r (x_r - c) = F lever.
        const float64 offset = math::Dot(center, across);
        const float64 leftArm = -ARM - offset;
        const float64 rightArm = ARM - offset;
        const float64 right = (push * lever - weight * leftArm) / (rightArm - leftArm);
        expected[0] += (weight - right) / static_cast<float64>(measureTicks);
        expected[1] += right / static_cast<float64>(measureTicks);
    }
    const float64 expectedLeft = expected[0];
    const float64 expectedRight = expected[1];
    const float64 slide = math::Length(scene.GetState(pads.Slab).CenterOfMassWorld - start);
    evidence.Set("left_n", loads[0])
        .Set("left_expected_n", expectedLeft)
        .Set("right_n", loads[1])
        .Set("right_expected_n", expectedRight)
        .Set("friction_n", math::Length(friction))
        .Set("slide_m", slide)
        .Set("max_penetration_m", penetration)
        .Require("left<=1%", GetRelativeError(loads[0], expectedLeft) <= 0.01)
        .Require("right<=1%", GetRelativeError(loads[1], expectedRight) <= 0.01);
    if (isHolding == true)
    {
        evidence.Require("holds<=1mm", slide <= 0.001)
            .Require("friction_balances<=1%", GetRelativeError(math::Length(friction), push) <= 0.01)
            .Require("friction_opposes", math::Dot(friction, pushWorld) < 0.0);
    }
    return evidence.Require("healthy", scene.IsHealthy()).Finish();
}
} // namespace

/// Run every analytic qualification fixture of PhysicsRigid and print its evidence line. Returns whether all pass.
namespace
{
/// The spinning-capsule continuous collision fixture: a capsule along body +Y, centered at the origin, turning about
/// +Z by a fifth of a turn per tick, and one static post. Its endpoint poses are clear of the post; only the motion
/// between them passes through it. Thanks to John M. Snyder, Adam R. Woodbury, Kurt Fleischer, Bena Currin and Alan
/// H. Barr, "Interval Methods for Multi-Point Collisions Between Time-Dependent Curved Surfaces", SIGGRAPH 1993,
/// pages 321-334, for contact found over a time interval rather than at samples, and to Xuwen Chen et al., "A
/// Time-Dependent Inclusion-Based Method for Continuous Collision Detection between Parametric Surfaces", SIGGRAPH
/// Asia 2024, for checking first contact against the search's interval boundaries.
constexpr float64 CAPSULE_HALF_HEIGHT = 1.0;
constexpr float64 CAPSULE_RADIUS = 0.05;
constexpr float64 POST_RADIUS = 0.05;
constexpr float64 TURN_PER_TICK = 1.2;
constexpr float64 POST_DISTANCE = 0.8;
constexpr float64 POST_ANGLE = 0.6;
constexpr float64 CCD_TARGET = rigid::DEFAULT_CONTINUOUS_TARGET_SEPARATION_METERS;
/// The sweep stops once a surface is within the target gap plus a quarter of it (ContinuousSettings).
constexpr float64 CCD_HIT_THRESHOLD = 1.25 * CCD_TARGET;
/// The substep boundary between the second and third of four substeps.
constexpr float64 BOUNDARY_FRACTION = 0.5;
constexpr float64 BOUNDARY_OFFSET = 1.0e-3;
/// Declared tolerances: fractions of the tick, the exported turn (float32 orientation), and the kept gap.
constexpr float64 FRACTION_TOLERANCE = 1.0e-9;
constexpr float64 TURN_TOLERANCE = 1.0e-5;
constexpr float64 GAP_TOLERANCE = 1.0e-3;

/// Where a post stands: distance from the spin axis and angle past body +Y in the direction of the spin.
struct PostPlacement final
{
    float64 Distance = POST_DISTANCE;
    float64 Angle = POST_ANGLE;
};

Vector3d GetPostCenter(const PostPlacement& post) noexcept
{
    return {-post.Distance * math::Sin(post.Angle), post.Distance * math::Cos(post.Angle), 0.0};
}

/// Analytic first fraction of the tick at which the capsule's axis comes within `gap` of the post's surface: the
/// axis at turn theta lies `distance * sin(angle - theta)` from the post's center.
float64 GetContactFraction(const PostPlacement& post, float64 gap) noexcept
{
    const float64 sine = (CAPSULE_RADIUS + POST_RADIUS + gap) / post.Distance;
    return (post.Angle - math::Atan2(sine, math::Sqrt(1.0 - sine * sine))) / TURN_PER_TICK;
}

/// The post angle that puts the analytic contact at `fraction` of the tick.
float64 GetAngleForContactAt(float64 fraction) noexcept
{
    const float64 sine = (CAPSULE_RADIUS + POST_RADIUS + CCD_TARGET) / POST_DISTANCE;
    return fraction * TURN_PER_TICK + math::Atan2(sine, math::Sqrt(1.0 - sine * sine));
}

/// Independent gap between the capsule turned by `turn` and a post: from the post's center to the axis segment.
float64 GetCapsuleGap(float64 turn, Vector3d postCenter) noexcept
{
    const Vector3d axis{-math::Sin(turn), math::Cos(turn), 0.0};
    const float64 along = math::Max(-CAPSULE_HALF_HEIGHT, math::Min(CAPSULE_HALF_HEIGHT, math::Dot(postCenter, axis)));
    return math::Length(postCenter - axis * along) - CAPSULE_RADIUS - POST_RADIUS;
}

const char* GetRouteName(rigid::ContinuousRoute route) noexcept
{
    return route == rigid::ContinuousRoute::ConservativeAdvancementStatic ? "conservative-advancement-static" : "other";
}

const char* GetOutcomeName(rigid::SweepOutcome outcome) noexcept
{
    return outcome == rigid::SweepOutcome::Hit ? "hit"
                                               : (outcome == rigid::SweepOutcome::Miss ? "miss" : "budget-stop");
}

/// One step of the spinning capsule against a post, through public headers only.
struct AngularSweep final
{
    rigid::SweepState Sweep{};
    float64 Turn = 0.0;
    bool IsPostHit = false;
    bool HasRun = false;
};

AngularSweep RunAngularSweep(const PostPlacement& post, rigid::ContinuousMode mode, uint32 passBudget) noexcept
{
    constexpr uint32 CAPACITY = 4;
    AngularSweep result;
    collision::GeometryStore store;
    collision::ShapeHandle capsuleShape;
    collision::ShapeHandle postShape;
    rigid::RigidWorld world;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeCapsuleShape(CAPSULE_HALF_HEIGHT, CAPSULE_RADIUS), capsuleShape) !=
            collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(POST_RADIUS), postShape) != collision::Status::Success ||
        world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                                .GravityWorld = {},
                                .MaxContinuousBodies = 1,
                                .Continuous = { .PassBudget = passBudget },
                            }) != rigid::Status::Success)
    {
        return result;
    }
    const rigid::BodyColliderDescription postCollider{ .Shape = postShape };
    const rigid::BodyColliderDescription capsuleCollider{ .Shape = capsuleShape };
    rigid::BodyHandle postBody;
    rigid::BodyHandle capsule;
    if (world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Static,
                .Pose = { .PositionWorld = GetPostCenter(post) },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&postCollider, 1),
            },
            postBody) != rigid::Status::Success ||
        world.TryCreateBody(
            {
                .AngularVelocityWorld = {0.0, 0.0, TURN_PER_TICK / rigid::DEFAULT_TICK_SECONDS},
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&capsuleCollider, 1),
                .Continuous = mode,
            },
            capsule) != rigid::Status::Success ||
        world.Step().Result != rigid::Status::Success)
    {
        return result;
    }
    rigid::BodyState state;
    rigid::SweepExportResult exported;
    collision::ColliderHandle postColliderHandle;
    usize colliderCount = 0;
    if (world.TryGetBodyState(capsule, state) != rigid::Status::Success ||
        world.TryExportSweeps(BorrowedView<rigid::SweepState>(&result.Sweep, 1), exported) != rigid::Status::Success ||
        world.TryGetBodyColliders(postBody,
                                  BorrowedView<collision::ColliderHandle>(&postColliderHandle, 1),
                                  colliderCount) != rigid::Status::Success)
    {
        return result;
    }
    result.Turn = 2.0 * math::Atan2(static_cast<float64>(state.Pose.OrientationWorld.Z),
                                    static_cast<float64>(state.Pose.OrientationWorld.W));
    result.IsPostHit = result.Sweep.HitCollider == postColliderHandle;
    result.HasRun = exported.SweepCount == (mode == rigid::ContinuousMode::Discrete ? 0U : 1U);
    return result;
}

/// Whether a continuous mode outside the capability matrix (continuous collision against moving bodies) is refused
/// at creation with Unsupported, creating nothing.
bool IsAgainstMovingRefused() noexcept
{
    constexpr uint32 CAPACITY = 2;
    collision::GeometryStore store;
    collision::ShapeHandle capsuleShape;
    rigid::RigidWorld world;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeCapsuleShape(CAPSULE_HALF_HEIGHT, CAPSULE_RADIUS), capsuleShape) !=
            collision::Status::Success ||
        world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                                .MaxContinuousBodies = 1,
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription collider{ .Shape = capsuleShape };
    rigid::BodyHandle body;
    return world.TryCreateBody(
               {
                   .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&collider, 1),
                   .Continuous = rigid::ContinuousMode::AgainstMoving,
               },
               body) == rigid::Status::Unsupported &&
           world.GetBodyCount() == 0;
}

/// A transient contact during angular motion (issue #1193): the analytic first contact, a discrete control that
/// passes through, a near miss beyond the capsule's tip, and a budget exhausted before contact.
bool RunAngularTransientContact() noexcept
{
    const PostPlacement post{};
    const float64 earliest = GetContactFraction(post, CCD_HIT_THRESHOLD);
    const float64 latest = GetContactFraction(post, CCD_TARGET);
    const AngularSweep hit =
        RunAngularSweep(post, rigid::ContinuousMode::AgainstStatic, rigid::DEFAULT_CONTINUOUS_PASS_BUDGET);
    const AngularSweep discrete =
        RunAngularSweep(post, rigid::ContinuousMode::Discrete, rigid::DEFAULT_CONTINUOUS_PASS_BUDGET);
    const PostPlacement beyondTip{ .Distance = CAPSULE_HALF_HEIGHT + CAPSULE_RADIUS + POST_RADIUS + 0.05 };
    const AngularSweep miss =
        RunAngularSweep(beyondTip, rigid::ContinuousMode::AgainstStatic, rigid::DEFAULT_CONTINUOUS_PASS_BUDGET);
    const AngularSweep exhausted = RunAngularSweep(post, rigid::ContinuousMode::AgainstStatic, 1);
    const Vector3d center = GetPostCenter(post);
    const bool isUnsupportedRefused = IsAgainstMovingRefused();
    Evidence evidence("angular-ccd-transient");
    evidence.Set("route", GetRouteName(hit.Sweep.Route))
        .Set("outcome", GetOutcomeName(hit.Sweep.Outcome))
        .Set("fraction", hit.Sweep.TickFraction)
        .Set("analytic-earliest", earliest)
        .Set("analytic-latest", latest)
        .Set("passes", static_cast<float64>(hit.Sweep.PassCount))
        .Set("kept-gap", GetCapsuleGap(hit.Turn, center))
        .Set("discrete-turn", discrete.Turn)
        .Set("near-miss", GetOutcomeName(miss.Sweep.Outcome))
        .Set("budget-1", GetOutcomeName(exhausted.Sweep.Outcome))
        .Set("budget-1-fraction", exhausted.Sweep.TickFraction)
        .Set("against-moving", isUnsupportedRefused == true ? "unsupported" : "admitted");
    return evidence
        .Require("ran",
                 hit.HasRun == true && discrete.HasRun == true && miss.HasRun == true && exhausted.HasRun == true)
        .Require("route", hit.Sweep.Route == rigid::ContinuousRoute::ConservativeAdvancementStatic)
        .Require("hit-post", hit.Sweep.Outcome == rigid::SweepOutcome::Hit && hit.IsPostHit == true)
        .Require("not-early", hit.Sweep.TickFraction >= earliest - FRACTION_TOLERANCE)
        .Require("not-past-contact", hit.Sweep.TickFraction <= latest + FRACTION_TOLERANCE)
        .Require("pose-at-stop", math::Abs(hit.Turn - hit.Sweep.TickFraction * TURN_PER_TICK) < TURN_TOLERANCE)
        .Require("gap-kept", GetCapsuleGap(hit.Turn, center) >= CCD_TARGET * (1.0 - GAP_TOLERANCE))
        .Require("discrete-passes-through", math::Abs(discrete.Turn - TURN_PER_TICK) < TURN_TOLERANCE)
        .Require("near-miss",
                 miss.Sweep.Outcome == rigid::SweepOutcome::Miss &&
                     math::Abs(miss.Turn - TURN_PER_TICK) < TURN_TOLERANCE)
        .Require("budget-stop",
                 exhausted.Sweep.Outcome == rigid::SweepOutcome::BudgetStop && exhausted.Sweep.TickFraction < latest &&
                     math::Abs(exhausted.Turn - exhausted.Sweep.TickFraction * TURN_PER_TICK) < TURN_TOLERANCE)
        .Require("against-moving-unsupported", isUnsupportedRefused == true)
        .Finish();
}

/// First contact on a search interval boundary (issue #2029): the analytic contact placed exactly on the boundary
/// between the second and third substeps and just before and after it. Every placement reports the same hit and
/// never passes contact; a budget of two passes, exhausted before the contact interval, stops instead of missing.
bool RunAngularSearchBoundary() noexcept
{
    bool isPassing = true;
    for (const float64 offset : {-BOUNDARY_OFFSET, 0.0, BOUNDARY_OFFSET})
    {
        const PostPlacement post{ .Angle = GetAngleForContactAt(BOUNDARY_FRACTION + offset) };
        const float64 latest = GetContactFraction(post, CCD_TARGET);
        const float64 earliest = GetContactFraction(post, CCD_HIT_THRESHOLD);
        const AngularSweep sweep =
            RunAngularSweep(post, rigid::ContinuousMode::AgainstStatic, rigid::DEFAULT_CONTINUOUS_PASS_BUDGET);
        const AngularSweep exhausted = RunAngularSweep(post, rigid::ContinuousMode::AgainstStatic, 2);
        const AngularSweep miss = RunAngularSweep(
            { .Distance = CAPSULE_HALF_HEIGHT + CAPSULE_RADIUS + POST_RADIUS + 3.0 * CCD_TARGET, .Angle = post.Angle },
            rigid::ContinuousMode::AgainstStatic,
            rigid::DEFAULT_CONTINUOUS_PASS_BUDGET);
        Evidence evidence("angular-ccd-search-boundary");
        evidence.Set("contact-fraction", latest)
            .Set("outcome", GetOutcomeName(sweep.Sweep.Outcome))
            .Set("fraction", sweep.Sweep.TickFraction)
            .Set("passes", static_cast<float64>(sweep.Sweep.PassCount))
            .Set("budget-2", GetOutcomeName(exhausted.Sweep.Outcome))
            .Set("budget-2-fraction", exhausted.Sweep.TickFraction)
            .Set("nearby-miss", GetOutcomeName(miss.Sweep.Outcome));
        isPassing =
            evidence.Require("ran", sweep.HasRun == true && exhausted.HasRun == true && miss.HasRun == true)
                    .Require("same-hit", sweep.Sweep.Outcome == rigid::SweepOutcome::Hit && sweep.IsPostHit == true)
                    .Require("bracketed",
                             sweep.Sweep.TickFraction >= earliest - FRACTION_TOLERANCE &&
                                 sweep.Sweep.TickFraction <= latest + FRACTION_TOLERANCE)
                    .Require("budget-never-misses",
                             exhausted.Sweep.Outcome != rigid::SweepOutcome::Miss &&
                                 exhausted.Sweep.TickFraction <= latest + FRACTION_TOLERANCE)
                    .Require("nearby-miss", miss.Sweep.Outcome == rigid::SweepOutcome::Miss)
                    .Finish() == true &&
            isPassing == true;
    }
    return isPassing;
}
} // namespace

bool ExerciseInstalledRigidQualification() noexcept
{
    bool isPassing = true;
    for (const uint32 substeps : {rigid::DEFAULT_SUBSTEP_COUNT, DOUBLE_SUBSTEPS})
    {
        isPassing = RunStackSupportLoad(substeps) == true && isPassing == true;
        isPassing = RunBounceSequence(substeps) == true && isPassing == true;
        isPassing = RunFrictionThreshold(0.0, substeps) == true && isPassing == true;
    }
    // The tangent basis must not matter: the same incline turned about gravity.
    isPassing = RunFrictionThreshold(37.0 * DEGREE, rigid::DEFAULT_SUBSTEP_COUNT) == true && isPassing == true;
    isPassing = RunCurvedContactCoherence() == true && isPassing == true;
    for (const bool isReversed : {false, true})
    {
        for (const uint32 iterations : {1U, 4U})
        {
            for (const bool isOffCenter : {false, true})
            {
                isPassing = RunRedundantSupports(isReversed, iterations, isOffCenter) == true && isPassing == true;
            }
        }
    }
    isPassing = RunAsymmetricSpin() == true && isPassing == true;
    // Angular continuous collision through the installed SDK: issues #1193 and #2029.
    isPassing = RunAngularTransientContact() == true && isPassing == true;
    isPassing = RunAngularSearchBoundary() == true && isPassing == true;
    isPassing = RunPresentationReplay() == true && isPassing == true;
    // Extension controls from the review of issue #2030.
    isPassing = RunComplementarityOracle() == true && isPassing == true;
    for (const uint32 substeps : {rigid::DEFAULT_SUBSTEP_COUNT, DOUBLE_SUBSTEPS})
    {
        isPassing = RunStickSlipSchedule(substeps, false) == true && isPassing == true;
        isPassing = RunStickSlipSchedule(substeps, true) == true && isPassing == true;
        isPassing = RunYawTorque(substeps, 0.0) == true && isPassing == true;
    }
    isPassing = RunYawTorque(rigid::DEFAULT_SUBSTEP_COUNT, 23.0 * DEGREE) == true && isPassing == true;
    for (const float64 restitution : {1.0, 0.0})
    {
        isPassing = RunSimultaneousImpact({ .Restitution = restitution }) == true && isPassing == true;
        isPassing =
            RunSimultaneousImpact({ .Restitution = restitution, .IsReversed = true }) == true && isPassing == true;
        isPassing = RunSimultaneousImpact({ .Restitution = restitution, .SubstepCount = DOUBLE_SUBSTEPS }) == true &&
                    isPassing == true;
        isPassing =
            RunSimultaneousImpact({ .Restitution = restitution, .IterationCount = 4 }) == true && isPassing == true;
        isPassing = RunSimultaneousImpact({ .Restitution = restitution, .Stagger = 0.05 }) == true && isPassing == true;
    }
    isPassing =
        RunObliqueImpact({ .Name = "centered-frictionless", .Velocity = {0.0, -4.0, 0.0}, .Friction = 0.0 }) == true &&
        isPassing == true;
    isPassing = RunObliqueImpact(
    {
        .Name = "oblique",
        .Velocity = {3.0, -4.0, 0.0},
        .Orientation = MakeAxisAngle({0.0, 0.0, 1.0}, 20.0 * DEGREE),
    }) == true &&
                isPassing == true;
    isPassing = RunObliqueImpact(
    {
        .Name = "eccentric-spinning",
        .Velocity = {1.0, -4.0, 0.5},
        .AngularVelocity = {0.0, 2.0, 5.0},
        .Orientation = Compose(MakeAxisAngle({0.0, 0.0, 1.0}, 30.0 * DEGREE),
                               MakeAxisAngle({1.0, 0.0, 0.0}, 10.0 * DEGREE)),
    }) == true &&
                isPassing == true;
    isPassing = RunOverlapCorrection() == true && isPassing == true;
    for (const float64 yaw : {0.0, 23.0 * DEGREE})
    {
        isPassing = RunFrictionCoupling({ .Name = "off-center", .Yaw = yaw }) == true && isPassing == true;
        isPassing = RunFrictionCoupling({ .Name = "centered", .Height = 0.0, .Yaw = yaw }) == true && isPassing == true;
        isPassing =
            RunFrictionCoupling({ .Name = "frictionless", .Friction = 0.0, .Yaw = yaw }) == true && isPassing == true;
    }
    return isPassing;
}
