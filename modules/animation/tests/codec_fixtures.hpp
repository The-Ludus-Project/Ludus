#pragma once

// Shared fixtures for the A2 compressed clip tests: a twelve-joint humanoid rig in meters with a
// hand socket and a toe, analytic authored motions, and helpers that cook, admit and measure.

#include "skeleton_fixtures.hpp"

#include <ludus/animation/clip.hpp>
#include <ludus/animation/compressed_clip.hpp>
#include <ludus/animation/cook/compressed_clip_cook.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::animation::test
{
using foundation::float64;

inline constexpr uint64 RIG_AUTHORING_ID = 0xA2;
inline constexpr usize RIG_JOINT_COUNT = 12;
/// Joint indices of the measured points.
inline constexpr uint32 RIG_PELVIS = 0;
inline constexpr uint32 RIG_CHEST = 2;
inline constexpr uint32 RIG_HAND = 5;
inline constexpr uint32 RIG_HAND_SOCKET = 6;
inline constexpr uint32 RIG_FOOT = 10;
inline constexpr uint32 RIG_TOE = 11;
/// The hand socket is untracked: it rides on the hand at its rest offset.
inline constexpr usize RIG_TRACK_COUNT = RIG_JOINT_COUNT - 1;

inline constexpr float64 CODEC_CLIP_DURATION_SECONDS = 4;
inline constexpr float64 CODEC_CLIP_RATE_HERTZ = 60;
inline constexpr uint32 CODEC_CLIP_SAMPLE_COUNT = 241;

using RigJoints = foundation::StaticArray<SkeletonJointRecord, RIG_JOINT_COUNT>;

/// Pelvis, spine, chest, upper arm, forearm, hand, hand socket, head, thigh, shin, foot, toe.
inline RigJoints MakeRigJoints()
{
    const math::Quaternion identity = math::QuaternionIdentity();
    const math::Vector3 unit{1, 1, 1};
    return RigJoints{{
        {
            .JointId = 1,
            .ParentIndex = NO_PARENT_JOINT,
            .SubtreeEnd = 12,
            .RestLocal = MakeTransform({0, 1, 0}, identity, unit),
        },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 8, .RestLocal = MakeTransform({0, 0.2F, 0}, identity, unit) },
        {
            .JointId = 3,
            .ParentIndex = 1,
            .SubtreeEnd = 8,
            .RestLocal = MakeTransform({0, 0.25F, 0}, MakeRotation({1, 0, 0}, 0.1F), unit),
        },
        {
            .JointId = 4,
            .ParentIndex = 2,
            .SubtreeEnd = 7,
            .RestLocal = MakeTransform({0.2F, 0.15F, 0}, MakeRotation({0, 0, 1}, -1.2F), unit),
        },
        {
            .JointId = 5,
            .ParentIndex = 3,
            .SubtreeEnd = 7,
            .RestLocal = MakeTransform({0.3F, 0, 0}, MakeRotation({0, 1, 0}, 0.4F), unit),
        },
        { .JointId = 6, .ParentIndex = 4, .SubtreeEnd = 7, .RestLocal = MakeTransform({0.28F, 0, 0}, identity, unit) },
        {
            .JointId = 7,
            .ParentIndex = 5,
            .SubtreeEnd = 7,
            .RestLocal = MakeTransform({0.1F, 0, 0.03F}, MakeRotation({1, 0, 0}, 0.3F), unit),
        },
        { .JointId = 8, .ParentIndex = 2, .SubtreeEnd = 8, .RestLocal = MakeTransform({0, 0.3F, 0}, identity, unit) },
        {
            .JointId = 9,
            .ParentIndex = 0,
            .SubtreeEnd = 12,
            .RestLocal = MakeTransform({0.1F, -0.1F, 0}, identity, unit),
        },
        {
            .JointId = 10,
            .ParentIndex = 8,
            .SubtreeEnd = 12,
            .RestLocal = MakeTransform({0, -0.45F, 0}, MakeRotation({1, 0, 0}, 0.05F), unit),
        },
        {
            .JointId = 11,
            .ParentIndex = 9,
            .SubtreeEnd = 12,
            .RestLocal = MakeTransform({0, -0.45F, 0}, identity, unit),
        },
        {
            .JointId = 12,
            .ParentIndex = 10,
            .SubtreeEnd = 12,
            .RestLocal = MakeTransform({0, -0.05F, 0.15F}, identity, unit),
        },
    }};
}

inline Skeleton PrepareRig(const RigJoints& joints)
{
    Skeleton skeleton;
    REQUIRE(TryPrepareSkeleton(
                {
                    .Identity = { .AuthoringId = RIG_AUTHORING_ID, .Revision = 1 },
                    .MetersPerUnit = 1,
                    .Joints = {joints.GetData(), joints.GetSize()},
                },
                {},
                skeleton) == AnimationStatus::Success);
    return skeleton;
}

