#include <ludus/content/sequence_content/sequence_edit.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/path.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/sequencer/time.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string>
#include <string_view>

using namespace ludus::content::sequence_content;
using ludus::content::Bytes;
using ludus::foundation::float32;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace foundation = ludus::foundation;
namespace sequencer = ludus::gameplay::sequencer;
namespace identity = foundation::identity;
namespace math = foundation::math;

namespace
{
constexpr uint64 CAMERA = 1;
constexpr uint64 WIDE_CAMERA = 2;
constexpr uint64 CRATE = 3;
constexpr uint64 LAMP = 4;
constexpr uint64 CAMERA_TRACK = 10;
constexpr uint64 CRATE_TRACK = 11;
constexpr uint64 LAMP_TRACK = 12;
constexpr uint64 SPIN_TRACK = 13;
constexpr uint64 SECOND = sequencer::FLICKS_PER_SECOND;
constexpr uint64 END = 4 * SECOND;

identity::Uuid ParseUuid(std::string_view text)
{
    identity::Uuid value{};
    REQUIRE(identity::TryParseUuid(text.data(), text.size(), identity::UuidPolicy::RequireVersion4, value) ==
            identity::UuidStatus::Success);
    return value;
}

/// Whether an operation succeeded; its field path is reported when it did not.
void RequireSuccess(SequenceContentStatus status, const SequenceContentError& error)
{
    INFO(error.Reason.View() << ", " << error.Field.View() << ", sequence status "
                             << static_cast<int>(error.Sequence.Status) << ", track " << error.Sequence.TrackId);
    REQUIRE(status == SequenceContentStatus::Success);
}

SequenceKey MakeTranslation(uint64 tick, math::Vector3 value)
{
    return { .Tick = tick, .Channel = sequencer::SequenceChannel::Translation, .Vector = value };
}

SequenceKey MakeCameraPosition(uint64 tick, math::Vector3d value)
{
    return { .Tick = tick, .Channel = sequencer::SequenceChannel::CameraPosition, .PositionWorld = value };
}

SequenceBindingRecord MakeCamera(uint64 bindingId)
{
    SequenceBindingRecord binding;
    binding.BindingId = bindingId;
    binding.Camera.Lens = { .VerticalFov = 1, .NearPlane = 0.1F, .FarPlane = 100 };
    return binding;
}

SequenceBindingRecord MakeObject(uint64 bindingId, std::string_view object)
{
    SequenceBindingRecord binding;
    binding.BindingId = bindingId;
    binding.Kind = sequencer::SequenceBindingKind::WorldObject;
    binding.Object = identity::SourceObjectId{ParseUuid(object)};
    // Both objects deliberately share one display name: a label is never an identity.
    REQUIRE(binding.Label.Set("Crate") == true);
    return binding;
}

SequenceTrackRecord MakeTrack(uint64 trackId, uint64 bindingId, sequencer::SequenceChannel channel)
{
    return { .TrackId = trackId, .BindingId = bindingId, .Channel = channel };
}

/// One sequence camera and two same-named objects, each with its own moving track.
SequenceDocument MakeDocument()
{
    SequenceDocument document;
    document.Sequence = identity::AssetId{ParseUuid("8a2b4c6d-1e3f-4a5b-9c7d-2e4f6a8b0c1d")};
    document.World.Document = identity::AssetId{ParseUuid("0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d")};
    document.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    document.PlaybackEndTick = END;
    SequenceContentError error;
    RequireSuccess(TryAddSequenceBinding(MakeCamera(CAMERA), document, error), error);
    RequireSuccess(TryAddSequenceBinding(MakeObject(CRATE, "5d1f0e7a-93c2-4b8e-a4f6-1e2d3c4b5a69"), document, error),
                   error);
    RequireSuccess(TryAddSequenceBinding(MakeObject(LAMP, "6e2f1a8b-a4d3-4c9f-b5a7-2f3e4d5c6b7a"), document, error),
                   error);
    RequireSuccess(TryAddSequenceTrack(MakeTrack(CAMERA_TRACK, CAMERA, sequencer::SequenceChannel::CameraPosition),
                                       MakeCameraPosition(0, {0, 1, 10}),
                                       document,
                                       error),
                   error);
    RequireSuccess(TrySetSequenceKey(CAMERA_TRACK, MakeCameraPosition(END, {0, 1, -10}), document, error), error);
    RequireSuccess(TryAddSequenceTrack(MakeTrack(CRATE_TRACK, CRATE, sequencer::SequenceChannel::Translation),
                                       MakeTranslation(0, {0, 0, 0}),
                                       document,
                                       error),
                   error);
    RequireSuccess(TryAddSequenceTrack(MakeTrack(LAMP_TRACK, LAMP, sequencer::SequenceChannel::Translation),
                                       MakeTranslation(0, {5, 0, 0}),
                                       document,
                                       error),
                   error);
    // Interleaved insertion checks that growing one track shifts the other tracks of its storage.
    RequireSuccess(TrySetSequenceKey(CRATE_TRACK, MakeTranslation(END, {4, 0, 0}), document, error), error);
    RequireSuccess(TrySetSequenceKey(LAMP_TRACK, MakeTranslation(END, {5, 4, 0}), document, error), error);
    RequireSuccess(TrySetSequenceKey(CRATE_TRACK, MakeTranslation(SECOND, {2, 0, 0}), document, error), error);
    return document;
}

std::string Write(const SequenceDocument& document)
{
    Bytes bytes;
    SequenceContentError error;
    RequireSuccess(TryWriteSequenceSource(document, bytes, error), error);
    return std::string(bytes.String());
}

/// Canonical text of one track's keys, independent of its storage offset.
std::string DescribeTrack(const SequenceDocument& document, uint64 trackId)
{
    const usize index = FindSequenceTrack(document, trackId);
    REQUIRE(index != sequencer::SEQUENCE_NO_INDEX);
    std::string text = std::to_string(document.Tracks[index].BindingId);
    SequenceKey key;
    for (usize keyIndex = 0; TryGetSequenceKey(document, index, keyIndex, key) == true; ++keyIndex)
    {
        text += " " + std::to_string(key.Tick) + ":" + std::to_string(key.Vector.X) + "," +
                std::to_string(key.Vector.Y) + "," + std::to_string(key.PositionWorld.Z) + "," +
                std::to_string(key.Rotation.W);
    }
    return text;
}
} // namespace

