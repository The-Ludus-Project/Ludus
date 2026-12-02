// Behavioral comparison of PhysicsRigid with the pinned Box3D probe on shared scenes (physics gate P2.7).
//
// Each scene is described once in Ludus units (meters, kilograms, seconds, Y up), converted to both engines, and
// stepped at the same tick and substep count. Settings that decide the contact model are converted explicitly and
// compared before any parity statement: an unmatched setting withholds the conclusion. The analytic answer stays the
// acceptance oracle; Box3D's agreement is reported as evidence.
//
// Thanks to Erin Catto and the Box3D contributors (https://github.com/erincatto/box3d, MIT license) for the engine
// compared here. The drop report's overview of windows with paired samples on demand follows Ben Shneiderman, "The
// Eyes Have It: A Task by Data Type Taxonomy for Information Visualizations", IEEE Symposium on Visual Languages,
// 1996, and the windowed simulation-to-measurement residuals of Louis et al., "Visual Exploration and Analysis of
// Simulation and Testing Data in Motor Engineering", figures 5-8. The incline comparison declares its intended use
// and the settings it is valid for, after Robert G. Sargent, "Verification and Validation of Simulation Models",
// sections 1-2, and Ågren et al., "The Automotive Virtual Verification Ecosystem".
//
// Usage: ludus_physics_comparison [--samples]   (--samples prints every paired drop sample)

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

#include <box3d/box3d.h>

#include <cstring>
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
using ludus::foundation::uint32;
using ludus::foundation::usize;
using math::Vector3d;

constexpr float64 TICK = rigid::DEFAULT_TICK_SECONDS;
constexpr uint32 DROP_TICKS = 120;
constexpr float64 BALL_RADIUS = 0.25;
constexpr float64 DROP_CENTER_HEIGHT = 2.0;
constexpr float64 FLOOR_HALF = 0.5;
constexpr float64 SLOPE_HALF = 0.5;
constexpr float64 BLOCK_HALF = 0.25;
constexpr float64 DEGREE = math::kPi / 180.0;
constexpr uint32 PRINT_PRECISION = 9;
/// Impact window on the shared tick axis: from two ticks before the earliest onset to four after it.
constexpr uint32 IMPACT_BEFORE = 2;
constexpr uint32 IMPACT_AFTER = 4;
/// Free flight before contact matches the semi-implicit Euler closed form to float64 rounding.
constexpr float64 FREE_FLIGHT_TOLERANCE = 1.0e-9;
/// Incline window and the declared classification thresholds, fixed before any trace is collected.
constexpr uint32 INCLINE_SETTLE_TICKS = 15;
constexpr uint32 INCLINE_WINDOW_TICKS = 60;
constexpr float64 REST_DISPLACEMENT_METERS = 5.0e-3;
constexpr float64 REST_SPEED = 1.0e-2;
constexpr float64 SLIDE_FRACTION_OF_ANALYTIC = 0.5;
constexpr float64 INCLINE_MARGIN_DEGREES = 5.0;

/// The settings that decide the compared behavior, in Ludus units, converted once for both engines.
struct SceneSettings final
{
    float64 GravityMetersPerSecondSquared = rigid::STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED;
    float64 TickSeconds = TICK;
    uint32 SubstepCount = rigid::DEFAULT_SUBSTEP_COUNT;
    float64 ContactHertz = rigid::DEFAULT_CONTACT_HERTZ;
    float64 ContactDampingRatio = rigid::DEFAULT_CONTACT_DAMPING_RATIO;
    float64 MaxCorrectionSpeed = rigid::DEFAULT_MAX_CORRECTION_SPEED_METERS_PER_SECOND;
    float64 RestitutionThreshold = rigid::DEFAULT_RESTITUTION_THRESHOLD_METERS_PER_SECOND;
    float64 Friction = 0.6;
    float64 Restitution = 0.0;
    float64 DensityKilogramsPerCubicMeter = rigid::DEFAULT_DENSITY_KILOGRAMS_PER_CUBIC_METER;
};

