#include <ludus/content/procedural/character/human_motion.h>

#include "human_rig_test_support.h"

#include <ludus/animation/pose.hpp>

namespace
{
using namespace ludus::content::procedural;
using namespace ludus::content::procedural::human_test;
using ludus::animation::AnimationStatus;
using ludus::content::Bytes;
using ludus::foundation::Array;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::math::Abs;
using ludus::foundation::math::Affine3;
using ludus::foundation::math::Max;
using ludus::foundation::math::Min;

/// Float32 pose, palette and skinning error against the float64 oracle on a two-metre body.
constexpr float64 SKINNING_METRES = 5e-6;
/// Difference between the evaluation and the test's own measurements.
constexpr float64 MEASUREMENT_METRES = 1e-6;
/// Matched times: two per authored walk sample and one per authored reach sample.
constexpr uint32 MATCHED_TIMES = 65;
constexpr uint64 LEFT_GRIP_ID = 104;
constexpr usize LEFT_GRIP = 3;
constexpr usize LEFT_SOLE = 5;
constexpr usize LEFT_ELBOW_LOOP = 0;

constexpr std::string_view MUSCULAR = R"({"schema":1,"controls":{"muscularity":0.8},"measurements":{}})";

/// One second at one sample per second: rest, then the left knee bent a quarter turn towards its pole's back.
constexpr std::string_view KNEE_BEND =
    R"({"schema":1,"motion":"test/knee-bend","revision":1,"clipId":900,"rig":"ludus/neutral-adult/rig",)"
    R"("rigRevision":1,"attribution":"Test","license":"Test","wrap":"clamp","durationSeconds":1,)"
    R"("sampleRateHertz":1,"travel":[0,0.5],"contacts":[],"trackOrder":["left-knee"],)"
    R"("rootOffsets":[[0,0,0],[0,-0.25,0]],)"
    R"("tracks":{"left-knee":[[0,0,0,1],[-0.70710678,0,0,0.70710678]]}})";

/// The oracle's pose of a clip at a time, interpolated from its public samples in float64.
Array<TransformTRS> SampleLocals(const HumanRig& rig, const HumanClip& clip, float64 time)
{
    Array<TransformTRS> locals = ReadRest(rig.Skeleton);
    const usize trackCount = clip.Clip.GetTrackCount();
    const usize sampleCount = clip.Clip.GetSampleCount();
    const float64 position = time * clip.Clip.GetSampleRateHertz();
    const usize first = Min(static_cast<usize>(position), sampleCount - 1);
    const bool isLooping = clip.Clip.GetWrapMode() == ludus::animation::ClipWrapMode::Loop;
    const usize wrapped = isLooping == true ? 0 : sampleCount - 1;
    const usize second = first + 1 < sampleCount ? first + 1 : wrapped;
    const float32 fraction = static_cast<float32>(position - static_cast<float64>(first));
    for (usize t = 0; t < trackCount; ++t)
    {
        uint32 joint = 0;
        REQUIRE(rig.Skeleton.TryFindJointIndex(clip.Clip.GetTrackJointIds()[t], joint) == AnimationStatus::Success);
        const TransformTRS& from = clip.Clip.GetSamples()[(first * trackCount) + t];
        const TransformTRS& to = clip.Clip.GetSamples()[(second * trackCount) + t];
        locals[joint].Translation = from.Translation + ((to.Translation - from.Translation) * fraction);
        locals[joint].Rotation = SlerpShortest(from.Rotation, to.Rotation, fraction);
    }
    return locals;
}

/// What the test measures without the evaluation's code.
struct OracleResult final
{
    float64 SkinningError = 0;
    float64 LeftSoleSlip = 0;
    float64 LeftGripDrift = 0;
    float64 LeftElbowMinimum = 1;
};

Vector3d ComputeAnchor(const Array<Vector3d>& skinned, const HumanSocket& socket)
{
    Vector3d sum;
    for (usize i = 0; i < socket.VertexCount; ++i)
    {
        sum = sum + skinned[socket.Vertices[i]];
    }
    return sum * (1 / static_cast<float64>(socket.VertexCount));
}

float64 MeasurePerimeter(const HumanJointLoop& loop, const Array<Vector3d>& points)
{
    float64 perimeter = 0;
    for (usize i = 0; i < loop.Vertices.GetSize(); ++i)
    {
        perimeter += Distance(points[loop.Vertices[i]], points[loop.Vertices[(i + 1) % loop.Vertices.GetSize()]]);
    }
    return perimeter;
}

// Skin every level at the matched times with the oracle and compare each vertex with Animation's palettes.
OracleResult MeasureWithOracle(const HumanRig& rig, const HumanClip& clip)
{
    OracleResult result;
    const Array<Rigid> rest = ComposePose(rig.Skeleton, ReadRest(rig.Skeleton));
    ludus::animation::LocalPose local;
    ludus::animation::ComponentPose component;
    REQUIRE(TryPrepareLocalPose(rig.Skeleton, local) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(rig.Skeleton, component) == AnimationStatus::Success);
    Array<Vector3d> bind;
    for (const Vector3& position : rig.Levels[FULL_LEVEL].Positions)
    {
        bind.Add(Widen(position));
    }
    const HumanSocket& sole = rig.Sockets[LEFT_SOLE];
    const HumanSocket& grip = rig.Sockets[LEFT_GRIP];
    const HumanJointLoop& elbow = rig.Loops[LEFT_ELBOW_LOOP];
    Vector3d soleStart;
    bool hasSoleStart = false;
    for (uint32 i = 0; i < MATCHED_TIMES; ++i)
    {
        const float64 time =
            clip.Clip.GetDurationSeconds() * static_cast<float64>(i) / static_cast<float64>(MATCHED_TIMES - 1);
        const Array<Rigid> pose = ComposePose(rig.Skeleton, SampleLocals(rig, clip, time));
        REQUIRE(TrySampleClip(clip.Clip, time, local) == AnimationStatus::Success);
        REQUIRE(TryEvaluateComponentPose(rig.Skeleton, local, component) == AnimationStatus::Success);
        Array<Vector3d> full;
        for (const HumanSkinLevel& level : rig.Levels)
        {
            Array<Affine3> palette;
            Array<Vector3> skinned;
            palette.Resize(level.Binding.GetPaletteSize());
            skinned.Resize(level.Positions.GetSize());
            REQUIRE(TryComputeSkinningPalette(level.Binding, component, palette) == AnimationStatus::Success);
            REQUIRE(TrySkinHumanLevel(level, palette, skinned) == true);
            for (usize v = 0; v < skinned.GetSize(); ++v)
            {
                const Vector3d expected = SkinVertex(level, rest, v, pose);
                result.SkinningError = Max(result.SkinningError, Distance(Widen(skinned[v]), expected));
                if (level.Level.View() == "full")
                {
                    full.Add(expected);
                }
            }
        }
        // Each socket moves rigidly with its joint; its anchor vertices show how far the skin leaves it.
        const Vector3d gripAnchor = MovePoint(pose[grip.Joint], MoveBack(rest[grip.Joint], ComputeAnchor(bind, grip)));
        result.LeftGripDrift = Max(result.LeftGripDrift, Distance(gripAnchor, ComputeAnchor(full, grip)));
        result.LeftElbowMinimum =
            Min(result.LeftElbowMinimum, MeasurePerimeter(elbow, full) / MeasurePerimeter(elbow, bind));
        // The first authored contact of the walk holds the left sole; upper-body motions have no contact.
        if (clip.Contacts.IsEmpty() == false && clip.Contacts[0].SocketId == sole.SocketId &&
            time <= clip.Contacts[0].EndSeconds)
        {
            const Vector3d travel = Widen(clip.Clip.GetRootEnd().Translation) * (time / clip.Clip.GetDurationSeconds());
            const Vector3d world = MovePoint(pose[sole.Joint], Widen(sole.Local.Translation)) + travel;
            soleStart = hasSoleStart == true ? soleStart : world;
            hasSoleStart = true;
            result.LeftSoleSlip = Max(result.LeftSoleSlip, Distance(world, soleStart));
        }
    }
    return result;
}

struct MotionFixture : RigFixture
{
    RigCook Neutral;
    RigCook HeldOut;
    HumanClip Clip;
    HumanClipOutcome Outcome = HumanClipOutcome::Reused;
    HumanMotionReport Report;

