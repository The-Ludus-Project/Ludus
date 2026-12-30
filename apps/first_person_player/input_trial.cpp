#include "input_trial.h"
#include "player_scene.h"
#include "player_world.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>

#include <span>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_TRIAL, "InputTrial");
constexpr usize RATE = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr uint64 PERIOD = time::NANOSECONDS_PER_SECOND / RATE;
constexpr usize WARMUP = RATE / 2;
constexpr usize MAX_DELAY = RATE / 2;
constexpr usize MAX_ROWS = RATE * 30;
constexpr usize WALK_START = RATE;
constexpr usize WALK_END = WALK_START + RATE;
constexpr float32 TURN_UNITS = 100;
constexpr usize CONTROLLER_TICKS = RATE * 3;

// A deterministic feedback probe. It sees only the last presented pose, never the queue or delay setting.
TrialInput ComputeControllerInput(float32 yaw, float64 positionWorldZ, bool shouldWalk) noexcept
{
    constexpr float32 MAX_LOOK_UNITS = 40;
    constexpr float32 CORRECTION_DIVISOR = 3;
    constexpr float32 AIM_DEADBAND_RADIANS = 0.005F;
    constexpr float32 WALK_TOLERANCE_RADIANS = 0.05F;
    constexpr float64 STRIPE_NEAR_EDGE_METRES = 3.9;
    TrialInput sample{};
    if (math::Abs(yaw) > AIM_DEADBAND_RADIANS)
    {
        const float32 units = yaw / (CORRECTION_DIVISOR * LOOK_SETTINGS.PointerRadiansPerUnit);
        sample.Look.Horizontal = math::Clamp(units, -MAX_LOOK_UNITS, MAX_LOOK_UNITS);
    }
    if (shouldWalk == true && math::Abs(yaw) <= WALK_TOLERANCE_RADIANS && -positionWorldZ < STRIPE_NEAR_EDGE_METRES)
    {
        sample.Forward = 1;
    }
    return sample;
}

// Thanks to Lin et al., "Improving Accuracy of Automated GUI Testing for Embedded Systems",
// IEEE Software 31(1), pp. 39-45, and Gomez et al., RERAN (doi:10.1109/ICSE.2013.6606553).
// Schedule locally at the sampled game-input boundary. Never coalesce late events or the release.
struct TurnEvent final
{
    uint64 Offset;
    float32 Horizontal;
};
constexpr usize EVENT_COUNT = 3;
constexpr StaticArray<TurnEvent, EVENT_COUNT> TURN{{
    {time::Milliseconds(250).Nanoseconds, TURN_UNITS},
    {time::Milliseconds(450).Nanoseconds, TURN_UNITS},
    {time::Milliseconds(650).Nanoseconds, 0},
}};
} // namespace

bool InputTrial::Configure(std::string_view mode,
                           std::string_view delayTicks,
                           std::string_view location,
                           std::string_view directory) noexcept
{
    uint64 delay = 0;
    if ((mode != "script" && mode != "walk" && mode != "turn" && mode != "route" && mode != "agent-aim" &&
         mode != "agent-route") ||
        (location != "upper" && location != "lower") ||
        ParseUint64(delayTicks.data(), delayTicks.size(), delay) != NumberParseStatus::Success || delay > MAX_DELAY ||
        mPacer.Configure({ .Interval = {PERIOD}, .MaximumLateness = {} }) != platform::PacingStatus::Ok ||
        mRows.TryResize(MAX_ROWS) == false || mOutput.Open(directory).Succeeded() == false)
    {
        return false;
    }
    mMode = mode;
    mDelay = static_cast<usize>(delay);
    mIsLower = location == "lower";
    return true;
}

bool InputTrial::Pace() noexcept
{
    // Re-anchor on lateness. Catching up would shorten the next queued sample's delay.
    const platform::PaceResult pacing = mPacer.Pace(platform::GetSystemPacingClock());
    if (pacing.Outcome != platform::PaceOutcome::Baseline && pacing.Outcome != platform::PaceOutcome::Waited &&
        pacing.Outcome != platform::PaceOutcome::Late && pacing.Outcome != platform::PaceOutcome::Rescheduled)
    {
        return false;
    }
    mRows[mCount].Target = pacing.Target.Nanoseconds;
    mRows[mCount].Wake = pacing.Wake.Nanoseconds;
    return true;
}

