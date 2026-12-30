#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/triangle_mesh.h>

namespace ludus::gameplay::traversal
{
/// Indexed static triangles for one collision instance, borrowed during Start or Cook.
struct StaticColliderInstance final
{
    /// Vertex positions in mesh-local metres.
    foundation::BorrowedView<const foundation::math::Vector3> PositionsMesh;
    /// Consecutive index triples into PositionsMesh.
    foundation::BorrowedView<const foundation::uint32> TriangleIndices;
    /// Transform applied to positions during cooking.
    foundation::math::Affine3 MeshToWorld{};
    /// Zero for permanent geometry. Instances sharing a nonzero value, such as the parts of one door, form a group
    /// that SetGroupEnabled takes out of collision and puts back.
    foundation::uint32 Group = 0;
    /// Nonzero for a static voxel chunk section. Sections of one closed, outward-wound grid share this ID.
    /// Keep Group zero. Each section cooks independently, including across material and chunk boundaries.
    foundation::uint32 VoxelGrid = 0;
};

/// Rigid placement mapping a collider group's cooked rest-world space into posed world space.
struct ColliderGroupPose final
{
    /// World-space translation applied after Rotation, in metres.
    foundation::math::Vector3d TranslationWorld{};
    /// Unit rotation from the group's rest-world axes to posed world axes.
    foundation::math::Quaternion Rotation = foundation::math::QuaternionIdentity();
};

/// Upright square-footprint collision box and camera offset, in metres.
struct WalkingBodyDimensions final
{
    /// Default standing box height in metres.
    static constexpr foundation::float64 DEFAULT_HEIGHT_METRES = 1.75;
    /// Default standing eye height in metres.
    static constexpr foundation::float64 DEFAULT_EYE_HEIGHT_METRES = 1.6;
    /// Default box half-width in either stance, in metres.
    static constexpr foundation::float64 DEFAULT_HALF_WIDTH_METRES = 0.24;

    /// Full height measured from the feet.
    foundation::float64 HeightMetres = DEFAULT_HEIGHT_METRES;
    /// Distance from the feet to the eye. Must be in (0, HeightMetres].
    foundation::float64 EyeHeightMetres = DEFAULT_EYE_HEIGHT_METRES;
    /// Half the width and depth. Must be positive.
    foundation::float64 HalfWidthMetres = DEFAULT_HALF_WIDTH_METRES;
};

/// Stance dimensions. Crouched dimensions cannot exceed the corresponding standing dimensions.
struct WalkingDimensions final
{
    /// Default crouched box height in metres.
    static constexpr foundation::float64 DEFAULT_CROUCHED_HEIGHT_METRES = 1.1;
    /// Default crouched eye height in metres.
    static constexpr foundation::float64 DEFAULT_CROUCHED_EYE_HEIGHT_METRES = 0.95;

    /// Dimensions used by Start, Place, and automatic fall recovery.
    WalkingBodyDimensions Standing{};
    /// Dimensions used after a successful crouch request.
    WalkingBodyDimensions Crouched
    {
        .HeightMetres = DEFAULT_CROUCHED_HEIGHT_METRES,
        .EyeHeightMetres = DEFAULT_CROUCHED_EYE_HEIGHT_METRES,
    };
};

/// Jump tuning a game chooses for one character, in SI units. The defaults reproduce the built-in grounded jump.
/// The controller simulates at 120 fixed ticks per second; the game keeps input mapping, animation and audio.
struct WalkingJumpSettings final
{
    /// Constant downward acceleration of an airborne body, in metres per second squared.
    static constexpr foundation::float64 GRAVITY_METRES_PER_SECOND_SQUARED = 9.81;
    /// Default upward takeoff speed in metres per second. It rises about 1.0 m above level ground.
    static constexpr foundation::float64 DEFAULT_TAKEOFF_SPEED_METRES_PER_SECOND = 4.5;
    /// Largest accepted takeoff speed in metres per second.
    static constexpr foundation::float64 MAX_TAKEOFF_SPEED_METRES_PER_SECOND = 20;
    /// Largest accepted ledge grace interval in seconds.
    static constexpr foundation::float64 MAX_LEDGE_GRACE_SECONDS = 0.5;

