#include <ludus/content/voxel/voxel_surface.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::voxel
{
using namespace foundation;

namespace
{
constexpr float64 UNORM_SCALE = 1.0 / voxel_format::UNORM_MAXIMUM;
// Rec. 709 luminance weights of linear red, green and blue.
constexpr float64 REC709_RED = 0.2126;
constexpr float64 REC709_GREEN = 0.7152;
constexpr float64 REC709_BLUE = 0.0722;
constexpr uint32 NO_VERTEX = ~uint32{0};
constexpr usize NO_MESH = ~usize{0};

float32 DecodeUnorm(uint8 value) noexcept
{
    return static_cast<float32>(static_cast<float64>(value) * UNORM_SCALE);
}

usize FindMesh(const Array<VoxelMaterialMesh>& meshes, uint16 material) noexcept
{
    for (usize index = 0; index < meshes.GetSize(); ++index)
    {
        if (meshes[index].Material == material)
        {
            return index;
        }
    }
    return NO_MESH;
}

/// Append one section's faces. inoutRemap holds NO_VERTEX for every chunk vertex on entry and on success.
bool TryAppendSection(const VoxelChunkMesh& chunk,
                      const VoxelMeshSection& section,
                      Array<uint32>& inoutRemap,
                      VoxelMaterialMesh& inoutMesh) noexcept
{
    const usize end = usize{section.FirstIndex} + section.IndexCount;
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        const uint32 source = chunk.Indices[i];
        if (inoutRemap[source] == NO_VERTEX)
        {
            const VoxelMeshVertex& vertex = chunk.Vertices[source];
            if (inoutMesh.PositionGrid.GetSize() >= NO_VERTEX ||
                inoutMesh.PositionGrid.TryAdd(vertex.PositionGrid) == false ||
                inoutMesh.NormalGrid.TryAdd(vertex.NormalGrid) == false || inoutMesh.Uv.TryAdd(vertex.Uv) == false)
            {
                return false;
            }
            inoutRemap[source] = static_cast<uint32>(inoutMesh.PositionGrid.GetSize() - 1);
        }
        if (inoutMesh.Indices.TryAdd(inoutRemap[source]) == false)
        {
            return false;
        }
    }
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        inoutRemap[chunk.Indices[i]] = NO_VERTEX;
    }
    return true;
}
} // namespace

VoxelSurface ResolveVoxelSurface(const VoxelMaterial& material) noexcept
{
    VoxelSurface surface;
    surface.BaseColor = {math::DecodeSrgb(DecodeUnorm(material.Red)),
                         math::DecodeSrgb(DecodeUnorm(material.Green)),
                         math::DecodeSrgb(DecodeUnorm(material.Blue))};
    surface.Roughness = DecodeUnorm(material.Roughness);
    surface.Metallic = DecodeUnorm(material.Metallic);
    if (material.EmissionNits > 0.0F)
    {
        const float64 nits = static_cast<float64>(material.EmissionNits);
        const float64 red = static_cast<float64>(surface.BaseColor.X);
        const float64 green = static_cast<float64>(surface.BaseColor.Y);
        const float64 blue = static_cast<float64>(surface.BaseColor.Z);
        const float64 luminance = REC709_RED * red + REC709_GREEN * green + REC709_BLUE * blue;
        // Black has no tint to normalize, so it emits white.
        surface.EmissionNits = luminance > 0.0
                                   ? math::Vector3{static_cast<float32>(red / luminance * nits),
                                                   static_cast<float32>(green / luminance * nits),
                                                   static_cast<float32>(blue / luminance * nits)}
                                   : math::Vector3{material.EmissionNits, material.EmissionNits, material.EmissionNits};
    }
    return surface;
}

bool TryBuildVoxelMaterialMeshes(const VoxelChunkMeshCache& cache, Array<VoxelMaterialMesh>& outMeshes) noexcept
{
    Array<VoxelMaterialMesh> meshes;
    Array<uint32> remap;
    const VoxelChunkCoordinate counts = cache.GetChunkCounts();
    for (uint32 chunkZ = 0; chunkZ < counts.Z; ++chunkZ)
    {
        for (uint32 chunkY = 0; chunkY < counts.Y; ++chunkY)
        {
            for (uint32 chunkX = 0; chunkX < counts.X; ++chunkX)
            {
                const VoxelChunkMesh* chunkOrNull = cache.GetChunkMeshOrNull({chunkX, chunkY, chunkZ});
                if (chunkOrNull == nullptr)
                {
                    continue;
                }
                while (remap.GetSize() < chunkOrNull->Vertices.GetSize())
                {
                    if (remap.TryAdd(NO_VERTEX) == false)
                    {
                        return false;
                    }
                }
                for (const VoxelMeshSection& section : chunkOrNull->Sections)
                {
                    usize index = FindMesh(meshes, section.Material);
                    if (index == NO_MESH)
                    {
                        index = meshes.GetSize();
                        VoxelMaterialMesh mesh;
                        mesh.Material = section.Material;
                        if (meshes.TryAdd(Move(mesh)) == false)
                        {
                            return false;
                        }
                    }
                    if (TryAppendSection(*chunkOrNull, section, remap, meshes[index]) == false)
                    {
                        return false;
                    }
                }
            }
        }
    }
    outMeshes = Move(meshes);
    return true;
}
} // namespace ludus::content::voxel
