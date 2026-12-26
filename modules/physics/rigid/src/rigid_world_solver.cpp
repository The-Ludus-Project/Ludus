// The serial contact solver of a RigidWorld: islands, row preparation, warm starting, soft-constraint solve and
// relaxation passes, restitution, and row diagnostics.
//
// Thanks to Erin Catto, "Solver2D", Box2D blog, 2024, https://box2d.org/posts/2024/02/solver2d/, sections "Soft
// Step" and "Relax", for the solver structure adopted here: per substep integrate velocities, warm start, solve
// with a soft position bias, integrate poses, then relax without the bias; restitution once after the substeps.
// The soft-constraint coefficients follow the same author's "Solver2D" and "Soft Constraints" (GDC 2011), which
// convert a frequency in hertz and a damping ratio into a bias rate, mass scale and impulse scale for the substep
// duration. Ludus adapts the structure to 3D: two friction rows per point projected together onto the Coulomb disk
// rather than one 2D tangent row, a world inverse inertia held for the tick, an allowed penetration that leaves the
// soft bias inactive, and restitution that never pulls bodies together. No Box2D code is copied.
//
// Thanks to Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
// Villemin, "Building an Orthonormal Basis, Revisited", Journal of Computer Graphics Techniques 6(1), 2017,
// https://jcgt.org/published/0006/01/01/, for the branchless friction basis of a contact normal.

#include "internal/rigid_world_solver.h"

#include "internal/rigid_math.h"
#include "internal/rigid_world_motion.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/solver.h>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;
using internal::SolverPhase;
using internal::SolverRowBound;
using internal::SolverRowKind;
using internal::SolverTrace;
using internal::SolverTraceRow;
using math::Vector3d;

/// The contact stiffness may not exceed this fraction of the substep rate: stiffer springs are not resolved by one
/// substep and would add energy.
constexpr float64 MAX_HERTZ_PER_SUBSTEP_RATE = 0.25;
/// Contacts against a static or kinematic body are this many times stiffer, because only one side yields.
constexpr float64 INFINITE_MASS_HERTZ_FACTOR = 2.0;
/// Patch sliding speed, meters per second, above which the friction basis follows the sliding direction.
constexpr float64 MIN_FRICTION_ALIGNMENT_SPEED_METERS_PER_SECOND = 1.0e-3;
/// Relative tolerance at which a friction impulse counts as on its Coulomb bound.
constexpr float64 FRICTION_BOUND_RELATIVE_TOLERANCE = 1.0e-9;
/// Index of each friction row in a point's pair of tangent values.
constexpr usize FIRST_TANGENT = 0;
constexpr usize SECOND_TANGENT = 1;

using BodySlot = RigidWorldSolver::BodySlot;
using ContactTables = RigidWorldSolver::ContactTables;
using Endpoints = RigidWorldSolver::Endpoints;
using SolverBody = RigidWorldSolver::SolverBody;
using SolverManifold = RigidWorldSolver::SolverManifold;
using SolverPoint = RigidWorldSolver::SolverPoint;

[[nodiscard]] float64 GetSubstepSeconds(const RigidWorldSettings& settings) noexcept
{
    return settings.TickSeconds / static_cast<float64>(settings.SubstepCount);
}

/// Effective stiffness of contacts between two dynamic bodies, after the substep clamp.
[[nodiscard]] float64 GetContactHertz(const RigidWorldSettings& settings) noexcept
{
    return math::Min(settings.Solver.ContactHertz, MAX_HERTZ_PER_SUBSTEP_RATE / GetSubstepSeconds(settings));
}

[[nodiscard]] Vector3d
MultiplyColumns(const foundation::StaticArray<Vector3d, RigidWorldSolver::SPATIAL_AXIS_COUNT>& columns,
                Vector3d value) noexcept
{
    return columns[internal::X_AXIS] * value.X + columns[internal::Y_AXIS] * value.Y +
           columns[internal::Z_AXIS] * value.Z;
}

/// Velocity of the body point at `anchor` from the COM.
[[nodiscard]] Vector3d GetPointVelocity(const BodySlot& body, Vector3d anchor) noexcept
{
    return body.LinearVelocityWorld + math::Cross(body.AngularVelocityWorld, anchor);
}

/// Inverse effective mass of one body along `direction` at `anchor`.
[[nodiscard]] float64 GetInverseEffectiveMass(const SolverBody& body, Vector3d anchor, Vector3d direction) noexcept
{
    if (body.IsDynamic == false)
    {
        return 0.0;
    }
    const Vector3d lever = math::Cross(anchor, direction);
    return body.InverseMass + math::Dot(lever, MultiplyColumns(body.InverseInertiaWorld, lever));
}

[[nodiscard]] float64 GetRowMass(const SolverBody& first,
                                 const SolverBody& second,
                                 Vector3d firstAnchor,
                                 Vector3d secondAnchor,
                                 Vector3d direction) noexcept
{
    const float64 inverse = GetInverseEffectiveMass(first, firstAnchor, direction) +
                            GetInverseEffectiveMass(second, secondAnchor, direction);
    return inverse > 0.0 ? 1.0 / inverse : 0.0;
}

/// Apply `impulse` at `anchor` to a dynamic body; static and kinematic bodies do not respond.
void ApplyImpulse(const SolverBody& solverBody, BodySlot& inoutBody, Vector3d anchor, Vector3d impulse) noexcept
{
    if (solverBody.IsDynamic == false)
    {
        return;
    }
    inoutBody.LinearVelocityWorld = inoutBody.LinearVelocityWorld + impulse * solverBody.InverseMass;
    inoutBody.AngularVelocityWorld =
        inoutBody.AngularVelocityWorld + MultiplyColumns(solverBody.InverseInertiaWorld, math::Cross(anchor, impulse));
}

