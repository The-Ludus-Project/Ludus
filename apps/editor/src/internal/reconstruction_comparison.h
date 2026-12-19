#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>

#include "internal/reference_comparison.h"
#include "internal/viewport_reference_capture.h"
#include "internal/viewport_tone_curve.h"

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Schema version of a saved reconstruction processing chain manifest (`reconstruction_chain.lurecon.json`).
inline constexpr foundation::int32 RECONSTRUCTION_CHAIN_SCHEMA_VERSION = 1;
/// Maximum file size admitted when reading a reconstruction processing chain manifest (4 MiB).
inline constexpr qint64 MAXIMUM_RECONSTRUCTION_CHAIN_BYTES = qint64{4} * 1024 * 1024;
/// Maximum file size admitted when reading a frozen raw capture or linear output buffer (256 MiB).
inline constexpr qint64 MAXIMUM_RECONSTRUCTION_BUFFER_BYTES = qint64{256} * 1024 * 1024;
/// Default blend weight of the current frame in a temporal history reconstruction route.
inline constexpr foundation::float32 DEFAULT_TEMPORAL_BLEND_ALPHA = 0.25F;
/// Smallest admitted blend weight for a temporal history reconstruction route.
inline constexpr foundation::float32 MINIMUM_TEMPORAL_BLEND_ALPHA = 0.01F;
/// Largest admitted blend weight for a temporal history reconstruction route.
inline constexpr foundation::float32 MAXIMUM_TEMPORAL_BLEND_ALPHA = 1.0F;
/// Relative depth change above which a reprojected temporal history sample is rejected as disoccluded.
inline constexpr foundation::float32 TEMPORAL_DEPTH_DISCONTINUITY_THRESHOLD = 0.10F;

/// Color space of a frozen input or required by a reconstruction route.
enum class ReconstructionColorSpace : foundation::uint8
{
    /// Scene-linear float32 RGB radiance before display tone mapping and sRGB encoding.
    LinearRadiance,
    /// Display-encoded 8-bit sRGB image in [0, 1]; rejected by linear HDR denoisers.
    DisplaySrgb,
};

/// Provenance of the frozen raw input buffer.
enum class ReconstructionSourceKind : foundation::uint8
{
    None,
    RenderGraphCapture,
    ReferenceCapture,
    SavedLurgcap,
    SavedLuhdr,
    DisplayImage,
};

/// Admitted reconstruction route kinds available for replay against a single frozen input.
enum class ReconstructionRouteKind : foundation::uint8
{
    /// Unfiltered passthrough of the frozen input buffer.
    RawPassthrough,
    /// Admitted Intel Open Image Denoise (OIDN) RT HDR linear spatial filter on Metal GPU.
    OidnRtHdr,
    /// Linear temporal history reconstruction requiring declared motion, depth and cut/resize metadata.
    TemporalHistory,
};

/// Execution outcome of one reconstruction route.
enum class ReconstructionRouteStatus : foundation::uint8
{
    Pending,
    Running,
    Completed,
    Unavailable,
    Rejected,
    Failed,
};

/// Why a temporal history route discarded prior history before producing its output.
enum class ReconstructionHistoryResetReason : foundation::uint8
{
    None,
    InitialFrame,
    CameraCut,
    ExtentResize,
    SpaceChanged,
    ManualReset,
};

/// Immutable frozen input snapshot replayed through all configured reconstruction routes.
struct FrozenRawBuffer final
{
    ReconstructionSourceKind SourceKind = ReconstructionSourceKind::None;
    QString SourceLabel;
    QString SourcePath;
    QString InputSha256;
    QString PackageIdentityHex;
    QString SceneIdentityHex;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    foundation::uint32 MinimumSamples = 0;
    foundation::uint32 MaximumSamples = 0;
    foundation::uint32 TargetSamples = 0;
    foundation::uint64 SampledPixels = 0;
    foundation::uint64 NonFinitePixels = 0;
    ReconstructionColorSpace Space = ReconstructionColorSpace::LinearRadiance;
    ViewportDisplayTransform DisplayTransform{};
    QString ConversionOrder;
    /// Immutable scene-linear pixels (Width * Height) when Space == LinearRadiance; empty for DisplaySrgb.
    foundation::Array<graphics::renderer::RenderGraphCapturePixel> LinearPixels;
    /// Display-encoded preview of the frozen input (Width * Height).
    QImage DisplayImage;
    foundation::uint64 SourceRawBytes = 0;
    foundation::float64 FreezeMilliseconds = 0;

