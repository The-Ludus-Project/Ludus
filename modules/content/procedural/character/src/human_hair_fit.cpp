// Placement of H4 hair cards on a shaped head and their measurement against the skin, eyes and outline.
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

#include "internal/human_clearance.h"
#include "internal/human_hair_model.h"
#include "internal/human_slot_mesh.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;

/// Smallest sine between a frame's two directions, about three degrees; below it rounding turns the strand direction.
constexpr float64 MIN_FRAME_SINE = 0.05;
/// Shortest direction that defines a frame, in metres.
constexpr float64 MIN_FRAME_LENGTH = 1e-6;

/// Orthonormal axes of a card.
struct CardAxes final
{
    Vector3d X;
    Vector3d Y;
    Vector3d Z;
};

Vector3d Transform(const CardAxes& axes, Vector3d local) noexcept
{
    return (axes.X * local.X) + (axes.Y * local.Y) + (axes.Z * local.Z);
}

Vector3d Normalize(Vector3d value, Vector3d fallback) noexcept
{
    const float64 length = Length(value);
    return length > 0 ? value * (1 / length) : fallback;
}

// X follows the frame's first direction and Z the normal of the plane through both.
bool TryMakeAxes(const StaticArray<Vector3d, FRAME_POINTS>& points, CardAxes& outAxes, float64& outSine) noexcept
{
    const Vector3d first = points[1] - points[0];
    const Vector3d second = points[2] - points[0];
    const Vector3d normal = Cross(first, second);
    const float64 firstLength = Length(first);
    const float64 secondLength = Length(second);
    outSine = firstLength > MIN_FRAME_LENGTH && secondLength > MIN_FRAME_LENGTH
                  ? Length(normal) / (firstLength * secondLength)
                  : 0;
    if (outSine < MIN_FRAME_SINE)
    {
        return false;
    }
    outAxes.X = first * (1 / firstLength);
    outAxes.Z = normal * (1 / Length(normal));
    outAxes.Y = Cross(outAxes.Z, outAxes.X);
    return true;
}

// Append one card's vertices and triangles. Its front faces away from the skin: width cross strand direction.
bool TryAppendCard(const HairCards& cards,
                   const HairCard& card,
                   Vector3d root,
                   const CardAxes& axes,
                   HumanSlotMesh& inoutMesh) noexcept
{
    const uint32 first = static_cast<uint32>(inoutMesh.Positions.GetSize() / FLOATS_PER_POSITION);
    const auto getCenter = [&cards, &card](uint32 row) noexcept -> Vector3d {
        return cards.Rows[card.RowBegin + row].Center;
    };
    const uint32 last = card.RowCount - 1;
    for (uint32 row = 0; row < card.RowCount; ++row)
    {
        const Vector3d center = root + Transform(axes, getCenter(row));
        const Vector3d halfWidth = Transform(axes, cards.Rows[card.RowBegin + row].HalfWidth);
        const Vector3d strand =
            Transform(axes, getCenter(row < last ? row + 1 : last) - getCenter(row > 0 ? row - 1 : 0));
        const Vector3d normal = Normalize(Cross(halfWidth, strand), axes.Z);
        const float64 v = static_cast<float64>(row) / static_cast<float64>(last);
        if (TryAppendVertex(center - halfWidth, normal, {card.FirstU, v}, inoutMesh) == false ||
            TryAppendVertex(center + halfWidth, normal, {card.LastU, v}, inoutMesh) == false)
        {
            return false;
        }
        const uint32 left = first + (row * static_cast<uint32>(CARD_COLUMNS));
        const uint32 nextLeft = left + static_cast<uint32>(CARD_COLUMNS);
        if (row < last && (TryAppendTriangle(left, left + 1, nextLeft, inoutMesh) == false ||
                           TryAppendTriangle(left + 1, nextLeft + 1, nextLeft, inoutMesh) == false))
        {
            return false;
        }
    }
    return true;
}

Vector3d GetPosition(const HumanSlotMesh& mesh, usize vertex) noexcept
{
    const usize first = vertex * FLOATS_PER_POSITION;
    return Vector3d{static_cast<float64>(mesh.Positions[first]),
                    static_cast<float64>(mesh.Positions[first + 1]),
                    static_cast<float64>(mesh.Positions[first + 2])} +
           mesh.Origin;
}

// Collect the faces that can hold the closest point to any vertex of a card, in face order. With the card inside a
// sphere of radius r whose centre lies at most d from the skin, no vertex is farther than d + r from it.
bool TryCollectNearbyFaces(const Array<SkinFace>& faces,
                           const HumanHairMesh& mesh,
                           const HumanHairCard& card,
                           Array<SkinFace>& outNearby) noexcept
{
    const usize last = card.FirstVertex + (usize{card.RowCount} * CARD_COLUMNS);
    float64 cardRadius = 0;
    for (usize vertex = card.FirstVertex; vertex < last; ++vertex)
    {
        cardRadius = Max(cardRadius, Distance(card.Root, GetPosition(mesh.Mesh, vertex)));
    }
    float64 nearest = MAX_COORDINATE_METRES;
    for (const SkinFace& face : faces)
    {
        nearest = Min(nearest, Distance(card.Root, face.Center) + face.Radius);
    }
    outNearby.Clear();
    for (const SkinFace& face : faces)
    {
        if (Distance(card.Root, face.Center) - face.Radius <= nearest + (2 * cardRadius) &&
            outNearby.TryAdd(face) == false)
        {
            return false;
        }
    }
    return true;
}

