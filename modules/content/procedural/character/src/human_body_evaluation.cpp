// Evaluation, measurement and validation of an H1 shaped body.
//
// Thanks to Tomas Moller and Ben Trumbore, "Fast, Minimum Storage Ray-Triangle Intersection", Journal of Graphics
// Tools 2(1), 1997, pp. 21-28, https://doi.org/10.1080/10867651.1997.10487468. Their barycentric ray/triangle test is
// adapted here to edge segments: two triangles intersect when an edge of one crosses the interior of the other.
// Coplanar contact is not reported. Thanks also to Matthew Loper, Naureen Mahmood, Javier Romero, Gerard Pons-Moll
// and Michael J. Black, "SMPL: A Skinned Multi-Person Linear Model", SIGGRAPH Asia 2015,
// https://smpl.is.tue.mpg.de/: the additive identity displacements and joint guides that follow the shape inform the
// evaluation below, which uses authored targets and correctives rather than a learned model.

#include "internal/human_body_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;

constexpr uint64 PAIR_SHIFT = 32;
constexpr uint64 PAIR_MASK = 0xFFFFFFFFU;
/// Below this |det| in cubic metres an edge is treated as parallel to the triangle.
constexpr float64 MIN_DETERMINANT_CUBIC_METRES = 1e-15;
constexpr usize MAX_ELEMENT_VERTICES = 6;
/// Horizontal slabs of the self-intersection broad phase.
constexpr usize INTERSECTION_BINS = 64;

struct Box final
{
    Vector3d Minimum;
    Vector3d Maximum;
};

using ElementVertices = StaticArray<uint32, MAX_ELEMENT_VERTICES>;

void ApplyOffsets(const Array<ShapeOffset>& offsets,
                  usize begin,
                  usize end,
                  float64 weight,
                  Array<Vector3d>& inoutPositions) noexcept
{
    for (usize i = begin; i < end; ++i)
    {
        inoutPositions[offsets[i].Index] = inoutPositions[offsets[i].Index] + (offsets[i].Offset * weight);
    }
}

Vector3d ComputeNormal(const Array<Vector3d>& points, const Triangle& face) noexcept
{
    return Cross(points[face[1]] - points[face[0]], points[face[2]] - points[face[0]]);
}

struct Segment final
{
    Vector3d Start;
    Vector3d End;
};

bool DoesSegmentCrossTriangle(const Segment& segment, const Array<Vector3d>& points, const Triangle& face) noexcept
{
    const Vector3d& start = segment.Start;
    const Vector3d& a = points[face[0]];
    const Vector3d& b = points[face[1]];
    const Vector3d& c = points[face[2]];
    const Vector3d direction = segment.End - start;
    const Vector3d edgeA = b - a;
    const Vector3d edgeB = c - a;
    const Vector3d h = Cross(direction, edgeB);
    const float64 determinant = Dot(edgeA, h);
    if (Abs(determinant) < MIN_DETERMINANT_CUBIC_METRES)
    {
        return false;
    }
    const float64 inverse = 1 / determinant;
    const Vector3d s = start - a;
    const float64 u = inverse * Dot(s, h);
    if (u < 0 || u > 1)
    {
        return false;
    }
    const Vector3d q = Cross(s, edgeA);
    const float64 v = inverse * Dot(direction, q);
    if (v < 0 || u + v > 1)
    {
        return false;
    }
    const float64 t = inverse * Dot(edgeB, q);
    return t > 0 && t < 1;
}

// Callers test both orders, so a swapped pair checks the other half of the symmetric test.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool DoesEdgeCrossFace(const Array<Vector3d>& points, const Triangle& edges, const Triangle& face) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    for (usize i = 0; i < CORNERS; ++i)
    {
        const Segment segment{ .Start = points[edges[i]], .End = points[edges[(i + 1) % CORNERS]] };
        if (DoesSegmentCrossTriangle(segment, points, face) == true)
        {
            return true;
        }
    }
    return false;
}