/// Apply `impulse` to the second endpoint and its opposite to the first.
void ApplyPairImpulse(const Endpoints& endpoints, const SolverPoint& point, Vector3d impulse) noexcept
{
    ApplyImpulse(endpoints.FirstSolver, endpoints.First, point.AnchorFirstWorld, impulse * -1.0);
    ApplyImpulse(endpoints.SecondSolver, endpoints.Second, point.AnchorSecondWorld, impulse);
}

/// Relative velocity of the second endpoint's point with respect to the first's.
[[nodiscard]] Vector3d
GetRelativeVelocity(const BodySlot& first, const BodySlot& second, const SolverPoint& point) noexcept
{
    return GetPointVelocity(second, point.AnchorSecondWorld) - GetPointVelocity(first, point.AnchorFirstWorld);
}

/// Current separation of a point from the endpoints' motion since the start of the tick, with fixed anchors.
[[nodiscard]] float64 GetCurrentSeparation(const SolverBody& first,
                                           const SolverBody& second,
                                           const SolverPoint& point,
                                           Vector3d normal) noexcept
{
    const Vector3d secondAnchor =
        internal::Rotate(RigidWorldMotion::ToRotation(second.DeltaRotationWorld), point.AnchorSecondWorld);
    const Vector3d firstAnchor =
        internal::Rotate(RigidWorldMotion::ToRotation(first.DeltaRotationWorld), point.AnchorFirstWorld);
    const Vector3d displacement = (second.DeltaPositionWorld - first.DeltaPositionWorld) + (secondAnchor - firstAnchor);
    return math::Dot(displacement, normal) + point.AdjustedSeparationMeters;
}

/// Bias velocity and softness of a normal row for the current separation.
struct NormalRowTarget final
{
    float64 Bias = 0.0;
    float64 MassScale = 1.0;
    float64 ImpulseScale = 0.0;
};

[[nodiscard]] NormalRowTarget GetNormalTarget(const RigidWorldSettings& settings,
                                              const internal::Softness& softness,
                                              float64 separation,
                                              bool shouldUseBias) noexcept
{
    if (separation > 0.0)
    {
        // Speculative: allow the bodies to approach exactly until they touch during this substep.
        return { .Bias = separation / GetSubstepSeconds(settings) };
    }
    if (shouldUseBias == false)
    {
        return {};
    }
    // Within the allowed penetration the row is rigid and unbiased: it holds the bodies where they are. A soft row
    // without bias would let them sag, because its impulse feedback gives way under a steady load.
    const float64 error = separation + settings.Solver.AllowedPenetrationMeters;
    if (error >= 0.0)
    {
        return {};
    }
    return
    {
        .Bias = math::Max(softness.BiasRate * error, -settings.Solver.MaxCorrectionSpeedMetersPerSecond),
        .MassScale = softness.MassScale,
        .ImpulseScale = softness.ImpulseScale,
    };
}

[[nodiscard]] internal::Softness GetManifoldSoftness(const RigidWorldSettings& settings,
                                                     const SolverManifold& manifold) noexcept
{
    const float64 hertz = GetContactHertz(settings);
    return internal::MakeSoftness(
        {
            .Hertz = manifold.IsAgainstInfiniteMass == true ? INFINITE_MASS_HERTZ_FACTOR * hertz : hertz,
            .DampingRatio = settings.Solver.ContactDampingRatio,
        },
        GetSubstepSeconds(settings));
}

/// New accumulated friction impulse after an unbounded correction, projected onto the Coulomb disk.
struct FrictionUpdate final
{
    foundation::StaticArray<float64, 2> Impulses{};
    bool IsOnBound = false;
};

/// Project friction impulses along the two tangents onto the disk of radius `bound`.
[[nodiscard]] FrictionUpdate ProjectFriction(const foundation::StaticArray<float64, 2>& impulses,
                                             float64 bound) noexcept
{
    FrictionUpdate update{ .Impulses = impulses };
    const float64 first = impulses[FIRST_TANGENT];
    const float64 second = impulses[SECOND_TANGENT];
    const float64 magnitude = math::Sqrt(first * first + second * second);
    if (magnitude > bound)
    {
        const float64 scale = magnitude > 0.0 ? bound / magnitude : 0.0;
        update.Impulses[FIRST_TANGENT] = first * scale;
        update.Impulses[SECOND_TANGENT] = second * scale;
        update.IsOnBound = true;
    }
    return update;
}

/// Accumulated friction impulses after one unbounded friction correction at the current relative velocity.
[[nodiscard]] foundation::StaticArray<float64, 2>
GetUnboundedFriction(const SolverManifold& manifold, const SolverPoint& point, Vector3d relative) noexcept
{
    return {point.TangentImpulses[FIRST_TANGENT] -
                point.TangentMasses[FIRST_TANGENT] * math::Dot(relative, manifold.TangentsWorld[FIRST_TANGENT]),
            point.TangentImpulses[SECOND_TANGENT] -
                point.TangentMasses[SECOND_TANGENT] * math::Dot(relative, manifold.TangentsWorld[SECOND_TANGENT])};
}

[[nodiscard]] bool IsOnFrictionBound(const SolverPoint& point, float64 friction) noexcept
{
    const float64 bound = friction * point.NormalImpulse;
    const float64 magnitude = math::Sqrt(point.TangentImpulses[FIRST_TANGENT] * point.TangentImpulses[FIRST_TANGENT] +
                                         point.TangentImpulses[SECOND_TANGENT] * point.TangentImpulses[SECOND_TANGENT]);
    return magnitude >= bound * (1.0 - FRICTION_BOUND_RELATIVE_TOLERANCE);
}

} // namespace

internal::Softness internal::MakeSoftness(const SpringTuning& spring, float64 seconds) noexcept
{
    if (spring.Hertz <= 0.0)
    {
        return {};
    }
    const float64 omega = math::kTau * spring.Hertz;
    const float64 first = 2.0 * spring.DampingRatio + seconds * omega;
    const float64 second = seconds * omega * first;
    const float64 third = 1.0 / (1.0 + second);
    return { .BiasRate = omega / first, .MassScale = second * third, .ImpulseScale = third };
}

