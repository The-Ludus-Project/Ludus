#include "internal/render_graph_scene_resources.h"
#include "internal/foliage.h"
#include "internal/mesh_changes.h"
#include "internal/mesh_upload.h"
#include "internal/raster_mesh_light_grid.h"
#include "internal/raster_mesh_light_shadows.h"
#include "internal/raster_mesh_lights.h"
#include "internal/scene_material.h"
#include "internal/scene_material_validation.h"
#include <ludus/graphics/renderer/deferred_layout.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>
#include <ludus/graphics/rhi/device.h>

#include <cstring>
#include <new>

// Thanks to Alegruz, "Efficient Rendering Study Notes" (19 July 2022),
// sections "Forward Rendering" and "Single Pass Lighting": scene material/light inputs
// feed one geometry shading pass. The portable clustered extension reuses L5's
// conservative spatial grid and full-list overflow fallback. Design and limits:
// docs/architecture/shared-scene-shader-contract.md#authored-forward-material-execution
// https://alegruz.github.io/graphics/2022/07/19/efficient-rendering-study-notes.html
namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace scene_format = content::scene_format;
using Status = rhi::RasterStatus;
namespace
{
constexpr usize RETAINED_GENERATION_COUNT = 3;
constexpr usize CACHE_MESH_COUNT = format::MAX_ITEMS * RETAINED_GENERATION_COUNT;
constexpr usize MATERIAL_TEXTURE_COUNT = 3;
constexpr usize DRAW_TEXTURE_COUNT = MATERIAL_TEXTURE_COUNT + 1;
constexpr usize CACHE_TEXTURE_COUNT = format::MAX_ITEMS * DRAW_TEXTURE_COUNT * RETAINED_GENERATION_COUNT;
constexpr usize CHANNEL_COUNT = 4;
constexpr usize TRIANGLE_CORNER_COUNT = 3;
/// World-space margin for the sky visibility maps.
constexpr math::Vector3 SKY_VISIBILITY_BOUNDS_PADDING_METRES{0.5F, 0.5F, 0.5F};

[[nodiscard]] bool IsDisplayEmissionScaleValid(float32 scale) noexcept
{
    return math::IsFinite(scale) == true && scale >= 0 && scale <= 1;
}

bool IsDirectionalShadowCandidate(const DirectLight& light) noexcept
{
    return light.Kind == LightKind::Directional && light.ShouldCastRasterShadows == true && light.Intensity > 0 &&
           light.Color != math::Vector3{};
}
float32 GetDirectionalShadowPriority(const DirectLight& light) noexcept
{
    return light.Intensity * math::Max(light.Color.X, math::Max(light.Color.Y, light.Color.Z));
}
/// Whether left takes a directional map before right: brighter first, then the lower source ID.
bool PrecedesDirectionalShadow(const DirectLight& left, const DirectLight& right) noexcept
{
    const float32 leftPriority = GetDirectionalShadowPriority(left);
    const float32 rightPriority = GetDirectionalShadowPriority(right);
    return leftPriority > rightPriority || (leftPriority == rightPriority && left.SourceId < right.SourceId);
}
/// Give up to MAX_DIRECTIONAL_SHADOW_REGIONS eligible directional lights a map fitted to the scene bounds, brightest
/// first. Every map an Atmosphere's Sun and Moon need is present, so neither lights the scene through its casters.
/// @return Ready with the regions, their count and the eligible lights left without a map; failure preserves outputs.
Status BuildDirectionalShadowRegions(BorrowedView<const DirectLight> lights,
                                     const math::Aabb3& boundsWorld,
                                     DeferredShadowAtlas& outAtlas,
                                     uint32& outUnshadowed) noexcept
{
    StaticArray<ShadowRegion, MAX_DIRECTIONAL_SHADOW_REGIONS> regions{};
    uint32 count = 0;
    uint32 unshadowed = 0;
    if (math::IsEmpty(boundsWorld) == false)
    {
        StaticArray<const DirectLight*, MAX_DIRECTIONAL_SHADOW_REGIONS> selected{};
        for (usize index = 0; index < lights.GetSize(); ++index)
        {
            const DirectLight& light = lights[index];
            if (IsDirectionalShadowCandidate(light) == false)
            {
                continue;
            }
            // Insert into the brightest-first selection; a light pushed past the capacity stays unshadowed.
            usize position = count;
            while (position > 0 && PrecedesDirectionalShadow(light, *selected[position - 1]) == true)
            {
                --position;
            }
            if (position == MAX_DIRECTIONAL_SHADOW_REGIONS)
            {
                ++unshadowed;
                continue;
            }
            if (count == MAX_DIRECTIONAL_SHADOW_REGIONS)
            {
                ++unshadowed;
            }
            else
            {
                ++count;
            }
            for (usize slot = count - 1; slot > position; --slot)
            {
                selected[slot] = selected[slot - 1];
            }
            selected[position] = &light;
        }
        for (uint32 index = 0; index < count; ++index)
        {
            ShadowRegion& region = regions[index];
            region.Light = *selected[index];
            region.Interior = GetDirectionalShadowInterior(index);
            const Status status = BuildDirectionalShadowMatrix(boundsWorld,
                                                               region.Light.Direction,
                                                               region.Interior.Width,
                                                               region.WorldToClip);
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    for (uint32 index = 0; index < count; ++index)
    {
        outAtlas.Directional[index] = regions[index];
    }
    outAtlas.DirectionalCount = count;
    outAtlas.SkyCount = 0;
    outUnshadowed = unshadowed;
    return Status::Ready;
}
/// Fit one orthographic map per SKY_VISIBILITY_DIRECTION_COUNT direction to the scene bounds, in the reserved square
/// after the directional maps, so the resolve can tell which sky directions a receiver sees past the scene.
/// @return Ready with SkyCount set; failure preserves inoutAtlas.
Status BuildSkyVisibilityRegions(const math::Aabb3& boundsWorld, DeferredShadowAtlas& inoutAtlas) noexcept
{
    if (math::IsEmpty(boundsWorld) == true)
    {
        inoutAtlas.SkyCount = 0;
        return Status::Ready;
    }
    StaticArray<ShadowRegion, SKY_VISIBILITY_DIRECTION_COUNT> regions{};
    for (uint32 direction = 0; direction < SKY_VISIBILITY_DIRECTION_COUNT; ++direction)
    {
        ShadowRegion& region = regions[direction];
        region.Interior =
            GetSkyVisibilityInterior(GetDirectionalShadowInterior(inoutAtlas.DirectionalCount), direction);
        const Status status = BuildDirectionalShadowMatrix({boundsWorld.Min - SKY_VISIBILITY_BOUNDS_PADDING_METRES,
                                                            boundsWorld.Max + SKY_VISIBILITY_BOUNDS_PADDING_METRES},
                                                           -GetSkyVisibilityDirection(direction),
                                                           region.Interior.Width,
                                                           region.WorldToClip);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    for (uint32 direction = 0; direction < SKY_VISIBILITY_DIRECTION_COUNT; ++direction)
    {
        inoutAtlas.Directional[inoutAtlas.DirectionalCount + inoutAtlas.NearCount + direction] = regions[direction];
    }
    inoutAtlas.SkyCount = SKY_VISIBILITY_DIRECTION_COUNT;
    return Status::Ready;
}
// Narrow only the projected XY window. The depth row and caster submission still include remote terrain.
void BuildLocalSkyVisibilityRegions(DeferredShadowAtlas& inoutAtlas) noexcept
{
    const rhi::RasterRectangle square = GetDirectionalShadowInterior(inoutAtlas.DirectionalCount + 1);
    for (uint32 direction = 0; direction < inoutAtlas.SkyCount; ++direction)
    {
        const uint32 index = inoutAtlas.DirectionalCount + inoutAtlas.NearCount + direction;
        ShadowRegion& region = inoutAtlas.Directional[index + inoutAtlas.SkyCount];
        region = inoutAtlas.Directional[index];
        region.Interior = GetSkyVisibilityInterior(square, direction);
        math::Matrix4 rows = math::Transpose(region.WorldToClip);
        for (usize axis = 0; axis < 2; ++axis)
        {
            const math::Vector4 row = rows.Columns[axis];
            const math::Vector3 basis{row.X, row.Y, row.Z};
            const math::Vector3 scaled = basis / (math::Length(basis) * SKY_VISIBILITY_LOCAL_RADIUS_METRES);
            rows.Columns[axis] = {scaled.X, scaled.Y, scaled.Z, -math::Dot(scaled, inoutAtlas.SkyAnchorWorld)};
        }
        region.WorldToClip = math::Transpose(rows);
    }
    inoutAtlas.LocalSkyCount = inoutAtlas.SkyCount;
}
bool HasRoomScaleBounds(const math::Aabb3& boundsWorld) noexcept
{
    const math::Vector3 sizeWorld = boundsWorld.Max - boundsWorld.Min;
    return math::Max(sizeWorld.X, math::Max(sizeWorld.Y, sizeWorld.Z)) <= SKY_VISIBILITY_LOCAL_RADIUS_METRES;
}
// A cook may merge the room and surrounding terrain into a single material mesh. In that
// case choose the first room-scale triangle in index order, using its bounds in world metres.
bool TryFindSkyAnchor(const MeshDescription& geometry,
                      const math::Affine3& meshToWorld,
                      const math::Aabb3& boundsWorld,
                      math::Vector3& outAnchorWorld) noexcept
{
    constexpr float32 CELL_METRES = SKY_VISIBILITY_LOCAL_RADIUS_METRES;
    math::Aabb3 anchorBounds = boundsWorld;
    if (HasRoomScaleBounds(boundsWorld) == false)
    {
        bool hasAnchor = false;
        for (usize first = 0; first + TRIANGLE_CORNER_COUNT <= geometry.IndexCount; first += TRIANGLE_CORNER_COUNT)
        {
            math::Aabb3 triangleWorld = math::EmptyAabb3();
            for (usize corner = 0; corner < TRIANGLE_CORNER_COUNT; ++corner)
            {
                const math::Vector3 pointWorld =
                    math::TransformPoint(meshToWorld, geometry.Positions[geometry.Indices[first + corner]]);
                triangleWorld = math::Merge(triangleWorld, {pointWorld, pointWorld});
            }
            if (HasRoomScaleBounds(triangleWorld) == true)
            {
                anchorBounds = triangleWorld;
                hasAnchor = true;
                break;
            }
        }
        if (hasAnchor == false)
        {
            return false;
        }
    }
    const math::Vector3 centerWorld = anchorBounds.Min + (anchorBounds.Max - anchorBounds.Min) * 0.5F;
    const auto snap = [](float32 metres) noexcept {
        return static_cast<float32>(
                   math::Floor(static_cast<float64>(metres) / static_cast<float64>(CELL_METRES) + 0.5)) *
               CELL_METRES;
    };
    outAnchorWorld = {snap(centerWorld.X), snap(centerWorld.Y), snap(centerWorld.Z)};
    return true;
}
enum MeshKeyPart : uint8
{
    POSITIONS,
    INDICES,
    TEXCOORDS,
    NORMALS,
    BAKE_TEXCOORDS,
    TANGENTS,
    COLORS,
    MATERIAL_TEXCOORDS,
    MESH_KEY_PART_COUNT,
};
constexpr usize NO_RESOURCE = ~usize{0};
/// Copies kept of one identified mesh: the drawn one, one that the GPU can still read, and one to write.
constexpr usize IDENTIFIED_MESH_COPIES = 3;
/// Largest probe irradiance multiplier the renderer's bounded-colour admission accepts.
constexpr float32 MAX_PROBE_IRRADIANCE_SCALE = 10000;
// Separate CPU identity-copy budget, covering current/pending/idle assets together.
// RHI independently admits GPU allocations and upload staging against its device budgets.
constexpr usize CACHE_IDENTITY_BYTES = usize{128} * 1024 * 1024 * (sizeof(usize) > sizeof(uint32) ? 8 : 1);
// A 4096x2048 source retains RGBA32F and its sampling distribution, with a
// temporary RGB32F encoding during preparation. Keep this peak separate from texel upload bytes.
constexpr usize ENVIRONMENT_CPU_BYTES = usize{384} * 1024 * 1024;
constexpr uint32 ENVIRONMENT_FILTER_WIDTH = 32;
constexpr uint32 ENVIRONMENT_FILTER_SAMPLES = 16;
bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
bool AreBytesEqual(const Array<uint8>& left, const Array<uint8>& right) noexcept
{
    return left.GetSize() == right.GetSize() &&
           (left.IsEmpty() == true || std::memcmp(left.GetData(), right.GetData(), left.GetSize()) == 0);
}
bool ContainsSourceId(BorrowedView<const uint64> sourceIds, uint64 sourceId) noexcept
{
    for (const uint64 candidate : sourceIds)
    {
        if (candidate == sourceId)
        {
            return true;
        }
    }
    return false;
}
template <typename T>
bool Append(Array<uint8>& inoutBytes, const T* valuesOrNull, usize count) noexcept
{
    usize bytes = 0;
    if (TryMultiply(count, sizeof(T), bytes) == false || bytes > CACHE_IDENTITY_BYTES ||
        inoutBytes.GetSize() > CACHE_IDENTITY_BYTES - bytes || (count != 0 && valuesOrNull == nullptr))
    {
        return false;
    }
    return bytes == 0 || inoutBytes.TryAddRange({reinterpret_cast<const uint8*>(valuesOrNull), bytes}) == true;
}
/// Whether the streams agree with the counts. CreateMesh and updateMesh check the values.
bool IsMeshComplete(const MeshDescription& mesh) noexcept
{
    return mesh.VertexCount != 0 && mesh.IndexCount != 0 && mesh.IndexCount % TRIANGLE_CORNER_COUNT == 0 &&
           mesh.Positions != nullptr && mesh.Indices != nullptr && mesh.Normals != nullptr &&
           mesh.Tangents.IsValid() == true && mesh.Colors.IsValid() == true &&
           mesh.MaterialTexcoords1.IsValid() == true &&
           (mesh.Tangents.IsEmpty() == true || mesh.Tangents.GetSize() == mesh.VertexCount) &&
           (mesh.Colors.IsEmpty() == true || mesh.Colors.GetSize() == mesh.VertexCount) &&
           (mesh.MaterialTexcoords1.IsEmpty() == true || mesh.MaterialTexcoords1.GetSize() == mesh.VertexCount);
}
bool MakeMeshKey(const MeshDescription& mesh, Array<uint8>& outBytes) noexcept
{
    if (IsMeshComplete(mesh) == false)
    {
        return false;
    }
    const StaticArray<usize, MESH_KEY_PART_COUNT> counts{{mesh.VertexCount,
                                                          mesh.IndexCount,
                                                          mesh.Texcoords == nullptr ? 0 : mesh.VertexCount,
                                                          mesh.VertexCount,
                                                          mesh.BakeTexcoords == nullptr ? 0 : mesh.VertexCount,
                                                          mesh.Tangents.GetSize(),
                                                          mesh.Colors.GetSize(),
                                                          mesh.MaterialTexcoords1.GetSize()}};
    return Append(outBytes, counts.GetData(), counts.GetSize()) == true &&
           Append(outBytes, mesh.Positions, counts[POSITIONS]) == true &&
           Append(outBytes, mesh.Indices, counts[INDICES]) == true &&
           Append(outBytes, mesh.Texcoords, counts[TEXCOORDS]) == true &&
           Append(outBytes, mesh.Normals, counts[NORMALS]) == true &&
           Append(outBytes, mesh.BakeTexcoords, counts[BAKE_TEXCOORDS]) == true &&
           Append(outBytes, mesh.Tangents.GetDataOrNull(), counts[TANGENTS]) == true &&
           Append(outBytes, mesh.Colors.GetDataOrNull(), counts[COLORS]) == true &&
           Append(outBytes, mesh.MaterialTexcoords1.GetDataOrNull(), counts[MATERIAL_TEXCOORDS]) == true;
}
struct SurfaceChartMesh final
{
    Array<math::Vector3> PositionsMesh;
    Array<math::Vector3> NormalsMesh;
    Array<math::Vector2> MaterialTexcoords;
    Array<math::Vector2> SecondaryTexcoords;
    Array<math::Vector2> BakeTexcoords;
    Array<math::Vector4> TangentsMesh;
    Array<math::Vector4> Colors;
    Array<uint32> Indices;
};

template <typename T>
bool ExpandChartAttribute(const MeshDescription& mesh, const T* valuesOrNull, Array<T>& outValues) noexcept
{
    if (valuesOrNull == nullptr)
    {
        return true;
    }
    if (outValues.TryResize(mesh.IndexCount) == false)
    {
        return false;
    }
    for (usize index = 0; index < mesh.IndexCount; ++index)
    {
        outValues[index] = valuesOrNull[mesh.Indices[index]];
    }
    return true;
}

bool BuildSurfaceChartMesh(const MeshDescription& source,
                           const scene_format::BakeChartLayout& layout,
                           SurfaceChartMesh& outMesh,
                           MeshDescription& outGeometry) noexcept
{
    if (source.Positions == nullptr || source.Normals == nullptr || source.Indices == nullptr ||
        source.IndexCount > scene_format::MAX_VERTICES || source.Tangents.IsValid() == false ||
        source.Colors.IsValid() == false || source.MaterialTexcoords1.IsValid() == false ||
        (source.Tangents.IsEmpty() == false && source.Tangents.GetSize() != source.VertexCount) ||
        (source.Colors.IsEmpty() == false && source.Colors.GetSize() != source.VertexCount) ||
        (source.MaterialTexcoords1.IsEmpty() == false && source.MaterialTexcoords1.GetSize() != source.VertexCount))
    {
        return false;
    }
    for (usize index = 0; index < source.IndexCount; ++index)
    {
        if (source.Indices[index] >= source.VertexCount)
        {
            return false;
        }
    }
    if (ExpandChartAttribute(source, source.Positions, outMesh.PositionsMesh) == false ||
        ExpandChartAttribute(source, source.Normals, outMesh.NormalsMesh) == false ||
        ExpandChartAttribute(source, source.Texcoords, outMesh.MaterialTexcoords) == false ||
        ExpandChartAttribute(source, source.MaterialTexcoords1.GetDataOrNull(), outMesh.SecondaryTexcoords) == false ||
        ExpandChartAttribute(source, source.Tangents.GetDataOrNull(), outMesh.TangentsMesh) == false ||
        ExpandChartAttribute(source, source.Colors.GetDataOrNull(), outMesh.Colors) == false ||
        outMesh.BakeTexcoords.TryResize(source.IndexCount) == false ||
        outMesh.Indices.TryResize(source.IndexCount) == false)
    {
        return false;
    }
    for (usize index = 0; index < source.IndexCount; ++index)
    {
        if (scene_format::TryGetBakeChartUv(layout,
                                            static_cast<uint32>(index / TRIANGLE_CORNER_COUNT),
                                            static_cast<uint32>(index % TRIANGLE_CORNER_COUNT),
                                            outMesh.BakeTexcoords[index].X,
                                            outMesh.BakeTexcoords[index].Y) == false)
        {
            return false;
        }
        outMesh.Indices[index] = static_cast<uint32>(index);
    }
    outGeometry = source;
    outGeometry.Positions = outMesh.PositionsMesh.GetData();
    outGeometry.Normals = outMesh.NormalsMesh.GetData();
    outGeometry.VertexCount = source.IndexCount;
    outGeometry.Indices = outMesh.Indices.GetData();
    outGeometry.Texcoords = outMesh.MaterialTexcoords.GetData();
    outGeometry.BakeTexcoords = outMesh.BakeTexcoords.GetData();
    outGeometry.Tangents = {outMesh.TangentsMesh.GetData(), outMesh.TangentsMesh.GetSize()};
    outGeometry.Colors = {outMesh.Colors.GetData(), outMesh.Colors.GetSize()};
    outGeometry.MaterialTexcoords1 = {outMesh.SecondaryTexcoords.GetData(), outMesh.SecondaryTexcoords.GetSize()};
    return true;
}
} // namespace
struct ForwardSceneResources::State final
{
    struct MeshEntry final
    {
        Mesh Handle{};
        Array<uint8> Key;    ///< Copied content; empty for an identified mesh.
        uint64 Identity = 0; ///< RenderGraphMeshContent::Identity, or zero.
        uint64 Revision = 0; ///< Revision of an identified mesh that this copy holds.
        usize Pins = 0;
        bool IsUsed = false;
    };
    struct TextureEntry final
    {
        rhi::TextureHandle Handle{};
        Array<uint8> Key;
        uint32 Width = 0;
        uint32 Height = 0;
        rhi::RasterFormat Format = rhi::RasterFormat::Rgba8Unorm;
        usize Pins = 0;
        bool IsUsed = false;
        /// Uploaded with its minification chain; a single-level entry of the same texels is a different texture.
        bool HasMipChain = false;
    };
    rhi::DeviceHandle Device{};
    Renderer* RendererOrNull = nullptr;
    MaterialProgram Program{};
    MaterialProgram SurfaceChartProgram{};
    /// Deferred program whose G-buffer fragment adds the baked probe volume's diffuse bounce.
    MaterialProgram ProbeProgram{};
    bool IsClustered = false;
    bool HasMeshLights = false;
    bool CanRefinePointShadowFaces = false;
    bool HasSurfaceCharts = false;
    bool HasProbeGi = false;
    StaticArray<MeshEntry, CACHE_MESH_COUNT> Meshes{};
    StaticArray<TextureEntry, CACHE_TEXTURE_COUNT> Textures{};
    usize IdentityBytes = 0;
    RenderGraphSceneResourceReport Report{};
    ~State() noexcept
    {
        for (MeshEntry& entry : Meshes)
        {
            static_cast<void>(RendererOrNull->Release(entry.Handle));
        }
        for (TextureEntry& entry : Textures)
        {
            static_cast<void>(rhi::Destroy(Device, entry.Handle));
        }
    }
    void ReleaseMesh(MeshEntry& inoutEntry) noexcept
    {
        IdentityBytes -= inoutEntry.Key.GetSize();
        static_cast<void>(RendererOrNull->Release(inoutEntry.Handle));
        inoutEntry = {};
    }
    /// Whether a generation still draws a copy of this identified mesh, so that a spare is worth keeping.
    [[nodiscard]] bool IsIdentityPinned(uint64 identity) const noexcept
    {
        for (const MeshEntry& entry : Meshes)
        {
            if (identity != 0 && entry.IsUsed == true && entry.Identity == identity && entry.Pins != 0)
            {
                return true;
            }
        }
        return false;
    }
    /// Release copies that no generation pins, except the spares of drawn identified meshes.
    void EvictIdleMeshes() noexcept
    {
        for (MeshEntry& entry : Meshes)
        {
            if (entry.IsUsed == true && entry.Pins == 0 && IsIdentityPinned(entry.Identity) == false)
            {
                ReleaseMesh(entry);
            }
        }
    }
    /// Release every spare copy of an identified mesh.
    /// @return False when there was none.
    bool ReleaseSpareMeshes() noexcept
    {
        bool hasReleased = false;
        for (MeshEntry& entry : Meshes)
        {
            if (entry.IsUsed == true && entry.Pins == 0 && entry.Identity != 0)
            {
                ReleaseMesh(entry);
                hasReleased = true;
            }
        }
        return hasReleased;
    }
    void EvictIdle() noexcept
    {
        static_cast<void>(ReleaseSpareMeshes());
        EvictIdleMeshes();
        for (TextureEntry& entry : Textures)
        {
            if (entry.IsUsed == true && entry.Pins == 0)
            {
                IdentityBytes -= entry.Key.GetSize();
                static_cast<void>(rhi::Destroy(Device, entry.Handle));
                entry = {};
            }
        }
    }
    /// Index of an unused mesh entry, after releasing idle ones when none is left, or NO_RESOURCE.
    usize FindFreeMeshEntry() noexcept
    {
        for (usize attempt = 0; attempt < 2; ++attempt)
        {
            for (usize index = 0; index < Meshes.GetSize(); ++index)
            {
                if (Meshes[index].IsUsed == false)
                {
                    return index;
                }
            }
            EvictIdle();
        }
        return NO_RESOURCE;
    }
    /// Upload a whole copy of an identified mesh.
    Status CreateMeshCopy(const RenderGraphMesh& mesh, usize& outIndex) noexcept
    {
        const usize index = FindFreeMeshEntry();
        if (index == NO_RESOURCE)
        {
            return Status::CapacityExceeded;
        }
        MeshEntry& entry = Meshes[index];
        const Status status = RendererOrNull->createMesh(mesh.Geometry, Renderer::MeshUse::Changing, entry.Handle);
        if (IsAccepted(status) == true)
        {
            entry.Identity = mesh.Content.Identity;
            entry.Revision = mesh.Content.Revision;
            entry.IsUsed = true;
            ++Report.CreatedMeshes;
            outIndex = index;
        }
        return status;
    }
    /// Write the changes since `inoutEntry`'s revision into it.
    /// @return Ready; InvalidDescription for changes that no copy can take; otherwise another copy must be used, and
    /// an entry that cannot serve later either has been released.
    Status UpdateMeshCopy(const RenderGraphMesh& mesh, const math::Aabb3& boundsMesh, MeshEntry& inoutEntry) noexcept
    {
        const RenderGraphMeshContent& content = mesh.Content;
        Array<IndexRange> vertices;
        Array<IndexRange> indices;
        if (TryFindChangedRuns(content.Vertices,
                               inoutEntry.Revision,
                               mesh.Geometry.VertexCount,
                               VERTICES_PER_BLOCK,
                               vertices) == false ||
            TryFindChangedRuns(content.Indices,
                               inoutEntry.Revision,
                               mesh.Geometry.IndexCount,
                               INDICES_PER_BLOCK,
                               indices) == false)
        {
            return Status::OutOfMemory;
        }
        const Status status =
            RendererOrNull->updateMesh({mesh.Geometry, boundsMesh, vertices.AsView(), indices.AsView()},
                                       inoutEntry.Handle);
        if (status == Status::Ready)
        {
            inoutEntry.Revision = content.Revision;
        }
        else if (status == Status::CapacityExceeded ||
                 RendererOrNull->GetStatus(inoutEntry.Handle) == Status::InvalidHandle)
        {
            ReleaseMesh(inoutEntry);
        }
        return status;
    }
    /// Release the stalest idle copies until one more fits IDENTIFIED_MESH_COPIES.
    /// @return False when the cache had no copy of the mesh.
    bool TrimMeshCopies(uint64 identity) noexcept
    {
        bool hasCopy = false;
        while (true)
        {
            usize count = 0;
            MeshEntry* stalestOrNull = nullptr;
            for (MeshEntry& entry : Meshes)
            {
                if (entry.IsUsed == false || entry.Identity != identity)
                {
                    continue;
                }
                ++count;
                if (entry.Pins == 0 && (stalestOrNull == nullptr || entry.Revision < stalestOrNull->Revision))
                {
                    stalestOrNull = &entry;
                }
            }
            hasCopy = hasCopy == true || count != 0;
            if (count < IDENTIFIED_MESH_COPIES || stalestOrNull == nullptr)
            {
                return hasCopy;
            }
            ReleaseMesh(*stalestOrNull);
        }
    }
    /// Pin a copy of an identified mesh at its current revision: the one that has it, else an idle one brought up to
    /// date, else a new one.
    Status AcquireIdentifiedMesh(const RenderGraphMesh& mesh, const math::Aabb3& boundsMesh, usize& outIndex) noexcept
    {
        const RenderGraphMeshContent& content = mesh.Content;
        if (IsMeshComplete(mesh.Geometry) == false || content.BaseRevision > content.Revision ||
            content.Vertices.IsValid() == false || content.Indices.IsValid() == false)
        {
            return Status::InvalidDescription;
        }
        for (usize index = 0; index < Meshes.GetSize(); ++index)
        {
            MeshEntry& entry = Meshes[index];
            if (entry.IsUsed == false || entry.Identity != content.Identity || entry.Revision != content.Revision)
            {
                continue;
            }
            const Status status = RendererOrNull->GetStatus(entry.Handle);
            if (IsAccepted(status) == true)
            {
                ++entry.Pins;
                ++Report.ReusedMeshes;
                outIndex = index;
                return Status::Ready;
            }
            if (entry.Pins != 0)
            {
                return status;
            }
            ReleaseMesh(entry);
        }
        const bool canUpdate = RendererOrNull->canUpdateMeshes();
        for (usize index = 0; canUpdate == true && index < Meshes.GetSize(); ++index)
        {
            MeshEntry& entry = Meshes[index];
            if (entry.IsUsed == false || entry.Identity != content.Identity || entry.Pins != 0 ||
                CanUpdateFrom(content, entry.Revision) == false)
            {
                continue;
            }
            const Status status = UpdateMeshCopy(mesh, boundsMesh, entry);
            if (status == Status::Ready)
            {
                entry.Pins = 1;
                ++Report.UpdatedMeshes;
                outIndex = index;
                return Status::Ready;
            }
            if (status == Status::InvalidDescription)
            {
                return status;
            }
        }
        const bool hasOlderCopy = TrimMeshCopies(content.Identity);
        const Status status = CreateMeshCopy(mesh, outIndex);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        Meshes[outIndex].Pins = 1;
        if (hasOlderCopy == false && canUpdate == true)
        {
            // Make the spare with the scene, not at the first change. Without room for it, that change makes one.
            usize spare = NO_RESOURCE;
            static_cast<void>(CreateMeshCopy(mesh, spare));
        }
        return status;
    }
    Status AcquireMesh(const MeshDescription& mesh, usize& outIndex) noexcept
    {
        Array<uint8> key;
        if (MakeMeshKey(mesh, key) == false)
        {
            return Status::InvalidDescription;
        }
        for (usize i = 0; i < Meshes.GetSize(); ++i)
        {
            MeshEntry& entry = Meshes[i];
            if (entry.IsUsed == true && entry.Identity == 0 && AreBytesEqual(entry.Key, key) == true)
            {
                const Status status = RendererOrNull->GetStatus(entry.Handle);
                if (IsAccepted(status) == false)
                {
                    if (entry.Pins != 0)
                    {
                        return status;
                    }
                    ReleaseMesh(entry);
                    continue;
                }
                ++entry.Pins;
                ++Report.ReusedMeshes;
                outIndex = i;
                return Status::Ready;
            }
        }
        if (key.GetSize() > CACHE_IDENTITY_BYTES - IdentityBytes)
        {
            EvictIdle();
        }
        if (key.GetSize() > CACHE_IDENTITY_BYTES - IdentityBytes)
        {
            return Status::CapacityExceeded;
        }
        bool hasFreeSlot = false;
        for (const MeshEntry& entry : Meshes)
        {
            hasFreeSlot = hasFreeSlot == true || entry.IsUsed == false;
        }
        if (hasFreeSlot == false)
        {
            EvictIdle();
        }
        for (usize i = 0; i < Meshes.GetSize(); ++i)
        {
            MeshEntry& entry = Meshes[i];
            if (entry.IsUsed == false)
            {
                const Status status = RendererOrNull->CreateMesh(mesh, entry.Handle);
                if (IsAccepted(status) == true)
                {
                    IdentityBytes += key.GetSize();
                    entry.Key = Move(key);
                    entry.IsUsed = true;
                    entry.Pins = 1;
                    ++Report.CreatedMeshes;
                    outIndex = i;
                }
                return status;
            }
        }
        return Status::CapacityExceeded;
    }
    /// Pin the cached texture of these texels, uploading it first when absent.
    /// @param shouldBuildMipChain True for material textures the raster passes minify: the upload carries a complete
    ///        box-filtered chain. False keeps one level, as baked charts require; they are read texel by texel.
    Status AcquireTexture(const rhi::TextureCpuContent& source, bool shouldBuildMipChain, usize& outIndex) noexcept
    {
        if (source.Bytes == nullptr && source.Size == 0 && source.Width == 0 && source.Height == 0)
        {
            outIndex = NO_RESOURCE;
            return Status::Ready;
        }
        usize rowBytes = 0;
        usize size = 0;
        if (source.Bytes == nullptr || source.Width == 0 || source.Height == 0 ||
            (source.Format != rhi::RasterFormat::Rgba8Unorm && source.Format != rhi::RasterFormat::Rgba8Srgb) ||
            TryMultiply(usize(source.Width), CHANNEL_COUNT, rowBytes) == false || source.RowPitch < rowBytes ||
            TryMultiply(source.RowPitch, usize(source.Height), size) == false || source.Size < size ||
            TryMultiply(rowBytes, usize(source.Height), size) == false || size > CACHE_IDENTITY_BYTES)
        {
            return Status::InvalidDescription;
        }
        Array<uint8> key;
        if (key.TryResize(size) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize row = 0; row < source.Height; ++row)
        {
            std::memcpy(key.GetData() + row * rowBytes, source.Bytes + row * source.RowPitch, rowBytes);
        }
        for (usize i = 0; i < Textures.GetSize(); ++i)
        {
            TextureEntry& entry = Textures[i];
            if (entry.IsUsed == true && entry.Width == source.Width && entry.Height == source.Height &&
                entry.Format == source.Format && entry.HasMipChain == shouldBuildMipChain &&
                AreBytesEqual(entry.Key, key) == true)
            {
                const Status status = rhi::GetStatus(Device, entry.Handle);
                if (IsAccepted(status) == false)
                {
                    if (entry.Pins != 0)
                    {
                        return status;
                    }
                    IdentityBytes -= entry.Key.GetSize();
                    static_cast<void>(rhi::Destroy(Device, entry.Handle));
                    entry = {};
                    continue;
                }
                ++entry.Pins;
                ++Report.ReusedTextures;
                outIndex = i;
                return Status::Ready;
            }
        }
        if (size > CACHE_IDENTITY_BYTES - IdentityBytes)
        {
            EvictIdle();
        }
        if (size > CACHE_IDENTITY_BYTES - IdentityBytes)
        {
            return Status::CapacityExceeded;
        }
        bool hasFreeSlot = false;
        for (const TextureEntry& entry : Textures)
        {
            hasFreeSlot = hasFreeSlot == true || entry.IsUsed == false;
        }
        if (hasFreeSlot == false)
        {
            EvictIdle();
        }
        for (usize i = 0; i < Textures.GetSize(); ++i)
        {
            TextureEntry& entry = Textures[i];
            if (entry.IsUsed == false)
            {
                // Material textures are minified by the raster passes, so upload a complete box-filtered
                // chain and let the samplers select levels. The identity key stays the authored level.
                rhi::FormatCapabilities capabilities{};
                uint32 levelCount = shouldBuildMipChain == true ? CountRgba8MipLevels(source.Width, source.Height) : 1;
                if (rhi::GetFormatCapabilities(Device, source.Format, capabilities) == Status::Ready &&
                    capabilities.MaxMipLevels != 0 && capabilities.MaxMipLevels < levelCount)
                {
                    levelCount = capabilities.MaxMipLevels;
                }
                Rgba8MipChain chain;
                Status status = BuildRgba8MipChain(source, levelCount, chain);
                if (status != Status::Ready)
                {
                    return status;
                }
                rhi::TextureDescription description{source.Width, source.Height, source.Format};
                description.MipLevels = chain.LevelCount;
                description.AsyncUpload = true;
                status = rhi::CreateTexture(
                    Device,
                    description,
                    {{chain.Bytes.GetData(), chain.Bytes.GetSize()}, 0, {chain.Mips.GetData(), chain.Mips.GetSize()}},
                    entry.Handle);
                if (IsAccepted(status) == true)
                {
                    IdentityBytes += size;
                    entry.Key = Move(key);
                    entry.Width = source.Width;
                    entry.Height = source.Height;
                    entry.Format = source.Format;
                    entry.HasMipChain = shouldBuildMipChain;
                    entry.IsUsed = true;
                    entry.Pins = 1;
                    ++Report.CreatedTextures;
                    outIndex = i;
                }
                return status;
            }
        }
        return Status::CapacityExceeded;
    }
};
// Only a completed map is shared. Each generation owns its view, material bindings and
// caster packets, while the device texture stays alive through the last drawable generation.
struct ShadowTexture final
{
    rhi::DeviceHandle Device{};
    rhi::TextureHandle Texture{};
    ~ShadowTexture() noexcept
    {
        static_cast<void>(rhi::Destroy(Device, Texture));
    }
};
/// One draw whose Display-only emission follows RenderGraphItem::DisplayEmissionScale.
struct DisplayEmissionDraw final
{
    usize DescriptionIndex = 0; ///< Index into State::Descriptions.
    usize ItemIndex = 0;        ///< Index into the scene's item table, unchanged while the instances are.
    math::Vector3 Emission{};   ///< Emission of the material at scale 1.
};
struct ForwardSceneGeneration::State final
{
    ForwardSceneResources::State* OwnerOrNull = nullptr;
    Array<usize> MeshPins;
    Array<usize> TexturePins;
    Array<SceneItem> Items;
    Array<LitMaterialDescription> Descriptions;
    Array<DisplayEmissionDraw> DisplayEmissions;
    /// One per description; shared with the previous generation where the inputs are equal.
    Array<SharedPtr<SceneMaterial>> Materials;
    Array<DirectLight> Lights;
    Array<uint64> BakedLightIds;
    usize SurfaceChartDraws = 0;
    usize ProbeReceiverDraws = 0;
    Array<math::Vector4> MeshLightWords;

    uint32 MeshLightCount = 0;
    uint32 MeshLightGridWord = 0;
    /// Shadow casters with allocated atlas faces; empty without a culling grid.
    Array<MeshLightShadowCaster> MeshLightShadowCasters;
    /// Shared directional and mesh-light atlas. It exists only when at least one projection is needed.
    SharedPtr<PreparedShadowResources> ShadowResources;
    uint64 OccupiedMeshLightTexels = 0;
    /// Eligible directional lights beyond MAX_DIRECTIONAL_SHADOW_REGIONS, which illuminate unshadowed.
    uint32 UnshadowedDirectionalLights = 0;
    uint32 PunctualShadowLights = 0;
    uint32 UnshadowedPunctualLights = 0;
    LightClusterDescription Clusters;
    math::Aabb3 BoundsWorld = math::EmptyAabb3();
    uint64 SkyAnchorSourceId = 0;
    bool HasSkyAnchor = false;
    bool HasRoomScaleItem = false;
    SharedPtr<EnvironmentMap> Environment;
    usize PreparedMaterials = 0;
    /// Share the materials of `previous` that this generation would create again. Poll creates the others.
    void ReuseMaterials(const State& previous) noexcept
    {
        const LightClusterDescription& previousClusters = previous.Clusters;
        if (previous.OwnerOrNull != OwnerOrNull || previous.Lights != Lights ||
            previous.BakedLightIds != BakedLightIds || AreClusterGridsEqual(previousClusters, Clusters) == false ||
            AreMaterialShadowsEqual(previous.ShadowResources->Atlas, ShadowResources->Atlas) == false)
        {
            return;
        }
        // Draws keep their order, so an added or a removed draw only shifts the matches after it.
        usize next = 0;
        for (usize index = 0; index < Descriptions.GetSize(); ++index)
        {
            for (const usize source : StaticArray<usize, 2>{{next, index}})
            {
                if (source >= previous.Materials.GetSize() || previous.Materials[source].Get() == nullptr ||
                    AreLitMaterialsEqual(previous.Descriptions[source], Descriptions[index]) == false ||
                    OwnerOrNull->RendererOrNull->GetStatus(previous.Materials[source]->Handle) != Status::Ready)
                {
                    continue;
                }
                Materials[index] = previous.Materials[source];
                next = source + 1;
                break;
            }
        }
    }
    ~State() noexcept
    {
        if (OwnerOrNull == nullptr)
        {
            return;
        }
        for (const usize index : MeshPins)
        {
            --OwnerOrNull->Meshes[index].Pins;
        }
        for (const usize index : TexturePins)
        {
            if (index != NO_RESOURCE)
            {
                --OwnerOrNull->Textures[index].Pins;
            }
        }
    }
};
namespace
{
void FitNearRegions(const math::Aabb3& boundsWorld,
                    const DirectionalNearFootprint& footprint,
                    DeferredShadowAtlas& inoutAtlas) noexcept
{
    inoutAtlas.NearCount = 0;
    for (uint32 index = 0; inoutAtlas.HasNearSpace == true && index < inoutAtlas.DirectionalCount; ++index)
    {
        if (TryFitDirectionalNearCascade(inoutAtlas.Directional[index],
                                         boundsWorld,
                                         footprint,
                                         index,
                                         inoutAtlas.Directional[inoutAtlas.DirectionalCount + inoutAtlas.NearCount]) ==
            true)
        {
            if (inoutAtlas.HeightTexels > inoutAtlas.WidthTexels)
            {
                inoutAtlas.Directional[inoutAtlas.DirectionalCount + inoutAtlas.NearCount].Interior.Y +=
                    DIRECTIONAL_NEAR_TILE_TEXELS;
            }
            ++inoutAtlas.NearCount;
        }
    }
}
enum class AtlasFallback : uint8
{
    RetainDimensions,
    DropNearRow,
    DropNearRowOrLocalSky
};
Status AllocateShadowResources(BorrowedView<const math::Vector4> words,
                               PreparedShadowResources& inoutResources,
                               AtlasFallback fallback = AtlasFallback::RetainDimensions) noexcept
{
    DeferredShadowAtlas& atlas = inoutResources.Atlas;
    if (atlas.WidthTexels != 0)
    {
        if (inoutResources.Backing.Get() == nullptr)
        {
            if (TryMakeShared(GetSystemAllocationDomain(), inoutResources.Backing) != OwnershipStatus::Ok)
            {
                return Status::OutOfMemory;
            }
            inoutResources.Backing->Device = inoutResources.Device;
            const auto allocate = [&]() {
                return rhi::CreateTexture(inoutResources.Device,
                                          {atlas.WidthTexels, atlas.HeightTexels, rhi::RasterFormat::Rgba8Unorm, true},
                                          {},
                                          inoutResources.Backing->Texture);
            };
            Status status = allocate();
            if (fallback != AtlasFallback::RetainDimensions &&
                (status == Status::OutOfMemory || status == Status::CapacityExceeded))
            {
                if (atlas.HeightTexels > atlas.WidthTexels)
                {
                    for (uint32 index = 0; index < atlas.SkyCount + atlas.LocalSkyCount; ++index)
                    {
                        atlas.Directional[atlas.DirectionalCount + index] =
                            atlas.Directional[atlas.DirectionalCount + atlas.NearCount + index];
                    }
                    atlas.NearCount = 0;
                    atlas.HasNearSpace = false;
                    atlas.HeightTexels = atlas.WidthTexels;
                    status = allocate();
                }
                else if (atlas.LocalSkyCount != 0 && atlas.DirectionalCount == 0 &&
                         fallback == AtlasFallback::DropNearRowOrLocalSky)
                {
                    atlas.LocalSkyCount = 0;
                    atlas.HasLocalSkyBudgetFallback = true;
                    atlas.WidthTexels = GetReservedShadowAtlasTexels(1);
                    atlas.HeightTexels = atlas.WidthTexels;
                    status = allocate();
                }
            }
            if (IsAccepted(status) == false)
            {
                return status;
            }
        }
        atlas.Texture = inoutResources.Backing->Texture;
    }
    Array<math::Vector4> extended;
    if (atlas.NearCount != 0)
    {
        // A fixed record per whole-scene region. An absent near map leaves its viewport width zero.
        // The resolve and the camera transaction bind this table and its atlas together.
        constexpr usize MATRIX_ROWS = 4;
        const usize first = words.GetSize();
        if (extended.TryAddRange(words) == false ||
            extended.TryResize(first + usize{atlas.DirectionalCount} * SHADOW_REGION_WORDS) == false)
        {
            return Status::OutOfMemory;
        }
        inoutResources.NearTableWord = static_cast<uint32>(first);
        const float32 scaleX = 1 / static_cast<float32>(atlas.WidthTexels);
        const float32 scaleY = 1 / static_cast<float32>(atlas.HeightTexels);
        for (uint32 index = 0; index < atlas.NearCount; ++index)
        {
            const ShadowRegion& near = atlas.Directional[atlas.DirectionalCount + index];
            usize light = 0;
            while (atlas.Directional[light].Light.SourceId != near.Light.SourceId)
            {
                ++light;
            }
            const usize base = first + light * SHADOW_REGION_WORDS;
            const math::Matrix4 rows = math::Transpose(near.WorldToClip);
            for (usize row = 0; row < MATRIX_ROWS; ++row)
            {
                extended[base + row] = rows.Columns[row];
            }
            const rhi::RasterRectangle tile = near.Interior;
            extended[base + MATRIX_ROWS] = {(static_cast<float32>(tile.X) + 0.5F) * scaleX,
                                            (static_cast<float32>(tile.Y) + 0.5F) * scaleY,
                                            (static_cast<float32>(tile.X + tile.Width) - 0.5F) * scaleX,
                                            (static_cast<float32>(tile.Y + tile.Height) - 0.5F) * scaleY};
            extended[base + MATRIX_ROWS + 1] = {near.Bias, 0, scaleX, scaleY};
        }
        words = {extended.GetData(), extended.GetSize()};
    }
    rhi::RasterBindingResource& binding = inoutResources.LightWords;
    binding.Binding = DEFERRED_MESH_LIGHT_BINDING;
    binding.Size = words.GetSize() * sizeof(math::Vector4);
    return rhi::CreateBuffer(inoutResources.Device,
                             {rhi::BufferRole::Storage, binding.Size},
                             {reinterpret_cast<const uint8*>(words.GetDataOrNull()), binding.Size},
                             binding.Buffer);
}
} // namespace
PreparedShadowResources::~PreparedShadowResources() noexcept
{
    static_cast<void>(rhi::Destroy(Device, LightWords.Buffer));
    static_cast<void>(rhi::Destroy(Device, Atlas.Instances));
    static_cast<void>(rhi::Destroy(Device, Atlas.Sampled));
    // Backing retires the shared texture after the last generation releases its view.
}
Status PreparedShadowResources::Poll() noexcept
{
    Status status =
        LightWords.Buffer == rhi::BufferHandle{} ? Status::Ready : rhi::GetStatus(Device, LightWords.Buffer);
    if (status == Status::Ready && rhi::IsNull(Atlas.Texture) == false)
    {
        status = rhi::GetStatus(Device, Atlas.Texture);
        if (status == Status::Ready && Atlas.HasSampled == false)
        {
            status = rhi::CreateTextureView(Device, Atlas.Texture, Atlas.Sampled);
            Atlas.HasSampled = IsAccepted(status);
        }
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(Device, Atlas.Sampled);
        }
    }
    return status;
}
const PreparedShadowResources& ForwardSceneGeneration::GetShadowResources() const noexcept
{
    return *mState->ShadowResources;
}
Status ForwardSceneGeneration::PrepareCameraShadows(const DirectionalNearFootprint& footprint,
                                                    SharedPtr<PreparedShadowResources>& outReplacement) const noexcept
{
    if (CanReuseDirectionalNearCascades(footprint) == true)
    {
        return Status::Ready;
    }
    SharedPtr<PreparedShadowResources> candidate;
    if (TryMakeShared(GetSystemAllocationDomain(), candidate) != OwnershipStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    const DeferredShadowAtlas& old = mState->ShadowResources->Atlas;
    candidate->Device = mState->OwnerOrNull->Device;
    DeferredShadowAtlas& atlas = candidate->Atlas;
    atlas.DirectionalCount = old.DirectionalCount;
    atlas.PunctualWords = old.PunctualWords;
    atlas.HasNearSpace = old.HasNearSpace;
    atlas.WidthTexels = old.WidthTexels;
    atlas.HeightTexels = old.HeightTexels;
    atlas.LocalSkyCount = old.LocalSkyCount;
    atlas.SkyRevision = old.SkyRevision;
    atlas.SkyAnchorWorld = old.SkyAnchorWorld;
    atlas.HasLocalSkyBudgetFallback = old.HasLocalSkyBudgetFallback;
    for (uint32 index = 0; index < old.DirectionalCount; ++index)
    {
        atlas.Directional[index] = old.Directional[index];
    }
    FitNearRegions(mState->BoundsWorld, footprint, atlas);
    atlas.SkyCount = old.SkyCount;
    for (uint32 index = 0; index < old.SkyCount + old.LocalSkyCount; ++index)
    {
        atlas.Directional[atlas.DirectionalCount + atlas.NearCount + index] =
            old.Directional[old.DirectionalCount + old.NearCount + index];
    }
    const Status status =
        AllocateShadowResources({mState->MeshLightWords.GetData(), mState->MeshLightWords.GetSize()}, *candidate);
    if (IsAccepted(status) == true)
    {
        outReplacement.Swap(candidate);
    }
    return status;
}
void ForwardSceneGeneration::CommitCameraShadows(SharedPtr<PreparedShadowResources>& inoutReplacement) noexcept
{
    mState->ShadowResources.Swap(inoutReplacement);
    RenderGraphSceneResourceReport& report = mState->OwnerOrNull->Report;
    report.DirectionalNearRegions = mState->ShadowResources->Atlas.NearCount;
    report.PreparedDirectionalNearRegions += report.DirectionalNearRegions;
}
ForwardSceneGeneration::ForwardSceneGeneration() noexcept = default;
ForwardSceneGeneration::~ForwardSceneGeneration() noexcept = default;
ForwardSceneResources::ForwardSceneResources() noexcept = default;
ForwardSceneResources::~ForwardSceneResources() noexcept = default;
void ForwardSceneResources::Reset() noexcept
{
    mState.Reset();
}
Status ForwardSceneResources::Initialize(rhi::DeviceHandle device,
                                         Renderer& inoutRenderer,
                                         MaterialProgram program,
                                         bool isClustered,
                                         bool hasMeshLights,
                                         MaterialProgram surfaceChartProgram,
                                         MaterialProgram probeProgram,
                                         bool canRefinePointShadowFaces) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    State* allocationOrNull = new (std::nothrow) State;
    if (allocationOrNull == nullptr)
    {
        return Status::OutOfMemory;
    }
    allocationOrNull->Device = device;
    allocationOrNull->RendererOrNull = &inoutRenderer;
    allocationOrNull->Program = program;
    allocationOrNull->SurfaceChartProgram = surfaceChartProgram;
    allocationOrNull->HasSurfaceCharts = inoutRenderer.GetStatus(surfaceChartProgram) == Status::Ready;
    allocationOrNull->ProbeProgram = probeProgram;
    allocationOrNull->HasProbeGi = inoutRenderer.GetStatus(probeProgram) == Status::Ready;
    allocationOrNull->IsClustered = isClustered;
    allocationOrNull->HasMeshLights = hasMeshLights;
    allocationOrNull->CanRefinePointShadowFaces = canRefinePointShadowFaces;
    mState.Reset(allocationOrNull);
    return Status::Ready;
}
RenderGraphSceneResourceReport ForwardSceneResources::GetReport() const noexcept
{
    return mState.Get() == nullptr ? RenderGraphSceneResourceReport{} : mState->Report;
}
BorrowedView<const SceneItem> ForwardSceneGeneration::GetItems() const noexcept
{
    return mState.Get() == nullptr ? BorrowedView<const SceneItem>{}
                                   : BorrowedView<const SceneItem>{mState->Items.GetData(), mState->Items.GetSize()};
}
rhi::RasterBindingResource ForwardSceneGeneration::GetMeshLights() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    return mState->ShadowResources->LightWords;
}
uint32 ForwardSceneGeneration::GetMeshLightCount() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->MeshLightCount;
}
uint32 ForwardSceneGeneration::FindDirectionalLightIndex(uint64 sourceId) const noexcept
{
    if (sourceId == 0 || mState.Get() == nullptr)
    {
        return 0;
    }
    const State& state = *mState;
    for (usize index = 0; index < state.Lights.GetSize(); ++index)
    {
        const DirectLight& light = state.Lights[index];
        // A Sun the scene does not light (below the horizon) gets no shadow map, so the atmosphere must not light
        // it either: its transmittance at the dipped horizon would reach every receiver unshadowed.
        if (light.SourceId == sourceId && light.Kind == LightKind::Directional && light.Intensity > 0 &&
            light.Color != math::Vector3{})
        {
            return static_cast<uint32>(index + 1);
        }
    }
    return 0;
}
uint32 ForwardSceneGeneration::FindLightIndex(uint64 sourceId) const noexcept
{
    if (sourceId == 0 || mState.Get() == nullptr)
    {
        return 0;
    }
    const State& state = *mState;
    for (usize index = 0; index < state.Lights.GetSize(); ++index)
    {
        if (state.Lights[index].SourceId == sourceId)
        {
            return static_cast<uint32>(index + 1);
        }
    }
    return 0;
}
uint32 ForwardSceneGeneration::GetMeshLightGridWord() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->MeshLightGridWord;
}
BorrowedView<const MeshLightShadowCaster> ForwardSceneGeneration::GetMeshLightShadowCasters() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    return {mState->MeshLightShadowCasters.GetData(), mState->MeshLightShadowCasters.GetSize()};
}
usize ForwardSceneGeneration::GetSurfaceChartDrawCount() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->SurfaceChartDraws;
}
usize ForwardSceneGeneration::GetProbeReceiverDrawCount() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->ProbeReceiverDraws;
}
rhi::TextureViewHandle ForwardSceneGeneration::GetShadowAtlasView() const noexcept
{
    return mState.Get() == nullptr ? rhi::TextureViewHandle{} : mState->ShadowResources->Atlas.Sampled;
}
bool ForwardSceneGeneration::HasShadowAtlas() const noexcept
{
    return mState.Get() != nullptr && rhi::IsNull(mState->ShadowResources->Atlas.Texture) == false;
}
DeferredShadowAtlas* ForwardSceneGeneration::GetShadowAtlasOrNull() noexcept
{
    return HasShadowAtlas() == true ? &mState->ShadowResources->Atlas : nullptr;
}
void ForwardSceneGeneration::DescribeDrawableShadows(RenderGraphSceneResourceReport& inoutReport) const noexcept
{
    const DeferredShadowAtlas& atlas = mState->ShadowResources->Atlas;
    constexpr uint32 ATTACHMENT_BYTES_PER_TEXEL = 2 * sizeof(uint32);
    inoutReport.DrawableShadowAttachmentBytes =
        uint64{atlas.WidthTexels} * atlas.HeightTexels * ATTACHMENT_BYTES_PER_TEXEL;
    inoutReport.DrawableMeshLightFaceTexels = mState->OccupiedMeshLightTexels;
    const auto describe = [&](uint32 index) {
        const ShadowRegion& region = atlas.Directional[index];
        const math::Matrix4 rows = math::Transpose(region.WorldToClip);
        const auto scale = [](math::Vector4 row, uint32 extent) {
            return 2 / (math::Length(math::Vector3{row.X, row.Y, row.Z}) * static_cast<float32>(extent));
        };
        const MeshLightShadowFaceDraw& draw = atlas.DirectionalDraws[index];
        return DirectionalCascadeReport{
            {scale(rows.Columns[0], region.Interior.Width), scale(rows.Columns[1], region.Interior.Height)},
            region.WorldToClip,
            region.Interior,
            region.Bias,
            draw.PacketCount,
            draw.Triangles};
    };
    for (uint32 index = 0; index < atlas.DirectionalCount; ++index)
    {
        DirectionalLightShadowReport& light = inoutReport.DrawableDirectionalShadows[index];
        light.SourceId = atlas.Directional[index].Light.SourceId;
        light.WholeScene = describe(index);
        for (uint32 near = atlas.DirectionalCount; near < atlas.DirectionalCount + atlas.NearCount; ++near)
        {
            if (atlas.Directional[near].Light.SourceId == light.SourceId)
            {
                light.Near = describe(near);
            }
        }
    }
}
bool ForwardSceneGeneration::CanReuseDirectionalNearCascades(const DirectionalNearFootprint& footprint) const noexcept
{
    const DeferredShadowAtlas& atlas = mState->ShadowResources->Atlas;
    if (atlas.HasNearSpace == false)
    {
        return true;
    }
    uint32 count = 0;
    for (uint32 index = 0; index < atlas.DirectionalCount; ++index)
    {
        ShadowRegion region;
        if (TryFitDirectionalNearCascade(atlas.Directional[index], mState->BoundsWorld, footprint, index, region) ==
            true)
        {
            if (count >= atlas.NearCount)
            {
                return false;
            }
            const ShadowRegion& cached = atlas.Directional[atlas.DirectionalCount + count];
            if (region.Light.SourceId != cached.Light.SourceId || region.WorldToClip != cached.WorldToClip)
            {
                return false;
            }
            ++count;
        }
    }
    return count == atlas.NearCount;
}
uint32 ForwardSceneGeneration::GetPendingMeshLightShadowFaces() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return 0;
    }
    const DeferredShadowAtlas& atlas = mState->ShadowResources->Atlas;
    if (atlas.HasPackets == false)
    {
        uint32 faces = 0;
        for (const MeshLightShadowCaster& caster : mState->MeshLightShadowCasters)
        {
            for (uint32 face = 0; face < MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
            {
                faces += (caster.FaceMask >> face) & 1U;
            }
        }
        return faces;
    }
    return static_cast<uint32>(atlas.Faces.GetSize()) - atlas.Submitted.NextFace;
}
Status ForwardSceneGeneration::Poll() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    ForwardSceneResources::State& owner = *state.OwnerOrNull;
    const Status shadowStatus = state.ShadowResources->Poll();
    if (shadowStatus != Status::Ready)
    {
        return shadowStatus;
    }
    for (const usize index : state.MeshPins)
    {
        const Status status = owner.RendererOrNull->GetStatus(owner.Meshes[index].Handle);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    for (const usize index : state.TexturePins)
    {
        if (index != NO_RESOURCE)
        {
            const Status status = rhi::GetStatus(owner.Device, owner.Textures[index].Handle);
            if (status != Status::Ready)
            {
                return status;
            }
        }
    }
    if (state.Environment.Get() != nullptr)
    {
        const Status status = state.Environment->GetStatus();
        if (status != Status::Ready)
        {
            return status;
        }
    }
    for (; state.PreparedMaterials < state.Descriptions.GetSize(); ++state.PreparedMaterials)
    {
        SharedPtr<SceneMaterial>& material = state.Materials[state.PreparedMaterials];
        if (material.Get() != nullptr)
        {
            owner.Report.DroppedLights = material->DroppedLights;
            owner.Report.OverflowClusters = material->OverflowClusters;
            owner.Report.ClusterAssignments = material->ClusterAssignments;
            ++owner.Report.ReusedMaterials;
            continue;
        }
        // The stored description borrows nothing, so a later generation can compare its own with it.
        LitMaterialDescription description = state.Descriptions[state.PreparedMaterials];
        description.Lights = state.Lights.GetData();
        description.LightCount = state.Lights.GetSize();
        if (rhi::IsNull(description.Bake.Texture) == false)
        {
            description.BakedDirectLightIds = {state.BakedLightIds.GetData(), state.BakedLightIds.GetSize()};
        }
        description.Clusters = owner.IsClustered == true ? &state.Clusters : nullptr;
        LightSelection selection;
        const MaterialProgram program = rhi::IsNull(description.Bake.Texture) == false ? owner.SurfaceChartProgram
                                        : rhi::IsNull(description.ProbeVolume.Texture) == false ? owner.ProbeProgram
                                                                                                : owner.Program;
        SharedPtr<SceneMaterial> created;
        if (TryMakeShared(GetSystemAllocationDomain(), created) != OwnershipStatus::Ok)
        {
            return Status::OutOfMemory;
        }
        const Status status = owner.RendererOrNull->createLitMaterial(program,
                                                                      description,
                                                                      created->Handle,
                                                                      selection,
                                                                      &state.ShadowResources->Atlas);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        created->RendererOrNull = owner.RendererOrNull;
        created->DroppedLights = selection.Dropped;
        created->OverflowClusters = selection.OverflowCells;
        created->ClusterAssignments = selection.Assignments;
        material = Move(created);
        owner.Report.DroppedLights = selection.Dropped;
        owner.Report.OverflowClusters = selection.OverflowCells;
        owner.Report.ClusterAssignments = selection.Assignments;
        ++owner.Report.CreatedMaterials;
    }
    for (usize i = 0; i < state.Materials.GetSize(); ++i)
    {
        const Status status = owner.RendererOrNull->GetStatus(state.Materials[i]->Handle);
        if (status != Status::Ready)
        {
            return status;
        }
        state.Items[i].Surface = state.Materials[i]->Handle;
    }
    return Status::Ready;
}
Status ForwardSceneResources::prepareIntensityUpdate(ForwardSceneGeneration& inoutGeneration,
                                                     const ForwardSceneGeneration& previous,
                                                     const LightSelection& normalized,
                                                     BorrowedView<const RenderGraphItem> items) noexcept
{
    const ForwardSceneGeneration::State& source = *previous.mState;
    ForwardSceneGeneration::State& candidate = *inoutGeneration.mState;
    // Copy the lightweight draw/material descriptions and pin the same immutable geometry and textures.
    // The published generation remains drawable until the ordinary material preparation has completed.
    if (candidate.MeshPins.TryAddRange(source.MeshPins.AsView()) == false ||
        candidate.TexturePins.TryAddRange(source.TexturePins.AsView()) == false ||
        candidate.Items.TryAddRange(source.Items.AsView()) == false ||
        candidate.Descriptions.TryAddRange(source.Descriptions.AsView()) == false ||
        candidate.DisplayEmissions.TryAddRange(source.DisplayEmissions.AsView()) == false ||
        candidate.Lights.TryAddRange({normalized.Lights, normalized.Count}) == false ||
        candidate.BakedLightIds.TryAddRange(source.BakedLightIds.AsView()) == false ||
        candidate.MeshLightWords.TryAddRange(source.MeshLightWords.AsView()) == false ||
        candidate.MeshLightShadowCasters.TryAddRange(source.MeshLightShadowCasters.AsView()) == false ||
        candidate.Materials.TryResize(source.Descriptions.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    for (const DisplayEmissionDraw& draw : candidate.DisplayEmissions)
    {
        LUDUS_ASSERT(draw.ItemIndex < items.GetSize());
        const float32 scale = items[draw.ItemIndex].DisplayEmissionScale;
        if (IsDisplayEmissionScaleValid(scale) == false)
        {
            return Status::InvalidDescription;
        }
        candidate.Descriptions[draw.DescriptionIndex].Emission = draw.Emission * scale;
    }
    ForwardSceneResources::State& owner = *mState;
    for (const usize index : candidate.MeshPins)
    {
        ++owner.Meshes[index].Pins;
        ++owner.Report.ReusedMeshes;
    }
    for (const usize index : candidate.TexturePins)
    {
        if (index != NO_RESOURCE)
        {
            ++owner.Textures[index].Pins;
            ++owner.Report.ReusedTextures;
        }
    }
    candidate.OwnerOrNull = &owner;
    candidate.SurfaceChartDraws = source.SurfaceChartDraws;
    candidate.ProbeReceiverDraws = source.ProbeReceiverDraws;
    candidate.MeshLightCount = source.MeshLightCount;
    candidate.MeshLightGridWord = source.MeshLightGridWord;
    candidate.ShadowResources = source.ShadowResources;
    candidate.OccupiedMeshLightTexels = source.OccupiedMeshLightTexels;
    candidate.UnshadowedDirectionalLights = source.UnshadowedDirectionalLights;
    candidate.PunctualShadowLights = source.PunctualShadowLights;
    candidate.UnshadowedPunctualLights = source.UnshadowedPunctualLights;
    owner.Report.PunctualShadowLights = candidate.PunctualShadowLights;
    owner.Report.UnshadowedPunctualLights = candidate.UnshadowedPunctualLights;
    candidate.Clusters = source.Clusters;
    candidate.BoundsWorld = source.BoundsWorld;
    candidate.Environment = source.Environment;
    return inoutGeneration.Poll();
}

void ForwardSceneResources::EvictIdleMeshes() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->EvictIdleMeshes();
    }
}