bool DoTrianglesIntersect(const Array<Vector3d>& points, const Triangle& first, const Triangle& second) noexcept
{
    return DoesEdgeCrossFace(points, first, second) == true || DoesEdgeCrossFace(points, second, first) == true;
}

bool DoFacesShareVertex(const Triangle& first, const Triangle& second) noexcept
{
    for (uint32 a : first)
    {
        for (uint32 b : second)
        {
            if (a == b)
            {
                return true;
            }
        }
    }
    return false;
}

usize FindBin(float64 y, float64 minimum, float64 scale) noexcept
{
    return Min(static_cast<usize>(Max((y - minimum) * scale, 0.0)), INTERSECTION_BINS - 1);
}

// Intersecting pairs of triangles without a shared vertex, each encoded as (first << 32) | second with first <
// second. Faces are bucketed into horizontal slabs by their Y extent; a pair is tested only in the lowest slab both
// faces overlap, so each candidate pair is tested once. Pair order follows the slabs, not the face indices.
bool TryFindIntersections(const Array<Vector3d>& points, const Array<Triangle>& faces, Array<uint64>& outPairs) noexcept
{
    outPairs.Clear();
    Array<Box> boxes;
    Array<usize> firstBins;
    Array<usize> binStarts;
    Array<uint32> binFaces;
    if (boxes.TryResize(faces.GetSize()) == false || firstBins.TryResize(faces.GetSize()) == false ||
        binStarts.TryResize(INTERSECTION_BINS + 1) == false)
    {
        return false;
    }
    for (usize& start : binStarts)
    {
        start = 0;
    }
    float64 low = points[0].Y;
    float64 high = low;
    for (const Vector3d& point : points)
    {
        low = Min(low, point.Y);
        high = Max(high, point.Y);
    }
    const float64 scale = high > low ? static_cast<float64>(INTERSECTION_BINS) / (high - low) : 0;
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        Box& box = boxes[i];
        box.Minimum = points[faces[i][0]];
        box.Maximum = box.Minimum;
        for (uint32 corner : faces[i])
        {
            box.Minimum = {Min(box.Minimum.X, points[corner].X),
                           Min(box.Minimum.Y, points[corner].Y),
                           Min(box.Minimum.Z, points[corner].Z)};
            box.Maximum = {Max(box.Maximum.X, points[corner].X),
                           Max(box.Maximum.Y, points[corner].Y),
                           Max(box.Maximum.Z, points[corner].Z)};
        }
        firstBins[i] = FindBin(box.Minimum.Y, low, scale);
        for (usize b = firstBins[i]; b <= FindBin(box.Maximum.Y, low, scale); ++b)
        {
            ++binStarts[b + 1];
        }
    }
    for (usize b = 0; b < INTERSECTION_BINS; ++b)
    {
        binStarts[b + 1] += binStarts[b];
    }
    if (binFaces.TryResize(binStarts[INTERSECTION_BINS]) == false)
    {
        return false;
    }
    Array<usize> fill;
    if (fill.TryAddRange({binStarts.GetData(), INTERSECTION_BINS}) == false)
    {
        return false;
    }
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        for (usize b = firstBins[i]; b <= FindBin(boxes[i].Maximum.Y, low, scale); ++b)
        {
            binFaces[fill[b]++] = static_cast<uint32>(i);
        }
    }
    for (usize bin = 0; bin < INTERSECTION_BINS; ++bin)
    {
        for (usize p = binStarts[bin]; p < binStarts[bin + 1]; ++p)
        {
            for (usize q = p + 1; q < binStarts[bin + 1]; ++q)
            {
                const uint32 i = binFaces[p];
                const uint32 j = binFaces[q];
                const Box& a = boxes[i];
                const Box& b = boxes[j];
                if (Max(firstBins[i], firstBins[j]) != bin || a.Maximum.X < b.Minimum.X || b.Maximum.X < a.Minimum.X ||
                    a.Maximum.Y < b.Minimum.Y || b.Maximum.Y < a.Minimum.Y || a.Maximum.Z < b.Minimum.Z ||
                    b.Maximum.Z < a.Minimum.Z || DoFacesShareVertex(faces[i], faces[j]) == true ||
                    DoTrianglesIntersect(points, faces[i], faces[j]) == false)
                {
                    continue;
                }
                if (outPairs.TryAdd((static_cast<uint64>(i) << PAIR_SHIFT) | j) == false)
                {
                    return false;
                }
            }
        }
    }
    return true;
}

