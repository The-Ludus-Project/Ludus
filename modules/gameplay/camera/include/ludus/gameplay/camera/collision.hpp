#pragma once

/// @file
/// @brief C2 camera collision: a read-only query interface, the near-plane guard, boom and movement sweeps,
/// endpoint and region validation, and bounded recovery.
///
/// The camera never links a physics backend. A game adapts its collision service to CameraCollisionQueries for
/// one update (the installed `Ludus::GameplayCameraPhysics` target adapts a PhysicsCollision read view). See
/// "Physical collision and target visibility" in docs/architecture/camera-systems.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>

namespace ludus::gameplay::camera
{
/// Default camera body radius in world units; the guard is never smaller.
inline constexpr foundation::float32 DEFAULT_CAMERA_BODY_RADIUS = 0.2F;
/// Default margin, in world units, added to the radius that encloses the near-plane rectangle.
inline constexpr foundation::float32 DEFAULT_CAMERA_GUARD_MARGIN = 0.02F;
/// Default half-life, in seconds, of outward boom recovery after an obstruction clears.
inline constexpr foundation::float32 DEFAULT_CAMERA_RECOVERY_HALF_LIFE_SECONDS = 0.15F;
/// Default growth, in world units, the safe boom must gain before a partly compressed boom starts recovering.
inline constexpr foundation::float32 DEFAULT_CAMERA_RECOVERY_HYSTERESIS = 0.05F;
/// Distance, in world units, a constrained camera stops short of a reported contact, so the next update's sweeps
/// start separated rather than touching.
inline constexpr foundation::float64 CAMERA_COLLISION_SKIN = 1.0e-3;
/// Largest boom or movement component, in world units, the solver narrows into a camera-local offset.
inline constexpr foundation::float64 MAX_CAMERA_BOOM_COMPONENT = 1.0e4;
/// Recovery candidates one update may try before the held pose: the desired shot, the alternate shoulder and the
/// centered boom.
inline constexpr foundation::usize MAX_CAMERA_COLLISION_CANDIDATES = 3;
/// One detour can sweep both legs and check the waypoint's reach from the anchor.
inline constexpr foundation::usize CAMERA_DETOUR_QUERIES = 3;
/// Mandatory allowance for boom, movement, stopped-eye reach and endpoint overlap per candidate.
inline constexpr foundation::usize CAMERA_QUERIES_PER_CANDIDATE = 4;
/// Upper bound for every candidate, one detour on the desired shot and the held pose's overlap.
/// Optional work never consumes the mandatory allowance.
inline constexpr foundation::usize MAX_CAMERA_COLLISION_QUERIES =
    MAX_CAMERA_COLLISION_CANDIDATES * CAMERA_QUERIES_PER_CANDIDATE + CAMERA_DETOUR_QUERIES + 1;

/// Completion of one adapter query. Anything other than Success makes the camera solve fail with
/// CameraStatus::QueryUnavailable; an incomplete or truncated query is never a clear result.
enum class CameraQueryStatus : foundation::uint8
{
    /// The query completed against the adapter's scene snapshot and wrote its result.
    Success,
    /// The request is outside the backend's admitted values (coordinates, distances or radius).
    InvalidInput,
    /// The backend cannot answer: no scene, an inactive snapshot, exhausted work or a truncated answer.
    Unavailable,
};

/// What a sphere sweep found.
enum class CameraSweepOutcome : foundation::uint8
{
    /// The sphere completes its translation without touching a blocker.
    Clear,
    /// The sphere first touches a blocker at CameraSweepResult::Fraction.
    Hit,
    /// The sphere already overlaps a blocker at its start; a sweep is not depenetration.
    StartedOverlapping,
};

/// Translation-only sweep of a sphere in world space.
struct CameraSphereSweep final
{
    /// Sphere center at the start, in world units.
    foundation::math::Vector3d StartWorld{};
    /// Full displacement, in world units; may be zero (then only the starting overlap is tested).
    foundation::math::Vector3d TranslationWorld{};
    /// Positive sphere radius in world units.
    foundation::float64 Radius = 0.0;
};

/// Earliest contact of a sphere sweep.
struct CameraSweepResult final
{
    /// Clear, Hit or StartedOverlapping.
    CameraSweepOutcome Outcome = CameraSweepOutcome::Clear;
    /// Fraction of the translation in [0, 1] at first contact; one when clear, zero for a starting overlap.
    foundation::float64 Fraction = 1.0;
    /// Whether NormalWorld is valid (a Hit with a separating normal).
    bool HasNormal = false;
    /// Unit separating normal from the blocker toward the sphere; zero unless HasNormal.
    foundation::math::Vector3d NormalWorld{};
    /// Stable game identity of the blocker (for example an entity binding); zero when clear or unidentified.
    foundation::uint64 BlockerId = 0;
};

/// Stationary sphere overlap test in world space.
struct CameraSphereOverlap final
{
    /// Sphere center in world units.
    foundation::math::Vector3d CenterWorld{};
    /// Positive sphere radius in world units.
    foundation::float64 Radius = 0.0;
};

/// Answer of a sphere overlap test. Touching without shared interior is not an overlap.
struct CameraOverlapResult final
{
    /// Whether any blocker overlaps the sphere.
    bool IsOverlapping = false;
    /// Stable game identity of one overlapping blocker; zero when clear or unidentified.
    foundation::uint64 BlockerId = 0;
};

/// @brief Read-only scene queries a camera solve borrows for one call.
///
/// The game constructs an adapter per update over one immutable scene snapshot, with the filter that excludes
/// the followed bodies and any nonblocking material, and passes it by reference. The camera never stores it.
/// Every query must answer against the same snapshot; geometry changing after the solve is outside the safety
/// claim. Implementations must not allocate on the update path, must not throw and must leave outputs unchanged
/// when they return a failure.
class CameraCollisionQueries
{
public:
    /// Immutable revision of the scene snapshot every query of this adapter reads; copied into traces.
    [[nodiscard]] virtual foundation::uint64 GetSceneRevision() const noexcept = 0;

