#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::gameplay::sequencer;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;
using ludus::foundation::usize;
namespace foundation = ludus::foundation;
namespace identity = foundation::identity;
namespace math = foundation::math;

namespace
{
constexpr uint32 TICKS_PER_SECOND = 240;
constexpr uint64 LAST_KEY_TICK = 240;
constexpr uint64 PLAYBACK_END = LAST_KEY_TICK + 1;
constexpr uint64 PARENT_BINDING = 1;
constexpr uint64 CHILD_BINDING = 2;
constexpr uint64 TRANSLATION_TRACK = 11;
constexpr uint64 ROTATION_TRACK = 12;
constexpr uint64 VISIBILITY_TRACK = 13;
constexpr usize PARENT_TARGET = 0;
constexpr usize CHILD_TARGET = 1;
constexpr usize SIBLING_TARGET = 2;
constexpr usize TARGET_COUNT = 3;
constexpr float32 TOLERANCE = 1e-5F;
constexpr float32 PI32 = math::kPiF;

identity::Uuid MakeUuid(uint8 seed) noexcept
{
    identity::Uuid value{};
    for (usize index = 0; index < identity::UUID_BYTE_COUNT; ++index)
    {
        value.Bytes[index] = static_cast<uint8>(seed + index);
    }
    value.Bytes[identity::UUID_VERSION_BYTE_INDEX] = 0x40; // Version 4 in the high nibble.
    value.Bytes[identity::UUID_VARIANT_BYTE_INDEX] = identity::UUID_STANDARD_VARIANT_BITS;
    return value;
}

math::Quaternion MakeYaw(float32 radians) noexcept
{
    return {0, math::Sin(radians / 2), 0, math::Cos(radians / 2)};
}

bool IsNear(math::Vector3 left, math::Vector3 right, float32 tolerance = TOLERANCE) noexcept
{
    return math::Abs(left.X - right.X) <= tolerance && math::Abs(left.Y - right.Y) <= tolerance &&
           math::Abs(left.Z - right.Z) <= tolerance;
}

bool IsNear(const math::Affine3& left, const math::Affine3& right) noexcept
{
    return IsNear(left.Columns[0], right.Columns[0]) == true && IsNear(left.Columns[1], right.Columns[1]) == true &&
           IsNear(left.Columns[2], right.Columns[2]) == true && IsNear(left.Translation, right.Translation) == true;
}

/// A scaled parent, its child and an untracked root, all with the same label-free UUID identities.
struct Scene final
{
    foundation::StaticArray<SequenceSceneTarget, TARGET_COUNT> Targets{{
        {
            .Object = identity::SourceObjectId{MakeUuid(1)},
            .CanWriteLocalTransform = true,
            .CanWriteVisibility = true,
            .BaseTransformLocal = { .Translation = {1, 0, 0}, .Rotation = {}, .Scale = {3, 1, 1} },
        },
        {
            .Object = identity::SourceObjectId{MakeUuid(2)},
            .CanWriteLocalTransform = true,
            .CanWriteVisibility = true,
            .BaseTransformLocal = { .Translation = {0, 2, 0}, .Rotation = {}, .Scale = {1, 1, 1} },
            .ParentIndex = PARENT_TARGET,
        },
        {
            .Object = identity::SourceObjectId{MakeUuid(3)},
            .CanWriteLocalTransform = true,
            .BaseTransformLocal = { .Translation = {0, 0, 9}, .Rotation = {}, .Scale = {1, 1, 1} },
            .ParentIndex = PARENT_TARGET,
        },
    }};
    foundation::StaticArray<SequenceBinding, 2> Bindings{{
        {
            .BindingId = PARENT_BINDING,
            .Kind = SequenceBindingKind::WorldObject,
            .Object = identity::SourceObjectId{MakeUuid(1)},
        },
        {
            .BindingId = CHILD_BINDING,
            .Kind = SequenceBindingKind::WorldObject,
            .Object = identity::SourceObjectId{MakeUuid(2)},
        },
    }};

