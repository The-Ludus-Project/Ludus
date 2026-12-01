// A2 compressed clips: cook and admission round trips, the track-to-joint map and exact cooked
// defaults on full-pose and single-track decode, timeline mapping, and rejection of malformed
// packages before decode with the published generation preserved.

#include "clip_fixtures.hpp"
#include "codec_fixtures.hpp"

#include <ludus/animation/compressed_clip.hpp>
#include <ludus/animation/cook/compressed_clip_cook.hpp>
#include <ludus/animation/format/compressed_clip.h>
#include <ludus/foundation/base/byte_order.hpp>

#include <acl/core/hash.h>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <limits>

using namespace ludus::animation;
using namespace ludus::animation::test;
namespace foundation = ludus::foundation;
using foundation::uint8;

namespace
{
/// Codec reconstruction budget of the default cook at the rig's measured points, in meters.
constexpr float32 POINT_ERROR_BUDGET_METERS = 5e-4F;
/// Probes per sample interval when comparing against the reference sampler between keys.
constexpr usize PROBES_PER_INTERVAL = 4;
/// Offsets of the ACL payload's fields used to build malformed payloads.
constexpr usize ACL_RAW_SIZE_OFFSET = 0;
constexpr usize ACL_HASHED_BEGIN = 8;
constexpr usize ACL_TRANSFORM_HEADER = 32;
constexpr usize ACL_CLIP_RANGE_OFFSET_FIELD = ACL_TRANSFORM_HEADER + 12 * sizeof(uint32);
constexpr usize ACL_SEGMENT_HEADERS_OFFSET_FIELD = ACL_TRANSFORM_HEADER + 9 * sizeof(uint32);
/// Offset of the header's PayloadBytes field and of the first track record's joint identity.
constexpr usize LACL_PAYLOAD_BYTES_FIELD = ludus::animation::format::COMPRESSED_CLIP_HEADER_BYTES - sizeof(uint32);
constexpr usize LACL_FIRST_TRACK = ludus::animation::format::COMPRESSED_CLIP_HEADER_BYTES;
constexpr usize LACL_TRACK_ROTATION_X = LACL_FIRST_TRACK + sizeof(uint64);

uint32 ReadUint32(const foundation::Array<uint8>& bytes, usize offset)
{
    uint32 value = 0;
    REQUIRE(
        foundation::TryReadLittleEndian(foundation::BorrowedView<const uint8>{bytes.GetData() + offset, sizeof(uint32)},
                                        value) == true);
    return value;
}

void WriteUint32(foundation::Array<uint8>& inoutBytes, usize offset, uint32 value)
{
    REQUIRE(foundation::TryWriteLittleEndian(
                value,
                foundation::BorrowedView<uint8>{inoutBytes.GetData() + offset, sizeof(uint32)}) == true);
}

usize GetPayloadOffset(const foundation::Array<uint8>& package)
{
    const uint32 payloadBytes = ReadUint32(package, LACL_PAYLOAD_BYTES_FIELD);
    return package.GetSize() - payloadBytes;
}

/// Recompute the ACL payload hash so a test reaches the structural checks behind it.
void RehashPayload(foundation::Array<uint8>& inoutPackage)
{
    const usize payload = GetPayloadOffset(inoutPackage);
    const usize payloadBytes = inoutPackage.GetSize() - payload;
    const uint32 hash =
        acl::hash32(inoutPackage.GetData() + payload + ACL_HASHED_BEGIN, payloadBytes - ACL_HASHED_BEGIN);
    WriteUint32(inoutPackage, payload + sizeof(uint32), hash);
}

foundation::Array<uint8> CopyBytes(const foundation::Array<uint8>& bytes)
{
    foundation::Array<uint8> copy;
    REQUIRE(copy.TryResize(bytes.GetSize()) == true);
    for (usize index = 0; index < bytes.GetSize(); ++index)
    {
        copy[index] = bytes[index];
    }
    return copy;
}

AnimationStatus Admit(const foundation::Array<uint8>& package, const Skeleton& skeleton, CompressedClip& inoutClip)
{
    return TryPrepareCompressedClip({package.GetData(), package.GetSize()}, skeleton, {}, inoutClip);
}

CompressedClipDecoder PrepareDecoder(uint32 capacity)
{
    CompressedClipDecoder decoder;
    REQUIRE(TryPrepareCompressedClipDecoder(capacity, decoder) == AnimationStatus::Success);
    return decoder;
}

bool AreBitwiseEqual(const math::TransformTRS& left, const math::TransformTRS& right)
{
    const auto bits = [](float32 value) { return std::bit_cast<uint32>(value); };
    return bits(left.Translation.X) == bits(right.Translation.X) &&
           bits(left.Translation.Y) == bits(right.Translation.Y) &&
           bits(left.Translation.Z) == bits(right.Translation.Z) && bits(left.Rotation.X) == bits(right.Rotation.X) &&
           bits(left.Rotation.Y) == bits(right.Rotation.Y) && bits(left.Rotation.Z) == bits(right.Rotation.Z) &&
           bits(left.Rotation.W) == bits(right.Rotation.W) && bits(left.Scale.X) == bits(right.Scale.X) &&
           bits(left.Scale.Y) == bits(right.Scale.Y) && bits(left.Scale.Z) == bits(right.Scale.Z);
}

/// Rig fixture: skeleton, active clip, its package and admitted generation.
struct RigCodec final
{
    RigJoints Joints = MakeRigJoints();
    Skeleton Rig = PrepareRig(Joints);
    RigClipSource Source = MakeRigClipSource(Joints, AuthoredMotion::Active);
    Clip Reference = PrepareRigClip(Source, Rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    foundation::Array<uint8> Package = CookPackage(Reference, Rig);
    CompressedClip Compressed = AdmitPackage(Package, Rig);
};

/// Worst hand-socket and toe distance between the reference sampler and the decoder over keys
/// and PROBES_PER_INTERVAL points between keys.
float32 MeasureWorstPointError(const Skeleton& skeleton,
                               const Clip& reference,
                               const CompressedClip& compressed,
                               CompressedClipDecoder& inoutDecoder)
{
    LocalPose referencePose;
    LocalPose decodedPose;
    ComponentPose referenceComponent;
    ComponentPose decodedComponent;
    REQUIRE(TryPrepareLocalPose(skeleton, referencePose) == AnimationStatus::Success);
    REQUIRE(TryPrepareLocalPose(skeleton, decodedPose) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(skeleton, referenceComponent) == AnimationStatus::Success);
    REQUIRE(TryPrepareComponentPose(skeleton, decodedComponent) == AnimationStatus::Success);
    float32 worst = 0;
    const usize probes = static_cast<usize>(reference.GetSampleCount() - 1) * PROBES_PER_INTERVAL;
    for (usize probe = 0; probe <= probes; ++probe)
    {
        const float64 time =
            reference.GetDurationSeconds() * static_cast<float64>(probe) / static_cast<float64>(probes);
        REQUIRE(TrySampleClip(reference, time, referencePose) == AnimationStatus::Success);
        REQUIRE(inoutDecoder.TrySampleClip(compressed, time, decodedPose) == AnimationStatus::Success);
        for (const uint32 joint : {RIG_HAND_SOCKET, RIG_TOE})
        {
            const math::Vector3 expected = EvaluateJointPosition(skeleton, referencePose, referenceComponent, joint);
            const math::Vector3 actual = EvaluateJointPosition(skeleton, decodedPose, decodedComponent, joint);
            const float32 error = GetDistance(expected, actual);
            worst = error > worst ? error : worst;
        }
    }
    return worst;
}
} // namespace

TEST_CASE("A cooked rig clip decodes within the point budget of the reference sampler", "[animation][codec]")
{
    RigCodec codec;
    REQUIRE(codec.Compressed.GetTrackCount() == RIG_TRACK_COUNT);
    REQUIRE(codec.Compressed.GetSampleCount() == CODEC_CLIP_SAMPLE_COUNT);
    REQUIRE(codec.Compressed.GetDurationSeconds() == CODEC_CLIP_DURATION_SECONDS);
    REQUIRE(codec.Compressed.GetSkeletonCompatibility() == codec.Rig.GetCompatibility());
    REQUIRE(codec.Compressed.GetSourceFingerprint() == codec.Reference.GetFingerprint());
    REQUIRE(codec.Compressed.GetPayloadBytes() < codec.Package.GetSize());
    REQUIRE(codec.Compressed.GetQuality().PrecisionMeters == cook::DEFAULT_COOK_PRECISION_METERS);
    // The uncompressed reference stores ten float32 components per track and sample.
    const usize referenceBytes = RIG_TRACK_COUNT * CODEC_CLIP_SAMPLE_COUNT * 10 * sizeof(float32);
    REQUIRE(codec.Package.GetSize() < referenceBytes);

    CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
    REQUIRE(MeasureWorstPointError(codec.Rig, codec.Reference, codec.Compressed, decoder) <= POINT_ERROR_BUDGET_METERS);
}

TEST_CASE("The track map follows the clip and untracked joints keep their rest value", "[animation][codec]")
{
    RigCodec codec;
    const foundation::BorrowedView<const uint64> cooked = codec.Compressed.GetTrackJointIds();
    const foundation::BorrowedView<const uint64> authored = codec.Reference.GetTrackJointIds();
    REQUIRE(cooked.GetSize() == authored.GetSize());
    for (usize track = 0; track < cooked.GetSize(); ++track)
    {
        REQUIRE(cooked[track] == authored[track]);
    }
    CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(codec.Rig, pose) == AnimationStatus::Success);
    REQUIRE(decoder.TrySampleClip(codec.Compressed, 1.234, pose) == AnimationStatus::Success);
    REQUIRE(AreBitwiseEqual(pose.GetJoints()[RIG_HAND_SOCKET], codec.Joints[RIG_HAND_SOCKET].RestLocal) == true);
    math::TransformTRS socket{};
    REQUIRE(decoder.TrySampleJoint(codec.Compressed, 1.234, RIG_HAND_SOCKET, socket) == AnimationStatus::Success);
    REQUIRE(AreBitwiseEqual(socket, codec.Joints[RIG_HAND_SOCKET].RestLocal) == true);
}