    MotionFixture()
    {
        Build(Neutral, "neutral");
        Build(HeldOut, "held-out");
    }

    GenerationStatus Cook(std::string_view motion, const HumanRig& rig)
    {
        return TryCookHumanClip(Borrow(motion), rig, Clip, Outcome, Report);
    }

    // A rejected motion leaves the accepted clip and outcome unchanged.
    void CheckRejected(std::string_view motion, GenerationStatus expected, HumanMotionIssue issue)
    {
        const ludus::foundation::Fingerprint128 fingerprint = Clip.Clip.GetFingerprint();
        const GenerationDigest source = Clip.Source;
        const HumanClipOutcome outcome = Outcome;
        CHECK(Cook(motion, Neutral.Rig) == expected);
        CHECK(Report.Issue == issue);
        CHECK(Clip.Clip.GetFingerprint() == fingerprint);
        CHECK(Clip.Source == source);
        CHECK(Outcome == outcome);
    }
};
} // namespace

TEST_CASE_METHOD(MotionFixture, "A compatible clip is reused and changed rest transforms cook a new one")
{
    const Bytes walk = ReadMotion("walk");
    REQUIRE(Cook(View(walk), Neutral.Rig) == GenerationStatus::Success);
    CHECK(Outcome == HumanClipOutcome::Cooked);
    CHECK(Clip.Motion.View() == "ludus/neutral-adult/walk");
    const ludus::foundation::Fingerprint128 neutral = Clip.Clip.GetFingerprint();
    CHECK(Clip.Clip.GetSkeletonCompatibility() == Neutral.Rig.Skeleton.GetCompatibility());

    // Muscularity moves no guide, so its skeleton accepts the same clip.
    RigCook muscular;
    REQUIRE(Run(muscular, MUSCULAR) == GenerationStatus::Success);
    REQUIRE(Cook(View(walk), muscular.Rig) == GenerationStatus::Success);
    CHECK(Outcome == HumanClipOutcome::Reused);
    CHECK(Clip.Clip.GetFingerprint() == neutral);
    HumanMotionMeasurements measurements;
    CHECK(TryEvaluateHumanMotion(muscular.Rig, Clip, MATCHED_TIMES, measurements, Report) == GenerationStatus::Success);

    // The old clip is rejected on the changed skeleton, by the evaluation and by Animation itself.
    measurements.SampleCount = 1;
    CHECK(TryEvaluateHumanMotion(HeldOut.Rig, Clip, MATCHED_TIMES, measurements, Report) ==
          GenerationStatus::ConstraintFailed);
    CHECK(Report.Issue == HumanMotionIssue::StaleClip);
    CHECK(Report.Animation == AnimationStatus::IncompatibleSkeleton);
    CHECK(measurements.SampleCount == 1);
    ludus::animation::LocalPose pose;
    REQUIRE(TryPrepareLocalPose(HeldOut.Rig.Skeleton, pose) == AnimationStatus::Success);
    CHECK(TrySampleClip(Clip.Clip, 0, pose) == AnimationStatus::IncompatibleSkeleton);

    REQUIRE(Cook(View(walk), HeldOut.Rig) == GenerationStatus::Success);
    CHECK(Outcome == HumanClipOutcome::Cooked);
    CHECK(Clip.Clip.GetFingerprint() != neutral);
    CHECK(Clip.Clip.GetSkeletonCompatibility() == HeldOut.Rig.Skeleton.GetCompatibility());

    // Another motion replaces the clip, and cooking the first again reproduces it exactly.
    const Bytes reach = ReadMotion("reach");
    REQUIRE(Cook(View(reach), Neutral.Rig) == GenerationStatus::Success);
    CHECK(Outcome == HumanClipOutcome::Cooked);
    REQUIRE(Cook(View(walk), Neutral.Rig) == GenerationStatus::Success);
    CHECK(Outcome == HumanClipOutcome::Cooked);
    CHECK(Clip.Clip.GetFingerprint() == neutral);
}