    /// Find the earliest blocker a translating sphere touches.
    /// @param sweep Start, displacement and radius in world units.
    /// @param outResult Replaced only on Success.
    /// @return Success, InvalidInput or Unavailable.
    [[nodiscard]] virtual CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                           CameraSweepResult& outResult) const noexcept = 0;

    /// Test whether a stationary sphere overlaps any blocker.
    /// @param overlap Center and radius in world units.
    /// @param outResult Replaced only on Success.
    /// @return Success, InvalidInput or Unavailable.
    [[nodiscard]] virtual CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                             CameraOverlapResult& outResult) const noexcept = 0;

protected:
    /// Adapters are constructed by games and backends only.
    CameraCollisionQueries() noexcept = default;
    /// Adapters are plain borrowed views and may be copied by their owners.
    CameraCollisionQueries(const CameraCollisionQueries&) noexcept = default;
    /// Adapters are plain borrowed views and may be copied by their owners.
    CameraCollisionQueries& operator=(const CameraCollisionQueries&) noexcept = default;
    /// Adapters are plain borrowed views and may be moved by their owners.
    CameraCollisionQueries(CameraCollisionQueries&&) noexcept = default;
    /// Adapters are plain borrowed views and may be moved by their owners.
    CameraCollisionQueries& operator=(CameraCollisionQueries&&) noexcept = default;
    /// Not deleted through this interface.
    ~CameraCollisionQueries() noexcept = default;
};

/// Optional inclusive, axis-aligned region for the camera eye in world units.
struct CameraRegionBounds final
{
    /// Whether collision candidate validation enforces this region.
    bool IsEnabled = false;
    /// Finite lower corner. Each component must be at most the corresponding maximum.
    foundation::math::Vector3d MinimumWorld{};
    /// Finite upper corner. Equal components allow a plane, line or point.
    foundation::math::Vector3d MaximumWorld{};

    /// Whether the eye is admitted by these validated bounds. Disabled bounds admit any eye.
    [[nodiscard]] LUDUS_INLINE bool IsEyeAllowed(foundation::math::Vector3d eyeWorld) const noexcept
    {
        return IsEnabled == false ||
               (MinimumWorld.X <= eyeWorld.X && eyeWorld.X <= MaximumWorld.X && MinimumWorld.Y <= eyeWorld.Y &&
                eyeWorld.Y <= MaximumWorld.Y && MinimumWorld.Z <= eyeWorld.Z && eyeWorld.Z <= MaximumWorld.Z);
    }

    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraRegionBounds&, const CameraRegionBounds&) = default;
};