// The nearest neutral vertices to a guide, by squared distance and then vertex index.
StaticArray<uint32, GUIDE_ANCHOR_VERTICES> FindGuideAnchors(const BodyModel& model, usize guide) noexcept
{
    StaticArray<uint32, GUIDE_ANCHOR_VERTICES> anchors{};
    StaticArray<float64, GUIDE_ANCHOR_VERTICES> distances{};
    usize count = 0;
    for (usize v = 0; v < model.Points.GetSize(); ++v)
    {
        const Vector3d delta = model.Points[v] - model.Guides[guide];
        const float64 distance = Dot(delta, delta);
        usize slot = count;
        while (slot > 0 && distances[slot - 1] > distance)
        {
            --slot;
        }
        if (slot >= GUIDE_ANCHOR_VERTICES)
        {
            continue;
        }
        for (usize k = Min(count, GUIDE_ANCHOR_VERTICES - 1); k > slot; --k)
        {
            anchors[k] = anchors[k - 1];
            distances[k] = distances[k - 1];
        }
        anchors[slot] = static_cast<uint32>(v);
        distances[slot] = distance;
        count = Min(count + 1, GUIDE_ANCHOR_VERTICES);
    }
    return anchors;
}

Vector3d ComputeCentroid(const Array<Vector3d>& points,
                         const StaticArray<uint32, GUIDE_ANCHOR_VERTICES>& anchors) noexcept
{
    Vector3d sum{};
    for (uint32 vertex : anchors)
    {
        sum = sum + points[vertex];
    }
    return sum * (1.0 / static_cast<float64>(GUIDE_ANCHOR_VERTICES));
}

float64 ComputeChain(const BodyModel& model, const BodySurface& surface, usize chain) noexcept
{
    float64 length = 0;
    for (usize i = 1; i < LIMB_CHAIN_GUIDES; ++i)
    {
        const usize joint = (chain * LIMB_CHAIN_GUIDES) + i;
        length += Distance(surface.Guides[model.LimbGuides[joint]], surface.Guides[model.LimbGuides[joint - 1]]);
    }
    return length;
}

float64 ComputePerimeter(const Array<Vector3d>& points, const Array<uint32>& loop) noexcept
{
    float64 perimeter = 0;
    for (usize i = 0; i < loop.GetSize(); ++i)
    {
        perimeter += Distance(points[loop[i]], points[loop[(i + 1) % loop.GetSize()]]);
    }
    return perimeter;
}

bool Contains(BorrowedView<const uint32> elements, uint32 index) noexcept
{
    for (uint32 element : elements)
    {
        if (element == index)
        {
            return true;
        }
    }
    return false;
}

float64
SumOffsets(const Array<ShapeOffset>& offsets, usize begin, usize end, BorrowedView<const uint32> elements) noexcept
{
    float64 sum = 0;
    for (usize i = begin; i < end; ++i)
    {
        if (Contains(elements, offsets[i].Index) == true)
        {
            sum += Length(offsets[i].Offset);
        }
    }
    return sum;
}
} // namespace

float64 EvaluateResponse(const BodyShape& target, float64 control) noexcept
{
    const usize last = target.KnotCount - 1;
    if (control <= target.Knots[0].Control)
    {
        return target.Knots[0].Weight;
    }
    if (control >= target.Knots[last].Control)
    {
        return target.Knots[last].Weight;
    }
    for (usize i = 0; i < last; ++i)
    {
        const ResponseKnot& low = target.Knots[i];
        const ResponseKnot& high = target.Knots[i + 1];
        if (control == low.Control)
        {
            return low.Weight;
        }
        if (control < high.Control)
        {
            return low.Weight + ((high.Weight - low.Weight) * (control - low.Control) / (high.Control - low.Control));
        }
    }
    return target.Knots[last].Weight;
}

