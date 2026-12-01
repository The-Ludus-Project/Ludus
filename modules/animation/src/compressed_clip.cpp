// Compressed pose tracks: LACL package admission and the private ACL decoder adapter.
//
// The adapter follows docs/architecture/skeletal-animation.md, "Codec decision" and
// "Admission and allocation": the package and its ACL payload are validated structurally
// before ACL reads them, a custom track writer binds the exact cooked defaults by output
// track and writes Ludus's pose layout, and decoder contexts are private caller scratch.
// Thanks to Nicholas Frechette and the Animation Compression Library contributors for the
// codec and its documented integration interfaces: "Decompressing a track list"
// (https://github.com/nfrechette/acl/blob/v2.1.0/docs/decompressing_a_track_list.md) and the
// track writer default-value modes of ACL 2.1.0 (includes/acl/core/track_writer.h).

#include <ludus/animation/compressed_clip.hpp>

#include "internal/acl_payload.hpp"
#include "internal/storage.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/animation/format/compressed_clip.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <acl/core/compressed_tracks.h>
#include <acl/core/sample_rounding_policy.h>
#include <acl/core/track_writer.h>
#include <acl/decompression/decompress.h>

#include <bit>
#include <cstring>
#include <new>

namespace ludus::animation
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;

namespace detail
{
/// One 16-byte aligned block of the owned payload copy; ACL requires 16-byte aligned buffers.
struct alignas(format::COMPRESSED_CLIP_PAYLOAD_ALIGNMENT) PayloadBlock final
{
    uint8 Bytes[format::COMPRESSED_CLIP_PAYLOAD_ALIGNMENT];
};

struct CompressedClipStorage final
{
    foundation::Array<PayloadBlock> Payload;
    usize PayloadBytes = 0;
    /// Per skeleton joint: the output track animating it, or NO_CLIP_TRACK.
    foundation::Array<uint32> JointTracks;
    /// Per skeleton joint: the rest value written for untracked joints.
    foundation::Array<math::TransformTRS> RestPose;
    foundation::Array<uint64> TrackJointIds;
    /// Per output track: the exact default the cooker gave ACL.
    foundation::Array<math::TransformTRS> Defaults;
    foundation::Fingerprint128 SkeletonCompatibility{};
    foundation::Fingerprint128 SourceFingerprint{};
    ClipIdentity Identity{};
    CompressedClipQuality Quality{};
    float64 DurationSeconds = 0;
    float64 SampleRateHertz = 0;
    float64 LastSampleTimeSeconds = 0;
    /// The rate as the payload stores it.
    float32 CodecSampleRateHertz = 0;
    uint32 SampleCount = 0;
    ClipWrapMode WrapMode = ClipWrapMode::Clamp;
    bool HasEndpointGap = false;
};

/// Decoder settings compiled into Ludus: transform tracks only, the variable formats the cooker
/// emits and exactly the pinned payload version; every other branch is compiled out.
struct LudusDecompressionSettings final : acl::default_transform_decompression_settings
{
    static constexpr acl::compressed_tracks_version16 version_supported()
    {
        return acl::compressed_tracks_version16::v02_01_00;
    }
};

using DecompressionContext = acl::decompression_context<LudusDecompressionSettings>;

struct CompressedClipDecoderStorage final
{
    DecompressionContext Context;
    /// Decoded values of the current sample, indexed by output track.
    foundation::Array<math::TransformTRS> Tracks;
};
} // namespace detail

namespace
{
/// Reads the fixed-width little-endian fields of an LACL package in order.
class PackageReader final
{
public:
    /// @pre bytes has a non-null data pointer; callers reject empty and null views first.
    explicit PackageReader(foundation::BorrowedView<const uint8> bytes) noexcept : mBytes(bytes)
    {
        LUDUS_ASSERT(bytes.GetDataOrNull() != nullptr);
    }

    template <typename ValueType>
    [[nodiscard]] bool TryRead(ValueType& outValue) noexcept
    {
        if (mBytes.GetDataOrNull() == nullptr || mOffset > mBytes.GetSize())
        {
            return false;
        }
        const foundation::BorrowedView<const uint8> tail{mBytes.GetDataOrNull() + mOffset, mBytes.GetSize() - mOffset};
        if (foundation::TryReadLittleEndian(tail, outValue) == false)
        {
            return false;
        }
        mOffset += sizeof(ValueType);
        return true;
    }