TrialInput InputTrial::Sample(TrialInput input, uint64 tick) noexcept
{
    SampleRow& row = mRows[mCount];
    row.Tick = tick;
    if (mCount == WARMUP)
    {
        mStart = time::NowTicks();
        LUDUS_LOG_TEXT(LOG_TRIAL, Info, "Trial sequence started.");
        static_cast<void>(logging::LogSystem::Flush());
    }
    row.Received = time::NowTicks();
    if (mStart != 0 && usesController() == true)
    {
        if (row.Received - mStart >= TURN[0].Offset && mCount < WARMUP + CONTROLLER_TICKS)
        {
            const SampleRow& previous = mRows[mCount - 1];
            row.Input = ComputeControllerInput(previous.Yaw, previous.EyeWorld.Z, mMode == "agent-route");
        }
    }
    else if (mStart != 0 && IsScripted() == true)
    {
        if (mNextEvent < EVENT_COUNT && row.Received - mStart >= TURN[mNextEvent].Offset)
        {
            row.Intended = mStart + TURN[mNextEvent].Offset;
            row.Input.Look.Horizontal = TURN[mNextEvent].Horizontal;
            ++mNextEvent;
        }
        if (mMode == "walk" && mCount >= WARMUP + WALK_START && mCount < WARMUP + WALK_END)
        {
            row.Input.Forward = 1;
        }
    }
    else if (mStart != 0)
    {
        row.Input = mMode == "turn" ? TrialInput{ .Look = input.Look } : input;
    }
    row.Consumed = time::NowTicks();
    return mCount < mDelay ? TrialInput{} : mRows[mCount - mDelay].Input;
}

bool InputTrial::RecordPose(math::Vector3d eyeWorld, float32 yaw, float32 pitch, math::Vector3 velocityWorld) noexcept
{
    SampleRow& row = mRows[mCount];
    row.Pose = time::NowTicks();
    row.EyeWorld = eyeWorld;
    row.VelocityWorld = velocityWorld;
    row.Yaw = yaw;
    row.Pitch = pitch;
    if (mStart == 0 || mMarkerFrame != 0)
    {
        return false;
    }
    const SampleRow& previous = mRows[mCount - 1];
    const TrialInput& applied = mRows[mCount - mDelay].Input;
    if ((applied.Look.Horizontal != 0 && yaw != previous.Yaw) ||
        (applied.Look.Vertical != 0 && pitch != previous.Pitch) ||
        ((applied.Forward != 0 || applied.Right != 0) &&
         (eyeWorld.X != previous.EyeWorld.X || eyeWorld.Z != previous.EyeWorld.Z)))
    {
        mMarkerFrame = mCount + 1;
        return true;
    }
    return false;
}

bool InputTrial::FinishFrame(uint64 returned) noexcept
{
    mRows[mCount].Returned = returned;
    ++mCount;
    const usize scriptLength =
        usesController() == true ? CONTROLLER_TICKS : (mMode == "walk" ? WALK_END + RATE / 2 : RATE);
    return mCount == MAX_ROWS || (IsScripted() == true && mCount >= WARMUP + scriptLength + MAX_DELAY);
}

bool InputTrial::Publish(uint32 width, uint32 height) noexcept
{
    constexpr usize ROW_BYTES = 640;
    Array<uint8> bytes;
    if (mCount == 0 || bytes.TryResize((mCount + 1) * ROW_BYTES) == false)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    const auto integer = [&](std::string_view name, uint64 value) {
        writer.String(name);
        writer.Raw(":");
        writer.Integer(value);
        writer.Raw(",");
    };
    const auto number = [&](std::string_view name, float64 value) {
        writer.String(name);
        writer.Raw(":");
        writer.Number(value);
        writer.Raw(",");
    };
    writer.Raw(R"({"mode":)");
    writer.String(mMode);
    writer.Raw(R"(,"location":)");
    writer.String(mIsLower == true ? "lower" : "upper");
    writer.Raw(",");
    integer("width", width);
    integer("height", height);
    integer("rate", RATE);
    integer("start_ns", mStart);
    integer("delay_ticks", mDelay);
    integer("marker_frame", mMarkerFrame);
    writer.Raw(R"("frames":[)");
    for (usize i = 0; i < mCount; ++i)
    {
        const SampleRow& row = mRows[i];
        writer.Raw(i == 0 ? "{" : ",{");
        integer("frame", i + 1);
        integer("input", i < mDelay ? 0 : i + 1 - mDelay);
        integer("tick", row.Tick);
        integer("target_ns", row.Target);
        integer("wake_ns", row.Wake);
        integer("intended_ns", row.Intended);
        integer("received_ns", row.Received);
        integer("consumed_ns", row.Consumed);
        integer("pose_ns", row.Pose);
        integer("present_return_ns", row.Returned);
        number("dx", static_cast<float64>(row.Input.Look.Horizontal));
        number("dy", static_cast<float64>(row.Input.Look.Vertical));
        number("forward", static_cast<float64>(row.Input.Forward));
        number("right", static_cast<float64>(row.Input.Right));
        number("vx", static_cast<float64>(row.VelocityWorld.X));
        number("vz", static_cast<float64>(row.VelocityWorld.Z));
        number("x", row.EyeWorld.X);
        number("z", row.EyeWorld.Z);
        number("pitch", static_cast<float64>(row.Pitch));
        writer.Raw(R"("yaw":)");
        writer.Number(static_cast<float64>(row.Yaw));
        writer.Raw("}");
    }
    writer.Raw("]}");
    std::span<const uint8> output;
    const filesystem::WriteOptions options
    {
        .MaxBytes = bytes.GetSize(),
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Condition = filesystem::WriteCondition::Missing,
        .Expected = {},
    };
    return writer.Finish(output) == parsing::ParseStatus::Ok &&
           mOutput.Publish("frames.json", output, options).Published == true;
}
} // namespace ludus::first_person