/// Where a region's worst measurements were found.
struct WorstSamples final
{
    HairFailure RootGap;
    HairFailure RootPenetration;
    HairFailure CardPenetration;
    HairFailure EyePenetration;
    HairFailure Silhouette;
};

/// A row of one card.
struct CardRow final
{
    uint32 Card = 0;
    uint32 Row = 0;
};

void KeepWorst(float64 value, const CardRow& at, HairFailure& inoutWorst) noexcept
{
    if (value > inoutWorst.Value)
    {
        inoutWorst.Value = value;
        inoutWorst.Card = at.Card;
        inoutWorst.Row = at.Row;
    }
}

float64 MeasureEyeDepth(const HairPose& pose, Vector3d point) noexcept
{
    float64 depth = 0;
    for (const Globe& globe : pose.Globes)
    {
        depth = Max(depth, globe.Radius - Distance(point, globe.Center));
    }
    return depth;
}

// Measure the vertex pair of one row, its centre and the centre of the span to the next row.
void MeasureRow(const HairPose& pose,
                const Array<SkinFace>& faces,
                const HumanHairMesh& mesh,
                const CardRow& at,
                HumanHairFit& inoutFit,
                WorstSamples& inoutWorst) noexcept
{
    const HumanHairCard& placed = mesh.Cards[at.Card];
    const usize vertex = placed.FirstVertex + (usize{at.Row} * CARD_COLUMNS);
    const Vector3d left = GetPosition(mesh.Mesh, vertex);
    const Vector3d right = GetPosition(mesh.Mesh, vertex + 1);
    const Vector3d center = (left + right) * 0.5;
    Vector3d span = center;
    if (at.Row + 1 < placed.RowCount)
    {
        const Vector3d next =
            (GetPosition(mesh.Mesh, vertex + CARD_COLUMNS) + GetPosition(mesh.Mesh, vertex + CARD_COLUMNS + 1)) * 0.5;
        span = (center + next) * 0.5;
    }
    if (at.Row == 0)
    {
        const float64 gap = MeasureSkinDistance(faces, center);
        inoutFit.RootGap = Max(inoutFit.RootGap, gap);
        KeepWorst(gap, at, inoutWorst.RootGap);
    }
    for (Vector3d point : {left, center, right})
    {
        const float64 depth = -MeasureSkinDistance(faces, point);
        KeepWorst(depth, at, at.Row == 0 ? inoutWorst.RootPenetration : inoutWorst.CardPenetration);
        KeepWorst(MeasureEyeDepth(pose, point), at, inoutWorst.EyePenetration);
        for (uint32 camera = 0; camera < HUMAN_FACE_CAMERA_COUNT; ++camera)
        {
            const Vector3d image = ProjectHumanFacePoint(point, static_cast<HumanFaceCamera>(camera));
            const HeadOutline& outline = pose.Outlines[camera];
            const float64 reach =
                Max(image.Y - outline.MaximumY, Max(image.X - outline.MaximumX, outline.MinimumX - image.X));
            inoutFit.Silhouette[camera] = Max(inoutFit.Silhouette[camera], reach);
            if (reach > inoutWorst.Silhouette.Value)
            {
                inoutWorst.Silhouette.Camera = camera;
            }
            KeepWorst(reach, at, inoutWorst.Silhouette);
        }
    }
    if (at.Row + 1 < placed.RowCount)
    {
        KeepWorst(-MeasureSkinDistance(faces, span), at, inoutWorst.CardPenetration);
        KeepWorst(MeasureEyeDepth(pose, span), at, inoutWorst.EyePenetration);
    }
}

void CheckLimit(const HairFailure& worst, HumanHairIssue issue, float64 limit, HairFailure& inoutFailure) noexcept
{
    if (inoutFailure.Issue == HumanHairIssue::None && worst.Value > limit)
    {
        inoutFailure = worst;
        inoutFailure.Issue = issue;
        inoutFailure.Limit = limit;
    }
}
} // namespace

HairAnchor ResolveHairAnchor(const HairCard& card, const Array<Triangle>& triangles, const HairPose& pose) noexcept
{
    HairAnchor anchor;
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        anchor.Corners[corner] = pose.Skin[triangles[card.Triangle][corner]];
    }
    switch (card.Frame)
    {
        case HumanHairFrame::LeftLid:
            anchor.Frame = pose.Lids[0];
            break;
        case HumanHairFrame::RightLid:
            anchor.Frame = pose.Lids[1];
            break;
        case HumanHairFrame::Surface:
            anchor.Frame = anchor.Corners;
            break;
    }
    return anchor;
}

