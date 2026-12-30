#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/runtime/sequence_capture/plan.hpp>

#include <string_view>

/// @file
/// Ludus::RuntimeSequenceCapture runner: renders each admitted ordinal as an independent
/// image, one frame in flight, and commits it to a run manifest only after its bytes are
/// published. See docs/architecture/sequencer-cinematics.md, "Per-frame transaction".
///
/// Thanks to the Blender documentation contributors, "Rendering Animations"
/// (https://docs.blender.org/manual/en/latest/render/output/animation.html): keeping
/// completed images after interrupted work informs the committed-frame manifest.
/// Ludus adds an explicit commit record per image; no Blender code is used.
namespace ludus::runtime::sequence_capture
{
/// Name of the run manifest in the output directory.
inline constexpr std::string_view SEQUENCE_CAPTURE_MANIFEST = "run.json";
/// Value of the manifest's `format` member.
inline constexpr std::string_view SEQUENCE_CAPTURE_MANIFEST_FORMAT = "ludus.sequence-capture";
/// Manifest schema version written by this runner.
/// Version 2 added each frame's `objects` count and digest.
inline constexpr foundation::uint64 SEQUENCE_CAPTURE_MANIFEST_VERSION = 2;
/// Bytes per pixel of every image: RGBA8, display-encoded.
inline constexpr foundation::usize SEQUENCE_CAPTURE_PIXEL_BYTES = 4;

/// One completed display image, borrowed from the renderer.
struct SequenceFrameImage final
{
    /// Top-to-bottom rows of tone-mapped, sRGB-encoded RGBA8 pixels; at least
    /// RowPitch * (Height - 1) + Width * SEQUENCE_CAPTURE_PIXEL_BYTES bytes.
    foundation::BorrowedView<const foundation::uint8> Pixels;
    /// Bytes between rows, at least Width * SEQUENCE_CAPTURE_PIXEL_BYTES.
    foundation::usize RowPitch = 0;
    /// Width in pixels; must equal the plan's width.
    foundation::uint32 Width = 0;
    /// Height in pixels; must equal the plan's height.
    foundation::uint32 Height = 0;
    /// Encoded .lurgcap bytes for graph runs only. Borrowed with Pixels until the next Begin.
    foundation::BorrowedView<const foundation::uint8> Linear{nullptr, 0};
    /// Declared discarded invocations included in the graph's raw counts.
    foundation::uint32 Warmup = 0;
};

/// Produces one independent image per frame for SequenceCaptureRunner. Implementations own
/// every GPU resource and keep producer/consumer ownership until the work retires; the runner
/// never touches RHI objects. All calls come from the runner's Service/Cancel thread.
class SequenceFrameRenderer
{
public:
    /// Release the implementation; it must have no frame in flight or must retire it itself.
    virtual ~SequenceFrameRenderer() noexcept = default;
    /// Start producing frame from empty history at width by height pixels.
    /// @param frame Sampled ordinal, time and camera.
    /// @param overrides Every affected scene target sampled at the frame's time, parents first; borrowed for
    /// the call. An implementation that cannot apply one must reject the frame, never draw without it.
    /// @param width Image width in pixels.
    /// @param height Image height in pixels.
    /// @return Success when accepted, or RenderFailed/InvalidArgument/InvalidState on rejection.
    /// Only called with no frame in flight.
    [[nodiscard]] virtual SequenceCaptureStatus
    Begin(const SequenceCaptureFrame& frame,
          foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides,
          foundation::uint32 width,
          foundation::uint32 height) noexcept = 0;
    /// Advance the frame in flight without waiting.
    /// @param outImage Replaced only on Success; borrowed until the next Begin, Abandon or destruction.
    /// @return Pending while preparing, rendering or reading back; Success once every byte of the image
    /// is in CPU memory; RenderFailed or ReadbackFailed on failure, which ends the frame.
    [[nodiscard]] virtual SequenceCaptureStatus Poll(SequenceFrameImage& outImage) noexcept = 0;
    /// End the frame in flight, if any, without publishing it. GPU work retires on its own.
    virtual void Abandon() noexcept = 0;

protected:
    /// Constructed only as a base.
    SequenceFrameRenderer() noexcept = default;
    /// Implementations decide their own copy rules.
    SequenceFrameRenderer(const SequenceFrameRenderer&) noexcept = default;
    /// Implementations decide their own copy rules.
    SequenceFrameRenderer& operator=(const SequenceFrameRenderer&) noexcept = default;
};

/// Provenance recorded in the manifest. Each text is copied at Start and is at most
/// content::MAX_MESSAGE_BYTES of UTF-8 without control characters.
struct SequenceCaptureRunDescription final
{
    /// Sequence asset identity, such as its UUID text.
    std::string_view Sequence = "";
    /// Lowercase hexadecimal SHA-256 of the sequence bytes the plan was prepared from.
    std::string_view SequenceDigest = "";
    /// World document identity the catalog described.
    std::string_view World = "";
    /// Selected RHI backend, such as `vulkan` or `metal`.
    std::string_view Backend = "";
    /// API-reported adapter name; on Mesa lavapipe it names the llvmpipe driver.
    std::string_view Adapter = "";
    /// Renderer profile and its lighting limits, such as `raster-flat-unlit`.
    std::string_view RendererProfile = "";
    /// Zero selects raster. Graph runs require this many retained samples per pixel.
    foundation::uint32 Samples = 0;
    /// Base sampling identity for independent graph images.
    foundation::uint64 Seed = 1;
    /// Increasing absolute ordinals for a proof, copied by Start. Empty renders the entire plan.
    foundation::BorrowedView<const foundation::uint64> Proof{nullptr, 0};
};

/// Run state recorded in the manifest.
enum class SequenceCaptureRunState : foundation::uint8
{
    Idle,      ///< Not started; nothing written.
    Running,   ///< Images are being committed.
    Complete,  ///< Every requested image is committed.
    Cancelled, ///< Cancelled; committed images remain valid.
    Failed,    ///< Stopped at the first failure; committed images remain valid.
};

/// The first failure of a run.
struct SequenceCaptureFailure final
{
    /// Failure status, or Success when none occurred.
    SequenceCaptureStatus Status = SequenceCaptureStatus::Success;
    /// Whether Ordinal names the frame in flight when the failure occurred.
    bool HasOrdinal = false;
    /// Absolute ordinal of that frame.
    foundation::uint64 Ordinal = 0;
};

/// Offline capture of every ordinal of a plan, in order, one frame in flight.
///
/// Each Service call advances the run by at most one step and never waits: evaluate the next
/// ordinal and Begin it, or Poll the renderer and, once the image is complete, encode it to PNG,
/// publish `frame-NNNNNN.png` atomically (never replacing an existing file) and replace
/// `run.json` with a manifest that records the frame. Only that record makes a frame complete;
/// sequence time advances only after it. A renderer delay therefore delays the run but cannot
/// skip, reorder or duplicate an ordinal. Single-threaded: Start, Service and Cancel run on one
/// thread. The plan must outlive the run.
class SequenceCaptureRunner final
{
public:
    /// Construct an idle runner without allocation.
    SequenceCaptureRunner() noexcept = default;
    /// Release owned buffers; abandons nothing, so cancel a running capture first.
    ~SequenceCaptureRunner() noexcept = default;
    /// Runners own buffers and a manifest revision; they are not copied.
    SequenceCaptureRunner(const SequenceCaptureRunner&) = delete;
    /// Runners own buffers and a manifest revision; they are not copied.
    SequenceCaptureRunner& operator=(const SequenceCaptureRunner&) = delete;

