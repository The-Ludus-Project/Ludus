// Structural admission of ACL 2.1.0 compressed_tracks payloads.
//
// ACL's compressed_tracks::is_valid checks alignment, tag, algorithm and version, and hashes a
// length read from the blob itself; it bounds no internal offset. This file recomputes the
// layout that ACL 2.1.0's writer (includes/acl/compression/impl/compress.transform.impl.h,
// write_stream_data.h, write_sub_track_types.h, write_segment_data.h, normalize.transform.h)
// produces for the settings Ludus cooks with, and accepts only a payload whose every offset,
// count, bit rate and size equals that layout. Thanks to Nicholas Frechette and the ACL
// contributors for the codec and its documented buffer layout; the canonical-layout check is
// Ludus's own, per docs/architecture/skeletal-animation.md, "Admission and allocation".

#include "internal/acl_payload.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/byte_order.hpp>

#include <acl/core/algorithm_types.h>
#include <acl/core/buffer_tag.h>
#include <acl/core/compressed_tracks_version.h>
#include <acl/core/hash.h>
#include <acl/core/impl/compressed_headers.h>
#include <acl/core/impl/variable_bit_rates.h>
#include <acl/core/range_reduction_types.h>
#include <acl/core/track_formats.h>
#include <acl/core/track_types.h>
#include <acl/math/quat_packing.h>

#include <bit>
#include <cstddef>