/// The first setting two engines' runs disagree on, or nullptr when every one matches.
const char* FindUnmatchedSetting(const SceneSettings& first, const SceneSettings& second) noexcept
{
    if (first.GravityMetersPerSecondSquared != second.GravityMetersPerSecondSquared)
    {
        return "gravity";
    }
    if (first.TickSeconds != second.TickSeconds || first.SubstepCount != second.SubstepCount)
    {
        return "tick";
    }
    if (first.ContactHertz != second.ContactHertz || first.ContactDampingRatio != second.ContactDampingRatio ||
        first.MaxCorrectionSpeed != second.MaxCorrectionSpeed)
    {
        return "contact-softness";
    }
    if (first.RestitutionThreshold != second.RestitutionThreshold || first.Restitution != second.Restitution)
    {
        return "restitution";
    }
    if (first.Friction != second.Friction)
    {
        return "friction";
    }
    return first.DensityKilogramsPerCubicMeter != second.DensityKilogramsPerCubicMeter ? "density" : nullptr;
}

void PrintSettings(const char* engine, const SceneSettings& settings) noexcept
{
    std::cout << "physics-comparison settings engine=" << engine
              << " gravity=" << settings.GravityMetersPerSecondSquared << " tick=" << settings.TickSeconds
              << " substeps=" << settings.SubstepCount << " contact-hertz=" << settings.ContactHertz
              << " damping-ratio=" << settings.ContactDampingRatio
              << " max-correction-speed=" << settings.MaxCorrectionSpeed
              << " restitution-threshold=" << settings.RestitutionThreshold << " friction=" << settings.Friction
              << " restitution=" << settings.Restitution << " density=" << settings.DensityKilogramsPerCubicMeter
              << '\n';
}

/// One tick's vertical state of a dropped ball, after the step.
struct DropSample final
{
    float64 Y = 0.0;
    float64 VelocityY = 0.0;
    bool IsAvailable = false;
};

/// Rotation about +Z by `angle`, in Ludus's float32 quaternion.
math::Quaternion MakeRollQuaternion(float64 angle) noexcept
{
    return {0.0f, 0.0f, static_cast<float32>(math::Sin(0.5 * angle)), static_cast<float32>(math::Cos(0.5 * angle))};
}

// ---- Ludus ------------------------------------------------------------------------------------------------------

class LudusScene final
{
public:
    [[nodiscard]] bool TryInitialize(const SceneSettings& settings) noexcept
    {
        constexpr uint32 CAPACITY = 8;
        constexpr uint32 POINTS = 32;
        if (mStore.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success)
        {
            return false;
        }
        rigid::ContactSolverSettings solver;
        solver.ContactHertz = settings.ContactHertz;
        solver.ContactDampingRatio = settings.ContactDampingRatio;
        solver.MaxCorrectionSpeedMetersPerSecond = settings.MaxCorrectionSpeed;
        solver.RestitutionThresholdMetersPerSecond = settings.RestitutionThreshold;
        return mWorld.TryInitialize(mStore,
                                    {
                                        .MaxBodies = CAPACITY,
                                        .MaxColliders = CAPACITY,
                                        .MaxPendingCommands = CAPACITY,
                                        .TickSeconds = settings.TickSeconds,
                                        .SubstepCount = settings.SubstepCount,
                                        .GravityWorld = {0.0, -settings.GravityMetersPerSecondSquared, 0.0},
                                        .MaxContactPairs = CAPACITY,
                                        .MaxContactPoints = POINTS,
                                        .MaxSolverRows = POINTS * rigid::CONTACT_POINT_ROW_COUNT,
                                        .MaxIslands = CAPACITY,
                                        .MaxSurfaceMaterials = 1,
                                        .Solver = solver,
                                    }) == rigid::Status::Success &&
               mWorld.TrySetSurfaceMaterial(1,
                                            {
                                                .Friction = settings.Friction,
                                                .Restitution = settings.Restitution,
                                            }) == rigid::Status::Success;
    }

