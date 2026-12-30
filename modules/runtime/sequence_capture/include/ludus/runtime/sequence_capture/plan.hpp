#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/sequencer/binding.hpp>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>
#include <ludus/gameplay/sequencer/time.hpp>

/// @file
/// Ludus::RuntimeSequenceCapture preflight: admit a sequence for
/// independent raster or graph images and map each absolute output ordinal to its exact
/// rational action time, camera and object overrides. See docs/architecture/sequencer-cinematics.md,
/// "Capture execution".
///
/// Thanks to Charles Csuri, "Computer Animation", SIGGRAPH '75, pp. 95-96
/// (https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/animation-csuri.pdf#page=4):
/// ANIMA's explicit mapping from action time to film frame number informs the
/// ordinal-to-time contract here. Ludus derives every frame from its absolute
/// ordinal with exact rational arithmetic rather than accumulating frame deltas.
namespace ludus::runtime::sequence_capture
{
/// Largest number of images one run may request. Bounds the manifest, which is
/// rewritten whole on each commit, below content::MAX_SAVE_BYTES.
inline constexpr foundation::uint64 MAX_SEQUENCE_CAPTURE_FRAMES = 16384;
/// Largest admitted image width or height, in physical pixels. The encoded image
/// must also fit content::MAX_SAVE_BYTES, which the preflight checks.
inline constexpr foundation::uint32 MAX_SEQUENCE_CAPTURE_EXTENT = 8192;
/// Output frames per second when settings name no other rate.
inline constexpr foundation::uint32 DEFAULT_SEQUENCE_CAPTURE_FRAMES_PER_SECOND = 24;

/// Result of a sequence capture operation. Failures preserve caller outputs.
enum class SequenceCaptureStatus : foundation::uint8
{
    Success,              ///< The operation completed.
    Pending,              ///< Work continues; call again later.
    InvalidArgument,      ///< Settings, a view, an extent or a run description is invalid.
    InvalidSequence,      ///< The sequence fails validation or binding resolution; see the sequence diagnostic.
    UnsupportedAnimation, ///< The captured scene cannot apply an enabled object track; TrackId names it.
    OutOfRange,           ///< A frame range, ordinal, time or sampled camera is not representable or admitted.
    LimitExceeded,        ///< A frame count, image size or manifest exceeds its named limit.
    OutOfMemory,          ///< A fallible allocation failed.
    InvalidState,         ///< The call does not match the object's current state.
    RenderFailed,         ///< The renderer rejected or failed the frame's scene, view or draw.
    ReadbackFailed,       ///< The GPU image could not be read back into CPU memory.
    OutputFailed,         ///< Writing an image or the manifest failed; see the run's first failure.
    OutputExists,         ///< The destination already holds a run or an image of this run; nothing is overwritten.
    Cancelled,            ///< The run was cancelled; committed images remain.
};

/// Requested output: absolute ordinals, rate and image extent.
struct SequenceCaptureSettings final
{
    /// Positive rational output frames per second.
    gameplay::sequencer::SequenceFrameRate Rate{DEFAULT_SEQUENCE_CAPTURE_FRAMES_PER_SECOND, 1};
    /// First absolute output ordinal, counted from the playback start tick.
    foundation::uint64 FirstOrdinal = 0;
    /// Number of images; zero requests every ordinal from FirstOrdinal to the playback end.
    foundation::uint64 FrameCount = 0;
    /// Image width in physical pixels, in [1, MAX_SEQUENCE_CAPTURE_EXTENT].
    foundation::uint32 Width = 0;
    /// Image height in physical pixels, in [1, MAX_SEQUENCE_CAPTURE_EXTENT].
    foundation::uint32 Height = 0;
    /// Admission limits for the sequence definition and its prepared sampler.
    gameplay::sequencer::SequenceDefinitionLimits Limits{};
};

/// Where preflight failed.
struct SequenceCaptureDiagnostic final
{
    /// The failure, or Success.
    SequenceCaptureStatus Status = SequenceCaptureStatus::Success;
    /// Sequencer validation or resolution diagnostic when Status is InvalidSequence.
    gameplay::sequencer::SequenceDiagnostic Sequence{};
    /// The enabled track the scene cannot apply when Status is UnsupportedAnimation; otherwise zero.
    foundation::uint64 TrackId = 0;
    /// Whether Ordinal names the output frame whose time or camera failed.
    bool HasOrdinal = false;
    /// The failing absolute ordinal when HasOrdinal is true.
    foundation::uint64 Ordinal = 0;
};

/// The time and camera one output image samples, derived only from its absolute ordinal. Its object
/// overrides come from TryExtractSequenceCaptureOverrides at the same time.
struct SequenceCaptureFrame final
{
    /// Absolute output ordinal, counted from the playback start tick.
    foundation::uint64 Ordinal = 0;
    /// Exact action time: PlaybackStartTick + Ordinal * TicksPerSecond / Rate, in ticks.
    gameplay::sequencer::SequenceTime Time{};
    /// Selected SequenceCamera binding at Time.
    foundation::uint64 CameraBindingId = 0;
    /// Index of the camera-selection interval containing Time; a change between ordinals is a cut.
    foundation::usize CameraIntervalIndex = gameplay::sequencer::SEQUENCE_NO_INDEX;
    /// Sampled camera. PresentationSequence holds Ordinal and DiscontinuityRevision holds
    /// CameraIntervalIndex, so a renderer resets per-shot state across a cut.
    gameplay::camera::CameraSample Camera{};
    /// Nonzero independent image revision assigned by the runner for graph capture.
    foundation::uint64 SamplingRevision = 0;
    /// Requested post-warmup samples per pixel, zero for raster.
    foundation::uint32 Samples = 0;
};

/// An admitted capture: the prepared sequence and hierarchy, its frame range and extent.
/// Move-only; borrowed frames and runners must not outlive it. Immutable after preparation,
/// so const reads may run on several threads.
class SequenceCapturePlan final
{
public:
    /// Construct an unprepared plan without allocation.
    SequenceCapturePlan() noexcept = default;
    /// Release the owned plan; no runner or reader may remain.
    ~SequenceCapturePlan() noexcept = default;
    /// Transfer the prepared plan; other becomes unprepared.
    SequenceCapturePlan(SequenceCapturePlan&& other) noexcept;
    /// Release this plan and take other's; other becomes unprepared.
    SequenceCapturePlan& operator=(SequenceCapturePlan&& other) noexcept;
    /// Plans are not implicitly copied.
    SequenceCapturePlan(const SequenceCapturePlan&) = delete;
    /// Plans are not implicitly copied.
    SequenceCapturePlan& operator=(const SequenceCapturePlan&) = delete;