bool TryEvaluateBody(const BodyModel& model, const ControlValues& values, BodySurface& outSurface) noexcept
{
    outSurface.Points.Clear();
    outSurface.Guides.Clear();
    if (outSurface.Points.TryAddRange({model.Points.GetData(), model.Points.GetSize()}) == false ||
        outSurface.Guides.TryAddRange({model.Guides.GetData(), model.Guides.GetSize()}) == false)
    {
        return false;
    }
    outSurface.TargetWeights = {};
    outSurface.CorrectiveWeights = {};
    for (usize t = 0; t < model.Targets.GetSize(); ++t)
    {
        const BodyShape& target = model.Targets[t];
        const float64 weight = EvaluateResponse(target, values[target.Control]);
        outSurface.TargetWeights[t] = weight;
        if (weight != 0)
        {
            ApplyOffsets(model.VertexOffsets, target.VertexBegin, target.VertexEnd, weight, outSurface.Points);
            ApplyOffsets(model.GuideOffsets, target.GuideBegin, target.GuideEnd, weight, outSurface.Guides);
        }
    }
    for (usize c = 0; c < model.Correctives.GetSize(); ++c)
    {
        const BodyShape& corrective = model.Correctives[c];
        const float64 weight =
            outSurface.TargetWeights[corrective.FirstTarget] * outSurface.TargetWeights[corrective.SecondTarget];
        outSurface.CorrectiveWeights[c] = weight;
        if (weight != 0)
        {
            ApplyOffsets(model.VertexOffsets, corrective.VertexBegin, corrective.VertexEnd, weight, outSurface.Points);
            ApplyOffsets(model.GuideOffsets, corrective.GuideBegin, corrective.GuideEnd, weight, outSurface.Guides);
        }
    }
    return true;
}

HumanBodyMeasurements
MeasureBody(const BodyModel& model, const BodySurface& surface, HumanInspection& outLandmarks) noexcept
{
    outLandmarks = EvaluateInspection(model.Landmarks, surface.Points, model.Faces);
    HumanBodyMeasurements measurements;
    measurements.Stature = outLandmarks.Stature;
    measurements.ShoulderBreadth = outLandmarks.ShoulderBreadth;
    measurements.EyeSeparation = outLandmarks.EyeSeparation;
    measurements.LeftArmLength = ComputeChain(model, surface, 0);
    measurements.RightArmLength = ComputeChain(model, surface, 1);
    measurements.LeftLegLength = ComputeChain(model, surface, 2);
    measurements.RightLegLength = ComputeChain(model, surface, LIMB_CHAINS - 1);
    measurements.ChestGirth = ComputePerimeter(surface.Points, model.Girths[CHEST_GIRTH]);
    measurements.WaistGirth = ComputePerimeter(surface.Points, model.Girths[WAIST_GIRTH]);
    measurements.HipGirth = ComputePerimeter(surface.Points, model.Girths[HIP_GIRTH]);
    Vector3d minimum = surface.Points[0];
    Vector3d maximum = minimum;
    for (const Vector3d& point : surface.Points)
    {
        minimum = {Min(minimum.X, point.X), Min(minimum.Y, point.Y), Min(minimum.Z, point.Z)};
        maximum = {Max(maximum.X, point.X), Max(maximum.Y, point.Y), Max(maximum.Z, point.Z)};
    }
    measurements.SilhouetteWidth = maximum.X - minimum.X;
    measurements.SilhouetteDepth = maximum.Z - minimum.Z;
    measurements.SilhouetteHeight = maximum.Y - minimum.Y;
    return measurements;
}