TEST_CASE_METHOD(MotionFixture, "A walk and a held-out reach match an independent skinning check on two builds")
{
    for (const std::string_view name : {std::string_view{"walk"}, std::string_view{"reach"}})
    {
        const Bytes motion = ReadMotion(name);
        for (const RigCook* cook : {&Neutral, &HeldOut})
        {
            const HumanRig& rig = cook->Rig;
            INFO(name << " on " << (cook == &Neutral ? "neutral" : "held-out"));
            REQUIRE(Cook(View(motion), rig) == GenerationStatus::Success);
            HumanMotionMeasurements m;
            REQUIRE(TryEvaluateHumanMotion(rig, Clip, MATCHED_TIMES, m, Report) == GenerationStatus::Success);
            CHECK(Report.Issue == HumanMotionIssue::None);
            CHECK(m.SampleCount == MATCHED_TIMES);

            const OracleResult oracle = MeasureWithOracle(rig, Clip);
            INFO("skinning error " << oracle.SkinningError << " m");
            CHECK(oracle.SkinningError <= SKINNING_METRES);
            CHECK(Abs(oracle.LeftGripDrift - m.SocketDrift[LEFT_GRIP].Value) <= MEASUREMENT_METRES);
            CHECK(Abs(oracle.LeftElbowMinimum - m.Loops[LEFT_ELBOW_LOOP].MinimumRatio) <= MEASUREMENT_METRES);

            const HumanRigTolerances& limits = rig.Tolerances;
            for (usize c = 0; c < Clip.Contacts.GetSize(); ++c)
            {
                CHECK(m.ContactSlip[c].Value <= limits.ContactSlip);
                CHECK(m.GroundGap[c].Value <= limits.GroundGap);
            }
            for (usize s = 0; s < rig.Sockets.GetSize(); ++s)
            {
                CHECK(m.SocketDrift[s].Value <= limits.SocketDrift);
            }
            CHECK(m.BoundsEscape.Value <= limits.BindReconstruction);
            // The level switch is measured on the skinned surfaces, including at the bent joints.
            CHECK(m.LevelDistance[FULL_LEVEL].Value == 0);
            CHECK(m.LevelDistance[DISTANT_LEVEL].Value > 0);
            CHECK(m.LevelDistance[DISTANT_LEVEL].Value <= limits.LevelDistance);
            CHECK(m.Loops[LEFT_ELBOW_LOOP].LevelDistance.Value > 0);
            if (name == "walk")
            {
                CHECK(Clip.Contacts.GetSize() == 3);
                CHECK(Abs(oracle.LeftSoleSlip - m.ContactSlip[0].Value) <= MEASUREMENT_METRES);
                CHECK(Clip.Clip.GetRootMode() == ludus::animation::RootMotionMode::Planar);
            }
            else
            {
                // The held-out reach bends the elbow and holds the grip; the walk never does either.
                CHECK(Clip.Contacts[0].SocketId == LEFT_GRIP_ID);
                CHECK(m.Loops[LEFT_ELBOW_LOOP].MinimumRatio < 0.85);
                CHECK(Clip.Clip.GetRootMode() == ludus::animation::RootMotionMode::None);
            }
        }
    }
}

