// UV layout checks, slot meshes and seam measurements of the H3 render surface.
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

// Thanks to Morten S. Mikkelsen, "Simulation of Wrinkled Surfaces Revisited", master's thesis, University of
// Copenhagen, 2008, and the MikkTSpace reference at http://www.mikktspace.com. The per-vertex tangents here follow its
// rule: project each triangle's U direction onto the vertex normal and average with corner-angle weights. The glTF
// importer generates the rendered tangents with MikkTSpace itself; this copy measures the seams before export and
// omits the triangle regrouping, which the unmirrored atlas does not need.

#include "internal/human_appearance_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using foundation::float32;
using namespace foundation::math;

/// Texels per side of the grid that detects overlapping skin UVs.
constexpr uint32 COVERAGE_SIZE = 512;
/// Smallest barycentric weight counted as inside, so triangles that share an edge do not overlap.
constexpr float64 COVERAGE_INSET = 1e-6;
/// Rings from pole to pole and slices around a generated eyeball.
constexpr uint32 GLOBE_RINGS = 24;
constexpr uint32 GLOBE_SLICES = 32;
/// Triangles below this neutral area carry no meaningful direction; the lid corners contain some.
constexpr float64 MIN_ORIENTED_AREA = 1e-12;
/// Normal maps store (component + 1) / 2.
constexpr float64 NORMAL_SCALE = 2;

Vector3d Normalize(Vector3d value, Vector3d fallback) noexcept
{
    const float64 length = Length(value);
    return length > 0 ? value * (1 / length) : fallback;
}

bool HasSameBinding(const SurfaceVertex& first, const SurfaceVertex& second) noexcept
{
    if (first.AnchorCount != second.AnchorCount || first.Offset.X != second.Offset.X ||
        first.Offset.Y != second.Offset.Y || first.Offset.Z != second.Offset.Z)
    {
        return false;
    }
    for (uint32 i = 0; i < first.AnchorCount; ++i)
    {
        if (first.Anchors[i] != second.Anchors[i] || first.Weights[i] != second.Weights[i])
        {
            return false;
        }
    }
    return true;
}

// The first vertex with the same binding, so both sides of a seam share one group.
bool TryGroupVertices(const SurfacePart& part, Array<uint32>& outGroups) noexcept
{
    if (outGroups.TryResize(part.Vertices.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < part.Vertices.GetSize(); ++i)
    {
        outGroups[i] = static_cast<uint32>(i);
        for (usize j = 0; j < i; ++j)
        {
            if (outGroups[j] == j && HasSameBinding(part.Vertices[j], part.Vertices[i]) == true)
            {
                outGroups[i] = static_cast<uint32>(j);
                break;
            }
        }
    }
    return true;
}

// Area-weighted normals, equal for every vertex of a group.
bool TryComputeNormals(const SurfacePart& part,
                       const Array<uint32>& groups,
                       const Array<Vector3d>& points,
                       Array<Vector3d>& outNormals) noexcept
{
    outNormals.Clear();
    if (outNormals.TryResize(points.GetSize()) == false)
    {
        return false;
    }
    for (const Triangle& triangle : part.Triangles)
    {
        const Vector3d normal = ComputeNormal(points, triangle);
        for (uint32 corner : triangle)
        {
            Vector3d& total = outNormals[groups[corner]];
            total = total + normal;
        }
    }
    for (usize i = 0; i < points.GetSize(); ++i)
    {
        // A group's first vertex comes first, so later members copy its finished normal.
        outNormals[i] = groups[i] == i ? Normalize(outNormals[i], {0, 0, 1}) : outNormals[groups[i]];
    }
    return true;
}

float64 ComputeCornerAngle(const Array<Vector3d>& points, const Triangle& triangle, usize corner) noexcept
{
    const Vector3d origin = points[triangle[corner]];
    const Vector3d first = points[triangle[(corner + 1) % CORNERS]] - origin;
    const Vector3d second = points[triangle[(corner + 2) % CORNERS]] - origin;
    return Atan2(Length(Cross(first, second)), Dot(first, second));
}

float64 ComputeSignedArea(TextureCoordinate a, TextureCoordinate b, TextureCoordinate c) noexcept
{
    return ((b.U - a.U) * (c.V - a.V)) - ((b.V - a.V) * (c.U - a.U));
}

bool TryComputeTangents(const SurfacePart& part,
                        const Array<Vector3d>& points,
                        const Array<Vector3d>& normals,
                        Array<Vector3d>& outTangents) noexcept
{
    if (outTangents.TryResize(points.GetSize()) == false)
    {
        return false;
    }
    for (const Triangle& triangle : part.Triangles)
    {
        const TextureCoordinate a = part.Vertices[triangle[0]].Uv;
        const TextureCoordinate b = part.Vertices[triangle[1]].Uv;
        const TextureCoordinate c = part.Vertices[triangle[2]].Uv;
        const float64 determinant = ComputeSignedArea(a, b, c);
        if (determinant == 0)
        {
            continue;
        }
        const Vector3d first = points[triangle[1]] - points[triangle[0]];
        const Vector3d second = points[triangle[2]] - points[triangle[0]];
        const Vector3d tangent = ((first * (c.V - a.V)) - (second * (b.V - a.V))) * (1 / determinant);
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            const uint32 vertex = triangle[corner];
            const Vector3d normal = normals[vertex];
            const Vector3d projected = Normalize(tangent - (normal * Dot(tangent, normal)), {});
            outTangents[vertex] = outTangents[vertex] + (projected * ComputeCornerAngle(points, triangle, corner));
        }
    }
    return true;
}