bool TryCheckBody(const BodyModel& model,
                  const BodySurface& surface,
                  HumanBodyQuality& outQuality,
                  BodyFailure& outFailure) noexcept
{
    const BodyTolerances& tolerances = model.Tolerances;
    HumanBodyQuality quality;
    BodyFailure failure;
    const auto reject = [&failure](HumanBodyIssue issue, usize element, usize other, float64 value, float64 limit) {
        if (failure.Issue == HumanBodyIssue::None)
        {
            failure = {issue, static_cast<uint32>(element), static_cast<uint32>(other), value, limit};
        }
    };
    for (usize f = 0; f < model.Faces.GetSize(); ++f)
    {
        const Vector3d neutral = ComputeNormal(model.Points, model.Faces[f]);
        const Vector3d shaped = ComputeNormal(surface.Points, model.Faces[f]);
        const float64 neutralArea = Length(neutral);
        const float64 shapedArea = Length(shaped);
        const float64 ratio = shapedArea / neutralArea;
        const float64 alignment = shapedArea > 0 ? Dot(neutral, shaped) / (neutralArea * shapedArea) : -1;
        quality.MinimumAreaRatio = Min(quality.MinimumAreaRatio, ratio);
        quality.MaximumAreaRatio = Max(quality.MaximumAreaRatio, ratio);
        quality.MinimumNormalAlignment = Min(quality.MinimumNormalAlignment, alignment);
        if (alignment < tolerances.MinimumNormalAlignment)
        {
            reject(HumanBodyIssue::InvertedTriangle, f, f, alignment, tolerances.MinimumNormalAlignment);
        }
        if (ratio < tolerances.MinimumAreaRatio)
        {
            reject(HumanBodyIssue::CollapsedTriangle, f, f, ratio, tolerances.MinimumAreaRatio);
        }
        if (ratio > tolerances.MaximumAreaRatio)
        {
            reject(HumanBodyIssue::StretchedTriangle, f, f, ratio, tolerances.MaximumAreaRatio);
        }
    }
    for (usize i = 0; i < model.Neck.GetSize(); ++i)
    {
        const uint32 a = model.Neck[i];
        const uint32 b = model.Neck[(i + 1) % model.Neck.GetSize()];
        const float64 stretch =
            Abs((Distance(surface.Points[a], surface.Points[b]) / Distance(model.Points[a], model.Points[b])) - 1);
        quality.MaximumSeamStretch = Max(quality.MaximumSeamStretch, stretch);
        if (stretch > tolerances.MaximumSeamStretch)
        {
            reject(HumanBodyIssue::StretchedSeam, a, b, stretch, tolerances.MaximumSeamStretch);
        }
    }
    bool hasBone = false;
    for (usize g = 0; g < model.Guides.GetSize(); ++g)
    {
        const uint32 parent = model.GuideParents[g];
        if (parent != NO_PARENT)
        {
            const float64 bone = Distance(surface.Guides[g], surface.Guides[parent]);
            quality.MinimumBoneLength = hasBone == true ? Min(quality.MinimumBoneLength, bone) : bone;
            hasBone = true;
            if (bone < tolerances.MinimumBone)
            {
                reject(HumanBodyIssue::ShortBone, g, parent, bone, tolerances.MinimumBone);
            }
        }
        const StaticArray<uint32, GUIDE_ANCHOR_VERTICES> anchors = FindGuideAnchors(model, g);
        const Vector3d neutral = model.Guides[g] - ComputeCentroid(model.Points, anchors);
        const Vector3d shaped = surface.Guides[g] - ComputeCentroid(surface.Points, anchors);
        const float64 drift = Distance(neutral, shaped);
        quality.MaximumGuideDrift = Max(quality.MaximumGuideDrift, drift);
        if (drift > tolerances.MaximumGuideDrift)
        {
            reject(HumanBodyIssue::DetachedGuide, g, g, drift, tolerances.MaximumGuideDrift);
        }
    }
    Array<uint64> neutralPairs;
    Array<uint64> shapedPairs;
    if (TryFindIntersections(model.Points, model.Faces, neutralPairs) == false ||
        TryFindIntersections(surface.Points, model.Faces, shapedPairs) == false)
    {
        return false;
    }
    uint64 firstNew = 0;
    for (uint64 pair : shapedPairs)
    {
        bool isNeutral = false;
        for (uint64 neutralPair : neutralPairs)
        {
            isNeutral = isNeutral == true || neutralPair == pair;
        }
        if (isNeutral == true)
        {
            continue;
        }
        firstNew = quality.NewIntersections == 0 ? pair : Min(firstNew, pair);
        ++quality.NewIntersections;
    }
    if (quality.NewIntersections > 0)
    {
        reject(HumanBodyIssue::SelfIntersection, firstNew >> PAIR_SHIFT, firstNew & PAIR_MASK, 1, 0);
    }
    outQuality = quality;
    outFailure = failure;
    return true;
}