TEST_CASE_METHOD(MotionFixture, "The character demo's motions hold every declared limit on both builds")
{
    for (const std::string_view name :
         {std::string_view{"idle"}, std::string_view{"run"}, std::string_view{"carry"}, std::string_view{"aim"}})
    {
        const Bytes motion = ReadMotion(name);
        for (const RigCook* cook : {&Neutral, &HeldOut})
        {
            INFO(name << " on " << (cook == &Neutral ? "neutral" : "held-out"));
            REQUIRE(Cook(View(motion), cook->Rig) == GenerationStatus::Success);
            HumanMotionMeasurements measurements;
            CHECK(TryEvaluateHumanMotion(cook->Rig, Clip, MATCHED_TIMES, measurements, Report) ==
                  GenerationStatus::Success);
            CHECK(Report.Issue == HumanMotionIssue::None);
            CHECK(MeasureWithOracle(cook->Rig, Clip).SkinningError <= SKINNING_METRES);
        }
    }
}

TEST_CASE_METHOD(MotionFixture,
                 "A rest-relative turn bends the joint in its own frame and scales the root by leg length")
{
    for (const RigCook* cook : {&Neutral, &HeldOut})
    {
        const HumanRig& rig = cook->Rig;
        REQUIRE(Cook(KNEE_BEND, rig) == GenerationStatus::Success);
        const Array<Rigid> rest = ComposePose(rig.Skeleton, ReadRest(rig.Skeleton));
        const Array<Rigid> bent = ComposePose(rig.Skeleton, SampleLocals(rig, Clip, 1));
        const uint32 knee = FindJoint(rig, "left-knee");
        const uint32 ankle = FindJoint(rig, "left-ankle");
        const Vector3d restShin = rest[ankle].Origin - rest[knee].Origin;
        const Vector3d bentShin = bent[ankle].Origin - bent[knee].Origin;
        CHECK(Abs(Length(bentShin) - Length(restShin)) <= SKINNING_METRES);
        // A quarter turn away from the pole: the shin points backwards, across its rest direction.
        CHECK(Abs(Dot(bentShin, rest[knee].Y)) < 0.01);
        CHECK(Dot(bentShin, rest[knee].Z) < -0.99 * Length(restShin));
        // The root drops a quarter leg length and travels half of one.
        CHECK(Abs(bent[0].Origin.Y - rest[0].Origin.Y + (rig.LegLength * 0.25)) <= SKINNING_METRES);
        CHECK(Abs(static_cast<float64>(Clip.Clip.GetRootEnd().Translation.Z) - (rig.LegLength * 0.5)) <=
              SKINNING_METRES);
    }
    CHECK(Neutral.Rig.LegLength < HeldOut.Rig.LegLength);
}