TEST_CASE("Editing or muting one of several concurrent tracks leaves the others equal", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string camera = DescribeTrack(document, CAMERA_TRACK);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);

    RequireSuccess(TryMoveSequenceKey({CRATE_TRACK, SECOND}, 2 * SECOND, document, error), error);
    RequireSuccess(TrySetSequenceKey(CRATE_TRACK, MakeTranslation(3 * SECOND, {3, 0, 0}), document, error), error);
    RequireSuccess(TryRemoveSequenceKey({CRATE_TRACK, 0}, document, error), error);
    RequireSuccess(TrySetSequenceTrackEnabled(CRATE_TRACK, false, document, error), error);
    CHECK(DescribeTrack(document, CAMERA_TRACK) == camera);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
    CHECK(document.Tracks[FindSequenceTrack(document, CRATE_TRACK)].IsEnabled == false);

    SequenceDocument reopened;
    const std::string source = Write(document);
    RequireSuccess(TryReadSequenceSource(source, reopened, error), error);
    CHECK(Write(reopened) == source);
    CHECK(DescribeTrack(reopened, CRATE_TRACK) == DescribeTrack(document, CRATE_TRACK));

    RequireSuccess(TryRemoveSequenceTrack(CRATE_TRACK, document, error), error);
    CHECK(DescribeTrack(document, CAMERA_TRACK) == camera);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
}

TEST_CASE("A second enabled writer names both tracks and preserves the sequence", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string before = Write(document);
    const SequenceTrackRecord* savedTracks = document.Tracks.GetData();
    const SequenceTrackRecord second = MakeTrack(SPIN_TRACK, CRATE, sequencer::SequenceChannel::Translation);
    CHECK(TryAddSequenceTrack(second, MakeTranslation(0, {9, 0, 0}), document, error) ==
          SequenceContentStatus::InvalidSequence);
    CHECK(error.Sequence.Status == sequencer::SequenceStatus::ConflictingWriter);
    CHECK(error.Sequence.TrackId + error.Sequence.OtherTrackId == CRATE_TRACK + SPIN_TRACK);
    CHECK(document.Tracks.GetData() == savedTracks);
    CHECK(Write(document) == before);

    // The repair an editor offers: mute the first writer, then add the replacement.
    RequireSuccess(TrySetSequenceTrackEnabled(CRATE_TRACK, false, document, error), error);
    RequireSuccess(TryAddSequenceTrack(second, MakeTranslation(0, {9, 0, 0}), document, error), error);
    CHECK(TrySetSequenceTrackEnabled(CRATE_TRACK, true, document, error) == SequenceContentStatus::InvalidSequence);
}

TEST_CASE("Retiming one channel shifts only its selected keys and refuses a collision", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string camera = DescribeTrack(document, CAMERA_TRACK);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);
    constexpr ludus::foundation::int64 HALF_SECOND = SECOND / 2;

    RequireSuccess(TryShiftSequenceKeys(CRATE_TRACK, 1, END - 1, HALF_SECOND, document, error), error);
    SequenceKey key;
    const usize crate = FindSequenceTrack(document, CRATE_TRACK);
    REQUIRE(TryGetSequenceKey(document, crate, 1, key) == true);
    CHECK(key.Tick == SECOND + HALF_SECOND);
    CHECK(key.Vector == math::Vector3{2, 0, 0});
    CHECK(DescribeTrack(document, CAMERA_TRACK) == camera);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);

    const std::string before = Write(document);
    constexpr ludus::foundation::int64 PAST_END = 3 * SECOND;
    CHECK(TryShiftSequenceKeys(CRATE_TRACK, 1, END - 1, PAST_END, document, error) ==
          SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "tracks[1].keys[2].tick");
    CHECK(TryShiftSequenceKeys(CRATE_TRACK, 1, END - 1, -2 * HALF_SECOND - HALF_SECOND, document, error) ==
          SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "tracks[1].keys[0].tick");
    CHECK(TryShiftSequenceKeys(CRATE_TRACK, 0, END, -1, document, error) == SequenceContentStatus::Limit);
    CHECK(TryShiftSequenceKeys(CRATE_TRACK, 1, 2, 1, document, error) == SequenceContentStatus::Malformed);
    CHECK(TryMoveSequenceKey({CRATE_TRACK, 0}, END, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "tracks[1].keys[2].tick");
    CHECK(error.Sequence.TrackId == CRATE_TRACK);
    CHECK(Write(document) == before);
}

