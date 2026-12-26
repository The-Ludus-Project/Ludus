#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/contacts.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
namespace internal
{
/// A solver pass whose end the private trace samples.
enum class SolverPhase : uint8
{
    Solve, ///< The last solve iteration of a substep, with the soft position bias.
    Relax, ///< The last relaxation iteration of a substep, without the bias.
};

/// The kind of a scalar solver row.
enum class SolverRowKind : uint8
{
    Normal,   ///< Non-penetration row with a nonnegative accumulated impulse.
    Friction, ///< Friction row bounded by the friction coefficient times the point's normal impulse.
};

/// Where a row's accumulated impulse sits relative to its bounds.
enum class SolverRowBound : uint8
{
    Interior, ///< Strictly inside its bounds.
    Lower,    ///< A normal row at zero impulse: the contact is separating or speculative.
    Friction, ///< A friction row whose point's friction impulse is on the Coulomb bound.
};

/// One manifold in serial traversal order and the endpoint solver state it writes.
struct SolverTraceManifold final
{
    uint32 Pair = 0;              ///< Pair index in the tick's contact generation.
    uint32 Patch = 0;             ///< Patch index in the tick's contact generation.
    uint32 Island = 0;            ///< Island of the manifold.
    uint32 FirstBody = 0;         ///< Body slot of the first endpoint.
    uint32 SecondBody = 0;        ///< Body slot of the second endpoint.
    bool DoesWriteFirst = false;  ///< Whether the manifold changes the first endpoint's velocity.
    bool DoesWriteSecond = false; ///< Whether the manifold changes the second endpoint's velocity.
};

/// One island: its manifold span in traversal order and its dynamic bodies.
struct SolverTraceIsland final
{
    uint32 FirstManifold = 0; ///< Traversal index of the island's first manifold.
    uint32 ManifoldCount = 0; ///< Manifolds of the island.
    uint32 BodyCount = 0;     ///< Dynamic bodies of the island.
};

/// One row's projected impulse correction at the sampled checkpoint, evaluated without applying it.
struct SolverTraceRow final
{
    uint32 Manifold = 0;                             ///< Traversal index of the row's manifold.
    uint32 Point = 0;                                ///< Point index within the manifold.
    SolverRowKind Kind = SolverRowKind::Normal;      ///< Normal or friction.
    SolverRowBound Bound = SolverRowBound::Interior; ///< Bound state of the accumulated impulse.
    float64 CorrectionNewtonSeconds = 0.0;           ///< Magnitude of the correction the row asks for.
};

/// @brief Opt-in, bounded trace of the serial contact solver for tests and benchmarks; never installed.
///
/// The caller owns every buffer and the trace, and attaches it with RigidWorldSolver::SetTrace. Each successful
/// Step that solves contacts overwrites the results. Recording reads solver state only, so it changes neither
/// results nor allocations.
struct SolverTrace final
{
    // Explicit so designated initializers may omit them without -Wmissing-designated-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<SolverTraceManifold> ManifoldBuffer{}; ///< Manifolds in traversal order.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<SolverTraceIsland> IslandBuffer{}; ///< Islands in traversal order.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<SolverTraceRow> RowBuffer{}; ///< Rows at the sampled checkpoint.
    uint32 SampledSubstep = 0;                            ///< Substep whose checkpoint is sampled.
    SolverPhase SampledPhase = SolverPhase::Relax;        ///< Pass whose end is sampled.

