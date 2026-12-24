#include "internal/room_water.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::world_demo
{
namespace
{
namespace fluid = physics::fluid;
namespace math = foundation::math;
using gameplay::world::Status;

/// Cells along one axis for an extent in world units.
usize GetCellCount(float64 extent, float32 cellsPerUnit) noexcept
{
    const float64 cells = math::Ceil(extent * static_cast<float64>(cellsPerUnit));
    if (cells >= static_cast<float64>(MAX_WATER_CELLS_PER_AXIS))
    {
        return MAX_WATER_CELLS_PER_AXIS;
    }
    return math::Max(static_cast<usize>(cells), MIN_WATER_CELLS_PER_AXIS);
}
bool IsInside(const Box& box, float64 xWorld, float64 yWorld) noexcept
{
    return math::Abs(xWorld - static_cast<float64>(box.Center.X)) < static_cast<float64>(box.HalfExtent.X) &&
           math::Abs(yWorld - static_cast<float64>(box.Center.Y)) < static_cast<float64>(box.HalfExtent.Y);
}
Status ToWorldStatus(fluid::Status status) noexcept
{
    switch (status)
    {
        case fluid::Status::Success:
            return Status::Success;
        case fluid::Status::NotReady:
            return Status::InvalidPhase;
        case fluid::Status::AllocationFailure:
            return Status::AllocationFailure;
        case fluid::Status::WorkLimit:
            return Status::CapacityExceeded;
        case fluid::Status::InvalidArgument:
        case fluid::Status::OutsideDomain:
        case fluid::Status::SolidCell:
            return Status::InvalidConfiguration;
    }
    return Status::InvalidConfiguration;
}
} // namespace

Status RoomWater::Prepare(const Level& level, const WaterPolicy& policy) noexcept
{
    const float64 extentX = static_cast<float64>(level.Maximum.X) - static_cast<float64>(level.Minimum.X);
    const float64 extentY = static_cast<float64>(level.Maximum.Y) - static_cast<float64>(level.Minimum.Y);
    if (math::IsFinite(extentX) == false || math::IsFinite(extentY) == false || extentX <= 0 || extentY <= 0 ||
        math::IsFinite(policy.CellsPerUnit) == false || policy.CellsPerUnit <= 0 || policy.SubstepsPerAdvance == 0 ||
        policy.AdvancesPerTick == 0)
    {
        return Status::InvalidConfiguration;
    }
    fluid::Config config;
    config.Width = GetCellCount(extentX, policy.CellsPerUnit);
    config.Height = GetCellCount(extentY, policy.CellsPerUnit);
    config.HalfExtent = {extentX * 0.5, extentY * 0.5};
    config.Depth = policy.Depth;
    config.MaxSpeed = policy.MaxSpeed;
    config.MomentumDamping = policy.MomentumDamping;
    config.SettleSpeed = policy.SettleSpeed;
    config.SettleHeight = policy.SettleHeight;
    config.MaxSubsteps = policy.SubstepsPerAdvance;
    const fluid::Point center{(static_cast<float64>(level.Minimum.X) + static_cast<float64>(level.Maximum.X)) * 0.5,
                              (static_cast<float64>(level.Minimum.Y) + static_cast<float64>(level.Maximum.Y)) * 0.5};
    foundation::Array<uint8> solids;
    if (solids.TryResize(config.Width * config.Height, uint8{0}) == false)
    {
        return Status::AllocationFailure;
    }
    const float64 cellWidth = extentX / static_cast<float64>(config.Width);
    const float64 cellHeight = extentY / static_cast<float64>(config.Height);
    for (usize y = 0; y < config.Height; ++y)
    {
        const float64 yWorld = static_cast<float64>(level.Minimum.Y) + (static_cast<float64>(y) + 0.5) * cellHeight;
        for (usize x = 0; x < config.Width; ++x)
        {
            const float64 xWorld = static_cast<float64>(level.Minimum.X) + (static_cast<float64>(x) + 0.5) * cellWidth;
            for (usize box = 0; box < level.CollisionCount; ++box)
            {
                if (IsInside(level.Collision[box], xWorld, yWorld) == true)
                {
                    solids[y * config.Width + x] = 1;
                    break;
                }
            }
        }
    }
    // Initialize a scratch field so a rejected configuration or reset preserves the previous water.
    fluid::Field field;
    fluid::Status status = field.TryInitialize(config);
    if (status == fluid::Status::Success)
    {
        status = field.TryReset({solids.GetData(), solids.GetSize()});
    }
    if (status != fluid::Status::Success)
    {
        return ToWorldStatus(status);
    }
    mField = Move(field);
    mPolicy = policy;
    mCenterWorld = center;
    mWidth = config.Width;
    mHeight = config.Height;
    return Status::Success;
}

fluid::Point RoomWater::toField(Vec2 positionWorld) const noexcept
{
    return {static_cast<float64>(positionWorld.X) - mCenterWorld.X,
            static_cast<float64>(positionWorld.Y) - mCenterWorld.Y};
}

Status RoomWater::AddWake(Vec2 startWorld, Vec2 endWorld, WaterTickProgress& inoutProgress) noexcept
{
    if (mField.IsReady() == false)
    {
        return Status::InvalidPhase;
    }
    if (math::IsFinite(startWorld.X) == false || math::IsFinite(startWorld.Y) == false ||
        math::IsFinite(endWorld.X) == false || math::IsFinite(endWorld.Y) == false)
    {
        return Status::InvalidConfiguration;
    }
    if (startWorld.X == endWorld.X && startWorld.Y == endWorld.Y)
    {
        return Status::Success;
    }
    const fluid::Stroke stroke
    {
        .Start = toField(startWorld),
        .End = toField(endWorld),
        .Radius = mPolicy.WakeRadius,
        .Spacing = mPolicy.WakeSpacing,
        .Strength = mPolicy.WakeStrength,
    };
    const fluid::Status status = mField.TryAddStroke(stroke);
    if (status == fluid::Status::Success)
    {
        ++inoutProgress.Strokes;
        return Status::Success;
    }
    if (status == fluid::Status::OutsideDomain || status == fluid::Status::SolidCell)
    {
        ++inoutProgress.RejectedStrokes;
        return Status::Success;
    }
    return ToWorldStatus(status);
}

Status RoomWater::Advance(float64 seconds, WaterTickProgress& inoutProgress) noexcept
{
    if (mField.IsReady() == false)
    {
        return Status::InvalidPhase;
    }
    float64 advanced = 0;
    float64 remaining = seconds;
    inoutProgress.RemainingSeconds = remaining;
    for (usize call = 0; call < mPolicy.AdvancesPerTick; ++call)
    {
        fluid::StepInfo step;
        const fluid::Status status = mField.TryAdvance(remaining, step);
        if (status != fluid::Status::Success && status != fluid::Status::WorkLimit)
        {
            return ToWorldStatus(status);
        }
        ++inoutProgress.Advances;
        inoutProgress.Substeps += step.Substeps;
        if (status == fluid::Status::Success)
        {
            // The field ends a complete advance exactly on the requested duration.
            inoutProgress.AdvancedSeconds = seconds;
            inoutProgress.RemainingSeconds = 0;
            return Status::Success;
        }
        // WorkLimit: keep the completed substeps and request only the rest. Accumulating the advanced time and
        // subtracting it from the whole duration matches the field's own loop, so single-substep calls reproduce
        // an uninterrupted advance exactly.
        if (step.AdvancedSeconds <= 0 || step.AdvancedSeconds >= remaining)
        {
            return Status::InvalidConfiguration;
        }
        advanced += step.AdvancedSeconds;
        remaining = seconds - advanced;
        inoutProgress.AdvancedSeconds = advanced;
        inoutProgress.RemainingSeconds = remaining;
    }
    return Status::CapacityExceeded;
}

WaterSample RoomWater::Sample(Vec2 positionWorld) const noexcept
{
    fluid::Sample sample;
    if (mField.TrySample(toField(positionWorld), sample) != fluid::Status::Success)
    {
        return {};
    }
    return { .IsWet = true, .Height = sample.Height, .VelocityX = sample.VelocityX, .VelocityY = sample.VelocityY };
}
} // namespace ludus::world_demo
