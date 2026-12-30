#include "animation_edit.h"
#include "character_motion.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::character_demo;
namespace math = ludus::foundation::math;
namespace animation = ludus::animation;
using ludus::foundation::StaticArray;

struct Fixture
{
    CharacterAssets Assets;
    EditSampler Source;
    EditSampler Edited;
    Fixture()
    {
        REQUIRE(TryLoadCharacter(LUDUS_CHARACTER_ASSETS, "builds/neutral.json", Assets) == true);
        REQUIRE(Source.TryPrepare(Assets) == true);
        REQUIRE(Edited.TryPrepare(Assets) == true);
        REQUIRE(Source.Configure(Assets, {}).ErrorOrNull == nullptr);
    }
    EditSample Sample(EditSampler& inoutSampler, float64 time) const
    {
        EditSample sample;
        REQUIRE(inoutSampler.TrySample(Assets, time, sample) == true);
        return sample;
    }
    [[nodiscard]] uint32 Find(uint64 identity) const
    {
        uint32 index = 0;
        REQUIRE(Assets.Rig.Skeleton.TryFindJointIndex(identity, index) == animation::AnimationStatus::Success);
        return index;
    }
};

TEST_CASE("A5 reach holds a sole throughout the sparse edit and rejects a conflicting target", "[animation][authoring]")
{
    Fixture fixture;
    const EditSample origin = fixture.Sample(fixture.Source, 1);
    AnimationEdit edit;
    edit.OffsetWorld = {0, 0.025F, -0.04F};
    const EditResult accepted = fixture.Edited.Configure(fixture.Assets, edit);
    CAPTURE(origin.WristWorld.X, origin.WristWorld.Y, origin.WristWorld.Z, accepted.ErrorOrNull, accepted.HandError);
    REQUIRE(accepted.ErrorOrNull == nullptr);
    REQUIRE(accepted.Iterations == 1);
    const EditSample peak = fixture.Sample(fixture.Edited, 1);
    const math::Vector3 goal = origin.WristWorld + edit.OffsetWorld;
    REQUIRE(math::Length(peak.WristWorld - goal) < POSITION_TOLERANCE_METRES);
    const math::Vector3 anchor = fixture.Sample(fixture.Source, 0).SoleWorld;
    EditSampler unconstrained;
    REQUIRE(unconstrained.TryPrepare(fixture.Assets) == true);
    AnimationEdit single = edit;
    single.ShouldPin = false;
    REQUIRE(unconstrained.Configure(fixture.Assets, single).ErrorOrNull == nullptr);
    for (int i = 0; i <= 200; ++i)
    {
        const float64 time = i / 100.0;
        const EditSample sampled = fixture.Sample(fixture.Edited, time);
        const EditSample baseline = fixture.Sample(unconstrained, time);
        REQUIRE(math::Length(sampled.SoleWorld - anchor) <= POSITION_TOLERANCE_METRES);
        REQUIRE(baseline.SoleWorld == sampled.SoleWorld);
        REQUIRE(baseline.WristWorld == sampled.WristWorld);
    }
    for (const float64 time : {0.593, 0.6, 1.4, 1.407})
    {
        const EditSample source = fixture.Sample(fixture.Source, time);
        const EditSample sampled = fixture.Sample(fixture.Edited, time);
        REQUIRE(math::Length(sampled.WristWorld - source.WristWorld) < 1e-6F);
    }
    for (const float64 time : {0.601, 1.399})
    {
        const EditSample source = fixture.Sample(fixture.Source, time);
        REQUIRE(math::Length(fixture.Sample(fixture.Edited, time).WristWorld - source.WristWorld) < 1e-5F);
    }
    edit.OffsetWorld = {0, 1, 0};
    const EditResult rejected = fixture.Edited.Configure(fixture.Assets, edit);
    REQUIRE(rejected.ErrorOrNull != nullptr);
    REQUIRE(rejected.HandError > POSITION_TOLERANCE_METRES);
    edit.OffsetWorld = {0, 0.025F, -0.04F};
    REQUIRE(fixture.Edited.Configure(fixture.Assets, edit).ErrorOrNull == nullptr);
    REQUIRE(fixture.Sample(fixture.Edited, 1).WristWorld == peak.WristWorld);
}