    [[nodiscard]] bool IsValid() const noexcept;
};

/// Declared auxiliary inputs required whenever a reconstruction route enables temporal history.
struct TemporalHistoryInputs final
{
    bool HasMotionVectors = false;
    foundation::uint32 MotionWidth = 0;
    foundation::uint32 MotionHeight = 0;
    /// Per-pixel screen-space motion (dx, dy) from current pixel to previous-frame pixel, in pixels.
    foundation::Array<foundation::math::Vector2> MotionVectors;
    bool HasDepth = false;
    foundation::uint32 DepthWidth = 0;
    foundation::uint32 DepthHeight = 0;
    /// Per-pixel linear view depth matching the frozen input extent.
    foundation::Array<foundation::float32> Depth;
    bool IsCameraCut = false;
    foundation::uint32 FrameIndex = 0;
};

/// Mutable temporal history carried across frames by a history-enabled reconstruction route.
struct TemporalHistoryState final
{
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    ReconstructionColorSpace Space = ReconstructionColorSpace::LinearRadiance;
    foundation::uint32 AccumulatedFrames = 0;
    foundation::uint32 ResetCount = 0;
    ReconstructionHistoryResetReason LastResetReason = ReconstructionHistoryResetReason::None;
    foundation::Array<foundation::math::Vector3> PreviousLinear;
    foundation::Array<foundation::float32> PreviousDepth;
    foundation::uint64 HistoryStateBytes = 0;

    void Reset(ReconstructionHistoryResetReason reason) noexcept;
};

/// Configuration of one reconstruction route in a processing chain.
struct ReconstructionRouteSpec final
{
    QString RouteId;
    QString Label;
    ReconstructionRouteKind Kind = ReconstructionRouteKind::RawPassthrough;
    content::render_graph_format::ProcessingQuality OidnQuality =
        content::render_graph_format::ProcessingQuality::Balanced;
    ReconstructionColorSpace RequiredSpace = ReconstructionColorSpace::LinearRadiance;
    /// Optional expected extent; invalid/empty accepts the frozen buffer's extent, non-empty enforces an exact match.
    QSize ExpectedExtent;
    bool IsHistoryEnabled = false;
    QStringList DeclaredHistoryInputs;
    foundation::float32 TemporalBlendAlpha = DEFAULT_TEMPORAL_BLEND_ALPHA;
    /// Diagnostic/test toggle to exercise unavailable-filter handling without silently falling back.
    bool ShouldSimulateUnavailable = false;
};

/// Separate timing and memory measurements for one reconstruction route.
struct ReconstructionRouteCost final
{
    foundation::float64 PrepareMilliseconds = 0;
    foundation::float64 ExecuteMilliseconds = 0;
    foundation::float64 TotalProcessingMilliseconds = 0;
    foundation::uint64 HostWorkingBytes = 0;
    foundation::uint64 DeviceBufferBytes = 0;
    foundation::uint64 FilterScratchTargetBytes = 0;
    QString FilterScratchAccounting;
    foundation::uint64 HistoryStateBytes = 0;
};