    SequenceStatus Prepare(foundation::BorrowedView<const SequenceTrack> tracks,
                           PreparedSequenceScene& outScene,
                           SequenceDiagnostic& outDiagnostic) const noexcept
    {
        const SequenceDefinition definition
        {
            .World = { .Document = identity::AssetId{MakeUuid(9)} },
            .TicksPerSecond = TICKS_PER_SECOND,
            .PlaybackEndTick = PLAYBACK_END,
            .Bindings = Bindings.AsView(),
            .Tracks = tracks,
        };
        const SequenceSceneCatalog catalog
        {
            .WorldDocument = identity::AssetId{MakeUuid(9)},
            .SceneRevision = 1,
            .Targets = Targets.AsView(),
        };
        return TryPrepareSequenceScene(definition, catalog, {}, outScene, outDiagnostic);
    }
};

using Overrides = foundation::StaticArray<SequenceTargetOverride, TARGET_COUNT>;

/// Extract at one tick, requiring success.
Overrides Extract(const PreparedSequenceScene& scene, uint64 tick)
{
    Overrides overrides{};
    REQUIRE(scene.GetOverrideCount() <= overrides.GetSize());
    REQUIRE(TryExtractSequenceOverrides(scene, { .Tick = tick }, {overrides.GetData(), scene.GetOverrideCount()}) ==
            SequenceStatus::Success);
    return overrides;
}

const SequenceTargetOverride* FindOverride(const Overrides& overrides, usize targetIndex) noexcept
{
    for (const SequenceTargetOverride& value : overrides)
    {
        if (value.TargetIndex == targetIndex)
        {
            return &value;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("Rotating a child under a nonuniformly scaled parent keeps shear and leaves its sibling alone",
          "[sequencer][extraction]")
{
    const foundation::StaticArray<SequenceRotationKey, 2> spin{{
        {0, MakeYaw(0)},
        {LAST_KEY_TICK, MakeYaw(PI32 / 2)},
    }};
    const SequenceTrack track
    {
        .TrackId = ROTATION_TRACK,
        .BindingId = CHILD_BINDING,
        .Channel = SequenceChannel::Rotation,
        .RotationKeys = spin.AsView(),
    };
    const Scene scene;
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare({&track, 1}, prepared, diagnostic) == SequenceStatus::Success);
    REQUIRE(prepared.GetOverrideCount() == 1);

    const Overrides overrides = Extract(prepared, LAST_KEY_TICK / 2);
    const SequenceTargetOverride* childOrNull = FindOverride(overrides, CHILD_TARGET);
    REQUIRE(childOrNull != nullptr);
    CHECK(FindOverride(overrides, SIBLING_TARGET) == nullptr);
    CHECK(FindOverride(overrides, PARENT_TARGET) == nullptr);
    // Composed by hand: a 45 degree yaw under a (3, 1, 1) scale is a sheared, nonorthogonal basis.
    const float32 half = math::Sqrt(0.5F);
    CHECK(IsNear(childOrNull->LocalToWorld.Columns[0], {3 * half, 0, -half}) == true);
    CHECK(IsNear(childOrNull->LocalToWorld.Columns[2], {3 * half, 0, half}) == true);
    CHECK(math::Abs(math::Dot(childOrNull->LocalToWorld.Columns[0], childOrNull->LocalToWorld.Columns[2])) > 1);
    CHECK(IsNear(childOrNull->LocalToWorld.Translation, {1, 2, 0}) == true);
    CHECK(childOrNull->HasTransform == true);
    CHECK(childOrNull->HasVisibility == false);
}

TEST_CASE("An import basis keeps its shear under translation and rotation tracks", "[sequencer][extraction]")
{
    Scene scene;
    // A sheared, stretched basis that no translation, rotation and scale can express.
    const math::Matrix3 basis{ .Columns = {{2, 0, 0}, {0.5F, 1, 0}, {0, 0, 1}} };
    scene.Targets[CHILD_TARGET].BasisLocal = basis;
    const foundation::StaticArray<SequenceVectorKey, 2> slide{{{0, {0, 2, 0}}, {LAST_KEY_TICK, {4, 2, 0}}}};
    const foundation::StaticArray<SequenceRotationKey, 2> turn{{{0, {}}, {LAST_KEY_TICK, MakeYaw(PI32 / 2)}}};
    const foundation::StaticArray<SequenceTrack, 2> tracks{{
        {
            .TrackId = TRANSLATION_TRACK,
            .BindingId = CHILD_BINDING,
            .Channel = SequenceChannel::Translation,
            .VectorKeys = slide.AsView(),
        },
        {
            .TrackId = ROTATION_TRACK,
            .BindingId = CHILD_BINDING,
            .Channel = SequenceChannel::Rotation,
            .RotationKeys = turn.AsView(),
        },
    }};
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare(tracks.AsView(), prepared, diagnostic) == SequenceStatus::Success);
    REQUIRE(prepared.GetOverrideCount() == 1);
    const math::Affine3 parentToWorld = math::ToAffine3(scene.Targets[PARENT_TARGET].BaseTransformLocal);
    for (const uint64 tick : {uint64{0}, LAST_KEY_TICK / 2, LAST_KEY_TICK})
    {
        const float32 fraction = static_cast<float32>(tick) / static_cast<float32>(LAST_KEY_TICK);
        math::Affine3 basisToParent;
        for (usize column = 0; column < 3; ++column)
        {
            basisToParent.Columns[column] = basis.Columns[column];
        }
        basisToParent.Translation = {4 * fraction, 2, 0};
        const math::TransformTRS turned{ .Rotation = MakeYaw(fraction * PI32 / 2) };
        const math::Affine3 expected =
            math::Compose(parentToWorld, math::Compose(basisToParent, math::ToAffine3(turned)));
        foundation::StaticArray<SequenceTargetOverride, 1> sampled{};
        REQUIRE(TryExtractSequenceOverrides(prepared, {tick}, sampled.AsView()) == SequenceStatus::Success);
        CHECK(IsNear(sampled[0].LocalToWorld, expected) == true);
    }
}

TEST_CASE("Animating a parent carries every descendant whatever the catalog order", "[sequencer][extraction]")
{
    const foundation::StaticArray<SequenceVectorKey, 2> slide{{
        {0, {0, 0, 0}},
        {LAST_KEY_TICK, {4, 0, 0}},
    }};
    const SequenceTrack track
    {
        .TrackId = TRANSLATION_TRACK,
        .BindingId = PARENT_BINDING,
        .Channel = SequenceChannel::Translation,
        .VectorKeys = slide.AsView(),
    };
    Scene scene;
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare({&track, 1}, prepared, diagnostic) == SequenceStatus::Success);
    REQUIRE(prepared.GetOverrideCount() == TARGET_COUNT);
    const Overrides overrides = Extract(prepared, LAST_KEY_TICK);
    CHECK(IsNear(FindOverride(overrides, CHILD_TARGET)->LocalToWorld.Translation, {4, 2, 0}) == true);
    CHECK(IsNear(FindOverride(overrides, SIBLING_TARGET)->LocalToWorld.Translation, {4, 0, 9}) == true);
    CHECK(FindOverride(overrides, CHILD_TARGET)->ParentToWorld == FindOverride(overrides, PARENT_TARGET)->LocalToWorld);

    // Swap the parent to the end of the catalog: identities, not rows, decide the result.
    const SequenceSceneTarget parent = scene.Targets[PARENT_TARGET];
    scene.Targets[PARENT_TARGET] = scene.Targets[SIBLING_TARGET];
    scene.Targets[SIBLING_TARGET] = parent;
    scene.Targets[PARENT_TARGET].ParentIndex = SIBLING_TARGET;
    scene.Targets[CHILD_TARGET].ParentIndex = SIBLING_TARGET;
    PreparedSequenceScene reordered;
    REQUIRE(scene.Prepare({&track, 1}, reordered, diagnostic) == SequenceStatus::Success);
    const Overrides moved = Extract(reordered, LAST_KEY_TICK);
    CHECK(FindOverride(moved, CHILD_TARGET)->LocalToWorld == FindOverride(overrides, CHILD_TARGET)->LocalToWorld);
    CHECK(FindOverride(moved, SIBLING_TARGET)->LocalToWorld == FindOverride(overrides, PARENT_TARGET)->LocalToWorld);

    // A removed target is missing; the track never moves to a neighbor.
    scene.Targets[SIBLING_TARGET].Object = identity::SourceObjectId{MakeUuid(8)};
    CHECK(scene.Prepare({&track, 1}, reordered, diagnostic) == SequenceStatus::MissingBinding);
    CHECK(diagnostic.BindingId == PARENT_BINDING);
    CHECK(reordered.GetOverrideCount() == TARGET_COUNT);

    scene.Targets[SIBLING_TARGET].ParentIndex = CHILD_TARGET;
    CHECK(scene.Prepare({&track, 1}, reordered, diagnostic) != SequenceStatus::Success);
}

TEST_CASE("Every visit order samples one value, and a failed extraction keeps its output", "[sequencer][extraction]")
{
    const foundation::StaticArray<SequenceVectorKey, 3> path{{
        {0, {0, 0, 0}},
        {LAST_KEY_TICK / 3, {1, 5, 0}},
        {LAST_KEY_TICK, {4, 0, 2}},
    }};
    // Visible from the first tick and hidden on the last sampled one.
    const foundation::StaticArray<SequenceVisibilityKey, 2> visibility{{{0, true}, {PLAYBACK_END - 1, false}}};
    const foundation::StaticArray<SequenceTrack, 2> tracks{{
        {
            .TrackId = TRANSLATION_TRACK,
            .BindingId = PARENT_BINDING,
            .Channel = SequenceChannel::Translation,
            .VectorKeys = path.AsView(),
        },
        {
            .TrackId = VISIBILITY_TRACK,
            .BindingId = CHILD_BINDING,
            .Channel = SequenceChannel::Visibility,
            .VisibilityKeys = visibility.AsView(),
        },
    }};
    const Scene scene;
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare(tracks.AsView(), prepared, diagnostic) == SequenceStatus::Success);