    [[nodiscard]] bool TryAdd(rigid::MotionType motion,
                              const collision::ConvexShape& shape,
                              const collision::RigidPose& pose,
                              float64 density,
                              rigid::BodyHandle& outBody) noexcept
    {
        collision::ShapeHandle handle;
        if (mStore.TryAddPrimitive(shape, handle) != collision::Status::Success)
        {
            return false;
        }
        const rigid::BodyColliderDescription collider
        {
            .Shape = handle,
            .DensityKilogramsPerCubicMeter = density,
            .Material = 1,
        };
        return mWorld.TryCreateBody(
                   {
                       .Motion = motion,
                       .Pose = pose,
                       .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&collider, 1),
                   },
                   outBody) == rigid::Status::Success;
    }

    [[nodiscard]] rigid::RigidWorld& GetWorld() noexcept
    {
        return mWorld;
    }

private:
    collision::GeometryStore mStore;
    rigid::RigidWorld mWorld;
};

bool RunLudusDrop(const SceneSettings& settings, float64 centerHeight, Array<DropSample>& outTrace) noexcept
{
    LudusScene scene;
    rigid::BodyHandle floor;
    rigid::BodyHandle ball;
    if (scene.TryInitialize(settings) == false ||
        scene.TryAdd(rigid::MotionType::Static,
                     collision::MakeBoxShape({10.0, FLOOR_HALF, 10.0}),
                     { .PositionWorld = {0.0, -FLOOR_HALF, 0.0} },
                     settings.DensityKilogramsPerCubicMeter,
                     floor) == false ||
        scene.TryAdd(rigid::MotionType::Dynamic,
                     collision::MakeSphereShape(BALL_RADIUS),
                     { .PositionWorld = {0.0, centerHeight, 0.0} },
                     settings.DensityKilogramsPerCubicMeter,
                     ball) == false)
    {
        return false;
    }
    outTrace.Clear();
    for (uint32 tick = 0; tick < DROP_TICKS; ++tick)
    {
        rigid::BodyState state;
        if (scene.GetWorld().Step().Result != rigid::Status::Success ||
            scene.GetWorld().TryGetBodyState(ball, state) != rigid::Status::Success)
        {
            return false;
        }
        outTrace.Add(
        {
            .Y = state.Pose.PositionWorld.Y,
            .VelocityY = state.LinearVelocityWorld.Y,
            .IsAvailable = true,
        });
    }
    return true;
}

/// Displacement down the slope over the window and the speed at its end.
struct InclineResult final
{
    float64 DownhillMeters = 0.0;
    float64 SpeedAtEnd = 0.0;
};

/// The downhill unit vector of a plane rolled by `angle` about +Z: its rotated -X axis points down for angle > 0.
Vector3d GetDownhill(float64 angle) noexcept
{
    return {-math::Cos(angle), -math::Sin(angle), 0.0};
}

Vector3d GetSlopeNormal(float64 angle) noexcept
{
    return {-math::Sin(angle), math::Cos(angle), 0.0};
}

bool RunLudusIncline(const SceneSettings& settings, float64 angle, InclineResult& outResult) noexcept
{
    LudusScene scene;
    rigid::BodyHandle slope;
    rigid::BodyHandle block;
    const math::Quaternion roll = MakeRollQuaternion(angle);
    const Vector3d normal = GetSlopeNormal(angle);
    if (scene.TryInitialize(settings) == false ||
        scene.TryAdd(rigid::MotionType::Static,
                     collision::MakeBoxShape({10.0, SLOPE_HALF, 10.0}),
                     { .PositionWorld = {}, .OrientationWorld = roll },
                     settings.DensityKilogramsPerCubicMeter,
                     slope) == false ||
        scene.TryAdd(rigid::MotionType::Dynamic,
                     collision::MakeBoxShape({BLOCK_HALF, BLOCK_HALF, BLOCK_HALF}),
                     { .PositionWorld = normal * (SLOPE_HALF + BLOCK_HALF), .OrientationWorld = roll },
                     settings.DensityKilogramsPerCubicMeter,
                     block) == false)
    {
        return false;
    }
    Vector3d start{};
    rigid::BodyState state;
    for (uint32 tick = 0; tick < INCLINE_SETTLE_TICKS + INCLINE_WINDOW_TICKS; ++tick)
    {
        if (scene.GetWorld().Step().Result != rigid::Status::Success ||
            scene.GetWorld().TryGetBodyState(block, state) != rigid::Status::Success)
        {
            return false;
        }
        if (tick + 1 == INCLINE_SETTLE_TICKS)
        {
            start = state.CenterOfMassWorld;
        }
    }
    outResult.DownhillMeters = math::Dot(state.CenterOfMassWorld - start, GetDownhill(angle));
    outResult.SpeedAtEnd = math::Length(state.LinearVelocityWorld);
    return true;
}

