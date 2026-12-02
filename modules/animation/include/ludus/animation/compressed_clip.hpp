#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/animation/skeleton.hpp>
#include <ludus/animation/status.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/math/transform.hpp>

/// @file
/// Compressed pose tracks: admission of an LACL package and allocation-free decode.
///
/// A compressed clip holds only pose tracks. Timeline events and the root trajectory stay
/// in an uncompressed control Clip, which may have zero pose tracks; ClipPlayer advances
/// that clip and the visual pose samples the compressed one at the player's time. See
/// docs/architecture/skeletal-animation.md, "A2 ACL cooker and runtime decoder".
namespace ludus::animation
{
/// @brief Default admission size of one serialized compressed clip package (64 MiB).
///
/// Bounds the owned payload copy before any allocation; cooked clips are normally far smaller.
inline constexpr foundation::usize DEFAULT_COMPRESSED_CLIP_MAX_BYTES = foundation::usize{64} * 1024 * 1024;

/// Per-package preparation admission policy.
struct CompressedClipLimits final
{
    foundation::usize MaxTracks = DEFAULT_CLIP_MAX_TRACKS;                 ///< Positive track count limit.
    foundation::usize MaxSamples = DEFAULT_CLIP_MAX_SAMPLES;               ///< Positive per-track sample limit.
    foundation::usize MaxPackageBytes = DEFAULT_COMPRESSED_CLIP_MAX_BYTES; ///< Positive serialized size limit.
};

/// @brief Codec settings recorded by the cooker, for provenance and quality reports.
struct CompressedClipQuality final
{
    foundation::float32 PrecisionMeters = 0;     ///< Allowed error at the virtual shell, in meters.
    foundation::float32 ShellDistanceMeters = 0; ///< Virtual vertex distance from each joint, in meters.
    foundation::uint8 ErrorMetric = 0;           ///< format::CompressedClipErrorMetric value.
    foundation::uint8 Level = 0;                 ///< format::CompressedClipLevel value.
};

namespace detail
{
struct CompressedClipStorage;
struct CompressedClipDecoderStorage;
} // namespace detail

/// @brief Immutable, move-only validated compressed pose generation bound to one skeleton.
///
/// Owns a 16-byte aligned copy of the codec payload, the track-to-joint map and the codec
/// defaults. Const reads are safe concurrently while the owner stays alive and unmoved;
/// replacement, move and destruction require external synchronization with readers and with
/// every decoder that sampled it.
class CompressedClip final
{
public:
    CompressedClip() noexcept;                                  ///< Construct unprepared storage without allocation.
    ~CompressedClip() noexcept;                                 ///< Release the generation; no readers may remain.
    CompressedClip(CompressedClip&& other) noexcept;            ///< Transfer ownership; other becomes unprepared.
    CompressedClip& operator=(CompressedClip&& other) noexcept; ///< Release this generation and take other's.
    CompressedClip(const CompressedClip&) = delete;             ///< Generations are not implicitly copied.
    CompressedClip& operator=(const CompressedClip&) = delete;  ///< Generations are not implicitly copied.

    [[nodiscard]] bool IsPrepared() const noexcept;                        ///< Whether a generation is owned.
    [[nodiscard]] ClipIdentity GetIdentity() const noexcept;               ///< Package identity, or zeros.
    [[nodiscard]] foundation::float64 GetDurationSeconds() const noexcept; ///< Duration, or zero when unprepared.
    [[nodiscard]] foundation::float64 GetSampleRateHertz() const noexcept; ///< Sample rate, or zero.
    [[nodiscard]] foundation::uint32 GetSampleCount() const noexcept;      ///< Samples per track, or zero.
    [[nodiscard]] foundation::uint32 GetTrackCount() const noexcept;       ///< Output track count, or zero.
    [[nodiscard]] ClipWrapMode GetWrapMode() const noexcept;               ///< Wrap mode; Clamp when unprepared.
    [[nodiscard]] CompressedClipQuality GetQuality() const noexcept;       ///< Recorded cook settings.
    /// Compatibility identity of the skeleton the package was cooked for; zero when unprepared.
    [[nodiscard]] foundation::Fingerprint128 GetSkeletonCompatibility() const noexcept;
    /// Fingerprint of the reference Clip the package was cooked from; zero when unprepared.
    [[nodiscard]] foundation::Fingerprint128 GetSourceFingerprint() const noexcept;
    /// Bytes of the owned codec payload, excluding the LACL header and track table; zero when unprepared.
    [[nodiscard]] foundation::usize GetPayloadBytes() const noexcept;