float32 GetLargestComponentDifference(const math::TransformTRS& left, const math::TransformTRS& right)
{
    const float32 differences[] = {
        math::Abs(left.Translation.X - right.Translation.X),
        math::Abs(left.Translation.Y - right.Translation.Y),
        math::Abs(left.Translation.Z - right.Translation.Z),
        math::Abs(left.Rotation.X - right.Rotation.X),
        math::Abs(left.Rotation.Y - right.Rotation.Y),
        math::Abs(left.Rotation.Z - right.Rotation.Z),
        math::Abs(left.Rotation.W - right.Rotation.W),
        math::Abs(left.Scale.X - right.Scale.X),
        math::Abs(left.Scale.Y - right.Scale.Y),
        math::Abs(left.Scale.Z - right.Scale.Z),
    };
    float32 largest = 0;
    for (const float32 difference : differences)
    {
        largest = difference > largest ? difference : largest;
    }
    return largest;
}

TEST_CASE("Single-track decode matches full-pose decode for every joint", "[animation][codec]")
{
    // ACL unpacks a single track with scalar code and whole poses in groups of four lanes, so the
    // two paths may round differently in the last bits; the paths read the same samples.
    constexpr float32 PATH_ROUNDING_TOLERANCE = 1e-6F;
    RigCodec codec;
    CompressedClipDecoder fullDecoder = PrepareDecoder(RIG_TRACK_COUNT);
    CompressedClipDecoder singleDecoder = PrepareDecoder(RIG_TRACK_COUNT);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(codec.Rig, pose) == AnimationStatus::Success);
    for (usize step = 0; step <= 400; ++step)
    {
        const float64 time = CODEC_CLIP_DURATION_SECONDS * static_cast<float64>(step) / 400.0;
        REQUIRE(fullDecoder.TrySampleClip(codec.Compressed, time, pose) == AnimationStatus::Success);
        for (uint32 joint = 0; joint < RIG_JOINT_COUNT; ++joint)
        {
            math::TransformTRS single{};
            REQUIRE(singleDecoder.TrySampleJoint(codec.Compressed, time, joint, single) == AnimationStatus::Success);
            const float32 difference = GetLargestComponentDifference(single, pose.GetJoints()[joint]);
            CAPTURE(time, joint);
            REQUIRE(difference <= PATH_ROUNDING_TOLERANCE);
        }
    }
}