    [[nodiscard]] bool TryReadFloat32(float32& outValue) noexcept
    {
        uint32 bits = 0;
        if (TryRead(bits) == false)
        {
            return false;
        }
        outValue = std::bit_cast<float32>(bits);
        return true;
    }

    [[nodiscard]] bool TryReadFloat64(float64& outValue) noexcept
    {
        uint64 bits = 0;
        if (TryRead(bits) == false)
        {
            return false;
        }
        outValue = std::bit_cast<float64>(bits);
        return true;
    }

    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }

    void SetOffset(usize offset) noexcept
    {
        mOffset = offset;
    }

private:
    foundation::BorrowedView<const uint8> mBytes;
    usize mOffset = 0;
};

bool TryReadHeader(PackageReader& inoutReader, format::CompressedClipHeader& outHeader) noexcept
{
    format::CompressedClipHeader header{};
    if (inoutReader.TryRead(header.Magic) == false || inoutReader.TryRead(header.FormatVersion) == false ||
        inoutReader.TryRead(header.Codec) == false || inoutReader.TryRead(header.CodecVersion) == false ||
        inoutReader.TryRead(header.SkeletonCompatibilityLow) == false ||
        inoutReader.TryRead(header.SkeletonCompatibilityHigh) == false ||
        inoutReader.TryRead(header.SourceFingerprintLow) == false ||
        inoutReader.TryRead(header.SourceFingerprintHigh) == false ||
        inoutReader.TryRead(header.AuthoringId) == false || inoutReader.TryRead(header.Revision) == false ||
        inoutReader.TryReadFloat64(header.DurationSeconds) == false ||
        inoutReader.TryReadFloat64(header.SampleRateHertz) == false ||
        inoutReader.TryRead(header.SampleCount) == false || inoutReader.TryRead(header.TrackCount) == false ||
        inoutReader.TryRead(header.WrapMode) == false || inoutReader.TryRead(header.ErrorMetric) == false ||
        inoutReader.TryRead(header.Level) == false || inoutReader.TryRead(header.Reserved) == false ||
        inoutReader.TryReadFloat32(header.PrecisionMeters) == false ||
        inoutReader.TryReadFloat32(header.ShellDistanceMeters) == false ||
        inoutReader.TryRead(header.PayloadBytes) == false)
    {
        return false;
    }
    LUDUS_ASSERT(inoutReader.GetOffset() == format::COMPRESSED_CLIP_HEADER_BYTES);
    outHeader = header;
    return true;
}

bool IsHeaderWellFormed(const format::CompressedClipHeader& header) noexcept
{
    const bool isWrapValid = header.WrapMode == static_cast<uint8>(ClipWrapMode::Clamp) ||
                             header.WrapMode == static_cast<uint8>(ClipWrapMode::Loop);
    const bool isMetricValid = header.ErrorMetric == static_cast<uint8>(format::CompressedClipErrorMetric::RigidQvv) ||
                               header.ErrorMetric == static_cast<uint8>(format::CompressedClipErrorMetric::Affine);
    return header.Magic == format::COMPRESSED_CLIP_MAGIC &&
           header.FormatVersion == format::COMPRESSED_CLIP_FORMAT_VERSION &&
           header.Codec == format::COMPRESSED_CLIP_CODEC_ACL &&
           header.CodecVersion == format::COMPRESSED_CLIP_ACL_VERSION_2_1_0 && header.Reserved == 0 &&
           isWrapValid == true && isMetricValid == true &&
           header.Level <= static_cast<uint8>(format::CompressedClipLevel::Highest) &&
           math::IsFinite(header.PrecisionMeters) == true && header.PrecisionMeters > 0 &&
           math::IsFinite(header.ShellDistanceMeters) == true && header.ShellDistanceMeters > 0;
}

