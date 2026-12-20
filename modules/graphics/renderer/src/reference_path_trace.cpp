#include <ludus/graphics/renderer/reference_path_trace.hpp>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::graphics::renderer
{
namespace
{
using namespace foundation;
namespace math = foundation::math;

/// Positional/directional tolerance for paired record comparisons (world meters / unit direction).
constexpr float32 PAIR_DIFF_VECTOR_EPSILON = 1e-5F;
/// Distance tolerance for paired hit-distance comparisons (world meters).
constexpr float32 PAIR_DIFF_DISTANCE_EPSILON = 1e-5F;

[[nodiscard]] bool AreVectorsClose(math::Vector3 first, math::Vector3 second, float32 epsilon) noexcept
{
    return math::Abs(first.X - second.X) <= epsilon && math::Abs(first.Y - second.Y) <= epsilon &&
           math::Abs(first.Z - second.Z) <= epsilon;
}

[[nodiscard]] bool MatchesFilter(const ReferencePathSegment& segment, const ReferencePathFilter& filter) noexcept
{
    if (filter.HasSegmentKind == true && segment.Kind != filter.SegmentKind)
    {
        return false;
    }
    if (filter.HasInteractionKind == true && segment.ParentInteraction != filter.InteractionKind &&
        segment.HitInteraction != filter.InteractionKind)
    {
        return false;
    }
    if (filter.HasEmitterSourceId == true && segment.EmitterSourceId != filter.EmitterSourceId)
    {
        return false;
    }
    if (filter.HasSurfaceSourceId == true && segment.HitSourceId != filter.SurfaceSourceId &&
        segment.ParentSourceId != filter.SurfaceSourceId)
    {
        return false;
    }
    return true;
}

[[nodiscard]] bool IsSegmentUnresolvedForFilter(const ReferencePathSegment& segment,
                                                const ReferencePathFilter& filter) noexcept
{
    if (segment.IsDecisionResolved == false || segment.Termination == ReferencePathTermination::Truncated)
    {
        return true;
    }
    if (filter.HasEmitterSourceId == true && segment.HasUnrecordedDescendant == true &&
        segment.Kind != ReferencePathSegmentKind::Shadow && segment.EmitterSourceId == 0)
    {
        return true;
    }
    return false;
}
} // namespace

void FilterReferencePathSegments(BorrowedView<const ReferencePathSegment> segments,
                                 bool isTruncated,
                                 const ReferencePathFilter& filter,
                                 BorrowedView<usize> outMatchedIndices,
                                 ReferencePathFilterResult& outResult) noexcept
{
    const uint64 startedTicks = time::NowTicks();
    ReferencePathFilterResult result{};
    for (usize index = 0; index < segments.GetSize(); ++index)
    {
        const ReferencePathSegment& segment = segments.GetDataOrNull()[index];
        if (isTruncated == true && IsSegmentUnresolvedForFilter(segment, filter) == true)
        {
            ++result.UnresolvedTruncatedCount;
            continue;
        }
        if (MatchesFilter(segment, filter) == true)
        {
            if (result.WrittenCount < outMatchedIndices.GetSize() && outMatchedIndices.GetDataOrNull() != nullptr)
            {
                outMatchedIndices.GetDataOrNull()[result.WrittenCount] = index;
                ++result.WrittenCount;
            }
            ++result.MatchCount;
        }
    }
    result.ExtraBytes = result.WrittenCount * sizeof(usize);
    const uint64 finishedTicks = time::NowTicks();
    result.LookupNanoseconds = finishedTicks >= startedTicks ? (finishedTicks - startedTicks) : 0;
    outResult = result;
}

void CompareReferencePathRecords(const ReferencePathTraceResult& first,
                                 BorrowedView<const ReferencePathSegment> firstSegments,
                                 const ReferencePathTraceResult& second,
                                 BorrowedView<const ReferencePathSegment> secondSegments,
                                 ReferencePathPairDiff& outDiff) noexcept
{
    ReferencePathPairDiff diff{};
    const usize sharedCount = math::Min(firstSegments.GetSize(), secondSegments.GetSize());
    for (usize index = 0; index < sharedCount; ++index)
    {
        const ReferencePathSegment& left = firstSegments.GetDataOrNull()[index];
        const ReferencePathSegment& right = secondSegments.GetDataOrNull()[index];
        if (left.IsDecisionResolved == false || right.IsDecisionResolved == false ||
            left.Termination == ReferencePathTermination::Truncated ||
            right.Termination == ReferencePathTermination::Truncated)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsUnresolvedDueToTruncation = true;
            diff.Reason = ReferencePathDiffReason::Truncated;
            outDiff = diff;
            return;
        }
        if (left.Kind != right.Kind)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::SegmentKindChanged;
            outDiff = diff;
            return;
        }
        if (AreVectorsClose(left.OriginWorld, right.OriginWorld, PAIR_DIFF_VECTOR_EPSILON) == false ||
            AreVectorsClose(left.DirectionWorld, right.DirectionWorld, PAIR_DIFF_VECTOR_EPSILON) == false)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::RayDirectionChanged;
            outDiff = diff;
            return;
        }
        if (left.Kind == ReferencePathSegmentKind::Shadow &&
            ((left.Termination == ReferencePathTermination::Visible &&
              right.Termination == ReferencePathTermination::Occluded) ||
             (left.Termination == ReferencePathTermination::Occluded &&
              right.Termination == ReferencePathTermination::Visible)))
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::VisibilityChanged;
            outDiff = diff;
            return;
        }
        if (left.IsDepthLimited != right.IsDepthLimited)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::DepthLimitChanged;
            outDiff = diff;
            return;
        }
        if (left.HasHit != right.HasHit || left.HitSourceId != right.HitSourceId ||
            left.HitInstance != right.HitInstance || left.HitPrimitive != right.HitPrimitive)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::HitSourceChanged;
            outDiff = diff;
            return;
        }
        if (math::Abs(left.HitDistanceWorld - right.HitDistanceWorld) > PAIR_DIFF_DISTANCE_EPSILON)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::HitDistanceChanged;
            outDiff = diff;
            return;
        }
        if (left.Termination != right.Termination)
        {
            diff.SharedPrefixCount = index;
            diff.HasSharedPrefix = index > 0;
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = index;
            diff.Reason = ReferencePathDiffReason::TerminationChanged;
            outDiff = diff;
            return;
        }
    }
    diff.SharedPrefixCount = sharedCount;
    diff.HasSharedPrefix = sharedCount > 0;
    if (firstSegments.GetSize() != secondSegments.GetSize())
    {
        if (first.IsTruncated == true || second.IsTruncated == true || first.IsCancelled == true ||
            second.IsCancelled == true)
        {
            diff.IsUnresolvedDueToTruncation = true;
            diff.Reason = ReferencePathDiffReason::Truncated;
        }
        else
        {
            diff.IsFirstDifferenceResolved = true;
            diff.FirstDifferingIndex = sharedCount;
            diff.Reason = (first.PathTermination == ReferencePathTermination::DepthLimit ||
                           second.PathTermination == ReferencePathTermination::DepthLimit)
                              ? ReferencePathDiffReason::DepthLimitChanged
                              : ReferencePathDiffReason::TerminationChanged;
        }
        outDiff = diff;
        return;
    }
    if (first.IsTruncated == true || second.IsTruncated == true || first.IsCancelled == true ||
        second.IsCancelled == true)
    {
        diff.IsUnresolvedDueToTruncation = true;
        diff.Reason = ReferencePathDiffReason::Truncated;
        outDiff = diff;
        return;
    }
    if (first.PathTermination != second.PathTermination)
    {
        diff.IsFirstDifferenceResolved = true;
        diff.Reason = (first.PathTermination == ReferencePathTermination::DepthLimit ||
                       second.PathTermination == ReferencePathTermination::DepthLimit)
                          ? ReferencePathDiffReason::DepthLimitChanged
                          : ReferencePathDiffReason::TerminationChanged;
        outDiff = diff;
        return;
    }
    diff.Reason = ReferencePathDiffReason::Identical;
    outDiff = diff;
}