/// Authored motion patterns, all on the same rig, duration, rate and comparable ranges.
enum class AuthoredMotion : foundation::uint8
{
    Active,     ///< Sustained fast articulated motion (2 Hz) over the whole clip.
    MostlyIdle, ///< A 0.5 s action between exact rest holds of 1.75 s each.
    Smooth,     ///< Slow sinusoidal rotation, translation and scale (0.5 Hz).
    Reversal,   ///< The same ranges as Smooth with sharp, repeatable direction reversals.
};

inline constexpr float64 IDLE_ACTION_BEGIN_SECONDS = 1.75;
inline constexpr float64 IDLE_ACTION_END_SECONDS = 2.25;
inline constexpr float64 ACTIVE_FREQUENCY_HERTZ = 2;
inline constexpr float64 SLOW_FREQUENCY_HERTZ = 0.5;
/// Reversal phase offset: reversals then fall between keys (60 Hz keys, 0.5 Hz triangle).
inline constexpr float64 REVERSAL_PHASE_SECONDS = 0.0037;

/// Unit waveform of a motion pattern at a time, in [-1, 1].
inline float64 EvaluateWave(AuthoredMotion motion, float64 timeSeconds, float64 phase)
{
    constexpr float64 TAU = 2 * math::kPi;
    switch (motion)
    {
        case AuthoredMotion::Active:
            return math::Sin(TAU * ACTIVE_FREQUENCY_HERTZ * timeSeconds + phase);
        case AuthoredMotion::MostlyIdle: {
            if (timeSeconds <= IDLE_ACTION_BEGIN_SECONDS || timeSeconds >= IDLE_ACTION_END_SECONDS)
            {
                return 0;
            }
            // One full fast swing that starts and ends at rest: the hold boundaries are kinks in velocity.
            const float64 local =
                (timeSeconds - IDLE_ACTION_BEGIN_SECONDS) / (IDLE_ACTION_END_SECONDS - IDLE_ACTION_BEGIN_SECONDS);
            return math::Sin(TAU * local) * (phase >= 0 ? 1.0 : -1.0);
        }
        case AuthoredMotion::Smooth:
            return math::Sin(TAU * SLOW_FREQUENCY_HERTZ * (timeSeconds + REVERSAL_PHASE_SECONDS) + phase);
        case AuthoredMotion::Reversal: {
            // Triangle wave with the sinusoid's period and peaks: linear ramps, instant reversals.
            const float64 cycles = SLOW_FREQUENCY_HERTZ * (timeSeconds + REVERSAL_PHASE_SECONDS) + phase / TAU + 0.25;
            const float64 fraction = cycles - math::Floor(cycles);
            return fraction < 0.5 ? 4 * fraction - 1 : 3 - 4 * fraction;
        }
    }
    return 0;
}

/// Times of the triangle wave's reversals inside the clip, for probing both sides.
inline foundation::Array<float64> GetReversalTimes()
{
    foundation::Array<float64> times;
    // Peaks of the triangle wave occur where its phase fraction is 0 or 0.5.
    for (foundation::int64 half = -1;
         half < 2 * static_cast<foundation::int64>(CODEC_CLIP_DURATION_SECONDS * SLOW_FREQUENCY_HERTZ) + 2;
         ++half)
    {
        const float64 time = (0.5 * static_cast<float64>(half) - 0.25) / SLOW_FREQUENCY_HERTZ - REVERSAL_PHASE_SECONDS;
        if (time > 0 && time < CODEC_CLIP_DURATION_SECONDS)
        {
            REQUIRE(times.TryAdd(time) == true);
        }
    }
    return times;
}

/// Per-joint authored rotation axis and amplitude, translation and scale ranges.
struct JointMotion final
{
    math::Vector3 Axis{1, 0, 0};
    float32 AngleRadians = 0;
    math::Vector3 TranslationRange{0, 0, 0};
    float32 ScaleRange = 0;
    float64 Phase = 0;
};

inline JointMotion GetJointMotion(uint32 joint)
{
    switch (joint)
    {
        case RIG_PELVIS:
            return
            {
                .Axis = {0, 1, 0},
                .AngleRadians = 0.3F,
                .TranslationRange = {0.02F, 0.04F, 0.03F},
                .ScaleRange = 0,
                .Phase = 0,
            };
        case 1:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.25F,
                .TranslationRange = {0, 0.01F, 0},
                .ScaleRange = 0,
                .Phase = 0.3,
            };
        case RIG_CHEST:
            return
            {
                .Axis = {0, 0, 1},
                .AngleRadians = 0.2F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0.04F,
                .Phase = 0.6,
            };
        case 3:
            return
            {
                .Axis = {0, 0, 1},
                .AngleRadians = 0.9F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 0.9,
            };
        case 4:
            return
            {
                .Axis = {0, 1, 0},
                .AngleRadians = 1.1F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 1.2,
            };
        case RIG_HAND:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.7F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 1.5,
            };
        case 7:
            return
            {
                .Axis = {0, 1, 0},
                .AngleRadians = 0.4F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 1.8,
            };
        case 8:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.8F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 2.1,
            };
        case 9:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.9F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 2.4,
            };
        case RIG_FOOT:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.5F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 2.7,
            };
        case RIG_TOE:
            return
            {
                .Axis = {1, 0, 0},
                .AngleRadians = 0.6F,
                .TranslationRange = {0, 0, 0},
                .ScaleRange = 0,
                .Phase = 3.0,
            };
        default:
            return {};
    }
}

