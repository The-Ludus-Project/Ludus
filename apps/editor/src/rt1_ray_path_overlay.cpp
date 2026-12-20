#include "internal/rt1_ray_path_overlay.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace renderer = graphics::renderer;

/// Nine significant digits preserve IEEE binary32 values in text comparisons against SDK replay.
constexpr int32 VALUE_PRECISION = 9;
constexpr float32 SELECTED_WIDTH_PIXELS = 4.0F;
constexpr float32 PARENT_WIDTH_PIXELS = 3.0F;
constexpr float32 NORMAL_WIDTH_PIXELS = 2.0F;
constexpr float32 TRUNCATED_WIDTH_PIXELS = 1.0F;
constexpr float32 DIMMED_ALPHA = 0.25F;
constexpr float32 TRUNCATED_ALPHA = 0.45F;
constexpr usize FRUSTUM_CORNER_COUNT = 4;

constexpr math::Vector4 COLOR_PRIMARY{0.25F, 0.78F, 1.0F, 1.0F};
constexpr math::Vector4 COLOR_CONTINUATION{0.35F, 0.90F, 0.55F, 1.0F};
constexpr math::Vector4 COLOR_SHADOW_VISIBLE{1.0F, 0.88F, 0.25F, 1.0F};
constexpr math::Vector4 COLOR_SHADOW_OCCLUDED{1.0F, 0.30F, 0.25F, 1.0F};
constexpr math::Vector4 COLOR_DEPTH_LIMIT{0.92F, 0.48F, 0.98F, 1.0F};
constexpr math::Vector4 COLOR_TRUNCATED{0.70F, 0.70F, 0.75F, TRUNCATED_ALPHA};
constexpr math::Vector4 COLOR_SELECTED{1.0F, 1.0F, 1.0F, 1.0F};
constexpr math::Vector4 COLOR_PARENT_PROVENANCE{0.40F, 0.95F, 1.0F, 0.95F};
constexpr math::Vector4 COLOR_FRUSTUM{0.65F, 0.68F, 0.75F, 0.55F};

void AppendLine(RayPathOverlay& inoutOverlay,
                math::Vector3 startWorld,
                math::Vector3 endWorld,
                math::Vector4 color,
                float32 widthPixels)
{
    if (static_cast<usize>(inoutOverlay.Lines.size()) >= MAX_RAY_PATH_LINES)
    {
        ++inoutOverlay.DroppedLines;
        return;
    }
    inoutOverlay.Lines.append({startWorld, endWorld, color, widthPixels});
}

math::Vector4 ChooseSegmentColor(const renderer::ReferencePathSegment& segment) noexcept
{
    if (segment.IsDecisionResolved == false || segment.Termination == renderer::ReferencePathTermination::Truncated)
    {
        return COLOR_TRUNCATED;
    }
    if (segment.IsDepthLimited == true || segment.Termination == renderer::ReferencePathTermination::DepthLimit)
    {
        return COLOR_DEPTH_LIMIT;
    }
    if (segment.Kind == renderer::ReferencePathSegmentKind::Shadow)
    {
        return segment.Termination == renderer::ReferencePathTermination::Visible ? COLOR_SHADOW_VISIBLE
                                                                                  : COLOR_SHADOW_OCCLUDED;
    }
    if (segment.Kind == renderer::ReferencePathSegmentKind::Continuation)
    {
        return COLOR_CONTINUATION;
    }
    return COLOR_PRIMARY;
}

bool ContainsIndex(BorrowedView<const usize> indices, usize value) noexcept
{
    if (indices.GetDataOrNull() == nullptr)
    {
        return false;
    }
    for (usize i = 0; i < indices.GetSize(); ++i)
    {
        if (indices.GetDataOrNull()[i] == value)
        {
            return true;
        }
    }
    return false;
}

