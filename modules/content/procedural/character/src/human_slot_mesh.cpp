// The byte encoding and assembly of slot meshes.
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

#include "internal/human_slot_mesh.h"

#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using foundation::float32;
using namespace foundation::math;

/// Bytes of one mesh vertex: position, normal and UV.
constexpr usize MESH_VERTEX_BYTES = ((FLOATS_PER_POSITION * 2) + FLOATS_PER_UV) * sizeof(float32);
constexpr usize MESH_TRIANGLE_BYTES = CORNERS * sizeof(uint32);

bool TryAppendFloats(Vector3d value, Array<float32>& inoutValues) noexcept
{
    return inoutValues.TryAdd(static_cast<float32>(value.X)) == true &&
           inoutValues.TryAdd(static_cast<float32>(value.Y)) == true &&
           inoutValues.TryAdd(static_cast<float32>(value.Z)) == true;
}

void WriteFloats(const Array<float32>& values, usize begin, usize count, GenerationByteWriter& inoutWriter) noexcept
{
    for (usize i = begin; i < begin + count; ++i)
    {
        inoutWriter.WriteUInt32(std::bit_cast<uint32>(values[i]));
    }
}

bool TryReadFloats(GenerationByteReader& inoutReader, usize count, Array<float32>& inoutValues) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        if (inoutValues.TryAdd(std::bit_cast<float32>(inoutReader.ReadUInt32())) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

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

void WriteMesh(const HumanSlotMesh& mesh, GenerationByteWriter& inoutWriter) noexcept
{
    const usize vertexCount = mesh.Positions.GetSize() / FLOATS_PER_POSITION;
    WriteVector(mesh.Origin, inoutWriter);
    inoutWriter.WriteUInt32(static_cast<uint32>(vertexCount));
    inoutWriter.WriteUInt32(static_cast<uint32>(mesh.Indices.GetSize() / CORNERS));
    for (usize i = 0; i < vertexCount; ++i)
    {
        WriteFloats(mesh.Positions, i * FLOATS_PER_POSITION, FLOATS_PER_POSITION, inoutWriter);
        WriteFloats(mesh.Normals, i * FLOATS_PER_POSITION, FLOATS_PER_POSITION, inoutWriter);
        WriteFloats(mesh.TextureCoordinates, i * FLOATS_PER_UV, FLOATS_PER_UV, inoutWriter);
    }
    for (uint32 index : mesh.Indices)
    {
        inoutWriter.WriteUInt32(index);
    }
}

bool TryReadMeshSpan(Input product,
                     usize vertexLimit,
                     usize triangleLimit,
                     GenerationByteReader& inoutReader,
                     MeshSpan& outMesh) noexcept
{
    outMesh.Origin = ReadVector(inoutReader);
    outMesh.VertexCount = inoutReader.ReadUInt32();
    outMesh.TriangleCount = inoutReader.ReadUInt32();
    if (inoutReader.HasFailed() == true || outMesh.VertexCount == 0 || outMesh.VertexCount > vertexLimit ||
        outMesh.TriangleCount == 0 || outMesh.TriangleCount > triangleLimit)
    {
        return false;
    }
    const usize vertexBytes = usize{outMesh.VertexCount} * MESH_VERTEX_BYTES;
    const usize byteCount = vertexBytes + (usize{outMesh.TriangleCount} * MESH_TRIANGLE_BYTES);
    if (inoutReader.GetRemainingSize() < byteCount)
    {
        return false;
    }
    outMesh.Bytes = {product.GetDataOrNull() + (product.GetSize() - inoutReader.GetRemainingSize()), byteCount};
    for (usize offset = 0; offset < byteCount; offset += sizeof(uint32))
    {
        const uint32 value = inoutReader.ReadUInt32();
        const bool isIndex = offset >= vertexBytes;
        if (isIndex == true ? value >= outMesh.VertexCount : IsFinite(std::bit_cast<float32>(value)) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryDecodeMesh(const MeshSpan& span, HumanSlotMesh& outMesh) noexcept
{
    GenerationByteReader reader(span.Bytes);
    outMesh.Origin = span.Origin;
    for (uint32 i = 0; i < span.VertexCount; ++i)
    {
        if (TryReadFloats(reader, FLOATS_PER_POSITION, outMesh.Positions) == false ||
            TryReadFloats(reader, FLOATS_PER_POSITION, outMesh.Normals) == false ||
            TryReadFloats(reader, FLOATS_PER_UV, outMesh.TextureCoordinates) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < usize{span.TriangleCount} * CORNERS; ++i)
    {
        if (outMesh.Indices.TryAdd(reader.ReadUInt32()) == false)
        {
            return false;
        }
    }
    return reader.IsAtEnd();
}
} // namespace ludus::content::procedural::human
