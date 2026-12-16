#include "internal/terrain_normals.h"

#include <ludus/foundation/math/status.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace
{
constexpr usize CORNERS = 3;
math::Vector3 ComputeFace(const Array<Vertex>& vertices, BorrowedView<const uint32> indices, usize first) noexcept
{
    const math::Vector3 a = vertices[indices[first]].Position;
    return math::Cross(vertices[indices[first + 1]].Position - a, vertices[indices[first + 2]].Position - a);
}
} // namespace

rhi::RasterStatus RepairTerrainNormals(BorrowedView<const uint32> indices,
                                       usize vertexLimit,
                                       Array<Vertex>& inoutVertices,
                                       Array<uint32>& outIndices) noexcept
{
    // Keep arbitrary closed meshes, two-sided sheets and reversed winding on their authored path.
    // Validate the whole sheet before splitting. Unaffected inputs need no additional storage.
    using Status = rhi::RasterStatus;
    usize count = 0;
    for (usize first = 0; first < indices.GetSize(); first += CORNERS)
    {
        const math::Vector3 face = ComputeFace(inoutVertices, indices, first);
        if (face.Y <= 0 || math::IsFinite(face) == false)
        {
            return Status::Ready;
        }
        for (usize corner = first; corner < first + CORNERS; ++corner)
        {
            const math::Vector3 normal = inoutVertices[indices[corner]].Normal;
            if (normal.Y <= 0)
            {
                return Status::Ready;
            }
            if (math::Dot(face, normal) <= 0)
            {
                ++count;
            }
        }
    }
    if (count == 0)
    {
        return Status::Ready;
    }
    usize next = inoutVertices.GetSize();
    if (next > vertexLimit || count > vertexLimit - next)
    {
        return Status::InvalidDescription;
    }
    if (outIndices.TryResize(indices.GetSize()) == false || inoutVertices.TryResize(next + count) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize first = 0; first < indices.GetSize(); first += CORNERS)
    {
        const math::Vector3 face = ComputeFace(inoutVertices, indices, first);
        for (usize corner = first; corner < first + CORNERS; ++corner)
        {
            const uint32 index = indices[corner];
            outIndices[corner] = index;
            if (math::Dot(face, inoutVertices[index].Normal) <= 0)
            {
                if (next >= inoutVertices.GetSize())
                {
                    return Status::InvalidDescription;
                }
                Vertex& split = inoutVertices[next];
                split = inoutVertices[index];
                if (math::TryNormalize(face, 0, split.Normal) != math::MathStatus::Success)
                {
                    return Status::InvalidDescription;
                }
                // The original tangent belongs to the other side of the crease. Use the UV derivative frame.
                split.Tangent = {};
                outIndices[corner] = static_cast<uint32>(next);
                ++next;
            }
        }
    }
    return Status::Ready;
}
} // namespace ludus::graphics::renderer::internal