    /// Begin a run into an existing directory, writing the initial Running manifest.
    /// @param plan Prepared plan, borrowed until the run ends.
    /// @param description Provenance texts, copied.
    /// @param outputDirectory Existing native directory, at most content::MAX_ROOT_BYTES. It must not
    /// already hold run.json; image files are created only where none exists.
    /// @return Success; InvalidState unless Idle or finished; InvalidArgument for an unprepared plan,
    /// an empty directory or an overlong description; OutOfMemory; LimitExceeded; OutputExists when a
    /// manifest is already present; OutputFailed when the manifest cannot be published. Failure
    /// leaves the runner Idle and writes nothing.
    [[nodiscard]] SequenceCaptureStatus Start(const SequenceCapturePlan& plan,
                                              const SequenceCaptureRunDescription& description,
                                              std::string_view outputDirectory) noexcept;
    /// Advance the run by at most one step without waiting.
    /// @param inoutRenderer Producer of the images; the same object for the whole run.
    /// @return Pending while Running; Success once Complete; the first failure once Failed
    /// (the renderer's frame is abandoned and the manifest records the cause and ordinal);
    /// Cancelled once Cancelled; InvalidState when Idle.
    [[nodiscard]] SequenceCaptureStatus Service(SequenceFrameRenderer& inoutRenderer) noexcept;
    /// Stop a running capture: abandon the frame in flight and record Cancelled. Committed images
    /// and their records remain.
    /// @return Cancelled; OutputFailed when the final manifest could not be published (the run is
    /// still Cancelled); InvalidState unless Running, with no effect.
    [[nodiscard]] SequenceCaptureStatus Cancel(SequenceFrameRenderer& inoutRenderer) noexcept;

