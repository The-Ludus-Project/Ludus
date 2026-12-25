#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/input/relative_pointer_motion.h>

#include <string_view>

namespace ludus::first_person
{
/// How a walk along an authored plan ended.
enum class WalkOutcome : foundation::uint8
{
    Walking,  ///< Steps remain.
    Reached,  ///< Every step finished.
    Stalled,  ///< Average displacement stayed far below the requested speed.
    Missed,   ///< A fixed input timeline ended away from its destination.
    TimedOut, ///< One step used its whole time limit while the body kept moving.
};

/// The pose the player last presented. The walk reads nothing else about the World.
struct WalkPose final
{
    foundation::math::Vector3d EyeWorld;
    foundation::float32 Yaw = 0;
    foundation::float32 SpeedMetresPerSecond = 0; ///< Speed that a held movement key requests.
};

/// Player controls to apply to one simulation tick, before the player samples its input.
struct WalkControls final
{
    input::RelativePointerMotion Look;
    bool IsForwardDown = false;
    bool IsJumpDown = false;
    bool IsInteractDown = false;
};

/// Walks the player to authored destinations through its ordinary look, movement, jump and interact controls. It
/// steers from the last presented pose, so it follows a moved obstacle without a new recording, and it reports a
/// blocked route as a typed stall. Call from the player thread. See docs/architecture/playable-world-workflow.md.
class WalkTrial final
{
public:
    /// Read a plan file and claim an existing empty directory for the result. Failure leaves the trial disabled.
    [[nodiscard]] bool Open(std::string_view planPath, std::string_view directory) noexcept;
    /// Replace the plan. Failure preserves the previous one.
    [[nodiscard]] bool ReadPlan(std::string_view json) noexcept;
    [[nodiscard]] LUDUS_INLINE bool IsEnabled() const noexcept
    {
        return mOutput.IsOpen();
    }
    /// Advance by one tick. Released controls accompany every outcome other than Walking.
    [[nodiscard]] WalkControls Sample(const WalkPose& pose) noexcept;
    [[nodiscard]] LUDUS_INLINE WalkOutcome GetOutcome() const noexcept
    {
        return mOutcome;
    }
    /// One-based step in progress, or the last step after the walk ended.
    [[nodiscard]] foundation::usize GetStep() const noexcept;
    [[nodiscard]] LUDUS_INLINE foundation::usize GetStepCount() const noexcept
    {
        return mSteps.GetSize();
    }
    /// Write the outcome, final eye position and sampled path to walk.json in the opened directory. Each path row is
    /// the tick, the eye position in metres and the yaw in radians. The first row is the starting pose.
    [[nodiscard]] bool Publish(foundation::math::Vector3d eyeWorld) noexcept;
    /// Write another record of the walk beside walk.json. An existing file is an error.
    [[nodiscard]] bool PublishRecord(std::string_view name,
                                     foundation::BorrowedView<const foundation::uint8> bytes) noexcept;

private:
    static constexpr foundation::usize MAX_TIMELINE_JUMPS = 8;
    static constexpr foundation::usize STALL_WINDOW_TICKS = 90;

    enum class StepKind : foundation::uint8
    {
        WalkTo,
        Interact,
        Timeline,
    };

    struct Step final
    {
        StepKind Kind = StepKind::WalkTo;
        foundation::float64 DestinationX = 0;
        foundation::float64 DestinationZ = 0;
        foundation::float64 WithinMetres = 0;
        foundation::usize Presses = 0;
        foundation::usize ForwardTicks = 0;
        foundation::StaticArray<foundation::usize, MAX_TIMELINE_JUMPS> JumpTicks{};
        foundation::usize JumpCount = 0;
    };

    struct PathSample final
    {
        foundation::usize Tick = 0;
        foundation::math::Vector3d EyeWorld;
        foundation::float32 Yaw = 0;
    };

    [[nodiscard]] static bool readStep(const void* jsonNode, Step& outStep) noexcept;
    [[nodiscard]] WalkControls steer(const Step& step, const WalkPose& pose) noexcept;
    [[nodiscard]] WalkControls replayTimeline(const Step& step, const WalkPose& pose) noexcept;
    [[nodiscard]] WalkControls pressInteract(const Step& step) noexcept;
    /// Mean planar speed over the last ticks with forward held, in metres per second.
    [[nodiscard]] foundation::float64 computeAverageSpeed(foundation::math::Vector3d eyeWorld,
                                                          foundation::usize ticks) const noexcept;
    void finishStep() noexcept;

    foundation::filesystem::WriteDirectory mOutput;
    foundation::Array<Step> mSteps;
    foundation::Array<PathSample> mPath;
    foundation::StaticArray<foundation::math::Vector3d, STALL_WINDOW_TICKS> mRecentEyesWorld{};
    WalkOutcome mOutcome = WalkOutcome::Walking;
    foundation::usize mStep = 0;
    foundation::usize mStepTick = 0;
    foundation::usize mTick = 0;
    foundation::usize mForwardTicks = 0;
    foundation::usize mTicksSinceJump = 0;
};
} // namespace ludus::first_person