    /// @brief Skeleton joint identity of each cooked output track; empty when unprepared.
    ///
    /// Borrowed from this owner: valid until it is moved, replaced or destroyed.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint64> GetTrackJointIds() const noexcept;

private:
    friend AnimationStatus TryPrepareCompressedClip(foundation::BorrowedView<const foundation::uint8> package,
                                                    const Skeleton& skeleton,
                                                    const CompressedClipLimits& limits,
                                                    CompressedClip& outClip) noexcept;
    friend class CompressedClipDecoder;
    foundation::UniquePtr<detail::CompressedClipStorage> mStorage;
};

/// @brief Validate a serialized LACL package against a skeleton and publish a generation.
///
/// Every check runs on the borrowed bytes before anything is allocated or any byte reaches ACL:
///
/// - A null view with a nonzero size is rejected (InvalidArgument), and a package larger than
///   limits.MaxPackageBytes (BudgetExceeded). An empty view, one shorter than the header, a
///   wrong magic, format version, codec or codec version, nonzero reserved fields, or a declared
///   payload that does not end the package exactly is MalformedPackage.
/// - The payload is structurally valid for the decoder settings Ludus compiles: its declared
///   size and hash, its single transform algorithm, formats and flags, and every internal
///   offset, segment and bit rate the decoder reads lie inside the payload (MalformedPackage).
/// - Track and sample counts are positive, within limits (BudgetExceeded), and equal in the
///   header and the payload; the timeline follows TryPrepareClip's rules (InvalidArgument).
/// - The skeleton compatibility identity matches (IncompatibleSkeleton). Each track joint
///   identity exists in the skeleton exactly once (InvalidJointId), and each track's codec
///   default equals that joint's rest value bit for bit (IncompatibleSkeleton).
///
/// Preparation then allocates the owned payload copy and tables fallibly.
/// @param package Borrowed package bytes; they need not survive a successful return. Any alignment.
/// @param skeleton Prepared skeleton the package was cooked for.
/// @param limits Admission policy.
/// @param outClip Replaced only on Success, preserving any previous generation on every failure.
/// @return Success or the failure listed above, or OutOfMemory. No thread affinity.
[[nodiscard]] AnimationStatus TryPrepareCompressedClip(foundation::BorrowedView<const foundation::uint8> package,
                                                       const Skeleton& skeleton,
                                                       const CompressedClipLimits& limits,
                                                       CompressedClip& outClip) noexcept;

/// @brief Caller-owned, move-only decoder scratch for compressed clip sampling.
///
/// Holds a private ACL decompression context and a decoded track buffer. Preparation
/// allocates both fallibly; sampling never allocates. One decoder serves one caller at a
/// time: two instances or jobs never share a decoder. It may sample any clip whose track
/// count fits its capacity; sampling a different clip generation rebinds it without
/// allocation. A clip that a decoder sampled must outlive the decoder's next sample call.
class CompressedClipDecoder final
{
public:
    CompressedClipDecoder() noexcept;                                         ///< Construct unprepared, no allocation.
    ~CompressedClipDecoder() noexcept;                                        ///< Release the scratch.
    CompressedClipDecoder(CompressedClipDecoder&& other) noexcept;            ///< Transfer the scratch.
    CompressedClipDecoder& operator=(CompressedClipDecoder&& other) noexcept; ///< Release and take other's.
    CompressedClipDecoder(const CompressedClipDecoder&) = delete;             ///< Scratch is not shared.
    CompressedClipDecoder& operator=(const CompressedClipDecoder&) = delete;  ///< Scratch is not shared.

    [[nodiscard]] bool IsPrepared() const noexcept;                     ///< Whether scratch is owned.
    [[nodiscard]] foundation::uint32 GetTrackCapacity() const noexcept; ///< Largest decodable track count.

    /// @brief Decode the clip's pose at a timeline position into a local pose.
    ///
    /// Equivalent to TrySampleClip on the reference clip within the cooked error budget: time
    /// maps to the same bracketing samples and endpoint gap, ACL interpolates between them, and
    /// untracked joints receive their skeleton rest value. Every decoded track is validated
    /// before the pose changes; the pose revision increases once on success.
    /// @param clip Prepared compressed clip.
    /// @param sampleTimeSeconds Finite timeline position in [0, duration]; narrowed to float32 for ACL.
    /// @param inoutPose Prepared local pose with the clip's skeleton compatibility identity; unchanged on failure.
    /// @return Success, InvalidArgument (unprepared input, too small a decoder or out-of-range time),
    ///         IncompatibleSkeleton or InvalidTransform. Allocation-free.
    [[nodiscard]] AnimationStatus
    TrySampleClip(const CompressedClip& clip, foundation::float64 sampleTimeSeconds, LocalPose& inoutPose) noexcept;

    /// @brief Decode one joint's parent-local value at a timeline position.
    ///
    /// Uses ACL's single-track decode, with the same defaults and interpolation as TrySampleClip.
    /// An untracked joint returns its skeleton rest value without decoding.
    /// @param clip Prepared compressed clip.
    /// @param sampleTimeSeconds Finite timeline position in [0, duration].
    /// @param jointIndex Skeleton joint index, below the skeleton's joint count.
    /// @param outValue Replaced only on Success with a normalized rotation.
    /// @return Success, InvalidArgument, OutOfRange (joint index) or InvalidTransform. Allocation-free.
    [[nodiscard]] AnimationStatus TrySampleJoint(
        const CompressedClip& clip,
        foundation::float64 sampleTimeSeconds, // NOLINT(bugprone-easily-swappable-parameters): seconds, index
        foundation::uint32 jointIndex,
        foundation::math::TransformTRS& outValue) noexcept;

private:
    friend AnimationStatus TryPrepareCompressedClipDecoder(foundation::uint32 trackCapacity,
                                                           CompressedClipDecoder& outDecoder) noexcept;
    foundation::UniquePtr<detail::CompressedClipDecoderStorage> mStorage;
};

/// @brief Reserve decoder scratch for clips of at most trackCapacity output tracks.
///
/// @param trackCapacity Positive track capacity, at most DEFAULT_CLIP_MAX_TRACKS.
/// @param outDecoder Replaced only on Success, preserving any previous scratch on failure.
/// @return Success, InvalidArgument or OutOfMemory. No thread affinity.
[[nodiscard]] AnimationStatus TryPrepareCompressedClipDecoder(foundation::uint32 trackCapacity,
                                                              CompressedClipDecoder& outDecoder) noexcept;
} // namespace ludus::animation