    /// Whether TryPrepareSequenceCapture accepted this plan.
    [[nodiscard]] LUDUS_INLINE bool IsPrepared() const noexcept
    {
        return mScene.IsPrepared();
    }
    /// The resolved sequence plan; unprepared when IsPrepared is false.
    [[nodiscard]] LUDUS_INLINE const gameplay::sequencer::PreparedSequencePlan& GetSequencePlan() const noexcept
    {
        return mScene.GetPlan();
    }
    /// The prepared scene that samples object overrides; unprepared when IsPrepared is false.
    [[nodiscard]] LUDUS_INLINE const gameplay::sequencer::PreparedSequenceScene& GetScene() const noexcept
    {
        return mScene;
    }
    /// Output frame rate.
    [[nodiscard]] LUDUS_INLINE gameplay::sequencer::SequenceFrameRate GetRate() const noexcept
    {
        return mRate;
    }
    /// First requested absolute ordinal.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetFirstOrdinal() const noexcept
    {
        return mFirstOrdinal;
    }
    /// One past the last requested absolute ordinal.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetEndOrdinal() const noexcept
    {
        return mEndOrdinal;
    }
    /// Number of requested images.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetFrameCount() const noexcept
    {
        return mEndOrdinal - mFirstOrdinal;
    }
    /// Number of ordinals whose time lies in [PlaybackStartTick, PlaybackEndTick).
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetPlaybackFrameCount() const noexcept
    {
        return mPlaybackFrameCount;
    }
    /// Image width in physical pixels.
    [[nodiscard]] LUDUS_INLINE foundation::uint32 GetWidth() const noexcept
    {
        return mWidth;
    }
    /// Image height in physical pixels.
    [[nodiscard]] LUDUS_INLINE foundation::uint32 GetHeight() const noexcept
    {
        return mHeight;
    }

private:
    friend SequenceCaptureStatus TryPrepareSequenceCapture(const gameplay::sequencer::SequenceDefinition& definition,
                                                           const gameplay::sequencer::SequenceSceneCatalog& catalog,
                                                           const SequenceCaptureSettings& settings,
                                                           SequenceCapturePlan& outPlan,
                                                           SequenceCaptureDiagnostic& outDiagnostic) noexcept;
    gameplay::sequencer::PreparedSequenceScene mScene;
    gameplay::sequencer::SequenceFrameRate mRate{};
    foundation::uint64 mFirstOrdinal = 0;
    foundation::uint64 mEndOrdinal = 0;
    foundation::uint64 mPlaybackFrameCount = 0;
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
};

/// Preflight an independent-image capture.
///
/// Validates the definition and resolves its bindings against the catalog (which pins the
/// World identity and digest). An enabled object track whose target does not accept its
/// channel is UnsupportedAnimation rather than ignored. The preflight then checks the
/// rate, extent, encoded image size and frame range with checked arithmetic, then samples
/// every requested ordinal's time, camera selection and camera so a lens that collapses
/// between keys fails here, naming its ordinal, instead of partway through a run.
/// @param definition Borrowed sequence; read only during the call.
/// @param catalog Scene the run renders, describing its World identity and targets.
/// @param settings Requested range and extent. FrameCount zero runs to the playback end.
/// @param outPlan Replaced only on Success.
/// @param outDiagnostic Replaced on every call.
/// @return Success, InvalidArgument, InvalidSequence, UnsupportedAnimation, OutOfRange,
/// LimitExceeded or OutOfMemory. An object that float32 positions cannot represent finely enough is
/// InvalidSequence with the InsufficientPrecision sequence diagnostic. Allocates only the prepared
/// plan; no thread affinity.
[[nodiscard]] SequenceCaptureStatus TryPrepareSequenceCapture(const gameplay::sequencer::SequenceDefinition& definition,
                                                              const gameplay::sequencer::SequenceSceneCatalog& catalog,
                                                              const SequenceCaptureSettings& settings,
                                                              SequenceCapturePlan& outPlan,
                                                              SequenceCaptureDiagnostic& outDiagnostic) noexcept;

/// Sample one requested ordinal: its exact time, selected camera and camera values.
/// Independent of earlier calls, so a subset run and a complete run sample an ordinal identically.
/// @param plan Prepared plan.
/// @param ordinal Absolute ordinal in [GetFirstOrdinal, GetEndOrdinal).
/// @param outFrame Replaced only on Success.
/// @return Success, InvalidState for an unprepared plan, OutOfRange for an ordinal outside the
/// plan, or InvalidSequence. Allocation-free.
[[nodiscard]] SequenceCaptureStatus TryGetSequenceCaptureFrame(const SequenceCapturePlan& plan,
                                                               foundation::uint64 ordinal,
                                                               SequenceCaptureFrame& outFrame) noexcept;

/// Select the first, middle and last ordinals and up to two on each side of the first cut.
/// @param plan Prepared range. Selection always uses absolute ordinals.
/// @param outOrdinals Sorted, unique proof samples. Unchanged on failure.
/// @return Success, InvalidArgument for an unprepared plan, a sampling error or OutOfMemory.
[[nodiscard]] SequenceCaptureStatus TrySelectSequenceProof(const SequenceCapturePlan& plan,
                                                           foundation::Array<foundation::uint64>& outOrdinals) noexcept;

/// Sample the object overrides of one requested ordinal, at exactly the time its frame samples.
/// @param plan Prepared plan.
/// @param ordinal Absolute ordinal in [GetFirstOrdinal, GetEndOrdinal).
/// @param outOverrides Exactly plan.GetScene().GetOverrideCount() caller-owned entries, written only on
/// Success. Parents precede their children.
/// @return Success, InvalidState for an unprepared plan, OutOfRange for an ordinal outside the plan, or
/// InvalidArgument for a view of another size. Allocation-free.
[[nodiscard]] SequenceCaptureStatus TryExtractSequenceCaptureOverrides(
    const SequenceCapturePlan& plan,
    foundation::uint64 ordinal,
    foundation::BorrowedView<gameplay::sequencer::SequenceTargetOverride> outOverrides) noexcept;

/// Encoded size of one RGBA8 image in the PNG layout the runner writes (stored deflate blocks).
/// @param width Positive width in pixels.
/// @param height Positive height in pixels.
/// @param outBytes Replaced only on Success.
/// @return Success, InvalidArgument for a zero extent, or LimitExceeded when the size is not representable.
[[nodiscard]] SequenceCaptureStatus TryGetSequenceCaptureImageBytes(foundation::uint32 width,
                                                                    foundation::uint32 height,
                                                                    foundation::usize& outBytes) noexcept;
} // namespace ludus::runtime::sequence_capture