Status ForwardSceneResources::Prepare(const RenderGraphSceneDescription& scene,
                                      BorrowedView<const math::Aabb3> meshBounds,
                                      core::UniquePtr<ForwardSceneGeneration>& outGeneration,
                                      const DirectionalNearFootprint& footprint,
                                      const ForwardSceneReuse& reuse) noexcept
{
    const Status status = prepareOnce(scene, meshBounds, outGeneration, footprint, reuse);
    // Spare mesh copies only save time, so the scene gets their memory when it does not fit beside them.
    if (status == Status::CapacityExceeded && mState->ReleaseSpareMeshes() == true)
    {
        return prepareOnce(scene, meshBounds, outGeneration, footprint, reuse);
    }
    return status;
}

Status ForwardSceneResources::prepareOnce(const RenderGraphSceneDescription& scene,
                                          BorrowedView<const math::Aabb3> meshBounds,
                                          core::UniquePtr<ForwardSceneGeneration>& outGeneration,
                                          const DirectionalNearFootprint& footprint,
                                          const ForwardSceneReuse& reuse) noexcept
{
    const ForwardSceneGeneration* matchingCastersOrNull = reuse.MatchingCastersOrNull;
    LUDUS_ASSERT(meshBounds.GetSize() == scene.Meshes.GetSize());
    if (mState.Get() == nullptr || outGeneration.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    State& owner = *mState;
    ForwardSceneGeneration* allocationOrNull = new (std::nothrow) ForwardSceneGeneration;
    core::UniquePtr<ForwardSceneGeneration> generation{allocationOrNull};
    if (generation.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    generation->mState.Reset(new (std::nothrow) ForwardSceneGeneration::State);
    if (generation->mState.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    ForwardSceneGeneration::State& candidate = *generation->mState;
    if (scene.HasMaterialInterface == false || scene.Inputs.Materials.IsValid() == false ||
        scene.Inputs.Lights.IsValid() == false || scene.Inputs.EnvironmentPixels.IsValid() == false ||
        scene.Inputs.Materials.GetSize() > format::MAX_ITEMS || IsSceneRadianceValid(scene.Inputs.Environment) == false)
    {
        return Status::InvalidDescription;
    }
    for (usize material = 0; material < scene.Inputs.Materials.GetSize(); ++material)
    {
        if (IsSceneShaderMaterialValid(scene.Inputs.Materials[material]) == false)
        {
            return Status::InvalidDescription;
        }
    }
    LightSelection normalized;
    const Status normalizedStatus =
        NormalizeDirectLights(scene.Inputs.Lights.GetDataOrNull(), scene.Inputs.Lights.GetSize(), normalized);
    if (normalizedStatus != Status::Ready)
    {
        return normalizedStatus;
    }
    for (usize light = 0; light < normalized.Count; ++light)
    {
        if (IsSceneShaderLightKindSupported(normalized.Lights[light].Kind) == false)
        {
            return Status::Unsupported;
        }
    }
    if (matchingCastersOrNull != nullptr)
    {
        const Array<DirectLight>& previous = matchingCastersOrNull->mState->Lights;
        if (previous.GetSize() != normalized.Count)
        {
            matchingCastersOrNull = nullptr;
        }
        for (usize index = 0; matchingCastersOrNull != nullptr && index < normalized.Count; ++index)
        {
            DirectLight light = normalized.Lights[index];
            light.RasterIntensityMultiplier = previous[index].RasterIntensityMultiplier;
            if (light != previous[index])
            {
                matchingCastersOrNull = nullptr;
            }
        }
    }
    if (reuse.CanReuseGeometry == true && matchingCastersOrNull != nullptr &&
        matchingCastersOrNull->CanReuseDirectionalNearCascades(footprint) == true)
    {
        const DeferredShadowAtlas& atlas = matchingCastersOrNull->GetShadowResources().Atlas;
        // Completed shadow maps need no new packets. Old mask packet material slots belong to the
        // original generation and are never read when no faces remain to draw.
        if (atlas.WidthTexels == 0 || HasCompletedShadowAtlas(atlas) == true)
        {
            const Status status = prepareIntensityUpdate(*generation, *matchingCastersOrNull, normalized, scene.Items);
            if (IsAccepted(status) == true)
            {
                outGeneration = Move(generation);
            }
            return status;
        }
    }
    candidate.OwnerOrNull = &owner;
    if (TryMakeShared(GetSystemAllocationDomain(), candidate.ShadowResources) != OwnershipStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    candidate.ShadowResources->Device = owner.Device;
    if (owner.HasSurfaceCharts == true &&
        (scene.Inputs.SurfaceCharts.IsValid() == false || scene.Inputs.BakedLightIds.IsValid() == false ||
         (scene.Inputs.SurfaceCharts.IsEmpty() == false &&
          scene.Inputs.SurfaceCharts.GetSize() != scene.Items.GetSize()) ||
         scene.Inputs.BakedLightIds.GetSize() > MAX_DIRECT_LIGHTS))
    {
        return Status::InvalidDescription;
    }
    if (owner.HasSurfaceCharts == true &&
        candidate.BakedLightIds.TryAddRange(
            {scene.Inputs.BakedLightIds.GetDataOrNull(), scene.Inputs.BakedLightIds.GetSize()}) == false)
    {
        return Status::OutOfMemory;
    }
    // A receiver identity list without a usable volume, or the reverse, is a caller error; a pass without the probe
    // G-buffer ignores both and keeps realtime lighting.
    const SceneGiProbeVolume& probeVolume = scene.Inputs.ProbeVolume;
    const bool hasProbeVolume = probeVolume.Atlas.Bytes != nullptr || probeVolume.Atlas.Width != 0;
    if (owner.HasProbeGi == true &&
        (scene.Inputs.ProbeReceiverIds.IsValid() == false ||
         scene.Inputs.ProbeReceiverIds.GetSize() > format::MAX_ITEMS ||
         (hasProbeVolume == true &&
          (probeVolume.Atlas.Format != rhi::RasterFormat::Rgba8Unorm ||
           HasGiProbeAtlasExtent(probeVolume.Grid, probeVolume.Atlas.Width, probeVolume.Atlas.Height) == false ||
           math::IsFinite(probeVolume.IrradianceScale) == false || probeVolume.IrradianceScale < 0 ||
           probeVolume.IrradianceScale > MAX_PROBE_IRRADIANCE_SCALE))))
    {
        return Status::InvalidDescription;
    }
    // Reserve pin arrays before any acquisition, so failed allocation cannot leak pins. The probe atlas adds one pin.
    if (candidate.MeshPins.TryEnsureCapacity(2 * format::MAX_ITEMS) == false ||
        candidate.TexturePins.TryEnsureCapacity(format::MAX_ITEMS * DRAW_TEXTURE_COUNT + 1) == false ||
        candidate.Items.TryEnsureCapacity(format::MAX_ITEMS) == false ||
        candidate.Descriptions.TryEnsureCapacity(format::MAX_ITEMS) == false ||
        candidate.Lights.TryAddRange({normalized.Lights, normalized.Count}) == false)
    {
        return Status::OutOfMemory;
    }
    const bool hasEnvironment = scene.Inputs.EnvironmentWidth != 0 || scene.Inputs.EnvironmentHeight != 0 ||
                                scene.Inputs.EnvironmentPixels.IsEmpty() == false;
    if (hasEnvironment == true)
    {
        usize count = 0;
        if (TryMultiply(usize(scene.Inputs.EnvironmentWidth), usize(scene.Inputs.EnvironmentHeight), count) == false ||
            count != scene.Inputs.EnvironmentPixels.GetSize() || count > ENVIRONMENT_CPU_BYTES / sizeof(math::Vector4))
        {
            return Status::InvalidDescription;
        }
        if (reuse.CanReuseEnvironment == true && reuse.PreviousOrNull != nullptr)
        {
            const SharedPtr<EnvironmentMap>& previous = reuse.PreviousOrNull->mState->Environment;
            if (previous.Get() != nullptr && previous->GetStatus() == Status::Ready)
            {
                candidate.Environment = previous;
            }
        }
    }
    if (hasEnvironment == true && candidate.Environment.Get() == nullptr)
    {
        const usize count = scene.Inputs.EnvironmentPixels.GetSize();
        Array<math::Vector4> pixels;
        if (pixels.TryResize(count) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize i = 0; i < count; ++i)
        {
            const math::Vector3 value = scene.Inputs.EnvironmentPixels[i];
            pixels[i] = {value.X * scene.Inputs.Environment.X,
                         value.Y * scene.Inputs.Environment.Y,
                         value.Z * scene.Inputs.Environment.Z,
                         1};
        }
        EnvironmentDescription environment;
        environment.PixelsOrNull = pixels.GetData();
        environment.Width = scene.Inputs.EnvironmentWidth;
        environment.Height = scene.Inputs.EnvironmentHeight;
        environment.FilterWidth = ENVIRONMENT_FILTER_WIDTH;
        environment.FilterSamples = ENVIRONMENT_FILTER_SAMPLES;
        environment.CpuByteBudget = ENVIRONMENT_CPU_BYTES;
        if (TryMakeShared(GetSystemAllocationDomain(), candidate.Environment) != OwnershipStatus::Ok)
        {
            return Status::OutOfMemory;
        }
        const Status status = candidate.Environment->Initialize(owner.Device, environment);
        if (IsAccepted(status) == false)
        {
            return status;
        }
    }
    usize probeTexture = NO_RESOURCE;
    if (owner.HasProbeGi == true && hasProbeVolume == true && scene.Inputs.ProbeReceiverIds.IsEmpty() == false)
    {
        const Status status = owner.AcquireTexture(probeVolume.Atlas, false, probeTexture);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        static_cast<void>(candidate.TexturePins.TryAdd(probeTexture));
    }
    uint64 casterTriangles = 0;
    for (usize itemIndex = 0; itemIndex < scene.Items.GetSize(); ++itemIndex)
    {
        const RenderGraphItem& item = scene.Items[itemIndex];
        if (item.IsIntentionallyExcluded == true)
        {
            continue;
        }
        if (IsDisplayEmissionScaleValid(item.DisplayEmissionScale) == false)
        {
            return Status::InvalidDescription;
        }
        if (item.MeshIndex >= scene.Meshes.GetSize() || item.Coverage != RenderGraphMaterial::Opaque ||
            scene.Meshes[item.MeshIndex].Layout != RenderGraphLayout::Static || item.SurfaceTint.W != 1)
        {
            return Status::Unsupported;
        }
        const RenderGraphMesh& mesh = scene.Meshes[item.MeshIndex];
        if (mesh.Geometry.IndexCount == 0 || mesh.Geometry.IndexCount % TRIANGLE_CORNER_COUNT != 0)
        {
            return Status::InvalidDescription;
        }
        const usize triangleCount = mesh.Geometry.IndexCount / TRIANGLE_CORNER_COUNT;
        if (mesh.MaterialSlots.IsValid() == false || mesh.MaterialBindings.IsValid() == false ||
            item.MaterialOverrides.IsValid() == false ||
            (mesh.MaterialSlots.IsEmpty() == false && mesh.MaterialSlots.GetSize() != triangleCount))
        {
            return Status::InvalidDescription;
        }
        const usize slotCount =
            math::Max(usize{1}, math::Max(mesh.MaterialBindings.GetSize(), item.MaterialOverrides.GetSize()));
        if (slotCount > format::MAX_ITEMS)
        {
            return Status::CapacityExceeded;
        }
        MeshDescription placementGeometry = mesh.Geometry;
        SurfaceChartMesh expandedMesh;
        const SceneSurfaceChart* chartOrNull =
            owner.HasSurfaceCharts == true && scene.Inputs.SurfaceCharts.IsEmpty() == false
                ? &scene.Inputs.SurfaceCharts[itemIndex]
                : nullptr;
        usize chartTexture = NO_RESOURCE;
        if (chartOrNull != nullptr && chartOrNull->SourceId == item.SourceId && item.SourceId != 0 &&
            chartOrNull->MeshToWorld == item.MeshToWorld)
        {
            scene_format::BakeChartLayout layout;
            const rhi::TextureCpuContent& texture = chartOrNull->Irradiance;
            if (triangleCount <= scene_format::MAX_VERTICES &&
                scene_format::TryMakeBakeChartLayout(static_cast<uint32>(triangleCount), layout) == true &&
                (texture.Format == rhi::RasterFormat::Rgba8Unorm || texture.Format == rhi::RasterFormat::Rgba16Float) &&
                texture.Width == layout.Width && texture.Height == layout.Height &&
                math::IsFinite(chartOrNull->Scale) == true && chartOrNull->Scale.X >= 0 && chartOrNull->Scale.Y >= 0 &&
                chartOrNull->Scale.Z >= 0 &&
                BuildSurfaceChartMesh(mesh.Geometry, layout, expandedMesh, placementGeometry) == true)
            {
                const Status status = owner.AcquireTexture(texture, false, chartTexture);
                if (IsAccepted(status) == true && chartTexture != NO_RESOURCE)
                {
                    static_cast<void>(candidate.TexturePins.TryAdd(chartTexture));
                }
                else
                {
                    chartTexture = NO_RESOURCE;
                    placementGeometry = mesh.Geometry;
                }
            }
        }
        for (usize slot = 0; slot < slotCount; ++slot)
        {
            Array<uint32> indices;
            MeshDescription geometry = placementGeometry;
            if (mesh.MaterialSlots.IsEmpty() == false)
            {
                if (indices.TryEnsureCapacity(geometry.IndexCount) == false)
                {
                    return Status::OutOfMemory;
                }
                for (usize triangle = 0; triangle < triangleCount; ++triangle)
                {
                    if (mesh.MaterialSlots[triangle] >= slotCount)
                    {
                        return Status::InvalidDescription;
                    }
                    if (mesh.MaterialSlots[triangle] == slot)
                    {
                        if (geometry.Indices == nullptr)
                        {
                            return Status::InvalidDescription;
                        }
                        if (indices.TryAddRange(
                                {geometry.Indices + triangle * TRIANGLE_CORNER_COUNT, TRIANGLE_CORNER_COUNT}) == false)
                        {
                            return Status::OutOfMemory;
                        }
                    }
                }
                if (indices.IsEmpty() == true)
                {
                    continue;
                }
                geometry.Indices = indices.GetData();
                geometry.IndexCount = indices.GetSize();
            }
            else if (slot != 0)
            {
                continue;
            }
            if (candidate.Items.GetSize() >= format::MAX_ITEMS)
            {
                return Status::CapacityExceeded;
            }
            uint32 materialIndex =
                slot < mesh.MaterialBindings.GetSize() ? mesh.MaterialBindings[slot] : DEFAULT_SCENE_MATERIAL;
            if (slot < item.MaterialOverrides.GetSize() && item.MaterialOverrides[slot] != INHERIT_SCENE_MATERIAL)
            {
                materialIndex = item.MaterialOverrides[slot];
            }
            SceneShaderMaterial material;
            if (materialIndex != DEFAULT_SCENE_MATERIAL)
            {
                if (materialIndex >= scene.Inputs.Materials.GetSize())
                {
                    return Status::InvalidDescription;
                }
                material = scene.Inputs.Materials[materialIndex];
            }
            if (material.HasError == true)
            {
                return Status::Unsupported;
            }
            usize meshIndex = NO_RESOURCE;
            // Slots and charts derive other geometry from the mesh, which its identity does not name.
            const bool isIdentified = mesh.Content.Identity != 0 && geometry.Indices == mesh.Geometry.Indices;
            Status status = isIdentified == true
                                ? owner.AcquireIdentifiedMesh(mesh, meshBounds[item.MeshIndex], meshIndex)
                                : owner.AcquireMesh(geometry, meshIndex);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            static_cast<void>(candidate.MeshPins.TryAdd(meshIndex));
            Mesh coarse;
            if (item.FoliageOrNull != nullptr)
            {
                if (item.FoliageOrNull->Get() == nullptr || item.MeshToWorld != math::Affine3::Identity() ||
                    math::IsFinite(item.FoliageLodPixels) == false || item.FoliageLodPixels < 0)
                {
                    return Status::InvalidDescription;
                }
                if (material.IsRasterWater == true ||
                    (material.ShouldRegisterRasterMeshLight == true && material.IsEmissionDisplayOnly == false &&
                     material.Emission != math::Vector3{}) ||
                    chartTexture != NO_RESOURCE || mesh.MaterialSlots.IsEmpty() == false)
                {
                    return Status::Unsupported;
                }
                if (item.FoliageLodPixels > 0)
                {
                    if (item.FoliageLodMesh >= scene.Meshes.GetSize())
                    {
                        return Status::InvalidDescription;
                    }
                    const RenderGraphMesh& farMesh = scene.Meshes[item.FoliageLodMesh];
                    if (farMesh.Layout != RenderGraphLayout::Static || farMesh.MaterialSlots.IsEmpty() == false)
                    {
                        return Status::Unsupported;
                    }
                    usize farIndex = NO_RESOURCE;
                    status = owner.AcquireMesh(farMesh.Geometry, farIndex);
                    if (IsAccepted(status) == false)
                    {
                        return status;
                    }
                    static_cast<void>(candidate.MeshPins.TryAdd(farIndex));
                    coarse = owner.Meshes[farIndex].Handle;
                }
            }
            if (owner.IsClustered == true)
            {
                // A chart mesh has its own vertices. Material slots only select indices.
                math::Aabb3 boundsMesh =
                    geometry.Positions == mesh.Geometry.Positions
                        ? meshBounds[item.MeshIndex]
                        : ComputePositionBounds(geometry.Positions, {0, static_cast<uint32>(geometry.VertexCount)});
                math::Aabb3 boundsWorld;
                if (math::TryTransformAabb(item.MeshToWorld, boundsMesh, boundsWorld) != math::MathStatus::Success)
                {
                    return Status::InvalidDescription;
                }
                if (item.FoliageOrNull != nullptr)
                {
                    if (item.FoliageLodPixels > 0)
                    {
                        boundsMesh = math::Merge(boundsMesh, meshBounds[item.FoliageLodMesh]);
                    }
                    const float32 windMargin =
                        item.FoliageWind.IsAnchored == false && IsValidFoliageWindProfile(item.FoliageWind) == true
                            ? item.FoliageWind.MaximumMainBendMetres + item.FoliageWind.MaximumDetailBendMetres
                            : 0.0F;
                    boundsWorld = GetStandBounds(**item.FoliageOrNull, GetFoliageRadius(boundsMesh) + windMargin);
                }
                candidate.BoundsWorld = math::Merge(candidate.BoundsWorld, boundsWorld);
                const bool isRoomScaleItem = HasRoomScaleBounds(boundsWorld);
                const bool hasAnchorPriority =
                    candidate.HasSkyAnchor == false ||
                    (isRoomScaleItem == true && candidate.HasRoomScaleItem == false) ||
                    (isRoomScaleItem == candidate.HasRoomScaleItem && item.SourceId < candidate.SkyAnchorSourceId);
                if (item.FoliageOrNull == nullptr && owner.HasMeshLights == true && hasAnchorPriority == true &&
                    TryFindSkyAnchor(geometry,
                                     item.MeshToWorld,
                                     boundsWorld,
                                     candidate.ShadowResources->Atlas.SkyAnchorWorld) == true)
                {
                    candidate.SkyAnchorSourceId = item.SourceId;
                    candidate.HasSkyAnchor = true;
                    candidate.HasRoomScaleItem = isRoomScaleItem;
                }
            }
            if (owner.HasMeshLights == true)
            {
                status = AppendRasterMeshLights(geometry,
                                                item.MeshToWorld,
                                                material,
                                                candidate.MeshLightWords,
                                                candidate.MeshLightCount);
                if (status != Status::Ready)
                {
                    return status;
                }
            }
            LitMaterialDescription description;
            description.AreAuthoredInputsEnabled = true;
            description.Surface.Tint = {material.BaseColor.X * item.SurfaceTint.X,
                                        material.BaseColor.Y * item.SurfaceTint.Y,
                                        material.BaseColor.Z * item.SurfaceTint.Z,
                                        1};
            description.Surface.UvTransform = material.UvTransform;
            description.Surface.Sampler = material.Sampler;
            // The cache uploads every material texture with its minification chain; derivative LOD with
            // linear level blending keeps distant detail at its mean instead of aliasing level zero.
            description.Surface.Sampler.MipFilter = rhi::RasterMipFilter::Linear;
            description.Surface.Alpha = material.IsAlphaMasked == true ? MaterialAlpha::Masked : MaterialAlpha::Opaque;
            description.Surface.AlphaCutoff = material.AlphaCutoff;
            description.Surface.Lod = -1;
            description.Metallic = material.Metallic;
            description.Roughness = material.Roughness;
            description.Scattering = material.Scattering;
            description.IsRasterWater = material.IsRasterWater;
            description.CliffRepeatMetres = material.CliffRepeatMetres;
            description.CliffOriginWorld = material.CliffOriginWorld;
            const bool isTerrainLayered = material.TerrainControl.Bytes != nullptr;
            if (isTerrainLayered == true)
            {
                if (material.EmissionTexture.Bytes != nullptr ||
                    material.TerrainControl.RowPitch !=
                        material.TerrainControl.Width * content::scene_format::TERRAIN_LAYER_TEXEL_BYTES ||
                    content::scene_format::TryReadTerrainControl(
                        foundation::BorrowedView<const uint8>{static_cast<const uint8*>(material.TerrainControl.Bytes),
                                                              material.TerrainControl.Size},
                        material.TerrainControl.Width,
                        material.TerrainControl.Height,
                        description.TerrainDimensions) == false)
                {
                    return Status::InvalidDescription;
                }
                description.Surface.UvTransform = {1, 1, 0, 0};
                description.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
            }
            description.Program = material.Program;
            description.NormalScale = material.NormalScale;
            description.Emission = material.Emission;
            if (material.IsEmissionDisplayOnly == true && material.Emission != math::Vector3{})
            {
                if (candidate.DisplayEmissions.TryAdd(
                        {candidate.Descriptions.GetSize(), itemIndex, material.Emission}) == false)
                {
                    return Status::OutOfMemory;
                }
                description.Emission = material.Emission * item.DisplayEmissionScale;
            }
            description.IsEmissionTwoSided = material.IsEmissionTwoSided;
            description.ShouldBounceEmission = material.ShouldRegisterRasterMeshLight;
            description.EnvironmentIrradiance = scene.Inputs.Environment;
            description.EnvironmentRadiance = scene.Inputs.Environment;
            description.EnvironmentOrNull = candidate.Environment.Get();
            const StaticArray<rhi::TextureCpuContent, MATERIAL_TEXTURE_COUNT> sources{
                {isTerrainLayered == true ? material.TerrainColorAtlas : material.ColorTexture,
                 isTerrainLayered == true ? material.TerrainSurfaceAtlas : material.SurfaceTexture,
                 isTerrainLayered == true ? material.TerrainControl : material.EmissionTexture}};
            StaticArray<rhi::TextureHandle*, MATERIAL_TEXTURE_COUNT> destinations{
                {&description.Surface.Texture,
                 &description.SurfaceMap,
                 isTerrainLayered == true ? &description.TerrainControlMap : &description.EmissionMap}};
            for (usize texture = 0; texture < MATERIAL_TEXTURE_COUNT; ++texture)
            {
                usize index = NO_RESOURCE;
                // A terrain control image holds records and weights that shaders read at level zero only.
                const bool shouldBuildMipChain =
                    isTerrainLayered == false || sources[texture].Bytes != material.TerrainControl.Bytes;
                status = owner.AcquireTexture(sources[texture], shouldBuildMipChain, index);
                if (IsAccepted(status) == false)
                {
                    return status;
                }
                static_cast<void>(candidate.TexturePins.TryAdd(index));
                if (index != NO_RESOURCE)
                {
                    *destinations[texture] = owner.Textures[index].Handle;
                }
            }
            SceneItem drawing;
            drawing.Geometry = owner.Meshes[meshIndex].Handle;
            drawing.Transform = item.MeshToWorld;
            if (item.FoliageOrNull != nullptr)
            {
                drawing.FoliageOrNull = *item.FoliageOrNull;
                drawing.LodGeometry = coarse;
                drawing.LodPixels = item.FoliageLodPixels;
                drawing.FoliageWind = item.FoliageWind;
            }
            drawing.SourceId = candidate.Items.GetSize() + 1;
            drawing.InstanceIndex = static_cast<uint32>(candidate.Items.GetSize());
            drawing.DrawIndex = static_cast<uint32>(item.MeshIndex);
            if (chartTexture != NO_RESOURCE && chartOrNull != nullptr)
            {
                drawing.BakeSceneRevision = scene.SourceGeneration;
                drawing.BakeDependencyRevision = scene.SourceGeneration;
                description.Bake.Texture = owner.Textures[chartTexture].Handle;
                description.Bake.Scale = chartOrNull->Scale;
                description.Bake.UvTransform = {1, 1, 0, 0};
                description.Bake.SourceId = drawing.SourceId;
                description.Bake.SceneRevision = drawing.BakeSceneRevision;
                description.Bake.DependencyRevision = drawing.BakeDependencyRevision;
                description.Bake.Transform = drawing.Transform;
                description.Bake.AreTriangleChartsEnabled = true;
                description.Bake.ShouldAddToEnvironment = true;
                ++candidate.SurfaceChartDraws;
            }
            else if (probeTexture != NO_RESOURCE && item.SourceId != 0 &&
                     ContainsSourceId(scene.Inputs.ProbeReceiverIds, item.SourceId) == true)
            {
                description.ProbeVolume.Texture = owner.Textures[probeTexture].Handle;
                description.ProbeVolume.Grid = probeVolume.Grid;
                description.ProbeVolume.IrradianceScale = probeVolume.IrradianceScale;
                ++candidate.ProbeReceiverDraws;
            }
            const usize repetitions =
                drawing.FoliageOrNull.Get() != nullptr ? drawing.FoliageOrNull->Roots.GetSize() : 1;
            casterTriangles += uint64{geometry.IndexCount / TRIANGLE_CORNER_COUNT} * repetitions;
            static_cast<void>(candidate.Items.TryAdd(drawing));
            static_cast<void>(candidate.Descriptions.TryAdd(description));
        }
    }
    MeshLightShadowReport shadows;
    if (owner.HasMeshLights == true)
    {
        // An empty light set uploads one zero header, which the resolve never reads.
        if (candidate.MeshLightWords.IsEmpty() == true &&
            candidate.MeshLightWords.TryResize(MESH_LIGHT_POLYGON_HEADER_WORDS) == false)
        {
            return Status::OutOfMemory;
        }
        // Clustered profiles bound every shaded surface; the resolve then reads only its cell's emitters.
        if (owner.IsClustered == true)
        {
            const Status directional =
                BuildDirectionalShadowRegions({candidate.Lights.GetData(), candidate.Lights.GetSize()},
                                              candidate.BoundsWorld,
                                              candidate.ShadowResources->Atlas,
                                              candidate.UnshadowedDirectionalLights);
            if (directional != Status::Ready)
            {
                return directional;
            }
            DeferredShadowAtlas& atlas = candidate.ShadowResources->Atlas;
            uint32 reservedSquares = atlas.DirectionalCount + (math::IsEmpty(candidate.BoundsWorld) == false ? 1U : 0U);
            // Casters come first: they tag each record, and the grid lists each caster's records together.
            if (candidate.MeshLightCount != 0)
            {
                const Status casters = BuildRasterMeshLightShadowCasters(candidate.MeshLightWords,
                                                                         candidate.MeshLightCount,
                                                                         candidate.BoundsWorld,
                                                                         candidate.MeshLightShadowCasters,
                                                                         shadows);
                if (casters != Status::Ready)
                {
                    return casters;
                }
            }
            const math::Vector3 sizeWorld = candidate.BoundsWorld.Max - candidate.BoundsWorld.Min;
            constexpr float32 LOCAL_DIAMETER_METRES = 2 * SKY_VISIBILITY_LOCAL_RADIUS_METRES;
            // Require a useful gain and preserve the last square for cube casters.
            const bool shouldRefineSky =
                candidate.HasSkyAnchor == true &&
                math::Max(sizeWorld.X, math::Max(sizeWorld.Y, sizeWorld.Z)) > 2 * LOCAL_DIAMETER_METRES;
            bool hasCubeShadows = candidate.MeshLightShadowCasters.IsEmpty() == false;
            for (const DirectLight& light : candidate.Lights)
            {
                hasCubeShadows = hasCubeShadows == true || IsRasterPunctualShadowCandidate(light) == true;
            }
            const bool canRefineSky = shouldRefineSky == true &&
                                      (reservedSquares + 1 < MAX_RESERVED_SHADOW_SQUARES || hasCubeShadows == false);
            if (canRefineSky == true)
            {
                ++reservedSquares;
            }
            atlas.SkyRevision = scene.SourceGeneration;
            atlas.HasLocalSkyBudgetFallback = shouldRefineSky == true && canRefineSky == false;
            const Status grid = AppendRasterMeshLightGrid(candidate.MeshLightWords,
                                                          candidate.MeshLightCount,
                                                          candidate.BoundsWorld,
                                                          candidate.MeshLightGridWord);
            if (grid != Status::Ready)
            {
                return grid;
            }
            // The resolve finds the caster table through the grid, so a scene without a grid is unshadowed.
            if (candidate.MeshLightGridWord == 0)
            {
                shadows = { .UnshadowedRecords = shadows.ShadowedRecords + shadows.UnshadowedRecords };
                candidate.MeshLightShadowCasters.Clear();
            }
            const usize meshCasterCount = candidate.MeshLightShadowCasters.GetSize();
            const Status punctual = AppendRasterPunctualShadowCasters(candidate.Lights.AsView(),
                                                                      reservedSquares,
                                                                      candidate.MeshLightShadowCasters,
                                                                      atlas.PunctualWords,
                                                                      candidate.UnshadowedPunctualLights,
                                                                      owner.CanRefinePointShadowFaces);
            if (punctual != Status::Ready)
            {
                return punctual;
            }
            candidate.PunctualShadowLights =
                static_cast<uint32>(candidate.MeshLightShadowCasters.GetSize() - meshCasterCount);
            if (candidate.MeshLightShadowCasters.IsEmpty() == false)
            {
                if (AllocateRasterMeshLightShadowFaces(
                        candidate.MeshLightShadowCasters,
                        MESH_LIGHT_SHADOW_ATLAS_TEXELS,
                        { .ReservedSquareCount = reservedSquares, .NearTileCount = atlas.DirectionalCount }) == false)
                {
                    return Status::OutOfMemory;
                }
                for (usize index = 0; index < meshCasterCount; ++index)
                {
                    const MeshLightShadowCaster& caster = candidate.MeshLightShadowCasters[index];
                    for (uint32 face = 0; face < MESH_LIGHT_SHADOW_FACE_COUNT; ++face)
                    {
                        candidate.OccupiedMeshLightTexels +=
                            ((caster.FaceMask >> face) & 1U) * uint64{caster.FaceTexels} * caster.FaceTexels;
                    }
                }
                uint32 tableWord = 0;
                const Status table = AppendRasterMeshLightShadowTable(
                    candidate.MeshLightWords,
                    {candidate.MeshLightShadowCasters.GetData(), candidate.MeshLightShadowCasters.GetSize()},
                    MESH_LIGHT_SHADOW_ATLAS_TEXELS,
                    tableWord);
                if (table != Status::Ready)
                {
                    return table;
                }
                if (candidate.MeshLightGridWord != 0)
                {
                    candidate.MeshLightWords[candidate.MeshLightGridWord + MESH_LIGHT_GRID_CULL_WORD].Y =
                        static_cast<float32>(tableWord);
                }
                for (uint32& word : atlas.PunctualWords)
                {
                    if (word != 0)
                    {
                        word = tableWord + MESH_LIGHT_SHADOW_HEADER_WORDS + (word - 1) * MESH_LIGHT_SHADOW_CASTER_WORDS;
                    }
                }
            }
            // Each snapshot item can require one packet per source in both cascades. Leave room for
            // the ordinary frame and both whole-scene maps before admitting camera-dependent work.
            rhi::DeviceInfo information;
            const usize requiredDraws =
                SHADOW_FRAME_RESERVED_DRAWS + 2 * (1 + usize{atlas.DirectionalCount}) * candidate.Items.GetSize();
            atlas.HasNearSpace =
                footprint.CanReserveTiles == true && atlas.DirectionalCount != 0 &&
                rhi::GetDeviceInfo(owner.Device, information) == rhi::DeviceStatus::Ready &&
                requiredDraws <= information.Profile.Raster.DrawsPerFrame &&
                2 * uint64{atlas.DirectionalCount} * casterTriangles <= MAX_MESH_LIGHT_SHADOW_TRIANGLES_PER_FRAME &&
                HasDirectionalNearSpace(
                    {candidate.MeshLightShadowCasters.GetData(), candidate.MeshLightShadowCasters.GetSize()},
                    atlas.DirectionalCount);
            if (reservedSquares != 0 || candidate.MeshLightShadowCasters.IsEmpty() == false)
            {
                atlas.WidthTexels = candidate.MeshLightShadowCasters.IsEmpty() == true
                                        ? GetReservedShadowAtlasTexels(reservedSquares)
                                        : MESH_LIGHT_SHADOW_ATLAS_TEXELS;
                atlas.HeightTexels = atlas.WidthTexels;
                if (reservedSquares == MAX_RESERVED_SHADOW_SQUARES && atlas.HasNearSpace == true)
                {
                    // The local sky occupies the fourth square. An extra half-tile row preserves both policies.
                    const uint32 height = atlas.HeightTexels + DIRECTIONAL_NEAR_TILE_TEXELS;
                    const rhi::FormatCapabilities& format =
                        information.Profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba8Unorm)];
                    atlas.HasNearSpace = height <= information.Profile.Raster.MaxTextureDimension2D &&
                                         height <= format.MaxAttachmentDimension2D &&
                                         height <= format.MaxSampledDimension2D;
                    if (atlas.HasNearSpace == true)
                    {
                        atlas.HeightTexels = height;
                    }
                }
            }
            FitNearRegions(candidate.BoundsWorld, footprint, atlas);
            const Status sky = BuildSkyVisibilityRegions(candidate.BoundsWorld, atlas);
            if (sky != Status::Ready)
            {
                return sky;
            }
            if (canRefineSky == true)
            {
                BuildLocalSkyVisibilityRegions(atlas);
            }
            if (matchingCastersOrNull != nullptr &&
                matchingCastersOrNull->CanReuseDirectionalNearCascades(footprint) == true)
            {
                const PreparedShadowResources& previous = matchingCastersOrNull->GetShadowResources();
                const DeferredShadowAtlas& old = previous.Atlas;
                if (old.WidthTexels == atlas.WidthTexels && old.HeightTexels == atlas.HeightTexels &&
                    old.NearCount == atlas.NearCount && old.LocalSkyCount == atlas.LocalSkyCount &&
                    HasCompletedShadowAtlas(old) == true)
                {
                    candidate.ShadowResources->Backing = previous.Backing;
                    atlas.Submitted = old.Submitted;
                    atlas.SkyRevision = old.SkyRevision;
                }
            }
        }
        const Status status = AllocateShadowResources(
            {candidate.MeshLightWords.GetData(), candidate.MeshLightWords.GetSize()},
            *candidate.ShadowResources,
            candidate.MeshLightShadowCasters.IsEmpty() == true ? AtlasFallback::DropNearRowOrLocalSky
                                                               : AtlasFallback::DropNearRow);
        if (IsAccepted(status) == false)
        {
            return status;
        }
    }
    if (owner.HasMeshLights == true)
    {
        owner.Report.MeshLightPolygons = candidate.MeshLightCount;
        owner.Report.MeshLightBytes = uint64{candidate.MeshLightWords.GetSize()} * sizeof(math::Vector4);
        owner.Report.MeshLightShadowCasters =
            static_cast<uint32>(candidate.MeshLightShadowCasters.GetSize()) - candidate.PunctualShadowLights;
        owner.Report.PunctualShadowLights = candidate.PunctualShadowLights;
        owner.Report.UnshadowedPunctualLights = candidate.UnshadowedPunctualLights;
        owner.Report.UnshadowedMeshLights = shadows.UnshadowedRecords;
        owner.Report.MeshLightShadowFaces = shadows.Faces;
        owner.Report.DirectionalShadowLightSourceId =
            candidate.ShadowResources->Atlas.DirectionalCount == 0
                ? 0
                : candidate.ShadowResources->Atlas.Directional[0].Light.SourceId;
        owner.Report.DirectionalShadowLights = candidate.ShadowResources->Atlas.DirectionalCount;
        owner.Report.PreparedDirectionalNearRegions += candidate.ShadowResources->Atlas.NearCount;
        owner.Report.DirectionalNearRegions = candidate.ShadowResources->Atlas.NearCount;
        owner.Report.UnshadowedDirectionalLights = candidate.UnshadowedDirectionalLights;
        owner.Report.SkyVisibilityMaps = candidate.ShadowResources->Atlas.SkyCount;
    }
    if (owner.IsClustered == true && math::IsEmpty(candidate.BoundsWorld) == false)
    {
        // A half-metre margin gives planar scenes nonzero cells. The shader evaluates
        // every light outside the representable grid, so clamping never drops illumination.
        const math::Vector3 minimumWorld = candidate.BoundsWorld.Min;
        const math::Vector3 maximumWorld = candidate.BoundsWorld.Max;
        candidate.Clusters.Bounds = {
            {math::Clamp(minimumWorld.X - 0.5F, -MAX_CLUSTER_COORDINATE, MAX_CLUSTER_COORDINATE - 1),
             math::Clamp(minimumWorld.Y - 0.5F, -MAX_CLUSTER_COORDINATE, MAX_CLUSTER_COORDINATE - 1),
             math::Clamp(minimumWorld.Z - 0.5F, -MAX_CLUSTER_COORDINATE, MAX_CLUSTER_COORDINATE - 1)},
            {math::Clamp(maximumWorld.X + 0.5F, -MAX_CLUSTER_COORDINATE + 1, MAX_CLUSTER_COORDINATE),
             math::Clamp(maximumWorld.Y + 0.5F, -MAX_CLUSTER_COORDINATE + 1, MAX_CLUSTER_COORDINATE),
             math::Clamp(maximumWorld.Z + 0.5F, -MAX_CLUSTER_COORDINATE + 1, MAX_CLUSTER_COORDINATE)},
        };
    }
    if (candidate.Materials.TryResize(candidate.Descriptions.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    if (reuse.PreviousOrNull != nullptr)
    {
        candidate.ReuseMaterials(*reuse.PreviousOrNull->mState);
    }
    const Status status = generation->Poll();
    if (IsAccepted(status) == true)
    {
        outGeneration = Move(generation);
    }
    return status;
}
} // namespace ludus::graphics::renderer::internal
