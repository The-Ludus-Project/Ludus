#include "internal/rt1_ray_path_overlay.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/reference_path_trace.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace editor = ludus::editor;

namespace
{
constexpr uint64 BOUND_WORLD_REVISION = 12;
constexpr uint64 CAPTURE_REVISION = 3;
constexpr uint64 SOURCE_REFLECTOR = 40;
constexpr uint64 SOURCE_RECEIVER = 10;
constexpr uint64 SOURCE_BLOCKER = 20;
constexpr uint64 SOURCE_EMITTER = 30;
} // namespace

TEST_CASE("RT1 overlay resolves crossing 2D segments by row selection and highlights parent provenance",
          "[editor][rt1][ray-path-trace]")
{
    renderer::ReferencePathTraceResult result{};
    result.CaptureRevision = CAPTURE_REVISION;
    result.Seed = 2355;
    result.PixelX = 4;
    result.PixelY = 5;
    result.Sample = 2;
    result.MaxDepth = 4;
    result.RecordedSegments = 3;
    result.TotalSegments = 3;
    result.PathTermination = renderer::ReferencePathTermination::HitSurface;
    result.IsScopeSingleSample = true;

    StaticArray<renderer::ReferencePathSegment, 3> segments{};
    // Segment 0: primary ray to glossy reflector.
    segments[0].Sequence = 0;
    segments[0].Kind = renderer::ReferencePathSegmentKind::Primary;
    segments[0].HitInteraction = renderer::ReferencePathInteractionKind::Glossy;
    segments[0].Termination = renderer::ReferencePathTermination::HitSurface;
    segments[0].HitSourceId = SOURCE_REFLECTOR;
    segments[0].OriginWorld = {0, 0, -2};
    segments[0].EndWorld = {0, 0, 0};
    segments[0].HasHit = true;
    segments[0].IsDecisionResolved = true;

    // Segment 1: reflected continuation crossing segment 2 in XY projection at z = 0..1.
    segments[1].Sequence = 1;
    segments[1].ParentSequence = 0;
    segments[1].ParentSourceId = SOURCE_REFLECTOR;
    segments[1].ParentInteraction = renderer::ReferencePathInteractionKind::Glossy;
    segments[1].Kind = renderer::ReferencePathSegmentKind::Continuation;
    segments[1].HitInteraction = renderer::ReferencePathInteractionKind::Diffuse;
    segments[1].Termination = renderer::ReferencePathTermination::HitSurface;
    segments[1].HitSourceId = SOURCE_RECEIVER;
    segments[1].OriginWorld = {-1, -1, 0};
    segments[1].EndWorld = {1, 1, 1};
    segments[1].HasHit = true;
    segments[1].IsDecisionResolved = true;

    // Segment 2: shadow ray spawned from segment 1, crossing in XY at a different 3D depth (z = 2).
    segments[2].Sequence = 2;
    segments[2].ParentSequence = 1;
    segments[2].ParentSourceId = SOURCE_RECEIVER;
    segments[2].ParentInteraction = renderer::ReferencePathInteractionKind::Diffuse;
    segments[2].Kind = renderer::ReferencePathSegmentKind::Shadow;
    segments[2].LightKind = renderer::ReferencePathLightKind::EmissiveTriangle;
    segments[2].EmitterSourceId = SOURCE_EMITTER;
    segments[2].Termination = renderer::ReferencePathTermination::Occluded;
    segments[2].HitSourceId = SOURCE_BLOCKER;
    segments[2].OriginWorld = {-1, 1, 2};
    segments[2].EndWorld = {1, -1, 2};
    segments[2].HasHit = true;
    segments[2].IsDecisionResolved = true;

    // Select shadow segment (2): parent (1) must be highlighted for provenance, segment 0 dimmed.
    editor::Rt1RayPathOverlayOptions options{};
    options.BoundWorldRevision = BOUND_WORLD_REVISION;
    options.CurrentWorldRevision = BOUND_WORLD_REVISION;
    options.ExpectedCaptureRevision = CAPTURE_REVISION;
    options.SelectedSegment = 2;
    const editor::Rt1RayPathOverlayResult overlayResult =
        editor::BuildRt1RayPathOverlay(result, {segments.GetData(), segments.GetSize()}, options);
    CHECK(overlayResult.IsStale == false);
    CHECK(overlayResult.HighlightedParentSegment == 1);
    REQUIRE(overlayResult.Overlay.Lines.size() >= 3);

    // Find the last three lines (segments 0, 1, 2 after frustum lines).
    const qsizetype count = overlayResult.Overlay.Lines.size();
    const editor::RayPathLine& line0 = overlayResult.Overlay.Lines.at(count - 3);
    const editor::RayPathLine& line1 = overlayResult.Overlay.Lines.at(count - 2);
    const editor::RayPathLine& line2 = overlayResult.Overlay.Lines.at(count - 1);
    CHECK(line2.WidthPixels > line1.WidthPixels);
    CHECK(line1.WidthPixels > line0.WidthPixels);
    CHECK(line0.Color.W < line2.Color.W);

    // Camera move keeps World revision unchanged -> overlay and selection stay valid.
    result.WorldToClip = {};
    CHECK(editor::IsRt1RayPathBindingCurrent(result, BOUND_WORLD_REVISION, BOUND_WORLD_REVISION, CAPTURE_REVISION) ==
          true);

    // Stale World revision clears the overlay completely.
    options.CurrentWorldRevision = BOUND_WORLD_REVISION + 1;
    const editor::Rt1RayPathOverlayResult staleResult =
        editor::BuildRt1RayPathOverlay(result, {segments.GetData(), segments.GetSize()}, options);
    CHECK(staleResult.IsStale == true);
    CHECK(staleResult.Overlay.Lines.isEmpty() == true);

    // Stale capture revision clears the overlay completely.
    options.CurrentWorldRevision = BOUND_WORLD_REVISION;
    options.ExpectedCaptureRevision = CAPTURE_REVISION + 1;
    const editor::Rt1RayPathOverlayResult staleCapture =
        editor::BuildRt1RayPathOverlay(result, {segments.GetData(), segments.GetSize()}, options);
    CHECK(staleCapture.IsStale == true);
    CHECK(staleCapture.Overlay.Lines.isEmpty() == true);
}

