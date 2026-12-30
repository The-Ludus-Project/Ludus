#pragma once

#include "animation_edit.h"
#include "character_assets.h"

#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/pose_plan.hpp>

namespace ludus::character_demo
{
/// Fixed simulation rate; see docs/architecture/frame-update.md.
inline constexpr uint32 TICK_RATE_HERTZ = 60;
inline constexpr float64 TICK_SECONDS = 1.0 / TICK_RATE_HERTZ;
inline constexpr usize FOOT_COUNT = 2;

/// The held tool in its own space: Z points forward, the main grip is the origin. All in metres.
inline constexpr float32 TOOL_FORE_GRIP_METRES = 0.23F;

/// Copied player intent for one simulation tick.
struct CharacterInput final
{
    float32 Turn = 0;        ///< Left positive, in [-1,1].
    bool IsMoving = false;   ///< Walk, or run with ShouldRun.
    bool ShouldRun = false;  ///< Ignored while aiming.
    bool ShouldAim = false;  ///< Raise the tool with both hands.
    bool ShouldFire = false; ///< One recoiling pulse per cooldown, once the aim blend is complete.
};
/// Authored pose-plan leaves.
enum class CharacterState : uint8
{
    IdleCarry,
    WalkCarry,
    RunCarry,
    RunLateCarry,
    IdleAim,
    WalkAim,
    Count,
};
inline constexpr usize STATE_COUNT = static_cast<usize>(CharacterState::Count);

/// One foot after the contact solve.
struct FootReport final
{
    animation::ContactPhase Phase = animation::ContactPhase::Free;
    animation::SolveResult Result = animation::SolveResult::Reached; ///< Whether the leg could hold the anchor.
    float32 Support = 0;                                             ///< Ramp fraction of the correction in [0,1].
    /// Distance between the planted sole and its captured anchor in metres; zero unless Planted.
    float32 AnchorError = 0;
    /// Horizontal distance the uncorrected clip carries the sole from the same anchor, in metres; zero unless Planted.
    float32 AuthoredSlip = 0;
};
/// What one accepted tick did, for the game, tests and the capture log.
struct CharacterReport final
{
    uint64 Tick = 0;
    uint64 LastSkippedTick = 0; ///< Previous presentations older than this tick have no motion history.
    CharacterState State = CharacterState::IdleCarry;
    float32 StateWeight = 1;       ///< End-of-tick blend fraction of State.
    float32 Speed = 0;             ///< Metres per second along the heading.
    float32 Recoil = 0;            ///< Spring displacement, about one at the peak of a pulse.
    float32 SupportHandError = 0;  ///< Left grip to the tool's fore grip, in metres.
    float32 SupportHandBefore = 0; ///< The same distance before the hand constraint, in metres.
    foundation::StaticArray<FootReport, FOOT_COUNT> Feet{};
};

/// The playable character's simulation: gait and upper-body plan, motor, recoil, foot contacts and two-handed grip.
///
/// Call TryTick once per fixed tick in the Player pose step of the simulation phase, after the game accepted its input
/// and before presentation reads the published pose. It makes no renderer or RHI call.
/// @note One owner thread. No allocation after TryPrepare.
class CharacterMotion final
{
public:
    /// Take the cooked assets and compile the plan and both constraint programs.
    /// @return False after logging the rejected record. The instance is then unusable.
    [[nodiscard]] bool TryPrepare(CharacterAssets&& other) noexcept;
    /// Advance one TICK_SECONDS step and publish its pose.
    /// @return False after logging the failure; the last published pose stays readable and the caller stops ticking.
    /// Defer palettes when visibility depends on this tick's motor output. All constraints still run.
    [[nodiscard]] bool TryTick(const CharacterInput& input, bool shouldPresent = true) noexcept;
    /// Build all mesh palettes for the current tick after a deferred tick.
    [[nodiscard]] bool TryPresent() noexcept;
    /// Borrow the current gameplay plan trace until the next tick.
    [[nodiscard]] animation::PoseTrace GetTrace() const noexcept;

    /// Start a looping editor take on a prepared motion. Sample exact times with TrySeekEdit.
    [[nodiscard]] bool TryPlayEdit(const AnimationEdit& edit) noexcept;
    [[nodiscard]] bool TrySeekEdit(float64 seconds, EditSample& outSample, bool shouldPresent = true) noexcept;