namespace ludus::animation::detail
{
using foundation::float32;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
namespace acl_impl = acl::acl_impl;

/// Absolute byte offsets of the fixed headers: raw_buffer_header, tracks_header, transform_tracks_header.
constexpr usize TRACKS_HEADER_OFFSET = sizeof(acl_impl::raw_buffer_header);
constexpr usize TRANSFORM_HEADER_OFFSET = TRACKS_HEADER_OFFSET + sizeof(acl_impl::tracks_header);
constexpr usize FIXED_HEADERS_BYTES = TRANSFORM_HEADER_OFFSET + sizeof(acl_impl::transform_tracks_header);

static_assert(sizeof(acl_impl::raw_buffer_header) == 2 * sizeof(uint32), "ACL 2.1.0 raw buffer header layout");
static_assert(offsetof(acl_impl::tracks_header, version) == sizeof(uint32), "ACL 2.1.0 tracks header layout");
static_assert(offsetof(acl_impl::tracks_header, num_tracks) == 2 * sizeof(uint32), "ACL 2.1.0 tracks header layout");
/// Tag, version word, track and sample counts, sample rate and packed flags.
constexpr usize TRACKS_HEADER_WORD_COUNT = 6;
static_assert(offsetof(acl_impl::tracks_header, misc_packed) == (TRACKS_HEADER_WORD_COUNT - 1) * sizeof(uint32),
              "ACL 2.1.0 tracks header layout");
static_assert(sizeof(acl_impl::tracks_header) == TRACKS_HEADER_WORD_COUNT * sizeof(uint32),
              "ACL 2.1.0 tracks header layout");
/// Eight counts then five 32-bit offsets.
constexpr usize TRANSFORM_HEADER_FIELD_COUNT = 13;
static_assert(sizeof(acl_impl::transform_tracks_header) == TRANSFORM_HEADER_FIELD_COUNT * sizeof(uint32),
              "ACL 2.1.0 transform tracks header layout");
/// animated_pose_bit_size, animated_rotation_bit_size, animated_translation_bit_size, segment_data.
constexpr usize SEGMENT_HEADER_FIELD_COUNT = 4;
static_assert(sizeof(acl_impl::segment_header) == SEGMENT_HEADER_FIELD_COUNT * sizeof(uint32),
              "ACL 2.1.0 segment header layout");

/// Field indices of transform_tracks_header, in declaration order.
enum class TransformField : uint8
{
    SegmentCount,
    AnimatedVariableSubTracks,
    AnimatedRotations,
    AnimatedTranslations,
    AnimatedScales,
    ConstantRotations,
    ConstantTranslations,
    ConstantScales,
    DatabaseOffset,
    SegmentHeadersOffset,
    SubTrackTypesOffset,
    ConstantDataOffset,
    ClipRangeDataOffset,
};

/// misc_packed bits of tracks_header (compressed_headers.h set_* accessors).
constexpr uint32 MISC_HAS_SCALE = 1U << 0U;
constexpr uint32 MISC_DEFAULT_SCALE_ONE = 1U << 1U;
constexpr uint32 MISC_SCALE_FORMAT_SHIFT = 2;
constexpr uint32 MISC_TRANSLATION_FORMAT_SHIFT = 3;
constexpr uint32 MISC_ROTATION_FORMAT_SHIFT = 4;
constexpr uint32 MISC_TRIVIAL_DEFAULTS = 1U << 9U;
/// Bits Ludus's settings require exactly; has_scale and trivial defaults may take either value.
constexpr uint32 MISC_REQUIRED_BITS =
    MISC_DEFAULT_SCALE_ONE | (static_cast<uint32>(acl::vector_format8::vector3f_variable) << MISC_SCALE_FORMAT_SHIFT) |
    (static_cast<uint32>(acl::vector_format8::vector3f_variable) << MISC_TRANSLATION_FORMAT_SHIFT) |
    (static_cast<uint32>(acl::rotation_format8::quatf_drop_w_variable) << MISC_ROTATION_FORMAT_SHIFT);

/// Packed sub-track type codes (write_sub_track_types.h): two bits each, sixteen per uint32 entry.
constexpr uint32 SUB_TRACK_DEFAULT = 0;
constexpr uint32 SUB_TRACK_CONSTANT = 1;
constexpr uint32 SUB_TRACK_ANIMATED = 2;
constexpr uint32 SUB_TRACK_TYPE_BITS = 2;
constexpr uint32 SUB_TRACK_TYPE_MASK = 3;
constexpr uint32 SUB_TRACKS_PER_ENTRY = acl_impl::k_num_sub_tracks_per_packed_entry;

/// Constant samples: three float32 components (drop-W rotations swizzled, full-precision vectors).
constexpr usize CONSTANT_SAMPLE_BYTES = 3 * sizeof(float32);
/// Clip range entry of one animated sub-track: minimum and extent of three components.
constexpr usize CLIP_RANGE_ENTRY_BYTES = acl::k_clip_range_reduction_vector3_range_size;
static_assert(acl::get_range_reduction_rotation_size(acl::rotation_format8::quatf_drop_w_variable) ==
                  CLIP_RANGE_ENTRY_BYTES,
              "Drop-W rotation ranges have the vector3 range width");
/// Components stored per variable sub-track sample (drop-W rotation or vector3).
constexpr uint32 COMPONENTS_PER_SUB_TRACK = 3;
/// Segment range entry of one variable sub-track: one byte per minimum and extent component.
constexpr usize SEGMENT_RANGE_ENTRY_BYTES =
    static_cast<usize>(acl::k_segment_range_reduction_num_bytes_per_component) * 2 * COMPONENTS_PER_SUB_TRACK;
/// Animated rotations are padded to groups of four in the per-track format and segment range data.
constexpr uint32 ROTATION_GROUP_SIZE = 4;
/// Per-track format byte for raw 32-bit components (write_stream_data.h remaps 32 to 31).
constexpr uint8 RAW_FORMAT_BYTE = 31;
constexpr uint32 RAW_COMPONENT_BITS = 32;
/// Trailing bytes the writer appends for unaligned 16-byte loads when no metadata follows.
constexpr usize TRAILING_LOAD_PADDING = 15;
/// Sentinel ending the segment start index table.
constexpr uint32 SEGMENT_INDEX_SENTINEL = 0xFFFFFFFFU;
/// Offsets that ACL's ptr_offset32 treats as absent.
constexpr uint32 INVALID_OFFSET = 0xFFFFFFFFU;
/// Alignments the writer applies between regions.
constexpr usize REGION_ALIGNMENT = 4;
constexpr usize SEGMENT_RANGE_ALIGNMENT = 2;
/// Segment search window of the decoder (decompression.transform.h seek_v0): one before, three after.
constexpr uint32 SEGMENT_SEARCH_WINDOW = 4;

constexpr usize AlignUp(usize value, usize alignment) noexcept
{
    return (value + alignment - 1) / alignment * alignment;
}

/// Bounds-checked little-endian reads over the borrowed payload.
class PayloadReader final
{
public:
    explicit PayloadReader(foundation::BorrowedView<const uint8> bytes) noexcept : mBytes(bytes) {}