/// TryPrepareClip's timeline rules, applied to the header.
bool IsTimelineValid(const format::CompressedClipHeader& header) noexcept
{
    const float64 duration = header.DurationSeconds;
    const float64 rate = header.SampleRateHertz;
    if (math::IsFinite(duration) == false || duration < 0 || duration > MAX_CLIP_DURATION_SECONDS ||
        math::IsFinite(rate) == false || rate <= 0 || rate > MAX_CLIP_SAMPLE_RATE_HERTZ ||
        (duration == 0 && header.WrapMode == static_cast<uint8>(ClipWrapMode::Loop)))
    {
        return false;
    }
    const float64 lastSampleTime = static_cast<float64>(header.SampleCount - 1) / rate;
    return lastSampleTime <= duration + CLIP_SAMPLE_TIME_TOLERANCE_SECONDS;
}

/// Check the counts and the exact package extent; outPayloadOffset receives the payload start.
AnimationStatus ValidateExtent(const format::CompressedClipHeader& header,
                               const CompressedClipLimits& limits,
                               usize packageBytes,
                               usize& outPayloadOffset) noexcept
{
    if (header.TrackCount == 0 || header.SampleCount == 0)
    {
        return AnimationStatus::InvalidArgument;
    }
    if (header.TrackCount > limits.MaxTracks || header.SampleCount > limits.MaxSamples)
    {
        return AnimationStatus::BudgetExceeded;
    }
    usize tableBytes = 0;
    usize payloadEnd = 0;
    if (foundation::TryMultiply(static_cast<usize>(header.TrackCount),
                                format::COMPRESSED_CLIP_TRACK_RECORD_BYTES,
                                tableBytes) == false ||
        tableBytes > packageBytes)
    {
        return AnimationStatus::MalformedPackage;
    }
    const usize payloadOffset = format::GetCompressedClipPayloadOffset(header.TrackCount);
    if (foundation::TryAdd(payloadOffset, static_cast<usize>(header.PayloadBytes), payloadEnd) == false ||
        payloadEnd != packageBytes)
    {
        return AnimationStatus::MalformedPackage;
    }
    outPayloadOffset = payloadOffset;
    return AnimationStatus::Success;
}

bool AreBitsEqual(float32 left, float32 right) noexcept
{
    return std::bit_cast<uint32>(left) == std::bit_cast<uint32>(right);
}

bool AreDefaultsEqual(const math::TransformTRS& left, const math::TransformTRS& right) noexcept
{
    return AreBitsEqual(left.Translation.X, right.Translation.X) &&
           AreBitsEqual(left.Translation.Y, right.Translation.Y) &&
           AreBitsEqual(left.Translation.Z, right.Translation.Z) && AreBitsEqual(left.Rotation.X, right.Rotation.X) &&
           AreBitsEqual(left.Rotation.Y, right.Rotation.Y) && AreBitsEqual(left.Rotation.Z, right.Rotation.Z) &&
           AreBitsEqual(left.Rotation.W, right.Rotation.W) && AreBitsEqual(left.Scale.X, right.Scale.X) &&
           AreBitsEqual(left.Scale.Y, right.Scale.Y) && AreBitsEqual(left.Scale.Z, right.Scale.Z);
}

bool TryReadTrackRecord(PackageReader& inoutReader, uint64& outJointId, math::TransformTRS& outDefault) noexcept
{
    uint64 jointId = 0;
    math::TransformTRS value{};
    if (inoutReader.TryRead(jointId) == false || inoutReader.TryReadFloat32(value.Rotation.X) == false ||
        inoutReader.TryReadFloat32(value.Rotation.Y) == false ||
        inoutReader.TryReadFloat32(value.Rotation.Z) == false ||
        inoutReader.TryReadFloat32(value.Rotation.W) == false ||
        inoutReader.TryReadFloat32(value.Translation.X) == false ||
        inoutReader.TryReadFloat32(value.Translation.Y) == false ||
        inoutReader.TryReadFloat32(value.Translation.Z) == false ||
        inoutReader.TryReadFloat32(value.Scale.X) == false || inoutReader.TryReadFloat32(value.Scale.Y) == false ||
        inoutReader.TryReadFloat32(value.Scale.Z) == false)
    {
        return false;
    }
    outJointId = jointId;
    outDefault = value;
    return true;
}

