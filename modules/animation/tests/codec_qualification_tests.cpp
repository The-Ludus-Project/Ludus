// A2 codec qualification on one rig: sustained motion against a short action between holds, and
// smooth motion against sharp direction reversals. Each clip reports its uncompressed reference
// size, cooked bytes, cook time, full-pose (random seek and sequential) and single-track decode
// time, and the worst hand-socket and toe error against the authored motion and the A1 reference
// sampler, including between keys, at hold boundaries and on both sides of every reversal, with
// the sign and magnitude error of the sampled point velocity.
//
// The paired clips follow issue 1178. Nicholas Frechette's "Animation Compression Library:
// Unreal 4 Integration" (https://nfrechette.github.io/2017/10/05/acl_in_ue4/, "The data") found
// mostly idle characters growing while one active character drove the savings, so rows are
// reported per clip before any total. Jason Goodhue's "Velocity-based compression of 3D
// rotation, translation, and scale animations for AAA video games" (SIGGRAPH 2020 Talks,
// §§2-6) motivates the reversal pair; Ludus measures the pinned ACL against it rather than
// adopting a velocity representation. Timings are informative; correctness gates are the
// error and velocity checks.

#include "codec_fixtures.hpp"

#include <ludus/animation/compressed_clip.hpp>
#include <ludus/animation/cook/compressed_clip_cook.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::animation;
using namespace ludus::animation::test;
namespace foundation = ludus::foundation;
namespace timing = ludus::foundation::time;

