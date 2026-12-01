#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// LACL compressed clip package (Ludus::AnimationFormat).
///
/// The single contract between the offline producer of compressed pose tracks
/// (Ludus::AnimationCook) and the runtime decoder (Ludus::Animation
/// TryPrepareCompressedClip). It is owned by neither side and depends only on
/// FoundationBase. See docs/architecture/skeletal-animation.md, "A2 ACL cooker
/// and runtime decoder".
///
/// A package is little-endian and laid out in this order, with no other bytes:
///
/// 1. CompressedClipHeader (COMPRESSED_CLIP_HEADER_BYTES).
/// 2. Header TrackCount x CompressedClipTrackRecord, in cooked output track order.
/// 3. Zero padding up to GetCompressedClipPayloadOffset(TrackCount), a multiple of
///    COMPRESSED_CLIP_PAYLOAD_ALIGNMENT bytes.
/// 4. PayloadBytes of codec payload, ending the package.
///
/// The record structs document the wire layout and are checked with
/// static_asserts. Serialize them field by field in little-endian order; never
/// copy the structs, so host padding and endianness cannot leak into a package.
/// The codec payload is the pinned codec's own buffer (COMPRESSED_CLIP_CODEC_ACL:
/// an ACL 2.1.0 compressed_tracks buffer, which is little-endian on every
/// supported target). The runtime validates it structurally before ACL reads it.
namespace ludus::animation::format
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// File magic "LACL" read as a little-endian uint32.
inline constexpr uint32 COMPRESSED_CLIP_MAGIC = 0x4C43414CU;
/// Version 1: this header, 48-byte track records and one ACL payload.
inline constexpr uint32 COMPRESSED_CLIP_FORMAT_VERSION = 1;
/// Codec tag of an Animation Compression Library payload.
inline constexpr uint32 COMPRESSED_CLIP_CODEC_ACL = 1;
/// @brief Codec version of the pinned ACL 2.1.0 payload.
///
/// ACL's own compressed_tracks_version16::v02_01_00 value; a payload of any other
/// version is rejected before decode, even when ACL itself could read it.
inline constexpr uint32 COMPRESSED_CLIP_ACL_VERSION_2_1_0 = 10;
/// Byte alignment of the payload offset; ACL requires 16-byte aligned buffers.
inline constexpr usize COMPRESSED_CLIP_PAYLOAD_ALIGNMENT = 16;

/// Error metric the cooker measured against, recorded for provenance.
enum class CompressedClipErrorMetric : uint8
{
    /// Rigid translation/rotation/scale composition (ACL qvvf_transform_error_metric). Exact for
    /// hierarchies without nonuniform scale.
    RigidQvv = 0,
    /// Affine 3x4 composition that keeps shear (ACL qvvf_matrix3x4f_transform_error_metric),
    /// matching Ludus forward kinematics when nonuniform scale is present.
    Affine = 1,
};

/// ACL compression level the cooker searched with; higher levels search more bit-rate permutations.
enum class CompressedClipLevel : uint8
{
    Lowest = 0,  ///< ACL compression_level8::lowest.
    Low = 1,     ///< ACL compression_level8::low.
    Medium = 2,  ///< ACL compression_level8::medium.
    High = 3,    ///< ACL compression_level8::high.
    Highest = 4, ///< ACL compression_level8::highest.
};