internal::FrictionBasis internal::ComputeFrictionBasis(Vector3d normal) noexcept
{
    // Duff et al. 2017, listing 3, with -0 treated as +0 so that a floor normal has one basis.
    const float64 sign = normal.Z >= 0.0 ? 1.0 : -1.0;
    const float64 a = -1.0 / (sign + normal.Z);
    const float64 b = normal.X * normal.Y * a;
    return
    {
        .Tangent = {1.0 + sign * normal.X * normal.X * a, sign * b, -sign * normal.X},
        .Bitangent = {b, sign + normal.Y * normal.Y * a, -normal.Y},
    };
}

RigidWorldSolver::ContactTables& RigidWorldSolver::getScratchTables(RigidWorld& inoutWorld) noexcept
{
    return inoutWorld.mContactTables[1 - inoutWorld.mPublishedContacts];
}

RigidWorldSolver::Endpoints RigidWorldSolver::getEndpoints(RigidWorld& inoutWorld,
                                                           const SolverManifold& manifold) noexcept
{
    return
    {
        .FirstSolver = inoutWorld.mSolverBodies[manifold.FirstBody],
        .SecondSolver = inoutWorld.mSolverBodies[manifold.SecondBody],
        .First = inoutWorld.mBodies[manifold.FirstBody],
        .Second = inoutWorld.mBodies[manifold.SecondBody],
    };
}

uint32 RigidWorldSolver::findRoot(RigidWorld& inoutWorld, uint32 slot) noexcept
{
    uint32 current = slot;
    while (inoutWorld.mSolverBodies[current].Parent != current)
    {
        const uint32 parent = inoutWorld.mSolverBodies[current].Parent;
        inoutWorld.mSolverBodies[current].Parent = inoutWorld.mSolverBodies[parent].Parent;
        current = parent;
    }
    return current;
}

void RigidWorldSolver::join(RigidWorld& inoutWorld, uint32 first, uint32 second) noexcept
{
    const uint32 firstRoot = findRoot(inoutWorld, first);
    const uint32 secondRoot = findRoot(inoutWorld, second);
    if (firstRoot == secondRoot)
    {
        return;
    }
    // The smaller slot becomes the root, so islands are numbered by their smallest body slot whatever the order of
    // the joins.
    if (firstRoot < secondRoot)
    {
        inoutWorld.mSolverBodies[secondRoot].Parent = firstRoot;
    }
    else
    {
        inoutWorld.mSolverBodies[firstRoot].Parent = secondRoot;
    }
}

bool RigidWorldSolver::IsSolving(const RigidWorld& world) noexcept
{
    return world.mSettings.MaxContactPairs > 0 && world.mSettings.Solver.Response == ContactResponse::Solve;
}

Status RigidWorldSolver::Plan(RigidWorld& inoutWorld) noexcept
{
    RigidWorld& world = inoutWorld;
    const ContactTables& current = getScratchTables(world);
    const usize requiredRows = current.PointCount * CONTACT_POINT_ROW_COUNT;

    for (uint32 slot = 0; slot < world.mBodies.GetSize(); ++slot)
    {
        SolverBody& body = world.mSolverBodies[slot];
        body.Parent = slot;
        body.IsDynamic = world.mBodies[slot].IsLive == true && world.mBodies[slot].Motion == MotionType::Dynamic;
    }
    for (usize pairIndex = 0; pairIndex < current.PairCount; ++pairIndex)
    {
        const RigidWorld::ContactPairRecord& pair = current.Pairs[pairIndex];
        if (world.mSolverBodies[pair.First.Body.Slot].IsDynamic == true &&
            world.mSolverBodies[pair.Second.Body.Slot].IsDynamic == true)
        {
            join(world, pair.First.Body.Slot, pair.Second.Body.Slot);
        }
    }
    usize requiredIslands = 0;
    for (uint32 slot = 0; slot < world.mBodies.GetSize(); ++slot)
    {
        SolverBody& body = world.mSolverBodies[slot];
        if (body.IsDynamic == false)
        {
            continue;
        }
        const uint32 root = findRoot(world, slot);
        // A root is its set's smallest slot, so it was numbered before any other member.
        body.Island = root == slot ? static_cast<uint32>(requiredIslands++) : world.mSolverBodies[root].Island;
    }

    SolverDiagnostics& diagnostics = world.mSolverDiagnostics;
    diagnostics.RowHighWater = math::Max(diagnostics.RowHighWater, requiredRows);
    diagnostics.IslandHighWater = math::Max(diagnostics.IslandHighWater, requiredIslands);
    ContactTable exhausted = ContactTable::None;
    usize required = 0;
    if (requiredRows > world.mSettings.MaxSolverRows)
    {
        exhausted = ContactTable::Rows;
        required = requiredRows;
    }
    else if (requiredIslands > world.mSettings.MaxIslands)
    {
        exhausted = ContactTable::Islands;
        required = requiredIslands;
    }
    if (exhausted != ContactTable::None)
    {
        world.mContactDiagnostics.ExhaustedTable = exhausted;
        world.mContactDiagnostics.RequiredCount = required;
        return Status::CapacityExceeded;
    }

    // Order manifolds island by island, keeping pair and patch order within an island: count, prefix, scatter.
    for (usize island = 0; island < requiredIslands; ++island)
    {
        world.mIslands[island] = {};
    }
    for (uint32 slot = 0; slot < world.mBodies.GetSize(); ++slot)
    {
        if (world.mSolverBodies[slot].IsDynamic == true)
        {
            ++world.mIslands[world.mSolverBodies[slot].Island].BodyCount;
        }
    }
    const auto getPairIsland = [&world](const RigidWorld::ContactPairRecord& pair) noexcept {
        const SolverBody& first = world.mSolverBodies[pair.First.Body.Slot];
        return first.IsDynamic == true ? first.Island : world.mSolverBodies[pair.Second.Body.Slot].Island;
    };
    for (usize pairIndex = 0; pairIndex < current.PairCount; ++pairIndex)
    {
        world.mIslands[getPairIsland(current.Pairs[pairIndex])].ManifoldCount += current.Pairs[pairIndex].PatchCount;
    }
    uint32 offset = 0;
    for (usize island = 0; island < requiredIslands; ++island)
    {
        world.mIslands[island].FirstManifold = offset;
        offset += world.mIslands[island].ManifoldCount;
        world.mIslands[island].ManifoldCount = 0;
    }
    for (usize pairIndex = 0; pairIndex < current.PairCount; ++pairIndex)
    {
        const RigidWorld::ContactPairRecord& pair = current.Pairs[pairIndex];
        RigidWorld::IslandRecord& island = world.mIslands[getPairIsland(pair)];
        for (uint32 patch = 0; patch < pair.PatchCount; ++patch)
        {
            world.mSolverManifolds[island.FirstManifold + island.ManifoldCount] =
            {
                .Pair = static_cast<uint32>(pairIndex),
                .Patch = pair.FirstPatch + patch,
                .FirstBody = pair.First.Body.Slot,
                .SecondBody = pair.Second.Body.Slot,
                .Island = getPairIsland(pair),
            };
            ++island.ManifoldCount;
        }
    }
    world.mSolverManifoldCount = offset;
    world.mIslandCount = requiredIslands;
    return Status::Success;
}