TEST_CASE("Reordering rows keeps track and binding identities with equal names", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string crate = DescribeTrack(document, CRATE_TRACK);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);
    const std::string camera = DescribeTrack(document, CAMERA_TRACK);
    RequireSuccess(TryReorderSequenceTrack(LAMP_TRACK, 0, document, error), error);
    CHECK(document.Tracks[0].TrackId == LAMP_TRACK);
    CHECK(DescribeTrack(document, CRATE_TRACK) == crate);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
    CHECK(DescribeTrack(document, CAMERA_TRACK) == camera);
    // An edit after the reorder still reaches the named track, not its former row.
    RequireSuccess(TrySetSequenceKey(CRATE_TRACK, MakeTranslation(SECOND, {7, 0, 0}), document, error), error);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
    CHECK(TryReorderSequenceTrack(LAMP_TRACK, document.Tracks.GetSize(), document, error) ==
          SequenceContentStatus::Malformed);
}

TEST_CASE("Retargeting a binding keeps its identity, tracks and keys", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string crate = DescribeTrack(document, CRATE_TRACK);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);
    const SequenceBindingRecord replacement = MakeObject(LAMP, "7f3a2b9c-b5e4-4d0a-86b8-3a4f5e6d7c8b");
    RequireSuccess(TryRetargetSequenceBinding(CRATE, replacement, document, error), error);
    const SequenceBindingRecord& binding = document.Bindings[FindSequenceBinding(document, CRATE)];
    CHECK(binding.BindingId == CRATE);
    CHECK(binding.Object == replacement.Object);
    CHECK(DescribeTrack(document, CRATE_TRACK) == crate);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
    const std::string before = Write(document);
    CHECK(TryRetargetSequenceBinding(CAMERA, replacement, document, error) == SequenceContentStatus::Malformed);
    CHECK(TryRetargetSequenceBinding(CRATE, MakeCamera(CRATE), document, error) == SequenceContentStatus::Malformed);
    CHECK(Write(document) == before);
}

