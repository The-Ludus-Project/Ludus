#include "mesh_simplifier.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::character_demo::testing
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::uint32;
using foundation::usize;
namespace math = foundation::math;
constexpr usize CORNERS = 3;
constexpr usize QUADRIC_TERMS = 10;
/// An edge of a closed manifold has exactly two common neighbours when its collapse keeps the topology.
constexpr usize MANIFOLD_NEIGHBOURS = 2;
/// Least cosine between a face normal before and after a collapse.
constexpr float32 MINIMUM_NORMAL_COSINE = 0.2F;

/// Points with Dot(Normal, point) + Offset == 0.
struct Plane final
{
    math::Vector3 Normal; ///< Unit length.
    float64 Offset = 0;
};
/// Symmetric quadratic form of squared plane distances, area weighted.
struct Quadric final
{
    StaticArray<float64, QUADRIC_TERMS> Terms{};

    void AddPlane(const Plane& face, float64 weight) noexcept
    {
        const StaticArray<float64, CORNERS + 1> plane{{static_cast<float64>(face.Normal.X),
                                                       static_cast<float64>(face.Normal.Y),
                                                       static_cast<float64>(face.Normal.Z),
                                                       face.Offset}};
        usize term = 0;
        for (usize row = 0; row < plane.GetSize(); ++row)
        {
            for (usize column = row; column < plane.GetSize(); ++column)
            {
                Terms[term] += weight * plane[row] * plane[column];
                ++term;
            }
        }
    }
    void Add(const Quadric& other) noexcept
    {
        for (usize i = 0; i < Terms.GetSize(); ++i)
        {
            Terms[i] += other.Terms[i];
        }
    }
    [[nodiscard]] float64 Evaluate(math::Vector3 position) const noexcept
    {
        const StaticArray<float64, CORNERS + 1> point{
            {static_cast<float64>(position.X), static_cast<float64>(position.Y), static_cast<float64>(position.Z), 1}};
        float64 sum = 0;
        usize term = 0;
        for (usize row = 0; row < point.GetSize(); ++row)
        {
            for (usize column = row; column < point.GetSize(); ++column)
            {
                sum += (row == column ? 1.0 : 2.0) * Terms[term] * point[row] * point[column];
                ++term;
            }
        }
        return sum;
    }
};
struct Face final
{
    StaticArray<uint32, CORNERS> Vertices{};
    bool IsRemoved = false;

    [[nodiscard]] bool Contains(uint32 vertex) const noexcept
    {
        return Vertices[0] == vertex || Vertices[1] == vertex || Vertices[2] == vertex;
    }
};
math::Vector3 ComputeAreaNormal(const PosedPositions& positions, const StaticArray<uint32, CORNERS>& corners) noexcept
{
    return math::Cross(positions[corners[1]] - positions[corners[0]], positions[corners[2]] - positions[corners[0]]);
}

/// Common neighbours of an edge, counting each vertex once.
usize CountCommonNeighbours(const Array<Face>& faces, uint32 from, uint32 into) noexcept
{
    usize common = 0;
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        if (faces[i].IsRemoved == true || faces[i].Contains(from) == false)
        {
            continue;
        }
        for (const uint32 vertex : faces[i].Vertices)
        {
            if (vertex == from || vertex == into)
            {
                continue;
            }
            bool isAdjacent = false;
            for (const Face& face : faces)
            {
                isAdjacent = isAdjacent == true ||
                             (face.IsRemoved == false && face.Contains(vertex) == true && face.Contains(into) == true);
            }
            // Each neighbour of an interior vertex lies in two of its faces.
            common += isAdjacent == true ? 1 : 0;
        }
    }
    return common / 2;
}
bool IsCollapseValid(const Array<Face>& faces,
                     BorrowedView<const PosedPositions> poses,
                     uint32 from,
                     uint32 into) noexcept
{
    for (const Face& face : faces)
    {
        if (face.IsRemoved == true || face.Contains(from) == false || face.Contains(into) == true)
        {
            continue;
        }
        StaticArray<uint32, CORNERS> moved = face.Vertices;
        for (uint32& vertex : moved)
        {
            vertex = vertex == from ? into : vertex;
        }
        for (const PosedPositions& pose : poses)
        {
            const math::Vector3 before = ComputeAreaNormal(pose, face.Vertices);
            const math::Vector3 after = ComputeAreaNormal(pose, moved);
            if (math::Dot(before, after) <= MINIMUM_NORMAL_COSINE * math::Length(before) * math::Length(after))
            {
                return false;
            }
        }
    }
    return CountCommonNeighbours(faces, from, into) == MANIFOLD_NEIGHBOURS;
}
struct Collapse final
{
    float64 Cost = 0;
    uint32 From = 0;
    uint32 Into = 0;
};
} // namespace

