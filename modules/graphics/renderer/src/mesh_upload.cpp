#include "internal/mesh_upload.h"

namespace ludus::graphics::renderer::internal
{
namespace
{
/// Shortest part of an authored tangent that is perpendicular to the normal.
constexpr float32 MINIMUM_TANGENT_LENGTH = 1e-8F;

bool IsColorValid(const math::Vector4& color) noexcept
{
    return math::IsFinite(color) == true && color.X >= 0 && color.Y >= 0 && color.Z >= 0 && color.W >= 0 &&
           color.X <= 1 && color.Y <= 1 && color.Z <= 1 && color.W <= 1;
}

bool IsTangentValid(const math::Vector4& tangent, const math::Vector3& authoredNormal) noexcept
{
    math::Vector3 normal;
    if (math::IsFinite(tangent) == false || (tangent.W != 0 && tangent.W != 1 && tangent.W != -1) ||
        math::TryNormalize(authoredNormal, normal) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Vector3 axis{tangent.X, tangent.Y, tangent.Z};
    return tangent.W == 0 || math::Length(axis - normal * math::Dot(normal, axis)) > MINIMUM_TANGENT_LENGTH;
}
} // namespace

bool AreVerticesValid(const MeshDescription& mesh, IndexRange run) noexcept
{
    for (usize i = run.First; i < run.End; ++i)
    {
        if (math::IsFinite(mesh.Positions[i]) == false ||
            (mesh.Texcoords != nullptr && math::IsFinite(mesh.Texcoords[i]) == false) ||
            (mesh.BakeTexcoords != nullptr && math::IsFinite(mesh.BakeTexcoords[i]) == false) ||
            (mesh.Normals != nullptr &&
             (math::IsFinite(mesh.Normals[i]) == false || math::Length(mesh.Normals[i]) == 0)) ||
            (mesh.MaterialTexcoords1.IsEmpty() == false && math::IsFinite(mesh.MaterialTexcoords1[i]) == false) ||
            (mesh.Colors.IsEmpty() == false && IsColorValid(mesh.Colors[i]) == false) ||
            (mesh.Tangents.IsEmpty() == false && IsTangentValid(mesh.Tangents[i], mesh.Normals[i]) == false))
        {
            return false;
        }
    }
    return true;
}

bool AreIndicesValid(const MeshDescription& mesh, IndexRange run) noexcept
{
    for (usize i = run.First; i < run.End; ++i)
    {
        if (mesh.Indices[i] >= mesh.VertexCount)
        {
            return false;
        }
    }
    return true;
}

void WriteVertices(const MeshDescription& mesh, IndexRange run, BorrowedView<Vertex> outVertices) noexcept
{
    LUDUS_ASSERT(outVertices.GetSize() >= run.End - run.First);
    for (usize i = run.First; i < run.End; ++i)
    {
        const math::Vector2 uv = mesh.Texcoords != nullptr ? mesh.Texcoords[i] : math::Vector2{};
        math::Vector3 normal{0, 0, 1};
        if (mesh.Normals != nullptr)
        {
            static_cast<void>(math::TryNormalize(mesh.Normals[i], normal));
        }
        math::Vector4 tangent{};
        if (mesh.Tangents.IsEmpty() == false)
        {
            const math::Vector4 source = mesh.Tangents[i];
            math::Vector3 axis{source.X, source.Y, source.Z};
            if (source.W != 0)
            {
                static_cast<void>(math::TryNormalize(axis - normal * math::Dot(normal, axis), axis));
            }
            else
            {
                axis = {};
            }
            tangent = {axis.X, axis.Y, axis.Z, source.W};
        }
        outVertices[i - run.First] = {mesh.Positions[i],
                                      uv,
                                      normal,
                                      mesh.BakeTexcoords != nullptr ? mesh.BakeTexcoords[i] : uv,
                                      tangent,
                                      mesh.Colors.IsEmpty() == false ? mesh.Colors[i] : math::Vector4{1, 1, 1, 1},
                                      mesh.MaterialTexcoords1.IsEmpty() == false ? mesh.MaterialTexcoords1[i] : uv};
    }
}

math::Aabb3 ComputePositionBounds(const math::Vector3* positions, IndexRange run) noexcept
{
    math::Aabb3 bounds = math::EmptyAabb3();
    for (usize i = run.First; i < run.End; ++i)
    {
        bounds = math::Merge(bounds, {positions[i], positions[i]});
    }
    return bounds;
}

void UpdateBlockBounds(const MeshUpdate& update, BlockBudget budget, Array<math::Aabb3>& inoutBlocks) noexcept
{
    const MeshDescription& mesh = update.Geometry;
    const usize count = (mesh.IndexCount - 1) / INDICES_PER_BLOCK + 1;
    if (inoutBlocks.IsEmpty() == true || count < MINIMUM_BLOCKS || count > MAXIMUM_BLOCKS ||
        (count > inoutBlocks.GetCapacity() && count > budget.AvailableBytes / sizeof(math::Aabb3)) ||
        inoutBlocks.TryResize(count) == false)
    {
        inoutBlocks = {};
        BuildBlockBounds(mesh.Positions, mesh.Indices, mesh.IndexCount, budget, inoutBlocks);
        return;
    }
    for (const IndexRange& run : update.Indices)
    {
        for (usize first = run.First; first < run.End; first += INDICES_PER_BLOCK)
        {
            inoutBlocks[first / INDICES_PER_BLOCK] =
                ComputeBlockBounds(mesh.Positions, mesh.Indices, mesh.IndexCount, first);
        }
    }
}
} // namespace ludus::graphics::renderer::internal