    /// Vertical speed set at takeoff, in metres per second, in [0, MAX_TAKEOFF_SPEED_METRES_PER_SECOND].
    /// The rise above the takeoff point is close to speed squared over twice the gravity. Zero disables jumping.
    foundation::float64 TakeoffSpeedMetresPerSecond = DEFAULT_TAKEOFF_SPEED_METRES_PER_SECOND;
    /// How long after the body last ended a tick on walkable support a press can still take off, in seconds, in
    /// [0, MAX_LEDGE_GRACE_SECONDS]. It is rounded down to whole fixed ticks. A jump spends the grace until the body
    /// lands again, so the grace never allows a second jump in the air. Zero requires current support.
    foundation::float64 LedgeGraceSeconds = 0;
};

/// The accepted body shape.
enum class WalkingStance : foundation::uint8
{
    Standing, ///< The full-height shape.
    Crouched, ///< The reduced shape.
};

/// A stance change selected by the caller.
enum class StanceRequest : foundation::uint8
{
    None,   ///< No stance change requested.
    Stand,  ///< Expand to standing if the space is clear.
    Crouch, ///< Shrink to the crouched dimensions.
};

/// Outcome of consuming a stance request at a tick boundary.
enum class StanceResult : foundation::uint8
{
    None,                  ///< No request resolved in this call.
    Applied,               ///< The requested stance is active, including a request for the current stance.
    InsufficientClearance, ///< The standing box would overlap collision geometry. The pose is preserved.
};

/// The game's current authored step target and eligibility decision.
struct AssistedStepContext final
{
    /// Authored point on the intended walkable landing surface, in world metres.
    foundation::math::Vector3d LandingFeetWorld{};
    /// Whether the game currently offers this authored target.
    bool HasTarget = false;
    /// Whether the character is currently eligible for this target under the game's rules.
    bool IsEligible = false;
};

/// Outcome of resolving or previewing an assisted step.
enum class AssistedStepResult : foundation::uint8
{
    None,              ///< No request resolved in this call.
    Ready,             ///< A read-only preview found a clear path and landing.
    Completed,         ///< The request committed a grounded pose at the landing.
    Unavailable,       ///< The target is absent, changed, out of reach, or the player is airborne.
    Ineligible,        ///< The game denied its current target.
    PathObstructed,    ///< The body cannot rise or traverse to the authored landing.
    LandingObstructed, ///< The landing box is blocked or lacks walkable support at the authored height.
};

/// Outcome of resolving a jump press at a fixed tick.
enum class JumpResult : foundation::uint8
{
    None,        ///< No jump press resolved in this call.
    TookOff,     ///< The press started a jump from support or within the ledge grace interval.
    Unavailable, ///< The body had no support or remaining grace, or jumping is disabled. The press is discarded.
};

/// Sampled movement and action input for the next fixed tick.
struct WalkingInput final
{
    /// Finite velocity in world metres per second. The Y component does not affect motion.
    foundation::math::Vector3d VelocityWorld{};
    /// Current authored target and eligibility, including on the sample that resolves a queued press.
    AssistedStepContext AssistedStep{};
    /// A change to a non-None value queues a stance request.
    StanceRequest Stance = StanceRequest::None;
    /// Whether a jump was pressed since the previous sample. The caller detects the press.
    bool ShouldJump = false;
    /// Whether assisted step is held. A rising edge queues the current target.
    bool IsAssistedStepHeld = false;
    /// Whether jump is held. A rising edge queues one press; holding it never repeats the jump after landing.
    bool IsJumpHeld = false;
};

/// The accepted pose and one-shot results produced by an Advance call.
struct WalkingUpdate final
{
    /// The accepted eye position in world metres after all elapsed ticks.
    foundation::math::Vector3d EyeWorld{};
    /// The accepted base centre of the collision box in world metres.
    foundation::math::Vector3d FeetWorld{};
    /// The accepted stance after all elapsed ticks.
    WalkingStance Stance = WalkingStance::Standing;
    /// Outcome of the stance request, if one was resolved.
    StanceResult StanceChange = StanceResult::None;
    /// Outcome of the assisted step request, if one was resolved.
    AssistedStepResult AssistedStep = AssistedStepResult::None;
    /// Outcome of the jump press, if one was resolved. A game can start takeoff animation or audio on TookOff.
    JumpResult Jump = JumpResult::None;
    /// Whether the accepted pose ended its most recent fixed tick on walkable support.
    bool IsGrounded = false;
};

/// Collision and fixed-step locomotion for one first- or third-person player. Owns cooked static meshes.
/// Call from one simulation thread. The caller owns look orientation, cameras, input capture, tuning values and game
/// consequences. A third-person game places its character at FeetWorld and frames it with its own camera.
class WalkingController final
{
public:
    /// Result of cooking geometry or placing a spawn.
    enum class StartStatus : foundation::uint8
    {
        Ready,               ///< Cooking or placement succeeded.
        NoGeometry,          ///< No usable collider triangles are available.
        GeometryUnavailable, ///< Invalid geometry or insufficient storage.
        /// The Static Collider surfaces hold more than physics::collision::MAX_TRIANGLE_MESH_TRIANGLES triangles.
        GeometryTooLarge,
        /// A Static Collider triangle lies beyond physics::collision::MAX_COORDINATE_METERS from the World origin.
        GeometryOutOfRange,
        SpawnObstructed, ///< The eye is nonfinite or the standing box overlaps geometry.
        /// The spawn's collision box centre lies beyond physics::collision::MAX_COORDINATE_METERS.
        SpawnOutOfRange,
        InvalidDimensions,   ///< Dimensions are nonfinite, outside the collision limits, or violate stance constraints.
        InvalidJumpSettings, ///< Jump settings are nonfinite or outside their documented ranges.
        BodyObstructed,      ///< Replacement geometry of ReplaceGroups would overlap the placed body.
    };