void RigidWorldSolver::PrepareManifold(RigidWorld& inoutWorld, uint32 manifoldIndex) noexcept
{
    RigidWorld& world = inoutWorld;
    ContactTables& current = getScratchTables(world);
    SolverManifold& manifold = world.mSolverManifolds[manifoldIndex];
    const RigidWorld::ContactPatchRecord& patch = current.Patches[manifold.Patch];
    // Detection resolved the material mix of the patch; the materials cannot change within the Step.
    manifold.Mixed = patch.Mixed;
    manifold.NormalWorld = patch.NormalWorld;
    const SolverBody& firstSolver = world.mSolverBodies[manifold.FirstBody];
    const SolverBody& secondSolver = world.mSolverBodies[manifold.SecondBody];
    manifold.IsAgainstInfiniteMass = firstSolver.IsDynamic == false || secondSolver.IsDynamic == false;
    const uint32 firstPoint = static_cast<uint32>(world.mSolverPointCount);
    manifold.FirstPoint = firstPoint;
    manifold.PointCount = patch.PointCount;
    const BodySlot& first = world.mBodies[manifold.FirstBody];
    const BodySlot& second = world.mBodies[manifold.SecondBody];
    const Vector3d normal = manifold.NormalWorld;
    // The two friction rows have different effective masses, so their clamped sum turns away from the direction
    // they oppose. Aligning the first row with the patch's sliding velocity keeps sliding friction opposite to it.
    Vector3d sliding{};
    for (uint32 index = 0; index < patch.PointCount; ++index)
    {
        const Vector3d position = current.Points[patch.FirstPoint + index].Point.PositionWorld;
        sliding = sliding + GetPointVelocity(second, position - second.CenterOfMassWorld) -
                  GetPointVelocity(first, position - first.CenterOfMassWorld);
    }
    sliding = sliding - normal * math::Dot(sliding, normal);
    const float64 slidingSpeed = math::Length(sliding) / static_cast<float64>(patch.PointCount);
    if (slidingSpeed > MIN_FRICTION_ALIGNMENT_SPEED_METERS_PER_SECOND)
    {
        manifold.TangentsWorld[FIRST_TANGENT] = sliding * (1.0 / math::Length(sliding));
        manifold.TangentsWorld[SECOND_TANGENT] = math::Cross(normal, manifold.TangentsWorld[FIRST_TANGENT]);
    }
    else
    {
        const internal::FrictionBasis basis = internal::ComputeFrictionBasis(normal);
        manifold.TangentsWorld[FIRST_TANGENT] = basis.Tangent;
        manifold.TangentsWorld[SECOND_TANGENT] = basis.Bitangent;
    }
    bool hasClosingPoint = false;
    bool hasCachedSupport = false;
    for (uint32 index = 0; index < patch.PointCount; ++index)
    {
        const RigidWorld::ContactPointRecord& record = current.Points[patch.FirstPoint + index];
        SolverPoint& point = world.mSolverPoints[firstPoint + index];
        point = {};
        point.ContactPoint = patch.FirstPoint + index;
        point.Manifold = manifoldIndex;
        point.AnchorFirstWorld = record.Point.PositionWorld - first.CenterOfMassWorld;
        point.AnchorSecondWorld = record.Point.PositionWorld - second.CenterOfMassWorld;
        point.AdjustedSeparationMeters =
            record.Point.SeparationMeters - math::Dot(point.AnchorSecondWorld - point.AnchorFirstWorld, normal);
        point.NormalMass =
            GetRowMass(firstSolver, secondSolver, point.AnchorFirstWorld, point.AnchorSecondWorld, normal);
        for (usize tangent = 0; tangent < manifold.TangentsWorld.GetSize(); ++tangent)
        {
            point.TangentMasses[tangent] = GetRowMass(firstSolver,
                                                      secondSolver,
                                                      point.AnchorFirstWorld,
                                                      point.AnchorSecondWorld,
                                                      manifold.TangentsWorld[tangent]);
        }
        point.RelativeNormalSpeed = math::Dot(GetRelativeVelocity(first, second, point), normal);
        // The cache was matched only while the point is the same point; clamp it to the current friction bound,
        // which a material change since the last tick may have lowered.
        point.NormalImpulse = math::Max(record.NormalImpulse, 0.0);
        // Projecting the cached world impulse onto the current basis drops any part along the current normal.
        const FrictionUpdate friction =
            ProjectFriction({math::Dot(record.TangentImpulseWorld, manifold.TangentsWorld[FIRST_TANGENT]),
                             math::Dot(record.TangentImpulseWorld, manifold.TangentsWorld[SECOND_TANGENT])},
                            manifold.Mixed.Friction * point.NormalImpulse);
        point.TangentImpulses = friction.Impulses;
        point.IsWarmStartClamped = friction.IsOnBound;
        point.IsWarmStarted = point.NormalImpulse != 0.0 || point.TangentImpulses[FIRST_TANGENT] != 0.0 ||
                              point.TangentImpulses[SECOND_TANGENT] != 0.0;
        // A new corner on a supported patch is not a new impact. Conversely, a speculative point may
        // persist for several ticks without applying an impulse before it reaches contact.
        hasCachedSupport = hasCachedSupport == true || point.IsWarmStarted == true;
        if (point.RelativeNormalSpeed < 0.0 &&
            record.Point.SeparationMeters <= -point.RelativeNormalSpeed * world.mSettings.TickSeconds)
        {
            hasClosingPoint = true;
        }
    }
    if (hasClosingPoint == true && hasCachedSupport == false && ShouldSolveManifold(world, manifold) == true)
    {
        ++world.mIslands[manifold.Island].ImpactManifoldCount;
    }
    world.mSolverPointCount += patch.PointCount;
}

