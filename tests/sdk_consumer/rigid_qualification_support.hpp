#pragma once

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
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <iomanip>
#include <iostream>

namespace ludus::sdk_rigid_test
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

inline constexpr float64 GRAVITY = rigid::STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED;
inline constexpr float64 TICK = rigid::DEFAULT_TICK_SECONDS;
inline constexpr uint32 SECOND_TICKS = 60;
inline constexpr float64 DEGREE = math::kPi / 180.0;
inline constexpr uint32 DOUBLE_SUBSTEPS = 2 * rigid::DEFAULT_SUBSTEP_COUNT;
inline constexpr uint32 SCENE_SHAPES = 32;
inline constexpr uint32 SCENE_BODIES = 32;
inline constexpr uint32 SCENE_COMMANDS = 64;
inline constexpr uint32 SCENE_PAIRS = 128;
inline constexpr uint32 SCENE_POINTS = 512;
inline constexpr uint32 SCENE_MATERIALS = 8;
inline constexpr uint32 EVIDENCE_PRECISION = 7;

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

inline Quaternion MakeAxisAngle(Vector3d axis, float64 angle) noexcept
{
    const float64 sine = math::Sin(0.5 * angle) / math::Length(axis);
    return {static_cast<float32>(axis.X * sine),
            static_cast<float32>(axis.Y * sine),
            static_cast<float32>(axis.Z * sine),
            static_cast<float32>(math::Cos(0.5 * angle))};
}

/// Apply `second`, then `first`, renormalized.
inline Quaternion Compose(Quaternion first, Quaternion second) noexcept
{
    Quaternion composed{};
    const math::MathStatus status = math::TryNormalize(first * second, composed);
    return status == math::MathStatus::Success ? composed : Quaternion{};
}

inline Vector3d RotateVector(Quaternion rotation, Vector3d value) noexcept
{
    const Vector3d axis{static_cast<float64>(rotation.X),
                        static_cast<float64>(rotation.Y),
                        static_cast<float64>(rotation.Z)};
    const Vector3d twiceCross = math::Cross(axis, value) * 2.0;
    return value + twiceCross * static_cast<float64>(rotation.W) + math::Cross(axis, twiceCross);
}

inline float64 GetRelativeError(float64 measured, float64 expected) noexcept
{
    return math::Abs(measured - expected) / math::Abs(expected);
}

struct SceneSettings final
{
    uint32 SubstepCount = rigid::DEFAULT_SUBSTEP_COUNT;
    Vector3d GravityWorld{0.0, -GRAVITY, 0.0};
    rigid::ContactSolverSettings Solver{};
    uint32 MaxJoints = 0;
    float64 TickSeconds = TICK;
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
                                             .TickSeconds = settings.TickSeconds,
                                             .SubstepCount = settings.SubstepCount,
                                             .GravityWorld = settings.GravityWorld,
                                             .MaxContactPairs = SCENE_PAIRS,
                                             .MaxContactPoints = SCENE_POINTS,
                                             .MaxSolverRows = SCENE_POINTS * rigid::CONTACT_POINT_ROW_COUNT,
                                             .MaxIslands = SCENE_BODIES,
                                             .MaxSurfaceMaterials = SCENE_MATERIALS,
                                             .MaxMaterialPairOverrides = SCENE_MATERIALS,
                                             .Solver = settings.Solver,
                                             .MaxJoints = settings.MaxJoints,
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

    void Step(bool shouldCaptureContacts = true) noexcept
    {
        mIsHealthy = mIsHealthy == true && World.Step().Result == rigid::Status::Success;
        mPointCount = 0;
        if (shouldCaptureContacts == false)
        {
            return;
        }
        rigid::ContactExportResult exported;
        mIsHealthy =
            mIsHealthy == true &&
            World.TryExportContacts(BorrowedView<rigid::ContactPointState>(mPoints.GetData(), mPoints.GetSize()),
                                    exported) == rigid::Status::Success &&
            exported.IsComplete == true;
        mPointCount = exported.WrittenCount;
    }

    void StepTicks(uint32 tickCount, bool shouldCaptureContacts = true) noexcept
    {
        for (uint32 tick = 0; tick < tickCount; ++tick)
        {
            Step(shouldCaptureContacts);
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

inline constexpr float64 CUBE_HALF = 0.5;

inline float64 ComputeKineticEnergy(Scene& inoutScene, rigid::BodyHandle body) noexcept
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
} // namespace ludus::sdk_rigid_test