    /// Compute the upright collision box in world metres for an eye position and valid dimensions.
    [[nodiscard]] static foundation::math::Aabb3
    ComputeBodyBounds(foundation::math::Vector3d eyeWorld, const WalkingBodyDimensions& dimensions = {}) noexcept;

    /// Cook the instances and start standing at the eye position in world metres. Failure preserves the current walk.
    /// The caller keeps instance views and their referenced storage alive for this call.
    [[nodiscard]] StartStatus Start(foundation::BorrowedView<const StaticColliderInstance> instances,
                                    foundation::math::Vector3d eyeWorld,
                                    const WalkingDimensions& dimensions = {},
                                    const WalkingJumpSettings& jump = {}) noexcept;
    /// Replace static geometry during a walk, preserving motion. Reject edits enclosing the body or recovery
    /// spawn without changing the active revision. Removing the last surface allows free fall. No moving groups.
    [[nodiscard]] StartStatus
    ReplaceStaticGeometry(foundation::BorrowedView<const StaticColliderInstance> instances) noexcept;

    /// Prepare an edit while retaining the current colliders for queries. Failure also preserves any earlier
    /// candidate. Hold the pose fixed until PublishStaticGeometry, another successful stage or Reset.
    [[nodiscard]] StartStatus
    StageStaticGeometry(foundation::BorrowedView<const StaticColliderInstance> instances) noexcept;
    /// Adopt the last successfully staged surfaces when their matching scene is drawable. No effect without a stage.
    void PublishStaticGeometry() noexcept;