    foundation::StaticArray<Overrides, PLAYBACK_END> forward{};
    for (uint64 tick = 0; tick < PLAYBACK_END; ++tick)
    {
        forward[tick] = Extract(prepared, tick);
    }
    // Stepping back, and wrapping from the last tick to the first, matches the forward pass.
    for (uint64 tick = PLAYBACK_END; tick > 0; --tick)
    {
        const Overrides overrides = Extract(prepared, tick - 1);
        for (usize index = 0; index < overrides.GetSize(); ++index)
        {
            REQUIRE(overrides[index].LocalToWorld == forward[tick - 1][index].LocalToWorld);
            REQUIRE(overrides[index].IsVisible == forward[tick - 1][index].IsVisible);
        }
    }
    CHECK(FindOverride(forward[0], CHILD_TARGET)->IsVisible == true);
    CHECK(FindOverride(forward[PLAYBACK_END - 2], CHILD_TARGET)->IsVisible == true);
    CHECK(FindOverride(forward[PLAYBACK_END - 1], CHILD_TARGET)->IsVisible == false);
    CHECK(FindOverride(forward[PLAYBACK_END - 1], SIBLING_TARGET)->IsVisible == true);

    Overrides kept = forward[3];
    CHECK(TryExtractSequenceOverrides(prepared, { .Tick = 0, .Numerator = 1 }, {kept.GetData(), kept.GetSize()}) ==
          SequenceStatus::InvalidArgument);
    CHECK(TryExtractSequenceOverrides(prepared, {}, {kept.GetData(), 1}) == SequenceStatus::InvalidArgument);
    CHECK(TryExtractSequenceOverrides({}, {}, {kept.GetData(), kept.GetSize()}) == SequenceStatus::Unprepared);
    CHECK(kept[0].LocalToWorld == forward[3][0].LocalToWorld);
}

