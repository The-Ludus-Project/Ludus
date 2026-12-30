#include "assembly/collar_world.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::world_demo::collar
{
CollarPattern MakeStormCollar() noexcept
{
    constexpr uint32 LINING = 41;
    constexpr uint32 SHELL = 42;
    constexpr uint32 YOKE = 17;
    constexpr uint32 SHOULDER = 400;
    constexpr uint32 EASE = 20;
    constexpr uint32 SPAN = SHOULDER + EASE;
    constexpr uint32 DROP = 240;
    constexpr int32 OFFSET = 8;
    constexpr uint32 STIFFNESS = 720;
    constexpr uint32 DRAG = 40;
    return {{LINING, YOKE, SPAN, DROP, false},
            {SHELL, YOKE, SPAN, DROP, true},
            SHOULDER,
            EASE,
            OFFSET,
            0,
            STIFFNESS,
            DRAG};
}

CollarStep EvaluateReach(uint32 tick, bool hasLocalLoad) noexcept
{
    constexpr float64 TRAVEL = 0.025;
    constexpr float64 BEND = -0.35;
    constexpr float64 PRESSURE = -18;
    constexpr float64 PULL = 1.2;
    constexpr float64 LOCAL_PRESSURE = 58;
    constexpr usize LEFT_SAMPLE = content::garment_format::SIDE + 1;
    constexpr uint32 SWEEPS = 4;
    const float64 phase = foundation::math::Sin(foundation::math::kPi * tick / REACH_TICKS);
    const float64 amount = tick == REACH_TICKS ? 0 : phase * phase;
    const ShoulderPose pose{ .Forward = TRAVEL * amount, .Bend = BEND * amount };
    return {pose,
            TICK_SECONDS,
            PRESSURE * amount,
            PULL * amount,
            SWEEPS,
            hasLocalLoad == true ? LOCAL_PRESSURE * amount : 0,
            LEFT_SAMPLE};
}

namespace
{
// Compare the two yoke regions with all longitudinal shell edges in pattern order.
CollarFit MeasureFit(const CollarFrame& rest, const CollarFrame& frame) noexcept
{
    using namespace content::garment_format;
    using namespace foundation::math;
    CollarFit fit;
    for (usize i = 0; i < SIDE; ++i)
    {
        fit.SeamOpening = Max(fit.SeamOpening, Distance(frame.Lining[i], frame.Shell[i]));
    }
    for (usize i = SIDE; i < POINTS; ++i)
    {
        const float64 length = Distance(frame.Shell[i], frame.Shell[i - SIDE]);
        const float64 stretch = Max(0.0, length / Distance(rest.Shell[i], rest.Shell[i - SIDE]) - 1);
        fit.Mean += stretch / (POINTS - SIDE);
        if (i < SIDE * 2)
        {
            float64& region = i % SIDE < SIDE / 2 ? fit.Left : fit.Right;
            region = Max(region, stretch);
        }
    }
    return fit;
}
} // namespace

bool TryPublishMesh(const CollarPlayback& player, CollarMesh& outMesh) noexcept
{
    CollarMesh candidate;
    for (usize i = 0; i < candidate.Shell.GetSize(); ++i)
    {
        const float64 u = static_cast<float64>(i % RENDER_SIDE) / (RENDER_SIDE - 1);
        const usize row = i / RENDER_SIDE;
        const float64 v = static_cast<float64>(row) / (RENDER_SIDE - 1);
        if (player.TrySample({player.GetAsset(), player.GetFit().Lining, u, v}, candidate.Lining[i]) == false ||
            player.TrySample({player.GetAsset(), player.GetFit().Shell, u, v}, candidate.Shell[i]) == false)
        {
            return false;
        }
    }
    CollarPlayback rest = player;
    if (rest.TryReset({}, CollarLevel::Bound) == false)
    {
        return false;
    }
    candidate.Fit = MeasureFit(rest.GetFrame(), player.GetFrame());
    outMesh = candidate;
    return true;
}

bool TryPreviewReach(uint32 tick,
                     CollarLevel level,
                     CollarPlayback& inoutPlayer,
                     CollarMesh& outMesh,
                     bool hasLocalLoad) noexcept
{
    CollarPlayback candidate = inoutPlayer;
    if (tick > REACH_TICKS || candidate.TryReset({}, level) == false)
    {
        return false;
    }
    for (uint32 i = 1; i <= tick; ++i)
    {
        if (candidate.TryStep(EvaluateReach(i, hasLocalLoad)) == false)
        {
            return false;
        }
    }
    if (TryPublishMesh(candidate, outMesh) == false)
    {
        return false;
    }
    inoutPlayer = candidate;
    return true;
}
} // namespace ludus::world_demo::collar
