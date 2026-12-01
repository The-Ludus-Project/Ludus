// Offline ACL compression of reference clip pose tracks into LACL packages.
//
// Follows the cook pipeline in docs/architecture/skeletal-animation.md, "Cook pipeline" and
// "Codec decision": compress with an error metric matching Ludus's composition, bind each
// output track's default to the joint's rest value, then reconstruct through the runtime
// adapter before publishing. Thanks to Nicholas Frechette and the Animation Compression
// Library contributors for the codec and its documentation: "Compressing raw tracks"
// (https://github.com/nfrechette/acl/blob/v2.1.0/docs/compressing_raw_tracks.md) and
// "Error metrics" (https://github.com/nfrechette/acl/blob/v2.1.0/docs/error_metrics.md).

#include <ludus/animation/cook/compressed_clip_cook.hpp>

#include <ludus/foundation/base/core.h>

#include <ludus/animation/compressed_clip.hpp>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <acl/compression/compress.h>
#include <acl/compression/track_array.h>
#include <acl/compression/transform_error_metrics.h>
#include <acl/core/iallocator.h>

#include <bit>
#include <new>

namespace ludus::animation::cook
{
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;

namespace
{
/// Every codec allocation uses this alignment so deallocation, which ACL calls without one, matches.
constexpr usize CODEC_ALLOCATION_ALIGNMENT = 64;

/// @brief ACL allocator for one cook.
///
/// ACL 2.1.0 writes through codec allocations without checking them, so a null return cannot be
/// recovered (docs/architecture/skeletal-animation.md, "Admission and allocation"). A failure
/// therefore ends the cook process; the caller discards the candidate.
class CookAllocator final : public acl::iallocator
{
public:
    // ACL calls its allocator through these exact virtual member names.
    // NOLINTBEGIN(readability-identifier-naming)
    void* allocate(usize size, usize alignment) override
    {
        if (alignment > CODEC_ALLOCATION_ALIGNMENT)
        {
            LUDUS_FATAL("ACL requested an allocation alignment the Ludus cooker does not provide");
        }
        void* blockOrNull = ::operator new(size, std::align_val_t{CODEC_ALLOCATION_ALIGNMENT}, std::nothrow);
        if (blockOrNull == nullptr)
        {
            LUDUS_FATAL("ACL compression ran out of memory; it cannot recover, so the cook process stops");
        }
        return blockOrNull;
    }

    void deallocate(void* blockOrNull, usize /*size*/) override
    {
        ::operator delete(blockOrNull, std::align_val_t{CODEC_ALLOCATION_ALIGNMENT});
    }
    // NOLINTEND(readability-identifier-naming)
};

/// Writes an LACL package field by field in little-endian order.
class PackageWriter final
{
public:
    explicit PackageWriter(foundation::Array<uint8>& inoutBytes) noexcept : mBytes(inoutBytes) {}

    template <typename ValueType>
    void Write(ValueType value) noexcept
    {
        LUDUS_ASSERT(mOffset + sizeof(ValueType) <= mBytes.GetSize());
        [[maybe_unused]] const bool isWritten = foundation::TryWriteLittleEndian(
            value,
            foundation::BorrowedView<uint8>{mBytes.GetData() + mOffset, mBytes.GetSize() - mOffset});
        LUDUS_ASSERT(isWritten == true);
        mOffset += sizeof(ValueType);
    }

    void WriteFloat32(float32 value) noexcept
    {
        Write(std::bit_cast<uint32>(value));
    }