/// Bind the track table to the skeleton: identities, uniqueness and exact rest defaults.
AnimationStatus PrepareTracks(foundation::BorrowedView<const uint8> package,
                              const Skeleton& skeleton,
                              uint32 trackCount,
                              detail::CompressedClipStorage& inoutStorage) noexcept
{
    const usize jointCount = skeleton.GetJointCount();
    if (detail::TryAllocateArray(jointCount, inoutStorage.JointTracks) == false ||
        detail::TryAllocateArray(jointCount, inoutStorage.RestPose) == false ||
        detail::TryAllocateArray(trackCount, inoutStorage.TrackJointIds) == false ||
        detail::TryAllocateArray(trackCount, inoutStorage.Defaults) == false)
    {
        return AnimationStatus::OutOfMemory;
    }
    const foundation::BorrowedView<const SkeletonJointRecord> joints = skeleton.GetJoints();
    for (usize index = 0; index < jointCount; ++index)
    {
        inoutStorage.JointTracks[index] = detail::NO_CLIP_TRACK;
        inoutStorage.RestPose[index] = joints[index].RestLocal;
    }
    PackageReader reader(package);
    reader.SetOffset(format::COMPRESSED_CLIP_HEADER_BYTES);
    for (uint32 track = 0; track < trackCount; ++track)
    {
        uint64 jointId = 0;
        math::TransformTRS defaultValue{};
        if (TryReadTrackRecord(reader, jointId, defaultValue) == false)
        {
            return AnimationStatus::MalformedPackage;
        }
        uint32 jointIndex = 0;
        if (skeleton.TryFindJointIndex(jointId, jointIndex) != AnimationStatus::Success ||
            inoutStorage.JointTracks[jointIndex] != detail::NO_CLIP_TRACK)
        {
            return AnimationStatus::InvalidJointId;
        }
        // ACL omits subtracks equal to their default; a different default would decode wrong values.
        if (AreDefaultsEqual(defaultValue, joints[jointIndex].RestLocal) == false)
        {
            return AnimationStatus::IncompatibleSkeleton;
        }
        inoutStorage.JointTracks[jointIndex] = track;
        inoutStorage.TrackJointIds[track] = jointId;
        inoutStorage.Defaults[track] = defaultValue;
    }
    return AnimationStatus::Success;
}

bool IsPaddingZero(foundation::BorrowedView<const uint8> package, usize begin, usize end) noexcept
{
    for (usize index = begin; index < end; ++index)
    {
        if (package[index] != 0)
        {
            return false;
        }
    }
    return true;
}

const acl::compressed_tracks& GetCompressedTracks(const detail::CompressedClipStorage& storage) noexcept
{
    const acl::compressed_tracks* tracksOrNull = acl::make_compressed_tracks(storage.Payload.GetData());
    LUDUS_ASSERT(tracksOrNull != nullptr);
    return *tracksOrNull;
}

// ACL dispatches to its writer statically, by these exact member names and signatures
// (track_writer.h): the members deliberately hide track_writer's defaults, and ACL discards none
// of their results.
// NOLINTBEGIN(readability-identifier-naming,bugprone-derived-method-shadowing-base-method,modernize-use-nodiscard)

/// Track writer that keeps ACL's values in the decoder scratch, indexed by output track, and
/// supplies the cooked defaults for every omitted subtrack.
class PoseTrackWriter final : public acl::track_writer
{
public:
    /// Both arrays hold one entry per output track and outlive the writer.
    PoseTrackWriter(const math::TransformTRS* defaults, math::TransformTRS* output) noexcept
        : mDefaults(defaults), mOutput(output)
    {
        LUDUS_ASSERT(defaults != nullptr && output != nullptr);
    }

    static constexpr acl::default_sub_track_mode get_default_rotation_mode()
    {
        return acl::default_sub_track_mode::variable;
    }
    static constexpr acl::default_sub_track_mode get_default_translation_mode()
    {
        return acl::default_sub_track_mode::variable;
    }
    static constexpr acl::default_sub_track_mode get_default_scale_mode()
    {
        return acl::default_sub_track_mode::variable;
    }