/// Authored collision response of one rig. Disabled by default, which keeps the C1 unconstrained behavior.
struct CameraCollisionParameters final
{
    /// Whether the director constrains this rig's publications against CameraFrameInput's queries.
    bool IsEnabled = false;
    /// Finite positive camera body radius in world units; the guard is at least this large.
    foundation::float32 BodyRadius = DEFAULT_CAMERA_BODY_RADIUS;
    /// Finite nonnegative margin, in world units, added to the near-plane enclosing radius.
    foundation::float32 GuardMargin = DEFAULT_CAMERA_GUARD_MARGIN;
    /// Finite nonnegative boom length, in world units, below which a candidate is rejected and the next one is
    /// tried. Zero accepts any compression; a candidate whose desired boom is shorter needs its full boom.
    foundation::float32 MinimumBoomLength = 0.0F;
    /// Finite nonnegative half-life, in seconds, of outward recovery; zero snaps back to the safe length.
    foundation::float32 RecoveryHalfLifeSeconds = DEFAULT_CAMERA_RECOVERY_HALF_LIFE_SECONDS;
    /// Finite nonnegative world units the safe boom must exceed the current boom by before a partly compressed
    /// boom recovers; a fully clear boom always recovers. Prevents contact/release chatter.
    foundation::float32 RecoveryHysteresis = DEFAULT_CAMERA_RECOVERY_HYSTERESIS;
    /// Whether to try the mirrored shoulder (camera-local X negated) when the desired shot is rejected.
    bool ShouldTryAlternateShoulder = false;
    /// Whether to try the boom with no shoulder offset (camera-local X zeroed) when the desired shot is rejected.
    bool ShouldTryCenteredBoom = false;
    /// Optional eye region used by the collision solve and by the director's translation effects.
    CameraRegionBounds RegionBounds{};
    /// Probe one two-segment route on a movement hit for the desired shot before using the local stop or cut.
    /// Disable for the original local response with no lateral waypoint or additional sweeps.
    bool ShouldTryDetour = true;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraCollisionParameters&,
                                                   const CameraCollisionParameters&) = default;
};

/// Which candidate a solve accepted.
enum class CameraCollisionCandidate : foundation::uint8
{
    /// The desired shot, possibly with a compressed boom.
    Desired,
    /// The desired boom with the camera-local shoulder offset mirrored.
    AlternateShoulder,
    /// The desired boom with the camera-local shoulder offset removed.
    CenteredBoom,
    /// No candidate was feasible; the revalidated last safe eye is held.
    HeldPose,
};

/// One constraint solve: the anchor and desired base pose after placement, damping and transition.
struct CameraCollisionInput final
{
    /// Boom root in world units: the published pivot (the eye itself for fixed rigs).
    foundation::math::Vector3d AnchorWorld{};
    /// Desired base pose; its orientation is preserved, only the eye moves.
    CameraPose Desired{};
    /// Final lens used to size the near-plane guard.
    CameraLens Lens{};
    /// Finite positive width / height of the widest drawable this output presents.
    foundation::float32 ViewportAspect = 0.0F;
    /// Finite nonnegative presentation seconds; zero pauses outward recovery but never delays a shortening.
    foundation::float64 DeltaSeconds = 0.0;
    /// Enabled, valid collision parameters.
    CameraCollisionParameters Parameters{};
};

/// Retained collision history of one output. Plain values: copy it to checkpoint or preview.
struct CameraCollisionState final
{
    /// False until the first accepted solve; an unprimed state takes the safe boom at once and has no movement.
    bool IsPrimed = false;
    /// Last accepted eye, in world units; revalidated before it is reused.
    foundation::math::Vector3d SafeEyeWorld{};
    /// Damped boom fraction in [0, 1] before the movement response, retained for outward recovery.
    foundation::float64 BoomScale = 1.0;
    /// Candidate accepted last; recovery damping continues only on the same candidate.
    CameraCollisionCandidate Candidate = CameraCollisionCandidate::Desired;
};

/// Outcome of the optional detour on the desired shot.
enum class CameraDetourOutcome : foundation::uint8
{
    /// No movement hit on the desired shot or detours disabled.
    NotTried,
    /// Both legs and the waypoint boom cleared. Only the waypoint is published this update.
    Waypoint,
    /// The waypoint or target is outside the permitted region or the waypoint violates the boom minimum.
    OutsideLimits,
    /// The guard cannot travel from the previous eye to the waypoint.
    FirstLegBlocked,
    /// The guard cannot travel from the waypoint to the proposed eye.
    SecondLegBlocked,
    /// The waypoint has no clear path from the anchor.
    AnchorPathBlocked,
    /// The final overlap check rejected the waypoint.
    WaypointOverlapping,
};