TEST_CASE("A long turn follows its middle key and ignores quaternion sign", "[sequencer][extraction]")
{
    constexpr float32 FULL_TURN = 1.5F * PI32; // 270 degrees, which one shortest-path span would run backwards.
    constexpr float32 QUARTER = 0.25F;
    foundation::StaticArray<SequenceRotationKey, 3> keys{{
        {0, MakeYaw(0)},
        {LAST_KEY_TICK / 2, MakeYaw(FULL_TURN / 2)},
        {LAST_KEY_TICK, MakeYaw(FULL_TURN)},
    }};
    SequenceTrack track
    {
        .TrackId = ROTATION_TRACK,
        .BindingId = CHILD_BINDING,
        .Channel = SequenceChannel::Rotation,
        .RotationKeys = keys.AsView(),
    };
    Scene scene;
    scene.Targets[PARENT_TARGET].BaseTransformLocal = {};
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare({&track, 1}, prepared, diagnostic) == SequenceStatus::Success);
    const float32 angle = FULL_TURN * QUARTER;
    const Overrides turning = Extract(prepared, LAST_KEY_TICK / 4);
    CHECK(IsNear(turning[0].LocalToWorld.Columns[0], {math::Cos(angle), 0, -math::Sin(angle)}) == true);

    // The opposite sign is the same rotation at every sample.
    keys[1].Value = {-keys[1].Value.X, -keys[1].Value.Y, -keys[1].Value.Z, -keys[1].Value.W};
    PreparedSequenceScene flipped;
    REQUIRE(scene.Prepare({&track, 1}, flipped, diagnostic) == SequenceStatus::Success);
    for (uint64 tick = 0; tick < PLAYBACK_END; ++tick)
    {
        REQUIRE(IsNear(Extract(flipped, tick)[0].LocalToWorld, Extract(prepared, tick)[0].LocalToWorld) == true);
    }

    // Control: without the middle key the short arc goes the other way.
    const foundation::StaticArray<SequenceRotationKey, 2> direct{{keys[0], keys[2]}};
    track.RotationKeys = direct.AsView();
    PreparedSequenceScene shortArc;
    REQUIRE(scene.Prepare({&track, 1}, shortArc, diagnostic) == SequenceStatus::Success);
    CHECK(Extract(shortArc, LAST_KEY_TICK / 4)[0].LocalToWorld.Columns[0].Z > 0);
    CHECK(turning[0].LocalToWorld.Columns[0].Z < 0);
}