    [[nodiscard]] bool TryReadUint8(usize offset, uint8& outValue) const noexcept
    {
        if (offset >= mBytes.GetSize())
        {
            return false;
        }
        outValue = mBytes[offset];
        return true;
    }

    [[nodiscard]] bool TryReadUint16(usize offset, uint16& outValue) const noexcept
    {
        return offset <= mBytes.GetSize() && foundation::TryReadLittleEndian(tail(offset), outValue) == true;
    }

    [[nodiscard]] bool TryReadUint32(usize offset, uint32& outValue) const noexcept
    {
        return offset <= mBytes.GetSize() && foundation::TryReadLittleEndian(tail(offset), outValue) == true;
    }

    [[nodiscard]] usize GetSize() const noexcept
    {
        return mBytes.GetSize();
    }

    [[nodiscard]] const uint8* GetData() const noexcept
    {
        return mBytes.GetDataOrNull();
    }

private:
    [[nodiscard]] foundation::BorrowedView<const uint8> tail(usize offset) const noexcept
    {
        return {mBytes.GetDataOrNull() + offset, mBytes.GetSize() - offset};
    }

    foundation::BorrowedView<const uint8> mBytes;
};

/// Default, constant and animated sub-track counts of one kind (rotation, translation or scale).
struct SubTrackCounts final
{
    uint32 Constant = 0;
    uint32 Animated = 0;
};

/// Parse one kind's packed sub-track types; unused trailing bits must be zero and code 3 is invalid.
bool TryCountSubTracks(
    const PayloadReader& reader,
    usize entriesOffset, // NOLINT(bugprone-easily-swappable-parameters): a byte offset and a track count
    uint32 trackCount,
    SubTrackCounts& outCounts) noexcept
{
    SubTrackCounts counts{};
    const uint32 entryCount = (trackCount + SUB_TRACKS_PER_ENTRY - 1) / SUB_TRACKS_PER_ENTRY;
    for (uint32 entry = 0; entry < entryCount; ++entry)
    {
        uint32 packed = 0;
        if (reader.TryReadUint32(entriesOffset + entry * sizeof(uint32), packed) == false)
        {
            return false;
        }
        for (uint32 slot = 0; slot < SUB_TRACKS_PER_ENTRY; ++slot)
        {
            const uint32 shift = (SUB_TRACKS_PER_ENTRY - 1 - slot) * SUB_TRACK_TYPE_BITS;
            const uint32 type = (packed >> shift) & SUB_TRACK_TYPE_MASK;
            const bool isTrack = entry * SUB_TRACKS_PER_ENTRY + slot < trackCount;
            if (isTrack == false)
            {
                if (type != SUB_TRACK_DEFAULT)
                {
                    return false;
                }
                continue;
            }
            if (type == SUB_TRACK_CONSTANT)
            {
                ++counts.Constant;
            }
            else if (type == SUB_TRACK_ANIMATED)
            {
                ++counts.Animated;
            }
            else if (type != SUB_TRACK_DEFAULT)
            {
                return false;
            }
        }
    }
    outCounts = counts;
    return true;
}

/// Bits per component of a per-track format byte, or false for a byte the writer never emits.
bool TryGetComponentBits(uint8 formatByte, uint32& outBits) noexcept
{
    if (formatByte == RAW_FORMAT_BYTE)
    {
        outBits = RAW_COMPONENT_BITS;
        return true;
    }
    // Variable bit rates store their bit count directly; 0 marks a track constant in the segment.
    if (formatByte > acl_impl::k_bit_rate_num_bits[acl_impl::k_highest_bit_rate - 1])
    {
        return false;
    }
    outBits = formatByte;
    return true;
}

/// Sum component bits over count format bytes starting at offset.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a byte offset and a byte count
bool TrySumFormatBits(const PayloadReader& reader, usize offset, uint32 count, uint64& outBits) noexcept
{
    uint64 bits = 0;
    for (uint32 index = 0; index < count; ++index)
    {
        uint8 formatByte = 0;
        uint32 componentBits = 0;
        if (reader.TryReadUint8(offset + index, formatByte) == false ||
            TryGetComponentBits(formatByte, componentBits) == false)
        {
            return false;
        }
        bits += static_cast<uint64>(componentBits) * COMPONENTS_PER_SUB_TRACK;
    }
    outBits = bits;
    return true;
}

/// Check that the decoder's approximate segment search (decompression.transform.h seek_v0) finds
/// the segment containing every key frame within the start index table, sentinel included.
bool IsSegmentSearchBounded(const PayloadReader& reader,
                            usize indicesOffset,
                            uint32 segmentCount,
                            uint32 sampleCount) noexcept
{
    const uint32 samplesPerSegment = sampleCount / segmentCount;
    for (uint32 keyFrame = 0; keyFrame < sampleCount; ++keyFrame)
    {
        const uint32 approximate = keyFrame / samplesPerSegment;
        const uint32 first = approximate > 0 ? approximate - 1 : 0;
        bool isFound = false;
        for (uint32 segment = first; segment < first + SEGMENT_SEARCH_WINDOW && isFound == false; ++segment)
        {
            uint32 start = 0;
            if (segment > segmentCount ||
                reader.TryReadUint32(indicesOffset + segment * sizeof(uint32), start) == false)
            {
                return false;
            }
            if (keyFrame < start)
            {
                uint32 previousStart = 0;
                if (segment == 0 ||
                    reader.TryReadUint32(indicesOffset + (segment - 1) * sizeof(uint32), previousStart) == false ||
                    previousStart > keyFrame)
                {
                    return false;
                }
                isFound = true;
            }
        }
        if (isFound == false)
        {
            return false;
        }
    }
    return true;
}

/// Read the start sample of every segment; the table holds segmentCount starts and a sentinel.
bool TryValidateSegmentStarts(const PayloadReader& reader,
                              usize indicesOffset,
                              uint32 segmentCount,
                              uint32 sampleCount) noexcept
{
    uint32 previous = 0;
    for (uint32 segment = 0; segment <= segmentCount; ++segment)
    {
        uint32 start = 0;
        if (reader.TryReadUint32(indicesOffset + segment * sizeof(uint32), start) == false)
        {
            return false;
        }
        const bool isValid = segment == 0              ? start == 0
                             : segment == segmentCount ? start == SEGMENT_INDEX_SENTINEL
                                                       : start > previous && start < sampleCount;
        if (isValid == false)
        {
            return false;
        }
        previous = start;
    }
    return IsSegmentSearchBounded(reader, indicesOffset, segmentCount, sampleCount);
}

/// Validated header counts shared by the region checks.
struct TransformLayout final
{
    uint32 TrackCount = 0;
    uint32 SampleCount = 0;
    uint32 SegmentCount = 0;
    uint32 VariableSubTracks = 0;
    uint32 AnimatedRotations = 0;
    uint32 AnimatedTranslations = 0;
    uint32 AnimatedScales = 0;
    usize SegmentIndicesOffset = 0; ///< Absolute.
    usize SegmentHeadersOffset = 0; ///< Absolute.
    usize SegmentDataOffset = 0;    ///< Absolute start of segment 0.
};

bool TryReadTransformField(const PayloadReader& reader, TransformField field, uint32& outValue) noexcept
{
    return reader.TryReadUint32(TRANSFORM_HEADER_OFFSET + static_cast<usize>(field) * sizeof(uint32), outValue);
}

/// Validate the transform header's counts and region offsets against the canonical layout.
bool TryValidateTransformHeader(const PayloadReader& reader, bool hasScale, TransformLayout& inoutLayout) noexcept
{
    uint32 fields[TRANSFORM_HEADER_FIELD_COUNT] = {};
    for (usize index = 0; index < TRANSFORM_HEADER_FIELD_COUNT; ++index)
    {
        if (TryReadTransformField(reader, static_cast<TransformField>(index), fields[index]) == false)
        {
            return false;
        }
    }
    const auto field = [&fields](TransformField name) { return fields[static_cast<usize>(name)]; };
    const uint32 segmentCount = field(TransformField::SegmentCount);
    if (segmentCount == 0 || segmentCount > inoutLayout.SampleCount ||
        field(TransformField::DatabaseOffset) != INVALID_OFFSET)
    {
        return false;
    }
    // Region offsets are relative to the transform header, which starts 4-byte aligned.
    const usize trackCount = inoutLayout.TrackCount;
    const usize indicesSize = segmentCount > 1 ? sizeof(uint32) * (static_cast<usize>(segmentCount) + 1) : 0;
    const usize indicesOffset = AlignUp(sizeof(acl_impl::transform_tracks_header), REGION_ALIGNMENT);
    const usize headersOffset = AlignUp(indicesOffset + indicesSize, REGION_ALIGNMENT);
    const usize typesOffset =
        AlignUp(headersOffset + sizeof(acl_impl::segment_header) * segmentCount, REGION_ALIGNMENT);
    const usize kinds = hasScale == true ? 3 : 2;
    const usize entriesPerKind = (trackCount + SUB_TRACKS_PER_ENTRY - 1) / SUB_TRACKS_PER_ENTRY;
    const usize constantOffset = AlignUp(typesOffset + entriesPerKind * kinds * sizeof(uint32), REGION_ALIGNMENT);
    if (field(TransformField::SegmentHeadersOffset) != headersOffset ||
        field(TransformField::SubTrackTypesOffset) != typesOffset ||
        field(TransformField::ConstantDataOffset) != constantOffset)
    {
        return false;
    }
    SubTrackCounts rotations{};
    SubTrackCounts translations{};
    SubTrackCounts scales{};
    const usize typesAbsolute = TRANSFORM_HEADER_OFFSET + typesOffset;
    const usize kindBytes = entriesPerKind * sizeof(uint32);
    if (TryCountSubTracks(reader, typesAbsolute, inoutLayout.TrackCount, rotations) == false ||
        TryCountSubTracks(reader, typesAbsolute + kindBytes, inoutLayout.TrackCount, translations) == false ||
        (hasScale == true &&
         TryCountSubTracks(reader, typesAbsolute + 2 * kindBytes, inoutLayout.TrackCount, scales) == false))
    {
        return false;
    }
    const uint32 paddedRotations =
        (rotations.Animated + ROTATION_GROUP_SIZE - 1) / ROTATION_GROUP_SIZE * ROTATION_GROUP_SIZE;
    if (field(TransformField::ConstantRotations) != rotations.Constant ||
        field(TransformField::ConstantTranslations) != translations.Constant ||
        field(TransformField::ConstantScales) != scales.Constant ||
        field(TransformField::AnimatedRotations) != rotations.Animated ||
        field(TransformField::AnimatedTranslations) != translations.Animated ||
        field(TransformField::AnimatedScales) != scales.Animated ||
        field(TransformField::AnimatedVariableSubTracks) != paddedRotations + translations.Animated + scales.Animated)
    {
        return false;
    }
    const usize constantBytes =
        CONSTANT_SAMPLE_BYTES * (static_cast<usize>(rotations.Constant) + translations.Constant + scales.Constant);
    const usize rangeOffset = AlignUp(constantOffset + constantBytes, REGION_ALIGNMENT);
    if (field(TransformField::ClipRangeDataOffset) != rangeOffset)
    {
        return false;
    }
    const usize rangeBytes =
        CLIP_RANGE_ENTRY_BYTES * (static_cast<usize>(rotations.Animated) + translations.Animated + scales.Animated);
    inoutLayout.SegmentCount = segmentCount;
    inoutLayout.VariableSubTracks = field(TransformField::AnimatedVariableSubTracks);
    inoutLayout.AnimatedRotations = rotations.Animated;
    inoutLayout.AnimatedTranslations = translations.Animated;
    inoutLayout.AnimatedScales = scales.Animated;
    inoutLayout.SegmentIndicesOffset = TRANSFORM_HEADER_OFFSET + indicesOffset;
    inoutLayout.SegmentHeadersOffset = TRANSFORM_HEADER_OFFSET + headersOffset;
    inoutLayout.SegmentDataOffset = TRANSFORM_HEADER_OFFSET + rangeOffset + rangeBytes;
    return inoutLayout.SegmentDataOffset <= reader.GetSize();
}

/// Validate one segment header and its data; outEnd receives the absolute end of its data.
bool TryValidateSegment(
    const PayloadReader& reader,
    const TransformLayout& layout,
    uint32 segment, // NOLINT(bugprone-easily-swappable-parameters): index, sample count, byte offset
    uint32 segmentSamples,
    usize dataOffset,
    usize& outEnd) noexcept
{
    uint32 header[SEGMENT_HEADER_FIELD_COUNT] = {};
    const usize headerOffset = layout.SegmentHeadersOffset + segment * sizeof(acl_impl::segment_header);
    for (usize index = 0; index < SEGMENT_HEADER_FIELD_COUNT; ++index)
    {
        if (reader.TryReadUint32(headerOffset + index * sizeof(uint32), header[index]) == false)
        {
            return false;
        }
    }
    constexpr usize POSE_BITS = 0;
    constexpr usize ROTATION_BITS = 1;
    constexpr usize TRANSLATION_BITS = 2;
    constexpr usize DATA_OFFSET = 3;
    if (TRANSFORM_HEADER_OFFSET + static_cast<usize>(header[DATA_OFFSET]) != dataOffset)
    {
        return false;
    }
    // Rotation format bytes come first, padded with zero bytes to a group of four.
    const uint32 paddedRotations = layout.VariableSubTracks - layout.AnimatedTranslations - layout.AnimatedScales;
    for (uint32 pad = layout.AnimatedRotations; pad < paddedRotations; ++pad)
    {
        uint8 formatByte = 1;
        if (reader.TryReadUint8(dataOffset + pad, formatByte) == false || formatByte != 0)
        {
            return false;
        }
    }
    uint64 rotationBits = 0;
    uint64 translationBits = 0;
    uint64 scaleBits = 0;
    if (TrySumFormatBits(reader, dataOffset, layout.AnimatedRotations, rotationBits) == false ||
        TrySumFormatBits(reader, dataOffset + paddedRotations, layout.AnimatedTranslations, translationBits) == false ||
        TrySumFormatBits(reader,
                         dataOffset + paddedRotations + layout.AnimatedTranslations,
                         layout.AnimatedScales,
                         scaleBits) == false)
    {
        return false;
    }
    const uint64 poseBits = rotationBits + translationBits + scaleBits;
    if (header[ROTATION_BITS] != rotationBits || header[TRANSLATION_BITS] != translationBits ||
        header[POSE_BITS] != poseBits)
    {
        return false;
    }
    const usize rangeOffset = AlignUp(dataOffset + layout.VariableSubTracks, SEGMENT_RANGE_ALIGNMENT);
    const usize rangeBytes = layout.SegmentCount > 1 ? SEGMENT_RANGE_ENTRY_BYTES * layout.VariableSubTracks : 0;
    const usize animatedOffset = AlignUp(rangeOffset + rangeBytes, REGION_ALIGNMENT);
    // poseBits is at most 3 * 32 bits per sub-track and the sample count at most 2^32, so this fits uint64.
    const uint64 animatedBytes = (poseBits * segmentSamples + 7) / 8;
    if (animatedBytes > reader.GetSize() || animatedOffset > reader.GetSize() - animatedBytes)
    {
        return false;
    }
    outEnd = animatedOffset + static_cast<usize>(animatedBytes);
    return true;
}

bool TryValidateSegments(const PayloadReader& reader, const TransformLayout& layout, usize& outEnd) noexcept
{
    if (layout.SegmentCount > 1 &&
        TryValidateSegmentStarts(reader, layout.SegmentIndicesOffset, layout.SegmentCount, layout.SampleCount) == false)
    {
        return false;
    }
    usize dataOffset = layout.SegmentDataOffset;
    for (uint32 segment = 0; segment < layout.SegmentCount; ++segment)
    {
        uint32 start = 0;
        uint32 next = layout.SampleCount;
        if (layout.SegmentCount > 1 &&
            (reader.TryReadUint32(layout.SegmentIndicesOffset + segment * sizeof(uint32), start) == false ||
             (segment + 1 < layout.SegmentCount &&
              reader.TryReadUint32(layout.SegmentIndicesOffset + (segment + 1) * sizeof(uint32), next) == false)))
        {
            return false;
        }
        usize end = 0;
        if (TryValidateSegment(reader, layout, segment, next - start, dataOffset, end) == false)
        {
            return false;
        }
        dataOffset = end;
    }
    outEnd = dataOffset;
    return true;
}

bool TryValidateTracksHeader(const PayloadReader& reader,
                             const AclPayloadExpectation& expected,
                             bool& outHasScale) noexcept
{
    uint32 tag = 0;
    uint16 version = 0;
    uint8 algorithm = 0;
    uint8 trackType = 0;
    uint32 trackCount = 0;
    uint32 sampleCount = 0;
    uint32 sampleRateBits = 0;
    uint32 misc = 0;
    const usize base = TRACKS_HEADER_OFFSET;
    if (reader.TryReadUint32(base + offsetof(acl_impl::tracks_header, tag), tag) == false ||
        reader.TryReadUint16(base + offsetof(acl_impl::tracks_header, version), version) == false ||
        reader.TryReadUint8(base + offsetof(acl_impl::tracks_header, algorithm_type), algorithm) == false ||
        reader.TryReadUint8(base + offsetof(acl_impl::tracks_header, track_type), trackType) == false ||
        reader.TryReadUint32(base + offsetof(acl_impl::tracks_header, num_tracks), trackCount) == false ||
        reader.TryReadUint32(base + offsetof(acl_impl::tracks_header, num_samples), sampleCount) == false ||
        reader.TryReadUint32(base + offsetof(acl_impl::tracks_header, sample_rate), sampleRateBits) == false ||
        reader.TryReadUint32(base + offsetof(acl_impl::tracks_header, misc_packed), misc) == false)
    {
        return false;
    }
    const uint32 optionalBits = MISC_HAS_SCALE | MISC_TRIVIAL_DEFAULTS;
    if (tag != static_cast<uint32>(acl::buffer_tag32::compressed_tracks) ||
        version != static_cast<uint16>(acl::compressed_tracks_version16::v02_01_00) ||
        algorithm != static_cast<uint8>(acl::algorithm_type8::uniformly_sampled) ||
        trackType != static_cast<uint8>(acl::track_type8::qvvf) || trackCount != expected.TrackCount ||
        sampleCount != expected.SampleCount || sampleRateBits != std::bit_cast<uint32>(expected.SampleRateHertz) ||
        (misc & ~optionalBits) != MISC_REQUIRED_BITS)
    {
        return false;
    }
    outHasScale = (misc & MISC_HAS_SCALE) != 0;
    return true;
}
} // namespace