void AppendFrozenFrustum(RayPathOverlay& inoutOverlay, const math::Matrix4& worldToClip)
{
    math::Matrix4 clipToWorld;
    if (math::TryInverse(worldToClip, clipToWorld) != math::MathStatus::Success)
    {
        return;
    }
    const StaticArray<math::Vector2, FRUSTUM_CORNER_COUNT> clipCorners{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
    StaticArray<math::Vector3, FRUSTUM_CORNER_COUNT> nearPoints{};
    StaticArray<math::Vector3, FRUSTUM_CORNER_COUNT> midPoints{};
    for (usize i = 0; i < FRUSTUM_CORNER_COUNT; ++i)
    {
        const math::Vector4 nearClip{clipCorners[i].X, clipCorners[i].Y, 0.0F, 1.0F};
        const math::Vector4 farClip{clipCorners[i].X, clipCorners[i].Y, 0.5F, 1.0F};
        const math::Vector4 nearHomogeneous = clipToWorld * nearClip;
        const math::Vector4 farHomogeneous = clipToWorld * farClip;
        if (nearHomogeneous.W == 0 || farHomogeneous.W == 0)
        {
            return;
        }
        nearPoints[i] = {nearHomogeneous.X / nearHomogeneous.W,
                         nearHomogeneous.Y / nearHomogeneous.W,
                         nearHomogeneous.Z / nearHomogeneous.W};
        midPoints[i] = {farHomogeneous.X / farHomogeneous.W,
                        farHomogeneous.Y / farHomogeneous.W,
                        farHomogeneous.Z / farHomogeneous.W};
    }
    for (usize i = 0; i < FRUSTUM_CORNER_COUNT; ++i)
    {
        const usize next = (i + 1) % FRUSTUM_CORNER_COUNT;
        AppendLine(inoutOverlay, nearPoints[i], nearPoints[next], COLOR_FRUSTUM, TRUNCATED_WIDTH_PIXELS);
        AppendLine(inoutOverlay, midPoints[i], midPoints[next], COLOR_FRUSTUM, TRUNCATED_WIDTH_PIXELS);
        AppendLine(inoutOverlay, nearPoints[i], midPoints[i], COLOR_FRUSTUM, TRUNCATED_WIDTH_PIXELS);
    }
}

QString FormatVector(math::Vector3 value)
{
    return QStringLiteral("(%1, %2, %3)")
        .arg(static_cast<float64>(value.X), 0, 'g', VALUE_PRECISION)
        .arg(static_cast<float64>(value.Y), 0, 'g', VALUE_PRECISION)
        .arg(static_cast<float64>(value.Z), 0, 'g', VALUE_PRECISION);
}

int32 FindParentArrayIndex(BorrowedView<const renderer::ReferencePathSegment> segments, uint32 parentSequence) noexcept
{
    if (parentSequence == renderer::REFERENCE_PATH_NO_INDEX)
    {
        return -1;
    }
    for (usize i = 0; i < segments.GetSize(); ++i)
    {
        if (segments.GetDataOrNull()[i].Sequence == parentSequence)
        {
            return static_cast<int32>(i);
        }
    }
    return -1;
}
} // namespace

bool IsRt1RayPathBindingCurrent(const renderer::ReferencePathTraceResult& result,
                                uint64 boundWorldRevision,
                                uint64 currentWorldRevision,
                                uint64 expectedCaptureRevision) noexcept
{
    if (boundWorldRevision != currentWorldRevision)
    {
        return false;
    }
    if (expectedCaptureRevision != 0 && result.CaptureRevision != expectedCaptureRevision)
    {
        return false;
    }
    return true;
}

Rt1RayPathOverlayResult BuildRt1RayPathOverlay(const renderer::ReferencePathTraceResult& result,
                                               BorrowedView<const renderer::ReferencePathSegment> segments,
                                               const Rt1RayPathOverlayOptions& options)
{
    Rt1RayPathOverlayResult output;
    if (IsRt1RayPathBindingCurrent(result,
                                   options.BoundWorldRevision,
                                   options.CurrentWorldRevision,
                                   options.ExpectedCaptureRevision) == false)
    {
        output.IsStale = true;
        return output;
    }
    output.Overlay.IsXRay = options.IsXRay;
    output.Overlay.ShouldPrefilterStrokes = options.ShouldPrefilterStrokes;
    AppendFrozenFrustum(output.Overlay, result.WorldToClip);

    const bool hasSelection =
        options.SelectedSegment >= 0 && static_cast<usize>(options.SelectedSegment) < segments.GetSize();
    int32 parentIndex = -1;
    if (hasSelection == true)
    {
        parentIndex =
            FindParentArrayIndex(segments,
                                 segments.GetDataOrNull()[static_cast<usize>(options.SelectedSegment)].ParentSequence);
        output.HighlightedParentSegment = parentIndex;
    }

    for (usize i = 0; i < segments.GetSize(); ++i)
    {
        if (options.HasFilter == true && ContainsIndex(options.VisibleIndices, i) == false &&
            static_cast<int32>(i) != options.SelectedSegment && static_cast<int32>(i) != parentIndex)
        {
            continue;
        }
        const renderer::ReferencePathSegment& segment = segments.GetDataOrNull()[i];
        math::Vector4 color = ChooseSegmentColor(segment);
        float32 width = (segment.IsDecisionResolved == false || result.IsTruncated == true) ? TRUNCATED_WIDTH_PIXELS
                                                                                            : NORMAL_WIDTH_PIXELS;
        if (hasSelection == true)
        {
            if (static_cast<int32>(i) == options.SelectedSegment)
            {
                color = COLOR_SELECTED;
                width = SELECTED_WIDTH_PIXELS;
            }
            else if (static_cast<int32>(i) == parentIndex)
            {
                color = COLOR_PARENT_PROVENANCE;
                width = PARENT_WIDTH_PIXELS;
            }
            else
            {
                color.W *= DIMMED_ALPHA;
            }
        }
        AppendLine(output.Overlay, segment.OriginWorld, segment.EndWorld, color, width);
    }
    return output;
}