/// Accepted result and checkpoint of one solve.
struct CameraCollisionResult final
{
    /// Accepted pose: the desired orientation at a validated eye.
    CameraPose Pose{};
    /// Desired eye before constraints, in world units.
    foundation::math::Vector3d DesiredEyeWorld{};
    /// Guard sphere radius in world units, enclosing the near-plane rectangle and the camera body.
    foundation::float64 GuardRadius = 0.0;
    /// Scene revision reported by the adapter.
    foundation::uint64 SceneRevision = 0;
    /// Accepted candidate.
    CameraCollisionCandidate Candidate = CameraCollisionCandidate::Desired;
    /// Safe fraction of the accepted candidate's boom from the boom sweep, in [0, 1].
    foundation::float64 SafeBoomScale = 1.0;
    /// Damped boom target in [0, SafeBoomScale]. A movement stop or waypoint can put the eye off this boom.
    foundation::float64 BoomScale = 1.0;
    /// The boom sweep hit a blocker before the desired eye.
    bool IsBoomCompressed = false;
    /// A movement hit resulted in a stop or a waypoint short of the proposed eye.
    bool IsMovementBlocked = false;
    /// The boom root itself overlapped a blocker for at least one tried candidate.
    bool IsAnchorObstructed = false;
    /// The eye jumped without a validated path from the last safe eye (the retained eye became obstructed, or a
    /// blocked movement lost its reach to the anchor); renderers should reject view history.
    bool IsCut = false;
    /// Blocker that first constrained the accepted eye; zero when none or unidentified.
    foundation::uint64 BlockerId = 0;
    /// Queries spent, at most MAX_CAMERA_COLLISION_QUERIES.
    foundation::usize QueryCount = 0;
    /// Whether this update reached a waypoint or exhausted its detour attempt.
    CameraDetourOutcome Detour = CameraDetourOutcome::NotTried;
};

/// Check collision parameters: finite positive body radius and finite nonnegative margin, minimum boom,
/// recovery half-life and hysteresis, plus finite, ordered region corners. Disabled parameters and bounds
/// are still checked. Returns InvalidInput on malformed parameters. No allocation.
[[nodiscard]] CameraStatus ValidateCameraCollisionParameters(const CameraCollisionParameters& parameters) noexcept;

/// Radius of an eye-centered sphere that encloses the near-plane rectangle in any orientation, plus the margin,
/// and is never smaller than the body radius.
///
/// For half extents `hy` and `hx = aspect * hy` at near distance `n` the radius is
/// `sqrt(n*n + hy*hy + hx*hx) + margin`. Perspective uses `hy = n * tan(verticalFov / 2)`; orthographic uses the
/// actual visible half span `max(VerticalSpan, MinimumVisibleWidth / aspect) / 2` at its near distance.
/// @param lens Valid lens.
/// @param viewportAspect Finite positive width / height.
/// @param parameters Valid parameters supplying body radius and margin.
/// @param outRadius Replaced only on Success.
/// @return InvalidInput or OutOfRange; failure preserves outRadius. No allocation.
[[nodiscard]] CameraStatus TryComputeCameraGuardRadius(const CameraLens& lens,
                                                       foundation::float32 viewportAspect,
                                                       const CameraCollisionParameters& parameters,
                                                       foundation::float64& outRadius) noexcept;

/// @brief Constrain one desired base pose against a scene snapshot.
///
/// Candidates are tried in a fixed order: the desired shot, then (when enabled and the shot has a shoulder offset)
/// the alternate shoulder and the centered boom. Each candidate:
/// 1. sweeps the guard sphere from the anchor to its eye; a starting overlap rejects it, a hit shortens the boom
///    immediately (stopping CAMERA_COLLISION_SKIN short), and a boom shorter than MinimumBoomLength rejects it;
/// 2. recovers outward toward the freshly queried safe length with half-life damping and hysteresis;
/// 3. sweeps from the last safe eye to the proposed eye. On a hit the desired shot may try one lateral waypoint.
///    Both legs and the anchor-to-waypoint sweep must clear the same guard. Only the waypoint is published,
///    so the next solve checks movement anew. Without a usable detour, stop before contact if the anchor can
///    reach that stop. Otherwise, or when the last eye is now obstructed, take the boom eye as a cut.
/// 4. checks the resulting eye against the region bounds and validates its overlap. For a primed solve, the last
///    safe eye must also be in the region: both ends inside a convex box prove containment of the straight path.
///    The boom anchor and guard sphere may extend outside the eye region.
/// When every candidate is rejected the last safe eye is held only if it still passes the region and overlap checks.
/// The orientation is never changed:
/// shortening toward the anchor keeps the anchor at the same image position.
/// @param input Anchor, desired pose, lens, aspect, delta and enabled parameters.
/// @param queries Adapter borrowed for this call.
/// @param inoutState Retained history, replaced only on Success.
/// @param outResult Replaced only on Success.
/// @return InvalidInput (malformed input or disabled parameters), OutOfRange, QueryUnavailable (any query
/// failed) or NoValidPose (no candidate and no revalidated held pose). Every failure preserves state and result.
/// @note At most MAX_CAMERA_COLLISION_QUERIES queries; no allocation; one owner thread per state.
[[nodiscard]] CameraStatus TrySolveCameraCollision(const CameraCollisionInput& input,
                                                   const CameraCollisionQueries& queries,
                                                   CameraCollisionState& inoutState,
                                                   CameraCollisionResult& outResult) noexcept;
} // namespace ludus::gameplay::camera
