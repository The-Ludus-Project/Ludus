#include <ludus/runtime/sequence_capture/runner.hpp>

#include <ludus/content/limits.h>
#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include "png_encoder.h"

#include <bit>
#include <span>

namespace ludus::runtime::sequence_capture
{
namespace
{
namespace camera = gameplay::camera;
namespace parsing = foundation::parsing;
namespace sequencer = gameplay::sequencer;
using foundation::uint32;
using foundation::uint64;
namespace format = content::render_graph_format;
using foundation::uint8;
using foundation::usize;

/// Manifest bytes outside the frame records: provenance texts (at most twice
/// content::MAX_MESSAGE_BYTES each once escaped, since control characters are rejected)
/// and the fixed members.
constexpr usize MANIFEST_BASE_BYTES = usize{8} * 1024;
/// Upper bound of one frame record: integers, twenty-two shortest round-trip numbers,
/// object and image digests, both file names and graph sampling metadata.
constexpr usize MANIFEST_FRAME_BYTES = 1792;
static_assert(MANIFEST_FRAME_BYTES * MAX_SEQUENCE_CAPTURE_FRAMES + MANIFEST_BASE_BYTES <= content::MAX_SAVE_BYTES);
/// Digits of the zero-padded ordinal in an image name, `frame-000042.png`.
constexpr usize IMAGE_ORDINAL_DIGITS = 6;
constexpr std::string_view IMAGE_PREFIX = "frame-";
constexpr std::string_view IMAGE_SUFFIX = ".png";
constexpr std::string_view LINEAR_SUFFIX = ".lurgcap";
constexpr usize MAX_UINT64_DIGITS = 20;
/// Reserve the longer of the two suffixes and space for a terminator.
constexpr usize MAX_IMAGE_NAME_BYTES = IMAGE_PREFIX.size() + MAX_UINT64_DIGITS + LINEAR_SUFFIX.size() + 1;
constexpr uint64 DECIMAL_BASE = 10;
constexpr uint8 FIRST_PRINTABLE = 0x20;
constexpr uint8 DELETE_CHARACTER = 0x7F;
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr uint8 NIBBLE_BITS = 4;
constexpr uint8 NIBBLE_MASK = 0x0F;
/// HasTransform, HasVisibility and IsVisible, hashed as one byte each.
constexpr usize OVERRIDE_FLAG_COUNT = 3;
constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

using ImageName = foundation::StaticArray<char, MAX_IMAGE_NAME_BYTES>;

/// Write `frame-` + the ordinal, zero-padded to IMAGE_ORDINAL_DIGITS, + `.png`.
std::string_view FormatImageName(uint64 ordinal, ImageName& outName, std::string_view suffix = IMAGE_SUFFIX) noexcept
{
    foundation::StaticArray<char, MAX_UINT64_DIGITS> digits{};
    usize count = 0;
    uint64 value = ordinal;
    do
    {
        digits[count] = static_cast<char>('0' + value % DECIMAL_BASE);
        value /= DECIMAL_BASE;
        ++count;
    } while (value != 0);
    usize length = 0;
    for (const char character : IMAGE_PREFIX)
    {
        outName[length] = character;
        ++length;
    }
    for (usize padding = count; padding < IMAGE_ORDINAL_DIGITS; ++padding)
    {
        outName[length] = '0';
        ++length;
    }
    while (count > 0)
    {
        --count;
        outName[length] = digits[count];
        ++length;
    }
    for (const char character : suffix)
    {
        outName[length] = character;
        ++length;
    }
    return {outName.GetData(), length};
}

bool HasOnlyPrintableText(std::string_view text) noexcept
{
    for (const char character : text)
    {
        const uint8 code = static_cast<uint8>(character);
        if (code < FIRST_PRINTABLE || code == DELETE_CHARACTER)
        {
            return false;
        }
    }
    return true;
}

bool TryCopyText(std::string_view text, content::MessageText& outText) noexcept
{
    return HasOnlyPrintableText(text) == true && outText.Set(text) == true;
}

std::string_view GetRunStateName(SequenceCaptureRunState state) noexcept
{
    switch (state)
    {
        case SequenceCaptureRunState::Idle:
            return "idle";
        case SequenceCaptureRunState::Running:
            return "running";
        case SequenceCaptureRunState::Complete:
            return "complete";
        case SequenceCaptureRunState::Cancelled:
            return "cancelled";
        case SequenceCaptureRunState::Failed:
            return "failed";
    }
    return "unknown";
}

std::string_view GetProjectionName(camera::CameraProjection projection) noexcept
{
    switch (projection)
    {
        case camera::CameraProjection::PerspectiveFinite:
            return "perspective-finite";
        case camera::CameraProjection::PerspectiveInfinite:
            return "perspective-infinite";
        case camera::CameraProjection::OrthographicFinite:
            return "orthographic-finite";
    }
    return "unknown";
}

void WriteDigest(parsing::JsonWriter& inoutWriter, const content::Digest& digest) noexcept
{
    foundation::StaticArray<char, sizeof(digest.Data) * HEX_DIGITS_PER_BYTE> text{};
    for (usize index = 0; index < sizeof(digest.Data); ++index)
    {
        text[index * HEX_DIGITS_PER_BYTE] = HEX_DIGITS[digest.Data[index] >> NIBBLE_BITS];
        text[index * HEX_DIGITS_PER_BYTE + 1] = HEX_DIGITS[digest.Data[index] & NIBBLE_MASK];
    }
    inoutWriter.String({text.GetData(), text.GetSize()});
}

/// Write the resolved optics of a camera with physical settings, with their units in the member names.
void WriteOptics(parsing::JsonWriter& inoutWriter, const camera::CameraOptics& optics) noexcept
{
    const auto writeNumber = [&inoutWriter](std::string_view member, foundation::float32 value) noexcept {
        inoutWriter.Raw(member);
        inoutWriter.Number(static_cast<foundation::float64>(value));
    };
    writeNumber(",\"optics\":{\"aperture_diameter\":", optics.ApertureDiameter);
    inoutWriter.Raw(",\"focus_distance\":");
    if (optics.IsFocusedAtInfinity == true)
    {
        inoutWriter.String("infinity");
    }
    else
    {
        inoutWriter.Number(static_cast<foundation::float64>(optics.FocusDistance));
    }
    inoutWriter.Raw(",\"blade_count\":");
    inoutWriter.Integer(optics.ApertureBladeCount);
    writeNumber(",\"blade_rotation_radians\":", optics.ApertureBladeRotation);
    writeNumber(",\"shutter_seconds\":", optics.ShutterSeconds);
    writeNumber(",\"shutter_offset_seconds\":", optics.ShutterOffsetSeconds);
    inoutWriter.Raw(",\"exposure_source\":");
    inoutWriter.String(optics.ExposureSource == camera::CameraExposureSource::Camera ? "camera" : "view");
    writeNumber(",\"ev100\":", optics.ExposureValue100);
    writeNumber(",\"white_point\":[", optics.WhitePoint.X);
    writeNumber(",", optics.WhitePoint.Y);
    writeNumber("],\"focal_length_mm\":", optics.FocalLengthMillimetres);
    writeNumber(",\"gate_mm\":[", optics.GateWidthMillimetres);
    writeNumber(",", optics.GateHeightMillimetres);
    inoutWriter.Raw("]}");
}

// The renderer encodes even stopped or failed readbacks for diagnosis. Admit only complete
// frames from the requested sampling revision and check every pixel, not just the minimum.
bool IsCompleteGraphImage(const SequenceFrameImage& image, const SequenceCaptureFrame& frame) noexcept
{
    const foundation::BorrowedView<const uint8> bytes = image.Linear;
    const usize pixels = static_cast<usize>(image.Width) * image.Height;
    uint32 target = 0;
    if (bytes.IsValid() == false || bytes.GetSize() > content::MAX_SAVE_BYTES ||
        bytes.GetSize() != format::CAPTURE_HEADER_BYTES + pixels * format::CAPTURE_PIXEL_BYTES ||
        foundation::TryAdd(frame.Samples, image.Warmup, target) == false)
    {
        return false;
    }
    for (usize index = 0; index < format::CAPTURE_MAGIC_BYTES; ++index)
    {
        if (bytes[index] != static_cast<uint8>(format::CAPTURE_MAGIC[index]))
        {
            return false;
        }
    }
    const auto readWord = [bytes](usize offset) noexcept {
        uint32 value = 0;
        (void)foundation::TryReadLittleEndian({bytes.GetDataOrNull() + offset, sizeof(value)}, value);
        return value;
    };
    uint64 revision = 0;
    (void)foundation::TryReadLittleEndian(
        {bytes.GetDataOrNull() + format::CAPTURE_SCENE_REVISION_OFFSET, sizeof(revision)},
        revision);
    constexpr uint32 INCOMPLETE =
        static_cast<uint32>(format::CaptureFlag::Partial) | static_cast<uint32>(format::CaptureFlag::Failed);
    if (revision != frame.SamplingRevision || readWord(format::CAPTURE_VERSION_OFFSET) != format::CAPTURE_VERSION ||
        readWord(format::CAPTURE_HEADER_SIZE_OFFSET) != format::CAPTURE_HEADER_BYTES ||
        readWord(format::CAPTURE_PIXEL_SIZE_OFFSET) != format::CAPTURE_PIXEL_BYTES ||
        (readWord(format::CAPTURE_FLAGS_OFFSET) & INCOMPLETE) != 0 ||
        readWord(format::CAPTURE_WIDTH_OFFSET) != image.Width ||
        readWord(format::CAPTURE_HEIGHT_OFFSET) != image.Height ||
        readWord(format::CAPTURE_TARGET_SAMPLES_OFFSET) != target ||
        readWord(format::CAPTURE_SUBMITTED_SAMPLES_OFFSET) != target ||
        readWord(format::CAPTURE_FAILED_PIXELS_OFFSET) != 0)
    {
        return false;
    }
    for (usize offset = format::CAPTURE_HEADER_BYTES; offset < bytes.GetSize(); offset += format::CAPTURE_PIXEL_BYTES)
    {
        constexpr usize COUNT_OFFSET = format::CAPTURE_PIXEL_BYTES - sizeof(uint32);
        if (readWord(offset + COUNT_OFFSET) != target)
        {
            return false;
        }
        for (usize channel = 0; channel < COUNT_OFFSET; channel += sizeof(uint32))
        {
            if (foundation::math::IsFinite(std::bit_cast<foundation::float32>(readWord(offset + channel))) == false)
            {
                return false;
            }
        }
    }
    return true;
}

void WriteFrame(parsing::JsonWriter& inoutWriter,
                const SequenceCaptureRunner::FrameRecord& record,
                usize overrideCount) noexcept
{
    const SequenceCaptureFrame& frame = record.Frame;
    const camera::CameraSample& sample = frame.Camera;
    inoutWriter.Raw("{\"ordinal\":");
    inoutWriter.Integer(frame.Ordinal);
    inoutWriter.Raw(",\"time\":{\"tick\":");
    inoutWriter.Integer(frame.Time.Tick);
    inoutWriter.Raw(",\"numerator\":");
    inoutWriter.Integer(frame.Time.Numerator);
    inoutWriter.Raw(",\"denominator\":");
    inoutWriter.Integer(frame.Time.Denominator);
    inoutWriter.Raw("},\"camera\":{\"binding\":");
    inoutWriter.Integer(frame.CameraBindingId);
    inoutWriter.Raw(",\"interval\":");
    inoutWriter.Integer(frame.CameraIntervalIndex);
    inoutWriter.Raw(",\"position\":[");
    inoutWriter.Number(sample.Pose.Position.X);
    inoutWriter.Raw(",");
    inoutWriter.Number(sample.Pose.Position.Y);
    inoutWriter.Raw(",");
    inoutWriter.Number(sample.Pose.Position.Z);
    inoutWriter.Raw("],\"orientation\":[");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Pose.Orientation.X));
    inoutWriter.Raw(",");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Pose.Orientation.Y));
    inoutWriter.Raw(",");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Pose.Orientation.Z));
    inoutWriter.Raw(",");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Pose.Orientation.W));
    inoutWriter.Raw("],\"lens\":{\"projection\":");
    inoutWriter.String(GetProjectionName(sample.Lens.Projection));
    inoutWriter.Raw(",\"vertical_fov_radians\":");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Lens.VerticalFov));
    inoutWriter.Raw(",\"vertical_span\":");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Lens.VerticalSpan));
    inoutWriter.Raw(",\"minimum_visible_width\":");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Lens.MinimumVisibleWidth));
    inoutWriter.Raw(",\"near\":");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Lens.NearPlane));
    inoutWriter.Raw(",\"far\":");
    inoutWriter.Number(static_cast<foundation::float64>(sample.Lens.FarPlane));
    inoutWriter.Raw("}");
    if (sample.Optics != camera::CameraOptics{})
    {
        WriteOptics(inoutWriter, sample.Optics);
    }
    inoutWriter.Raw("},\"objects\":{\"count\":");
    inoutWriter.Integer(overrideCount);
    inoutWriter.Raw(",\"sha256\":");
    WriteDigest(inoutWriter, record.OverridesDigest);
    inoutWriter.Raw("},\"file\":");
    ImageName name{};
    inoutWriter.String(FormatImageName(frame.Ordinal, name));
    inoutWriter.Raw(",\"sha256\":");
    WriteDigest(inoutWriter, record.FileDigest);
    if (record.Invocations != 0)
    {
        inoutWriter.Raw(",\"linear\":");
        inoutWriter.String(FormatImageName(frame.Ordinal, name, LINEAR_SUFFIX));
        inoutWriter.Raw(",\"linear_sha256\":");
        WriteDigest(inoutWriter, record.LinearDigest);
        inoutWriter.Raw(",\"sampling_revision\":");
        inoutWriter.Integer(frame.SamplingRevision);
        inoutWriter.Raw(",\"invocations\":");
        inoutWriter.Integer(record.Invocations);
    }
    inoutWriter.Raw("}");
}