TEST_CASE("A rotor keeps its phase against an animated root when both are extended", "[sequencer][extraction]")
{
    constexpr uint64 REVOLUTION_KEYS = 5;
    constexpr float32 QUARTER_TURN = PI32 / 2;
    foundation::StaticArray<SequenceRotationKey, REVOLUTION_KEYS> rotor{};
    for (usize index = 0; index < rotor.GetSize(); ++index)
    {
        rotor[index] = {index * LAST_KEY_TICK / (REVOLUTION_KEYS - 1),
                        MakeYaw(static_cast<float32>(index) * QUARTER_TURN)};
    }
    const foundation::StaticArray<SequenceVectorKey, 2> root{{{0, {0, 0, 0}}, {LAST_KEY_TICK, {0, 0, 8}}}};
    const foundation::StaticArray<SequenceTrack, 2> tracks{{
        {
            .TrackId = TRANSLATION_TRACK,
            .BindingId = PARENT_BINDING,
            .Channel = SequenceChannel::Translation,
            .VectorKeys = root.AsView(),
        },
        {
            .TrackId = ROTATION_TRACK,
            .BindingId = CHILD_BINDING,
            .Channel = SequenceChannel::Rotation,
            .RotationKeys = rotor.AsView(),
        },
    }};
    Scene scene;
    scene.Targets[PARENT_TARGET].BaseTransformLocal = {};
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare(tracks.AsView(), prepared, diagnostic) == SequenceStatus::Success);
    for (uint64 tick = 0; tick <= LAST_KEY_TICK; ++tick)
    {
        const float32 phase = static_cast<float32>(tick) / static_cast<float32>(LAST_KEY_TICK);
        const Overrides overrides = Extract(prepared, tick);
        const SequenceTargetOverride* blade = FindOverride(overrides, CHILD_TARGET);
        REQUIRE(blade != nullptr);
        const float32 angle = 4 * QUARTER_TURN * phase;
        REQUIRE(IsNear(blade->LocalToWorld.Columns[0], {math::Cos(angle), 0, -math::Sin(angle)}) == true);
        REQUIRE(IsNear(blade->LocalToWorld.Translation, {0, 2, 8 * phase}) == true);
    }
}