TEST_CASE("Nonidentity cooked defaults decode exactly on full-pose and single-track paths", "[animation][codec]")
{
    // On the chain skeleton the elbow (joint 300) keeps its nonidentity rest rotation and
    // translation for every sample while its scale animates, so ACL omits both subtracks and
    // the writer must supply the exact rest values.
    const ChainJoints joints = MakeChainJoints();
    const Skeleton skeleton = PrepareSkeleton(joints, CHAIN_AUTHORING_ID);
    ClipSource source = MakeClipSource();
    for (usize sample = 0; sample < CLIP_SAMPLE_COUNT; ++sample)
    {
        math::TransformTRS& elbow = source.Samples[sample * CLIP_TRACK_COUNT + 1];
        elbow.Translation = joints[2].RestLocal.Translation;
        elbow.Rotation = joints[2].RestLocal.Rotation;
    }
    const Clip clip = PrepareClip(MakeClipPackage(source, ClipWrapMode::Clamp), skeleton);
    const foundation::Array<uint8> package = CookPackage(clip, skeleton);
    const CompressedClip compressed = AdmitPackage(package, skeleton);
    CompressedClipDecoder decoder = PrepareDecoder(CLIP_TRACK_COUNT);
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(skeleton, pose) == AnimationStatus::Success);
    const math::TransformTRS& rest = skeleton.GetJoints()[2].RestLocal;
    for (const float64 time : {0.0, 0.3, 0.5, 0.75, CLIP_DURATION_SECONDS})
    {
        REQUIRE(decoder.TrySampleClip(compressed, time, pose) == AnimationStatus::Success);
        const math::TransformTRS& full = pose.GetJoints()[2];
        math::TransformTRS single{};
        REQUIRE(decoder.TrySampleJoint(compressed, time, 2, single) == AnimationStatus::Success);
        for (const math::TransformTRS& decoded : {full, single})
        {
            REQUIRE(std::bit_cast<uint32>(decoded.Translation.X) == std::bit_cast<uint32>(rest.Translation.X));
            REQUIRE(std::bit_cast<uint32>(decoded.Translation.Y) == std::bit_cast<uint32>(rest.Translation.Y));
            REQUIRE(std::bit_cast<uint32>(decoded.Rotation.W) == std::bit_cast<uint32>(rest.Rotation.W));
            REQUIRE(std::bit_cast<uint32>(decoded.Rotation.X) == std::bit_cast<uint32>(rest.Rotation.X));
        }
    }
}

