// Placement of H4 hair cards on a shaped head and their measurement against the skin, eyes and outline.
// Contract: docs/architecture/human-character-generation.md#h4-hair-and-facial-parts.

// Thanks to J. Andreas Bærentzen and Henrik Aanæs, "Signed Distance Computation Using the Angle Weighted Pseudonormal",
// IEEE Transactions on Visualization and Computer Graphics 11(3), 2005, pp. 243-253,
// https://doi.org/10.1109/TVCG.2005.49. Their pseudonormals (the face normal, the sum of an edge's two face normals and
// the angle-weighted sum at a vertex) give the sign of the distance to the closest skin feature here. They prove the
// sign for closed meshes; the open edges inside the lids and lips use their one face instead.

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
constexpr usize NO_FEATURE = CORNERS;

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

/// A skin triangle prepared for distance queries.
struct SkinFace final
{
    StaticArray<Vector3d, CORNERS> Points{};
    Vector3d Normal;
    /// Pseudonormals of the edge from each corner to the next.
    StaticArray<Vector3d, CORNERS> EdgeNormals{};
    StaticArray<Vector3d, CORNERS> VertexNormals{};
    /// Bounding sphere.
    Vector3d Center;
    float64 Radius = 0;
};

/// The face across each edge, or NO_INDEX at an open edge.
using FaceNeighbors = StaticArray<uint32, CORNERS>;

bool TryFindNeighbors(const HairSubject& subject, Array<FaceNeighbors>& outNeighbors) noexcept
{
    if (outNeighbors.TryResize(subject.Triangles.GetSize(), FaceNeighbors{{NO_INDEX, NO_INDEX, NO_INDEX}}) == false)
    {
        return false;
    }
    const auto getGroup = [&subject](usize face, usize corner) noexcept -> uint32 {
        return subject.Groups[subject.Triangles[face][corner % CORNERS]];
    };
    for (usize face = 0; face < subject.Triangles.GetSize(); ++face)
    {
        for (usize edge = 0; edge < CORNERS; ++edge)
        {
            for (usize other = 0; other < face * CORNERS && outNeighbors[face][edge] == NO_INDEX; ++other)
            {
                const usize otherFace = other / CORNERS;
                const usize otherEdge = other % CORNERS;
                // Two faces with the same winding cross a shared edge in opposite directions.
                if (outNeighbors[otherFace][otherEdge] == NO_INDEX &&
                    getGroup(otherFace, otherEdge) == getGroup(face, edge + 1) &&
                    getGroup(otherFace, otherEdge + 1) == getGroup(face, edge))
                {
                    outNeighbors[face][edge] = static_cast<uint32>(otherFace);
                    outNeighbors[otherFace][otherEdge] = static_cast<uint32>(face);
                }
            }
        }
    }
    return true;
}

bool TryPrepareSkin(const HairSubject& subject,
                    const Array<FaceNeighbors>& neighbors,
                    const Array<Vector3d>& skin,
                    Array<SkinFace>& outFaces) noexcept
{
    const usize count = subject.Triangles.GetSize();
    Array<Vector3d> normals;
    Array<Vector3d> vertexNormals;
    if (normals.TryResize(count) == false || vertexNormals.TryResize(skin.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        const Triangle& triangle = subject.Triangles[i];
        normals[i] = Normalize(ComputeNormal(skin, triangle), {});
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            Vector3d& total = vertexNormals[subject.Groups[triangle[corner]]];
            total = total + (normals[i] * ComputeCornerAngle(skin, triangle, corner));
        }
    }
    outFaces.Clear();
    for (usize i = 0; i < count; ++i)
    {
        // A collapsed triangle has no side; its neighbours cover the same points.
        if (Length(normals[i]) == 0)
        {
            continue;
        }
        const Triangle& triangle = subject.Triangles[i];
        SkinFace face;
        face.Normal = normals[i];
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            face.Points[corner] = skin[triangle[corner]];
            face.VertexNormals[corner] = vertexNormals[subject.Groups[triangle[corner]]];
            const uint32 neighbor = neighbors[i][corner];
            face.EdgeNormals[corner] = neighbor == NO_INDEX ? normals[i] : normals[i] + normals[neighbor];
            face.Center = face.Center + (face.Points[corner] * (1.0 / static_cast<float64>(CORNERS)));
        }
        for (const Vector3d& point : face.Points)
        {
            face.Radius = Max(face.Radius, Distance(face.Center, point));
        }
        if (outFaces.TryAdd(face) == false)
        {
            return false;
        }
    }
    return true;
}

/// The closest skin feature found so far.
struct ClosestFeature final
{
    float64 Distance = MAX_COORDINATE_METRES;
    Vector3d Point;
    Vector3d Normal;
};

void Consider(Vector3d query, Vector3d point, Vector3d normal, ClosestFeature& inoutClosest) noexcept
{
    const float64 distance = Distance(query, point);
    if (distance < inoutClosest.Distance)
    {
        inoutClosest = {distance, point, normal};
    }
}