TEST_CASE("A world position keyed under an animated parent lands there at that tick", "[sequencer][extraction]")
{
    constexpr uint64 KEY_TICK = 60;
    const math::Vector3 requestedWorld{2, 3, -4};
    const foundation::StaticArray<SequenceRotationKey, 2> turn{{{0, MakeYaw(0)}, {LAST_KEY_TICK, MakeYaw(PI32 / 2)}}};
    foundation::StaticArray<SequenceVectorKey, 1> offset{{{KEY_TICK, {0, 2, 0}}}};
    const foundation::StaticArray<SequenceTrack, 2> tracks{{
        {
            .TrackId = ROTATION_TRACK,
            .BindingId = PARENT_BINDING,
            .Channel = SequenceChannel::Rotation,
            .RotationKeys = turn.AsView(),
        },
        {
            .TrackId = TRANSLATION_TRACK,
            .BindingId = CHILD_BINDING,
            .Channel = SequenceChannel::Translation,
            .VectorKeys = offset.AsView(),
        },
    }};
    const Scene scene;
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare(tracks.AsView(), prepared, diagnostic) == SequenceStatus::Success);
    const Overrides before = Extract(prepared, KEY_TICK);
    math::Affine3 worldToParent;
    REQUIRE(math::TryInverse(FindOverride(before, CHILD_TARGET)->ParentToWorld, worldToParent) ==
            math::MathStatus::Success);
    offset[0].Value = math::TransformPoint(worldToParent, requestedWorld);
    REQUIRE(scene.Prepare(tracks.AsView(), prepared, diagnostic) == SequenceStatus::Success);
    CHECK(IsNear(FindOverride(Extract(prepared, KEY_TICK), CHILD_TARGET)->LocalToWorld.Translation, requestedWorld) ==
          true);
    // It is a parent-local key, not a world-space constraint at every later time.
    CHECK(IsNear(FindOverride(Extract(prepared, LAST_KEY_TICK), CHILD_TARGET)->LocalToWorld.Translation,
                 requestedWorld) == false);
}

TEST_CASE("Small motion far from the origin reports the resolution float32 can achieve", "[sequencer][extraction]")
{
    constexpr float32 STEP = 0.01F;
    constexpr float32 FAR_AWAY = 900000.0F;
    constexpr float64 FAR_SPACING = 0.0625;
    const foundation::StaticArray<SequenceVectorKey, 2> nearby{{{0, {0, 0, 0}}, {LAST_KEY_TICK, {STEP, 0, 0}}}};
    const SequenceTrack track
    {
        .TrackId = TRANSLATION_TRACK,
        .BindingId = CHILD_BINDING,
        .Channel = SequenceChannel::Translation,
        .VectorKeys = nearby.AsView(),
    };
    Scene scene;
    scene.Targets[PARENT_TARGET].BaseTransformLocal = {};
    PreparedSequenceScene prepared;
    SequenceDiagnostic diagnostic;
    REQUIRE(scene.Prepare({&track, 1}, prepared, diagnostic) == SequenceStatus::Success);
    const math::Affine3 accepted = Extract(prepared, LAST_KEY_TICK)[0].LocalToWorld;
    CHECK(IsNear(accepted.Translation, {STEP, 0, 0}, TOLERANCE * STEP) == true);

    // The same authored motion under a distant parent would quantize to its start position.
    scene.Targets[PARENT_TARGET].BaseTransformLocal.Translation = {FAR_AWAY, 0, 0};
    CHECK(FAR_AWAY + STEP == FAR_AWAY);
    CHECK(scene.Prepare({&track, 1}, prepared, diagnostic) == SequenceStatus::InsufficientPrecision);
    CHECK(diagnostic.TrackId == TRANSLATION_TRACK);
    CHECK(diagnostic.BindingId == CHILD_BINDING);
    CHECK(diagnostic.Index == CHILD_TARGET);
    CHECK(diagnostic.AchievableResolutionWorld == FAR_SPACING);
    CHECK(Extract(prepared, LAST_KEY_TICK)[0].LocalToWorld == accepted);

    // A static far object is stable: only animated positions are held to the resolution.
    const SequenceVisibilityKey hidden{ .IsVisible = false };
    const SequenceTrack visibility
    {
        .TrackId = VISIBILITY_TRACK,
        .BindingId = CHILD_BINDING,
        .Channel = SequenceChannel::Visibility,
        .VisibilityKeys = {&hidden, 1},
    };
    REQUIRE(scene.Prepare({&visibility, 1}, prepared, diagnostic) == SequenceStatus::Success);
    CHECK(Extract(prepared, 0)[0].HasTransform == false);
    CHECK(Extract(prepared, 0)[0].IsVisible == false);
}