TEST_CASE("An incompatible binding is rejected before sampling", "[animation][codec]")
{
    RigCodec codec;
    const Skeleton chain = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    CompressedClip candidate;
    REQUIRE(Admit(codec.Package, chain, candidate) == AnimationStatus::IncompatibleSkeleton);
    REQUIRE(candidate.IsPrepared() == false);

    // A track default that differs from the joint's rest value by one bit.
    foundation::Array<uint8> changedDefault = CopyBytes(codec.Package);
    changedDefault[LACL_TRACK_ROTATION_X] = static_cast<uint8>(changedDefault[LACL_TRACK_ROTATION_X] ^ 1U);
    REQUIRE(Admit(changedDefault, codec.Rig, candidate) == AnimationStatus::IncompatibleSkeleton);

    // A track naming a joint the skeleton lacks, and two tracks naming one joint.
    foundation::Array<uint8> unknownJoint = CopyBytes(codec.Package);
    unknownJoint[LACL_FIRST_TRACK] = 0x7F;
    REQUIRE(Admit(unknownJoint, codec.Rig, candidate) == AnimationStatus::InvalidJointId);
    foundation::Array<uint8> duplicateJoint = CopyBytes(codec.Package);
    for (usize byte = 0; byte < ludus::animation::format::COMPRESSED_CLIP_TRACK_RECORD_BYTES; ++byte)
    {
        duplicateJoint[LACL_FIRST_TRACK + ludus::animation::format::COMPRESSED_CLIP_TRACK_RECORD_BYTES + byte] =
            duplicateJoint[LACL_FIRST_TRACK + byte];
    }
    REQUIRE(Admit(duplicateJoint, codec.Rig, candidate) == AnimationStatus::InvalidJointId);
    REQUIRE(candidate.IsPrepared() == false);

    // A decoder never samples a pose of another skeleton.
    CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
    LocalPose chainPose;
    REQUIRE(TryPrepareLocalPose(chain, chainPose) == AnimationStatus::Success);
    const foundation::uint64 revision = chainPose.GetRevision();
    REQUIRE(decoder.TrySampleClip(codec.Compressed, 1, chainPose) == AnimationStatus::IncompatibleSkeleton);
    REQUIRE(chainPose.GetRevision() == revision);
}