QString DescribeRt1RayPathSegment(const renderer::ReferencePathSegment& segment)
{
    const QString kind = QString::fromUtf8(renderer::GetReferencePathSegmentKindName(segment.Kind));
    const QString termination = QString::fromUtf8(renderer::GetReferencePathTerminationName(segment.Termination));
    if (segment.HasUnrecordedDescendant == true)
    {
        return QStringLiteral("#%1 [d=%2] %3 · %4 (descendant truncated)")
            .arg(segment.Sequence)
            .arg(segment.Depth)
            .arg(kind, termination);
    }
    return QStringLiteral("#%1 [d=%2] %3 · %4").arg(segment.Sequence).arg(segment.Depth).arg(kind, termination);
}

QString FormatRt1RayPathText(const renderer::ReferencePathTraceResult& result,
                             BorrowedView<const renderer::ReferencePathSegment> segments,
                             uint64 boundWorldRevision,
                             int32 selectedIndex,
                             bool isGuidedExplanation,
                             bool isStale,
                             const renderer::ReferencePathFilterResult* filterResultOrNull)
{
    QStringList lines;
    if (isStale == true)
    {
        lines.append(QStringLiteral("STALE: World or capture revision changed; overlay cleared. Re-trace before "
                                    "attributing visibility or lighting."));
    }
    lines.append(QStringLiteral("Scope: single sample (this record describes one addressed sample only, "
                                "not the accumulated pixel mean)."));
    lines.append(QStringLiteral("Capture rev: %1 · World gen: %2 · Seed: %3 · Pixel: (%4, %5) · Sample: %6")
                     .arg(result.CaptureRevision)
                     .arg(boundWorldRevision)
                     .arg(result.Seed)
                     .arg(result.PixelX)
                     .arg(result.PixelY)
                     .arg(result.Sample));
    lines.append(QStringLiteral("MaxDepth: %1 · RouletteDepth: %2 · CenterRays: %3 · Sampler v%4")
                     .arg(result.MaxDepth)
                     .arg(result.RouletteDepth)
                     .arg(result.IsCenterRays == true ? QStringLiteral("true") : QStringLiteral("false"))
                     .arg(result.SamplerVersion));
    lines.append(QStringLiteral("Records: %1 / %2 (dropped: %3) · %4 bytes · %5 ns · Truncated: %6 · Cancelled: %7")
                     .arg(result.RecordedSegments)
                     .arg(result.TotalSegments)
                     .arg(result.DroppedSegments)
                     .arg(result.RetainedBytes)
                     .arg(result.ElapsedNanoseconds)
                     .arg(result.IsTruncated == true ? QStringLiteral("true") : QStringLiteral("false"))
                     .arg(result.IsCancelled == true ? QStringLiteral("true") : QStringLiteral("false")));
    lines.append(QStringLiteral("Path termination: %1 · Emission: %2 · Direct: %3 · Indirect: %4")
                     .arg(QString::fromUtf8(renderer::GetReferencePathTerminationName(result.PathTermination)),
                          FormatVector(result.Emission),
                          FormatVector(result.Direct),
                          FormatVector(result.Indirect)));

    if (filterResultOrNull != nullptr)
    {
        lines.append(QStringLiteral("Filter: %1 matches (%2 shown) · %3 unresolved truncated · %4 extra bytes · %5 ns")
                         .arg(filterResultOrNull->MatchCount)
                         .arg(filterResultOrNull->WrittenCount)
                         .arg(filterResultOrNull->UnresolvedTruncatedCount)
                         .arg(filterResultOrNull->ExtraBytes)
                         .arg(filterResultOrNull->LookupNanoseconds));
    }

    if (isGuidedExplanation == true && isStale == false)
    {
        if (result.IsTruncated == true || result.IsCancelled == true)
        {
            lines.append(
                QStringLiteral(
                    "Guided diagnosis: record truncated before completion; showing available prefix of %1 segment(s). "
                    "Diagnosis remains open / unresolved.")
                    .arg(result.RecordedSegments));
        }
        else if (selectedIndex >= 0 && static_cast<usize>(selectedIndex) < segments.GetSize())
        {
            const renderer::ReferencePathSegment& selected =
                segments.GetDataOrNull()[static_cast<usize>(selectedIndex)];
            const QString kind = QString::fromUtf8(renderer::GetReferencePathSegmentKindName(selected.Kind));
            const QString termination =
                QString::fromUtf8(renderer::GetReferencePathTerminationName(selected.Termination));
            if (selected.IsDepthLimited == true)
            {
                lines.append(QStringLiteral("Guided diagnosis: start at pixel (%1, %2) -> inspect segment #%3 (%4). "
                                            "Stopped by transport depth limit (MaxDepth=%5), not occlusion.")
                                 .arg(result.PixelX)
                                 .arg(result.PixelY)
                                 .arg(selected.Sequence)
                                 .arg(kind)
                                 .arg(result.MaxDepth));
            }
            else
            {
                lines.append(QStringLiteral("Guided diagnosis: start at pixel (%1, %2) -> inspect segment #%3 (%4) -> "
                                            "outcome: %5 (HitSourceId=%6, ParentSeq=%7, ParentInteraction=%8).")
                                 .arg(result.PixelX)
                                 .arg(result.PixelY)
                                 .arg(selected.Sequence)
                                 .arg(kind, termination)
                                 .arg(selected.HitSourceId)
                                 .arg(selected.ParentSequence == renderer::REFERENCE_PATH_NO_INDEX
                                          ? QStringLiteral("none")
                                          : QString::number(selected.ParentSequence))
                                 .arg(QString::fromUtf8(
                                     renderer::GetReferencePathInteractionKindName(selected.ParentInteraction))));
            }
        }
    }

    if (selectedIndex >= 0 && static_cast<usize>(selectedIndex) < segments.GetSize())
    {
        const renderer::ReferencePathSegment& segment = segments.GetDataOrNull()[static_cast<usize>(selectedIndex)];
        lines.append(QStringLiteral("--- Selected segment #%1 ---").arg(segment.Sequence));
        lines.append(QStringLiteral("Kind: %1 · Depth: %2 · Termination: %3 · Resolved: %4 · DepthLimited: %5")
                         .arg(QString::fromUtf8(renderer::GetReferencePathSegmentKindName(segment.Kind)))
                         .arg(segment.Depth)
                         .arg(QString::fromUtf8(renderer::GetReferencePathTerminationName(segment.Termination)),
                              segment.IsDecisionResolved == true ? QStringLiteral("true") : QStringLiteral("false"),
                              segment.IsDepthLimited == true ? QStringLiteral("true") : QStringLiteral("false")));
        lines.append(QStringLiteral("Origin: %1 · Direction: %2")
                         .arg(FormatVector(segment.OriginWorld), FormatVector(segment.DirectionWorld)));
        lines.append(QStringLiteral("Interval: [%1, %2] m · HitDistance: %3 m · End: %4")
                         .arg(static_cast<float64>(segment.MinDistanceWorld), 0, 'g', VALUE_PRECISION)
                         .arg(static_cast<float64>(segment.MaxDistanceWorld), 0, 'g', VALUE_PRECISION)
                         .arg(static_cast<float64>(segment.HitDistanceWorld), 0, 'g', VALUE_PRECISION)
                         .arg(FormatVector(segment.EndWorld)));
        lines.append(
            QStringLiteral("HitSourceId: %1 · Instance: %2 · Primitive: %3 · Interaction: %4")
                .arg(segment.HitSourceId)
                .arg(segment.HitInstance == renderer::REFERENCE_PATH_NO_INDEX ? QStringLiteral("none")
                                                                              : QString::number(segment.HitInstance))
                .arg(segment.HitPrimitive == renderer::REFERENCE_PATH_NO_INDEX ? QStringLiteral("none")
                                                                               : QString::number(segment.HitPrimitive))
                .arg(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(segment.HitInteraction))));
        lines.append(
            QStringLiteral("ParentSeq: %1 · ParentSourceId: %2 · ParentInteraction: %3")
                .arg(segment.ParentSequence == renderer::REFERENCE_PATH_NO_INDEX
                         ? QStringLiteral("none")
                         : QString::number(segment.ParentSequence))
                .arg(segment.ParentSourceId)
                .arg(QString::fromUtf8(renderer::GetReferencePathInteractionKindName(segment.ParentInteraction))));
        lines.append(QStringLiteral("LightKind: %1 · EmitterSourceId: %2 · EmitterIndex: %3 · Radiance: %4")
                         .arg(QString::fromUtf8(renderer::GetReferencePathLightKindName(segment.LightKind)))
                         .arg(segment.EmitterSourceId)
                         .arg(segment.EmitterIndex == renderer::REFERENCE_PATH_NO_INDEX
                                  ? QStringLiteral("none")
                                  : QString::number(segment.EmitterIndex))
                         .arg(FormatVector(segment.PendingRadiance)));
    }
    return lines.join(QLatin1Char('\n'));
}
} // namespace ludus::editor