    rtm::quatf RTM_SIMD_CALL get_variable_default_rotation(uint32 track) const
    {
        const math::Quaternion& value = mDefaults[track].Rotation;
        return rtm::quat_set(value.X, value.Y, value.Z, value.W);
    }
    rtm::vector4f RTM_SIMD_CALL get_variable_default_translation(uint32 track) const
    {
        const math::Vector3& value = mDefaults[track].Translation;
        return rtm::vector_set(value.X, value.Y, value.Z, 0.0F);
    }
    rtm::vector4f RTM_SIMD_CALL get_variable_default_scale(uint32 track) const
    {
        const math::Vector3& value = mDefaults[track].Scale;
        return rtm::vector_set(value.X, value.Y, value.Z, 0.0F);
    }

    void RTM_SIMD_CALL write_rotation(uint32 track, rtm::quatf_arg0 rotation)
    {
        mOutput[track].Rotation = {
            rtm::quat_get_x(rotation),
            rtm::quat_get_y(rotation),
            rtm::quat_get_z(rotation),
            rtm::quat_get_w(rotation),
        };
    }
    void RTM_SIMD_CALL write_translation(uint32 track, rtm::vector4f_arg0 translation)
    {
        mOutput[track].Translation = {
            rtm::vector_get_x(translation),
            rtm::vector_get_y(translation),
            rtm::vector_get_z(translation),
        };
    }
    void RTM_SIMD_CALL write_scale(uint32 track, rtm::vector4f_arg0 scale)
    {
        mOutput[track].Scale = {rtm::vector_get_x(scale), rtm::vector_get_y(scale), rtm::vector_get_z(scale)};
    }

private:
    const math::TransformTRS* mDefaults;
    math::TransformTRS* mOutput;
};
// NOLINTEND(readability-identifier-naming,bugprone-derived-method-shadowing-base-method,modernize-use-nodiscard)

bool IsSampleTimeValid(const detail::CompressedClipStorage& storage, float64 timeSeconds) noexcept
{
    return math::IsFinite(timeSeconds) == true && timeSeconds >= 0 && timeSeconds <= storage.DurationSeconds;
}

float64 ClampUnit(float64 value) noexcept
{
    if (value < 0)
    {
        return 0;
    }
    return value > 1 ? 1 : value;
}

/// @brief Map a timeline position to ACL's sample time and looping policy.
///
/// Matches the reference sampler's LocateSample: before the last sample time both agree; in an
/// endpoint gap a looping clip interpolates towards sample 0, which ACL's wrap policy does
/// between its last and first samples, and a clamped clip holds the last sample.
float32 MapToCodecTime(const detail::CompressedClipStorage& storage,
                       float64 timeSeconds,
                       acl::sample_looping_policy& outPolicy) noexcept
{
    outPolicy = acl::sample_looping_policy::clamp;
    if (timeSeconds < storage.LastSampleTimeSeconds)
    {
        return static_cast<float32>(timeSeconds);
    }
    if (storage.HasEndpointGap == false || storage.WrapMode == ClipWrapMode::Clamp)
    {
        return static_cast<float32>(storage.LastSampleTimeSeconds);
    }
    const float64 gap = storage.DurationSeconds - storage.LastSampleTimeSeconds;
    const float64 fraction = ClampUnit((timeSeconds - storage.LastSampleTimeSeconds) / gap);
    outPolicy = acl::sample_looping_policy::wrap;
    const float64 lastSample = static_cast<float64>(storage.SampleCount - 1);
    return static_cast<float32>((lastSample + fraction) / static_cast<float64>(storage.CodecSampleRateHertz));
}

/// Bind the context to this generation's payload, without allocation, and seek it.
bool TrySeek(detail::DecompressionContext& inoutContext,
             const detail::CompressedClipStorage& storage,
             float64 timeSeconds) noexcept
{
    const acl::compressed_tracks& tracks = GetCompressedTracks(storage);
    if (inoutContext.is_bound_to(tracks) == false && inoutContext.initialize(tracks) == false)
    {
        return false;
    }
    acl::sample_looping_policy policy = acl::sample_looping_policy::clamp;
    const float32 codecTime = MapToCodecTime(storage, timeSeconds, policy);
    inoutContext.set_looping_policy(policy);
    inoutContext.seek(codecTime, acl::sample_rounding_policy::none);
    return true;
}
} // namespace