Vector3d Blend(Vector3d first, Vector3d second, float64 weight) noexcept
{
    return (first * (1 - weight)) + (second * weight);
}

TextureCoordinate Blend(TextureCoordinate first, TextureCoordinate second, float64 weight) noexcept
{
    return {(first.U * (1 - weight)) + (second.U * weight), (first.V * (1 - weight)) + (second.V * weight)};
}

SurfaceFrame ComputeFrame(const Array<Vector3d>& normals,
                          const Array<Vector3d>& tangents,
                          uint32 first,
                          uint32 second,
                          float64 weight) noexcept
{
    SurfaceFrame frame;
    frame.Normal = Normalize(Blend(normals[first], normals[second], weight), {0, 0, 1});
    const Vector3d tangent = Blend(tangents[first], tangents[second], weight);
    frame.Tangent = Normalize(tangent - (frame.Normal * Dot(tangent, frame.Normal)), {1, 0, 0});
    // The atlas is unmirrored with V down, so this bitangent runs up the image.
    frame.Bitangent = Cross(frame.Normal, frame.Tangent);
    return frame;
}

/// A directed triangle edge keyed by the bindings it joins.
struct SkinEdge final
{
    uint64 Key = 0;
    uint32 Low = 0;
    uint32 High = 0;
};

bool TryCollectSeams(const SurfacePart& skin,
                     const Array<uint32>& groups,
                     const Array<Vector3d>& normals,
                     const Array<Vector3d>& tangents,
                     Array<SeamSample>& outSeams) noexcept
{
    Array<SkinEdge> edges;
    for (const Triangle& triangle : skin.Triangles)
    {
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            uint32 low = triangle[corner];
            uint32 high = triangle[(corner + 1) % CORNERS];
            if (groups[low] > groups[high])
            {
                const uint32 swapped = low;
                low = high;
                high = swapped;
            }
            const uint64 key = (uint64{groups[low]} << PAIR_SHIFT) | groups[high];
            for (const SkinEdge& other : edges)
            {
                if (other.Key != key || (other.Low == low && other.High == high))
                {
                    continue;
                }
                for (usize i = 0; i < SEAM_SAMPLES; ++i)
                {
                    const float64 weight = (static_cast<float64>(i) + 0.5) / static_cast<float64>(SEAM_SAMPLES);
                    SeamSample sample;
                    sample.First = Blend(skin.Vertices[other.Low].Uv, skin.Vertices[other.High].Uv, weight);
                    sample.Second = Blend(skin.Vertices[low].Uv, skin.Vertices[high].Uv, weight);
                    sample.FirstFrame = ComputeFrame(normals, tangents, other.Low, other.High, weight);
                    sample.SecondFrame = ComputeFrame(normals, tangents, low, high, weight);
                    sample.FirstVertex = other.Low;
                    sample.SecondVertex = other.High;
                    if (outSeams.TryAdd(sample) == false)
                    {
                        return false;
                    }
                }
            }
            if (edges.TryAdd({key, low, high}) == false)
            {
                return false;
            }
        }
    }
    return true;
}

