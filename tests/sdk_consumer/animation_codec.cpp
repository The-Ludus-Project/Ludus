// Installed A2 codec path: cook a reference clip with Ludus::AnimationCook, admit the LACL package
// with Ludus::Animation, then seek, play sequentially and decode one track. The native SDK consumer
// and the Wasm consumer (animation_web) both run this function with exceptions disabled.

#include <ludus/animation/clip.hpp>
#include <ludus/animation/compressed_clip.hpp>
#include <ludus/animation/cook/compressed_clip_cook.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace
{
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

constexpr uint32 SAMPLE_COUNT = 61;
constexpr float64 SAMPLE_RATE_HERTZ = 30;
constexpr usize TRACK_COUNT = 2;
/// Largest accepted local translation or rotation component difference from the reference sampler.
constexpr float32 LOCAL_TOLERANCE = 2e-3F;

bool IsNear(const math::TransformTRS& left, const math::TransformTRS& right) noexcept
{
    const float32 differences[] = {
        left.Translation.X - right.Translation.X,
        left.Translation.Y - right.Translation.Y,
        left.Translation.Z - right.Translation.Z,
        left.Rotation.X - right.Rotation.X,
        left.Rotation.Y - right.Rotation.Y,
        left.Rotation.Z - right.Rotation.Z,
        left.Rotation.W - right.Rotation.W,
    };
    for (const float32 difference : differences)
    {
        if (math::Abs(difference) > LOCAL_TOLERANCE)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool ExerciseInstalledAnimationCodec() noexcept
{
    using namespace ludus::animation;
    const ludus::foundation::StaticArray<SkeletonJointRecord, 3> joints{{
        { .JointId = 1, .ParentIndex = NO_PARENT_JOINT, .SubtreeEnd = 3, .RestLocal = { .Translation = {0, 1, 0} } },
        { .JointId = 2, .ParentIndex = 0, .SubtreeEnd = 3, .RestLocal = { .Translation = {0, 0.5F, 0} } },
        { .JointId = 3, .ParentIndex = 1, .SubtreeEnd = 3, .RestLocal = { .Translation = {0.4F, 0, 0} } },
    }};
    Skeleton skeleton;
    if (TryPrepareSkeleton(
            {
                .Identity = { .AuthoringId = 2, .Revision = 1 },
                .MetersPerUnit = 1,
                .Joints = {joints.GetData(), joints.GetSize()},
            },
            {},
            skeleton) != AnimationStatus::Success)
    {
        return false;
    }
    // Joints 2 and 3 swing about Z; joint 3 keeps its rest translation, so ACL stores it as a default.
    const ludus::foundation::StaticArray<uint64, TRACK_COUNT> trackJointIds{{2, 3}};
    ludus::foundation::Array<math::TransformTRS> samples;
    if (samples.TryResize(SAMPLE_COUNT * TRACK_COUNT) == false)
    {
        return false;
    }
    for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        const float32 phase = static_cast<float32>(sample) / static_cast<float32>(SAMPLE_COUNT - 1);
        for (usize track = 0; track < TRACK_COUNT; ++track)
        {
            math::Quaternion rotation{};
            const float32 angle = 0.8F * math::Sin(2 * math::kPiF * phase + static_cast<float32>(track));
            if (math::TryFromAxisAngle({0, 0, 1}, angle, rotation) != math::MathStatus::Success)
            {
                return false;
            }
            samples[sample * TRACK_COUNT + track] =
            {
                .Translation = joints[track + 1].RestLocal.Translation,
                .Rotation = rotation,
            };
        }
    }
    Clip clip;
    if (TryPrepareClip(
            {
                .Identity = { .AuthoringId = 3, .Revision = 1 },
                .DurationSeconds = static_cast<float64>(SAMPLE_COUNT - 1) / SAMPLE_RATE_HERTZ,
                .SampleRateHertz = SAMPLE_RATE_HERTZ,
                .SampleCount = SAMPLE_COUNT,
                .WrapMode = ClipWrapMode::Clamp,
                .TrackJointIds = {trackJointIds.GetData(), trackJointIds.GetSize()},
                .Samples = {samples.GetData(), samples.GetSize()},
            },
            skeleton,
            {},
            clip) != AnimationStatus::Success)
    {
        return false;
    }
    ludus::foundation::Array<ludus::foundation::uint8> package;
    cook::CompressedClipCookResult cooked{};
    CompressedClip compressed;
    CompressedClipDecoder decoder;
    if (cook::TryCookCompressedClip(clip, skeleton, {}, package, cooked) != AnimationStatus::Success ||
        TryPrepareCompressedClip({package.GetData(), package.GetSize()}, skeleton, {}, compressed) !=
            AnimationStatus::Success ||
        TryPrepareCompressedClipDecoder(compressed.GetTrackCount(), decoder) != AnimationStatus::Success)
    {
        return false;
    }
    // A truncated package is rejected before decode and keeps the published generation.
    if (TryPrepareCompressedClip({package.GetData(), package.GetSize() - 1}, skeleton, {}, compressed) !=
            AnimationStatus::MalformedPackage ||
        compressed.GetSourceFingerprint() != clip.GetFingerprint())
    {
        return false;
    }
    LocalPose reference;
    LocalPose decoded;
    if (TryPrepareLocalPose(skeleton, reference) != AnimationStatus::Success ||
        TryPrepareLocalPose(skeleton, decoded) != AnimationStatus::Success)
    {
        return false;
    }
    // Sequential playback at twice the sample rate, then seeks backwards across the clip.
    const float64 duration = clip.GetDurationSeconds();
    for (uint32 step = 0; step <= 2 * (SAMPLE_COUNT - 1) + 8; ++step)
    {
        const float64 sequential = static_cast<float64>(step) / (2 * SAMPLE_RATE_HERTZ);
        const float64 time =
            step <= 2 * (SAMPLE_COUNT - 1) ? sequential : duration * 0.37 * static_cast<float64>(step % 3);
        if (TrySampleClip(clip, time, reference) != AnimationStatus::Success ||
            decoder.TrySampleClip(compressed, time, decoded) != AnimationStatus::Success)
        {
            return false;
        }
        for (uint32 joint = 0; joint < 3; ++joint)
        {
            math::TransformTRS single{};
            if (decoder.TrySampleJoint(compressed, time, joint, single) != AnimationStatus::Success ||
                IsNear(decoded.GetJoints()[joint], reference.GetJoints()[joint]) == false ||
                IsNear(single, decoded.GetJoints()[joint]) == false)
            {
                return false;
            }
        }
    }
    return cooked.PackageBytes == package.GetSize() &&
           cooked.PackageBytes < SAMPLE_COUNT * TRACK_COUNT * sizeof(math::TransformTRS);
}