/// The authored (analytic) local value of a joint: its rest value with the pattern's offsets.
inline math::TransformTRS
EvaluateAuthoredJoint(const RigJoints& joints,
                      AuthoredMotion motion,
                      uint32 joint, // NOLINT(bugprone-easily-swappable-parameters): index, seconds
                      float64 timeSeconds)
{
    const JointMotion pattern = GetJointMotion(joint);
    const math::TransformTRS& rest = joints[joint].RestLocal;
    const float64 wave = EvaluateWave(motion, timeSeconds, pattern.Phase);
    if (wave == 0 || joint == RIG_HAND_SOCKET)
    {
        return rest; // Exact holds compare bit for bit with the rest default.
    }
    const float32 amount = static_cast<float32>(wave);
    math::TransformTRS value = rest;
    value.Rotation = rest.Rotation * MakeRotation(pattern.Axis, pattern.AngleRadians * amount);
    value.Translation = rest.Translation + pattern.TranslationRange * amount;
    const float32 scale = 1 + pattern.ScaleRange * amount;
    value.Scale = {scale, scale, scale};
    return value;
}

/// Backing storage of a rig clip package.
struct RigClipSource final
{
    foundation::StaticArray<uint64, RIG_TRACK_COUNT> TrackJointIds{};
    foundation::Array<math::TransformTRS> Samples;
};

/// Track order: every rig joint except the socket, in skeleton order.
inline uint32 GetTrackJoint(usize track)
{
    return track < RIG_HAND_SOCKET ? static_cast<uint32>(track) : static_cast<uint32>(track + 1);
}

inline RigClipSource MakeRigClipSource(const RigJoints& joints, AuthoredMotion motion)
{
    RigClipSource source{};
    for (usize track = 0; track < RIG_TRACK_COUNT; ++track)
    {
        source.TrackJointIds[track] = joints[GetTrackJoint(track)].JointId;
    }
    REQUIRE(source.Samples.TryResize(static_cast<usize>(CODEC_CLIP_SAMPLE_COUNT) * RIG_TRACK_COUNT) == true);
    for (uint32 sample = 0; sample < CODEC_CLIP_SAMPLE_COUNT; ++sample)
    {
        const float64 time = static_cast<float64>(sample) / CODEC_CLIP_RATE_HERTZ;
        for (usize track = 0; track < RIG_TRACK_COUNT; ++track)
        {
            source.Samples[sample * RIG_TRACK_COUNT + track] =
                EvaluateAuthoredJoint(joints, motion, GetTrackJoint(track), time);
        }
    }
    return source;
}

inline Clip
PrepareRigClip(const RigClipSource& source, const Skeleton& skeleton, ClipWrapMode wrapMode, float64 duration)
{
    Clip clip;
    REQUIRE(TryPrepareClip(
                {
                    .Identity = { .AuthoringId = RIG_AUTHORING_ID, .Revision = 1 },
                    .DurationSeconds = duration,
                    .SampleRateHertz = CODEC_CLIP_RATE_HERTZ,
                    .SampleCount = CODEC_CLIP_SAMPLE_COUNT,
                    .WrapMode = wrapMode,
                    .TrackJointIds = {source.TrackJointIds.GetData(), source.TrackJointIds.GetSize()},
                    .Samples = {source.Samples.GetData(), source.Samples.GetSize()},
                    .Events = {},
                    .RootMode = RootMotionMode::None,
                    .RootSamples = {},
                    .RootEnd = {},
                    .RootReferenceOffset = {},
                },
                skeleton,
                {},
                clip) == AnimationStatus::Success);
    return clip;
}

inline foundation::Array<foundation::uint8>
CookPackage(const Clip& clip, const Skeleton& skeleton, const cook::CompressedClipCookSettings& settings = {})
{
    foundation::Array<foundation::uint8> package;
    cook::CompressedClipCookResult result{};
    REQUIRE(cook::TryCookCompressedClip(clip, skeleton, settings, package, result) == AnimationStatus::Success);
    REQUIRE(result.PackageBytes == package.GetSize());
    return package;
}

inline CompressedClip AdmitPackage(const foundation::Array<foundation::uint8>& package, const Skeleton& skeleton)
{
    CompressedClip compressed;
    REQUIRE(TryPrepareCompressedClip({package.GetData(), package.GetSize()}, skeleton, {}, compressed) ==
            AnimationStatus::Success);
    return compressed;
}

/// Component-space position of one joint for a local pose.
inline math::Vector3
EvaluateJointPosition(const Skeleton& skeleton, const LocalPose& local, ComponentPose& inoutComponent, uint32 joint)
{
    REQUIRE(TryEvaluateComponentPose(skeleton, local, inoutComponent) == AnimationStatus::Success);
    return inoutComponent.GetJoints()[joint].Translation;
}

inline float32 GetDistance(math::Vector3 left, math::Vector3 right)
{
    return math::Length(left - right);
}
} // namespace ludus::animation::test
