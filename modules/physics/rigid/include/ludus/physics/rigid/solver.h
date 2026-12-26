#pragma once

/// @file
/// @brief Contact solver of a RigidWorld: surface materials and their mixing, soft-constraint tuning, and bounded
/// row and island diagnostics.
///
/// See "Contact solver" in docs/architecture/physics-rigid.md and "Constraints and solver tuning" in
/// docs/architecture/physics-systems.md. The solver is a warm-started sequential-impulse solver with soft
/// constraints, substeps and a relaxation pass: the combination Erin Catto's Solver2D names Soft Step.

#include <ludus/foundation/base/core.h>

#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
/// Default Coulomb friction coefficient of a surface material.
inline constexpr float64 DEFAULT_FRICTION_COEFFICIENT = 0.6;

/// Largest admitted friction coefficient.
inline constexpr float64 MAX_FRICTION_COEFFICIENT = 10.0;

/// Largest admitted restitution coefficient: a perfectly elastic bounce.
inline constexpr float64 MAX_RESTITUTION_COEFFICIENT = 1.0;

/// Default contact stiffness, hertz: the natural frequency of a contact's soft constraint.
inline constexpr float64 DEFAULT_CONTACT_HERTZ = 30.0;

/// Largest admitted contact stiffness, hertz. The solver also clamps it to a quarter of the substep rate.
inline constexpr float64 MAX_CONTACT_HERTZ = 1.0e4;

/// Default contact damping ratio, dimensionless: strongly overdamped, so contacts push out without bouncing.
inline constexpr float64 DEFAULT_CONTACT_DAMPING_RATIO = 10.0;

/// Largest admitted contact damping ratio.
inline constexpr float64 MAX_CONTACT_DAMPING_RATIO = 1.0e3;

/// Default fastest speed, meters per second, at which a contact pushes interpenetrating bodies apart.
inline constexpr float64 DEFAULT_MAX_CORRECTION_SPEED_METERS_PER_SECOND = 3.0;

/// Default penetration, meters, that the soft constraint leaves uncorrected, so resting contacts do not chatter.
inline constexpr float64 DEFAULT_ALLOWED_PENETRATION_METERS = 0.0;

/// Largest admitted allowed penetration, meters.
inline constexpr float64 MAX_ALLOWED_PENETRATION_METERS = 0.1;

/// Default approach speed, meters per second, below which a contact does not bounce.
inline constexpr float64 DEFAULT_RESTITUTION_THRESHOLD_METERS_PER_SECOND = 1.0;

/// Default solve iterations per substep.
inline constexpr uint32 DEFAULT_SOLVER_ITERATION_COUNT = 1;

/// Minimum biased contact passes per substep for an island with multiple incoming impacts.
inline constexpr uint32 MIN_IMPACT_SOLVE_PASSES = 4;

/// Default relaxation iterations per substep.
inline constexpr uint32 DEFAULT_RELAX_ITERATION_COUNT = 1;

/// Default restitution passes per tick.
inline constexpr uint32 DEFAULT_RESTITUTION_ITERATION_COUNT = 8;

/// Most solve, relaxation or restitution iterations.
inline constexpr uint32 MAX_SOLVER_ITERATION_COUNT = 64;

/// Scalar solver rows of one contact point: its normal row and two friction rows.
inline constexpr uint32 CONTACT_POINT_ROW_COUNT = 3;

/// Largest number of solver rows a world admits.
inline constexpr uint32 MAX_RIGID_WORLD_SOLVER_ROWS = 1U << 26U;

/// Largest number of surface materials a world admits.
inline constexpr uint32 MAX_SURFACE_MATERIALS = 1U << 16U;

/// Largest number of material pair overrides a world admits.
inline constexpr uint32 MAX_MATERIAL_PAIR_OVERRIDES = 1U << 16U;

/// @brief Whether a world responds to its contacts.
enum class ContactResponse : uint8
{
    /// Solve contacts every substep: bodies push each other apart, rest, slide with friction and bounce.
    Solve,
    /// Generate, match and export contacts, but let bodies move through each other. For contact research and
    /// for tests of contact generation alone.
    DetectOnly,
};

/// @brief Friction and restitution of one surface, or of a mixed pair.
///
/// Friction is one dimensionless Coulomb coefficient for sticking and sliding. Restitution is the fraction of the
/// approach speed a contact returns, applied only above ContactSolverSettings::RestitutionThresholdMetersPerSecond.
struct SurfaceMaterial final
{
    float64 Friction = DEFAULT_FRICTION_COEFFICIENT; ///< Coulomb coefficient in [0, MAX_FRICTION_COEFFICIENT].
    float64 Restitution = 0.0;                       ///< Restitution in [0, MAX_RESTITUTION_COEFFICIENT].
};

