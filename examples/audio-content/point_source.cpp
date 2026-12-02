#include "point_source.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace sample::point_source
{
namespace
{
using namespace ludus::foundation::math;
using ludus::foundation::logging::LOG_CORE;

constexpr float32 SOUND_BUS_GAIN = 0.5F;
constexpr usize CHANNEL_COUNT = 2;
constexpr usize BLOCK_FRAMES = TONE_FRAMES;
constexpr usize MILLISECONDS_PER_SECOND = 1000;
constexpr usize RAMP_FRAMES = static_cast<usize>(audio::DEFAULT_RAMP_MS) * SAMPLE_RATE / MILLISECONDS_PER_SECOND;
constexpr usize UPDATE_FRAME = 1;
constexpr usize APPLY_FRAME = audio::CONTROL_QUANTUM_FRAMES;
static_assert(BLOCK_FRAMES % audio::CONTROL_QUANTUM_FRAMES == 0);
static_assert(BLOCK_FRAMES % (SAMPLE_RATE / TONE_HERTZ) == 0);
static_assert(APPLY_FRAME + RAMP_FRAMES < BLOCK_FRAMES);

constexpr float64 POWER_FRACTION_TOLERANCE = 0.0001;
constexpr float64 RELATIVE_LEVEL_TOLERANCE = 0.002;
constexpr float64 SAMPLE_TOLERANCE = 0.000002;
constexpr float64 MONO_POWER = TONE_AMPLITUDE * TONE_AMPLITUDE / 2.0;
constexpr float32 REVERSE_YAW_DEGREES = 180.0F;
constexpr float32 SMALL_YAW_DEGREES = 15.0F;
constexpr float32 LARGE_YAW_DEGREES = 30.0F;

constexpr audio::AudioVec3 FRONT_EMITTER_WORLD{3.0F, 0.0F, -4.0F};
constexpr audio::AudioVec3 REAR_EMITTER_WORLD{FRONT_EMITTER_WORLD.X, 0.0F, -FRONT_EMITTER_WORLD.Z};
constexpr audio::AudioVec3 SPLIT_ATTENUATION_WORLD{0.0F, 0.0F, FRONT_EMITTER_WORLD.Z};
constexpr audio::AudioVec3 CENTERED_PANNING_WORLD{FRONT_EMITTER_WORLD.X, 0.0F, 0.0F};

using StereoBlock = StaticArray<float32, BLOCK_FRAMES * CHANNEL_COUNT>;

struct PoseStep final
{
    std::string_view Label;
    float32 HeadYawDegrees = 0.0F;
    float32 BodyYawDegrees = 0.0F;
    audio::AudioVec3 PanningWorld{};
    audio::AudioVec3 AttenuationWorld = SPLIT_ATTENUATION_WORLD;
    bool ShouldCheckTiming = false;
};

// Thanks to Daniel Rehberg, Adam S. Williams, Anil Ufuk Batmaz and Francisco
// R. Ortega, "Repurposing Audio Playback Tools to Test Human Localization with
// 6DoF Sound" (UIST 2025), for the idea of varying directional inputs separately.
// https://doi.org/10.1145/3746059.3747682
// Thanks to Edurne Bernal-Berdún et al., "Modeling the Impact of Head-Body
// Rotations on Audio-Visual Spatial Perception for Virtual Reality Applications"
// (TVCG 30(5), pp. 2624–2632), for separating head and body rotation. The body
// heading here is game-owned input recorded alongside the numeric mixer checks.
// https://zaguan.unizar.es/record/132828/files/texto_completo.pdf
constexpr usize SPLIT_STEP_COUNT = 17;
constexpr usize SPLIT_NEUTRAL = 0;
constexpr usize SPLIT_REVERSED = 1;
constexpr usize SPLIT_ATTENUATION_ONLY = 3;
constexpr usize SPLIT_FORWARD_AXIS = 5;
constexpr StaticArray<PoseStep, SPLIT_STEP_COUNT> SPLIT_ORIGIN_STEPS{
    {
        { .Label = "neutral" },
        { .Label = "reversed", .HeadYawDegrees = REVERSE_YAW_DEGREES },
        { .Label = "restore-facing" },
        { .Label = "attenuation-origin-only", .AttenuationWorld = {} },
        { .Label = "restore-attenuation-origin" },
        { .Label = "forward-axis", .PanningWorld = CENTERED_PANNING_WORLD },
        { .Label = "turn-origin" },
        { .Label = "turn-right-15", .HeadYawDegrees = SMALL_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "turn-right-30", .HeadYawDegrees = LARGE_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "turn-right-return", .HeadYawDegrees = SMALL_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "turn-neutral", .ShouldCheckTiming = true },
        { .Label = "turn-left-15", .HeadYawDegrees = -SMALL_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "turn-left-30", .HeadYawDegrees = -LARGE_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "turn-left-return", .HeadYawDegrees = -SMALL_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "body-control-neutral", .ShouldCheckTiming = true },
        { .Label = "body-only-right", .BodyYawDegrees = LARGE_YAW_DEGREES, .ShouldCheckTiming = true },
        { .Label = "body-only-left", .BodyYawDegrees = -LARGE_YAW_DEGREES, .ShouldCheckTiming = true },
    },
};

// Thanks to David A. Burgess, "Techniques for Low Cost Spatial Audio" (UIST
// 1992, Problems with Spatial Sound), and Keith I. McAnally and Russell L.
// Martin, "Sound localization with head movement: implications for 3-d audio
// displays" (2014), for motivating the fixed and yawed front/rear comparisons.
// The comparisons verify stereo signals for mirrored emitters.
// https://repository.gatech.edu/server/api/core/bitstreams/98977417-7270-45d8-a154-8485005a915f/content
// https://doi.org/10.3389/fnins.2014.00210
constexpr usize MIRROR_STEP_COUNT = 5;
constexpr StaticArray<PoseStep, MIRROR_STEP_COUNT> MIRROR_STEPS{
    {
        { .Label = "mirror-neutral" },
        { .Label = "mirror-right", .HeadYawDegrees = SMALL_YAW_DEGREES },
        { .Label = "mirror-left", .HeadYawDegrees = -SMALL_YAW_DEGREES },
        { .Label = "restore-mirror-facing" },
        { .Label = "panning-origin-override", .AttenuationWorld = {} },
    },
};
constexpr usize MIRROR_NEUTRAL = 0;
constexpr usize MIRROR_RIGHT = 1;
constexpr usize MIRROR_LEFT = 2;
constexpr usize MIRROR_OVERRIDE = 4;

struct StereoPower final
{
    float64 Left = 0.0;
    float64 Right = 0.0;

    [[nodiscard]] LUDUS_INLINE float64 GetTotal() const noexcept
    {
        return Left + Right;
    }
    [[nodiscard]] LUDUS_INLINE float64 GetRightFraction() const noexcept
    {
        return Right / GetTotal();
    }
};

struct SettledPose final
{
    StereoBlock Samples;
    StereoPower Expected;
};

[[nodiscard]] bool Render(audio::AudioSystem& inoutSystem, BorrowedView<float32> output) noexcept
{
    const uint32 frames = static_cast<uint32>(output.GetSize() / CHANNEL_COUNT);
    return inoutSystem.RenderOffline({output.GetDataOrNull(), output.GetSize()},
                                     audio::ChannelLayout::Stereo,
                                     audio::BufferLayout::Interleaved,
                                     frames) == audio::Status::Ok;
}

[[nodiscard]] bool SubmitListener(audio::AudioSystem& inoutSystem, const PoseStep& step) noexcept
{
    const float32 yawRadians = DegreesToRadians(step.HeadYawDegrees);
    audio::Command command{};
    command.Kind = audio::CommandKind::SetListener;
    command.Listener.PanningPosition = step.PanningWorld;
    command.Listener.AttenuationPosition = step.AttenuationWorld;
    command.Listener.Forward = {Sin(yawRadians), 0.0F, -Cos(yawRadians)};
    return inoutSystem.TrySubmitBatch({&command, 1}).Result == audio::Status::Ok;
}

// For this horizontal fixture, a right vector rotated by yaw is
// (cos(yaw), 0, sin(yaw)) in world coordinates. Evaluate the documented
// projection and distance law from the scheduled geometry in double precision.
[[nodiscard]] StereoPower ComputeExpectedPower(const audio::PlayParams& play, const PoseStep& step) noexcept
{
    const float64 yawRadians = DegreesToRadians(static_cast<float64>(step.HeadYawDegrees));
    const float64 panX = static_cast<float64>(play.EmitterPosition.X - step.PanningWorld.X);
    const float64 panZ = static_cast<float64>(play.EmitterPosition.Z - step.PanningWorld.Z);
    const float64 pan = (panX * Cos(yawRadians) + panZ * Sin(yawRadians)) / Sqrt(panX * panX + panZ * panZ);
    const audio::AudioVec3 originWorld =
        play.Origin == audio::AttenuationOrigin::PanningPosition ? step.PanningWorld : step.AttenuationWorld;
    const float64 distanceX = static_cast<float64>(play.EmitterPosition.X - originWorld.X);
    const float64 distanceZ = static_cast<float64>(play.EmitterPosition.Z - originWorld.Z);
    const float64 distance = Sqrt(distanceX * distanceX + distanceZ * distanceZ);
    const float64 minimum = static_cast<float64>(MIN_DISTANCE_METERS);
    const float64 maximum = static_cast<float64>(MAX_DISTANCE_METERS);
    // Every scheduled distance lies strictly inside the authored envelope.
    const float64 remaining = (maximum - distance) / (maximum - minimum);
    const float64 gain = static_cast<float64>(SOUND_BUS_GAIN * VOICE_GAIN) * remaining * remaining;
    const float64 stereoPower = MONO_POWER * gain * gain;
    return { .Left = stereoPower * (1.0 - pan) * 0.5, .Right = stereoPower * (1.0 + pan) * 0.5 };
}

[[nodiscard]] StereoPower MeasurePower(const StereoBlock& output) noexcept
{
    StereoPower power;
    for (usize frame = 0; frame < BLOCK_FRAMES; ++frame)
    {
        const float64 left = static_cast<float64>(output[frame * CHANNEL_COUNT]);
        const float64 right = static_cast<float64>(output[frame * CHANNEL_COUNT + 1]);
        power.Left += left * left;
        power.Right += right * right;
    }
    return { .Left = power.Left / BLOCK_FRAMES, .Right = power.Right / BLOCK_FRAMES };
}

[[nodiscard]] bool AreLevelsNear(float64 measured, float64 expected) noexcept
{
    return Abs(measured - expected) <= expected * RELATIVE_LEVEL_TOLERANCE;
}

[[nodiscard]] bool AreMeasurementsNear(const StereoPower& measured, const StereoPower& expected) noexcept
{
    return AreLevelsNear(Sqrt(measured.Left), Sqrt(expected.Left)) &&
           AreLevelsNear(Sqrt(measured.Right), Sqrt(expected.Right)) &&
           AreLevelsNear(measured.GetTotal(), expected.GetTotal()) &&
           Abs(measured.GetRightFraction() - expected.GetRightFraction()) <= POWER_FRACTION_TOLERANCE;
}

// step and lastUnsettled feed only the log line, which release builds compile out.
[[nodiscard]] bool VerifyTransition([[maybe_unused]] const PoseStep& step,
                                    const SettledPose& previous,
                                    const StereoBlock& transition,
                                    const StereoPower& after) noexcept
{
    const float64 beforeLeft = Sqrt(previous.Expected.Left);
    const float64 beforeRight = Sqrt(previous.Expected.Right);
    const float64 afterLeft = Sqrt(after.Left);
    const float64 afterRight = Sqrt(after.Right);
    const uint32 louderChannel = beforeRight > beforeLeft ? 1U : 0U;
    const float64 referenceRms = louderChannel == 1 ? beforeRight : beforeLeft;
    usize firstChanged = BLOCK_FRAMES;
    [[maybe_unused]] usize lastUnsettled = 0;
    float64 largestError = 0.0;
    for (usize frame = 0; frame < BLOCK_FRAMES; ++frame)
    {
        // The reference block is one whole loop earlier at the same phase.
        // Recover the common mono waveform from its louder channel.
        const usize sampleIndex = frame * CHANNEL_COUNT;
        const float64 source = static_cast<float64>(previous.Samples[sampleIndex + louderChannel]) / referenceRms;
        const float64 left = static_cast<float64>(transition[sampleIndex]);
        const float64 right = static_cast<float64>(transition[sampleIndex + 1]);
        if (IsFinite(left) == false || IsFinite(right) == false)
        {
            return false;
        }
        const usize rampOffset = frame < APPLY_FRAME ? 0 : frame - APPLY_FRAME;
        const float64 fraction = rampOffset >= RAMP_FRAMES ? 1.0 : static_cast<float64>(rampOffset) / RAMP_FRAMES;
        const float64 leftError = Abs(left - source * (beforeLeft + (afterLeft - beforeLeft) * fraction));
        const float64 rightError = Abs(right - source * (beforeRight + (afterRight - beforeRight) * fraction));
        largestError = Max(largestError, Max(leftError, rightError));
        if (firstChanged == BLOCK_FRAMES && (Abs(left - source * beforeLeft) > SAMPLE_TOLERANCE ||
                                             Abs(right - source * beforeRight) > SAMPLE_TOLERANCE))
        {
            firstChanged = frame;
        }
        if (Abs(left - source * afterLeft) > SAMPLE_TOLERANCE || Abs(right - source * afterRight) > SAMPLE_TOLERANCE)
        {
            lastUnsettled = frame;
        }
    }
    if (firstChanged == BLOCK_FRAMES)
    {
        LUDUS_LOG_INFO(LOG_CORE,
                       "{} transition: no channel gain change, max sample error={}",
                       step.Label,
                       largestError);
    }
    else
    {
        LUDUS_LOG_INFO(LOG_CORE,
                       "{} transition: first changed frame={}, last off target={}, apply frame={}, target frame={}, "
                       "max sample error={}",
                       step.Label,
                       firstChanged,
                       lastUnsettled,
                       APPLY_FRAME,
                       APPLY_FRAME + RAMP_FRAMES,
                       largestError);
    }
    return largestError <= SAMPLE_TOLERANCE;
}

[[nodiscard]] bool VerifySchedule(audio::AudioSystem& inoutSystem,
                                  const audio::PlayParams& play,
                                  BorrowedView<const PoseStep> steps,
                                  BorrowedView<StereoPower> outMeasured) noexcept
{
    if (steps.GetSize() != outMeasured.GetSize())
    {
        return false;
    }
    StereoBlock transition;
    SettledPose previous;
    audio::VoiceHandle voice;
    for (usize index = 0; index < steps.GetSize(); ++index)
    {
        const PoseStep& step = steps[index];
        // After start, submit one frame after the boundary to exercise both
        // command latency and the carried per-sample gain ramp.
        const usize sampleOffset = index == 0 ? 0 : UPDATE_FRAME * CHANNEL_COUNT;
        if ((sampleOffset != 0 && Render(inoutSystem, {transition.GetData(), sampleOffset}) == false) ||
            SubmitListener(inoutSystem, step) == false ||
            (index == 0 && inoutSystem.PlayClip(play, voice) != audio::Status::Ok) ||
            Render(inoutSystem, {transition.GetData() + sampleOffset, transition.GetSize() - sampleOffset}) == false)
        {
            LUDUS_LOG_ERROR(LOG_CORE, "Could not submit or render point-source pose '{}'", step.Label);
            return false;
        }
        const StereoPower expected = ComputeExpectedPower(play, step);
        if ((step.ShouldCheckTiming == true && VerifyTransition(step, previous, transition, expected) == false) ||
            Render(inoutSystem, previous.Samples.AsView()) == false)
        {
            LUDUS_LOG_ERROR(LOG_CORE, "Point-source ramp or render failed at '{}'", step.Label);
            return false;
        }
        const StereoPower measured = MeasurePower(previous.Samples);
        LUDUS_LOG_INFO(LOG_CORE,
                       "{}: head yaw={}, body yaw={}, left RMS={}, right RMS={}, total power={}, right power "
                       "fraction={} (expected {}), expected power={}",
                       step.Label,
                       step.HeadYawDegrees,
                       step.BodyYawDegrees,
                       Sqrt(measured.Left),
                       Sqrt(measured.Right),
                       measured.GetTotal(),
                       measured.GetRightFraction(),
                       expected.GetRightFraction(),
                       expected.GetTotal());
        if (AreMeasurementsNear(measured, expected) == false)
        {
            LUDUS_LOG_ERROR(LOG_CORE,
                            "Settled point-source signal differs from the spatial contract at '{}'",
                            step.Label);
            return false;
        }
        outMeasured[index] = measured;
        previous.Expected = expected;
    }
    if (inoutSystem.Stop(voice) != audio::Status::Ok || Render(inoutSystem, transition.AsView()) == false)
    {
        LUDUS_LOG_ERROR(LOG_CORE, "Could not retire the loop between point-source takes");
        return false;
    }
    return true;
}
} // namespace

audio::SystemConfig MakeSystemConfig() noexcept
{
    static constexpr StaticArray<audio::BusConfig, SOUND_BUS + 1> BUSES{
        {
            {},
            { .ParentIndex = 0, .BaseGain = SOUND_BUS_GAIN },
        },
    };
    audio::SystemConfig config;
    config.SystemMode = audio::Mode::Offline;
    config.SampleRate = SAMPLE_RATE;
    config.Buses = BUSES;
    return config;
}

bool VerifyPointSource(audio::AudioSystem& inoutSystem, audio::PlayParams play) noexcept
{
    StaticArray<StereoPower, SPLIT_STEP_COUNT> split;
    StaticArray<StereoPower, MIRROR_STEP_COUNT> front;
    StaticArray<StereoPower, MIRROR_STEP_COUNT> rear;
    play.EmitterPosition = FRONT_EMITTER_WORLD;
    play.Origin = audio::AttenuationOrigin::Listener;
    if (VerifySchedule(inoutSystem, play, SPLIT_ORIGIN_STEPS, split.AsView()) == false)
    {
        return false;
    }
    const StereoPower neutral = split[SPLIT_NEUTRAL];
    const StereoPower reversed{ .Left = neutral.Right, .Right = neutral.Left };
    if (AreMeasurementsNear(split[SPLIT_REVERSED], reversed) == false)
    {
        LUDUS_LOG_ERROR(LOG_CORE, "Reversing the listener did not exchange the channels at the same power");
        return false;
    }

    const StereoPower center = split[SPLIT_FORWARD_AXIS];
    const StereoPower farther = split[SPLIT_ATTENUATION_ONLY];
    const float64 expectedGainRatio =
        Sqrt(ComputeExpectedPower(play, SPLIT_ORIGIN_STEPS[SPLIT_ATTENUATION_ONLY]).GetTotal() /
             ComputeExpectedPower(play, SPLIT_ORIGIN_STEPS[SPLIT_NEUTRAL]).GetTotal());
    if (AreLevelsNear(Sqrt(center.Left), Sqrt(center.Right)) == false ||
        AreLevelsNear(center.GetTotal(), neutral.GetTotal()) == false ||
        Abs(farther.GetRightFraction() - neutral.GetRightFraction()) > POWER_FRACTION_TOLERANCE ||
        AreLevelsNear(Sqrt(farther.GetTotal() / neutral.GetTotal()), expectedGainRatio) == false)
    {
        LUDUS_LOG_ERROR(LOG_CORE, "Independent panning and attenuation origin moves differ from the spatial contract");
        return false;
    }

    play.Origin = audio::AttenuationOrigin::PanningPosition;
    LUDUS_LOG_INFO(LOG_CORE, "Measuring forward mirror with panning-origin attenuation");
    if (VerifySchedule(inoutSystem, play, MIRROR_STEPS, front.AsView()) == false)
    {
        return false;
    }
    play.EmitterPosition = REAR_EMITTER_WORLD;
    LUDUS_LOG_INFO(LOG_CORE, "Measuring rear mirror with panning-origin attenuation");
    if (VerifySchedule(inoutSystem, play, MIRROR_STEPS, rear.AsView()) == false)
    {
        return false;
    }
    if (AreMeasurementsNear(front[MIRROR_NEUTRAL], rear[MIRROR_NEUTRAL]) == false ||
        AreMeasurementsNear(front[MIRROR_NEUTRAL], front[MIRROR_OVERRIDE]) == false ||
        AreMeasurementsNear(rear[MIRROR_NEUTRAL], rear[MIRROR_OVERRIDE]) == false ||
        front[MIRROR_RIGHT].GetRightFraction() >= rear[MIRROR_RIGHT].GetRightFraction() ||
        front[MIRROR_LEFT].GetRightFraction() <= rear[MIRROR_LEFT].GetRightFraction())
    {
        LUDUS_LOG_ERROR(LOG_CORE, "Mirrored bearings or the panning-origin override differ from the spatial contract");
        return false;
    }
    return true;
}
} // namespace sample::point_source