    /// Cook the instances and validate the dimensions and jump settings. On Ready, call Place to activate the new
    /// walk. Failure preserves the current walk. The caller keeps borrowed storage alive for this call.
    [[nodiscard]] StartStatus Cook(foundation::BorrowedView<const StaticColliderInstance> instances,
                                   const WalkingDimensions& dimensions = {},
                                   const WalkingJumpSettings& jump = {}) noexcept;
    /// Restart at a standing eye position in world metres and clear pending input. Requires a successful cook.
    /// Failure preserves the accepted pose, dimensions and input.
    [[nodiscard]] StartStatus Place(foundation::math::Vector3d eyeWorld) noexcept;
    /// Find the walkable floor the active player lands on when falling straight down from its current position.
    /// @param outDropMetres Receives the fall height in metres, stopping clear of the floor. Unchanged on false.
    /// @return False if the player is unplaced, nothing is below, or the first surface is too steep to stand on.
    [[nodiscard]] bool FindFloorBelow(foundation::float64& outDropMetres) const noexcept;
    /// Test the open segment between the active eye and a point in world metres against cooked static surfaces.
    /// Returns false for an unplaced player or an invalid query. The endpoint may lie on a surface.
    [[nodiscard]] bool HasLineOfSight(foundation::math::Vector3d targetWorld) const noexcept;
    /// Take a collider group out of collision, or put it back, without cooking again. Pose, velocity and pending
    /// input continue, so a door can open while the player moves. Every group starts enabled after Start or Cook, and
    /// a later Place keeps the current choice.
    /// @param group Nonzero StaticColliderInstance::Group of the cooked instances.
    /// @param isEnabled False removes the group from walking and line-of-sight queries. True puts it back.
    /// @return False, with collision unchanged, for an unknown group or when a surface of the group would overlap the
    /// placed body.
    [[nodiscard]] bool SetGroupEnabled(foundation::uint32 group, bool isEnabled) noexcept;
    /// Test whether moving a collider group to a rigid pose leaves the placed body unobstructed.
    /// @param group Nonzero StaticColliderInstance::Group of the cooked instances.
    /// @param pose Rigid placement from the group's cooked rest-world space into posed world space.
    /// @return False for an unknown group, invalid pose, or when the posed group would overlap the placed body.
    [[nodiscard]] bool CanSetGroupPose(foundation::uint32 group, const ColliderGroupPose& pose) const noexcept;
    /// Move a collider group to a rigid pose without cooking again. Pose, velocity and pending input continue, so an
    /// animated door's collision follows its accepted render pose. Every group starts at the identity pose after Start
    /// or Cook, and a later Place keeps the current pose.
    /// @param group Nonzero StaticColliderInstance::Group of the cooked instances.
    /// @param pose Rigid placement from the group's cooked rest-world space into posed world space.
    /// @return False, with collision unchanged, for an unknown group, invalid pose, or when the posed group would
    /// overlap the placed body.
    [[nodiscard]] bool SetGroupPose(foundation::uint32 group, const ColliderGroupPose& pose) noexcept;
    /// Replace the geometry of several collider groups at once, for example the chunks of an edited voxel grid.
    ///
    /// Every listed group receives the instances that name it; a listed group without instances loses its geometry.
    /// Unknown groups are added, also after every group has lost its geometry. Other groups, group poses, enabled
    /// states, the body's pose, velocity and pending input stay. The height below which a fall returns to the spawn
    /// never rises, so removing low geometry lets the body fall instead of moving it.
    /// @param groups Nonzero groups to replace, each listed once.
    /// @param instances Geometry of those groups, borrowed for this call.
    /// @return Ready; BodyObstructed when a new surface would overlap the placed body; NoGeometry before a successful
    /// cook; or GeometryUnavailable, GeometryTooLarge or GeometryOutOfRange as for Cook, with GeometryUnavailable also
    /// for a zero group or an instance of a group that is not listed. Collision is unchanged on failure.
    [[nodiscard]] StartStatus ReplaceGroups(foundation::BorrowedView<const foundation::uint32> groups,
                                            foundation::BorrowedView<const StaticColliderInstance> instances) noexcept;
    /// Report the placed body's collision box.
    /// @param outCenterWorld Receives the box centre in world metres. Unchanged on false.
    /// @param outHalfExtentsMetres Receives half the box size along each world axis. Unchanged on false.
    /// @return False if the player is unplaced.
    [[nodiscard]] bool GetBodyBox(foundation::math::Vector3d& outCenterWorld,
                                  foundation::math::Vector3d& outHalfExtentsMetres) const noexcept;
    /// Discard cooked collision, pose and pending input. Start again or Cook and Place to resume.
    void Reset() noexcept;
    /// Preview the assisted step from the accepted pose with the supplied current game eligibility.
    /// Ready means the current shape fits. Leaves pose and input intact and publishes no command or result event.
    [[nodiscard]] AssistedStepResult PreviewAssistedStep(const AssistedStepContext& context) const noexcept;
    /// Advance by a bounded interval in seconds using the default walking controls.
    /// Horizontal velocity is in metres per second. Returns the accepted eye position in world metres.
    [[nodiscard]] foundation::math::Vector3d
    Advance(foundation::math::Vector3d velocityWorld, foundation::float64 deltaSeconds, bool shouldJump) noexcept;
    /// Advance by up to 0.1 seconds at 120 Hz. Positive, finite samples buffer actions through partial ticks.
    /// A jump press resolves on the next movement tick, from support or within the ledge grace interval, and is
    /// discarded otherwise. One assisted press is buffered. Releasing rearms it, and repeating a held press never
    /// reapplies it. At the action tick the game must still offer the same landing point. Current eligibility and
    /// collision are checked. A stance request resolves before an assisted step on the same tick. Action ticks leave
    /// ordinary walking and jumps to later ticks. A rejected action preserves the pose at the point of the check.
    /// Results are returned once, in the call that consumes each request. Invalid samples leave state intact.
    [[nodiscard]] WalkingUpdate Advance(const WalkingInput& input, foundation::float64 deltaSeconds) noexcept;

private:
    /// @cond INTERNAL
    struct Hit final
    {
        foundation::math::Vector3d NormalWorld;
        foundation::float64 Fraction = 1;
        bool HasContact = false;
        bool IsPenetrating = false;
        bool IsWalkable = false;
    };

    /// World-space triangles of the permanent geometry or of one collider group.
    struct ColliderSet final
    {
        /// Triangles whose face can support the player (floors, treads, slopes up to 45 degrees). Uncooked for none.
        physics::collision::TriangleMesh Support;
        /// Every other admitted triangle (walls, risers, steep slopes). Uncooked for none.
        physics::collision::TriangleMesh Obstacle;
        ColliderGroupPose Pose{};
        foundation::math::Quaternion InverseRotation = foundation::math::QuaternionIdentity();
        foundation::uint32 Group = 0;
        foundation::uint32 VoxelGrid = 0;
        bool IsEnabled = true;
        bool HasNonIdentityPose = false;
        bool HasRotation = false;
    };