/// The covered texel range of one triangle axis.
struct TexelRange final
{
    uint32 Begin = 0;
    uint32 End = 0;
};

TexelRange ComputeRange(float64 a, float64 b, float64 c) noexcept
{
    const float64 low = Min(a, Min(b, c)) * COVERAGE_SIZE;
    const float64 high = Max(a, Max(b, c)) * COVERAGE_SIZE;
    const uint32 end = static_cast<uint32>(high) + 1;
    return {static_cast<uint32>(low), end < COVERAGE_SIZE ? end : COVERAGE_SIZE};
}

// Mark the texel centres inside a triangle; report the first centre another triangle already covers.
void CoverTriangle(const SurfacePart& skin,
                   uint32 index,
                   Array<uint32>& inoutOwners,
                   AppearanceFailure& inoutFailure) noexcept
{
    const Triangle& triangle = skin.Triangles[index];
    const TextureCoordinate a = skin.Vertices[triangle[0]].Uv;
    const TextureCoordinate b = skin.Vertices[triangle[1]].Uv;
    const TextureCoordinate c = skin.Vertices[triangle[2]].Uv;
    const float64 area = ComputeSignedArea(a, b, c);
    const TexelRange columns = ComputeRange(a.U, b.U, c.U);
    const TexelRange rows = ComputeRange(a.V, b.V, c.V);
    for (uint32 row = rows.Begin; row < rows.End; ++row)
    {
        for (uint32 column = columns.Begin; column < columns.End; ++column)
        {
            const TextureCoordinate center{(column + 0.5) / COVERAGE_SIZE, (row + 0.5) / COVERAGE_SIZE};
            const float64 second = ComputeSignedArea(a, center, c) / area;
            const float64 third = ComputeSignedArea(a, b, center) / area;
            if (second < COVERAGE_INSET || third < COVERAGE_INSET || 1 - second - third < COVERAGE_INSET)
            {
                continue;
            }
            uint32& owner = inoutOwners[(usize{row} * COVERAGE_SIZE) + column];
            if (owner != NO_INDEX)
            {
                inoutFailure = {HumanAppearanceIssue::OverlappingUv, owner, index, 0, 0};
                return;
            }
            owner = index;
        }
    }
}

bool TryAppendFloats(Vector3d value, Array<float32>& inoutValues) noexcept
{
    return inoutValues.TryAdd(static_cast<float32>(value.X)) == true &&
           inoutValues.TryAdd(static_cast<float32>(value.Y)) == true &&
           inoutValues.TryAdd(static_cast<float32>(value.Z)) == true;
}

bool TryAppendVertex(Vector3d position, Vector3d normal, TextureCoordinate uv, HumanSlotMesh& inoutMesh) noexcept
{
    return TryAppendFloats(position, inoutMesh.Positions) == true &&
           TryAppendFloats(normal, inoutMesh.Normals) == true &&
           inoutMesh.TextureCoordinates.TryAdd(static_cast<float32>(uv.U)) == true &&
           inoutMesh.TextureCoordinates.TryAdd(static_cast<float32>(uv.V)) == true;
}

bool TryAppendTriangle(uint32 a, uint32 b, uint32 c, HumanSlotMesh& inoutMesh) noexcept
{
    return inoutMesh.Indices.TryAdd(a) == true && inoutMesh.Indices.TryAdd(b) == true &&
           inoutMesh.Indices.TryAdd(c) == true;
}

uint32 ClampTexel(float64 coordinate, uint32 size) noexcept
{
    return coordinate <= 0 ? 0U : Min(static_cast<uint32>(coordinate), size - 1);
}