/// Result of running one reconstruction route against a frozen raw buffer.
struct ReconstructionRouteResult final
{
    ReconstructionRouteSpec Spec;
    ReconstructionRouteStatus Status = ReconstructionRouteStatus::Pending;
    QString Error;
    QString RepairGuidance;
    QString ConversionOrder;
    bool IsFiltered = false;
    /// Always false for any filtered reconstruction route; filtered images cannot establish reference transport parity.
    bool IsReferenceTransportEvidence = false;
    QString EvidenceRole;
    QString SourceSha256Before;
    QString SourceSha256After;
    bool IsSourceIntegrityVerified = false;
    ReconstructionRouteCost Cost{};
    foundation::uint32 AccumulatedHistoryFrames = 0;
    foundation::uint32 HistoryResetCount = 0;
    ReconstructionHistoryResetReason LastHistoryResetReason = ReconstructionHistoryResetReason::None;
    /// Reconstructed scene-linear RGB pixels (Width * Height) when Space == LinearRadiance and Status == Completed.
    foundation::Array<foundation::math::Vector3> LinearOutput;
    QImage DisplayOutput;
    QImage ResidualImage;
    bool HasDeltaVsInput = false;
    ReferenceComparison DeltaVsInput{};
};

/// Per-route pixel inspection values at a shared pixel coordinate.
struct ReconstructionRoutePixelReadout final
{
    bool HasOutput = false;
    foundation::math::Vector3 OutputLinear{};
    foundation::float32 OutputLuminance = 0;
    QColor OutputDisplay;
    foundation::math::Vector3 ResidualLinear{};
    foundation::float32 ResidualLuminance = 0;
    foundation::float32 ResidualMaximumAbsolute = 0;
    foundation::math::Vector3 ResidualDisplay{};
};

/// Synchronized pixel inspection across the frozen raw input, Route A, Route B and residuals.
struct ReconstructionPixelInspection final
{
    bool IsValid = false;
    foundation::uint32 X = 0;
    foundation::uint32 Y = 0;
    foundation::uint32 Samples = 0;
    ReconstructionColorSpace Space = ReconstructionColorSpace::LinearRadiance;
    foundation::math::Vector3 InputLinear{};
    foundation::float32 InputLuminance = 0;
    QColor InputDisplay;
    ReconstructionRoutePixelReadout RouteA{};
    ReconstructionRoutePixelReadout RouteB{};
    bool HasCrossRouteDelta = false;
    foundation::math::Vector3 CrossRouteLinearDelta{};
    foundation::float32 CrossRouteMaximumAbsolute = 0;
};

/// Pre-dispatch validation outcome for one reconstruction route.
struct ReconstructionRouteValidation final
{
    bool IsAdmitted = false;
    ReconstructionRouteStatus RejectionStatus = ReconstructionRouteStatus::Rejected;
    QString Error;
    QString RepairGuidance;
};

/// Complete saved processing chain snapshot: frozen input, two routes, cross-route comparison and selected pixel.
struct ReconstructionChainSnapshot final
{
    FrozenRawBuffer Input;
    ReconstructionRouteResult RouteA;
    ReconstructionRouteResult RouteB;
    bool HasCrossRouteComparison = false;
    ReferenceComparison CrossRouteComparison{};
    QImage CrossRouteDifference;
    foundation::uint32 SelectedPixelX = 0;
    foundation::uint32 SelectedPixelY = 0;
    QJsonObject EnvironmentProvenance;
    QString SavedDirectory;
};

/// Canonical string helpers and human-readable labels.
[[nodiscard]] QString GetReconstructionColorSpaceName(ReconstructionColorSpace space);
[[nodiscard]] bool TryParseReconstructionColorSpace(const QString& text, ReconstructionColorSpace& outSpace);
[[nodiscard]] QString DescribeReconstructionColorSpace(ReconstructionColorSpace space);

[[nodiscard]] QString GetReconstructionSourceKindName(ReconstructionSourceKind kind);
[[nodiscard]] bool TryParseReconstructionSourceKind(const QString& text, ReconstructionSourceKind& outKind);

[[nodiscard]] QString GetReconstructionRouteKindName(ReconstructionRouteKind kind);
[[nodiscard]] bool TryParseReconstructionRouteKind(const QString& text, ReconstructionRouteKind& outKind);

