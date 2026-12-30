// Native cooked-asset acceptance and timing harness, shared with the installed SDK.
#include "assembly/collar_world.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/content.h>
#include <ludus/content/garment_format/collar.h>

#include <cstdio>
#include <initializer_list>
#include <string_view>

namespace ludus::world_demo::collar
{
[[nodiscard]] bool CheckCollarSweeps() noexcept;
}

namespace
{
using namespace ludus;
using namespace world_demo::collar;
using namespace foundation::math;
using namespace content::garment_format;
constexpr std::string_view FILE_NAME = "storm-collar.lcol";
constexpr usize FILE_BYTES = PAYLOAD_BYTES + GENERATION_DIGEST_BYTES;
constexpr float64 EPSILON = 1e-10;
constexpr float64 GAP = static_cast<float64>(THICKNESS) / MM_PER_METRE;

bool Cook(std::string_view directory) noexcept
{
    GenerationByteWriter bytes;
    if (TryCookCollar(MakeStormCollar(), bytes) != CollarIssue::None)
    {
        return false;
    }
    content::Bytes existing;
    const content::Status read = content::ReadFile(directory, FILE_NAME, FILE_BYTES, existing);
    const GenerationDigest previous = content::Hash(existing.Data());
    return content::SaveFile(directory,
                             FILE_NAME,
                             {bytes.GetBytes().GetDataOrNull(), bytes.GetBytes().GetSize()},
                             read == content::Status::Ok ? &previous : nullptr) == content::Status::Ok;
}

struct Trial final
{
    float64 PeakStretch = 0;
    float64 MinimumGap = 1;
    float64 PeakPinError = 0;
    float64 SettledSpeed = 0;
    float64 PeakSlip = 0;
    float64 PeakLag = 0;
    float64 ControlError = 0;
    uint32 Contacts = 0;
    uint32 Patch = 0;
    foundation::uint64 Time = 0;
};

bool CheckPose(const CollarPlayback& player,
               const CollarFrame& rest,
               const CollarStep& step,
               ShoulderPose previous,
               Trial& inoutTrial) noexcept
{
    const ShoulderPose pose = step.Pose;
    const CollarFrame& frame = player.GetFrame();
    const auto transform = [](Vector3d point, ShoulderPose joint) {
        return Vector3d{point.X,
                        point.Y * Cos(joint.Bend) - point.Z * Sin(joint.Bend),
                        point.Y * Sin(joint.Bend) + point.Z * Cos(joint.Bend) + joint.Forward};
    };
    const Vector3d normal{0, -Sin(pose.Bend), Cos(pose.Bend)};
    for (usize i = 0; i < POINTS; ++i)
    {
        const Vector3d body = transform(rest.Body[i], pose);
        if (Distance(body, frame.Body[i]) > EPSILON)
        {
            return false;
        }
        inoutTrial.PeakLag = Max(inoutTrial.PeakLag, Distance(body, transform(rest.Body[i], previous)));
        inoutTrial.MinimumGap = Min(inoutTrial.MinimumGap, Dot(frame.Lining[i] - body, normal));
        if (i < SIDE)
        {
            inoutTrial.PeakPinError =
                Max(inoutTrial.PeakPinError, Distance(frame.Shell[i], transform(rest.Shell[i], pose)));
            if (frame.Shell[i] != frame.Lining[i])
            {
                return false;
            }
            continue;
        }
        inoutTrial.MinimumGap = Min(inoutTrial.MinimumGap, Dot(frame.Shell[i] - frame.Lining[i], normal));
        const float64 stretch =
            Distance(frame.Shell[i], frame.Shell[i - SIDE]) / Distance(rest.Shell[i], rest.Shell[i - SIDE]) - 1;
        inoutTrial.PeakStretch = Max(inoutTrial.PeakStretch, stretch);
    }
    inoutTrial.PeakSlip =
        Max(inoutTrial.PeakSlip,
            Abs(Dot(frame.Lining[POINTS - 1] - frame.Body[POINTS - 1], Vector3d{0, -Cos(pose.Bend), -Sin(pose.Bend)})));
    inoutTrial.Contacts += frame.FoldContacts;
    inoutTrial.Patch = Max(inoutTrial.Patch, frame.BodyContacts);
    inoutTrial.SettledSpeed = frame.PeakSpeed;
    return true;
}

using Control = foundation::StaticArray<CollarGrid, REACH_TICKS / 2>;

bool RunTrial(CollarPlayback& inoutPlayer,
              uint32 rate,
              uint32 sweeps,
              Control& inoutControl,
              bool isControl,
              Trial& outTrial) noexcept
{
    if (inoutPlayer.TryReset({}, CollarLevel::Dynamic) == false)
    {
        return false;
    }
    const CollarFrame rest = inoutPlayer.GetFrame();
    ShoulderPose previous;
    const uint32 stride = rate / (REACH_TICKS / 4);
    Trial trial;
    for (uint32 tick = 1; tick <= rate * 2; ++tick)
    {
        const uint32 scaled = Min(tick, rate) * REACH_TICKS;
        const uint32 index = scaled / rate;
        CollarStep step = EvaluateReach(index);
        if (scaled % rate != 0)
        {
            const CollarStep next = EvaluateReach(index + 1);
            const float64 t = static_cast<float64>(scaled % rate) / rate;
            step.Pose.Forward += t * (next.Pose.Forward - step.Pose.Forward);
            step.Pose.Bend += t * (next.Pose.Bend - step.Pose.Bend);
            step.Pressure += t * (next.Pressure - step.Pressure);
            step.Pull += t * (next.Pull - step.Pull);
        }
        step.Seconds = 1.0 / rate;
        step.Sweeps = sweeps;
        CollarMesh mesh;
        const foundation::time::Timestamp start = foundation::time::Now();
        if (inoutPlayer.TryStep(step) == false || TryPublishMesh(inoutPlayer, mesh) == false)
        {
            return false;
        }
        trial.Time += foundation::time::Now().Nanoseconds - start.Nanoseconds;
        if (CheckPose(inoutPlayer, rest, step, previous, trial) == false)
        {
            return false;
        }
        previous = step.Pose;
        if (tick % stride == 0)
        {
            CollarGrid& control = inoutControl[tick / stride - 1];
            const CollarGrid& shell = inoutPlayer.GetFrame().Shell;
            if (isControl == true)
            {
                control = shell;
            }
            for (usize i = 0; i < POINTS; ++i)
            {
                trial.ControlError = Max(trial.ControlError, Distance(control[i], shell[i]));
            }
        }
    }
    outTrial = trial;
    // Machine-readable benchmark output. Keep time out of deterministic replay decisions.
    std::printf("COLLAR %u %u %u pin=%.3g gap=%.6f stretch=%.6f speed=%.6f drift=%.6f lag=%.6f error=%.6f contacts=%u "
                "patch=%u ns=%.0f\n",
                inoutPlayer.GetFit().Stiffness,
                rate,
                sweeps,
                trial.PeakPinError,
                trial.MinimumGap,
                trial.PeakStretch,
                trial.SettledSpeed,
                trial.PeakSlip,
                trial.PeakLag,
                trial.ControlError,
                trial.Contacts,
                trial.Patch,
                static_cast<float64>(trial.Time));
    return trial.MinimumGap >= GAP - EPSILON && trial.PeakPinError <= EPSILON && trial.PeakLag > EPSILON &&
           trial.SettledSpeed < 0.001 && trial.PeakStretch < 0.10;
}

bool CheckBudget(CollarPlayback& inoutPlayer) noexcept
{
    Control control{};
    Trial trial;
    if (RunTrial(inoutPlayer, 960, 16, control, true, trial) == false)
    {
        return false;
    }
    for (const uint32 rate : {30U, 60U, 120U})
    {
        for (const uint32 sweeps : {1U, 4U})
        {
            if (RunTrial(inoutPlayer, rate, sweeps, control, false, trial) == false)
            {
                return false;
            }
        }
    }
    const Trial original = trial;
    return RunTrial(inoutPlayer, REACH_TICKS, 4, control, false, trial) == true && trial.ControlError < 0.004 &&
           trial.Contacts != 0 && original.Contacts == trial.Contacts && original.PeakStretch == trial.PeakStretch &&
           original.SettledSpeed == trial.SettledSpeed;
}

bool CheckReplay(CollarPlayback& inoutPlayer) noexcept
{
    const CollarPlayback initial = inoutPlayer;
    CollarMesh reference;
    CollarMesh replay;
    for (const uint32 tick : {0U, BENT_TICK, REACH_TICKS})
    {
        const CollarStep step = EvaluateReach(tick);
        CollarPlayback fresh = initial;
        if (TryPreviewReach(tick, CollarLevel::Dynamic, inoutPlayer, reference) == false ||
            fresh.TryReset(step.Pose, CollarLevel::Dynamic) == false ||
            inoutPlayer.TryReset(step.Pose, CollarLevel::Bound) == false || inoutPlayer.TryStep(step) == false)
        {
            return false;
        }
        const CollarFrame& bound = inoutPlayer.GetFrame();
        if (bound.Shell != fresh.GetFrame().Shell || bound.Lining != fresh.GetFrame().Lining ||
            bound.BodyContacts != 0 || bound.FoldContacts != 0 || bound.FirstTouch != 1 || bound.PeakSpeed != 0)
        {
            return false;
        }
        // Restart at this pose. Residual slip or speed would change the next dynamic step.
        if (inoutPlayer.TryReset(step.Pose, CollarLevel::Dynamic) == false || inoutPlayer.TryStep(step) == false ||
            fresh.TryStep(step) == false || inoutPlayer.GetFrame().Shell != fresh.GetFrame().Shell ||
            inoutPlayer.GetFrame().Lining != fresh.GetFrame().Lining ||
            inoutPlayer.GetFrame().FirstTouch != fresh.GetFrame().FirstTouch ||
            inoutPlayer.TryReset({}, CollarLevel::Dynamic) == false)
        {
            return false;
        }
        for (uint32 i = 1; i <= tick; ++i)
        {
            if (inoutPlayer.TryStep(EvaluateReach(i)) == false)
            {
                return false;
            }
            if (i % 2 == 0 && TryPublishMesh(inoutPlayer, replay) == false)
            {
                return false;
            }
        }
        if (TryPublishMesh(inoutPlayer, replay) == false)
        {
            return false;
        }
        for (usize i = 0; i < replay.Shell.GetSize(); ++i)
        {
            if (reference.Shell[i].Position != replay.Shell[i].Position ||
                reference.Shell[i].Normal != replay.Shell[i].Normal ||
                reference.Lining[i].Position != replay.Lining[i].Position)
            {
                return false;
            }
        }
    }
    return true;
}

bool CheckPatch(CollarPlayback& inoutPlayer, float64& outDrift) noexcept
{
    CollarStep pull;
    pull.Seconds = TICK_SECONDS;
    pull.Pull = 2;
    pull.Sweeps = 4;
    pull.Pose.Forward = 0.012;
    pull.Pressure = -60;
    if (inoutPlayer.TryReset({}, CollarLevel::Dynamic) == false || inoutPlayer.TryStep(pull) == false ||
        inoutPlayer.GetFrame().BodyContacts != POINTS - SIDE)
    {
        return false;
    }
    const CollarFrame& frame = inoutPlayer.GetFrame();
    outDrift = frame.Body.GetLast().Y - frame.Lining.GetLast().Y;
    return true;
}

bool CheckFitAndContact(CollarPlayback& inoutPlayer) noexcept
{
    CollarMesh mesh;
    if (TryPreviewReach(BENT_TICK, CollarLevel::Dynamic, inoutPlayer, mesh) == false || mesh.Fit.Left > STRETCH_LIMIT ||
        mesh.Fit.Right > STRETCH_LIMIT ||
        TryPreviewReach(BENT_TICK, CollarLevel::Dynamic, inoutPlayer, mesh, true) == false)
    {
        return false;
    }
    const CollarFit fit = mesh.Fit;
    if (fit.Left <= STRETCH_LIMIT || fit.Right > STRETCH_LIMIT || fit.Mean > STRETCH_LIMIT ||
        fit.SeamOpening > EPSILON ||
        TryPreviewReach(BENT_TICK, CollarLevel::Dynamic, inoutPlayer, mesh, true) == false || fit.Left != mesh.Fit.Left)
    {
        return false;
    }
    float64 drag = 0;
    float64 free = 0;
    CollarPattern pattern = MakeStormCollar();
    pattern.Drag = 0;
    GenerationByteWriter bytes;
    if (CheckPatch(inoutPlayer, drag) == false || TryCookCollar(pattern, bytes) != CollarIssue::None ||
        inoutPlayer.TryLoad(bytes.GetBytes()) == false || CheckPatch(inoutPlayer, free) == false)
    {
        return false;
    }
    std::printf("COLLAR_PATCH free=%.9f drag=%.9f left=%.6f right=%.6f mean=%.6f opening=%.9f\n",
                free,
                drag,
                fit.Left,
                fit.Right,
                fit.Mean,
                fit.SeamOpening);
    return drag > 0 && drag < free;
}

bool Play(std::string_view directory) noexcept
{
    content::Bytes bytes;
    CollarPlayback player;
    if (content::ReadFile(directory, FILE_NAME, FILE_BYTES, bytes) != content::Status::Ok ||
        player.TryLoad({bytes.Data().data(), bytes.Data().size()}) == false || CheckReplay(player) == false ||
        CheckBudget(player) == false || CheckFitAndContact(player) == false || CheckCollarSweeps() == false)
    {
        return false;
    }
    CollarPattern stiff = MakeStormCollar();
    stiff.Stiffness *= 2;
    GenerationByteWriter asset;
    return TryCookCollar(stiff, asset) == CollarIssue::None && player.TryLoad(asset.GetBytes()) == true &&
           CheckBudget(player) == true;
}
} // namespace

int main(int count, char** arguments)
{
    constexpr int EXPECTED_COUNT = 3;
    if (count != EXPECTED_COUNT)
    {
        return 1;
    }
    const std::string_view phase(arguments[1]);
    const bool hasPassed = phase == "cook" ? Cook(arguments[2]) : phase == "play" && Play(arguments[2]) == true;
    return hasPassed == true ? 0 : 1;
}