/// @brief Tuning of the contact solver; part of replay configuration.
///
/// Stiffness is given as a frequency and a damping ratio, not as solver coefficients: the solver converts them
/// relative to the substep duration `h`. The effective stiffness is `min(ContactHertz, 0.25 / h)`, doubled for
/// contacts against a static or kinematic body, which cannot yield.
struct ContactSolverSettings final
{
    ContactResponse Response = ContactResponse::Solve; ///< Whether contacts push bodies apart.
    /// Solve iterations per substep, with the soft position bias, in [1, MAX_SOLVER_ITERATION_COUNT].
    /// Islands with multiple closing manifolds without cached support get at least MIN_IMPACT_SOLVE_PASSES
    /// contact passes per substep for that tick. Joint and relaxation counts are unchanged.
    uint32 IterationCount = DEFAULT_SOLVER_ITERATION_COUNT;
    /// Relaxation iterations per substep, without the bias, in [1, MAX_SOLVER_ITERATION_COUNT]. They remove the
    /// velocity the bias added, so pushed-apart bodies do not keep flying apart.
    uint32 RelaxIterationCount = DEFAULT_RELAX_ITERATION_COUNT;
    float64 ContactHertz = DEFAULT_CONTACT_HERTZ; ///< Contact stiffness, hertz, in (0, MAX_CONTACT_HERTZ].
    /// Contact damping ratio, dimensionless, in [0, MAX_CONTACT_DAMPING_RATIO].
    float64 ContactDampingRatio = DEFAULT_CONTACT_DAMPING_RATIO;
    /// Fastest push-out speed, meters per second, in (0, MAX_LINEAR_SPEED_METERS_PER_SECOND].
    float64 MaxCorrectionSpeedMetersPerSecond = DEFAULT_MAX_CORRECTION_SPEED_METERS_PER_SECOND;
    /// Penetration left uncorrected, meters, in [0, MAX_ALLOWED_PENETRATION_METERS].
    float64 AllowedPenetrationMeters = DEFAULT_ALLOWED_PENETRATION_METERS;
    /// Approach speed, meters per second, at or below which contacts do not bounce, in
    /// [0, MAX_LINEAR_SPEED_METERS_PER_SECOND]. Resting contacts therefore never bounce on their own corrections.
    float64 RestitutionThresholdMetersPerSecond = DEFAULT_RESTITUTION_THRESHOLD_METERS_PER_SECOND;
    /// Material of every collider whose Material identifier has no entry set by RigidWorld::TrySetSurfaceMaterial.
    SurfaceMaterial DefaultMaterial{};
    /// Restitution passes per tick, in [1, MAX_SOLVER_ITERATION_COUNT]; passes stop early once one applies nothing.
    /// Several are needed for simultaneous impacts: a single sequential pass makes their outcome depend on contact
    /// order and loses energy. Each pass shrinks the remaining error about fourfold in a three-body line.
    uint32 RestitutionIterationCount = DEFAULT_RESTITUTION_ITERATION_COUNT;
};

/// @brief Bounded diagnostics of the contact solver's last completed tick.
///
/// Residuals are evaluated once per tick, after the last relaxation pass of the last substep and before
/// restitution: each row's projected impulse correction under the relaxation pass's own row math and current
/// bounds, computed without applying it. A row at its bound with a zero residual is feasibly saturated; a nonzero
/// residual is the correction the row still asks for.
struct SolverDiagnostics final
{
    bool HasSolved = false;       ///< Whether any tick has run the solver.
    uint64 Tick = 0;              ///< The tick the last solve ran for.
    float64 SubstepSeconds = 0.0; ///< Substep duration, seconds.
    /// Effective stiffness, hertz, of contacts between two dynamic bodies after the substep clamp.
    float64 ContactHertz = 0.0;
    /// Effective stiffness, hertz, of contacts against a static or kinematic body.
    float64 InfiniteMassContactHertz = 0.0;
    usize IslandCount = 0;           ///< Islands: dynamic bodies connected through contacts, singletons included.
    usize ManifoldCount = 0;         ///< Contact manifolds solved: one per contact patch.
    usize PointCount = 0;            ///< Contact points solved.
    usize RowCount = 0;              ///< Scalar rows solved: CONTACT_POINT_ROW_COUNT per point.
    usize WarmStartedPointCount = 0; ///< Points that began the tick with a nonzero cached impulse.
    /// Points whose cached friction impulse was clamped to the current friction bound before warm starting.
    usize ClampedWarmStartCount = 0;
    usize RestitutionPointCount = 0;                ///< Points that received a restitution impulse.
    usize SeparatingNormalRowCount = 0;             ///< Normal rows at their lower bound, a zero impulse.
    usize SaturatedFrictionRowCount = 0;            ///< Friction rows at the Coulomb bound of their point.
    float64 MaxNormalResidualNewtonSeconds = 0.0;   ///< Largest normal-row residual, newton seconds.
    float64 RmsNormalResidualNewtonSeconds = 0.0;   ///< Root mean square of normal-row residuals.
    float64 MaxFrictionResidualNewtonSeconds = 0.0; ///< Largest friction-row residual, newton seconds.
    float64 RmsFrictionResidualNewtonSeconds = 0.0; ///< Root mean square of friction-row residuals.
    usize RowHighWater = 0;    ///< Largest row count any tick needed since initialization, including failed ones.
    usize IslandHighWater = 0; ///< Largest island count any tick needed since initialization, including failed ones.
    /// Additional biased contact passes summed over impact islands and substeps of this tick.
    usize ExtraImpactPassCount = 0;
};
} // namespace ludus::physics::rigid