[[nodiscard]] QString GetReconstructionRouteStatusName(ReconstructionRouteStatus status);
[[nodiscard]] bool TryParseReconstructionRouteStatus(const QString& text, ReconstructionRouteStatus& outStatus);

[[nodiscard]] QString GetReconstructionHistoryResetReasonName(ReconstructionHistoryResetReason reason);
[[nodiscard]] bool TryParseReconstructionHistoryResetReason(const QString& text,
                                                            ReconstructionHistoryResetReason& outReason);

[[nodiscard]] QString GetProcessingQualityName(content::render_graph_format::ProcessingQuality quality);
[[nodiscard]] bool TryParseProcessingQuality(const QString& text,
                                             content::render_graph_format::ProcessingQuality& outQuality);

/// Canonical declared history input identifiers required by TemporalHistory routes.
[[nodiscard]] QStringList GetDefaultTemporalHistoryInputNames();

/// Construct default specifications for the standard reconstruction routes.
[[nodiscard]] ReconstructionRouteSpec MakeRawPassthroughRouteSpec(const QString& routeId);
[[nodiscard]] ReconstructionRouteSpec MakeOidnRouteSpec(const QString& routeId,
                                                        content::render_graph_format::ProcessingQuality quality);
[[nodiscard]] ReconstructionRouteSpec
MakeTemporalHistoryRouteSpec(const QString& routeId, foundation::float32 blendAlpha = DEFAULT_TEMPORAL_BLEND_ALPHA);

/// Explicit conversion-order description for a frozen input or reconstruction route.
[[nodiscard]] QString DescribeInputConversionOrder(ReconstructionColorSpace space,
                                                   const ViewportDisplayTransform& display);
[[nodiscard]] QString DescribeRouteConversionOrder(const ReconstructionRouteSpec& spec,
                                                   ReconstructionColorSpace inputSpace,
                                                   const ViewportDisplayTransform& display);

/// Compute the deterministic SHA-256 hex digest of a frozen raw buffer's exact pixel payload and metadata.
[[nodiscard]] QString ComputeFrozenRawBufferSha256(const FrozenRawBuffer& buffer);

/// Display-encode a scene-linear RGB pixel array with display into an RGBA/RGB32 QImage.
[[nodiscard]] QImage
RenderLinearRgbToDisplayImage(foundation::BorrowedView<const foundation::math::Vector3> linearPixels,
                              foundation::uint32 width,
                              foundation::uint32 height,
                              const ViewportDisplayTransform& display);

/// Freeze a completed or partial RenderGraphCapture linear pixel buffer without mutating the caller's pixels.
[[nodiscard]] bool
FreezeRawBufferFromGraphCapture(foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> pixels,
                                foundation::uint32 width,
                                foundation::uint32 height,
                                foundation::uint32 targetSamples,
                                const QString& sourceLabel,
                                const QString& packageIdentityHex,
                                const QString& sceneIdentityHex,
                                const ViewportDisplayTransform& display,
                                FrozenRawBuffer& outBuffer,
                                QString& outError);

/// Freeze a completed or partial RT1 reference linear pixel buffer without mutating the caller's pixels.
[[nodiscard]] bool
FreezeRawBufferFromReferenceCapture(foundation::BorrowedView<const graphics::renderer::ReferencePixel> pixels,
                                    const graphics::renderer::ReferenceCaptureInfo& information,
                                    const QString& sourceLabel,
                                    const ViewportDisplayTransform& display,
                                    FrozenRawBuffer& outBuffer,
                                    QString& outError);

/// Freeze a raw buffer from a saved `.lurgcap`, `.luhdr`, or display `.png` image file.
/// PNG files are tagged explicitly as ReconstructionColorSpace::DisplaySrgb so linear HDR filters reject them.
[[nodiscard]] bool FreezeRawBufferFromFile(const QString& path,
                                           const ViewportDisplayTransform& display,
                                           FrozenRawBuffer& outBuffer,
                                           QString& outError);