TEST_CASE("Malformed packages are rejected before decode and preserve the published generation", "[animation][codec]")
{
    RigCodec codec;
    CompressedClip published = AdmitPackage(codec.Package, codec.Rig);
    const foundation::Fingerprint128 source = published.GetSourceFingerprint();
    const auto requireRejected = [&](const foundation::Array<uint8>& bytes, AnimationStatus expected) {
        REQUIRE(Admit(bytes, codec.Rig, published) == expected);
        REQUIRE(published.IsPrepared() == true);
        REQUIRE(published.GetSourceFingerprint() == source);
        REQUIRE(published.GetPayloadBytes() == codec.Compressed.GetPayloadBytes());
    };

    SECTION("Every truncation")
    {
        for (usize size = 0; size < codec.Package.GetSize(); ++size)
        {
            CAPTURE(size);
            REQUIRE(TryPrepareCompressedClip({codec.Package.GetData(), size}, codec.Rig, {}, published) ==
                    AnimationStatus::MalformedPackage);
        }
        REQUIRE(published.GetSourceFingerprint() == source);
    }
    SECTION("Empty and null views")
    {
        REQUIRE(TryPrepareCompressedClip({}, codec.Rig, {}, published) == AnimationStatus::MalformedPackage);
        REQUIRE(TryPrepareCompressedClip({nullptr, 0}, codec.Rig, {}, published) == AnimationStatus::MalformedPackage);
        REQUIRE(TryPrepareCompressedClip({nullptr, codec.Package.GetSize()}, codec.Rig, {}, published) ==
                AnimationStatus::InvalidArgument);
        REQUIRE(published.GetSourceFingerprint() == source);
    }
    SECTION("Header identity")
    {
        foundation::Array<uint8> magic = CopyBytes(codec.Package);
        magic[0] = 'X';
        requireRejected(magic, AnimationStatus::MalformedPackage);
        foundation::Array<uint8> version = CopyBytes(codec.Package);
        WriteUint32(version, sizeof(uint32), ludus::animation::format::COMPRESSED_CLIP_FORMAT_VERSION + 1);
        requireRejected(version, AnimationStatus::MalformedPackage);
        foundation::Array<uint8> codecVersion = CopyBytes(codec.Package);
        WriteUint32(codecVersion, 3 * sizeof(uint32), ludus::animation::format::COMPRESSED_CLIP_ACL_VERSION_2_1_0 - 1);
        requireRejected(codecVersion, AnimationStatus::MalformedPackage);
    }
    SECTION("Inconsistent declared sizes")
    {
        foundation::Array<uint8> payloadBytes = CopyBytes(codec.Package);
        WriteUint32(payloadBytes, LACL_PAYLOAD_BYTES_FIELD, ReadUint32(payloadBytes, LACL_PAYLOAD_BYTES_FIELD) + 16);
        requireRejected(payloadBytes, AnimationStatus::MalformedPackage);
        foundation::Array<uint8> rawSize = CopyBytes(codec.Package);
        const usize payload = GetPayloadOffset(rawSize);
        WriteUint32(rawSize, payload + ACL_RAW_SIZE_OFFSET, ReadUint32(rawSize, payload + ACL_RAW_SIZE_OFFSET) - 4);
        requireRejected(rawSize, AnimationStatus::MalformedPackage);
    }
    SECTION("A corrupted payload fails its hash")
    {
        foundation::Array<uint8> corrupted = CopyBytes(codec.Package);
        corrupted[corrupted.GetSize() - 20] = static_cast<uint8>(corrupted[corrupted.GetSize() - 20] ^ 0x40U);
        requireRejected(corrupted, AnimationStatus::MalformedPackage);
    }
    SECTION("Out-of-range internal offsets with a valid hash")
    {
        for (const usize field : {ACL_CLIP_RANGE_OFFSET_FIELD, ACL_SEGMENT_HEADERS_OFFSET_FIELD})
        {
            for (const uint32 offset : {0xFFFFFFF0U, 0x00100000U, 4U})
            {
                foundation::Array<uint8> moved = CopyBytes(codec.Package);
                WriteUint32(moved, GetPayloadOffset(moved) + field, offset);
                RehashPayload(moved);
                CAPTURE(field, offset);
                requireRejected(moved, AnimationStatus::MalformedPackage);
            }
        }
    }
    SECTION("Every single-byte change of the payload headers and tables with a valid hash")
    {
        // Covers the tracks, transform and segment headers, segment indices, sub-track types, constant
        // samples and clip ranges: each change is rejected or still decodes inside the buffer.
        const usize payload = GetPayloadOffset(codec.Package);
        const usize payloadBytes = codec.Package.GetSize() - payload;
        // Up to the first segment's data: every header and table, the constant samples and clip ranges.
        const usize segmentHeaders = ReadUint32(codec.Package, payload + ACL_SEGMENT_HEADERS_OFFSET_FIELD);
        const usize tableBytes =
            ReadUint32(codec.Package, payload + ACL_TRANSFORM_HEADER + segmentHeaders + 3 * sizeof(uint32)) +
            ACL_TRANSFORM_HEADER;
        CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
        LocalPose pose;
        REQUIRE(TryPrepareLocalPose(codec.Rig, pose) == AnimationStatus::Success);
        usize acceptedCount = 0;
        for (usize byte = ACL_HASHED_BEGIN; byte < tableBytes && byte < payloadBytes; ++byte)
        {
            for (const uint8 mask : {uint8{0x01}, uint8{0x80}, uint8{0xFF}})
            {
                foundation::Array<uint8> changed = CopyBytes(codec.Package);
                changed[payload + byte] = static_cast<uint8>(changed[payload + byte] ^ mask);
                RehashPayload(changed);
                CompressedClip candidate;
                const AnimationStatus status = Admit(changed, codec.Rig, candidate);
                if (status == AnimationStatus::Success)
                {
                    // An accepted change keeps the canonical layout; only sample values may differ.
                    ++acceptedCount;
                    for (const float64 time : {0.0, 1.01, CODEC_CLIP_DURATION_SECONDS})
                    {
                        const AnimationStatus decoded = decoder.TrySampleClip(candidate, time, pose);
                        REQUIRE((decoded == AnimationStatus::Success || decoded == AnimationStatus::InvalidTransform ||
                                 decoded == AnimationStatus::UnsupportedScale));
                    }
                }
                else
                {
                    CAPTURE(byte, mask);
                    REQUIRE(status == AnimationStatus::MalformedPackage);
                }
            }
        }
        // Clip ranges are data, so some changes must survive; layout changes never do.
        REQUIRE(acceptedCount > 0);
    }
}