// ---- Box3D ------------------------------------------------------------------------------------------------------

/// Widen a Box3D float32 vector to Ludus's float64.
Vector3d FromBox3D(b3Vec3 value) noexcept
{
    return {static_cast<float64>(value.x), static_cast<float64>(value.y), static_cast<float64>(value.z)};
}

b3Vec3 ToBox3D(Vector3d value) noexcept
{
    return {static_cast<float>(value.X), static_cast<float>(value.Y), static_cast<float>(value.Z)};
}

class Box3DScene final
{
public:
    explicit Box3DScene(const SceneSettings& settings) noexcept : mSettings(settings)
    {
        b3WorldDef world = b3DefaultWorldDef();
        world.gravity = {0.0f, static_cast<float>(-settings.GravityMetersPerSecondSquared), 0.0f};
        world.contactHertz = static_cast<float>(settings.ContactHertz);
        world.contactDampingRatio = static_cast<float>(settings.ContactDampingRatio);
        world.contactSpeed = static_cast<float>(settings.MaxCorrectionSpeed);
        world.restitutionThreshold = static_cast<float>(settings.RestitutionThreshold);
        world.enableSleep = false;
        mWorld = b3CreateWorld(&world);
    }

    Box3DScene(const Box3DScene&) = delete;
    Box3DScene& operator=(const Box3DScene&) = delete;
    Box3DScene(Box3DScene&&) = delete;
    Box3DScene& operator=(Box3DScene&&) = delete;

    ~Box3DScene() noexcept
    {
        b3DestroyWorld(mWorld);
    }

    b3BodyId AddSphere(b3BodyType type, Vector3d position) noexcept
    {
        const b3BodyId body = makeBody(type, position, 0.0);
        const b3ShapeDef shape = makeShapeDef();
        const b3Sphere sphere{ .center = {0.0f, 0.0f, 0.0f}, .radius = static_cast<float>(BALL_RADIUS) };
        (void)b3CreateSphereShape(body, &shape, &sphere);
        return body;
    }

    b3BodyId AddBox(b3BodyType type, Vector3d position, float64 angle, Vector3d halfExtents) noexcept
    {
        const b3BodyId body = makeBody(type, position, angle);
        const b3ShapeDef shape = makeShapeDef();
        const b3BoxHull box = b3MakeBoxHull(static_cast<float>(halfExtents.X),
                                            static_cast<float>(halfExtents.Y),
                                            static_cast<float>(halfExtents.Z));
        (void)b3CreateHullShape(body, &shape, &box.base);
        return body;
    }

    void Step() noexcept
    {
        b3World_Step(mWorld, static_cast<float>(mSettings.TickSeconds), static_cast<int>(mSettings.SubstepCount));
    }

private:
    b3BodyId makeBody(b3BodyType type, Vector3d position, float64 angle) noexcept
    {
        b3BodyDef body = b3DefaultBodyDef();
        body.type = type;
        body.position = ToBox3D(position);
        body.rotation = b3MakeQuatFromAxisAngle({0.0f, 0.0f, 1.0f}, static_cast<float>(angle));
        body.enableSleep = false;
        return b3CreateBody(mWorld, &body);
    }

    b3ShapeDef makeShapeDef() const noexcept
    {
        b3ShapeDef shape = b3DefaultShapeDef();
        shape.density = static_cast<float>(mSettings.DensityKilogramsPerCubicMeter);
        shape.baseMaterial.friction = static_cast<float>(mSettings.Friction);
        shape.baseMaterial.restitution = static_cast<float>(mSettings.Restitution);
        return shape;
    }