// Bilinear sample of three channels, clamped at the image edge. A one-channel map repeats its value.
Vector3d SampleTexels(const MapTexels& texels, TextureCoordinate uv) noexcept
{
    const float64 x = (uv.U * texels.Size) - 0.5;
    const float64 y = (uv.V * texels.Size) - 0.5;
    const float64 left = Floor(x);
    const float64 top = Floor(y);
    const StaticArray<uint32, 2> columns{{ClampTexel(left, texels.Size), ClampTexel(left + 1, texels.Size)}};
    const StaticArray<uint32, 2> rows{{ClampTexel(top, texels.Size), ClampTexel(top + 1, texels.Size)}};
    const StaticArray<float64, 2> columnWeights{{1 - (x - left), x - left}};
    const StaticArray<float64, 2> rowWeights{{1 - (y - top), y - top}};
    StaticArray<float64, COLOR_CHANNELS> sum{};
    for (usize row = 0; row < rows.GetSize(); ++row)
    {
        for (usize column = 0; column < columns.GetSize(); ++column)
        {
            const usize texel = ((usize{rows[row]} * texels.Size) + columns[column]) * texels.Channels;
            for (uint32 channel = 0; channel < COLOR_CHANNELS; ++channel)
            {
                sum[channel] += rowWeights[row] * columnWeights[column] *
                                texels.Texels[texel + (texels.Channels == 1 ? 0 : channel)];
            }
        }
    }
    return {sum[0] / TEXEL_RANGE, sum[1] / TEXEL_RANGE, sum[2] / TEXEL_RANGE};
}

Vector3d DecodeNormal(Vector3d encoded, const SurfaceFrame& frame) noexcept
{
    return (frame.Tangent * ((encoded.X * NORMAL_SCALE) - 1)) + (frame.Bitangent * ((encoded.Y * NORMAL_SCALE) - 1)) +
           (frame.Normal * ((encoded.Z * NORMAL_SCALE) - 1));
}
} // namespace

bool TryJoinAnchors(const Array<Vector3d>& points,
                    const Array<Vector3d>& features,
                    Array<Vector3d>& outAnchors) noexcept
{
    outAnchors.Clear();
    return outAnchors.TryAddRange({points.GetData(), points.GetSize()}) == true &&
           outAnchors.TryAddRange({features.GetData(), features.GetSize()}) == true;
}