void RigidWorldSolver::Prepare(RigidWorld& inoutWorld) noexcept
{
    RigidWorld& world = inoutWorld;
    for (uint32 slot = 0; slot < world.mBodies.GetSize(); ++slot)
    {
        const BodySlot& body = world.mBodies[slot];
        if (body.IsLive == false)
        {
            continue;
        }
        SolverBody& solver = world.mSolverBodies[slot];
        solver.StartCenterOfMassWorld = body.CenterOfMassWorld;
        solver.StartOrientationWorld = body.CenterOfMassOrientationWorld;
        solver.DeltaPositionWorld = {};
        solver.DeltaRotationWorld = {};
        solver.InverseMass = solver.IsDynamic == true ? body.InverseMass : 0.0;
        solver.InverseInertiaWorld = {};
        if (solver.IsDynamic == true)
        {
            // R diag(1 / I) R^T, held for the tick like the anchors.
            const foundation::StaticArray<Vector3d, RigidWorldSolver::SPATIAL_AXIS_COUNT> axes{Vector3d{1.0, 0.0, 0.0},
                                                                                               Vector3d{0.0, 1.0, 0.0},
                                                                                               Vector3d{0.0, 0.0, 1.0}};
            for (uint32 axis = 0; axis < internal::AXIS_COUNT; ++axis)
            {
                solver.InverseInertiaWorld[axis] = RigidWorldMotion::ApplyInverseInertia(body, axes[axis]);
            }
        }
    }
    world.mSolverPointCount = 0;
    for (uint32 manifold = 0; manifold < world.mSolverManifoldCount; ++manifold)
    {
        PrepareManifold(world, manifold);
    }
    if (world.mSolverTraceOrNull != nullptr)
    {
        SolverTrace& trace = *world.mSolverTraceOrNull;
        trace.HasSampled = false;
        trace.RowCount = world.mSolverPointCount * CONTACT_POINT_ROW_COUNT;
        trace.RowWrittenCount = 0;
    }
}

bool RigidWorldSolver::ShouldSolveManifold(const RigidWorld& world, const SolverManifold& manifold) noexcept
{
    const BodySlot& first = world.mBodies[manifold.FirstBody];
    const BodySlot& second = world.mBodies[manifold.SecondBody];
    return (first.Motion == MotionType::Dynamic && first.IsSleeping == false) ||
           (second.Motion == MotionType::Dynamic && second.IsSleeping == false);
}

void RigidWorldSolver::WarmStartManifold(RigidWorld& inoutWorld, uint32 manifoldIndex) noexcept
{
    const SolverManifold& manifold = inoutWorld.mSolverManifolds[manifoldIndex];
    if (ShouldSolveManifold(inoutWorld, manifold) == false)
    {
        return;
    }
    const Endpoints endpoints = getEndpoints(inoutWorld, manifold);
    for (uint32 index = 0; index < manifold.PointCount; ++index)
    {
        SolverPoint& point = inoutWorld.mSolverPoints[manifold.FirstPoint + index];
        const Vector3d tangent = manifold.TangentsWorld[FIRST_TANGENT] * point.TangentImpulses[FIRST_TANGENT] +
                                 manifold.TangentsWorld[SECOND_TANGENT] * point.TangentImpulses[SECOND_TANGENT];
        ApplyPairImpulse(endpoints, point, manifold.NormalWorld * point.NormalImpulse + tangent);
        point.AppliedNormalImpulse += point.NormalImpulse;
        point.AppliedTangentImpulseWorld = point.AppliedTangentImpulseWorld + tangent;
    }
}