TEST_CASE("A5 local X bend preserves its parent and world placement", "[animation][authoring]")
{
    Fixture fixture;
    const AnimationEdit edit{ .BendRadians = 0.08 };
    REQUIRE(fixture.Edited.Configure(fixture.Assets, edit).ErrorOrNull == nullptr);
    const EditSample source = fixture.Sample(fixture.Source, 1);
    const EditSample changed = fixture.Sample(fixture.Edited, 1);
    const uint32 elbow = fixture.Find(7);
    const uint32 shoulder = fixture.Find(6);
    const uint32 wrist = fixture.Find(8);
    const math::Affine3 parent = math::Compose(source.MeshToWorld, fixture.Source.GetPose().GetJoints()[shoulder]);
    math::TransformTRS local = fixture.Source.GetLocal().GetJoints()[elbow];
    math::Quaternion bend;
    REQUIRE(math::TryFromAxisAngle({1, 0, 0}, 0.08F, bend) == math::MathStatus::Success);
    local.Rotation = local.Rotation * bend;
    const math::Affine3 expected = math::Compose(parent, math::ToAffine3(local));
    REQUIRE(math::Length(changed.AxisWorld - expected.Columns[0]) < 1e-5F);
    REQUIRE(math::Length(changed.WristWorld -
                         math::TransformPoint(expected, fixture.Source.GetLocal().GetJoints()[wrist].Translation)) <
            1e-5F);
    REQUIRE(changed.ElbowWorld == source.ElbowWorld);
    REQUIRE(changed.MeshToWorld == source.MeshToWorld);
    REQUIRE(changed.MeshToWorld != math::Affine3::Identity());
    REQUIRE(math::Length(changed.WristWorld - source.WristWorld) > 0.001F);
}

TEST_CASE("A5 masked carry follows authored strikes during a turn without writing the legs", "[animation][authoring]")
{
    Fixture fixture;
    for (const bool shouldTurn : {false, true})
    {
        const AnimationEdit base{ .IsWalking = true, .ShouldTurn = shouldTurn };
        REQUIRE(fixture.Source.Configure(fixture.Assets, base).ErrorOrNull == nullptr);
        for (const bool shouldAlign : {false, true})
        {
            AnimationEdit edit = base;
            edit.ShouldAlign = shouldAlign;
            for (const float64 weight : {1.0, 0.5, 0.0})
            {
                edit.CarryWeight = weight;
                REQUIRE(fixture.Edited.Configure(fixture.Assets, edit).ErrorOrNull == nullptr);
                for (const float64 time : {0.0, 0.4, 0.8, 1.2, 1.6, 2.0})
                {
                    const EditSample source = fixture.Sample(fixture.Source, time);
                    const EditSample action = fixture.Sample(fixture.Edited, time);
                    REQUIRE(source.MeshToWorld == action.MeshToWorld);
                    REQUIRE(source.SoleWorld == action.SoleWorld);
                    const animation::LocalPose& original = fixture.Source.GetLocal();
                    const animation::LocalPose& result = fixture.Edited.GetLocal();
                    for (const uint64 id : {1, 2, 14, 15, 16, 17, 18, 19, 20, 21})
                    {
                        REQUIRE(math::ToAffine3(original.GetJoints()[fixture.Find(id)]) ==
                                math::ToAffine3(result.GetJoints()[fixture.Find(id)]));
                    }
                    REQUIRE((source.WristWorld != action.WristWorld) == (weight > 0));
                    if (shouldTurn == true && shouldAlign == true)
                    {
                        REQUIRE(math::Abs(action.ActionSeconds * 2 - math::Floor(action.ActionSeconds * 2 + 0.5)) <
                                1e-6);
                    }
                    else if (time < CLIP_SECONDS)
                    {
                        REQUIRE(math::Abs(action.ActionSeconds - time) < 1e-6);
                    }
                }
            }
        }
    }
}