    /// The cooked rig, valid for the lifetime of this instance.
    [[nodiscard]] const content::procedural::HumanRig& GetRig() const noexcept;
    /// Bind-mesh to posed-mesh palette of a mesh level at the last tick, empty while deferred. Valid until the next
    /// TryTick.
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Affine3> GetPalette(usize level) const noexcept;
    /// Component pose of the last tick, in skeleton joint order. Valid until the next TryTick.
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Affine3> GetJoints() const noexcept;
    /// Character component space to world.
    [[nodiscard]] const foundation::math::Affine3& GetMeshToWorld() const noexcept;
    /// Tool space to world, carried by the right hand.
    [[nodiscard]] const foundation::math::Affine3& GetToolToWorld() const noexcept;
    /// Heading about +Y in radians, zero facing +Z.
    [[nodiscard]] float32 GetHeading() const noexcept;
    /// What the last accepted tick did.
    [[nodiscard]] const CharacterReport& GetReport() const noexcept;

private:
    struct Foot final
    {
        foundation::StaticArray<uint32, animation::MAX_MODIFIER_SLOTS> Joints{}; ///< Hip, knee, ankle.
        uint32 SoleJoint = 0;
        uint64 SoleSocketId = 0;
        foundation::math::Vector3 SoleLocal{}; ///< Sole point in SoleJoint's space.
        foundation::math::Vector3 AuthoredWorld{};
    };
    [[nodiscard]] bool preparePlan() noexcept;
    [[nodiscard]] bool prepareConstraints() noexcept;
    [[nodiscard]] bool prepareTool() noexcept;
    [[nodiscard]] uint32 findJoint(uint64 jointId) const noexcept;
    [[nodiscard]] bool selectTarget(const CharacterInput& input, CharacterState& outTarget) const noexcept;
    [[nodiscard]] float64 getGaitTime(CharacterState state) const noexcept;
    [[nodiscard]] float32 getGaitSpeed(CharacterState state) const noexcept;
    void advanceMotor(const CharacterInput& input) noexcept;
    [[nodiscard]] bool solveBody(bool shouldPulse) noexcept;
    [[nodiscard]] bool solveSupportHand() noexcept;
    [[nodiscard]] bool publish() noexcept;
    void beginPresentation() noexcept;
    [[nodiscard]] foundation::math::Vector3 getSoleWorld(const Foot& foot,
                                                         const animation::ComponentPose& pose) const noexcept;
    [[nodiscard]] animation::RootTransform getJointFrame(const animation::LocalPose& pose, uint32 joint) const noexcept;

    EditSampler mSampler;
    bool mHasPalette = false;
    bool mIsEditing = false;
    bool mHasProp = false;
    uint64 mEditTick = 0;
    CharacterAssets mAssets;
    animation::PosePlan mPlan;
    animation::ModifierPipeline mBody;
    animation::ModifierPipeline mSupport;
    animation::ComponentPose mAuthored;
    animation::ComponentPose mPosed;
    foundation::StaticArray<foundation::Array<foundation::math::Affine3>, content::procedural::MAX_HUMAN_LEVELS>
        mPalettes;
    foundation::StaticArray<Foot, FOOT_COUNT> mFeet{};
    foundation::StaticArray<uint32, animation::MAX_MODIFIER_SLOTS> mSupportArm{}; ///< Left shoulder, elbow, wrist.
    uint32 mSupportHand = 0;
    uint32 mMainHand = 0;
    foundation::math::Vector3 mSupportGrip{};  ///< Left grip in the left hand's space.
    animation::RootTransform mToolInHand{};    ///< Tool frame in the right hand's space.
    animation::RootTransform mSupportInTool{}; ///< Left wrist frame in tool space.
    animation::RootTransform mActor{};
    float32 mHeading = 0;
    float32 mFadeSpeed = 0; ///< Speed when the current state was entered.
    uint32 mCooldownTicks = 0;
    foundation::math::Affine3 mMeshToWorld{};
    foundation::math::Affine3 mToolToWorld{};
    CharacterReport mReport;
};
} // namespace ludus::character_demo