TEST_CASE("Compressed sampling maps loop and clamp endpoint gaps like the reference sampler", "[animation][codec]")
{
    const RigJoints joints = MakeRigJoints();
    const Skeleton rig = PrepareRig(joints);
    const RigClipSource source = MakeRigClipSource(joints, AuthoredMotion::Smooth);
    // The last sample lies one sample period before the duration: a dropped duplicated loop endpoint.
    const float64 duration = CODEC_CLIP_DURATION_SECONDS + 1.0 / CODEC_CLIP_RATE_HERTZ;
    CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
    for (const ClipWrapMode mode : {ClipWrapMode::Loop, ClipWrapMode::Clamp})
    {
        const Clip reference = PrepareRigClip(source, rig, mode, duration);
        const foundation::Array<uint8> package = CookPackage(reference, rig);
        const CompressedClip compressed = AdmitPackage(package, rig);
        REQUIRE(compressed.GetWrapMode() == mode);
        CAPTURE(static_cast<int>(mode));
        REQUIRE(MeasureWorstPointError(rig, reference, compressed, decoder) <= POINT_ERROR_BUDGET_METERS);
    }
}

TEST_CASE("Decoder misuse and out-of-range times leave outputs unchanged", "[animation][codec]")
{
    RigCodec codec;
    LocalPose pose;
    REQUIRE(TryPrepareLocalPose(codec.Rig, pose) == AnimationStatus::Success);
    const foundation::uint64 revision = pose.GetRevision();
    CompressedClipDecoder unprepared;
    REQUIRE(unprepared.TrySampleClip(codec.Compressed, 0, pose) == AnimationStatus::InvalidArgument);
    CompressedClipDecoder small = PrepareDecoder(RIG_TRACK_COUNT - 1);
    REQUIRE(small.TrySampleClip(codec.Compressed, 0, pose) == AnimationStatus::InvalidArgument);
    CompressedClipDecoder decoder = PrepareDecoder(RIG_TRACK_COUNT);
    for (const float64 time : {-0.001,
                               CODEC_CLIP_DURATION_SECONDS + 0.001,
                               std::numeric_limits<float64>::infinity(),
                               std::numeric_limits<float64>::quiet_NaN()})
    {
        REQUIRE(decoder.TrySampleClip(codec.Compressed, time, pose) == AnimationStatus::InvalidArgument);
    }
    REQUIRE(pose.GetRevision() == revision);
    math::TransformTRS value = codec.Joints[0].RestLocal;
    REQUIRE(decoder.TrySampleJoint(codec.Compressed, 0, RIG_JOINT_COUNT, value) == AnimationStatus::OutOfRange);
    REQUIRE(TryPrepareCompressedClipDecoder(0, decoder) == AnimationStatus::InvalidArgument);
    REQUIRE(decoder.GetTrackCapacity() == RIG_TRACK_COUNT);
}