void RankContributions(const BodyModel& model,
                       const BodySurface& surface,
                       const BodyFailure& failure,
                       uint32& outFirst,
                       uint32& outSecond) noexcept
{
    ElementVertices vertices{};
    usize vertexCount = 0;
    StaticArray<uint32, 2> guides{};
    usize guideCount = 0;
    const auto addFace = [&](uint32 face) noexcept {
        for (uint32 corner : model.Faces[face])
        {
            vertices[vertexCount++] = corner;
        }
    };
    switch (failure.Issue)
    {
        case HumanBodyIssue::InvertedTriangle:
        case HumanBodyIssue::CollapsedTriangle:
        case HumanBodyIssue::StretchedTriangle:
            addFace(failure.Element);
            break;
        case HumanBodyIssue::SelfIntersection:
            addFace(failure.Element);
            addFace(failure.OtherElement);
            break;
        case HumanBodyIssue::StretchedSeam:
            vertices[vertexCount++] = failure.Element;
            vertices[vertexCount++] = failure.OtherElement;
            break;
        case HumanBodyIssue::ShortBone:
            guides[guideCount++] = failure.Element;
            guides[guideCount++] = failure.OtherElement;
            break;
        case HumanBodyIssue::DetachedGuide:
            guides[guideCount++] = failure.Element;
            for (uint32 anchor : FindGuideAnchors(model, failure.Element))
            {
                vertices[vertexCount++] = anchor;
            }
            break;
        default:
            break;
    }
    const BorrowedView<const uint32> vertexSet{vertices.GetData(), vertexCount};
    const BorrowedView<const uint32> guideSet{guides.GetData(), guideCount};
    const auto measure = [&](const BodyShape& shape, float64 weight) noexcept {
        return Abs(weight) * (SumOffsets(model.VertexOffsets, shape.VertexBegin, shape.VertexEnd, vertexSet) +
                              SumOffsets(model.GuideOffsets, shape.GuideBegin, shape.GuideEnd, guideSet));
    };
    StaticArray<float64, MAX_HUMAN_CONTROLS> contributions{};
    for (usize t = 0; t < model.Targets.GetSize(); ++t)
    {
        contributions[model.Targets[t].Control] += measure(model.Targets[t], surface.TargetWeights[t]);
    }
    for (usize c = 0; c < model.Correctives.GetSize(); ++c)
    {
        const BodyShape& corrective = model.Correctives[c];
        const float64 amount = measure(corrective, surface.CorrectiveWeights[c]);
        contributions[model.Targets[corrective.FirstTarget].Control] += amount;
        contributions[model.Targets[corrective.SecondTarget].Control] += amount;
    }
    outFirst = NO_INDEX;
    outSecond = NO_INDEX;
    for (usize i = 0; i < model.Controls.GetSize(); ++i)
    {
        if (contributions[i] <= 0)
        {
            continue;
        }
        if (outFirst == NO_INDEX || contributions[i] > contributions[outFirst])
        {
            outSecond = outFirst;
            outFirst = static_cast<uint32>(i);
        }
        else if (outSecond == NO_INDEX || contributions[i] > contributions[outSecond])
        {
            outSecond = static_cast<uint32>(i);
        }
    }
}
} // namespace ludus::content::procedural::human