    SceneSettings mSettings;
    b3WorldId mWorld{};
};

bool RunBox3DDrop(const SceneSettings& settings, float64 centerHeight, Array<DropSample>& outTrace) noexcept
{
    Box3DScene scene(settings);
    (void)scene.AddBox(b3_staticBody, {0.0, -FLOOR_HALF, 0.0}, 0.0, {10.0, FLOOR_HALF, 10.0});
    const b3BodyId ball = scene.AddSphere(b3_dynamicBody, {0.0, centerHeight, 0.0});
    outTrace.Clear();
    for (uint32 tick = 0; tick < DROP_TICKS; ++tick)
    {
        scene.Step();
        const Vector3d position = FromBox3D(b3Body_GetPosition(ball));
        const Vector3d velocity = FromBox3D(b3Body_GetLinearVelocity(ball));
        outTrace.Add({ .Y = position.Y, .VelocityY = velocity.Y, .IsAvailable = true });
    }
    return true;
}

bool RunBox3DIncline(const SceneSettings& settings, float64 angle, InclineResult& outResult) noexcept
{
    Box3DScene scene(settings);
    (void)scene.AddBox(b3_staticBody, {}, angle, {10.0, SLOPE_HALF, 10.0});
    const b3BodyId block = scene.AddBox(b3_dynamicBody,
                                        GetSlopeNormal(angle) * (SLOPE_HALF + BLOCK_HALF),
                                        angle,
                                        {BLOCK_HALF, BLOCK_HALF, BLOCK_HALF});
    Vector3d start{};
    Vector3d position{};
    Vector3d velocity{};
    for (uint32 tick = 0; tick < INCLINE_SETTLE_TICKS + INCLINE_WINDOW_TICKS; ++tick)
    {
        scene.Step();
        position = FromBox3D(b3Body_GetPosition(block));
        velocity = FromBox3D(b3Body_GetLinearVelocity(block));
        if (tick + 1 == INCLINE_SETTLE_TICKS)
        {
            start = position;
        }
    }
    outResult.DownhillMeters = math::Dot(position - start, GetDownhill(angle));
    outResult.SpeedAtEnd = math::Length(velocity);
    return true;
}

// ---- Drop report ------------------------------------------------------------------------------------------------

/// The first tick whose vertical velocity rose: the contact impulse arrived. DROP_TICKS when it never did.
uint32 FindOnset(const Array<DropSample>& trace) noexcept
{
    for (usize tick = 1; tick < trace.GetSize(); ++tick)
    {
        if (trace[tick].IsAvailable == true && trace[tick - 1].IsAvailable == true &&
            trace[tick].VelocityY > trace[tick - 1].VelocityY)
        {
            return static_cast<uint32>(tick);
        }
    }
    return DROP_TICKS;
}

/// Highest ball bottom after the onset.
float64 FindApex(const Array<DropSample>& trace, uint32 onset) noexcept
{
    float64 apex = 0.0;
    for (usize tick = onset; tick < trace.GetSize(); ++tick)
    {
        apex = math::Max(apex, trace[tick].Y - BALL_RADIUS);
    }
    return apex;
}

/// Residuals of one window on the shared tick axis.
struct WindowResiduals final
{
    const char* Name = "";
    uint32 Begin = 0;
    uint32 End = 0;
    float64 MaxPosition = 0.0;
    float64 MaxVelocity = 0.0;
    uint32 MaxVelocityTick = 0;
    uint32 UnavailableCount = 0;
};

/// The report of one paired drop comparison.
struct DropReport final
{
    uint32 FirstOnset = 0;
    uint32 SecondOnset = 0;
    float64 FirstApex = 0.0;
    float64 SecondApex = 0.0;
    float64 FullRunVelocityRms = 0.0;
    WindowResiduals Windows[3]{};
    /// The window and tick with the largest velocity residual.
    const char* WorstWindow = "";
    uint32 WorstTick = 0;
};