namespace
{
/// Codec error budget at the hand socket and toe against the A1 reference sampler, in meters.
constexpr float32 POINT_ERROR_BUDGET_METERS = 5e-4F;
/// Uniform probes per sample interval.
constexpr usize PROBES_PER_INTERVAL = 8;
/// Offsets probed on both sides of every hold boundary and reversal, in seconds.
constexpr float64 EDGE_OFFSETS_SECONDS[] = {1.0 / 960.0, 1.0 / 480.0, 1.0 / 240.0, 1.0 / 120.0};
/// Central-difference half step for point velocities, in seconds.
constexpr float64 VELOCITY_HALF_STEP_SECONDS = 1.0 / 960.0;
/// Speeds below this are holds: their direction is not compared, in meters per second.
constexpr float32 MOVING_SPEED_METERS_PER_SECOND = 0.05F;
/// Speed magnitude budget against the reference sampler, in meters per second.
constexpr float32 SPEED_ERROR_BUDGET_METERS_PER_SECOND = 0.5F;
/// Timed decode repetitions.
constexpr usize RANDOM_SEEKS = 4000;
constexpr usize SEQUENTIAL_PASSES = 16;
/// Ten float32 components per uncompressed reference sample.
constexpr usize REFERENCE_COMPONENTS = 10;
constexpr float64 MICROSECONDS_PER_SECOND = 1e6;
constexpr float64 MILLISECONDS_PER_SECOND = 1e3;
constexpr float64 MILLIMETERS_PER_METER = 1e3;

float64 GetElapsedSeconds(timing::Timestamp start)
{
    timing::Duration elapsed{};
    REQUIRE(timing::TryElapsed(start, timing::Now(), elapsed) == timing::TimeStatus::Ok);
    return timing::ToSeconds(elapsed);
}

const char* GetMotionName(AuthoredMotion motion)
{
    switch (motion)
    {
        case AuthoredMotion::Active:
            return "active";
        case AuthoredMotion::MostlyIdle:
            return "mostly-idle";
        case AuthoredMotion::Smooth:
            return "smooth";
        case AuthoredMotion::Reversal:
            return "reversal";
    }
    return "unknown";
}

/// Poses and scratch for one measurement.
struct PoseSet final
{
    LocalPose Authored;
    LocalPose Reference;
    LocalPose Decoded;
    ComponentPose Component;
};

PoseSet PreparePoses(const Skeleton& skeleton)
{
    PoseSet poses;
    REQUIRE(TryPrepareLocalPose(skeleton, poses.Authored) == AnimationStatus::Success);
    REQUIRE(TryPrepareLocalPose(skeleton, poses.Reference) == AnimationStatus::Success);
    REQUIRE(TryPrepareLocalPose(skeleton, poses.Decoded) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(skeleton, poses.Component) == AnimationStatus::Success);
    return poses;
}

/// Hand-socket and toe positions of the authored, reference and decoded poses at one time.
struct PointSample final
{
    math::Vector3 Authored[2]{};
    math::Vector3 Reference[2]{};
    math::Vector3 Decoded[2]{};
};

constexpr uint32 MEASURED_JOINTS[] = {RIG_HAND_SOCKET, RIG_TOE};

PointSample SamplePoints(const RigJoints& joints,
                         AuthoredMotion motion,
                         const Skeleton& skeleton,
                         const Clip& reference,
                         const CompressedClip& compressed,
                         CompressedClipDecoder& inoutDecoder,
                         PoseSet& inoutPoses,
                         float64 timeSeconds)
{
    for (uint32 joint = 0; joint < RIG_JOINT_COUNT; ++joint)
    {
        REQUIRE(inoutPoses.Authored.TrySetJoint(joint, EvaluateAuthoredJoint(joints, motion, joint, timeSeconds)) ==
                AnimationStatus::Success);
    }
    REQUIRE(TrySampleClip(reference, timeSeconds, inoutPoses.Reference) == AnimationStatus::Success);
    REQUIRE(inoutDecoder.TrySampleClip(compressed, timeSeconds, inoutPoses.Decoded) == AnimationStatus::Success);
    PointSample sample{};
    for (usize point = 0; point < 2; ++point)
    {
        const uint32 joint = MEASURED_JOINTS[point];
        sample.Authored[point] = EvaluateJointPosition(skeleton, inoutPoses.Authored, inoutPoses.Component, joint);
        sample.Reference[point] = EvaluateJointPosition(skeleton, inoutPoses.Reference, inoutPoses.Component, joint);
        sample.Decoded[point] = EvaluateJointPosition(skeleton, inoutPoses.Decoded, inoutPoses.Component, joint);
    }
    return sample;
}

/// Worst errors of one clip; index 0 is the hand socket and 1 the toe.
struct ErrorReport final
{
    float32 DecodedToReference[2]{};
    float32 DecodedToAuthored[2]{};
    float32 ReferenceToAuthored[2]{};
    float32 SpeedErrorToReference[2]{};
    float32 SpeedErrorToAuthored[2]{};
    usize DirectionFlipsToReference = 0;
    usize DirectionFlipsToAuthored = 0;
    usize ProbeCount = 0;
};

void Raise(float32& inoutWorst, float32 value)
{
    inoutWorst = value > inoutWorst ? value : inoutWorst;
}

foundation::Array<float64> MakeProbeTimes(AuthoredMotion motion)
{
    foundation::Array<float64> times;
    const usize uniform = static_cast<usize>(CODEC_CLIP_SAMPLE_COUNT - 1) * PROBES_PER_INTERVAL;
    for (usize probe = 0; probe <= uniform; ++probe)
    {
        REQUIRE(times.TryAdd(CODEC_CLIP_DURATION_SECONDS * static_cast<float64>(probe) /
                             static_cast<float64>(uniform)) == true);
    }
    foundation::Array<float64> edges;
    if (motion == AuthoredMotion::MostlyIdle)
    {
        REQUIRE(edges.TryAdd(IDLE_ACTION_BEGIN_SECONDS) == true);
        REQUIRE(edges.TryAdd(IDLE_ACTION_END_SECONDS) == true);
    }
    if (motion == AuthoredMotion::Smooth || motion == AuthoredMotion::Reversal)
    {
        // The smooth clip's extremes sit at the same times as the reversals.
        edges = GetReversalTimes();
    }
    for (const float64 edge : edges)
    {
        for (const float64 offset : EDGE_OFFSETS_SECONDS)
        {
            REQUIRE(times.TryAdd(edge - offset) == true);
            REQUIRE(times.TryAdd(edge + offset) == true);
        }
    }
    return times;
}

ErrorReport MeasureErrors(const RigJoints& joints,
                          AuthoredMotion motion,
                          const Skeleton& skeleton,
                          const Clip& reference,
                          const CompressedClip& compressed)
{
    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(RIG_TRACK_COUNT, decoder) == AnimationStatus::Success);
    PoseSet poses = PreparePoses(skeleton);
    ErrorReport report{};
    const float64 velocityScale = 0.5 / VELOCITY_HALF_STEP_SECONDS;
    for (const float64 time : MakeProbeTimes(motion))
    {
        if (time < VELOCITY_HALF_STEP_SECONDS || time > CODEC_CLIP_DURATION_SECONDS - VELOCITY_HALF_STEP_SECONDS)
        {
            continue;
        }
        ++report.ProbeCount;
        const PointSample now = SamplePoints(joints, motion, skeleton, reference, compressed, decoder, poses, time);
        const PointSample before = SamplePoints(joints,
                                                motion,
                                                skeleton,
                                                reference,
                                                compressed,
                                                decoder,
                                                poses,
                                                time - VELOCITY_HALF_STEP_SECONDS);
        const PointSample after = SamplePoints(joints,
                                               motion,
                                               skeleton,
                                               reference,
                                               compressed,
                                               decoder,
                                               poses,
                                               time + VELOCITY_HALF_STEP_SECONDS);
        for (usize point = 0; point < 2; ++point)
        {
            Raise(report.DecodedToReference[point], GetDistance(now.Decoded[point], now.Reference[point]));
            Raise(report.DecodedToAuthored[point], GetDistance(now.Decoded[point], now.Authored[point]));
            Raise(report.ReferenceToAuthored[point], GetDistance(now.Reference[point], now.Authored[point]));
            const float32 scale = static_cast<float32>(velocityScale);
            const math::Vector3 decodedVelocity = (after.Decoded[point] - before.Decoded[point]) * scale;
            const math::Vector3 referenceVelocity = (after.Reference[point] - before.Reference[point]) * scale;
            const math::Vector3 authoredVelocity = (after.Authored[point] - before.Authored[point]) * scale;
            Raise(report.SpeedErrorToReference[point],
                  math::Abs(math::Length(decodedVelocity) - math::Length(referenceVelocity)));
            Raise(report.SpeedErrorToAuthored[point],
                  math::Abs(math::Length(decodedVelocity) - math::Length(authoredVelocity)));
            if (math::Length(referenceVelocity) > MOVING_SPEED_METERS_PER_SECOND &&
                math::Dot(decodedVelocity, referenceVelocity) < 0)
            {
                ++report.DirectionFlipsToReference;
            }
            if (math::Length(authoredVelocity) > MOVING_SPEED_METERS_PER_SECOND &&
                math::Dot(decodedVelocity, authoredVelocity) < 0)
            {
                ++report.DirectionFlipsToAuthored;
            }
        }
    }
    return report;
}