    uint64 Tick = 0;                ///< Tick the trace describes.
    float64 SubstepSeconds = 0.0;   ///< Substep duration, seconds.
    usize ManifoldCount = 0;        ///< Manifolds of the tick.
    usize IslandCount = 0;          ///< Islands of the tick.
    usize RowCount = 0;             ///< Rows of the tick.
    usize ManifoldWrittenCount = 0; ///< Manifold records written, a prefix of the buffer.
    usize IslandWrittenCount = 0;   ///< Island records written, a prefix of the buffer.
    usize RowWrittenCount = 0;      ///< Row records written, a prefix of the buffer.
    bool HasSampled = false;        ///< Whether the sampled checkpoint was reached.
    bool IsComplete = false;        ///< Whether every manifold, island and sampled row was written.
};

/// Effective soft-constraint coefficients for one substep duration.
struct Softness final
{
    float64 BiasRate = 0.0;     ///< Position error to bias velocity, per second.
    float64 MassScale = 1.0;    ///< Scale of the effective mass.
    float64 ImpulseScale = 0.0; ///< Scale of the accumulated impulse fed back into the correction.
};

/// A spring tuned by frequency and damping ratio.
struct SpringTuning final
{
    float64 Hertz = 0.0;        ///< Natural frequency, hertz; zero is a rigid constraint without bias.
    float64 DampingRatio = 0.0; ///< Damping ratio, dimensionless.
};

/// Soft-constraint coefficients of `spring` over a step of `seconds`.
[[nodiscard]] Softness MakeSoftness(const SpringTuning& spring, float64 seconds) noexcept;

/// Validate a surface material: finite friction in [0, MAX_FRICTION_COEFFICIENT] and restitution in
/// [0, MAX_RESTITUTION_COEFFICIENT].
[[nodiscard]] Status ValidateSurfaceMaterial(const SurfaceMaterial& surface) noexcept;

/// Two unit tangents that complete a unit normal to a right-handed orthonormal basis.
struct FrictionBasis final
{
    foundation::math::Vector3d Tangent{};   ///< First tangent.
    foundation::math::Vector3d Bitangent{}; ///< Second tangent: normal cross Tangent.
};

/// Right-handed orthonormal friction basis of a unit normal, continuous away from the plane normal.z == 0.
[[nodiscard]] FrictionBasis ComputeFrictionBasis(foundation::math::Vector3d normal) noexcept;
} // namespace internal

/// @brief The serial contact solver of RigidWorld, kept out of the public header.
///
/// The phase drivers (Plan, Prepare, BeginSubstep, SolvePass, ApplyRestitution, Finish) traverse manifolds in a fixed
/// serial order; the per-manifold kernels do the row math. A benchmark may call the kernels in another order.
class RigidWorldSolver final
{
public:
    using BodySlot = RigidWorld::BodySlot;
    using ContactTables = RigidWorld::ContactTables;
    using SolverBody = RigidWorld::SolverBody;
    using SolverManifold = RigidWorld::SolverManifold;
    using SolverPoint = RigidWorld::SolverPoint;
    /// Axes of a spatial vector: columns of an inverse inertia.
    static constexpr usize SPATIAL_AXIS_COUNT = RigidWorld::SPATIAL_AXIS_COUNT;

    /// The two endpoints of a manifold, resolved once per kernel call.
    struct Endpoints final
    {
        const SolverBody& FirstSolver;  ///< Solver state of the first body.
        const SolverBody& SecondSolver; ///< Solver state of the second body.
        BodySlot& First;                ///< The first body.
        BodySlot& Second;               ///< The second body.
    };

    /// Whether the world solves contacts.
    [[nodiscard]] static bool IsSolving(const RigidWorld& world) noexcept;

    /// @brief Count rows, build islands and order manifolds for the scratch contact generation.
    ///
    /// Reads published state and writes only solver scratch. Returns CapacityExceeded, with the exhausted table and
    /// required count in the world's contact diagnostics, when rows or islands do not fit.
    [[nodiscard]] static Status Plan(RigidWorld& inoutWorld) noexcept;

    /// Prepare every row after Commit: materials, friction bases, anchors, effective masses and warm-start values.
    static void Prepare(RigidWorld& inoutWorld) noexcept;

    /// Warm start each island and return the number of extra contact passes run for coupled impacts.
    [[nodiscard]] static usize BeginSubstep(RigidWorld& inoutWorld) noexcept;

    /// One solve (`shouldUseBias`) or relaxation pass over every manifold.
    static void SolvePass(RigidWorld& inoutWorld, bool shouldUseBias) noexcept;