    /// @endcond

    [[nodiscard]] StartStatus build(foundation::BorrowedView<const StaticColliderInstance> instances) noexcept;
    [[nodiscard]] static StartStatus cookSet(foundation::BorrowedView<const StaticColliderInstance> instances,
                                             ColliderSet& inoutSet) noexcept;
    [[nodiscard]] const ColliderSet* findGroupOrNull(foundation::uint32 group) const noexcept;
    void refreshLowestWorldY() noexcept;
    [[nodiscard]] bool isInsideVoxelGrid(foundation::math::Vector3d centerWorld) const noexcept;
    [[nodiscard]] bool hasGeometry() const noexcept;
    [[nodiscard]] static Hit chooseNearest(const Hit& first, const Hit& second) noexcept;
    [[nodiscard]] static Hit castMesh(const physics::collision::TriangleMesh& mesh,
                                      foundation::math::Vector3d centerWorld,
                                      foundation::math::Vector3d movementWorld,
                                      foundation::math::Vector3d halfExtentMetres,
                                      bool isSupportMesh) noexcept;
    [[nodiscard]] static Hit castRotatedMesh(const physics::collision::TriangleMesh& mesh,
                                             const ColliderSet& set,
                                             foundation::math::Vector3d centerGroup,
                                             foundation::math::Vector3d movementGroup,
                                             foundation::math::Vector3d halfExtentMetres) noexcept;
    static void castSet(const ColliderSet& set,
                        foundation::math::Vector3d centerWorld,
                        foundation::math::Vector3d movementWorld,
                        foundation::math::Vector3d halfExtentMetres,
                        Hit& inoutSupport,
                        Hit& inoutObstacle) noexcept;
    [[nodiscard]] Hit cast(foundation::math::Vector3d centerWorld,
                           foundation::math::Vector3d movementWorld) const noexcept;
    [[nodiscard]] Hit castBody(foundation::math::Vector3d centerWorld,
                               foundation::math::Vector3d movementWorld,
                               foundation::math::Vector3d halfExtentMetres) const noexcept;
    [[nodiscard]] const WalkingBodyDimensions& getBodyDimensions() const noexcept;
    [[nodiscard]] StanceResult applyStance(StanceRequest request) noexcept;
    [[nodiscard]] AssistedStepResult applyAssistedStep(const AssistedStepContext& context) noexcept;
    [[nodiscard]] AssistedStepResult findAssistedLanding(const AssistedStepContext& context,
                                                         foundation::math::Vector3d& outCenterWorld) const noexcept;
    [[nodiscard]] bool tryStep(foundation::math::Vector3d movementWorld,
                               foundation::math::Vector3d& outCenterWorld) const noexcept;
    void walk(foundation::math::Vector3d movementWorld) noexcept;
    [[nodiscard]] JumpResult tick(foundation::math::Vector3d velocityWorld, bool shouldJump) noexcept;

    /// The permanent geometry, then one set per collider group.
    foundation::Array<ColliderSet> mColliders;
    foundation::Array<ColliderSet> mStagedColliders;
    foundation::math::Vector3d mSpawnCenterWorld{};
    foundation::math::Vector3d mCenterWorld{};
    /// Lowest collider point; falling this far below it returns the player to the spawn.
    foundation::float64 mLowestWorldY = 0;
    foundation::float64 mVerticalSpeed = 0;
    foundation::float64 mPendingTicks = 0;
    WalkingDimensions mDimensions{};
    WalkingJumpSettings mJump{};
    /// LedgeGraceSeconds as whole fixed ticks.
    foundation::uint32 mLedgeGraceTicks = 0;
    /// Ticks ended without walkable support since the body last ended one on it, while grace remains.
    foundation::uint32 mUnsupportedTicks = 0;
    WalkingStance mStance = WalkingStance::Standing;
    StanceRequest mLastStanceRequest = StanceRequest::None;
    StanceRequest mPendingStanceRequest = StanceRequest::None;
    foundation::math::Vector3d mPendingLandingFeetWorld{};
    bool mHasPendingLanding = false;
    bool mHasPendingAssistedStep = false;
    bool mWasAssistedStepHeld = false;
    bool mIsPlaced = false;
    bool mIsGrounded = false;
    /// Whether a press may still take off within the ledge grace interval.
    bool mHasLedgeGrace = false;
    bool mShouldJump = false;
    bool mWasJumpHeld = false;
};
} // namespace ludus::gameplay::traversal