/// Decode timings in microseconds per call.
struct TimingReport final
{
    float64 RandomSeekFullPose = 0;
    float64 SequentialFullPose = 0;
    float64 RandomSeekSingleTrack = 0;
    float64 SequentialSingleTrack = 0;
};

TimingReport MeasureDecodeTimes(const Skeleton& skeleton, const CompressedClip& compressed)
{
    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(RIG_TRACK_COUNT, decoder) == AnimationStatus::Success);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(skeleton, pose) == AnimationStatus::Success);
    math::TransformTRS hand{};
    // A fixed linear congruential sequence keeps the seek pattern identical across runs and hosts.
    constexpr uint64 LCG_MULTIPLIER = 6364136223846793005ULL;
    constexpr uint64 LCG_INCREMENT = 1442695040888963407ULL;
    constexpr uint64 LCG_FRACTION_SHIFT = 11;
    constexpr float64 LCG_FRACTION_SCALE = 1.0 / 9007199254740992.0; // 2^-53
    const auto makeSeekTimes = [&]() {
        foundation::Array<float64> times;
        uint64 state = 1;
        for (usize seek = 0; seek < RANDOM_SEEKS; ++seek)
        {
            state = state * LCG_MULTIPLIER + LCG_INCREMENT;
            REQUIRE(times.TryAdd(CODEC_CLIP_DURATION_SECONDS * static_cast<float64>(state >> LCG_FRACTION_SHIFT) *
                                 LCG_FRACTION_SCALE) == true);
        }
        return times;
    };
    const foundation::Array<float64> seeks = makeSeekTimes();
    usize failures = 0;
    TimingReport report{};

    timing::Timestamp start = timing::Now();
    for (const float64 seek : seeks)
    {
        failures += decoder.TrySampleClip(compressed, seek, pose) == AnimationStatus::Success ? 0 : 1;
    }
    report.RandomSeekFullPose = GetElapsedSeconds(start) * MICROSECONDS_PER_SECOND / static_cast<float64>(RANDOM_SEEKS);

    start = timing::Now();
    for (const float64 seek : seeks)
    {
        failures += decoder.TrySampleJoint(compressed, seek, RIG_HAND, hand) == AnimationStatus::Success ? 0 : 1;
    }
    report.RandomSeekSingleTrack =
        GetElapsedSeconds(start) * MICROSECONDS_PER_SECOND / static_cast<float64>(RANDOM_SEEKS);

    const usize sequentialSteps = SEQUENTIAL_PASSES * CODEC_CLIP_SAMPLE_COUNT;
    start = timing::Now();
    for (usize pass = 0; pass < SEQUENTIAL_PASSES; ++pass)
    {
        for (uint32 step = 0; step < CODEC_CLIP_SAMPLE_COUNT; ++step)
        {
            const float64 time = static_cast<float64>(step) / CODEC_CLIP_RATE_HERTZ;
            failures += decoder.TrySampleClip(compressed, time, pose) == AnimationStatus::Success ? 0 : 1;
        }
    }
    report.SequentialFullPose =
        GetElapsedSeconds(start) * MICROSECONDS_PER_SECOND / static_cast<float64>(sequentialSteps);

    start = timing::Now();
    for (usize pass = 0; pass < SEQUENTIAL_PASSES; ++pass)
    {
        for (uint32 step = 0; step < CODEC_CLIP_SAMPLE_COUNT; ++step)
        {
            const float64 time = static_cast<float64>(step) / CODEC_CLIP_RATE_HERTZ;
            failures += decoder.TrySampleJoint(compressed, time, RIG_HAND, hand) == AnimationStatus::Success ? 0 : 1;
        }
    }
    report.SequentialSingleTrack =
        GetElapsedSeconds(start) * MICROSECONDS_PER_SECOND / static_cast<float64>(sequentialSteps);
    REQUIRE(failures == 0);
    return report;
}