bool TryEvaluatePart(const SurfacePart& part, const Array<Vector3d>& anchors, Array<Vector3d>& outPoints) noexcept
{
    if (outPoints.TryResize(part.Vertices.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < part.Vertices.GetSize(); ++i)
    {
        const SurfaceVertex& vertex = part.Vertices[i];
        Vector3d point = vertex.Offset;
        for (uint32 anchor = 0; anchor < vertex.AnchorCount; ++anchor)
        {
            point = point + (anchors[vertex.Anchors[anchor]] * vertex.Weights[anchor]);
        }
        outPoints[i] = point;
    }
    return true;
}

bool TryBuildPartMesh(const SurfacePart& part, const Array<Vector3d>& anchors, HumanSlotMesh& outMesh) noexcept
{
    Array<Vector3d> points;
    Array<uint32> groups;
    Array<Vector3d> normals;
    if (TryEvaluatePart(part, anchors, points) == false || TryGroupVertices(part, groups) == false ||
        TryComputeNormals(part, groups, points, normals) == false)
    {
        return false;
    }
    for (usize i = 0; i < points.GetSize(); ++i)
    {
        if (TryAppendVertex(points[i], normals[i], part.Vertices[i].Uv, outMesh) == false)
        {
            return false;
        }
    }
    for (const Triangle& triangle : part.Triangles)
    {
        if (TryAppendTriangle(triangle[0], triangle[1], triangle[2], outMesh) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryBuildGlobeMesh(Vector3d center, float64 radius, HumanSlotMesh& outMesh) noexcept
{
    outMesh.Origin = center;
    // Rings run from the corneal pole at +Z to the back. Every ring repeats its vertices only through indices, because
    // the front projection has no seam.
    for (uint32 ring = 0; ring <= GLOBE_RINGS; ++ring)
    {
        const float64 polar = kPi * ring / GLOBE_RINGS;
        for (uint32 slice = 0; slice < GLOBE_SLICES; ++slice)
        {
            const float64 azimuth = kTau * slice / GLOBE_SLICES;
            const Vector3d normal{Sin(polar) * Cos(azimuth), Sin(polar) * Sin(azimuth), Cos(polar)};
            const TextureCoordinate uv{0.5 + (0.5 * normal.X), 0.5 - (0.5 * normal.Y)};
            if (TryAppendVertex(normal * radius, normal, uv, outMesh) == false)
            {
                return false;
            }
            if (ring == GLOBE_RINGS)
            {
                continue;
            }
            const uint32 next = (slice + 1) % GLOBE_SLICES;
            const uint32 current = ring * GLOBE_SLICES;
            const uint32 following = current + GLOBE_SLICES;
            // The poles collapse one edge of each quad, which leaves a single triangle.
            if ((ring > 0 && TryAppendTriangle(current + slice, following + slice, current + next, outMesh) == false) ||
                (ring + 1 < GLOBE_RINGS &&
                 TryAppendTriangle(current + next, following + slice, following + next, outMesh) == false))
            {
                return false;
            }
        }
    }
    return true;
}

bool TryBuildSlotMeshes(const StaticArray<SurfacePart, SURFACE_PART_COUNT>& parts,
                        const Array<Vector3d>& points,
                        const Array<Vector3d>& features,
                        StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& outMeshes) noexcept
{
    const auto getFeature = [&features](HumanFaceFeature feature) noexcept -> Vector3d {
        return features[static_cast<usize>(feature)];
    };
    const auto getSlot = [&outMeshes](HumanSlot slot) noexcept -> HumanSlotMesh& {
        return outMeshes[static_cast<usize>(slot)];
    };
    const Vector3d left = getFeature(HumanFaceFeature::LeftGlobe);
    const Vector3d right = getFeature(HumanFaceFeature::RightGlobe);
    // The same radius as HumanFaceMeasurements: the mean distance to the canthi.
    const float64 leftRadius = 0.5 * (Length(getFeature(HumanFaceFeature::LeftInnerCanthus) - left) +
                                      Length(getFeature(HumanFaceFeature::LeftOuterCanthus) - left));
    const float64 rightRadius = 0.5 * (Length(getFeature(HumanFaceFeature::RightInnerCanthus) - right) +
                                       Length(getFeature(HumanFaceFeature::RightOuterCanthus) - right));
    Array<Vector3d> anchors;
    return TryJoinAnchors(points, features, anchors) == true &&
           TryBuildPartMesh(parts[SKIN_PART], anchors, getSlot(HumanSlot::Skin)) == true &&
           TryBuildGlobeMesh(left, leftRadius, getSlot(HumanSlot::LeftEye)) == true &&
           TryBuildGlobeMesh(right, rightRadius, getSlot(HumanSlot::RightEye)) == true &&
           TryBuildPartMesh(parts[TEETH_PART], anchors, getSlot(HumanSlot::Teeth)) == true &&
           TryBuildPartMesh(parts[GUMS_PART], anchors, getSlot(HumanSlot::Gums)) == true;
}

bool TryCheckOrientation(const SurfacePart& skin,
                         const Array<Vector3d>& neutralAnchors,
                         const Array<Vector3d>& shapedAnchors,
                         float64 limit,
                         float64& outAlignment,
                         AppearanceFailure& outFailure) noexcept
{
    Array<Vector3d> neutral;
    Array<Vector3d> shaped;
    if (TryEvaluatePart(skin, neutralAnchors, neutral) == false ||
        TryEvaluatePart(skin, shapedAnchors, shaped) == false)
    {
        return false;
    }
    outAlignment = 1;
    for (usize i = 0; i < skin.Triangles.GetSize(); ++i)
    {
        const Vector3d before = ComputeNormal(neutral, skin.Triangles[i]);
        const Vector3d after = ComputeNormal(shaped, skin.Triangles[i]);
        const float64 beforeLength = Length(before);
        const float64 afterLength = Length(after);
        if (beforeLength * 0.5 <= MIN_ORIENTED_AREA)
        {
            continue;
        }
        const float64 alignment = afterLength > 0 ? Dot(before, after) / (beforeLength * afterLength) : -1;
        outAlignment = Min(outAlignment, alignment);
        if (alignment < limit)
        {
            outFailure = {HumanAppearanceIssue::InvertedSurface, static_cast<uint32>(i), 0, alignment, limit};
            return true;
        }
    }
    return true;
}

bool TryBuildLayout(const SurfacePart& skin,
                    const Array<Vector3d>& neutralAnchors,
                    const SurfaceTolerances& tolerances,
                    SurfaceLayout& outLayout,
                    AppearanceFailure& outFailure) noexcept
{
    Array<Vector3d> points;
    Array<uint32> owners;
    if (TryEvaluatePart(skin, neutralAnchors, points) == false ||
        owners.TryResize(usize{COVERAGE_SIZE} * COVERAGE_SIZE, NO_INDEX) == false)
    {
        return false;
    }
    outLayout.MinimumMetresPerUv = MAX_COORDINATE_METRES;
    outLayout.MaximumMetresPerUv = 0;
    for (uint32 i = 0; i < skin.Triangles.GetSize() && outFailure.Issue == HumanAppearanceIssue::None; ++i)
    {
        const Triangle& triangle = skin.Triangles[i];
        // V runs down the image, so an unmirrored counter-clockwise triangle has a negative signed area.
        const float64 area = -ComputeSignedArea(skin.Vertices[triangle[0]].Uv,
                                                skin.Vertices[triangle[1]].Uv,
                                                skin.Vertices[triangle[2]].Uv);
        if ((area > 0) == false)
        {
            outFailure = {HumanAppearanceIssue::MirroredUv, i, 0, area, 0};
            return true;
        }
        const float64 scale = Sqrt(Length(ComputeNormal(points, triangle)) / area);
        outLayout.MinimumMetresPerUv = Min(outLayout.MinimumMetresPerUv, scale);
        outLayout.MaximumMetresPerUv = Max(outLayout.MaximumMetresPerUv, scale);
        if (scale < tolerances.MinimumMetresPerUv || scale > tolerances.MaximumMetresPerUv)
        {
            const float64 limit =
                scale < tolerances.MinimumMetresPerUv ? tolerances.MinimumMetresPerUv : tolerances.MaximumMetresPerUv;
            outFailure = {HumanAppearanceIssue::UvScale, i, 0, scale, limit};
            return true;
        }
        CoverTriangle(skin, i, owners, outFailure);
    }
    if (outFailure.Issue != HumanAppearanceIssue::None)
    {
        return true;
    }
    Array<uint32> groups;
    Array<Vector3d> normals;
    Array<Vector3d> tangents;
    return TryGroupVertices(skin, groups) == true && TryComputeNormals(skin, groups, points, normals) == true &&
           TryComputeTangents(skin, points, normals, tangents) == true &&
           TryCollectSeams(skin, groups, normals, tangents, outLayout.Seams) == true;
}

float64 MeasureColorSeam(const Array<SeamSample>& seams, const MapTexels& texels, SeamSample& outWorst) noexcept
{
    float64 worst = 0;
    for (const SeamSample& seam : seams)
    {
        const Vector3d difference = SampleTexels(texels, seam.First) - SampleTexels(texels, seam.Second);
        const float64 value = Max(Abs(difference.X), Max(Abs(difference.Y), Abs(difference.Z)));
        if (value > worst)
        {
            worst = value;
            outWorst = seam;
        }
    }
    return worst;
}

float64 MeasureNormalSeam(const Array<SeamSample>& seams, const MapTexels& texels, SeamSample& outWorst) noexcept
{
    float64 worst = 0;
    for (const SeamSample& seam : seams)
    {
        const Vector3d first = DecodeNormal(SampleTexels(texels, seam.First), seam.FirstFrame);
        const Vector3d second = DecodeNormal(SampleTexels(texels, seam.Second), seam.SecondFrame);
        const float64 angle = RadiansToDegrees(Atan2(Length(Cross(first, second)), Dot(first, second)));
        if (angle > worst)
        {
            worst = angle;
            outWorst = seam;
        }
    }
    return worst;
}
} // namespace ludus::content::procedural::human
