#include "walk_trial.h"
#include "player_file.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/voxel_format/limits.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/camera/control.hpp>

#include <span>

namespace ludus::first_person
{
using namespace foundation;
using parsing::JsonValue;
namespace
{
constexpr usize TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr usize MAX_PLAN_BYTES = usize{16} * 1024;
constexpr usize MAX_STEPS = 128;
constexpr usize STEP_LIMIT_TICKS = TICKS_PER_SECOND * 30;
constexpr float64 MAX_COORDINATE_METRES = 10'000;
constexpr float64 MIN_ARRIVAL_METRES = 0.1;
constexpr float64 MAX_ARRIVAL_METRES = 5;
constexpr usize PATH_INTERVAL_TICKS = TICKS_PER_SECOND / 4;

bool ReadCount(JsonValue value, usize maximum, usize& outCount) noexcept
{
    uint64 count = 0;
    if (value.Integer(count) == false || count == 0 || count > maximum)
    {
        return false;
    }
    outCount = static_cast<usize>(count);
    return true;
}

float64 ComputePlanarDistance(math::Vector3d a, math::Vector3d b) noexcept
{
    return math::Length(math::Vector3d{a.X - b.X, 0, a.Z - b.Z});
}

bool ReadVector(JsonValue value, float64 maximum, math::Vector3d& outVector) noexcept
{
    constexpr usize AXES = 3;
    if (value.Array() == false || value.Count() != AXES || value.At(0).Number(outVector.X) == false ||
        value.At(1).Number(outVector.Y) == false || value.At(2).Number(outVector.Z) == false)
    {
        return false;
    }
    return math::Abs(outVector.X) <= maximum && math::Abs(outVector.Y) <= maximum && math::Abs(outVector.Z) <= maximum;
}

bool ReadCell(JsonValue value, content::voxel::VoxelCellCoordinate& outCell) noexcept
{
    constexpr usize AXES = 3;
    uint64 coordinates[AXES]{};
    if (value.Array() == false || value.Count() != AXES)
    {
        return false;
    }
    for (usize axis = 0; axis < AXES; ++axis)
    {
        if (value.At(axis).Integer(coordinates[axis]) == false ||
            coordinates[axis] >= content::voxel_format::MAX_GRID_EDGE_CELLS)
        {
            return false;
        }
    }
    outCell =
    {
        .X = static_cast<uint32>(coordinates[0]),
        .Y = static_cast<uint32>(coordinates[1]),
        .Z = static_cast<uint32>(coordinates[2]),
    };
    return true;
}

std::string_view GetOutcomeName(WalkOutcome outcome) noexcept
{
    switch (outcome)
    {
        case WalkOutcome::Walking:
            return "walking";
        case WalkOutcome::Reached:
            return "reached";
        case WalkOutcome::Stalled:
            return "stalled";
        case WalkOutcome::Missed:
            return "missed";
        case WalkOutcome::TimedOut:
            return "timed-out";
    }
    return "walking";
}
} // namespace

bool WalkTrial::Open(std::string_view planPath, std::string_view directory) noexcept
{
    Array<uint8> bytes;
    return ReadPlayerFile(planPath, MAX_PLAN_BYTES, bytes) == true &&
           ReadPlan({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}) == true &&
           mOutput.Open(directory).Succeeded() == true;
}

bool WalkTrial::ReadPlan(std::string_view json) noexcept
{
    parsing::JsonDocument document;
    parsing::ParseError error;
    uint64 version = 0;
    if (document.Read(json, error) != parsing::ParseStatus::Ok ||
        document.Root().Fields({"version", "steps"}) == false ||
        document.Root().Get("version").Integer(version) == false || version != 1)
    {
        return false;
    }
    const JsonValue rows = document.Root().Get("steps");
    Array<Step> steps;
    if (rows.Array() == false || rows.Count() == 0 || rows.Count() > MAX_STEPS)
    {
        return false;
    }
    for (usize i = 0; i < rows.Count(); ++i)
    {
        Step step;
        if (readStep(rows.At(i).Value, step) == false || steps.TryAdd(step) == false)
        {
            return false;
        }
    }
    mSteps = Move(steps);
    mPath.Clear();
    mOutcome = WalkOutcome::Walking;
    mStep = 0;
    mTick = 0;
    mStepTick = 0;
    mForwardTicks = 0;
    mTicksSinceJump = 0;
    return true;
}

bool WalkTrial::readVoxelStep(const void* jsonNode, Step& outStep) noexcept
{
    const JsonValue row{jsonNode};
    Step step;
    step.Kind = StepKind::ChangeVoxels;
    uint64 grid = 0;
    if (row.Get("grid").Integer(grid) == false || grid >= content::scene_format::MAX_PLAYABLE_VOXEL_GRIDS)
    {
        return false;
    }
    step.Voxels.Grid = static_cast<usize>(grid);
    if (row.Get("dropBox").Valid() == true)
    {
        constexpr float64 MAX_HALF_EXTENT_METRES = 10;
        constexpr float64 MIN_HALF_EXTENT_METRES = 0.01;
        constexpr float64 MAX_BOX_SPEED_METRES_PER_SECOND = 20;
        step.Voxels.Kind = WalkVoxelAction::Kind::DropBox;
        const math::Vector3d& halfExtents = step.Voxels.HalfExtentsMetres;
        const JsonValue velocity = row.Get("velocity");
        const bool hasFields = velocity.Valid() == true ? row.Fields({"dropBox", "grid", "halfExtents", "velocity"})
                                                        : row.Fields({"dropBox", "grid", "halfExtents"});
        if (hasFields == false ||
            (velocity.Valid() == true &&
             ReadVector(velocity, MAX_BOX_SPEED_METRES_PER_SECOND, step.Voxels.VelocityWorld) == false) ||
            ReadVector(row.Get("dropBox"), MAX_COORDINATE_METRES, step.Voxels.CenterWorld) == false ||
            ReadVector(row.Get("halfExtents"), MAX_HALF_EXTENT_METRES, step.Voxels.HalfExtentsMetres) == false ||
            math::Min(halfExtents.X, math::Min(halfExtents.Y, halfExtents.Z)) < MIN_HALF_EXTENT_METRES)
        {
            return false;
        }
        outStep = step;
        return true;
    }
    using content::voxel::VoxelEditOperation;
    step.Voxels.Kind = WalkVoxelAction::Kind::Edit;
    std::string_view operation;
    if (row.Get("editVoxels").String(operation) == false ||
        ReadCell(row.Get("minimum"), step.Voxels.Edit.Box.Minimum) == false ||
        ReadCell(row.Get("maximum"), step.Voxels.Edit.Box.Maximum) == false)
    {
        return false;
    }
    if (operation == "remove")
    {
        step.Voxels.Edit.Operation = VoxelEditOperation::Remove;
        outStep = step;
        return row.Fields({"editVoxels", "grid", "minimum", "maximum"});
    }
    usize material = 0;
    if ((operation != "add" && operation != "paint") ||
        row.Fields({"editVoxels", "grid", "minimum", "maximum", "material"}) == false ||
        ReadCount(row.Get("material"), content::voxel_format::MAX_PALETTE_ENTRIES, material) == false)
    {
        return false;
    }
    step.Voxels.Edit.Operation = operation == "add" ? VoxelEditOperation::Add : VoxelEditOperation::Paint;
    step.Voxels.Edit.Material = static_cast<uint16>(material);
    outStep = step;
    return true;
}

bool WalkTrial::readStep(const void* jsonNode, Step& outStep) noexcept
{
    const JsonValue row{jsonNode};
    Step step;
    if (row.Get("editVoxels").Valid() == true || row.Get("dropBox").Valid() == true)
    {
        return readVoxelStep(jsonNode, outStep);
    }
    if (row.Get("waitTicks").Valid() == true)
    {
        step.Kind = StepKind::Wait;
        if (row.Fields({"waitTicks"}) == false ||
            ReadCount(row.Get("waitTicks"), STEP_LIMIT_TICKS, step.WaitTicks) == false)
        {
            return false;
        }
        outStep = step;
        return true;
    }
    if (row.Get("interact").Valid() == true)
    {
        constexpr usize MAX_PRESSES = 16;
        step.Kind = StepKind::Interact;
        if (row.Fields({"interact"}) == false || ReadCount(row.Get("interact"), MAX_PRESSES, step.Presses) == false)
        {
            return false;
        }
        outStep = step;
        return true;
    }
    const JsonValue destination = row.Get("walkTo");
    if (destination.Count() != 2 || destination.At(0).Number(step.DestinationX) == false ||
        destination.At(1).Number(step.DestinationZ) == false ||
        (math::Abs(step.DestinationX) <= MAX_COORDINATE_METRES) == false ||
        (math::Abs(step.DestinationZ) <= MAX_COORDINATE_METRES) == false ||
        row.Get("within").Number(step.WithinMetres) == false ||
        (step.WithinMetres >= MIN_ARRIVAL_METRES && step.WithinMetres <= MAX_ARRIVAL_METRES) == false)
    {
        return false;
    }
    const JsonValue forwardTicks = row.Get("holdForwardTicks");
    if (forwardTicks.Valid() == false)
    {
        outStep = step;
        return row.Fields({"walkTo", "within"});
    }
    step.Kind = StepKind::Timeline;
    const JsonValue jumps = row.Get("jumpAtTicks");
    if (row.Fields({"walkTo", "within", "holdForwardTicks", "jumpAtTicks"}) == false ||
        ReadCount(forwardTicks, STEP_LIMIT_TICKS, step.ForwardTicks) == false || jumps.Array() == false ||
        jumps.Count() > MAX_TIMELINE_JUMPS)
    {
        return false;
    }
    for (step.JumpCount = 0; step.JumpCount < jumps.Count(); ++step.JumpCount)
    {
        if (ReadCount(jumps.At(step.JumpCount), step.ForwardTicks, step.JumpTicks[step.JumpCount]) == false)
        {
            return false;
        }
    }
    outStep = step;
    return true;
}

usize WalkTrial::GetStep() const noexcept
{
    return math::Min(mStep + 1, mSteps.GetSize());
}

void WalkTrial::finishStep() noexcept
{
    ++mStep;
    mStepTick = 0;
    mForwardTicks = 0;
    if (mStep == mSteps.GetSize())
    {
        mOutcome = WalkOutcome::Reached;
    }
}

WalkControls WalkTrial::Sample(const WalkPose& pose) noexcept
{
    if (mOutcome != WalkOutcome::Walking || mStep >= mSteps.GetSize())
    {
        return {};
    }
    if (mTick % PATH_INTERVAL_TICKS == 0)
    {
        // A lost sample shortens the reported path. The outcome does not depend on it.
        static_cast<void>(mPath.TryAdd({mTick, pose.EyeWorld, pose.Yaw}));
    }
    const Step& step = mSteps[mStep];
    WalkControls controls;
    switch (step.Kind)
    {
        case StepKind::WalkTo:
            controls = steer(step, pose);
            break;
        case StepKind::Interact:
            controls = pressInteract(step);
            break;
        case StepKind::Timeline:
            controls = replayTimeline(step, pose);
            break;
        case StepKind::Wait:
            wait(step);
            break;
        case StepKind::ChangeVoxels:
            controls.Voxels = step.Voxels;
            finishStep();
            break;
    }
    ++mTick;
    return controls;
}

// Thanks to Jonas Gillberg (EA), "AI for Testing at EA: From 'Star Wars' to 'Apex' and Beyond", GDC 2023 AI Summit,
// slides 57 and 126-135 (https://gdcvault.com/play/1028718), for test bots that use the player's own controls and
// carry a route to its next objective. A stuck EA bot falls back to input spam. This walk tries one jump at a time and
// then reports the stall, because the question here is whether the authored route works.
WalkControls WalkTrial::steer(const Step& step, const WalkPose& pose) noexcept
{
    constexpr float32 MAX_LOOK_UNITS = 40;
    constexpr float32 CORRECTION_DIVISOR = 3;
    constexpr float32 AIM_DEADBAND_RADIANS = 0.005F;
    constexpr float32 WALK_TOLERANCE_RADIANS = 0.2F;
    constexpr float64 STALL_SPEED_FRACTION = 0.25;
    constexpr usize JUMP_WINDOW_TICKS = 12;
    constexpr float64 JUMP_SPEED_FRACTION = 0.5;
    constexpr usize JUMP_COOLDOWN_TICKS = 45;
    constexpr usize JUMP_HOLD_TICKS = 2;

    const float64 offsetX = step.DestinationX - pose.EyeWorld.X;
    const float64 offsetZ = step.DestinationZ - pose.EyeWorld.Z;
    if (math::Length(math::Vector3d{offsetX, 0, offsetZ}) <= step.WithinMetres)
    {
        finishStep();
        return {};
    }
    if (mStepTick == STEP_LIMIT_TICKS)
    {
        mOutcome = WalkOutcome::TimedOut;
        return {};
    }
    ++mStepTick;

    // Yaw zero looks along -Z and grows toward -X, matching TryComputeMovementForward.
    const float32 headingYaw = static_cast<float32>(math::Atan2(-offsetX, -offsetZ));
    const float32 difference = pose.Yaw - headingYaw;
    const float32 error = math::Atan2(math::Sin(difference), math::Cos(difference));
    WalkControls controls;
    if (math::Abs(error) > AIM_DEADBAND_RADIANS)
    {
        constexpr gameplay::camera::CameraLookSettings LOOK{};
        const float32 units = error / (CORRECTION_DIVISOR * LOOK.PointerRadiansPerUnit);
        controls.Look.Horizontal = math::Clamp(units, -MAX_LOOK_UNITS, MAX_LOOK_UNITS);
    }
    controls.IsForwardDown = math::Abs(error) <= WALK_TOLERANCE_RADIANS;
    if (controls.IsForwardDown == false)
    {
        mForwardTicks = 0;
        return controls;
    }

    // Compare average displacement over a short window with the requested speed. Thanks to Michael Booth, "The Official
    // Counter-Strike Bot", GDC 2004, slides 11-12 and 17, for stall detection from windowed velocity.
    const float64 requestedSpeed = static_cast<float64>(pose.SpeedMetresPerSecond);
    if (mForwardTicks >= STALL_WINDOW_TICKS &&
        computeAverageSpeed(pose.EyeWorld, STALL_WINDOW_TICKS) < requestedSpeed * STALL_SPEED_FRACTION)
    {
        mOutcome = WalkOutcome::Stalled;
        return {};
    }
    ++mTicksSinceJump;
    if (mForwardTicks >= JUMP_WINDOW_TICKS && mTicksSinceJump >= JUMP_COOLDOWN_TICKS &&
        computeAverageSpeed(pose.EyeWorld, JUMP_WINDOW_TICKS) < requestedSpeed * JUMP_SPEED_FRACTION)
    {
        mTicksSinceJump = 0;
    }
    controls.IsJumpDown = mForwardTicks >= JUMP_WINDOW_TICKS && mTicksSinceJump < JUMP_HOLD_TICKS;
    mRecentEyesWorld[mForwardTicks % STALL_WINDOW_TICKS] = pose.EyeWorld;
    ++mForwardTicks;
    return controls;
}

float64 WalkTrial::computeAverageSpeed(math::Vector3d eyeWorld, usize ticks) const noexcept
{
    const math::Vector3d priorWorld = mRecentEyesWorld[(mForwardTicks - ticks) % STALL_WINDOW_TICKS];
    return ComputePlanarDistance(eyeWorld, priorWorld) * static_cast<float64>(TICKS_PER_SECOND) /
           static_cast<float64>(ticks);
}

WalkControls WalkTrial::replayTimeline(const Step& step, const WalkPose& pose) noexcept
{
    if (mStepTick == step.ForwardTicks)
    {
        const math::Vector3d destinationWorld{step.DestinationX, 0, step.DestinationZ};
        if (ComputePlanarDistance(pose.EyeWorld, destinationWorld) > step.WithinMetres)
        {
            mOutcome = WalkOutcome::Missed;
            return {};
        }
        finishStep();
        return {};
    }
    ++mStepTick;
    WalkControls controls;
    controls.IsForwardDown = true;
    for (usize i = 0; i < step.JumpCount; ++i)
    {
        controls.IsJumpDown |= step.JumpTicks[i] == mStepTick;
    }
    return controls;
}

WalkControls WalkTrial::pressInteract(const Step& step) noexcept
{
    // Each press is fresh: the key is released long enough for the player to present the previous result.
    constexpr usize PRESS_PERIOD_TICKS = TICKS_PER_SECOND / 3;
    constexpr usize PRESS_HOLD_TICKS = 5;
    if (mStepTick == step.Presses * PRESS_PERIOD_TICKS)
    {
        finishStep();
        return {};
    }
    WalkControls controls;
    controls.IsInteractDown = mStepTick % PRESS_PERIOD_TICKS < PRESS_HOLD_TICKS;
    ++mStepTick;
    return controls;
}

void WalkTrial::wait(const Step& step) noexcept
{
    ++mStepTick;
    if (mStepTick == step.WaitTicks)
    {
        finishStep();
    }
}

bool WalkTrial::Publish(math::Vector3d eyeWorld) noexcept
{
    constexpr usize HEADER_BYTES = 512;
    constexpr usize SAMPLE_BYTES = 128;
    Array<uint8> bytes;
    if (bytes.TryResize(HEADER_BYTES + mPath.GetSize() * SAMPLE_BYTES) == false)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    const auto writePosition = [&writer](math::Vector3d positionWorld) {
        writer.Number(positionWorld.X);
        writer.Raw(",");
        writer.Number(positionWorld.Y);
        writer.Raw(",");
        writer.Number(positionWorld.Z);
    };
    writer.Raw(R"({"version":1,"outcome":)");
    writer.String(GetOutcomeName(mOutcome));
    writer.Raw(R"(,"step":)");
    writer.Integer(GetStep());
    writer.Raw(R"(,"steps":)");
    writer.Integer(mSteps.GetSize());
    writer.Raw(R"(,"ticks":)");
    writer.Integer(mTick);
    writer.Raw(R"(,"eyeWorld":[)");
    writePosition(eyeWorld);
    writer.Raw(R"(],"path":[)");
    for (usize i = 0; i < mPath.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "[" : ",[");
        writer.Integer(mPath[i].Tick);
        writer.Raw(",");
        writePosition(mPath[i].EyeWorld);
        writer.Raw(",");
        writer.Number(static_cast<float64>(mPath[i].Yaw));
        writer.Raw("]");
    }
    writer.Raw("]}");
    std::span<const uint8> output;
    return writer.Finish(output) == parsing::ParseStatus::Ok &&
           PublishRecord("walk.json", {output.data(), output.size()}) == true;
}

bool WalkTrial::PublishRecord(std::string_view name, BorrowedView<const uint8> bytes) noexcept
{
    const filesystem::WriteOptions options
    {
        .MaxBytes = bytes.GetSize(),
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Condition = filesystem::WriteCondition::Missing,
        .Expected = {},
    };
    return mOutput.Publish(name, {bytes.GetDataOrNull(), bytes.GetSize()}, options).Published == true;
}
} // namespace ludus::first_person