/// Cook one clip with settings and report its row; returns the cooked package bytes.
usize QualifyClip(const RigJoints& joints,
                  const Skeleton& rig,
                  AuthoredMotion motion,
                  const char* profileName,
                  const cook::CompressedClipCookSettings& settings)
{
    const RigClipSource source = MakeRigClipSource(joints, motion);
    const Clip reference = PrepareRigClip(source, rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    foundation::Array<foundation::uint8> package;
    cook::CompressedClipCookResult cooked{};
    const timing::Timestamp cookStart = timing::Now();
    REQUIRE(cook::TryCookCompressedClip(reference, rig, settings, package, cooked) == AnimationStatus::Success);
    const float64 cookMilliseconds = GetElapsedSeconds(cookStart) * MILLISECONDS_PER_SECOND;
    const CompressedClip compressed = AdmitPackage(package, rig);
    const ErrorReport errors = MeasureErrors(joints, motion, rig, reference, compressed);
    const TimingReport timing = MeasureDecodeTimes(rig, compressed);
    const usize referenceBytes =
        RIG_TRACK_COUNT * static_cast<usize>(CODEC_CLIP_SAMPLE_COUNT) * REFERENCE_COMPONENTS * sizeof(float32);
    const auto millimeters = [](float32 meters) { return static_cast<float64>(meters) * MILLIMETERS_PER_METER; };
    WARN("A2 row | clip "
         << GetMotionName(motion) << " | profile " << profileName << " | reference bytes " << referenceBytes
         << " | package bytes " << cooked.PackageBytes << " | payload bytes " << cooked.PayloadBytes << " | cook ms "
         << cookMilliseconds << " | full-pose us seek " << timing.RandomSeekFullPose << " sequential "
         << timing.SequentialFullPose << " | single-track us seek " << timing.RandomSeekSingleTrack << " sequential "
         << timing.SequentialSingleTrack << " | hand/toe mm vs A1 " << millimeters(errors.DecodedToReference[0])
         << " / " << millimeters(errors.DecodedToReference[1]) << " | vs authored "
         << millimeters(errors.DecodedToAuthored[0]) << " / " << millimeters(errors.DecodedToAuthored[1])
         << " (A1 vs authored " << millimeters(errors.ReferenceToAuthored[0]) << " / "
         << millimeters(errors.ReferenceToAuthored[1]) << ") | speed error m/s vs A1 "
         << errors.SpeedErrorToReference[0] << " / " << errors.SpeedErrorToReference[1] << " vs authored "
         << errors.SpeedErrorToAuthored[0] << " / " << errors.SpeedErrorToAuthored[1] << " | direction flips vs A1 "
         << errors.DirectionFlipsToReference << " vs authored " << errors.DirectionFlipsToAuthored << " | probes "
         << errors.ProbeCount);
    CAPTURE(GetMotionName(motion), profileName);
    REQUIRE(errors.DecodedToReference[0] <= POINT_ERROR_BUDGET_METERS);
    REQUIRE(errors.DecodedToReference[1] <= POINT_ERROR_BUDGET_METERS);
    REQUIRE(errors.DirectionFlipsToReference == 0);
    REQUIRE(errors.SpeedErrorToReference[0] <= SPEED_ERROR_BUDGET_METERS_PER_SECOND);
    REQUIRE(errors.SpeedErrorToReference[1] <= SPEED_ERROR_BUDGET_METERS_PER_SECOND);
    return cooked.PackageBytes;
}
} // namespace