    /// Current run state.
    [[nodiscard]] LUDUS_INLINE SequenceCaptureRunState GetState() const noexcept
    {
        return mState;
    }
    /// Number of committed images.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetCommittedFrameCount() const noexcept
    {
        return mRecords.GetSize();
    }
    /// The first failure, or a Success status.
    [[nodiscard]] LUDUS_INLINE SequenceCaptureFailure GetFailure() const noexcept
    {
        return mFailure;
    }
    /// Absolute ordinal the next Service evaluates, renders or commits.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetNextOrdinal() const noexcept
    {
        return mNextOrdinal;
    }

    /// One committed image.
    struct FrameRecord final
    {
        /// Sampled ordinal, time and camera.
        SequenceCaptureFrame Frame{};
        /// HashSequenceOverrides of the overrides the image was drawn with.
        content::Digest OverridesDigest{};
        /// SHA-256 of the published PNG bytes.
        content::Digest FileDigest{};
        /// SHA-256 of the committed linear file, zero for raster.
        content::Digest LinearDigest{};
        /// Total invocations per pixel including warm-up, zero for raster.
        foundation::uint32 Invocations = 0;
    };

private:
    enum class Step : foundation::uint8
    {
        Evaluating,
        Rendering,
    };
    [[nodiscard]] SequenceCaptureStatus
    fail(SequenceCaptureStatus status, bool hasOrdinal, SequenceFrameRenderer& inoutRenderer) noexcept;
    [[nodiscard]] SequenceCaptureStatus commit(const SequenceFrameImage& image) noexcept;
    [[nodiscard]] SequenceCaptureStatus publishManifest() noexcept;

    const SequenceCapturePlan* mPlanOrNull = nullptr;
    content::Text<content::MAX_ROOT_BYTES> mDirectory{};
    content::MessageText mSequence{};
    content::MessageText mSequenceDigest{};
    content::MessageText mWorld{};
    content::MessageText mBackend{};
    content::MessageText mAdapter{};
    content::MessageText mRendererProfile{};
    foundation::Array<foundation::uint64> mProof;
    foundation::uint32 mSamples = 0;
    foundation::uint64 mSeed = 1;
    foundation::Array<FrameRecord> mRecords;
    foundation::Array<foundation::uint8> mManifest;
    foundation::Array<foundation::uint8> mImage;
    content::Digest mManifestDigest{};
    bool mHasManifest = false;
    foundation::Array<gameplay::sequencer::SequenceTargetOverride> mOverrides;
    content::Digest mOverridesDigest{};
    SequenceCaptureFrame mFrame{};
    SequenceCaptureFailure mFailure{};
    foundation::uint64 mNextOrdinal = 0;
    SequenceCaptureRunState mState = SequenceCaptureRunState::Idle;
    Step mStep = Step::Evaluating;
};

/// SHA-256 of sampled object overrides, so a preview and a capture can prove that they drew the same poses.
/// Hashes, per override in order, the target index as a little-endian uint64, one byte each for HasTransform,
/// HasVisibility and IsVisible, then the local-to-world columns and translation as little-endian float32.
/// @param overrides Valid view of a completed extraction; empty hashes to the digest of no bytes.
[[nodiscard]] content::Digest
HashSequenceOverrides(foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides) noexcept;

/// Stable lowercase name of a status, as the manifest records it (for example `readback-failed`).
[[nodiscard]] std::string_view GetSequenceCaptureStatusName(SequenceCaptureStatus status) noexcept;
} // namespace ludus::runtime::sequence_capture