const char* GetReferencePathSegmentKindName(ReferencePathSegmentKind kind) noexcept
{
    switch (kind)
    {
        case ReferencePathSegmentKind::Primary:
            return "Primary";
        case ReferencePathSegmentKind::Shadow:
            return "Shadow";
        case ReferencePathSegmentKind::Continuation:
            return "Continuation";
    }
    return "Unknown";
}

const char* GetReferencePathInteractionKindName(ReferencePathInteractionKind kind) noexcept
{
    switch (kind)
    {
        case ReferencePathInteractionKind::None:
            return "None";
        case ReferencePathInteractionKind::Diffuse:
            return "Diffuse";
        case ReferencePathInteractionKind::Glossy:
            return "Glossy";
        case ReferencePathInteractionKind::SpecularReflection:
            return "Specular reflection";
        case ReferencePathInteractionKind::SpecularTransmission:
            return "Specular transmission";
        case ReferencePathInteractionKind::Emission:
            return "Emission";
    }
    return "Unknown";
}

const char* GetReferencePathTerminationName(ReferencePathTermination termination) noexcept
{
    switch (termination)
    {
        case ReferencePathTermination::None:
            return "None";
        case ReferencePathTermination::HitSurface:
            return "Hit surface";
        case ReferencePathTermination::MissEnvironment:
            return "Miss (environment)";
        case ReferencePathTermination::Visible:
            return "Visible (clear)";
        case ReferencePathTermination::Occluded:
            return "Occluded (blocked)";
        case ReferencePathTermination::DepthLimit:
            return "Depth limit";
        case ReferencePathTermination::BackFaceCull:
            return "Back-face cull";
        case ReferencePathTermination::RussianRoulette:
            return "Russian roulette";
        case ReferencePathTermination::NullBsdf:
            return "Null BSDF sample";
        case ReferencePathTermination::ZeroThroughput:
            return "Zero throughput";
        case ReferencePathTermination::Invalid:
            return "Invalid";
        case ReferencePathTermination::Truncated:
            return "Truncated (unresolved)";
    }
    return "Unknown";
}

