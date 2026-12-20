#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/reference_path_trace.hpp>

#include "internal/ray_path_overlay.h"

#include <QString>
#include <QVector>

// Pure CPU overlay geometry, provenance highlighting, stale-capture binding and canonical text
// formatting for bounded RT1 single-path diagnostics. Reuses RayPathOverlay / RayPathLine so
// RenderPreview draws frozen RT1 paths over the live World viewport without requiring recapture
// during ordinary camera navigation.
namespace ludus::editor
{
/// Presentation and identity-binding options for BuildRt1RayPathOverlay.
struct Rt1RayPathOverlayOptions final
{
    /// World revision active when the RT1 capture was frozen.
    foundation::uint64 BoundWorldRevision = 0;
    /// Current World revision of the viewport preview; mismatch clears the overlay as stale.
    foundation::uint64 CurrentWorldRevision = 0;
    /// Capture revision expected by the view; mismatch clears the overlay as stale.
    foundation::uint64 ExpectedCaptureRevision = 0;
    /// Index of the selected segment row; negative draws every visible segment equally.
    foundation::int32 SelectedSegment = -1;
    /// Draw through geometry (OverlayDepth::Always) instead of depth-testing against the scene.
    bool IsXRay = false;
    /// Use the one-pixel tent filter for stroke coverage.
    bool ShouldPrefilterStrokes = false;
    /// When true, draw only segments whose indices appear in VisibleIndices.
    bool HasFilter = false;
    /// Segment indices retained by FilterReferencePathSegments when HasFilter is true.
    foundation::BorrowedView<const foundation::usize> VisibleIndices = {nullptr, 0};
};

/// Result of building an RT1 overlay and validating capture/World identity.
struct Rt1RayPathOverlayResult final
{
    RayPathOverlay Overlay;
    /// True when the overlay was cleared because capture or World revision no longer matched.
    bool IsStale = false;
    /// Parent segment index highlighted for provenance when a shadow/continuation segment is selected; -1 if none.
    foundation::int32 HighlightedParentSegment = -1;
};

/// Check whether a recorded RT1 trace remains valid for the current World and capture revisions.
[[nodiscard]] bool IsRt1RayPathBindingCurrent(const graphics::renderer::ReferencePathTraceResult& result,
                                              foundation::uint64 boundWorldRevision,
                                              foundation::uint64 currentWorldRevision,
                                              foundation::uint64 expectedCaptureRevision) noexcept;

/// Build the World-space overlay lines for one bounded RT1 single-sample trace.
/// Clears the overlay and sets IsStale when capture or World revisions differ.
/// Selecting a segment highlights only that spatial segment (plus its upstream parent provenance
/// segment when present) and dims other segments to resolve crossing 2D projections.
[[nodiscard]] Rt1RayPathOverlayResult
BuildRt1RayPathOverlay(const graphics::renderer::ReferencePathTraceResult& result,
                       foundation::BorrowedView<const graphics::renderer::ReferencePathSegment> segments,
                       const Rt1RayPathOverlayOptions& options);

/// Format the canonical single-sample evidence text, sharing exact label strings with installed-SDK replay.
/// @param result Summary of the bounded single-sample replay.
/// @param segments Recorded segments of the replay.
/// @param boundWorldRevision World revision bound when the trace was captured.
/// @param selectedIndex Selected segment row, or negative for summary only.
/// @param isGuidedExplanation When true, prepend a short guided visibility walkthrough starting at the pixel.
/// @param isStale When true, prepend a stale-evidence warning and omit live diagnosis claims.
/// @param filterResultOrNull Optional filter summary to include match, unresolved and cost metrics.
[[nodiscard]] QString
FormatRt1RayPathText(const graphics::renderer::ReferencePathTraceResult& result,
                     foundation::BorrowedView<const graphics::renderer::ReferencePathSegment> segments,
                     foundation::uint64 boundWorldRevision,
                     foundation::int32 selectedIndex,
                     bool isGuidedExplanation,
                     bool isStale,
                     const graphics::renderer::ReferencePathFilterResult* filterResultOrNull = nullptr);

/// Short single-row label for the RT1 event tree/list.
[[nodiscard]] QString DescribeRt1RayPathSegment(const graphics::renderer::ReferencePathSegment& segment);
} // namespace ludus::editor