TEST_CASE("RT1 text formatter labels single-sample scope, depth limit and unresolved truncation",
          "[editor][rt1][ray-path-trace]")
{
    renderer::ReferencePathTraceResult result{};
    result.CaptureRevision = CAPTURE_REVISION;
    result.Seed = 42;
    result.PixelX = 3;
    result.PixelY = 7;
    result.Sample = 1;
    result.MaxDepth = 2;
    result.RecordedSegments = 1;
    result.TotalSegments = 3;
    result.DroppedSegments = 2;
    result.IsTruncated = true;
    result.PathTermination = renderer::ReferencePathTermination::DepthLimit;

    renderer::ReferencePathSegment segment{};
    segment.Sequence = 0;
    segment.Kind = renderer::ReferencePathSegmentKind::Primary;
    segment.Termination = renderer::ReferencePathTermination::DepthLimit;
    segment.IsDepthLimited = true;
    segment.IsDecisionResolved = true;
    segment.HasUnrecordedDescendant = true;

    const QString text = editor::FormatRt1RayPathText(result, {&segment, 1}, BOUND_WORLD_REVISION, 0, true, false);
    CHECK(text.contains(QStringLiteral("Scope: single sample")) == true);
    CHECK(text.contains(QStringLiteral("Capture rev: 3")) == true);
    CHECK(text.contains(QStringLiteral("World gen: 12")) == true);
    CHECK(text.contains(QStringLiteral("Seed: 42")) == true);
    CHECK(text.contains(QStringLiteral("unresolved")) == true);

    const QString staleText = editor::FormatRt1RayPathText(result, {&segment, 1}, BOUND_WORLD_REVISION, 0, true, true);
    CHECK(staleText.contains(QStringLiteral("STALE")) == true);

    // Non-truncated depth-limited guided text distinguishes transport depth limit from occlusion.
    result.IsTruncated = false;
    result.DroppedSegments = 0;
    result.TotalSegments = 1;
    const QString depthText = editor::FormatRt1RayPathText(result, {&segment, 1}, BOUND_WORLD_REVISION, 0, true, false);
    CHECK(depthText.contains(QStringLiteral("transport depth limit")) == true);
    CHECK(depthText.contains(QStringLiteral("not occlusion")) == true);
}