TEST_CASE("Camera cuts split, replace, merge and follow the playback range", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    REQUIRE(document.CameraSelection.GetSize() == 1);
    CHECK(document.CameraSelection[0].EndTick == END);
    RequireSuccess(TryAddSequenceBinding(MakeCamera(WIDE_CAMERA), document, error), error);
    CHECK(document.CameraSelection.GetSize() == 1);
    RequireSuccess(TrySetSequenceCameraCut(2 * SECOND, WIDE_CAMERA, document, error), error);
    REQUIRE(document.CameraSelection.GetSize() == 2);
    CHECK(document.CameraSelection[0].EndTick == 2 * SECOND);
    CHECK(document.CameraSelection[1].CameraBindingId == WIDE_CAMERA);

    const std::string before = Write(document);
    CHECK(TryRemoveSequenceBinding(WIDE_CAMERA, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(error.Sequence.Status == sequencer::SequenceStatus::InvalidSelection);
    CHECK(TrySetSequencePlaybackRange(0, SECOND, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "camera_selection[1].start");
    CHECK(TrySetSequencePlaybackRange(3 * SECOND, END, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "camera_selection[0].end");
    CHECK(TrySetSequencePlaybackRange(SECOND, SECOND, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(TrySetSequenceCameraCut(END, CAMERA, document, error) == SequenceContentStatus::Malformed);
    CHECK(TrySetSequenceCameraCut(SECOND, CRATE, document, error) == SequenceContentStatus::InvalidSequence);
    CHECK(TryRemoveSequenceCameraCut(0, document, error) == SequenceContentStatus::Malformed);
    CHECK(Write(document) == before);

    RequireSuccess(TrySetSequencePlaybackRange(SECOND, 2 * END, document, error), error);
    CHECK(document.CameraSelection[0].StartTick == SECOND);
    CHECK(document.CameraSelection[1].EndTick == 2 * END);
    RequireSuccess(TryRemoveSequenceCameraCut(2 * SECOND, document, error), error);
    REQUIRE(document.CameraSelection.GetSize() == 1);
    RequireSuccess(TryRemoveSequenceBinding(WIDE_CAMERA, document, error), error);
    RequireSuccess(TryRemoveSequenceBinding(CAMERA, document, error), error);
    CHECK(document.CameraSelection.IsEmpty() == true);
    CHECK(FindSequenceTrack(document, CAMERA_TRACK) == sequencer::SEQUENCE_NO_INDEX);
    CHECK(GetNextSequenceId(document) == LAMP_TRACK + 1);
}

TEST_CASE("Rejected generic edits name their cause and keep the accepted sequence", "[sequence_edit]")
{
    constexpr uint64 UNKNOWN_ID = 99;
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const std::string before = Write(document);
    CHECK(TrySetSequenceKey(UNKNOWN_ID, MakeTranslation(1, {}), document, error) == SequenceContentStatus::Malformed);
    CHECK(error.Field.View() == "track id");
    CHECK(TrySetSequenceKey(CAMERA_TRACK, MakeTranslation(1, {}), document, error) == SequenceContentStatus::Malformed);
    CHECK(error.Field.View() == "tracks[0].channel");
    CHECK(TryRemoveSequenceBinding(UNKNOWN_ID, document, error) == SequenceContentStatus::Malformed);
    CHECK(TryRemoveSequenceKey({CRATE_TRACK, 1}, document, error) == SequenceContentStatus::Malformed);
    const float32 notFinite = std::numeric_limits<float32>::infinity();
    CHECK(TrySetSequenceKey(CRATE_TRACK, MakeTranslation(1, {notFinite, 0, 0}), document, error) ==
          SequenceContentStatus::InvalidSequence);
    CHECK(TryAddSequenceTrack(MakeTrack(CRATE_TRACK, LAMP, sequencer::SequenceChannel::Scale),
                              { .Channel = sequencer::SequenceChannel::Scale, .Vector = {1, 1, 1} },
                              document,
                              error) == SequenceContentStatus::InvalidSequence);
    CHECK(Write(document) == before);

    const SequenceKey shown{ .Channel = sequencer::SequenceChannel::Visibility };
    RequireSuccess(TryAddSequenceTrack(MakeTrack(SPIN_TRACK, LAMP, sequencer::SequenceChannel::Visibility),
                                       shown,
                                       document,
                                       error),
                   error);
    CHECK(TryRemoveSequenceKey({SPIN_TRACK, 0}, document, error) == SequenceContentStatus::InvalidSequence);
}

TEST_CASE("The flick timebase holds exact frame keys and converts without rounding", "[sequence_edit]")
{
    constexpr uint32 AUDIO_TIMEBASE = 48000;
    constexpr uint64 FRAME = 7;
    const foundation::StaticArray<sequencer::SequenceFrameRate, 4> rates{{
        {24, 1},
        {30000, 1001},
        {60, 1},
        {90, 1},
    }};
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    for (const sequencer::SequenceFrameRate& rate : rates)
    {
        sequencer::SequenceTime time;
        REQUIRE(sequencer::TryGetSequenceFrameTime({ .Rate = rate, .TicksPerSecond = document.TicksPerSecond },
                                                   FRAME,
                                                   time) == sequencer::SequenceStatus::Success);
        CHECK(time.Numerator == 0);
        RequireSuccess(TrySetSequenceKey(LAMP_TRACK, MakeTranslation(time.Tick, {5, 1, 0}), document, error), error);
    }

    // Frame 7 at 24 Hz is 14000 ticks of 48000 Hz; the 30000/1001 Hz key is between two of them.
    const std::string before = Write(document);
    SequenceTimebaseConflict conflict;
    CHECK(TryConvertSequenceTimebase(AUDIO_TIMEBASE, document, conflict, error) ==
          SequenceContentStatus::InvalidSequence);
    CHECK(conflict.TrackId == LAMP_TRACK);
    CHECK(conflict.Tick != conflict.NearestTick);
    CHECK(Write(document) == before);

    // Applying each offered repair, and nothing else, makes the conversion exact.
    usize repairs = 0;
    while (TryConvertSequenceTimebase(AUDIO_TIMEBASE, document, conflict, error) != SequenceContentStatus::Success)
    {
        REQUIRE(conflict.TrackId == LAMP_TRACK);
        RequireSuccess(TryMoveSequenceKey({conflict.TrackId, conflict.Tick}, conflict.NearestTick, document, error),
                       error);
        ++repairs;
        REQUIRE(repairs <= rates.GetSize());
    }
    CHECK(conflict.TrackId == 0);
    CHECK(document.TicksPerSecond == AUDIO_TIMEBASE);
    CHECK(document.PlaybackEndTick == uint64{4} * AUDIO_TIMEBASE);
    CHECK(document.CameraSelection[0].EndTick == document.PlaybackEndTick);
    const std::string audio = Write(document);
    RequireSuccess(TryConvertSequenceTimebase(sequencer::FLICKS_PER_SECOND, document, conflict, error), error);
    RequireSuccess(TryConvertSequenceTimebase(AUDIO_TIMEBASE, document, conflict, error), error);
    CHECK(Write(document) == audio);
    CHECK(TryConvertSequenceTimebase(0, document, conflict, error) == SequenceContentStatus::Malformed);
}

TEST_CASE("Lens tracks survive edits to any track and keep focus keys at infinity", "[sequence_edit][physical]")
{
    constexpr uint64 FOCUS_TRACK = 20;
    constexpr uint64 STOP_TRACK = 21;
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    SequenceBindingRecord physical = MakeCamera(WIDE_CAMERA);
    physical.HasPhysicalSettings = true;
    physical.Camera.Lens.Projection = ludus::gameplay::camera::CameraProjection::PerspectiveFinite;
    physical.Physical.Lens.VerticalFov = physical.Camera.Lens.VerticalFov;
    physical.Physical.Lens.FNumber = 2.8F;
    physical.Physical.Effects.DepthOfField = ludus::gameplay::camera::CameraEffectPolicy::Physical;
    RequireSuccess(TryAddSequenceBinding(physical, document, error), error);
    const auto makeKey = [](uint64 tick, sequencer::SequenceChannel channel, float32 value) {
        return SequenceKey{ .Tick = tick, .Channel = channel, .Optics = value };
    };
    constexpr sequencer::SequenceChannel FOCUS = sequencer::SequenceChannel::CameraFocusDistance;
    constexpr sequencer::SequenceChannel STOP = sequencer::SequenceChannel::CameraFNumber;
    RequireSuccess(
        TryAddSequenceTrack(MakeTrack(FOCUS_TRACK, WIDE_CAMERA, FOCUS), makeKey(0, FOCUS, 2), document, error),
        error);
    RequireSuccess(TryAddSequenceTrack(MakeTrack(STOP_TRACK, WIDE_CAMERA, STOP), makeKey(0, STOP, 4), document, error),
                   error);
    // Both tracks share one array, so growing the first shifts the second.
    SequenceKey infinity = makeKey(SECOND, FOCUS, 1);
    infinity.IsInfinite = true;
    RequireSuccess(TrySetSequenceKey(FOCUS_TRACK, infinity, document, error), error);
    RequireSuccess(TryMoveSequenceKey({CRATE_TRACK, SECOND}, 2 * SECOND, document, error), error);
    RequireSuccess(TryMoveSequenceKey({FOCUS_TRACK, SECOND}, 3 * SECOND, document, error), error);

    SequenceDocument reopened;
    RequireSuccess(TryReadSequenceSource(Write(document), reopened, error), error);
    CHECK(reopened.Bindings[FindSequenceBinding(reopened, WIDE_CAMERA)].Physical == physical.Physical);
    SequenceKey key;
    REQUIRE(TryGetSequenceKey(reopened, FindSequenceTrack(reopened, FOCUS_TRACK), 1, key) == true);
    CHECK(key.Tick == 3 * SECOND);
    CHECK(key.IsInfinite == true);
    REQUIRE(TryGetSequenceKey(reopened, FindSequenceTrack(reopened, STOP_TRACK), 0, key) == true);
    CHECK(key.Optics == 4.0F);

    // A complete lens track would write the same lens as the settings.
    const std::string before = Write(document);
    SequenceKey lens{ .Channel = sequencer::SequenceChannel::CameraLens };
    lens.Lens = physical.Camera.Lens;
    CHECK(TryAddSequenceTrack(MakeTrack(SPIN_TRACK, WIDE_CAMERA, lens.Channel), lens, document, error) !=
          SequenceContentStatus::Success);
    CHECK(Write(document) == before);
}

TEST_CASE("Baking a prepared bend keeps authored holds, bounds and other writers", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    const foundation::StaticArray<SequenceKey, 5> controls{{
        MakeTranslation(0, {0, 0, 0}),
        MakeTranslation(SECOND / 2, {0, 0, 0}),
        MakeTranslation(SECOND, {2, 2, 0}),
        MakeTranslation(END - SECOND / 2, {4, 0, 0}),
        MakeTranslation(END, {4, 0, 0}),
    }};
    RequireSuccess(TryReplaceSequenceKeys(CRATE_TRACK, controls, document, error), error);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);
    const std::string original = Write(document);
    SequenceTravel travel
    {
        .TrackId = CRATE_TRACK,
        .Duration = END,
        .PositionError = 0.01,
        .MaxKeys = 512,
        .Revision = 56,
        .ShouldCheckClearance = true,
        .StartX = 1.95,
        .EndX = 2.05,
        .MinimumY = 1.9,
    };
    SequenceTravelReport report;
    SECTION("author timing and direct access to the intermediate pose")
    {
        RequireSuccess(TryBakeSequenceTravel(travel, document, report, error), error);
        CHECK(report.MaximumError <= travel.PositionError);
        CHECK(report.KeyCount > controls.GetSize());
        CHECK(report.Revision == 56);
        CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
        SequenceDocument reopened;
        RequireSuccess(TryReadSequenceSource(Write(document), reopened, error), error);
        const usize index = FindSequenceTrack(reopened, CRATE_TRACK);
        REQUIRE(reopened.Tracks[index].KeyCount == report.KeyCount);
        for (const SequenceKey& control : controls)
        {
            SequenceKey stored;
            REQUIRE(TryGetSequenceKey(reopened, index, FindSequenceKey(reopened, index, control.Tick), stored) == true);
            CHECK(stored.Tick == control.Tick);
            CHECK(stored.Vector == control.Vector);
        }
    }
    SECTION("constant speed and duration changes preserve geometry")
    {
        travel.Timing = TravelTiming::ConstantSpeed;
        RequireSuccess(TryBakeSequenceTravel(travel, document, report, error), error);
        const usize index = FindSequenceTrack(document, CRATE_TRACK);
        SequenceKey middle;
        REQUIRE(TryGetSequenceKey(document, index, FindSequenceKey(document, index, END / 2), middle) == true);
        CHECK(math::Distance(middle.Vector, {2, 2, 0}) < 0.001F);
        SequenceDocument retimed;
        RequireSuccess(TryReadSequenceSource(original, retimed, error), error);
        travel.Duration = END / 2;
        SequenceTravelReport second;
        RequireSuccess(TryBakeSequenceTravel(travel, retimed, second, error), error);
        CHECK(second.Revision == report.Revision);
        REQUIRE(second.KeyCount == report.KeyCount);
        for (usize i = 0; i < report.KeyCount; ++i)
        {
            SequenceKey first;
            SequenceKey last;
            REQUIRE(TryGetSequenceKey(document, index, i, first) == true);
            REQUIRE(TryGetSequenceKey(retimed, index, i, last) == true);
            CHECK(first.Tick == last.Tick * 2);
            CHECK(first.Vector == last.Vector);
        }
    }
    SECTION("budget, collision and subframe clearance rejection are atomic")
    {
        travel.MaxKeys = 2;
        CHECK(TryBakeSequenceTravel(travel, document, report, error) != SequenceContentStatus::Success);
        CHECK(error.Reason.View().find("budget") != std::string_view::npos);
        CHECK(Write(document) == original);
        travel.MaxKeys = 512;
        travel.StartX = 1.901;
        travel.EndX = 1.902;
        travel.MinimumY = 2.1;
        CHECK(TryBakeSequenceTravel(travel, document, report, error) != SequenceContentStatus::Success);
        CHECK(report.LastTick > report.FirstTick);
        CHECK(Write(document) == original);
        const foundation::StaticArray<SequenceKey, 2> duplicate{{controls[0], controls[0]}};
        CHECK(TryReplaceSequenceKeys(CRATE_TRACK, duplicate, document, error) != SequenceContentStatus::Success);
        CHECK(Write(document) == original);
    }
}

TEST_CASE("An uneven camera bend stays within the reported bake error at off-key times", "[sequence_edit]")
{
    namespace geometry = foundation::geometry;
    using foundation::float64;
    constexpr usize POINT_COUNT = 5;
    constexpr usize SPAN_COUNT = POINT_COUNT - 1;
    constexpr usize STEPS = 4096;
    constexpr usize PROBES = 71;
    const foundation::StaticArray<math::Vector3d, POINT_COUNT> points{{
        {-8, 0, 2},
        {0, 0, 2},
        {0.125, 0.25, 2},
        {0, 0.5, 2},
        {-8, 1, 2},
    }};
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    foundation::StaticArray<SequenceKey, POINT_COUNT> keys{};
    for (usize i = 0; i < POINT_COUNT; ++i)
    {
        keys[i] = MakeCameraPosition(i * SECOND, points[i]);
    }
    RequireSuccess(TryReplaceSequenceKeys(CAMERA_TRACK, keys, document, error), error);
    SequenceKey turn{ .Tick = SECOND, .Channel = sequencer::SequenceChannel::CameraRotation, .Rotation = {0, 0, 0, 1} };
    RequireSuccess(TryAddSequenceTrack(MakeTrack(SPIN_TRACK, CAMERA, turn.Channel), turn, document, error), error);
    turn.Tick = 2 * SECOND;
    turn.Rotation = {0, 1, 0, 0};
    RequireSuccess(TrySetSequenceKey(SPIN_TRACK, turn, document, error), error);
    const std::string rotation = DescribeTrack(document, SPIN_TRACK);
    const SequenceTravel settings
    {
        .TrackId = CAMERA_TRACK,
        .Duration = END,
        .PositionError = 0.01,
        .MaxKeys = 1024,
        .Revision = 17,
    };
    SequenceTravelReport report;
    RequireSuccess(TryBakeSequenceTravel(settings, document, report, error), error);
    REQUIRE(report.MaximumError <= settings.PositionError);
    SequenceDocument reopened;
    RequireSuccess(TryReadSequenceSource(Write(document), reopened, error), error);
    CHECK(DescribeTrack(reopened, SPIN_TRACK) == rotation);
    const usize row = FindSequenceTrack(reopened, CAMERA_TRACK);
    REQUIRE(reopened.Tracks[row].KeyCount == report.KeyCount);

    // Integrate the original double-precision cubics on a dense uniform parameter grid.
    // This oracle uses neither DistanceMap nor the bake's inversion or subdivision rule.
    foundation::StaticArray<geometry::PathSpanSource, SPAN_COUNT> spans{};
    usize count = 0;
    REQUIRE(geometry::TryConvertCentripetalCatmullRom(points, false, 0.000001, spans, count) ==
            geometry::GeometryStatus::Success);
    REQUIRE(count == SPAN_COUNT);
    float64 maximum = 0;
    for (usize i = 0; i < count; ++i)
    {
        const auto evaluate = [&](usize step) {
            const float64 t = static_cast<float64>(step) / STEPS;
            const float64 u = 1 - t;
            const foundation::StaticArray<math::Vector3d, geometry::SPAN_CONTROL_COUNT>& control = spans[i].Control;
            return control[0] * (u * u * u) + control[1] * (3 * u * u * t) + control[2] * (3 * u * t * t) +
                   control[3] * (t * t * t);
        };
        foundation::StaticArray<float64, STEPS + 1> distance{};
        for (usize step = 1; step <= STEPS; ++step)
        {
            distance[step] = distance[step - 1] + math::Distance(evaluate(step), evaluate(step - 1));
        }
        usize step = 1;
        for (usize j = 1; j < PROBES; ++j)
        {
            const uint64 offset = SECOND * j / PROBES;
            const float64 target = distance[STEPS] * static_cast<float64>(offset) / SECOND;
            while (step < STEPS && distance[step] < target)
            {
                ++step;
            }
            const float64 fraction = (target - distance[step - 1]) / (distance[step] - distance[step - 1]);
            const math::Vector3d expected = evaluate(step - 1) * (1 - fraction) + evaluate(step) * fraction;
            const uint64 tick = i * SECOND + offset;
            const usize next = FindSequenceKey(reopened, row, tick);
            SequenceKey before;
            SequenceKey after;
            REQUIRE(TryGetSequenceKey(reopened, row, next - 1, before) == true);
            REQUIRE(TryGetSequenceKey(reopened, row, next, after) == true);
            const float64 alpha =
                static_cast<float64>(tick - before.Tick) / static_cast<float64>(after.Tick - before.Tick);
            const math::Vector3d actual = before.PositionWorld * (1 - alpha) + after.PositionWorld * alpha;
            maximum = math::Max(maximum, math::Distance(actual, expected));
        }
    }
    CHECK(maximum <= report.MaximumError);
}

TEST_CASE("Easing rests at every pose, keeps holds and steps and stays within its bound", "[sequence_edit]")
{
    using foundation::float64;
    constexpr usize PROBES = 997;
    constexpr usize CONTROL_COUNT = 5;
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    foundation::StaticArray<SequenceKey, CONTROL_COUNT> controls{{
        MakeTranslation(0, {0, 0, 0}),
        MakeTranslation(SECOND, {4, 2, 0}),
        MakeTranslation(2 * SECOND, {4, 2, 0}),
        MakeTranslation(3 * SECOND, {1, 2, 0}),
        MakeTranslation(END, {0, 0, 0}),
    }};
    controls[3].Interpolation = sequencer::SequenceInterpolation::Step;
    RequireSuccess(TryReplaceSequenceKeys(CRATE_TRACK, controls, document, error), error);
    const std::string lamp = DescribeTrack(document, LAMP_TRACK);
    const SequenceEase ease{ .TrackId = CRATE_TRACK, .MaximumError = 0.01, .MaxKeys = 512 };
    SequenceEaseReport report;
    RequireSuccess(TryEaseSequenceKeys(ease, document, report, error), error);
    CHECK(report.MaximumError > 0);
    CHECK(report.MaximumError <= ease.MaximumError);
    CHECK(DescribeTrack(document, LAMP_TRACK) == lamp);
    SequenceDocument reopened;
    RequireSuccess(TryReadSequenceSource(Write(document), reopened, error), error);
    const usize row = FindSequenceTrack(reopened, CRATE_TRACK);
    REQUIRE(reopened.Tracks[row].KeyCount == report.KeyCount);
    usize previous = 0;
    for (usize i = 0; i < CONTROL_COUNT; ++i)
    {
        SequenceKey pose;
        const usize position = FindSequenceKey(reopened, row, controls[i].Tick);
        REQUIRE(TryGetSequenceKey(reopened, row, position, pose) == true);
        CHECK(pose.Tick == controls[i].Tick);
        CHECK(pose.Vector == controls[i].Vector);
        CHECK(pose.Interpolation == controls[i].Interpolation);
        // Only the first and third spans both move and blend linearly.
        if (i > 0)
        {
            CHECK((position - previous > 1) == (i == 1 || i == 3));
        }
        previous = position;
    }
    float64 maximum = 0;
    float64 travelled = 0;
    float64 slowest = 1;
    float64 fastest = 0;
    for (usize probe = 1; probe <= PROBES; ++probe)
    {
        const uint64 tick = SECOND * probe / PROBES;
        const usize next = FindSequenceKey(reopened, row, tick);
        SequenceKey before;
        SequenceKey after;
        REQUIRE(TryGetSequenceKey(reopened, row, next - 1, before) == true);
        REQUIRE(TryGetSequenceKey(reopened, row, next, after) == true);
        const float64 alpha = static_cast<float64>(tick - before.Tick) / static_cast<float64>(after.Tick - before.Tick);
        const float64 actual =
            static_cast<float64>(before.Vector.X) * (1 - alpha) + static_cast<float64>(after.Vector.X) * alpha;
        const float64 u = static_cast<float64>(tick) / static_cast<float64>(SECOND);
        maximum = math::Max(maximum, math::Abs(actual - 4 * u * u * (3 - 2 * u)));
        slowest = math::Min(slowest, actual - travelled);
        fastest = math::Max(fastest, actual - travelled);
        travelled = actual;
    }
    CHECK(maximum <= report.MaximumError + 0.000001);
    // Never backward, and the middle moves well over a linear span's constant step.
    CHECK(slowest >= 0);
    CHECK(fastest * PROBES > 4 * 1.4);
}

TEST_CASE("Easing a hinge stays on its arc and starts slowly", "[sequence_edit]")
{
    using foundation::float64;
    constexpr float64 DEGREE = math::kPi / 180;
    for (const float32 degrees : {90.0F, 180.0F, 0.5F})
    {
        CAPTURE(degrees);
        SequenceDocument document = MakeDocument();
        SequenceContentError error;
        SequenceKey pose{ .Channel = sequencer::SequenceChannel::Rotation, .Rotation = {0, 0, 0, 1} };
        RequireSuccess(TryAddSequenceTrack(MakeTrack(SPIN_TRACK, CRATE, pose.Channel), pose, document, error), error);
        pose.Tick = 2 * SECOND;
        REQUIRE(math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(degrees), pose.Rotation) ==
                math::MathStatus::Success);
        if (degrees == 180)
        {
            // An exact half turn exercises the tie that playback breaks toward a positive axis.
            pose.Rotation = {0, 1, 0, 0};
        }
        RequireSuccess(TrySetSequenceKey(SPIN_TRACK, pose, document, error), error);
        const SequenceEase ease{ .TrackId = SPIN_TRACK, .MaximumError = 0.1 * DEGREE, .MaxKeys = 512 };
        SequenceEaseReport report;
        RequireSuccess(TryEaseSequenceKeys(ease, document, report, error), error);
        CHECK(report.MaximumError <= ease.MaximumError);
        // Even a turn smaller than the bound's worth of keys must not collapse to linear playback.
        CHECK(report.KeyCount >= 5);
        const usize row = FindSequenceTrack(document, SPIN_TRACK);
        for (usize i = 0; i < report.KeyCount; ++i)
        {
            SequenceKey key;
            REQUIRE(TryGetSequenceKey(document, row, i, key) == true);
            const float64 u = static_cast<float64>(key.Tick) / static_cast<float64>(2 * SECOND);
            const float64 expected = static_cast<float64>(degrees) * u * u * (3 - 2 * u);
            const float64 angle =
                2 * math::Atan2(static_cast<float64>(key.Rotation.Y), static_cast<float64>(key.Rotation.W)) / DEGREE;
            CHECK(math::Abs(angle - expected) < 0.001);
            CHECK(key.Rotation.X == 0);
            CHECK(key.Rotation.Z == 0);
        }
    }
}

TEST_CASE("A refused ease names the repair and keeps every key", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    SequenceEaseReport report;
    const auto requireRefusal = [&](const SequenceEase& ease) {
        const std::string before = Write(document);
        CHECK(TryEaseSequenceKeys(ease, document, report, error) != SequenceContentStatus::Success);
        CHECK(error.Reason.View().empty() == false);
        CHECK(Write(document) == before);
    };
    requireRefusal({ .TrackId = 99, .MaximumError = 0.01, .MaxKeys = 512 });
    requireRefusal({ .TrackId = CRATE_TRACK, .MaximumError = 0, .MaxKeys = 512 });
    requireRefusal(
    {
        .TrackId = CRATE_TRACK,
        .MaximumError = std::numeric_limits<foundation::float64>::infinity(),
        .MaxKeys = 512,
    });
    requireRefusal({ .TrackId = CRATE_TRACK, .MaximumError = 0.01, .MaxKeys = 8 });
    requireRefusal({ .TrackId = CRATE_TRACK, .MaximumError = 1e-300, .MaxKeys = 512 });
    // Three ticks cannot hold an ease.
    const foundation::StaticArray<SequenceKey, 2> close{{
        MakeTranslation(0, {0, 0, 0}),
        MakeTranslation(3, {1, 0, 0}),
    }};
    RequireSuccess(TryReplaceSequenceKeys(CRATE_TRACK, close, document, error), error);
    requireRefusal({ .TrackId = CRATE_TRACK, .MaximumError = 0.01, .MaxKeys = 512 });
    CHECK(report.LastTick == 3);
    const foundation::StaticArray<SequenceKey, 2> still{{
        MakeTranslation(0, {1, 0, 0}),
        MakeTranslation(SECOND, {1, 0, 0}),
    }};
    RequireSuccess(TryReplaceSequenceKeys(CRATE_TRACK, still, document, error), error);
    requireRefusal({ .TrackId = CRATE_TRACK, .MaximumError = 0.01, .MaxKeys = 512 });
}

TEST_CASE("Uniform travel pins both edges of an interior hold", "[sequence_edit]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    constexpr usize CONTROL_COUNT = 5;
    const foundation::StaticArray<SequenceKey, CONTROL_COUNT> controls{{
        MakeTranslation(0, {0, 0, 0}),
        MakeTranslation(SECOND / 2, {1, 1, 0}),
        MakeTranslation(SECOND, {2, 2, 0}),
        MakeTranslation(2 * SECOND, {2, 2, 0}),
        MakeTranslation(END, {4, 0, 0}),
    }};
    RequireSuccess(TryReplaceSequenceKeys(CRATE_TRACK, controls, document, error), error);
    const SequenceTravel travel
    {
        .TrackId = CRATE_TRACK,
        .Duration = END,
        .Timing = TravelTiming::ConstantSpeed,
        .PositionError = 0.01,
        .MaxKeys = 512,
    };
    SequenceTravelReport report;
    RequireSuccess(TryBakeSequenceTravel(travel, document, report, error), error);
    const usize row = FindSequenceTrack(document, CRATE_TRACK);
    const usize start = FindSequenceKey(document, row, SECOND);
    SequenceKey first;
    SequenceKey last;
    REQUIRE(TryGetSequenceKey(document, row, start, first) == true);
    REQUIRE(TryGetSequenceKey(document, row, start + 1, last) == true);
    CHECK(first.Tick == SECOND);
    CHECK(last.Tick == 2 * SECOND);
    CHECK(first.Vector == math::Vector3{2, 2, 0});
    CHECK(last.Vector == first.Vector);
}