TEST_CASE_METHOD(MotionFixture, "Each broken limit names its subject and time and keeps the last measurements")
{
    const Bytes reach = ReadMotion("reach");
    REQUIRE(Cook(View(reach), HeldOut.Rig) == GenerationStatus::Success);
    HumanMotionMeasurements accepted;
    REQUIRE(TryEvaluateHumanMotion(HeldOut.Rig, Clip, MATCHED_TIMES, accepted, Report) == GenerationStatus::Success);
    const HumanRigTolerances declared = HeldOut.Rig.Tolerances;
    const auto reject = [&](float64 HumanRigTolerances::* limit, float64 value, HumanMotionIssue issue) {
        HeldOut.Rig.Tolerances = declared;
        HeldOut.Rig.Tolerances.*limit = value;
        HumanMotionMeasurements measurements = accepted;
        measurements.SampleCount = 1;
        CHECK(TryEvaluateHumanMotion(HeldOut.Rig, Clip, MATCHED_TIMES, measurements, Report) ==
              GenerationStatus::ConstraintFailed);
        CHECK(Report.Issue == issue);
        CHECK(Report.Limit == value);
        CHECK(measurements.SampleCount == 1);
    };
    reject(&HumanRigTolerances::ContactSlip, 1e-5, HumanMotionIssue::ContactSlip);
    CHECK(Report.Subject.View() == "left-grip");
    CHECK(Report.Value == accepted.ContactSlip[0].Value);
    CHECK(Report.TimeSeconds >= Clip.Contacts[0].BeginSeconds);
    CHECK(Report.TimeSeconds <= Clip.Contacts[0].EndSeconds);
    reject(&HumanRigTolerances::SocketDrift, 1e-3, HumanMotionIssue::SocketDrift);
    CHECK(Report.Subject.View() == "back");
    reject(&HumanRigTolerances::MinimumLoopRatio, 0.95, HumanMotionIssue::CollapsedJoint);
    CHECK(Report.Subject.View() == "left-elbow");
    CHECK(Report.Value == accepted.Loops[LEFT_ELBOW_LOOP].MinimumRatio);
    reject(&HumanRigTolerances::MaximumLoopRatio, 0.95, HumanMotionIssue::StretchedJoint);
    reject(&HumanRigTolerances::LevelDistance, 1e-3, HumanMotionIssue::LevelTransition);
    CHECK(Report.Subject.View() == "distant");
    CHECK(Report.Element == accepted.LevelDistance[DISTANT_LEVEL].Element);
    HeldOut.Rig.Tolerances = declared;

    // A walk whose root is lifted off the ground breaks the grounded contacts first in the ground gap.
    const Bytes lifted = Replace(View(reach), "[0, 0, 0], [0, 0, 0]", "[0, 0.02, 0], [0, 0, 0]");
    REQUIRE(Cook(View(lifted), HeldOut.Rig) == GenerationStatus::Success);
    HeldOut.Rig.Tolerances.ContactSlip = 1;
    CHECK(TryEvaluateHumanMotion(HeldOut.Rig, Clip, MATCHED_TIMES, accepted, Report) ==
          GenerationStatus::ConstraintFailed);
    CHECK(Report.Issue == HumanMotionIssue::GroundGap);
    CHECK(Report.Subject.View() == "left-sole");
    CHECK(Report.TimeSeconds == 0);
    HeldOut.Rig.Tolerances = declared;

    // Shrinking a joint box exposes the vertices it contained.
    REQUIRE(Cook(View(reach), HeldOut.Rig) == GenerationStatus::Success);
    for (HumanSkinLevel& level : HeldOut.Rig.Levels)
    {
        for (HumanJointBounds& bounds : level.Bounds)
        {
            bounds.Maximum = bounds.Minimum;
        }
    }
    CHECK(TryEvaluateHumanMotion(HeldOut.Rig, Clip, MATCHED_TIMES, accepted, Report) ==
          GenerationStatus::ConstraintFailed);
    CHECK(Report.Issue == HumanMotionIssue::EscapedBounds);
}