/// @brief Fixed package header, serialized field by field in this order.
///
/// Field offsets are the running sum of the preceding field widths; the struct has no
/// implicit padding, which the static_asserts below verify.
struct CompressedClipHeader final
{
    uint32 Magic;                     ///< COMPRESSED_CLIP_MAGIC.
    uint32 FormatVersion;             ///< COMPRESSED_CLIP_FORMAT_VERSION.
    uint32 Codec;                     ///< COMPRESSED_CLIP_CODEC_ACL.
    uint32 CodecVersion;              ///< COMPRESSED_CLIP_ACL_VERSION_2_1_0.
    uint64 SkeletonCompatibilityLow;  ///< Low word of the bound skeleton's compatibility identity.
    uint64 SkeletonCompatibilityHigh; ///< High word of the bound skeleton's compatibility identity.
    uint64 SourceFingerprintLow;      ///< Low word of the reference clip fingerprint the cook read.
    uint64 SourceFingerprintHigh;     ///< High word of the reference clip fingerprint the cook read.
    uint64 AuthoringId;               ///< Nonzero clip authoring identity.
    uint64 Revision;                  ///< Clip content revision; any value.
    float64 DurationSeconds;          ///< Authored timeline length, as the reference clip stored it.
    float64 SampleRateHertz;          ///< Reference sample rate; the payload stores it rounded to float32.
    uint32 SampleCount;               ///< Samples per track; equals the payload's sample count.
    uint32 TrackCount;                ///< Cooked output tracks; equals the payload's track count.
    uint8 WrapMode;                   ///< ClipWrapMode value: 0 Clamp, 1 Loop.
    uint8 ErrorMetric;                ///< CompressedClipErrorMetric value.
    uint8 Level;                      ///< CompressedClipLevel value.
    uint8 Reserved;                   ///< Zero.
    float32 PrecisionMeters;          ///< Allowed error at the virtual shell, in meters.
    float32 ShellDistanceMeters;      ///< Virtual vertex distance from each joint, in meters.
    uint32 PayloadBytes;              ///< Codec payload bytes after the padding.
};

/// Serialized header width: the field schema above, without host padding.
inline constexpr usize COMPRESSED_CLIP_HEADER_BYTES = 4 * sizeof(uint32) + 6 * sizeof(uint64) + 2 * sizeof(float64) +
                                                      2 * sizeof(uint32) + 4 * sizeof(uint8) + 2 * sizeof(float32) +
                                                      sizeof(uint32);
static_assert(sizeof(CompressedClipHeader) == COMPRESSED_CLIP_HEADER_BYTES, "LACL header has no implicit padding");

/// Number of float32 rotation components in a track record.
inline constexpr usize COMPRESSED_CLIP_ROTATION_COMPONENTS = 4;
/// Number of float32 translation or scale components in a track record.
inline constexpr usize COMPRESSED_CLIP_VECTOR_COMPONENTS = 3;

/// @brief One cooked output track: the joint it animates and the codec default value.
///
/// The cooker passes exactly these values to ACL as the track's default; ACL may omit any
/// subtrack whose samples equal its default, and the runtime writer reproduces them. The
/// default is the joint's skeleton rest value with a normalized rotation.
struct CompressedClipTrackRecord final
{
    uint64 JointId; ///< Skeleton joint identity; unique within the package.
    float32
        Rotation[COMPRESSED_CLIP_ROTATION_COMPONENTS]; ///< Default rotation (x, y, z, w), a unit Hamilton quaternion.
    float32 Translation[COMPRESSED_CLIP_VECTOR_COMPONENTS]; ///< Default parent-local translation (x, y, z) in skeleton
                                                            ///< units.
    float32 Scale[COMPRESSED_CLIP_VECTOR_COMPONENTS];       ///< Default parent-local scale (x, y, z).
};

/// Serialized track record width: joint identity and ten float32 components.
inline constexpr usize COMPRESSED_CLIP_TRACK_RECORD_BYTES =
    sizeof(uint64) + (COMPRESSED_CLIP_ROTATION_COMPONENTS + 2 * COMPRESSED_CLIP_VECTOR_COMPONENTS) * sizeof(float32);
static_assert(sizeof(CompressedClipTrackRecord) == COMPRESSED_CLIP_TRACK_RECORD_BYTES,
              "LACL track record has no implicit padding");

/// @brief Byte offset of the codec payload in a package with trackCount track records.
///
/// The caller bounds trackCount by its admission limits first, so the product cannot overflow.
/// @param trackCount Number of track records.
/// @return The header and track table width rounded up to COMPRESSED_CLIP_PAYLOAD_ALIGNMENT.
[[nodiscard]] constexpr usize GetCompressedClipPayloadOffset(usize trackCount) noexcept
{
    const usize tableEnd = COMPRESSED_CLIP_HEADER_BYTES + trackCount * COMPRESSED_CLIP_TRACK_RECORD_BYTES;
    return (tableEnd + COMPRESSED_CLIP_PAYLOAD_ALIGNMENT - 1) / COMPRESSED_CLIP_PAYLOAD_ALIGNMENT *
           COMPRESSED_CLIP_PAYLOAD_ALIGNMENT;
}
} // namespace ludus::animation::format
