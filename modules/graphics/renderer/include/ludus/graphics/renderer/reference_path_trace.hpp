#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>

/// Bounded CPU-oracle replay diagnostics for one RT1 capture pixel and sample.
///
/// Thanks to Christiaan Gribble et al., "Ray Tracing Visualization Toolkit", IEEE Visualization /
/// EGPGV (2012), Fig. 1 and ray-state recording, https://www.rtvtk.org/~cgribble/research/papers/gribble12ray.pdf,
/// for structured per-ray state capture; Turner Whitted, "An Improved Illumination Model for Shaded Display",
/// Communications of the ACM 23(6) (1980), Figs. 2-3, https://my.eng.utah.edu/~cs6965/papers/p343-whitted.pdf,
/// for recording each ray's parent interaction provenance; Thomas Reiner et al., "Selective Inspection and
/// Interactive Visualization of Light Transport in Virtual Scenes", Eurographics 2012, section 4.3 and Fig. 4,
/// https://cg.ivd.kit.edu/publications/2012/LTV/LTV-EG2012.pdf, for filtering contributing paths by object
/// and interaction kind; and Celeste Paul, Randall Rohrer and Bohdan Nebesh, "A 'Design First' Approach to
/// Visualization Innovation", IEEE CG&A 35(1) (2015), for comparing paired path records before committing to
/// extra UI controls.
namespace ludus::graphics::renderer
{
/// Sentinel index denoting an absent segment parent, hit instance, hit primitive or emitter index.
inline constexpr foundation::uint32 REFERENCE_PATH_NO_INDEX = ~foundation::uint32{0};

/// Role of one recorded RT1 ray segment.
enum class ReferencePathSegmentKind : foundation::uint8
{
    Primary,      ///< Camera ray at scattering depth zero.
    Shadow,       ///< Next-event light-visibility segment emitted from a surface interaction.
    Continuation, ///< BSDF-sampled continuation segment emitted from a surface interaction.
};

/// Surface interaction classification for hit provenance and filtering.
enum class ReferencePathInteractionKind : foundation::uint8
{
    None,                 ///< No surface interaction (for example, a camera ray origin or a miss).
    Diffuse,              ///< Ideal or matte diffuse reflection interaction.
    Glossy,               ///< Rough specular, coated diffuse or conductor interaction.
    SpecularReflection,   ///< Smooth mirror reflection on a dielectric or smooth conductor.
    SpecularTransmission, ///< Smooth refraction or transmission through a dielectric.
    Emission,             ///< Emissive surface hit.
};

/// Outcome or termination reason of one recorded RT1 segment or the complete path.
enum class ReferencePathTermination : foundation::uint8
{
    None,            ///< Active segment or path not yet terminated.
    HitSurface,      ///< Closest ray intersected geometry and proceeded to shade.
    MissEnvironment, ///< Closest ray missed geometry and evaluated the environment or sky.
    Visible,         ///< Visibility ray cleared the interval without hitting geometry.
    Occluded,        ///< Visibility ray hit blocking geometry within the interval.
    DepthLimit,      ///< Path stopped because scattering depth reached MaxDepth.
    BackFaceCull,    ///< Path stopped because the viewer fell behind the scattering normal.
    RussianRoulette, ///< Path terminated by compensated Russian roulette.
    NullBsdf,        ///< BSDF continuation sampling rejected or produced zero density.
    ZeroThroughput,  ///< Path throughput dropped to zero after scattering.
    Invalid,         ///< Path validation failed (see ReferencePathTraceResult::Failure).
    Truncated,       ///< Record cap or cancellation stopped recording before resolution.
};

/// Proposal source kind associated with a shadow segment or emitter hit.
enum class ReferencePathLightKind : foundation::uint8
{
    None,             ///< No light source associated with this segment.
    Analytic,         ///< Analytic directional, point or spot light from ReferenceCaptureDescription::Lights.
    EmissiveTriangle, ///< Mesh emitter triangle in the frozen scene.
    Environment,      ///< Constant or HDR environment map.
};

/// First difference classification returned by CompareReferencePathRecords.
enum class ReferencePathDiffReason : foundation::uint8
{
    None,                ///< No comparison was performed.
    Identical,           ///< Both complete records agree on every segment field checked.
    SegmentKindChanged,  ///< Corresponding segment roles differ (for example, Shadow vs Continuation).
    RayDirectionChanged, ///< Submitted ray origins or directions diverge beyond comparison tolerance.
    HitSourceChanged,    ///< Closest or blocking hit SourceId, instance or primitive differs.
    HitDistanceChanged,  ///< Hit distance differs beyond comparison tolerance.
    VisibilityChanged,   ///< Shadow ray flipped between Visible and Occluded.
    TerminationChanged,  ///< Segment or path termination reason differs.
    DepthLimitChanged,   ///< One replay stopped at MaxDepth while the other continued.
    Truncated,           ///< At least one record truncated before the first difference could be resolved.
};

/// Cancellation predicate polled between replay steps.
/// @param contextOrNull Caller-owned context forwarded verbatim from ReferencePathTraceRequest.
/// @return True to stop recording early and mark the result cancelled.
using ReferencePathCancelCallback = bool (*)(void* contextOrNull) noexcept;

struct ReferencePathSegment;

/// Input address and bounded output storage for one CPU-oracle path replay.
struct ReferencePathTraceRequest final
{
    /// Top-left row-major pixel column, strictly less than the capture width.
    foundation::uint32 PixelX = 0;
    /// Top-left row-major pixel row, strictly less than the capture height.
    foundation::uint32 PixelY = 0;
    /// Zero-based progressive sample index, strictly less than (1 << 24) - 1.
    foundation::uint32 Sample = 0;
    /// When nonzero, TraceReferencePath rejects captures whose ReferenceCaptureInfo::Revision differs
    /// with RasterStatus::InvalidState so stale UI requests cannot read a replaced capture.
    foundation::uint64 ExpectedRevision = 0;
    /// When ShouldCheckSeed is true, rejects captures whose seed differs from ExpectedSeed.
    foundation::uint64 ExpectedSeed = 0;
    /// Enable the ExpectedSeed identity guard.
    bool ShouldCheckSeed = false;
    /// Optional cancellation predicate polled before each ray trace; null disables cancellation polling.
    ReferencePathCancelCallback ShouldCancelOrNull = nullptr;
    /// Opaque context pointer passed to ShouldCancelOrNull; not dereferenced by the renderer.
    void* CancelContextOrNull = nullptr;
    /// Caller-owned capped segment buffer. A zero-length view still replays identity/totals and reports truncation.
    foundation::BorrowedView<ReferencePathSegment> Output = {nullptr, 0};
};

/// One bounded RT1 ray segment emitted during a CPU-oracle single-sample replay.
///
/// Fixed-width and trivially copyable; no pointers or heap allocations are retained.
struct ReferencePathSegment final
{
    /// Zero-based emission sequence within the replayed sample.
    foundation::uint32 Sequence = 0;
    /// Sequence of the closest-hit segment whose surface interaction spawned this segment;
    /// REFERENCE_PATH_NO_INDEX for the primary camera ray.
    foundation::uint32 ParentSequence = REFERENCE_PATH_NO_INDEX;
    /// Scattering depth of the vertex that spawned this ray (zero for primary and primary direct shadows).
    foundation::uint32 Depth = 0;
    /// Role of this segment (primary, shadow or continuation).
    ReferencePathSegmentKind Kind = ReferencePathSegmentKind::Primary;
    /// Surface interaction classification at ParentSequence; None for primary rays.
    ReferencePathInteractionKind ParentInteraction = ReferencePathInteractionKind::None;
    /// Surface interaction classification at this segment's hit vertex; None on miss or unresolved truncation.
    ReferencePathInteractionKind HitInteraction = ReferencePathInteractionKind::None;
    /// Outcome or termination reason of this segment.
    ReferencePathTermination Termination = ReferencePathTermination::None;
    /// Light source category for shadow segments or emissive/environment hits.
    ReferencePathLightKind LightKind = ReferencePathLightKind::None;
    /// Extraction SourceId of the spawning surface at ParentSequence; zero for primary rays.
    foundation::uint64 ParentSourceId = 0;
    /// Instance index of the spawning surface; REFERENCE_PATH_NO_INDEX for primary rays.
    foundation::uint32 ParentInstance = REFERENCE_PATH_NO_INDEX;
    /// Primitive index of the spawning surface; REFERENCE_PATH_NO_INDEX for primary rays.
    foundation::uint32 ParentPrimitive = REFERENCE_PATH_NO_INDEX;
    /// Extraction SourceId of the hit surface or shadow blocker; zero on miss or unresolved truncation. A shadow
    /// blocker is the surface that stops the light, not a clear thin pane that the light crossed on the way.
    foundation::uint64 HitSourceId = 0;
    /// Instance index of the hit surface or shadow blocker; REFERENCE_PATH_NO_INDEX on miss.
    foundation::uint32 HitInstance = REFERENCE_PATH_NO_INDEX;
    /// Primitive index of the hit surface or shadow blocker; REFERENCE_PATH_NO_INDEX on miss.
    foundation::uint32 HitPrimitive = REFERENCE_PATH_NO_INDEX;
    /// SourceId of the targeted emitter or analytic light (shadow rays) or hit emitter (emissive hit).
    foundation::uint64 EmitterSourceId = 0;
    /// Index of the emitter triangle or ordered light entry; REFERENCE_PATH_NO_INDEX when absent.
    foundation::uint32 EmitterIndex = REFERENCE_PATH_NO_INDEX;
    /// Submitted ray origin in world meters.
    foundation::math::Vector3 OriginWorld{};
    /// Submitted ray direction in world space (unit length).
    foundation::math::Vector3 DirectionWorld{};
    /// Submitted ray interval start in world meters.
    foundation::float32 MinDistanceWorld = 0;
    /// Submitted ray interval end in world meters.
    foundation::float32 MaxDistanceWorld = 0;
    /// Committed hit distance in world meters, or MaxDistanceWorld on miss/visible.
    foundation::float32 HitDistanceWorld = 0;
    /// Segment endpoint in world meters: OriginWorld + DirectionWorld * HitDistanceWorld.
    foundation::math::Vector3 EndWorld{};
    /// Committed hit barycentric coordinates (u, v); zero on miss.
    foundation::math::Vector2 HitBarycentric{};
    /// Candidate linear radiance carried by a shadow ray or weighted emission/environment contribution.
    foundation::math::Vector3 PendingRadiance{};
    /// True when traversal intersected geometry within [MinDistanceWorld, MaxDistanceWorld]. False for a shadow whose
    /// light arrives through clear panes.
    bool HasHit = false;
    /// False when truncation or cancellation stopped replay before this segment's outcome was determined.
    bool IsDecisionResolved = false;
    /// True when this vertex attempted to spawn a shadow or continuation segment that was dropped due to cap/cancel.
    bool HasUnrecordedDescendant = false;
    /// True when transport stopped specifically because scattering depth reached MaxDepth.
    bool IsDepthLimited = false;
};

/// Identity, radiance, truncation and timing summary of one replayed RT1 sample.
///
/// The record describes only the single addressed sample (IsScopeSingleSample is always true),
/// never the accumulated pixel mean across multiple samples.
struct ReferencePathTraceResult final
{
    /// ReferenceCaptureInfo::Revision of the frozen capture replayed.
    foundation::uint64 CaptureRevision = 0;
    /// Philox capture seed of the frozen capture.
    foundation::uint64 Seed = 0;
    /// Capture image width in pixels.
    foundation::uint32 Width = 0;
    /// Capture image height in pixels.
    foundation::uint32 Height = 0;
    /// Replayed pixel column.
    foundation::uint32 PixelX = 0;
    /// Replayed pixel row.
    foundation::uint32 PixelY = 0;
    /// Row-major pixel index (PixelY * Width + PixelX).
    foundation::uint32 PixelIndex = 0;
    /// Replayed zero-based sample index.
    foundation::uint32 Sample = 0;
    /// Maximum scattering depth configured on the frozen capture.
    foundation::uint32 MaxDepth = 0;
    /// Russian roulette start depth configured on the frozen capture.
    foundation::uint32 RouletteDepth = 0;
    /// Sampler version active on the frozen capture.
    foundation::uint32 SamplerVersion = 0;
    /// Direct-light estimator configured on the frozen capture.
    ReferenceLightSampling LightSampling = ReferenceLightSampling::UniformArea;
    /// True when the capture traced unjittered pixel-center primary rays.
    bool IsCenterRays = false;
    /// Frozen camera world-to-clip matrix for overlay projection.
    foundation::math::Matrix4 WorldToClip = foundation::math::Matrix4::Identity();
    /// Frozen camera pinhole position in world meters.
    foundation::math::Vector3 CameraPositionWorld{};
    /// Single-sample primary emission/sky contribution (matches CPU oracle AOV).
    foundation::math::Vector3 Emission{};
    /// Single-sample first-surface direct contribution (matches CPU oracle AOV).
    foundation::math::Vector3 Direct{};
    /// Single-sample indirect contribution (matches CPU oracle AOV).
    foundation::math::Vector3 Indirect{};
    /// Overall termination reason of this single-sample replay.
    ReferencePathTermination PathTermination = ReferencePathTermination::None;
    /// Validation failure code when PathTermination is Invalid; None otherwise.
    ReferenceFailure Failure = ReferenceFailure::None;
    /// Number of segments written into ReferencePathTraceRequest::Output.
    foundation::usize RecordedSegments = 0;
    /// Total segments generated during replay, including dropped segments past capacity.
    foundation::usize TotalSegments = 0;
    /// Number of segments dropped because Output capacity was reached.
    foundation::usize DroppedSegments = 0;
    /// Byte size of one ReferencePathSegment record.
    foundation::usize RecordStrideBytes = sizeof(ReferencePathSegment);
    /// Bytes stored in the caller's Output buffer for RecordedSegments.
    foundation::usize RetainedBytes = 0;
    /// Wall-clock replay duration in nanoseconds.
    foundation::uint64 ElapsedNanoseconds = 0;
    /// True when capacity was exceeded before every segment could be recorded.
    bool IsTruncated = false;
    /// True when ShouldCancelOrNull requested early termination.
    bool IsCancelled = false;
    /// Always true: this diagnostic describes one addressed sample, not the accumulated pixel mean.
    bool IsScopeSingleSample = true;
};

/// Filter predicate over a bounded set of recorded RT1 segments (Reiner et al., EG 2012).
///
/// Active criteria combine with logical AND. Unresolved truncated records whose required
/// emitter or surface identity is unknown are counted in ReferencePathFilterResult::UnresolvedTruncatedCount
/// rather than silently treated as non-matches.
struct ReferencePathFilter final
{
    /// When true, require EmitterSourceId == value.
    bool HasEmitterSourceId = false;
    /// Required emitter or analytic light SourceId.
    foundation::uint64 EmitterSourceId = 0;
    /// When true, require HitSourceId == value or ParentSourceId == value.
    bool HasSurfaceSourceId = false;
    /// Required surface extraction SourceId.
    foundation::uint64 SurfaceSourceId = 0;
    /// When true, require Kind == SegmentKind.
    bool HasSegmentKind = false;
    /// Required ray segment role.
    ReferencePathSegmentKind SegmentKind = ReferencePathSegmentKind::Primary;
    /// When true, require ParentInteraction == InteractionKind or HitInteraction == InteractionKind.
    bool HasInteractionKind = false;
    /// Required surface interaction kind.
    ReferencePathInteractionKind InteractionKind = ReferencePathInteractionKind::None;
};

/// Summary and cost measurements of FilterReferencePathSegments.
struct ReferencePathFilterResult final
{
    /// Total matching segments found (may exceed outMatchedIndices capacity).
    foundation::usize MatchCount = 0;
    /// Number of matching indices written to outMatchedIndices.
    foundation::usize WrittenCount = 0;
    /// Segments whose decision or emitter identity was truncated before resolution.
    foundation::usize UnresolvedTruncatedCount = 0;
    /// Byte size of the written index buffer (WrittenCount * sizeof(usize)).
    foundation::usize ExtraBytes = 0;
    /// Wall-clock filter lookup duration in nanoseconds.
    foundation::uint64 LookupNanoseconds = 0;
};

/// Result of comparing two bounded RT1 path records (for example, blocker-present vs blocker-absent
/// or two admitted MaxDepth settings).
struct ReferencePathPairDiff final
{
    /// True when both records share at least one matching leading segment.
    bool HasSharedPrefix = false;
    /// Number of leading segments that match before the first difference or truncation.
    foundation::usize SharedPrefixCount = 0;
    /// True when the first differing event is fully resolved in both records.
    bool IsFirstDifferenceResolved = false;
    /// True when truncation or cancellation left the first difference unresolved.
    bool IsUnresolvedDueToTruncation = false;
    /// Segment index of the first difference; REFERENCE_PATH_NO_INDEX when identical or unresolved.
    foundation::usize FirstDifferingIndex = REFERENCE_PATH_NO_INDEX;
    /// Classification of the first difference (or Identical / Truncated).
    ReferencePathDiffReason Reason = ReferencePathDiffReason::None;
};

/// Filter recorded RT1 segments by emitter identity, surface identity, segment kind and interaction kind.
/// @param segments Recorded segments of a bounded replay.
/// @param isTruncated True when the replay that produced segments was truncated or cancelled.
/// @param filter Combined AND filter criteria.
/// @param outMatchedIndices Caller-owned output buffer receiving indices into segments.
/// @param outResult Populated with total matches, unresolved truncated count, extra bytes and lookup time.
void FilterReferencePathSegments(foundation::BorrowedView<const ReferencePathSegment> segments,
                                 bool isTruncated,
                                 const ReferencePathFilter& filter,
                                 foundation::BorrowedView<foundation::usize> outMatchedIndices,
                                 ReferencePathFilterResult& outResult) noexcept;

/// Compare two bounded RT1 path records segment by segment to locate the shared prefix and first divergence.
/// @param first Summary of the first replay (for example, control or shallower depth).
/// @param firstSegments Recorded segments of the first replay.
/// @param second Summary of the second replay (for example, occluded or deeper depth).
/// @param secondSegments Recorded segments of the second replay.
/// @param outDiff Populated with shared prefix length, first differing index, reason and truncation status.
void CompareReferencePathRecords(const ReferencePathTraceResult& first,
                                 foundation::BorrowedView<const ReferencePathSegment> firstSegments,
                                 const ReferencePathTraceResult& second,
                                 foundation::BorrowedView<const ReferencePathSegment> secondSegments,
                                 ReferencePathPairDiff& outDiff) noexcept;

/// Return the canonical static text label for a segment kind.
[[nodiscard]] const char* GetReferencePathSegmentKindName(ReferencePathSegmentKind kind) noexcept;
/// Return the canonical static text label for an interaction kind.
[[nodiscard]] const char* GetReferencePathInteractionKindName(ReferencePathInteractionKind kind) noexcept;
/// Return the canonical static text label for a termination reason.
[[nodiscard]] const char* GetReferencePathTerminationName(ReferencePathTermination termination) noexcept;
/// Return the canonical static text label for a light kind.
[[nodiscard]] const char* GetReferencePathLightKindName(ReferencePathLightKind lightKind) noexcept;
/// Return the canonical static text label for a paired-record diff reason.
[[nodiscard]] const char* GetReferencePathDiffReasonName(ReferencePathDiffReason reason) noexcept;
} // namespace ludus::graphics::renderer