TEST_CASE_METHOD(MotionFixture, "Invalid motions preserve the accepted clip and name the failure")
{
    const Bytes walk = ReadMotion("walk");
    REQUIRE(Cook(View(walk), Neutral.Rig) == GenerationStatus::Success);
    const auto rejectEdit = [&](std::string_view before, std::string_view after) {
        INFO(before << " -> " << after);
        const Bytes motion = Replace(KNEE_BEND, before, after);
        CheckRejected(View(motion), GenerationStatus::InvalidInput, HumanMotionIssue::InvalidDocument);
    };
    rejectEdit("\"schema\":1", "\"schema\":2");
    rejectEdit("\"clipId\":900", "\"clipId\":0");
    rejectEdit("\"wrap\":\"clamp\"", "\"wrap\":\"mirror\"");
    rejectEdit("\"durationSeconds\":1", "\"durationSeconds\":0");
    rejectEdit("\"trackOrder\":[\"left-knee\"]", "\"trackOrder\":[\"left-knee\",\"left-knee\"]");
    rejectEdit("[0,0,0,1],[", "[0,0,0,1.1],[");
    CHECK(Report.Subject.View() == "left-knee");
    rejectEdit("[0,0,0,1],[", "[");
    rejectEdit("[0,-0.25,0]", "[0,NaN,0]");
    rejectEdit("[0,-0.25,0]", "[0,-25,0]");
    rejectEdit("\"contacts\":[]", R"("contacts":[{"socket":"tail","beginSeconds":0,"endSeconds":1,"ground":true}])");
    CHECK(Report.Subject.View() == "tail");
    rejectEdit("\"contacts\":[]",
               R"("contacts":[{"socket":"back","beginSeconds":0.5,"endSeconds":0.5,"ground":true}])");
    rejectEdit("\"contacts\":[]", R"("contacts":[{"socket":"back","beginSeconds":0,"endSeconds":2,"ground":true}])");
    const Bytes order = Replace(KNEE_BEND, "\"trackOrder\":[\"left-knee\"]", "\"trackOrder\":[\"tail\"]");
    const Bytes unknown = Replace(View(order), "\"tracks\":{\"left-knee\"", "\"tracks\":{\"tail\"");
    CheckRejected(View(unknown), GenerationStatus::InvalidInput, HumanMotionIssue::InvalidDocument);
    CHECK(Report.Subject.View() == "tail");

    const Bytes stale = Replace(KNEE_BEND, "\"rigRevision\":1", "\"rigRevision\":2");
    CheckRejected(View(stale), GenerationStatus::ConstraintFailed, HumanMotionIssue::StaleMotion);
    // The last sample would lie after the timeline, which Animation rejects.
    const Bytes shortened = Replace(KNEE_BEND, "\"durationSeconds\":1", "\"durationSeconds\":0.5");
    CheckRejected(View(shortened), GenerationStatus::ConstraintFailed, HumanMotionIssue::InvalidClip);
    CHECK(Report.Animation == AnimationStatus::InvalidArgument);
    Bytes oversized;
    REQUIRE(oversized.Resize(MAX_HUMAN_MOTION_BYTES + 1));
    CheckRejected(View(oversized), GenerationStatus::CapacityExceeded, HumanMotionIssue::None);

    HumanMotionMeasurements measurements;
    CHECK(TryEvaluateHumanMotion(Neutral.Rig, Clip, 1, measurements, Report) == GenerationStatus::InvalidInput);
    CHECK(TryEvaluateHumanMotion(Neutral.Rig, Clip, MAX_HUMAN_EVALUATION_SAMPLES + 1, measurements, Report) ==
          GenerationStatus::InvalidInput);
    CHECK(TryEvaluateHumanMotion(HumanRig{}, Clip, 2, measurements, Report) == GenerationStatus::InvalidInput);
    CHECK(TryEvaluateHumanMotion(Neutral.Rig, HumanClip{}, 2, measurements, Report) == GenerationStatus::InvalidInput);
    CHECK(measurements.SampleCount == 0);
}