const char* GetReferencePathLightKindName(ReferencePathLightKind lightKind) noexcept
{
    switch (lightKind)
    {
        case ReferencePathLightKind::None:
            return "None";
        case ReferencePathLightKind::Analytic:
            return "Analytic light";
        case ReferencePathLightKind::EmissiveTriangle:
            return "Emissive triangle";
        case ReferencePathLightKind::Environment:
            return "Environment";
    }
    return "Unknown";
}

const char* GetReferencePathDiffReasonName(ReferencePathDiffReason reason) noexcept
{
    switch (reason)
    {
        case ReferencePathDiffReason::None:
            return "None";
        case ReferencePathDiffReason::Identical:
            return "Identical";
        case ReferencePathDiffReason::SegmentKindChanged:
            return "Segment kind changed";
        case ReferencePathDiffReason::RayDirectionChanged:
            return "Ray direction changed";
        case ReferencePathDiffReason::HitSourceChanged:
            return "Hit source changed";
        case ReferencePathDiffReason::HitDistanceChanged:
            return "Hit distance changed";
        case ReferencePathDiffReason::VisibilityChanged:
            return "Visibility changed";
        case ReferencePathDiffReason::TerminationChanged:
            return "Termination changed";
        case ReferencePathDiffReason::DepthLimitChanged:
            return "Depth limit changed";
        case ReferencePathDiffReason::Truncated:
            return "Truncated (unresolved)";
    }
    return "Unknown";
}
} // namespace ludus::graphics::renderer