bool IsAclPayloadValid(foundation::BorrowedView<const uint8> payload, const AclPayloadExpectation& expected) noexcept
{
    if (payload.GetDataOrNull() == nullptr || payload.GetSize() < FIXED_HEADERS_BYTES || expected.TrackCount == 0 ||
        expected.SampleCount == 0)
    {
        return false;
    }
    const PayloadReader reader(payload);
    uint32 declaredSize = 0;
    uint32 declaredHash = 0;
    if (reader.TryReadUint32(0, declaredSize) == false || reader.TryReadUint32(sizeof(uint32), declaredHash) == false ||
        declaredSize != payload.GetSize())
    {
        return false;
    }
    // The hash covers everything after the raw buffer header, over the extent the caller owns.
    if (acl::hash32(reader.GetData() + TRACKS_HEADER_OFFSET, payload.GetSize() - TRACKS_HEADER_OFFSET) != declaredHash)
    {
        return false;
    }
    bool hasScale = false;
    if (TryValidateTracksHeader(reader, expected, hasScale) == false)
    {
        return false;
    }
    TransformLayout layout{};
    layout.TrackCount = expected.TrackCount;
    layout.SampleCount = expected.SampleCount;
    usize end = 0;
    if (TryValidateTransformHeader(reader, hasScale, layout) == false ||
        TryValidateSegments(reader, layout, end) == false)
    {
        return false;
    }
    return end <= payload.GetSize() && payload.GetSize() - end == TRAILING_LOAD_PADDING;
}
} // namespace ludus::animation::detail