// The plane when the projection falls inside every edge, else the closest edge or corner.
void VisitFace(const SkinFace& face, Vector3d query, ClosestFeature& inoutClosest) noexcept
{
    usize outside = NO_FEATURE;
    for (usize corner = 0; corner < CORNERS && outside == NO_FEATURE; ++corner)
    {
        const Vector3d start = face.Points[corner];
        const Vector3d edge = face.Points[(corner + 1) % CORNERS] - start;
        if (Dot(Cross(edge, query - start), face.Normal) < 0)
        {
            outside = corner;
        }
    }
    if (outside == NO_FEATURE)
    {
        const float64 height = Dot(query - face.Points[0], face.Normal);
        Consider(query, query - (face.Normal * height), face.Normal, inoutClosest);
        return;
    }
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        const usize next = (corner + 1) % CORNERS;
        const Vector3d start = face.Points[corner];
        const Vector3d edge = face.Points[next] - start;
        const float64 square = Dot(edge, edge);
        const float64 fraction = square > 0 ? Dot(query - start, edge) / square : 0;
        if (fraction <= 0)
        {
            Consider(query, start, face.VertexNormals[corner], inoutClosest);
        }
        else if (fraction >= 1)
        {
            Consider(query, face.Points[next], face.VertexNormals[next], inoutClosest);
        }
        else
        {
            Consider(query, start + (edge * fraction), face.EdgeNormals[corner], inoutClosest);
        }
    }
}

// Signed distance to the skin; negative under it.
float64 MeasureSkinDistance(const Array<SkinFace>& faces, Vector3d query) noexcept
{
    ClosestFeature closest;
    for (const SkinFace& face : faces)
    {
        if (Distance(query, face.Center) - face.Radius < closest.Distance)
        {
            VisitFace(face, query, closest);
        }
    }
    return Dot(query - closest.Point, closest.Normal) < 0 ? -closest.Distance : closest.Distance;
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

void KeepWorst(float64 value, uint32 card, uint32 row, HairFailure& inoutWorst) noexcept
{
    if (value > inoutWorst.Value)
    {
        inoutWorst.Value = value;
        inoutWorst.Card = card;
        inoutWorst.Row = row;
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
                uint32 card,
                uint32 row,
                HumanHairFit& inoutFit,
                WorstSamples& inoutWorst) noexcept
{
    const HumanHairCard& placed = mesh.Cards[card];
    const usize vertex = placed.FirstVertex + (usize{row} * CARD_COLUMNS);
    const Vector3d left = GetPosition(mesh.Mesh, vertex);
    const Vector3d right = GetPosition(mesh.Mesh, vertex + 1);
    const Vector3d center = (left + right) * 0.5;
    Vector3d span = center;
    if (row + 1 < placed.RowCount)
    {
        const Vector3d next =
            (GetPosition(mesh.Mesh, vertex + CARD_COLUMNS) + GetPosition(mesh.Mesh, vertex + CARD_COLUMNS + 1)) * 0.5;
        span = (center + next) * 0.5;
    }
    if (row == 0)
    {
        const float64 gap = MeasureSkinDistance(faces, center);
        inoutFit.RootGap = Max(inoutFit.RootGap, gap);
        KeepWorst(gap, card, row, inoutWorst.RootGap);
    }
    for (Vector3d point : {left, center, right})
    {
        const float64 depth = -MeasureSkinDistance(faces, point);
        KeepWorst(depth, card, row, row == 0 ? inoutWorst.RootPenetration : inoutWorst.CardPenetration);
        KeepWorst(MeasureEyeDepth(pose, point), card, row, inoutWorst.EyePenetration);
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
            KeepWorst(reach, card, row, inoutWorst.Silhouette);
        }
    }
    if (row + 1 < placed.RowCount)
    {
        KeepWorst(-MeasureSkinDistance(faces, span), card, row, inoutWorst.CardPenetration);
        KeepWorst(MeasureEyeDepth(pose, span), card, row, inoutWorst.EyePenetration);
    }
}

void CheckLimit(const HairFailure& worst,
                HumanHairIssue issue,
                float64 limit,
                uint32 pose,
                HairFailure& inoutFailure) noexcept
{
    if (inoutFailure.Issue == HumanHairIssue::None && worst.Value > limit)
    {
        inoutFailure = worst;
        inoutFailure.Issue = issue;
        inoutFailure.Limit = limit;
        inoutFailure.Pose = pose;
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
    if (TryFindNeighbors(subject, neighbors) == false)
    {
        return false;
    }
    for (uint32 poseIndex = 0; poseIndex < subject.Poses.GetSize(); ++poseIndex)
    {
        const HairPose& pose = subject.Poses[poseIndex];
        Array<SkinFace> faces;
        HumanHairMesh posed;
        const HumanHairMesh* meshOrNull = poseIndex == 0 ? fittedOrNull : nullptr;
        if (TryPrepareSkin(subject, neighbors, pose.Skin, faces) == false)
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
                MeasureRow(pose, nearby, *meshOrNull, card, row, fit, worst);
            }
        }
        fit.RootPenetration = worst.RootPenetration.Value;
        fit.CardPenetration = worst.CardPenetration.Value;
        fit.EyePenetration = worst.EyePenetration.Value;
        CheckLimit(worst.RootGap, HumanHairIssue::RootGap, limits.RootGap, poseIndex, outFailure);
        CheckLimit(worst.RootPenetration,
                   HumanHairIssue::RootPenetration,
                   limits.RootPenetration,
                   poseIndex,
                   outFailure);
        CheckLimit(worst.CardPenetration,
                   HumanHairIssue::CardPenetration,
                   limits.CardPenetration,
                   poseIndex,
                   outFailure);
        CheckLimit(worst.EyePenetration, HumanHairIssue::EyePenetration, limits.EyePenetration, poseIndex, outFailure);
        CheckLimit(worst.Silhouette, HumanHairIssue::Silhouette, limits.Silhouette, poseIndex, outFailure);
        if (outFailure.Issue != HumanHairIssue::None)
        {
            return true;
        }
    }
    return true;
}
} // namespace ludus::content::procedural::human