DropReport CompareDrops(const char* label,
                        const Array<DropSample>& first,
                        const Array<DropSample>& second,
                        bool shouldPrintSamples) noexcept
{
    DropReport report;
    report.FirstOnset = FindOnset(first);
    report.SecondOnset = FindOnset(second);
    report.FirstApex = FindApex(first, report.FirstOnset);
    report.SecondApex = FindApex(second, report.SecondOnset);
    const uint32 onset = math::Min(report.FirstOnset, report.SecondOnset);
    const uint32 impactBegin = onset > IMPACT_BEFORE ? onset - IMPACT_BEFORE : 0;
    const uint32 impactEnd = math::Min(onset + IMPACT_AFTER, DROP_TICKS);
    report.Windows[0] = { .Name = "pre-contact", .Begin = 0, .End = impactBegin };
    report.Windows[1] = { .Name = "impact", .Begin = impactBegin, .End = impactEnd };
    report.Windows[2] = { .Name = "recovery", .Begin = impactEnd, .End = DROP_TICKS };
    float64 squaredSum = 0.0;
    uint32 pairedCount = 0;
    float64 worst = -1.0;
    for (WindowResiduals& window : report.Windows)
    {
        for (uint32 tick = window.Begin; tick < window.End; ++tick)
        {
            const bool isPaired = tick < first.GetSize() && tick < second.GetSize() &&
                                  first[tick].IsAvailable == true && second[tick].IsAvailable == true;
            if (isPaired == false)
            {
                ++window.UnavailableCount;
                if (shouldPrintSamples == true || window.Name == report.Windows[1].Name)
                {
                    std::cout << "physics-comparison drop-sample case=" << label << " tick=" << tick
                              << " unavailable\n";
                }
                continue;
            }
            const float64 position = first[tick].Y - second[tick].Y;
            const float64 velocity = first[tick].VelocityY - second[tick].VelocityY;
            squaredSum += velocity * velocity;
            ++pairedCount;
            window.MaxPosition = math::Max(window.MaxPosition, math::Abs(position));
            if (math::Abs(velocity) > window.MaxVelocity)
            {
                window.MaxVelocity = math::Abs(velocity);
                window.MaxVelocityTick = tick;
            }
            if (math::Abs(velocity) > worst)
            {
                worst = math::Abs(velocity);
                report.WorstWindow = window.Name;
                report.WorstTick = tick;
            }
            if (shouldPrintSamples == true || window.Name == report.Windows[1].Name)
            {
                std::cout << "physics-comparison drop-sample case=" << label << " window=" << window.Name
                          << " tick=" << tick << " y=" << first[tick].Y << ',' << second[tick].Y
                          << " vy=" << first[tick].VelocityY << ',' << second[tick].VelocityY
                          << " residual-y=" << position << " residual-vy=" << velocity << '\n';
            }
        }
    }
    report.FullRunVelocityRms = pairedCount > 0 ? math::Sqrt(squaredSum / pairedCount) : 0.0;
    std::cout << "physics-comparison drop case=" << label << " onset=" << report.FirstOnset << ',' << report.SecondOnset
              << " apex=" << report.FirstApex << ',' << report.SecondApex
              << " full-run-vy-rms=" << report.FullRunVelocityRms << " worst=" << report.WorstWindow << '@'
              << report.WorstTick << '\n';
    for (const WindowResiduals& window : report.Windows)
    {
        std::cout << "physics-comparison drop-window case=" << label << " window=" << window.Name
                  << " ticks=" << window.Begin << '-' << window.End << " max-residual-y=" << window.MaxPosition
                  << " max-residual-vy=" << window.MaxVelocity << '@' << window.MaxVelocityTick
                  << " unavailable=" << window.UnavailableCount << '\n';
    }
    return report;
}

/// The independently expected motion of a block on an incline, from the Coulomb threshold.
enum class Motion : uint32
{
    Rest,
    Slide,
    Indeterminate,
};

const char* GetMotionName(Motion motion) noexcept
{
    return motion == Motion::Rest ? "rest" : (motion == Motion::Slide ? "slide" : "indeterminate");
}