    /// Record each body's displacement and rotation since the start of the tick, after pose integration.
    static void UpdateBodyDeltas(RigidWorld& inoutWorld) noexcept;

    /// Sample the trace checkpoint if `substep` and `phase` are the sampled ones.
    static void SampleTrace(RigidWorld& inoutWorld, uint32 substep, internal::SolverPhase phase) noexcept;

    /// Residual and saturation fields of the diagnostics, evaluated after the last relaxation pass of the tick.
    [[nodiscard]] static SolverDiagnostics EvaluateResiduals(const RigidWorld& world) noexcept;

    /// Apply restitution after the substeps: up to RestitutionIterationCount passes, until one applies nothing.
    static void ApplyRestitution(RigidWorld& inoutWorld) noexcept;

    /// Store accumulated and applied impulses into the scratch contact generation and publish the diagnostics,
    /// completing `residuals` from EvaluateResiduals.
    static void Finish(RigidWorld& inoutWorld, uint64 tick, const SolverDiagnostics& residuals) noexcept;

    /// Attach or detach (`traceOrNull` null) the private trace. The trace must outlive its attachment.
    static void SetTrace(RigidWorld& inoutWorld, internal::SolverTrace* traceOrNull) noexcept;

    /// Fault injection for tests: overwrite every published contact point's cached normal impulse, which the next
    /// Step warm starts from. Validated public inputs cannot produce a nonfinite solver result.
    static void InjectCachedNormalImpulse(RigidWorld& inoutWorld, float64 impulse) noexcept;

    /// Mixed material of two identifiers: a pair override, or geometric-mean friction and maximum restitution.
    [[nodiscard]] static SurfaceMaterial
    ResolveMaterial(const RigidWorld& world, uint32 firstMaterial, uint32 secondMaterial) noexcept;

    /// Kernel: prepare one manifold's points, appending them to the world's solver points.
    static void PrepareManifold(RigidWorld& inoutWorld, uint32 manifold) noexcept;

    /// Kernel: apply one manifold's accumulated impulses.
    [[nodiscard]] static bool ShouldSolveManifold(const RigidWorld& world, const SolverManifold& manifold) noexcept;

    static void WarmStartManifold(RigidWorld& inoutWorld, uint32 manifold) noexcept;

    /// Kernel: solve one manifold's normal rows, then its friction rows.
    static void SolveManifold(RigidWorld& inoutWorld, uint32 manifold, bool shouldUseBias) noexcept;

    /// Kernel: apply one manifold's restitution. Returns whether it applied any impulse.
    static bool RestituteManifold(RigidWorld& inoutWorld, uint32 manifold) noexcept;

    /// @brief Kernel: evaluate one manifold's rows on the current state without applying anything.
    ///
    /// Writes CONTACT_POINT_ROW_COUNT rows per point, normal row first, into `outRows`, which must hold
    /// MAX_MANIFOLD_ROW_COUNT; returns the number written.
    static uint32 EvaluateManifold(const RigidWorld& world,
                                   uint32 manifold,
                                   bool shouldUseBias,
                                   foundation::BorrowedView<internal::SolverTraceRow> outRows) noexcept;

private:
    /// The contact generation the current Step fills and the solver reads and writes.
    [[nodiscard]] static ContactTables& getScratchTables(RigidWorld& inoutWorld) noexcept;
    [[nodiscard]] static Endpoints getEndpoints(RigidWorld& inoutWorld, const SolverManifold& manifold) noexcept;
    /// Union-find root with path halving. Roots are always the smallest slot of their set.
    [[nodiscard]] static uint32 findRoot(RigidWorld& inoutWorld, uint32 slot) noexcept;
    /// Join the islands of two dynamic body slots.
    static void join(RigidWorld& inoutWorld, uint32 first, uint32 second) noexcept;

public:
    /// Most rows of one manifold.
    static constexpr uint32 MAX_MANIFOLD_ROW_COUNT = collision::MAX_CONTACT_PATCH_POINTS * CONTACT_POINT_ROW_COUNT;
};
} // namespace ludus::physics::rigid