    void WriteFloat64(foundation::float64 value) noexcept
    {
        Write(std::bit_cast<uint64>(value));
    }

    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }

private:
    foundation::Array<uint8>& mBytes;
    usize mOffset = 0;
};

bool IsUniform(const math::Vector3& scale) noexcept
{
    return scale.X == scale.Y && scale.Y == scale.Z;
}

format::CompressedClipErrorMetric
SelectMetric(const Clip& clip, const Skeleton& skeleton, CookErrorMetric policy) noexcept
{
    if (policy == CookErrorMetric::RigidQvv)
    {
        return format::CompressedClipErrorMetric::RigidQvv;
    }
    if (policy == CookErrorMetric::Affine)
    {
        return format::CompressedClipErrorMetric::Affine;
    }
    for (const SkeletonJointRecord& joint : skeleton.GetJoints())
    {
        if (IsUniform(joint.RestLocal.Scale) == false)
        {
            return format::CompressedClipErrorMetric::Affine;
        }
    }
    for (const math::TransformTRS& sample : clip.GetSamples())
    {
        if (IsUniform(sample.Scale) == false)
        {
            return format::CompressedClipErrorMetric::Affine;
        }
    }
    return format::CompressedClipErrorMetric::RigidQvv;
}

bool AreSettingsValid(const CompressedClipCookSettings& settings) noexcept
{
    return math::IsFinite(settings.PrecisionMeters) == true && settings.PrecisionMeters > 0 &&
           math::IsFinite(settings.ShellDistanceMeters) == true && settings.ShellDistanceMeters > 0 &&
           settings.Level <= format::CompressedClipLevel::Highest &&
           (settings.Metric == CookErrorMetric::Automatic || settings.Metric == CookErrorMetric::RigidQvv ||
            settings.Metric == CookErrorMetric::Affine);
}

rtm::qvvf ToQvv(const math::TransformTRS& value) noexcept
{
    return rtm::qvv_set(rtm::quat_set(value.Rotation.X, value.Rotation.Y, value.Rotation.Z, value.Rotation.W),
                        rtm::vector_set(value.Translation.X, value.Translation.Y, value.Translation.Z, 0.0F),
                        rtm::vector_set(value.Scale.X, value.Scale.Y, value.Scale.Z, 0.0F));
}

/// Build ACL's raw track list: one track per skeleton joint, parents included for the metric.
void BuildRawTracks(const Clip& clip,
                    const Skeleton& skeleton,
                    const CompressedClipCookSettings& settings,
                    acl::iallocator& inoutAllocator,
                    acl::track_array_qvvf& inoutTracks) noexcept
{
    const foundation::BorrowedView<const SkeletonJointRecord> joints = skeleton.GetJoints();
    const foundation::BorrowedView<const uint64> trackJointIds = clip.GetTrackJointIds();
    const foundation::BorrowedView<const math::TransformTRS> samples = clip.GetSamples();
    const usize trackCount = trackJointIds.GetSize();
    const uint32 sampleCount = clip.GetSampleCount();
    const float32 sampleRate = static_cast<float32>(clip.GetSampleRateHertz());
    const float32 unitsPerMeter = 1.0F / skeleton.GetMetersPerUnit();
    for (uint32 joint = 0; joint < joints.GetSize(); ++joint)
    {
        uint32 outputTrack = acl::k_invalid_track_index;
        for (usize track = 0; track < trackCount; ++track)
        {
            if (trackJointIds[track] == joints[joint].JointId)
            {
                outputTrack = static_cast<uint32>(track);
            }
        }
        acl::track_desc_transformf description{};
        description.default_value = ToQvv(joints[joint].RestLocal);
        description.output_index = outputTrack;
        description.parent_index =
            joints[joint].ParentIndex == NO_PARENT_JOINT ? acl::k_invalid_track_index : joints[joint].ParentIndex;
        description.precision = settings.PrecisionMeters * unitsPerMeter;
        description.shell_distance = settings.ShellDistanceMeters * unitsPerMeter;
        acl::track_qvvf raw = acl::track_qvvf::make_reserve(description, inoutAllocator, sampleCount, sampleRate);
        for (uint32 sample = 0; sample < sampleCount; ++sample)
        {
            const math::TransformTRS& value = outputTrack == acl::k_invalid_track_index
                                                  ? joints[joint].RestLocal
                                                  : samples[static_cast<usize>(sample) * trackCount + outputTrack];
            raw[sample] = ToQvv(value);
        }
        inoutTracks[joint] = foundation::Move(raw);
    }
}

void WritePackage(const Clip& clip,
                  const Skeleton& skeleton,
                  const CompressedClipCookSettings& settings,
                  format::CompressedClipErrorMetric metric,
                  const acl::compressed_tracks& payload,
                  foundation::Array<uint8>& inoutPackage) noexcept
{
    const foundation::BorrowedView<const uint64> trackJointIds = clip.GetTrackJointIds();
    const uint32 trackCount = static_cast<uint32>(trackJointIds.GetSize());
    const foundation::Fingerprint128 compatibility = skeleton.GetCompatibility();
    const foundation::Fingerprint128 source = clip.GetFingerprint();
    PackageWriter writer(inoutPackage);
    writer.Write(format::COMPRESSED_CLIP_MAGIC);
    writer.Write(format::COMPRESSED_CLIP_FORMAT_VERSION);
    writer.Write(format::COMPRESSED_CLIP_CODEC_ACL);
    writer.Write(format::COMPRESSED_CLIP_ACL_VERSION_2_1_0);
    writer.Write(compatibility.Low);
    writer.Write(compatibility.High);
    writer.Write(source.Low);
    writer.Write(source.High);
    writer.Write(clip.GetIdentity().AuthoringId);
    writer.Write(clip.GetIdentity().Revision);
    writer.WriteFloat64(clip.GetDurationSeconds());
    writer.WriteFloat64(clip.GetSampleRateHertz());
    writer.Write(clip.GetSampleCount());
    writer.Write(trackCount);
    writer.Write(static_cast<uint8>(clip.GetWrapMode()));
    writer.Write(static_cast<uint8>(metric));
    writer.Write(static_cast<uint8>(settings.Level));
    writer.Write(uint8{0});
    writer.WriteFloat32(settings.PrecisionMeters);
    writer.WriteFloat32(settings.ShellDistanceMeters);
    writer.Write(payload.get_size());
    LUDUS_ASSERT(writer.GetOffset() == format::COMPRESSED_CLIP_HEADER_BYTES);
    for (uint32 track = 0; track < trackCount; ++track)
    {
        uint32 jointIndex = 0;
        [[maybe_unused]] const AnimationStatus status = skeleton.TryFindJointIndex(trackJointIds[track], jointIndex);
        LUDUS_ASSERT(status == AnimationStatus::Success);
        const math::TransformTRS& rest = skeleton.GetJoints()[jointIndex].RestLocal;
        writer.Write(trackJointIds[track]);
        writer.WriteFloat32(rest.Rotation.X);
        writer.WriteFloat32(rest.Rotation.Y);
        writer.WriteFloat32(rest.Rotation.Z);
        writer.WriteFloat32(rest.Rotation.W);
        writer.WriteFloat32(rest.Translation.X);
        writer.WriteFloat32(rest.Translation.Y);
        writer.WriteFloat32(rest.Translation.Z);
        writer.WriteFloat32(rest.Scale.X);
        writer.WriteFloat32(rest.Scale.Y);
        writer.WriteFloat32(rest.Scale.Z);
    }
    // The array was zero-filled, so the alignment padding is already zero.
    const usize payloadOffset = format::GetCompressedClipPayloadOffset(trackCount);
    const uint8* payloadBytes = static_cast<const uint8*>(static_cast<const void*>(&payload));
    for (usize index = 0; index < payload.get_size(); ++index)
    {
        inoutPackage[payloadOffset + index] = payloadBytes[index];
    }
}

/// Release ACL's output buffer through the allocator that produced it.
class CompressedTracksOwner final
{
public:
    explicit CompressedTracksOwner(CookAllocator& inoutAllocator) noexcept : mAllocator(inoutAllocator) {}
    CompressedTracksOwner(const CompressedTracksOwner&) = delete;
    CompressedTracksOwner& operator=(const CompressedTracksOwner&) = delete;
    ~CompressedTracksOwner() noexcept
    {
        if (mTracksOrNull != nullptr)
        {
            mAllocator.deallocate(mTracksOrNull, mTracksOrNull->get_size());
        }
    }