Motion Classify(const InclineResult& result, float64 analyticDisplacement) noexcept
{
    if (math::Abs(result.DownhillMeters) <= REST_DISPLACEMENT_METERS && result.SpeedAtEnd <= REST_SPEED)
    {
        return Motion::Rest;
    }
    return result.DownhillMeters >= SLIDE_FRACTION_OF_ANALYTIC * analyticDisplacement ? Motion::Slide
                                                                                      : Motion::Indeterminate;
}

/// Run one incline case on both engines and report the classifications. Returns whether Ludus met the oracle.
bool CompareIncline(const char* label,
                    float64 angle,
                    const SceneSettings& ludusSettings,
                    const SceneSettings& box3dSettings,
                    bool& inoutIsParityWithheld) noexcept
{
    const float64 mu = ludusSettings.Friction;
    const float64 gravity = ludusSettings.GravityMetersPerSecondSquared;
    const Motion expected = math::Sin(angle) < mu * math::Cos(angle) ? Motion::Rest : Motion::Slide;
    const float64 acceleration = math::Max(0.0, gravity * (math::Sin(angle) - mu * math::Cos(angle)));
    // Displacement over the window starting from the settle tick's speed, a lower bound: from rest.
    const float64 windowSeconds = INCLINE_WINDOW_TICKS * TICK;
    const float64 analytic = 0.5 * acceleration * windowSeconds * windowSeconds;
    InclineResult ludus;
    InclineResult box3d;
    if (RunLudusIncline(ludusSettings, angle, ludus) == false || RunBox3DIncline(box3dSettings, angle, box3d) == false)
    {
        return false;
    }
    const Motion ludusMotion = Classify(ludus, analytic);
    const Motion box3dMotion = Classify(box3d, analytic);
    const char* unmatched = FindUnmatchedSetting(ludusSettings, box3dSettings);
    inoutIsParityWithheld = unmatched != nullptr;
    const char* parity = unmatched != nullptr ? "withheld" : (ludusMotion == box3dMotion ? "agree" : "disagree");
    std::cout << "physics-comparison incline case=" << label << " angle-degrees=" << angle / DEGREE
              << " threshold-degrees=" << math::Atan2(mu, 1.0) / DEGREE << " mu=" << mu
              << " expected=" << GetMotionName(expected) << " analytic-downhill=" << analytic
              << " ludus=" << GetMotionName(ludusMotion) << " ludus-downhill=" << ludus.DownhillMeters
              << " ludus-speed=" << ludus.SpeedAtEnd << " box3d=" << GetMotionName(box3dMotion)
              << " box3d-downhill=" << box3d.DownhillMeters << " box3d-speed=" << box3d.SpeedAtEnd
              << " parity=" << parity;
    if (unmatched != nullptr)
    {
        std::cout << " unmatched=" << unmatched;
    }
    std::cout << '\n';
    return ludusMotion == expected;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    const bool shouldPrintSamples = argumentCount > 1 && std::strcmp(arguments[1], "--samples") == 0;
    std::cout << std::setprecision(PRINT_PRECISION);
    std::cout << "physics-comparison engines ludus-solver-revision=" << rigid::RIGID_SOLVER_REVISION
              << " box3d-commit=" << LUDUS_BOX3D_COMMIT << " box3d-precision=float32 box3d-simd=off\n";
    bool isPassing = true;

    // Drop and rebound: a 0.25 m ball from a 2 m center height onto a static floor, restitution 0.5.
    SceneSettings drop;
    drop.Restitution = 0.5;
    PrintSettings("ludus", drop);
    PrintSettings("box3d", drop);
    Array<DropSample> ludusDrop;
    Array<DropSample> box3dDrop;
    if (RunLudusDrop(drop, DROP_CENTER_HEIGHT, ludusDrop) == false ||
        RunBox3DDrop(drop, DROP_CENTER_HEIGHT, box3dDrop) == false)
    {
        std::cout << "physics-comparison result=FAIL FAILED:drop-run\n";
        return 1;
    }
    // Oracle: Ludus's free flight before contact is the closed form v = -g t.
    const uint32 ludusOnset = FindOnset(ludusDrop);
    float64 freeFlightError = 0.0;
    for (uint32 tick = 0; tick + 1 < ludusOnset; ++tick)
    {
        const float64 expected = -drop.GravityMetersPerSecondSquared * TICK * (tick + 1);
        freeFlightError = math::Max(freeFlightError, math::Abs(ludusDrop[tick].VelocityY - expected));
    }
    std::cout << "physics-comparison oracle drop-free-flight-error=" << freeFlightError << '\n';
    isPassing = isPassing == true && freeFlightError <= FREE_FLIGHT_TOLERANCE;
    const DropReport engines = CompareDrops("ludus-vs-box3d", ludusDrop, box3dDrop, shouldPrintSamples);
    (void)engines;

    // Control 1: a matched trace has no residual anywhere.
    const DropReport matched = CompareDrops("box3d-vs-box3d", box3dDrop, box3dDrop, false);
    isPassing = isPassing == true && matched.FullRunVelocityRms == 0.0 && matched.FirstOnset == matched.SecondOnset;

    // Control 2: an independently generated comparator-side trace whose impact is one tick later, from a drop height
    // raised until Box3D's own onset moves by exactly one tick. The report must place the largest residual in the
    // impact window at the onset, although the full-run error stays small.
    constexpr float64 RAISE_STEP = 0.005;
    constexpr uint32 MAX_RAISES = 60;
    const uint32 box3dOnset = FindOnset(box3dDrop);
    Array<DropSample> shifted;
    float64 raise = 0.0;
    bool hasShifted = false;
    for (uint32 attempt = 1; attempt <= MAX_RAISES && hasShifted == false; ++attempt)
    {
        raise = RAISE_STEP * attempt;
        (void)RunBox3DDrop(drop, DROP_CENTER_HEIGHT + raise, shifted);
        hasShifted = FindOnset(shifted) == box3dOnset + 1;
    }
    std::cout << "physics-comparison control shifted-drop raise=" << raise << " generated=" << hasShifted << '\n';
    const DropReport shift = CompareDrops("box3d-vs-shifted", box3dDrop, shifted, false);
    const bool isShiftLocated = hasShifted == true && std::strcmp(shift.WorstWindow, "impact") == 0 &&
                                (shift.WorstTick == box3dOnset || shift.WorstTick == box3dOnset + 1);
    std::cout << "physics-comparison control shifted-drop located=" << isShiftLocated
              << " impact-max-vy=" << shift.Windows[1].MaxVelocity << " full-run-vy-rms=" << shift.FullRunVelocityRms
              << '\n';
    isPassing = isPassing == true && isShiftLocated == true;

    // Inclined rest (the P2.5 friction fixture): mu 0.6, inclines 5 degrees either side of atan(0.6).
    SceneSettings incline;
    incline.Friction = 0.6;
    PrintSettings("ludus", incline);
    PrintSettings("box3d", incline);
    const float64 threshold = math::Atan2(incline.Friction, 1.0);
    bool isWithheld = false;
    isPassing =
        CompareIncline("below-threshold", threshold - INCLINE_MARGIN_DEGREES * DEGREE, incline, incline, isWithheld) ==
            true &&
        isPassing == true && isWithheld == false;
    isPassing =
        CompareIncline("above-threshold", threshold + INCLINE_MARGIN_DEGREES * DEGREE, incline, incline, isWithheld) ==
            true &&
        isPassing == true && isWithheld == false;
    // Control: Box3D given half the friction. The report must name the setting and withhold parity.
    SceneSettings unmatched = incline;
    unmatched.Friction = 0.3;
    PrintSettings("box3d-unmatched", unmatched);
    const bool isControlOracle = CompareIncline("unmatched-friction-control",
                                                threshold + INCLINE_MARGIN_DEGREES * DEGREE,
                                                incline,
                                                unmatched,
                                                isWithheld);
    isPassing = isPassing == true && isControlOracle == true && isWithheld == true;

    std::cout << "physics-comparison result=" << (isPassing == true ? "pass" : "FAIL") << '\n';
    return isPassing == true ? 0 : 1;
}