void AddFloat(content::Hasher& inoutHasher, foundation::float32 value) noexcept
{
    foundation::StaticArray<uint8, sizeof(foundation::uint32)> bytes{};
    (void)foundation::TryWriteLittleEndian(std::bit_cast<foundation::uint32>(value),
                                           {bytes.GetData(), bytes.GetSize()});
    (void)inoutHasher.Add({bytes.GetData(), bytes.GetSize()});
}

void AddVector(content::Hasher& inoutHasher, foundation::math::Vector3 value) noexcept
{
    AddFloat(inoutHasher, value.X);
    AddFloat(inoutHasher, value.Y);
    AddFloat(inoutHasher, value.Z);
}

SequenceCaptureStatus ToOutputStatus(content::Status status) noexcept
{
    return status == content::Status::Conflict ? SequenceCaptureStatus::OutputExists
                                               : SequenceCaptureStatus::OutputFailed;
}
} // namespace

content::Digest
HashSequenceOverrides(foundation::BorrowedView<const sequencer::SequenceTargetOverride> overrides) noexcept
{
    content::Hasher hasher;
    for (const sequencer::SequenceTargetOverride& target : overrides)
    {
        foundation::StaticArray<uint8, sizeof(uint64)> index{};
        (void)foundation::TryWriteLittleEndian(static_cast<uint64>(target.TargetIndex),
                                               {index.GetData(), index.GetSize()});
        (void)hasher.Add({index.GetData(), index.GetSize()});
        const foundation::StaticArray<uint8, OVERRIDE_FLAG_COUNT> flags{
            static_cast<uint8>(target.HasTransform),
            static_cast<uint8>(target.HasVisibility),
            static_cast<uint8>(target.IsVisible),
        };
        (void)hasher.Add({flags.GetData(), flags.GetSize()});
        for (const foundation::math::Vector3 column : target.LocalToWorld.Columns)
        {
            AddVector(hasher, column);
        }
        AddVector(hasher, target.LocalToWorld.Translation);
    }
    return hasher.Finish();
}