void RigidWorldSolver::SolveManifold(RigidWorld& inoutWorld, uint32 manifoldIndex, bool shouldUseBias) noexcept
{
    const RigidWorldSettings& settings = inoutWorld.mSettings;
    const SolverManifold& manifold = inoutWorld.mSolverManifolds[manifoldIndex];
    if (ShouldSolveManifold(inoutWorld, manifold) == false)
    {
        return;
    }
    const Endpoints endpoints = getEndpoints(inoutWorld, manifold);
    const internal::Softness softness = GetManifoldSoftness(settings, manifold);
    const Vector3d normal = manifold.NormalWorld;
    // Normal rows first, so the friction rows are bounded by this pass's normal impulses.
    for (uint32 index = 0; index < manifold.PointCount; ++index)
    {
        SolverPoint& point = inoutWorld.mSolverPoints[manifold.FirstPoint + index];
        const float64 separation = GetCurrentSeparation(endpoints.FirstSolver, endpoints.SecondSolver, point, normal);
        const NormalRowTarget target = GetNormalTarget(settings, softness, separation, shouldUseBias);
        const float64 normalSpeed = math::Dot(GetRelativeVelocity(endpoints.First, endpoints.Second, point), normal);
        const float64 correction = -point.NormalMass * target.MassScale * (normalSpeed + target.Bias) -
                                   target.ImpulseScale * point.NormalImpulse;
        const float64 accumulated = math::Max(point.NormalImpulse + correction, 0.0);
        const float64 applied = accumulated - point.NormalImpulse;
        point.NormalImpulse = accumulated;
        point.MaxNormalImpulse = math::Max(point.MaxNormalImpulse, accumulated);
        ApplyPairImpulse(endpoints, point, normal * applied);
        point.AppliedNormalImpulse += applied;
    }
    for (uint32 index = 0; index < manifold.PointCount; ++index)
    {
        SolverPoint& point = inoutWorld.mSolverPoints[manifold.FirstPoint + index];
        const Vector3d relative = GetRelativeVelocity(endpoints.First, endpoints.Second, point);
        const FrictionUpdate friction = ProjectFriction(GetUnboundedFriction(manifold, point, relative),
                                                        manifold.Mixed.Friction * point.NormalImpulse);
        const Vector3d applied = manifold.TangentsWorld[FIRST_TANGENT] *
                                     (friction.Impulses[FIRST_TANGENT] - point.TangentImpulses[FIRST_TANGENT]) +
                                 manifold.TangentsWorld[SECOND_TANGENT] *
                                     (friction.Impulses[SECOND_TANGENT] - point.TangentImpulses[SECOND_TANGENT]);
        point.TangentImpulses = friction.Impulses;
        ApplyPairImpulse(endpoints, point, applied);
        point.AppliedTangentImpulseWorld = point.AppliedTangentImpulseWorld + applied;
    }
}

bool RigidWorldSolver::RestituteManifold(RigidWorld& inoutWorld, uint32 manifoldIndex) noexcept
{
    const SolverManifold& manifold = inoutWorld.mSolverManifolds[manifoldIndex];
    if (ShouldSolveManifold(inoutWorld, manifold) == false)
    {
        return false;
    }
    const float64 restitution = manifold.Mixed.Restitution;
    if (restitution == 0.0)
    {
        return false;
    }
    bool hasApplied = false;
    const float64 threshold = inoutWorld.mSettings.Solver.RestitutionThresholdMetersPerSecond;
    const Endpoints endpoints = getEndpoints(inoutWorld, manifold);
    for (uint32 index = 0; index < manifold.PointCount; ++index)
    {
        SolverPoint& point = inoutWorld.mSolverPoints[manifold.FirstPoint + index];
        // Only points that approached faster than the threshold and actually pushed during the tick bounce.
        if (point.RelativeNormalSpeed >= -threshold || point.MaxNormalImpulse == 0.0)
        {
            continue;
        }
        const float64 normalSpeed =
            math::Dot(GetRelativeVelocity(endpoints.First, endpoints.Second, point), manifold.NormalWorld);
        const float64 correction = -point.NormalMass * (normalSpeed + restitution * point.RelativeNormalSpeed);
        // Restitution only pushes: a point already separating faster than the bounce keeps its velocity.
        if (correction <= 0.0)
        {
            continue;
        }
        point.NormalImpulse += correction;
        point.MaxNormalImpulse = math::Max(point.MaxNormalImpulse, point.NormalImpulse);
        ApplyPairImpulse(endpoints, point, manifold.NormalWorld * correction);
        point.AppliedNormalImpulse += correction;
        point.HasRestitution = true;
        hasApplied = true;
    }
    return hasApplied;
}

uint32 RigidWorldSolver::EvaluateManifold(const RigidWorld& world,
                                          uint32 manifoldIndex,
                                          bool shouldUseBias,
                                          foundation::BorrowedView<SolverTraceRow> outRows) noexcept
{
    const RigidWorldSettings& settings = world.mSettings;
    const SolverManifold& manifold = world.mSolverManifolds[manifoldIndex];
    const SolverBody& firstSolver = world.mSolverBodies[manifold.FirstBody];
    const SolverBody& secondSolver = world.mSolverBodies[manifold.SecondBody];
    const BodySlot& first = world.mBodies[manifold.FirstBody];
    const BodySlot& second = world.mBodies[manifold.SecondBody];
    const internal::Softness softness = GetManifoldSoftness(settings, manifold);
    LUDUS_ASSERT(outRows.GetSize() >= static_cast<usize>(manifold.PointCount) * CONTACT_POINT_ROW_COUNT);
    uint32 written = 0;
    for (uint32 index = 0; index < manifold.PointCount; ++index)
    {
        const SolverPoint& point = world.mSolverPoints[manifold.FirstPoint + index];
        const Vector3d relative = GetRelativeVelocity(first, second, point);
        const float64 separation = GetCurrentSeparation(firstSolver, secondSolver, point, manifold.NormalWorld);
        const NormalRowTarget target = GetNormalTarget(settings, softness, separation, shouldUseBias);
        const float64 normalCorrection =
            -point.NormalMass * target.MassScale * (math::Dot(relative, manifold.NormalWorld) + target.Bias) -
            target.ImpulseScale * point.NormalImpulse;
        const float64 normalApplied = math::Max(point.NormalImpulse + normalCorrection, 0.0) - point.NormalImpulse;
        outRows[written++] =
        {
            .Manifold = manifoldIndex,
            .Point = index,
            .Kind = SolverRowKind::Normal,
            .Bound = point.NormalImpulse == 0.0 ? SolverRowBound::Lower : SolverRowBound::Interior,
            .CorrectionNewtonSeconds = math::Abs(normalApplied),
        };
        const FrictionUpdate friction = ProjectFriction(GetUnboundedFriction(manifold, point, relative),
                                                        manifold.Mixed.Friction * point.NormalImpulse);
        const SolverRowBound frictionBound = IsOnFrictionBound(point, manifold.Mixed.Friction) == true
                                                 ? SolverRowBound::Friction
                                                 : SolverRowBound::Interior;
        for (usize tangent = 0; tangent < friction.Impulses.GetSize(); ++tangent)
        {
            outRows[written++] =
            {
                .Manifold = manifoldIndex,
                .Point = index,
                .Kind = SolverRowKind::Friction,
                .Bound = frictionBound,
                .CorrectionNewtonSeconds = math::Abs(friction.Impulses[tangent] - point.TangentImpulses[tangent]),
            };
        }
    }
    return written;
}