TEST_CASE("A5 preview and native replay share exact sampled joint transforms", "[animation][authoring]")
{
    Fixture fixture;
    CharacterAssets assets;
    REQUIRE(TryLoadCharacter(LUDUS_CHARACTER_ASSETS, "builds/neutral.json", assets) == true);
    CharacterMotion motion;
    REQUIRE(motion.TryPrepare(ludus::foundation::Move(assets)) == true);
    for (const AnimationEdit& edit : {AnimationEdit{ .OffsetWorld = {0, 0.025F, -0.04F} },
                                      AnimationEdit{ .BendRadians = 0.08 },
                                      AnimationEdit{ .IsWalking = true, .CarryWeight = 1, .ShouldTurn = true }})
    {
        REQUIRE(fixture.Edited.Configure(fixture.Assets, edit).ErrorOrNull == nullptr);
        REQUIRE(motion.TryPlayEdit(edit) == true);
        for (const float64 time : {0.593, 0.6, 0.8, 1.0, 1.325, 1.4, 1.407})
        {
            const EditSample expected = fixture.Sample(fixture.Edited, time);
            EditSample actual;
            REQUIRE(motion.TrySeekEdit(time, actual) == true);
            REQUIRE(actual.WristWorld == expected.WristWorld);
            REQUIRE(motion.GetMeshToWorld() == expected.MeshToWorld);
            for (usize i = 0; i < motion.GetJoints().GetSize(); ++i)
            {
                REQUIRE(motion.GetJoints()[i] == fixture.Edited.GetPose().GetJoints()[i]);
            }
        }
    }
}
TEST_CASE("Measure A5 phase and attachment on the matched walk and turn", "[.animation-measure]")
{
    Fixture fixture;
    for (const bool shouldTurn : {false, true})
    {
        for (const bool shouldAlign : {false, true})
        {
            const AnimationEdit layer
            {
                .IsWalking = true,
                .CarryWeight = 1,
                .ShouldTurn = shouldTurn,
                .ShouldAlign = shouldAlign,
            };
            REQUIRE(fixture.Edited.Configure(fixture.Assets, layer).ErrorOrNull == nullptr);
            float32 maxSlip = 0;
            float32 maxAngle = 0;
            float64 maxPhase = 0;
            math::Quaternion previous;
            for (int i = 0; i <= 120; ++i)
            {
                const float64 time = static_cast<float64>(i) / 60;
                const EditSample sample = fixture.Sample(fixture.Edited, time);
                const math::Vector3 grip = math::TransformPoint(sample.ToolToWorld, {0, 0, TOOL_FORE_GRIP_METRES});
                maxSlip = math::Max(maxSlip, math::Length(sample.SupportGripWorld - grip));
                const math::Quaternion shoulder = fixture.Edited.GetLocal().GetJoints()[fixture.Find(6)].Rotation;
                if (i != 0)
                {
                    const math::Quaternion change = math::Conjugate(previous) * shoulder;
                    const float32 halfAngle =
                        math::Atan2(math::Length(math::Vector3{change.X, change.Y, change.Z}), math::Abs(change.W));
                    maxAngle = math::Max(maxAngle, 2 * halfAngle);
                }
                previous = shoulder;
                const float64 phaseError = sample.ActionSeconds - time * (shouldTurn == true ? 1.25 : 1.0);
                maxPhase = math::Max(maxPhase, math::Abs(phaseError - math::Floor(phaseError + 0.5)));
            }
            WARN("turn " << shouldTurn << " align " << shouldAlign << " phase cycles " << maxPhase << " support gap m "
                         << maxSlip << " shoulder rad/frame " << maxAngle);
        }
    }
}
} // namespace