bool TrySimplify(BorrowedView<const PosedPositions> poses,
                 BorrowedView<const uint32> indices,
                 usize triangleBudget,
                 Array<uint32>& outIndices) noexcept
{
    if (poses.GetSize() == 0 || indices.GetSize() == 0)
    {
        return false;
    }
    const usize vertexCount = poses[0].GetSize();
    Array<Face> faces;
    Array<Quadric> quadrics;
    Array<Collapse> candidates;
    if (faces.TryResize(indices.GetSize() / CORNERS) == false ||
        quadrics.TryResize(vertexCount * poses.GetSize()) == false ||
        candidates.TryEnsureCapacity(indices.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        faces[i].Vertices = {{indices[i * CORNERS], indices[i * CORNERS + 1], indices[i * CORNERS + 2]}};
        for (usize pose = 0; pose < poses.GetSize(); ++pose)
        {
            const math::Vector3 areaNormal = ComputeAreaNormal(poses[pose], faces[i].Vertices);
            math::Vector3 normal;
            if (math::TryNormalize(areaNormal, normal) != math::MathStatus::Success)
            {
                continue;
            }
            const float64 offset = -static_cast<float64>(math::Dot(normal, poses[pose][faces[i].Vertices[0]]));
            for (const uint32 vertex : faces[i].Vertices)
            {
                quadrics[vertex * poses.GetSize() + pose].AddPlane({normal, offset},
                                                                   static_cast<float64>(math::Length(areaNormal)));
            }
        }
    }
    usize remaining = faces.GetSize();
    while (remaining > triangleBudget)
    {
        candidates.Clear();
        for (const Face& face : faces)
        {
            for (usize corner = 0; corner < CORNERS && face.IsRemoved == false; ++corner)
            {
                // Both windings of an edge occur, so this lists each edge once per direction.
                Collapse candidate{ .From = face.Vertices[corner], .Into = face.Vertices[(corner + 1) % CORNERS] };
                for (usize pose = 0; pose < poses.GetSize(); ++pose)
                {
                    const math::Vector3 position = poses[pose][candidate.Into];
                    candidate.Cost += quadrics[candidate.From * poses.GetSize() + pose].Evaluate(position) +
                                      quadrics[candidate.Into * poses.GetSize() + pose].Evaluate(position);
                }
                if (candidates.TryAdd(candidate) == false)
                {
                    return false;
                }
            }
        }
        // Take the cheapest valid collapse; rejected candidates are skipped in cost order.
        bool isCollapsed = false;
        while (isCollapsed == false && candidates.GetSize() > 0)
        {
            usize best = 0;
            for (usize i = 1; i < candidates.GetSize(); ++i)
            {
                best = candidates[i].Cost < candidates[best].Cost ? i : best;
            }
            const Collapse chosen = candidates[best];
            candidates[best] = candidates[candidates.GetSize() - 1];
            candidates.RemoveLast();
            if (IsCollapseValid(faces, poses, chosen.From, chosen.Into) == false)
            {
                continue;
            }
            for (Face& face : faces)
            {
                if (face.IsRemoved == true || face.Contains(chosen.From) == false)
                {
                    continue;
                }
                if (face.Contains(chosen.Into) == true)
                {
                    face.IsRemoved = true;
                    --remaining;
                    continue;
                }
                for (uint32& vertex : face.Vertices)
                {
                    vertex = vertex == chosen.From ? chosen.Into : vertex;
                }
            }
            for (usize pose = 0; pose < poses.GetSize(); ++pose)
            {
                quadrics[chosen.Into * poses.GetSize() + pose].Add(quadrics[chosen.From * poses.GetSize() + pose]);
            }
            isCollapsed = true;
        }
        if (isCollapsed == false)
        {
            return false;
        }
    }
    outIndices.Clear();
    for (const Face& face : faces)
    {
        for (usize corner = 0; corner < CORNERS && face.IsRemoved == false; ++corner)
        {
            if (outIndices.TryAdd(face.Vertices[corner]) == false)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::character_demo::testing