usize RigidWorldSolver::BeginSubstep(RigidWorld& inoutWorld) noexcept
{
    const uint32 iterations = inoutWorld.mSettings.Solver.IterationCount;
    usize extraPassCount = 0;
    uint32 first = 0;
    while (first < inoutWorld.mSolverManifoldCount)
    {
        const RigidWorld::IslandRecord& island = inoutWorld.mIslands[inoutWorld.mSolverManifolds[first].Island];
        const uint32 end = first + island.ManifoldCount;
        for (uint32 manifold = first; manifold < end; ++manifold)
        {
            WarmStartManifold(inoutWorld, manifold);
        }
        // The next warm start reapplies the impact impulse. Resolve the coupled rows before integrating poses
        // on both the impact and subsequent substeps: relaxation cannot undo separation once impulses reach zero.
        if (island.ImpactManifoldCount > 1)
        {
            for (uint32 pass = iterations; pass < MIN_IMPACT_SOLVE_PASSES; ++pass)
            {
                for (uint32 manifold = first; manifold < end; ++manifold)
                {
                    SolveManifold(inoutWorld, manifold, true);
                }
                ++extraPassCount;
            }
        }
        first = end;
    }
    return extraPassCount;
}

void RigidWorldSolver::SolvePass(RigidWorld& inoutWorld, bool shouldUseBias) noexcept
{
    for (uint32 manifold = 0; manifold < inoutWorld.mSolverManifoldCount; ++manifold)
    {
        SolveManifold(inoutWorld, manifold, shouldUseBias);
    }
}

void RigidWorldSolver::ApplyRestitution(RigidWorld& inoutWorld) noexcept
{
    // One sequential pass makes simultaneous impacts depend on the order the manifolds are visited, and loses
    // energy: the first contact bounces against a neighbour that has not yet bounced. Repeated passes converge to
    // the impulses that meet every point's bounce target together; stop once a pass applies nothing.
    const uint32 passCount = inoutWorld.mSettings.Solver.RestitutionIterationCount;
    for (uint32 pass = 0; pass < passCount; ++pass)
    {
        bool hasApplied = false;
        for (uint32 manifold = 0; manifold < inoutWorld.mSolverManifoldCount; ++manifold)
        {
            hasApplied = RestituteManifold(inoutWorld, manifold) == true || hasApplied == true;
        }
        if (hasApplied == false)
        {
            break;
        }
    }
}

void RigidWorldSolver::UpdateBodyDeltas(RigidWorld& inoutWorld) noexcept
{
    for (uint32 slot = 0; slot < inoutWorld.mBodies.GetSize(); ++slot)
    {
        const BodySlot& body = inoutWorld.mBodies[slot];
        if (body.IsLive == false || body.Motion == MotionType::Static)
        {
            continue;
        }
        SolverBody& solver = inoutWorld.mSolverBodies[slot];
        solver.DeltaPositionWorld = body.CenterOfMassWorld - solver.StartCenterOfMassWorld;
        solver.DeltaRotationWorld = RigidWorldMotion::ToValue(internal::Normalize(
            internal::Multiply(RigidWorldMotion::ToRotation(body.CenterOfMassOrientationWorld),
                               internal::Conjugate(RigidWorldMotion::ToRotation(solver.StartOrientationWorld)))));
    }
}

void RigidWorldSolver::SampleTrace(RigidWorld& inoutWorld, uint32 substep, SolverPhase phase) noexcept
{
    if (inoutWorld.mSolverTraceOrNull == nullptr)
    {
        return;
    }
    SolverTrace& trace = *inoutWorld.mSolverTraceOrNull;
    if (trace.SampledSubstep != substep || trace.SampledPhase != phase)
    {
        return;
    }
    trace.HasSampled = true;
    trace.RowWrittenCount = 0;
    foundation::StaticArray<SolverTraceRow, MAX_MANIFOLD_ROW_COUNT> rows{};
    for (uint32 manifold = 0; manifold < inoutWorld.mSolverManifoldCount; ++manifold)
    {
        const uint32 count = EvaluateManifold(inoutWorld,
                                              manifold,
                                              phase == SolverPhase::Solve,
                                              foundation::BorrowedView<SolverTraceRow>(rows.GetData(), rows.GetSize()));
        for (uint32 row = 0; row < count && trace.RowWrittenCount < trace.RowBuffer.GetSize(); ++row)
        {
            trace.RowBuffer[trace.RowWrittenCount++] = rows[row];
        }
    }
}

SolverDiagnostics RigidWorldSolver::EvaluateResiduals(const RigidWorld& world) noexcept
{
    SolverDiagnostics residuals{};
    float64 normalSquares = 0.0;
    float64 frictionSquares = 0.0;
    usize normalRows = 0;
    usize frictionRows = 0;
    foundation::StaticArray<SolverTraceRow, MAX_MANIFOLD_ROW_COUNT> rows{};
    for (uint32 manifold = 0; manifold < world.mSolverManifoldCount; ++manifold)
    {
        if (ShouldSolveManifold(world, world.mSolverManifolds[manifold]) == false)
        {
            continue;
        }
        const uint32 count = EvaluateManifold(world,
                                              manifold,
                                              false,
                                              foundation::BorrowedView<SolverTraceRow>(rows.GetData(), rows.GetSize()));
        for (uint32 index = 0; index < count; ++index)
        {
            const SolverTraceRow& row = rows[index];
            const float64 correction = row.CorrectionNewtonSeconds;
            if (row.Kind == SolverRowKind::Normal)
            {
                ++normalRows;
                normalSquares += correction * correction;
                residuals.MaxNormalResidualNewtonSeconds =
                    math::Max(residuals.MaxNormalResidualNewtonSeconds, correction);
                residuals.SeparatingNormalRowCount += row.Bound == SolverRowBound::Lower ? 1U : 0U;
            }
            else
            {
                ++frictionRows;
                frictionSquares += correction * correction;
                residuals.MaxFrictionResidualNewtonSeconds =
                    math::Max(residuals.MaxFrictionResidualNewtonSeconds, correction);
                residuals.SaturatedFrictionRowCount += row.Bound == SolverRowBound::Friction ? 1U : 0U;
            }
        }
    }
    residuals.RmsNormalResidualNewtonSeconds =
        normalRows > 0 ? math::Sqrt(normalSquares / static_cast<float64>(normalRows)) : 0.0;
    residuals.RmsFrictionResidualNewtonSeconds =
        frictionRows > 0 ? math::Sqrt(frictionSquares / static_cast<float64>(frictionRows)) : 0.0;
    return residuals;
}