TEST_CASE("Qualify the default cook on active and mostly idle motion", "[animation][codec][qualification]")
{
    const RigJoints joints = MakeRigJoints();
    const Skeleton rig = PrepareRig(joints);
    for (const format::CompressedClipLevel level :
         {format::CompressedClipLevel::Medium, format::CompressedClipLevel::High})
    {
        const char* profile = level == format::CompressedClipLevel::Medium ? "default-medium" : "high";
        const usize active = QualifyClip(joints, rig, AuthoredMotion::Active, profile, { .Level = level });
        const usize idle = QualifyClip(joints, rig, AuthoredMotion::MostlyIdle, profile, { .Level = level });
        WARN("A2 combined | profile " << profile << " | active + mostly-idle package bytes " << active + idle);
        // Long exact holds cost ACL nothing per held sample, so the idle clip must cook smaller.
        REQUIRE(idle < active);
    }
}

TEST_CASE("Qualify compression error through velocity reversals", "[animation][codec][qualification]")
{
    const RigJoints joints = MakeRigJoints();
    const Skeleton rig = PrepareRig(joints);
    const usize smooth = QualifyClip(joints, rig, AuthoredMotion::Smooth, "default-medium", {});
    const usize reversal = QualifyClip(joints, rig, AuthoredMotion::Reversal, "default-medium", {});
    WARN("A2 combined | profile default-medium | smooth + reversal package bytes " << smooth + reversal);
}