std::string_view GetSequenceCaptureStatusName(SequenceCaptureStatus status) noexcept
{
    switch (status)
    {
        case SequenceCaptureStatus::Success:
            return "success";
        case SequenceCaptureStatus::Pending:
            return "pending";
        case SequenceCaptureStatus::InvalidArgument:
            return "invalid-argument";
        case SequenceCaptureStatus::InvalidSequence:
            return "invalid-sequence";
        case SequenceCaptureStatus::UnsupportedAnimation:
            return "unsupported-animation";
        case SequenceCaptureStatus::OutOfRange:
            return "out-of-range";
        case SequenceCaptureStatus::LimitExceeded:
            return "limit-exceeded";
        case SequenceCaptureStatus::OutOfMemory:
            return "out-of-memory";
        case SequenceCaptureStatus::InvalidState:
            return "invalid-state";
        case SequenceCaptureStatus::RenderFailed:
            return "render-failed";
        case SequenceCaptureStatus::ReadbackFailed:
            return "readback-failed";
        case SequenceCaptureStatus::OutputFailed:
            return "output-failed";
        case SequenceCaptureStatus::OutputExists:
            return "output-exists";
        case SequenceCaptureStatus::Cancelled:
            return "cancelled";
    }
    return "unknown";
}

SequenceCaptureStatus SequenceCaptureRunner::Start(const SequenceCapturePlan& plan,
                                                   const SequenceCaptureRunDescription& description,
                                                   std::string_view outputDirectory) noexcept
{
    if (mState == SequenceCaptureRunState::Running)
    {
        return SequenceCaptureStatus::InvalidState;
    }
    if (plan.IsPrepared() == false || outputDirectory.empty() == true)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    SequenceCaptureRunner candidate;
    if (candidate.mDirectory.Set(outputDirectory) == false ||
        TryCopyText(description.Sequence, candidate.mSequence) == false ||
        TryCopyText(description.SequenceDigest, candidate.mSequenceDigest) == false ||
        TryCopyText(description.World, candidate.mWorld) == false ||
        TryCopyText(description.Backend, candidate.mBackend) == false ||
        TryCopyText(description.Adapter, candidate.mAdapter) == false ||
        TryCopyText(description.RendererProfile, candidate.mRendererProfile) == false)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    if ((description.Samples != 0 && description.Seed == 0) || description.Proof.IsValid() == false ||
        description.Proof.GetSize() > plan.GetFrameCount())
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    uint64 lower = plan.GetFirstOrdinal();
    for (const uint64 ordinal : description.Proof)
    {
        if (ordinal < lower || ordinal >= plan.GetEndOrdinal())
        {
            return SequenceCaptureStatus::OutOfRange;
        }
        if (candidate.mProof.TryAdd(ordinal) == false)
        {
            return SequenceCaptureStatus::OutOfMemory;
        }
        lower = ordinal + 1;
    }
    candidate.mSamples = description.Samples;
    candidate.mSeed = description.Seed;
    const uint64 frameCount = candidate.mProof.GetSize() == 0 ? plan.GetFrameCount() : candidate.mProof.GetSize();
    if (description.Samples != 0 &&
        static_cast<uint64>(plan.GetWidth()) * plan.GetHeight() * format::CAPTURE_PIXEL_BYTES +
                format::CAPTURE_HEADER_BYTES >
            content::MAX_SAVE_BYTES)
    {
        return SequenceCaptureStatus::LimitExceeded;
    }
    usize manifestBytes = 0;
    usize imageBytes = 0;
    if (foundation::TryMultiply(static_cast<usize>(frameCount), MANIFEST_FRAME_BYTES, manifestBytes) == false ||
        foundation::TryAdd(manifestBytes, MANIFEST_BASE_BYTES, manifestBytes) == false ||
        manifestBytes > content::MAX_SAVE_BYTES ||
        TryGetSequenceCaptureImageBytes(plan.GetWidth(), plan.GetHeight(), imageBytes) !=
            SequenceCaptureStatus::Success)
    {
        return SequenceCaptureStatus::LimitExceeded;
    }
    if (candidate.mRecords.TryEnsureCapacity(static_cast<usize>(frameCount)) == false ||
        candidate.mManifest.TryEnsureCapacity(manifestBytes) == false ||
        candidate.mImage.TryResize(imageBytes) == false ||
        candidate.mOverrides.TryResize(plan.GetScene().GetOverrideCount()) == false)
    {
        return SequenceCaptureStatus::OutOfMemory;
    }
    candidate.mPlanOrNull = &plan;
    candidate.mNextOrdinal = candidate.mProof.GetSize() == 0 ? plan.GetFirstOrdinal() : candidate.mProof[0];
    candidate.mState = SequenceCaptureRunState::Running;
    const SequenceCaptureStatus published = candidate.publishManifest();
    if (published != SequenceCaptureStatus::Success)
    {
        return published;
    }
    mPlanOrNull = candidate.mPlanOrNull;
    mDirectory = candidate.mDirectory;
    mSequence = candidate.mSequence;
    mSequenceDigest = candidate.mSequenceDigest;
    mWorld = candidate.mWorld;
    mBackend = candidate.mBackend;
    mAdapter = candidate.mAdapter;
    mRendererProfile = candidate.mRendererProfile;
    mSeed = candidate.mSeed;
    mSamples = candidate.mSamples;
    mProof = foundation::Move(candidate.mProof);
    mRecords = foundation::Move(candidate.mRecords);
    mManifest = foundation::Move(candidate.mManifest);
    mImage = foundation::Move(candidate.mImage);
    mOverrides = foundation::Move(candidate.mOverrides);
    mOverridesDigest = {};
    mManifestDigest = candidate.mManifestDigest;
    mHasManifest = true;
    mFrame = {};
    mFailure = {};
    mNextOrdinal = candidate.mNextOrdinal;
    mState = SequenceCaptureRunState::Running;
    mStep = Step::Evaluating;
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus SequenceCaptureRunner::Service(SequenceFrameRenderer& inoutRenderer) noexcept
{
    switch (mState)
    {
        case SequenceCaptureRunState::Idle:
            return SequenceCaptureStatus::InvalidState;
        case SequenceCaptureRunState::Complete:
            return SequenceCaptureStatus::Success;
        case SequenceCaptureRunState::Cancelled:
            return SequenceCaptureStatus::Cancelled;
        case SequenceCaptureRunState::Failed:
            return mFailure.Status;
        case SequenceCaptureRunState::Running:
            break;
    }
    if (mStep == Step::Evaluating)
    {
        if (mNextOrdinal == mPlanOrNull->GetEndOrdinal())
        {
            mState = SequenceCaptureRunState::Complete;
            const SequenceCaptureStatus published = publishManifest();
            if (published != SequenceCaptureStatus::Success)
            {
                return fail(published, false, inoutRenderer);
            }
            return SequenceCaptureStatus::Success;
        }
        SequenceCaptureStatus sampled = TryGetSequenceCaptureFrame(*mPlanOrNull, mNextOrdinal, mFrame);
        if (mSamples != 0)
        {
            mFrame.Samples = mSamples;
            // Rotate the nonzero revision space. The same ordinal has the same identity
            // even when earlier frames were omitted, retried or delayed.
            const uint64 seed = mSeed;
            const uint64 remaining = ~uint64{0} - seed;
            mFrame.SamplingRevision = mNextOrdinal <= remaining ? seed + mNextOrdinal : mNextOrdinal - remaining;
        }
        if (sampled == SequenceCaptureStatus::Success)
        {
            sampled = TryExtractSequenceCaptureOverrides(*mPlanOrNull,
                                                         mNextOrdinal,
                                                         {mOverrides.GetData(), mOverrides.GetSize()});
        }
        if (sampled != SequenceCaptureStatus::Success)
        {
            return fail(sampled, true, inoutRenderer);
        }
        const foundation::BorrowedView<const sequencer::SequenceTargetOverride> overrides{mOverrides.GetData(),
                                                                                          mOverrides.GetSize()};
        mOverridesDigest = HashSequenceOverrides(overrides);
        const SequenceCaptureStatus begun =
            inoutRenderer.Begin(mFrame, overrides, mPlanOrNull->GetWidth(), mPlanOrNull->GetHeight());
        if (begun != SequenceCaptureStatus::Success)
        {
            return fail(begun == SequenceCaptureStatus::Pending ? SequenceCaptureStatus::RenderFailed : begun,
                        true,
                        inoutRenderer);
        }
        mStep = Step::Rendering;
        return SequenceCaptureStatus::Pending;
    }
    SequenceFrameImage image;
    const SequenceCaptureStatus polled = inoutRenderer.Poll(image);
    if (polled == SequenceCaptureStatus::Pending)
    {
        return SequenceCaptureStatus::Pending;
    }
    if (polled != SequenceCaptureStatus::Success)
    {
        return fail(polled, true, inoutRenderer);
    }
    const SequenceCaptureStatus committed = commit(image);
    if (committed != SequenceCaptureStatus::Success)
    {
        return fail(committed, true, inoutRenderer);
    }
    // Sequence time advances only after the frame's manifest record is published.
    if (mProof.GetSize() == 0)
    {
        ++mNextOrdinal;
    }
    else
    {
        mNextOrdinal =
            mRecords.GetSize() == mProof.GetSize() ? mPlanOrNull->GetEndOrdinal() : mProof[mRecords.GetSize()];
    }
    mStep = Step::Evaluating;
    return SequenceCaptureStatus::Pending;
}

SequenceCaptureStatus SequenceCaptureRunner::Cancel(SequenceFrameRenderer& inoutRenderer) noexcept
{
    if (mState != SequenceCaptureRunState::Running)
    {
        return SequenceCaptureStatus::InvalidState;
    }
    inoutRenderer.Abandon();
    mState = SequenceCaptureRunState::Cancelled;
    mStep = Step::Evaluating;
    return publishManifest() == SequenceCaptureStatus::Success ? SequenceCaptureStatus::Cancelled
                                                               : SequenceCaptureStatus::OutputFailed;
}

SequenceCaptureStatus SequenceCaptureRunner::fail(SequenceCaptureStatus status,
                                                  bool hasOrdinal,
                                                  SequenceFrameRenderer& inoutRenderer) noexcept
{
    inoutRenderer.Abandon();
    mFailure =
    {
        .Status = status,
        .HasOrdinal = hasOrdinal,
        .Ordinal = hasOrdinal == true ? mNextOrdinal : 0,
    };
    mState = SequenceCaptureRunState::Failed;
    mStep = Step::Evaluating;
    // Best effort: the first failure stays the reported cause even if this manifest cannot be written.
    (void)publishManifest();
    return status;
}

SequenceCaptureStatus SequenceCaptureRunner::commit(const SequenceFrameImage& image) noexcept
{
    if (image.Width != mPlanOrNull->GetWidth() || image.Height != mPlanOrNull->GetHeight())
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    if (content::png::TryEncodePng(image.Pixels,
                                   image.RowPitch,
                                   image.Width,
                                   image.Height,
                                   {mImage.GetData(), mImage.GetSize()}) == false)
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    const std::span<const uint8> bytes{mImage.GetData(), mImage.GetSize()};
    ImageName name{};
    content::Digest linearDigest{};
    if (mSamples != 0)
    {
        if (IsCompleteGraphImage(image, mFrame) == false)
        {
            return SequenceCaptureStatus::ReadbackFailed;
        }
        const std::span<const uint8> linear{image.Linear.GetDataOrNull(), image.Linear.GetSize()};
        const content::Status written =
            content::SaveFile(mDirectory.View(), FormatImageName(mFrame.Ordinal, name, LINEAR_SUFFIX), linear, nullptr);
        if (written != content::Status::Ok)
        {
            return ToOutputStatus(written);
        }
        linearDigest = content::Hash(linear);
    }
    else if (image.Linear.GetSize() != 0 || image.Warmup != 0)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    // A null expected digest requires absence: an existing image is never replaced.
    const content::Status saved =
        content::SaveFile(mDirectory.View(), FormatImageName(mFrame.Ordinal, name), bytes, nullptr);
    if (saved != content::Status::Ok)
    {
        return ToOutputStatus(saved);
    }
    // Capacity for every requested frame was reserved at Start, so this cannot allocate.
    if (mRecords.TryAdd(
    {
        .Frame = mFrame,
        .OverridesDigest = mOverridesDigest,
        .FileDigest = content::Hash(bytes),
        .LinearDigest = linearDigest,
        .Invocations = mSamples + image.Warmup,
    }) == false)
    {
        return SequenceCaptureStatus::OutOfMemory;
    }
    const SequenceCaptureStatus published = publishManifest();
    if (published != SequenceCaptureStatus::Success)
    {
        // The image is on disk but uncommitted; the manifest never lists it.
        mRecords.RemoveLast();
        return published;
    }
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus SequenceCaptureRunner::publishManifest() noexcept
{
    const SequenceCapturePlan& plan = *mPlanOrNull;
    const gameplay::sequencer::PreparedSequencePlan& sequence = plan.GetSequencePlan();
    if (mManifest.TryResize(mManifest.GetCapacity()) == false)
    {
        return SequenceCaptureStatus::OutOfMemory;
    }
    parsing::JsonWriter writer{{mManifest.GetData(), mManifest.GetSize()}};
    writer.Raw("{\"format\":");
    writer.String(SEQUENCE_CAPTURE_MANIFEST_FORMAT);
    writer.Raw(",\"version\":");
    writer.Integer(SEQUENCE_CAPTURE_MANIFEST_VERSION);
    writer.Raw(",\"state\":");
    writer.String(GetRunStateName(mState));
    writer.Raw(",\"sequence\":{\"id\":");
    writer.String(mSequence.View());
    writer.Raw(",\"sha256\":");
    writer.String(mSequenceDigest.View());
    writer.Raw("},\"world\":");
    writer.String(mWorld.View());
    writer.Raw(",\"renderer\":{\"backend\":");
    writer.String(mBackend.View());
    writer.Raw(",\"adapter\":");
    writer.String(mAdapter.View());
    writer.Raw(",\"profile\":");
    writer.String(mRendererProfile.View());
    if (mSamples != 0)
    {
        writer.Raw(",\"samples\":");
        writer.Integer(mSamples);
        writer.Raw(",\"seed\":");
        writer.Integer(mSeed);
    }
    if (mProof.GetSize() != 0)
    {
        writer.Raw(",\"proof\":[");
        for (usize index = 0; index < mProof.GetSize(); ++index)
        {
            if (index != 0)
            {
                writer.Raw(",");
            }
            writer.Integer(mProof[index]);
        }
        writer.Raw("]");
    }
    writer.Raw("},\"history\":\"independent-images\",\"display_encoding\":\"srgb-rgba8\"");
    writer.Raw(",\"ticks_per_second\":");
    writer.Integer(sequence.GetTicksPerSecond());
    writer.Raw(",\"playback\":{\"start\":");
    writer.Integer(sequence.GetPlaybackStartTick());
    writer.Raw(",\"end\":");
    writer.Integer(sequence.GetPlaybackEndTick());
    writer.Raw("},\"rate\":{\"numerator\":");
    writer.Integer(plan.GetRate().Numerator);
    writer.Raw(",\"denominator\":");
    writer.Integer(plan.GetRate().Denominator);
    writer.Raw("},\"range\":{\"first\":");
    writer.Integer(plan.GetFirstOrdinal());
    writer.Raw(",\"end\":");
    writer.Integer(plan.GetEndOrdinal());
    writer.Raw(",\"playback_frames\":");
    writer.Integer(plan.GetPlaybackFrameCount());
    writer.Raw("},\"extent\":{\"width\":");
    writer.Integer(plan.GetWidth());
    writer.Raw(",\"height\":");
    writer.Integer(plan.GetHeight());
    writer.Raw("},\"failure\":");
    if (mFailure.Status == SequenceCaptureStatus::Success)
    {
        writer.Raw("null");
    }
    else
    {
        writer.Raw("{\"status\":");
        writer.String(GetSequenceCaptureStatusName(mFailure.Status));
        writer.Raw(",\"ordinal\":");
        if (mFailure.HasOrdinal == true)
        {
            writer.Integer(mFailure.Ordinal);
        }
        else
        {
            writer.Raw("null");
        }
        writer.Raw("}");
    }
    writer.Raw(",\"frames\":[");
    for (usize index = 0; index < mRecords.GetSize(); ++index)
    {
        if (index != 0)
        {
            writer.Raw(",");
        }
        WriteFrame(writer, mRecords[index], mOverrides.GetSize());
    }
    writer.Raw("]}");
    std::span<const uint8> output;
    if (writer.Finish(output) != parsing::ParseStatus::Ok || mManifest.TryResize(output.size()) == false)
    {
        return SequenceCaptureStatus::LimitExceeded;
    }
    const std::span<const uint8> bytes{mManifest.GetData(), mManifest.GetSize()};
    // The first manifest requires absence; each replacement requires the revision this run wrote.
    const content::Status saved = content::SaveFile(mDirectory.View(),
                                                    SEQUENCE_CAPTURE_MANIFEST,
                                                    bytes,
                                                    mHasManifest == true ? &mManifestDigest : nullptr);
    if (saved != content::Status::Ok)
    {
        return ToOutputStatus(saved);
    }
    mManifestDigest = content::Hash(bytes);
    mHasManifest = true;
    return SequenceCaptureStatus::Success;
}
} // namespace ludus::runtime::sequence_capture