/// Create matched zero-motion, uniform-depth declared history inputs for an extent and frame sequence step.
[[nodiscard]] bool MakeStationaryTemporalHistoryInputs(const QSize& extent,
                                                       foundation::uint32 frameIndex,
                                                       bool isCameraCut,
                                                       TemporalHistoryInputs& outInputs,
                                                       foundation::float32 uniformDepth = 1.0F);

/// Validate extent, color space, filter availability and declared history inputs before dispatching a route.
[[nodiscard]] ReconstructionRouteValidation
ValidateReconstructionRoute(const FrozenRawBuffer& input,
                            const ReconstructionRouteSpec& spec,
                            bool isOidnAvailable,
                            const TemporalHistoryInputs* historyInputsOrNull = nullptr);

/// Execute a RawPassthrough route against an immutable frozen input buffer.
void ExecuteRawPassthroughRoute(const FrozenRawBuffer& input,
                                const ReconstructionRouteSpec& spec,
                                ReconstructionRouteResult& outResult);

/// Execute a TemporalHistory route against an immutable frozen input buffer, validating declared inputs and
/// resetting history cleanly on initial frame, camera cut, extent resize or space change.
void ExecuteTemporalHistoryRoute(const FrozenRawBuffer& input,
                                 const ReconstructionRouteSpec& spec,
                                 const TemporalHistoryInputs* historyInputsOrNull,
                                 TemporalHistoryState& inoutHistoryState,
                                 ReconstructionRouteResult& outResult);

/// Finalize a completed linear filtered route (such as GPU OIDN), verifying frozen source byte integrity,
/// building display and residual images and stamping non-reference-transport metadata.
[[nodiscard]] bool FinalizeFilteredLinearRoute(const FrozenRawBuffer& input,
                                               const ReconstructionRouteSpec& spec,
                                               const QString& sourceSha256Before,
                                               foundation::BorrowedView<const foundation::math::Vector3> linearOutput,
                                               const ReconstructionRouteCost& cost,
                                               ReconstructionRouteResult& outResult);

/// Compute Route B minus Route A comparison and signed luminance difference image when both routes completed.
[[nodiscard]] bool ComputeCrossRouteComparison(const FrozenRawBuffer& input,
                                               const ReconstructionRouteResult& routeA,
                                               const ReconstructionRouteResult& routeB,
                                               ReferenceComparison& outComparison,
                                               QImage& outDifference,
                                               QString& outError);

/// Inspect the exact same pixel coordinate (x, y) across frozen input, Route A, Route B and residuals.
[[nodiscard]] ReconstructionPixelInspection InspectReconstructionPixel(const FrozenRawBuffer& input,
                                                                       const ReconstructionRouteResult& routeA,
                                                                       const ReconstructionRouteResult& routeB,
                                                                       foundation::uint32 x,
                                                                       foundation::uint32 y);

/// Format a human-readable multi-line readout of a shared pixel inspection.
[[nodiscard]] QString DescribeReconstructionPixelInspection(const ReconstructionPixelInspection& inspection,
                                                            const QString& routeALabel,
                                                            const QString& routeBLabel);

/// Save a complete reconstruction processing chain and its immutable frozen raw, output and residual artifacts
/// into directory, writing `reconstruction_chain.lurecon.json` atomically.
[[nodiscard]] bool SaveReconstructionChain(const QString& directory,
                                           QString& outManifestPath,
                                           const ReconstructionChainSnapshot& snapshot,
                                           QString& outError);

/// Reopen a saved reconstruction processing chain (`reconstruction_chain.lurecon.json`) without requiring a live
/// GPU or OIDN runtime, restoring frozen raw pixels, route outputs, residuals, timings, memory and selected pixel.
[[nodiscard]] bool
LoadReconstructionChain(const QString& manifestPath, ReconstructionChainSnapshot& outSnapshot, QString& outError);
} // namespace ludus::editor