CompressedClip::CompressedClip() noexcept = default;
CompressedClip::~CompressedClip() noexcept = default;
CompressedClip::CompressedClip(CompressedClip&& other) noexcept = default;
CompressedClip& CompressedClip::operator=(CompressedClip&& other) noexcept = default;

bool CompressedClip::IsPrepared() const noexcept
{
    return mStorage.Get() != nullptr;
}

ClipIdentity CompressedClip::GetIdentity() const noexcept
{
    return mStorage.Get() == nullptr ? ClipIdentity{} : mStorage->Identity;
}

float64 CompressedClip::GetDurationSeconds() const noexcept
{
    return mStorage.Get() == nullptr ? 0.0 : mStorage->DurationSeconds;
}

float64 CompressedClip::GetSampleRateHertz() const noexcept
{
    return mStorage.Get() == nullptr ? 0.0 : mStorage->SampleRateHertz;
}

uint32 CompressedClip::GetSampleCount() const noexcept
{
    return mStorage.Get() == nullptr ? 0 : mStorage->SampleCount;
}

uint32 CompressedClip::GetTrackCount() const noexcept
{
    return mStorage.Get() == nullptr ? 0 : static_cast<uint32>(mStorage->TrackJointIds.GetSize());
}

ClipWrapMode CompressedClip::GetWrapMode() const noexcept
{
    return mStorage.Get() == nullptr ? ClipWrapMode::Clamp : mStorage->WrapMode;
}

CompressedClipQuality CompressedClip::GetQuality() const noexcept
{
    return mStorage.Get() == nullptr ? CompressedClipQuality{} : mStorage->Quality;
}

foundation::Fingerprint128 CompressedClip::GetSkeletonCompatibility() const noexcept
{
    return mStorage.Get() == nullptr ? foundation::Fingerprint128{} : mStorage->SkeletonCompatibility;
}

foundation::Fingerprint128 CompressedClip::GetSourceFingerprint() const noexcept
{
    return mStorage.Get() == nullptr ? foundation::Fingerprint128{} : mStorage->SourceFingerprint;
}

usize CompressedClip::GetPayloadBytes() const noexcept
{
    return mStorage.Get() == nullptr ? 0 : mStorage->PayloadBytes;
}

foundation::BorrowedView<const uint64> CompressedClip::GetTrackJointIds() const noexcept
{
    if (mStorage.Get() == nullptr)
    {
        return {};
    }
    return {mStorage->TrackJointIds.GetData(), mStorage->TrackJointIds.GetSize()};
}