bool TryFitHairCards(const HairCards& cards,
                     const Array<HairAnchor>& anchors,
                     HumanHairMesh& outMesh,
                     HairFailure& outFailure) noexcept
{
    for (uint32 i = 0; i < cards.Cards.GetSize(); ++i)
    {
        const HairCard& card = cards.Cards[i];
        const HairAnchor& anchor = anchors[i];
        CardAxes axes;
        float64 sine = 0;
        if (TryMakeAxes(anchor.Frame, axes, sine) == false)
        {
            outFailure =
            {
                .Issue = HumanHairIssue::DegenerateFrame,
                .Card = i,
                .Value = sine,
                .Limit = MIN_FRAME_SINE,
            };
            return true;
        }
        HumanHairCard placed;
        placed.SkinTriangle = card.Triangle;
        placed.Weights = card.Weights;
        placed.Frame = card.Frame;
        placed.Root = (anchor.Corners[0] * card.Weights.X) + (anchor.Corners[1] * card.Weights.Y) +
                      (anchor.Corners[2] * card.Weights.Z);
        placed.AxisX = axes.X;
        placed.AxisY = axes.Y;
        placed.AxisZ = axes.Z;
        placed.FirstVertex = static_cast<uint32>(outMesh.Mesh.Positions.GetSize() / FLOATS_PER_POSITION);
        placed.RowCount = card.RowCount;
        if (TryAppendCard(cards, card, placed.Root, axes, outMesh.Mesh) == false ||
            outMesh.Cards.TryAdd(placed) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryMeasureHair(const HairCards& cards,
                    const HairSubject& subject,
                    const HumanHairLimits& limits,
                    const HumanHairMesh* fittedOrNull,
                    HairFits& outFits,
                    HairFailure& outFailure) noexcept
{
    outFits = {};
    outFits.Count = subject.Poses.GetSize();
    Array<FaceNeighbors> neighbors;
    if (cards.Cards.IsEmpty() == true)
    {
        return true;
    }
    const SkinTopology topology{subject.Triangles, subject.Groups};
    if (TryFindNeighbors(topology, neighbors) == false)
    {
        return false;
    }
    for (uint32 poseIndex = 0; poseIndex < subject.Poses.GetSize(); ++poseIndex)
    {
        const HairPose& pose = subject.Poses[poseIndex];
        Array<SkinFace> faces;
        HumanHairMesh posed;
        const HumanHairMesh* meshOrNull = poseIndex == 0 ? fittedOrNull : nullptr;
        if (TryPrepareSkin(topology, neighbors, pose.Skin, faces) == false)
        {
            return false;
        }
        if (meshOrNull == nullptr)
        {
            Array<HairAnchor> anchors;
            for (const HairCard& card : cards.Cards)
            {
                if (anchors.TryAdd(ResolveHairAnchor(card, subject.Triangles, pose)) == false)
                {
                    return false;
                }
            }
            if (TryFitHairCards(cards, anchors, posed, outFailure) == false)
            {
                return false;
            }
            if (outFailure.Issue != HumanHairIssue::None)
            {
                outFailure.Pose = poseIndex;
                return true;
            }
            meshOrNull = &posed;
        }
        HumanHairFit& fit = outFits.Fits[poseIndex];
        WorstSamples worst;
        Array<SkinFace> nearby;
        for (uint32 card = 0; card < cards.Cards.GetSize(); ++card)
        {
            if (TryCollectNearbyFaces(faces, *meshOrNull, meshOrNull->Cards[card], nearby) == false)
            {
                return false;
            }
            for (uint32 row = 0; row < cards.Cards[card].RowCount; ++row)
            {
                MeasureRow(pose, nearby, *meshOrNull, { .Card = card, .Row = row }, fit, worst);
            }
        }
        fit.RootPenetration = worst.RootPenetration.Value;
        fit.CardPenetration = worst.CardPenetration.Value;
        fit.EyePenetration = worst.EyePenetration.Value;
        CheckLimit(worst.RootGap, HumanHairIssue::RootGap, limits.RootGap, outFailure);
        CheckLimit(worst.RootPenetration, HumanHairIssue::RootPenetration, limits.RootPenetration, outFailure);
        CheckLimit(worst.CardPenetration, HumanHairIssue::CardPenetration, limits.CardPenetration, outFailure);
        CheckLimit(worst.EyePenetration, HumanHairIssue::EyePenetration, limits.EyePenetration, outFailure);
        CheckLimit(worst.Silhouette, HumanHairIssue::Silhouette, limits.Silhouette, outFailure);
        if (outFailure.Issue != HumanHairIssue::None)
        {
            outFailure.Pose = poseIndex;
            return true;
        }
    }
    return true;
}
} // namespace ludus::content::procedural::human