TEST_CASE("One decoder rebinds across clip generations without changing results", "[animation][codec]")
{
    RigCodec active;
    const RigClipSource idleSource = MakeRigClipSource(active.Joints, AuthoredMotion::MostlyIdle);
    const Clip idle = PrepareRigClip(idleSource, active.Rig, ClipWrapMode::Clamp, CODEC_CLIP_DURATION_SECONDS);
    const foundation::Array<uint8> idlePackage = CookPackage(idle, active.Rig);
    const CompressedClip idleCompressed = AdmitPackage(idlePackage, active.Rig);
    CompressedClipDecoder shared = PrepareDecoder(RIG_TRACK_COUNT);
    CompressedClipDecoder activeOnly = PrepareDecoder(RIG_TRACK_COUNT);
    CompressedClipDecoder idleOnly = PrepareDecoder(RIG_TRACK_COUNT);
    LocalPose sharedPose;
    LocalPose separatePose;
    REQUIRE(TryPrepareLocalPose(active.Rig, sharedPose) == AnimationStatus::Success);
    REQUIRE(TryPrepareLocalPose(active.Rig, separatePose) == AnimationStatus::Success);
    for (usize step = 0; step < 40; ++step)
    {
        const float64 time = 0.1 * static_cast<float64>(step);
        const CompressedClip& clip = step % 2 == 0 ? active.Compressed : idleCompressed;
        CompressedClipDecoder& separate = step % 2 == 0 ? activeOnly : idleOnly;
        REQUIRE(shared.TrySampleClip(clip, time, sharedPose) == AnimationStatus::Success);
        REQUIRE(separate.TrySampleClip(clip, time, separatePose) == AnimationStatus::Success);
        for (uint32 joint = 0; joint < RIG_JOINT_COUNT; ++joint)
        {
            REQUIRE(AreBitwiseEqual(sharedPose.GetJoints()[joint], separatePose.GetJoints()[joint]) == true);
        }
    }
}

TEST_CASE("Cooking rejects unprepared or mismatched inputs and invalid settings", "[animation][codec]")
{
    RigCodec codec;
    foundation::Array<uint8> package;
    cook::CompressedClipCookResult result{};
    const Clip unprepared;
    REQUIRE(cook::TryCookCompressedClip(unprepared, codec.Rig, {}, package, result) ==
            AnimationStatus::InvalidArgument);
    const Skeleton chain = PrepareSkeleton(MakeChainJoints(), CHAIN_AUTHORING_ID);
    REQUIRE(cook::TryCookCompressedClip(codec.Reference, chain, {}, package, result) ==
            AnimationStatus::IncompatibleSkeleton);
    for (const float32 precision : {0.0F, -1.0F, std::numeric_limits<float32>::infinity()})
    {
        REQUIRE(cook::TryCookCompressedClip(codec.Reference,
                                            codec.Rig,
                                            {
                                                .PrecisionMeters = precision,
                                            },
                                            package,
                                            result) == AnimationStatus::InvalidArgument);
    }
    REQUIRE(package.GetSize() == 0);
}