    /// ACL's output parameter.
    [[nodiscard]] acl::compressed_tracks*& GetOutput() noexcept
    {
        return mTracksOrNull;
    }

private:
    CookAllocator& mAllocator;
    acl::compressed_tracks* mTracksOrNull = nullptr;
};
} // namespace

AnimationStatus TryCookCompressedClip(const Clip& clip,
                                      const Skeleton& skeleton,
                                      const CompressedClipCookSettings& settings,
                                      foundation::Array<uint8>& outPackage,
                                      CompressedClipCookResult& outResult) noexcept
{
    if (clip.IsPrepared() == false || skeleton.IsPrepared() == false || clip.GetTrackCount() == 0 ||
        AreSettingsValid(settings) == false)
    {
        return AnimationStatus::InvalidArgument;
    }
    if (clip.GetSkeletonCompatibility() != skeleton.GetCompatibility())
    {
        return AnimationStatus::IncompatibleSkeleton;
    }
    const format::CompressedClipErrorMetric metric = SelectMetric(clip, skeleton, settings.Metric);
    CookAllocator allocator;
    acl::qvvf_transform_error_metric rigidMetric;
    acl::qvvf_matrix3x4f_transform_error_metric affineMetric;
    acl::compression_settings codecSettings = acl::get_default_compression_settings();
    codecSettings.level = static_cast<acl::compression_level8>(settings.Level);
    codecSettings.error_metric = metric == format::CompressedClipErrorMetric::Affine
                                     ? static_cast<acl::itransform_error_metric*>(&affineMetric)
                                     : static_cast<acl::itransform_error_metric*>(&rigidMetric);
    // Keep every authored sample: the runtime admits only unstripped, unoptimized-loop payloads.
    codecSettings.optimize_loops = false;
    codecSettings.keyframe_stripping = acl::compression_keyframe_stripping_settings{};
    CompressedTracksOwner compressed(allocator);
    {
        acl::track_array_qvvf rawTracks(allocator, skeleton.GetJointCount());
        BuildRawTracks(clip, skeleton, settings, allocator, rawTracks);
        acl::output_stats stats{};
        const acl::error_result result =
            acl::compress_track_list(allocator, rawTracks, codecSettings, compressed.GetOutput(), stats);
        if (result.any() == true || compressed.GetOutput() == nullptr)
        {
            return AnimationStatus::InvalidArgument;
        }
    }
    const usize payloadOffset = format::GetCompressedClipPayloadOffset(clip.GetTrackCount());
    const usize packageBytes = payloadOffset + compressed.GetOutput()->get_size();
    foundation::Array<uint8> package;
    if (package.TryEnsureCapacity(packageBytes) == false || package.TryResize(packageBytes, uint8{0}) == false)
    {
        return AnimationStatus::OutOfMemory;
    }
    WritePackage(clip, skeleton, settings, metric, *compressed.GetOutput(), package);
    // Reconstruct through the runtime adapter: a package it would reject is never published.
    CompressedClip admitted;
    const AnimationStatus status = TryPrepareCompressedClip(
        {package.GetData(), package.GetSize()},
        skeleton,
        { .MaxTracks = clip.GetTrackCount(), .MaxSamples = clip.GetSampleCount(), .MaxPackageBytes = packageBytes },
        admitted);
    if (status != AnimationStatus::Success)
    {
        return status;
    }
    outResult =
    {
        .PackageBytes = packageBytes,
        .PayloadBytes = compressed.GetOutput()->get_size(),
        .Metric = metric,
    };
    outPackage = foundation::Move(package);
    return AnimationStatus::Success;
}
} // namespace ludus::animation::cook