void RigidWorldSolver::Finish(RigidWorld& inoutWorld, uint64 tick, const SolverDiagnostics& residuals) noexcept
{
    RigidWorld& world = inoutWorld;
    ContactTables& current = getScratchTables(world);
    SolverDiagnostics diagnostics = residuals;
    for (usize index = 0; index < world.mSolverPointCount; ++index)
    {
        const SolverPoint& point = world.mSolverPoints[index];
        RigidWorld::ContactPointRecord& record = current.Points[point.ContactPoint];
        record.NormalImpulse = point.NormalImpulse;
        const SolverManifold& manifold = world.mSolverManifolds[point.Manifold];
        record.TangentImpulseWorld = manifold.TangentsWorld[FIRST_TANGENT] * point.TangentImpulses[FIRST_TANGENT] +
                                     manifold.TangentsWorld[SECOND_TANGENT] * point.TangentImpulses[SECOND_TANGENT];
        record.AppliedNormalImpulse = point.AppliedNormalImpulse;
        record.AppliedTangentImpulseWorld = point.AppliedTangentImpulseWorld;
        if (ShouldSolveManifold(world, manifold) == true)
        {
            diagnostics.WarmStartedPointCount += point.IsWarmStarted == true ? 1U : 0U;
            diagnostics.ClampedWarmStartCount += point.IsWarmStartClamped == true ? 1U : 0U;
        }
        diagnostics.RestitutionPointCount += point.HasRestitution == true ? 1U : 0U;
    }
    const RigidWorldSettings& settings = world.mSettings;
    diagnostics.HasSolved = true;
    diagnostics.Tick = tick;
    diagnostics.SubstepSeconds = GetSubstepSeconds(settings);
    diagnostics.ContactHertz = GetContactHertz(settings);
    diagnostics.InfiniteMassContactHertz = INFINITE_MASS_HERTZ_FACTOR * diagnostics.ContactHertz;
    diagnostics.IslandCount = world.mIslandCount;
    diagnostics.ManifoldCount = world.mSolverManifoldCount;
    diagnostics.PointCount = world.mSolverPointCount;
    diagnostics.RowCount = world.mSolverPointCount * CONTACT_POINT_ROW_COUNT;
    diagnostics.RowHighWater = world.mSolverDiagnostics.RowHighWater;
    diagnostics.IslandHighWater = world.mSolverDiagnostics.IslandHighWater;
    world.mSolverDiagnostics = diagnostics;

    if (world.mSolverTraceOrNull == nullptr)
    {
        return;
    }
    SolverTrace& trace = *world.mSolverTraceOrNull;
    trace.Tick = tick;
    trace.SubstepSeconds = diagnostics.SubstepSeconds;
    trace.ManifoldCount = world.mSolverManifoldCount;
    trace.IslandCount = world.mIslandCount;
    trace.ManifoldWrittenCount = 0;
    trace.IslandWrittenCount = 0;
    for (uint32 index = 0; index < world.mSolverManifoldCount && index < trace.ManifoldBuffer.GetSize(); ++index)
    {
        const SolverManifold& manifold = world.mSolverManifolds[index];
        trace.ManifoldBuffer[trace.ManifoldWrittenCount++] =
        {
            .Pair = manifold.Pair,
            .Patch = manifold.Patch,
            .Island = manifold.Island,
            .FirstBody = manifold.FirstBody,
            .SecondBody = manifold.SecondBody,
            .DoesWriteFirst = world.mSolverBodies[manifold.FirstBody].IsDynamic,
            .DoesWriteSecond = world.mSolverBodies[manifold.SecondBody].IsDynamic,
        };
    }
    for (usize index = 0; index < world.mIslandCount && index < trace.IslandBuffer.GetSize(); ++index)
    {
        const RigidWorld::IslandRecord& island = world.mIslands[index];
        trace.IslandBuffer[trace.IslandWrittenCount++] =
        {
            .FirstManifold = island.FirstManifold,
            .ManifoldCount = island.ManifoldCount,
            .BodyCount = island.BodyCount,
        };
    }
    trace.IsComplete = trace.ManifoldWrittenCount == trace.ManifoldCount &&
                       trace.IslandWrittenCount == trace.IslandCount && trace.HasSampled == true &&
                       trace.RowWrittenCount == trace.RowCount;
}

void RigidWorldSolver::SetTrace(RigidWorld& inoutWorld, SolverTrace* traceOrNull) noexcept
{
    inoutWorld.mSolverTraceOrNull = traceOrNull;
}

void RigidWorldSolver::InjectCachedNormalImpulse(RigidWorld& inoutWorld, float64 impulse) noexcept
{
    ContactTables& published = inoutWorld.mContactTables[inoutWorld.mPublishedContacts];
    for (usize index = 0; index < published.PointCount; ++index)
    {
        published.Points[index].NormalImpulse = impulse;
    }
}
} // namespace ludus::physics::rigid