AnimationStatus TryPrepareCompressedClip(foundation::BorrowedView<const uint8> package,
                                         const Skeleton& skeleton,
                                         const CompressedClipLimits& limits,
                                         CompressedClip& outClip) noexcept
{
    if (skeleton.IsPrepared() == false || limits.MaxTracks == 0 || limits.MaxSamples == 0 ||
        limits.MaxPackageBytes == 0 || (package.GetSize() != 0 && package.GetDataOrNull() == nullptr))
    {
        return AnimationStatus::InvalidArgument;
    }
    if (package.GetSize() > limits.MaxPackageBytes)
    {
        return AnimationStatus::BudgetExceeded;
    }
    // An empty (possibly null) view or one shorter than the header never reaches the reader.
    if (package.GetDataOrNull() == nullptr || package.GetSize() < format::COMPRESSED_CLIP_HEADER_BYTES)
    {
        return AnimationStatus::MalformedPackage;
    }
    PackageReader reader(package);
    format::CompressedClipHeader header{};
    if (TryReadHeader(reader, header) == false || IsHeaderWellFormed(header) == false)
    {
        return AnimationStatus::MalformedPackage;
    }
    usize payloadOffset = 0;
    AnimationStatus status = ValidateExtent(header, limits, package.GetSize(), payloadOffset);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    if (header.AuthoringId == 0 || IsTimelineValid(header) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    const usize tableEnd = format::COMPRESSED_CLIP_HEADER_BYTES +
                           static_cast<usize>(header.TrackCount) * format::COMPRESSED_CLIP_TRACK_RECORD_BYTES;
    if (IsPaddingZero(package, tableEnd, payloadOffset) == false)
    {
        return AnimationStatus::MalformedPackage;
    }
    const foundation::Fingerprint128 compatibility
    {
        .Low = header.SkeletonCompatibilityLow,
        .High = header.SkeletonCompatibilityHigh,
    };
    if (compatibility != skeleton.GetCompatibility())
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    // Structural payload admission runs on the borrowed bytes, before any copy or ACL call.
    const foundation::BorrowedView<const uint8> payload{package.GetDataOrNull() + payloadOffset, header.PayloadBytes};
    const float32 codecRate = static_cast<float32>(header.SampleRateHertz);
    if (detail::IsAclPayloadValid(payload,
                                  {
                                      .TrackCount = header.TrackCount,
                                      .SampleCount = header.SampleCount,
                                      .SampleRateHertz = codecRate,
                                  }) == false)
    {
        return AnimationStatus::MalformedPackage;
    }
    detail::CompressedClipStorage* storageOrNull = new (std::nothrow) detail::CompressedClipStorage;
    if (storageOrNull == nullptr)
    {
        return AnimationStatus::OutOfMemory;
    }
    foundation::UniquePtr<detail::CompressedClipStorage> candidate(storageOrNull);
    status = PrepareTracks(package, skeleton, header.TrackCount, *candidate);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    const usize blockCount =
        (payload.GetSize() + format::COMPRESSED_CLIP_PAYLOAD_ALIGNMENT - 1) / format::COMPRESSED_CLIP_PAYLOAD_ALIGNMENT;
    if (detail::TryAllocateArray(blockCount, candidate->Payload) == false)
    {
        return AnimationStatus::OutOfMemory;
    }
    std::memcpy(candidate->Payload.GetData(), payload.GetDataOrNull(), payload.GetSize());
    candidate->PayloadBytes = payload.GetSize();
    if (GetCompressedTracks(*candidate).is_valid(false).any() == true)
    {
        return AnimationStatus::MalformedPackage;
    }
    candidate->SkeletonCompatibility = compatibility;
    candidate->SourceFingerprint = { .Low = header.SourceFingerprintLow, .High = header.SourceFingerprintHigh };
    candidate->Identity = { .AuthoringId = header.AuthoringId, .Revision = header.Revision };
    candidate->Quality =
    {
        .PrecisionMeters = header.PrecisionMeters,
        .ShellDistanceMeters = header.ShellDistanceMeters,
        .ErrorMetric = header.ErrorMetric,
        .Level = header.Level,
    };
    candidate->DurationSeconds = header.DurationSeconds == 0 ? 0.0 : header.DurationSeconds;
    candidate->SampleRateHertz = header.SampleRateHertz;
    candidate->CodecSampleRateHertz = codecRate;
    candidate->SampleCount = header.SampleCount;
    candidate->LastSampleTimeSeconds = static_cast<float64>(header.SampleCount - 1) / header.SampleRateHertz;
    candidate->HasEndpointGap =
        candidate->DurationSeconds - candidate->LastSampleTimeSeconds > CLIP_SAMPLE_TIME_TOLERANCE_SECONDS;
    candidate->WrapMode = static_cast<ClipWrapMode>(header.WrapMode);
    outClip.mStorage = foundation::Move(candidate);
    return AnimationStatus::Success;
}

CompressedClipDecoder::CompressedClipDecoder() noexcept = default;
CompressedClipDecoder::~CompressedClipDecoder() noexcept = default;
CompressedClipDecoder::CompressedClipDecoder(CompressedClipDecoder&& other) noexcept = default;
CompressedClipDecoder& CompressedClipDecoder::operator=(CompressedClipDecoder&& other) noexcept = default;

bool CompressedClipDecoder::IsPrepared() const noexcept
{
    return mStorage.Get() != nullptr;
}

uint32 CompressedClipDecoder::GetTrackCapacity() const noexcept
{
    return mStorage.Get() == nullptr ? 0 : static_cast<uint32>(mStorage->Tracks.GetSize());
}

AnimationStatus TryPrepareCompressedClipDecoder(uint32 trackCapacity, CompressedClipDecoder& outDecoder) noexcept
{
    if (trackCapacity == 0 || trackCapacity > DEFAULT_CLIP_MAX_TRACKS)
    {
        return AnimationStatus::InvalidArgument;
    }
    detail::CompressedClipDecoderStorage* storageOrNull = new (std::nothrow) detail::CompressedClipDecoderStorage;
    if (storageOrNull == nullptr)
    {
        return AnimationStatus::OutOfMemory;
    }
    foundation::UniquePtr<detail::CompressedClipDecoderStorage> candidate(storageOrNull);
    if (detail::TryAllocateArray(trackCapacity, candidate->Tracks) == false)
    {
        return AnimationStatus::OutOfMemory;
    }
    outDecoder.mStorage = foundation::Move(candidate);
    return AnimationStatus::Success;
}

AnimationStatus CompressedClipDecoder::TrySampleClip(const CompressedClip& clip,
                                                     float64 sampleTimeSeconds,
                                                     LocalPose& inoutPose) noexcept
{
    if (clip.IsPrepared() == false || inoutPose.IsPrepared() == false || IsPrepared() == false ||
        clip.GetTrackCount() > GetTrackCapacity())
    {
        return AnimationStatus::InvalidArgument;
    }
    const detail::CompressedClipStorage& storage = *clip.mStorage;
    if (IsSampleTimeValid(storage, sampleTimeSeconds) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    detail::LocalPoseStorage& pose = *inoutPose.mStorage;
    if (pose.Compatibility != storage.SkeletonCompatibility || pose.Joints.GetSize() != storage.JointTracks.GetSize())
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    if (TrySeek(mStorage->Context, storage, sampleTimeSeconds) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    PoseTrackWriter writer(storage.Defaults.GetData(), mStorage->Tracks.GetData());
    mStorage->Context.decompress_tracks(writer);
    // Validate every decoded track before the first write so a failure leaves the pose intact.
    const usize trackCount = storage.TrackJointIds.GetSize();
    for (usize track = 0; track < trackCount; ++track)
    {
        const AnimationStatus status = detail::ValidateLocalTransform(mStorage->Tracks[track]);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
    }
    const usize jointCount = pose.Joints.GetSize();
    for (usize index = 0; index < jointCount; ++index)
    {
        const uint32 track = storage.JointTracks[index];
        pose.Joints[index] = track == detail::NO_CLIP_TRACK ? storage.RestPose[index]
                                                            : detail::NormalizeLocalTransform(mStorage->Tracks[track]);
    }
    ++pose.Revision;
    return AnimationStatus::Success;
}

AnimationStatus CompressedClipDecoder::TrySampleJoint(
    const CompressedClip& clip,
    float64 sampleTimeSeconds, // NOLINT(bugprone-easily-swappable-parameters): seconds, index
    uint32 jointIndex,
    math::TransformTRS& outValue) noexcept
{
    if (clip.IsPrepared() == false || IsPrepared() == false || clip.GetTrackCount() > GetTrackCapacity())
    {
        return AnimationStatus::InvalidArgument;
    }
    const detail::CompressedClipStorage& storage = *clip.mStorage;
    if (IsSampleTimeValid(storage, sampleTimeSeconds) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    if (jointIndex >= storage.JointTracks.GetSize())
    {
        return AnimationStatus::OutOfRange;
    }
    const uint32 track = storage.JointTracks[jointIndex];
    if (track == detail::NO_CLIP_TRACK)
    {
        outValue = storage.RestPose[jointIndex];
        return AnimationStatus::Success;
    }
    if (TrySeek(mStorage->Context, storage, sampleTimeSeconds) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    PoseTrackWriter writer(storage.Defaults.GetData(), mStorage->Tracks.GetData());
    mStorage->Context.decompress_track(track, writer);
    const AnimationStatus status = detail::ValidateLocalTransform(mStorage->Tracks[track]);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    outValue = detail::NormalizeLocalTransform(mStorage->Tracks[track]);
    return AnimationStatus::Success;
}
} // namespace ludus::animation
