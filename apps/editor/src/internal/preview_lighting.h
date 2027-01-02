#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>

#include "internal/preview_area_lights.h"
#include "internal/qt_numeric_stream.h"
#include "internal/render_scene.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

namespace ludus::editor::preview_lighting
{
using namespace foundation;
namespace math = foundation::math;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace format = content::scene_format;
constexpr usize MAX_INSTANCES = format::IMPORT_LIMITS.Objects;
constexpr usize MAX_EMITTER_TRIANGLES = format::IMPORT_LIMITS.Vertices / rr::AREA_TRIANGLE_CORNERS;
constexpr uint32 SHADOW_ATLAS_PIXELS = 2048;
constexpr uint32 SHADOW_COLUMNS = 9;
constexpr uint32 SHADOW_CELL_PIXELS = SHADOW_ATLAS_PIXELS / SHADOW_COLUMNS;
constexpr uint32 SHADOW_GUTTER_PIXELS = 2;
constexpr uint32 SHADOW_INNER_PIXELS = SHADOW_CELL_PIXELS - SHADOW_GUTTER_PIXELS * 2;

inline uint64 ReadRevision(const QByteArray& key, int32 start) noexcept
{
    uint64 result = 0;
    for (int32 i = 0; i < static_cast<int32>(sizeof(uint64)); ++i)
    {
        result |= uint64{static_cast<uint8>(key[start + i])} << (i * 8);
    }
    return result == 0 ? 1 : result;
}

[[nodiscard]] LUDUS_INLINE bool AreProbeGridsEqual(const rr::GiProbeGrid& left, const rr::GiProbeGrid& right) noexcept
{
    return left.OriginWorld == right.OriginWorld && left.Spacing == right.Spacing && left.Counts == right.Counts;
}

// Camera state is absent. Typed geometry is tightly packed (asserted below);
// hash it directly without allocating a second scene-sized serialization buffer.
inline QByteArray MakeKey(const RenderScene& scene)
{
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << scene.AssetsIdentity << scene.Lit << static_cast<uint32>(rr::LIGHTING_PROFILE_VERSION);
    // Switched-off sources change the presented lights but not the definition hashed below.
    // Unswitched scenes add nothing, so their keys and bake revisions stay as they were.
    if (scene.LightSwitchIdentity.isEmpty() == false)
    {
        stream << scene.LightSwitchIdentity;
    }
    for (const PreviewObject& object : scene.Objects)
    {
        stream << object.Id << object.Mesh << object.Surface << object.Texture;
        for (const math::Vector3& column : object.Transform.Columns)
        {
            stream << column.X << column.Y << column.Z;
        }
        stream << object.Transform.Translation.X << object.Transform.Translation.Y << object.Transform.Translation.Z;
        stream << object.Tint.X << object.Tint.Y << object.Tint.Z << object.Tint.W;
    }
    for (const PreviewFoliageSet& set : scene.FoliageSets)
    {
        stream << QByteArrayLiteral("foliage") << set.SampleMetres << set.OriginWorld.X << set.OriginWorld.Y
               << set.OriginWorld.Z << set.Pages;
    }
    for (const PreviewSurface& surface : scene.Surfaces)
    {
        stream << surface.Texture << surface.Repeat << surface.Metallic << surface.Roughness;
        stream << static_cast<uint32>(surface.Scattering.Model);
        for (const float32 value : surface.Scattering.Eta)
        {
            stream << value;
        }
        for (const float32 value : surface.Scattering.K)
        {
            stream << value;
        }
        stream << surface.Scattering.AlphaU << surface.Scattering.AlphaV << surface.Scattering.CoatingEta
               << surface.Scattering.CoatingThickness;
        stream << surface.Tint.X << surface.Tint.Y << surface.Tint.Z << surface.Tint.W;
        stream << surface.Emission.X << surface.Emission.Y << surface.Emission.Z;
        stream << surface.IsAlphaMasked << surface.AlphaCutoff;
        stream << surface.SurfaceTexture << surface.EmissionTexture << surface.NormalScale << surface.CliffRepeatMetres;
        stream << surface.TerrainColorAtlas << surface.TerrainSurfaceAtlas << surface.TerrainControl;
    }
    if (scene.AlwaysOnLightIds.isEmpty() == false)
    {
        stream << QByteArrayLiteral("always-on-light-bake");
        WriteLittleEndianUint64(stream, static_cast<uint64>(scene.AlwaysOnLightIds.size()));
        for (const uint64 sourceId : scene.AlwaysOnLightIds)
        {
            WriteLittleEndianUint64(stream, sourceId);
        }
    }
    if (scene.ProbeGrid.Counts[0] != 0 || scene.GiProbeReceiverIds.isEmpty() == false)
    {
        stream << QByteArrayLiteral("static-gi-probes");
        stream << scene.ProbeGrid.OriginWorld.X << scene.ProbeGrid.OriginWorld.Y << scene.ProbeGrid.OriginWorld.Z
               << scene.ProbeGrid.Spacing;
        for (const uint32 count : scene.ProbeGrid.Counts)
        {
            stream << count;
        }
        WriteLittleEndianUint64(stream, static_cast<uint64>(scene.GiProbeReceiverIds.size()));
        for (const uint64 sourceId : scene.GiProbeReceiverIds)
        {
            WriteLittleEndianUint64(stream, sourceId);
        }
    }
    if (scene.Definition != nullptr)
    {
        for (const resources::SceneMaterial& material : scene.Definition->Materials)
        {
            WriteLittleEndianUint64(stream, material.AreaSourceId);
            stream << material.EmissionPower << material.HasEmissionPower << material.IsEmissionTwoSided;
        }
        for (const resources::SceneObject& object : scene.Definition->Objects)
        {
            WriteLittleEndianUint64(stream, object.SourceId);
        }
        for (const resources::SceneLight& light : scene.Definition->Lights)
        {
            WriteLittleEndianUint64(stream, light.SourceId);
            stream << static_cast<uint32>(light.Kind) << light.IsEnabled;
            stream << light.IntensityRgb.X << light.IntensityRgb.Y << light.IntensityRgb.Z;
            stream << light.PositionWorld.X << light.PositionWorld.Y << light.PositionWorld.Z;
            stream << light.DirectionWorld.X << light.DirectionWorld.Y << light.DirectionWorld.Z;
            stream << light.Range << light.InnerCos << light.OuterCos;
            // Lights without an angular size keep the signature of earlier bakes.
            if (light.AngularRadiusRadians > 0)
            {
                stream << light.AngularRadiusRadians;
            }
        }
        const resources::SceneEnvironment& environment = scene.Definition->Environment;
        stream << environment.Width << environment.Height << environment.Rgb.X << environment.Rgb.Y
               << environment.Rgb.Z;
        for (const math::Vector3& pixel : environment.Pixels)
        {
            stream << pixel.X << pixel.Y << pixel.Z;
        }
    }
    static_assert(sizeof(math::Vector3) == sizeof(float32) * 3);
    static_assert(sizeof(math::Vector2) == sizeof(float32) * 2);
    if (scene.Definition != nullptr)
    {
        WriteLittleEndianUint64(stream, static_cast<uint64>(scene.Definition->Meshes.GetSize()));
        WriteLittleEndianUint64(stream, static_cast<uint64>(scene.Definition->Textures.GetSize()));
        for (const resources::SceneMesh& mesh : scene.Definition->Meshes)
        {
            WriteLittleEndianUint64(stream, static_cast<uint64>(mesh.Positions.GetSize()));
            WriteLittleEndianUint64(stream, static_cast<uint64>(mesh.Normals.GetSize()));
            WriteLittleEndianUint64(stream, static_cast<uint64>(mesh.Texcoords.GetSize()));
            WriteLittleEndianUint64(stream, static_cast<uint64>(mesh.BakeTexcoords.GetSize()));
            WriteLittleEndianUint64(stream, static_cast<uint64>(mesh.Indices.GetSize()));
        }
        for (const resources::SceneTexture& texture : scene.Definition->Textures)
        {
            stream << texture.Width << texture.Height;
            WriteLittleEndianUint64(stream, static_cast<uint64>(texture.Pixels.GetSize()));
        }
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(bytes);
    const auto addBytes = [&hash](const void* dataOrNull, usize count) {
        hash.addData(QByteArrayView(static_cast<const char*>(dataOrNull), static_cast<isize>(count)));
    };
    if (scene.Definition != nullptr)
    {
        for (const resources::SceneMesh& mesh : scene.Definition->Meshes)
        {
            addBytes(mesh.Positions.GetData(), mesh.Positions.GetSize() * sizeof(math::Vector3));
            addBytes(mesh.Normals.GetData(), mesh.Normals.GetSize() * sizeof(math::Vector3));
            addBytes(mesh.Texcoords.GetData(), mesh.Texcoords.GetSize() * sizeof(math::Vector2));
            addBytes(mesh.BakeTexcoords.GetData(), mesh.BakeTexcoords.GetSize() * sizeof(math::Vector2));
            addBytes(mesh.Indices.GetData(), mesh.Indices.GetSize() * sizeof(uint32));
        }
        for (const resources::SceneTexture& texture : scene.Definition->Textures)
        {
            addBytes(texture.Pixels.GetData(), texture.Pixels.GetSize());
        }
    }
    return hash.result();
}

struct Inputs final
{
    rr::LightSelection Lights;
    rr::LightClusterDescription Clusters;
    /// One per placed object (at most MAX_INSTANCES), heap-owned so preparation stays off the stack.
    Array<rr::StaticLightingSurfaceDescription> Surfaces;
    StaticArray<rr::ShadowRegion, rr::SHADOW_REGION_CAPACITY> Shadows{};
    uint32 ShadowCount = 0;
    uint32 AreaCount = 0;
    uint64 SceneRevision = 0;
    uint64 DependencyRevision = 0;
};

/// Reuse a nonemissive surface’s first draw material when its tint matches. Entries of plant parts follow the objects'.
[[nodiscard]] inline bool BuildMaterialOwners(const RenderScene& scene, Array<usize>& outOwners) noexcept
{
    Array<usize> firstUse;
    Array<usize> owners;
    const usize surfaceCount = static_cast<usize>(scene.Surfaces.size());
    const usize objectCount = static_cast<usize>(scene.Objects.size());
    const usize partCount = static_cast<usize>(scene.FoliageParts.size());
    if (firstUse.TryResize(surfaceCount) == false || owners.TryResize(objectCount + partCount) == false)
    {
        return false;
    }
    for (usize& index : firstUse)
    {
        index = objectCount;
    }
    for (usize index = 0; index < objectCount; ++index)
    {
        const PreviewObject& object = scene.Objects[static_cast<qsizetype>(index)];
        const usize surfaceIndex = static_cast<usize>(object.Surface);
        if (surfaceIndex >= surfaceCount)
        {
            return false;
        }
        owners[index] = index;
        const PreviewSurface& surface = scene.Surfaces[object.Surface];
        // Emissive surfaces can resolve differently per placement, including on degenerate geometry.
        if (surface.Emission != math::Vector3{} || surface.HasEmissionPower == true)
        {
            continue;
        }
        usize& first = firstUse[surfaceIndex];
        if (first == objectCount)
        {
            first = index;
        }
        if (scene.Objects[static_cast<qsizetype>(first)].Tint == object.Tint)
        {
            owners[index] = first;
        }
    }
    // Plant parts follow the objects and share a material among themselves, because baked objects replace theirs.
    // Bending parts stay separate from anchored trunks because wind shaders cannot bind to rigid or anchored items.
    for (usize part = 0; part < partCount; ++part)
    {
        const PreviewObject& current = scene.FoliageParts[static_cast<qsizetype>(part)].Draw;
        const int32 surface = current.Surface;
        if (static_cast<usize>(surface) >= surfaceCount)
        {
            return false;
        }
        const bool isCurrentBending =
            current.FoliageWind.IsAnchored == false && current.FoliageWind.MaximumMainBendMetres > 0;
        usize first = 0;
        while (true)
        {
            const PreviewObject& candidate = scene.FoliageParts[static_cast<qsizetype>(first)].Draw;
            const bool isCandidateBending =
                candidate.FoliageWind.IsAnchored == false && candidate.FoliageWind.MaximumMainBendMetres > 0;
            if (candidate.Surface == surface && isCandidateBending == isCurrentBending)
            {
                break;
            }
            ++first;
        }
        owners[objectCount + part] = objectCount + first;
    }
    outOwners = Move(owners);
    return true;
}

/// Consumer of BuildInputs.
enum class InputsTarget : uint8
{
    /// Raster Lit shading and the Light count debug view, which counts shadowed contributions: authored
    /// lights, one area proxy per planar emissive patch, and shadow regions.
    Raster,
    /// Reference transport samples emissive triangles and traces visibility itself, so it receives the
    /// authored lights and resolved surface emission only. Area proxies are not built and their capacity
    /// never limits a reference.
    Reference,
    /// Debug views that read no lighting (normals, depth, roughness, metallic, UV and wireframe) receive
    /// per-object surfaces only. No lights, area proxies or shadow regions are built, so no lighting budget
    /// limits them, however many emissive patches the World has.
    Surfaces,
};

/// Budget that BuildInputs exceeded when it returned CapacityExceeded.
enum class InputsLimit : uint8
{
    /// Authored lights plus one area proxy per planar emissive patch exceed rr::MAX_DIRECT_LIGHTS.
    Lights,
    /// The Raster target's shadow faces exceed rr::SHADOW_REGION_CAPACITY.
    ShadowFaces,
    /// One emitter has too many triangles, or its authored power resolves to an unrepresentable radiance.
    Emitter,
};

/// Build the preview's lighting inputs for target. outInputs is written only on Ready.
/// @param outLimitOrNull When not null, receives the exceeded budget on CapacityExceeded; otherwise untouched.
inline rhi::RasterStatus BuildInputs(const RenderScene& scene,
                                     const QByteArray& key,
                                     Inputs& outInputs,
                                     InputsTarget target = InputsTarget::Raster,
                                     InputsLimit* outLimitOrNull = nullptr)
{
    const auto exceed = [outLimitOrNull](InputsLimit limit) {
        if (outLimitOrNull != nullptr)
        {
            *outLimitOrNull = limit;
        }
        return rhi::RasterStatus::CapacityExceeded;
    };
    if (scene.Definition == nullptr || key.size() < static_cast<isize>(sizeof(uint64) * 2) ||
        scene.Definition->Objects.GetSize() > MAX_INSTANCES ||
        scene.Definition->Objects.GetSize() != static_cast<usize>(scene.Objects.size()))
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    Inputs result;
    if (result.Surfaces.TryResize(scene.Definition->Objects.GetSize()) == false)
    {
        return rhi::RasterStatus::OutOfMemory;
    }
    result.SceneRevision = ReadRevision(key, 0);
    result.DependencyRevision = ReadRevision(key, static_cast<int32>(sizeof(uint64)));
    const float32 radius = math::Max(scene.Radius, .1F);
    result.Clusters.Bounds = {scene.Center - math::Vector3{radius, radius, radius},
                              scene.Center + math::Vector3{radius, radius, radius}};
    if (target != InputsTarget::Surfaces)
    {
        result.Lights = scene.AuthoredLights;
    }
    for (usize objectIndex = 0; objectIndex < scene.Definition->Objects.GetSize(); ++objectIndex)
    {
        const PreviewObject& object = scene.Objects[static_cast<int32>(objectIndex)];
        const PreviewSurface& surface = scene.Surfaces[object.Surface];
        const resources::SceneObject& source = scene.Definition->Objects[objectIndex];
        const resources::SceneMaterial& material = scene.Definition->Materials[source.Material];
        const resources::SceneMesh& mesh = scene.Definition->Meshes[source.Mesh];
        if (surface.HasUnresolvedMaterial == true && target == InputsTarget::Reference)
        {
            return rhi::RasterStatus::Unsupported;
        }
        rr::StaticLightingSurfaceDescription& overrideSurface = result.Surfaces[objectIndex];
        overrideSurface.ShouldExcludeFromBake = scene.GiProbeReceiverIds.contains(source.SourceId);
        overrideSurface.Texture = surface.Texture >= 0 ? static_cast<uint32>(surface.Texture) : format::NO_TEXTURE;
        overrideSurface.Tint = {surface.Tint.X * object.Tint.X,
                                surface.Tint.Y * object.Tint.Y,
                                surface.Tint.Z * object.Tint.Z,
                                surface.Tint.W * object.Tint.W};
        overrideSurface.Metallic = surface.Metallic;
        overrideSurface.Roughness = surface.Roughness;
        overrideSurface.Scattering = surface.Scattering;
        overrideSurface.Program = surface.Program;
        overrideSurface.Emission = surface.Emission;
        overrideSurface.IsEmissionTwoSided = material.IsEmissionTwoSided;
        overrideSurface.ShouldRepeatTexture = surface.Repeat;
        if (surface.IsAlphaMasked == true)
        {
            overrideSurface.Alpha = rr::MaterialAlpha::Masked;
            overrideSurface.AlphaCutoff = surface.AlphaCutoff;
        }
        if (target == InputsTarget::Surfaces || material.IsEmissionDisplayOnly == true ||
            surface.Emission == math::Vector3{})
        {
            continue;
        }
        const usize triangles = mesh.Indices.GetSize() / rr::AREA_TRIANGLE_CORNERS;
        if (triangles > MAX_EMITTER_TRIANGLES)
        {
            return exceed(InputsLimit::Emitter);
        }
        float64 area = 0;
        for (usize i = 0; i < triangles; ++i)
        {
            const math::Vector3 a = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i * 3]]);
            const math::Vector3 b = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i * 3 + 1]]);
            const math::Vector3 c = math::TransformPoint(object.Transform, mesh.Positions[mesh.Indices[i * 3 + 2]]);
            area += static_cast<float64>(math::Length(math::Cross(b - a, c - a))) * .5;
        }
        if (area <= 0)
        {
            // Every triangle collapsed: no surface emits, so there is no proxy to add.
            overrideSurface.Emission = {};
            continue;
        }
        if (material.HasEmissionPower == true)
        {
            const rhi::RasterStatus resolved = rr::ResolveMeshEmissionPower(surface.Emission,
                                                                            material.EmissionPower,
                                                                            area,
                                                                            material.IsEmissionTwoSided,
                                                                            overrideSurface.Emission);
            if (resolved == rhi::RasterStatus::CapacityExceeded)
            {
                return exceed(InputsLimit::Emitter);
            }
            if (resolved != rhi::RasterStatus::Ready)
            {
                return resolved;
            }
        }
        if (target == InputsTarget::Reference)
        {
            continue;
        }
        // The proxy of a texture-modulated emitter uses the map's average over the surface that emits it.
        const math::Vector3 proxyEmission =
            math::Hadamard(overrideSurface.Emission, ComputeEmissionMapMean(scene, object));
        if (proxyEmission.X == 0 && proxyEmission.Y == 0 && proxyEmission.Z == 0)
        {
            continue; // A black emission map emits nothing to approximate.
        }
        uint32 added = 0;
        const rhi::RasterStatus status = AppendPreviewAreaLights(mesh,
                                                                 object.Transform,
                                                                 proxyEmission,
                                                                 material.IsEmissionTwoSided,
                                                                 source.SourceId,
                                                                 math::Min(1000000.0F, math::Max(10.0F, radius * 8)),
                                                                 result.Lights,
                                                                 added);
        if (status == rhi::RasterStatus::CapacityExceeded)
        {
            return exceed(InputsLimit::Lights);
        }
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        result.AreaCount += added;
    }
    rr::LightSelection normalized;
    const rhi::RasterStatus normalizedStatus =
        rr::NormalizeDirectLights(result.Lights.Lights, result.Lights.Count, normalized);
    if (normalizedStatus == rhi::RasterStatus::CapacityExceeded)
    {
        return exceed(InputsLimit::Lights);
    }
    if (normalizedStatus != rhi::RasterStatus::Ready)
    {
        return normalizedStatus;
    }
    result.Lights = normalized;
    if (target != InputsTarget::Raster)
    {
        outInputs = Move(result);
        return rhi::RasterStatus::Ready;
    }
    for (usize i = 0; i < result.Lights.Count; ++i)
    {
        const rr::DirectLight& light = result.Lights.Lights[i];
        if (scene.RasterUnshadowedLightIds.contains(light.SourceId) == true)
        {
            continue;
        }
        const bool isCube = light.Kind == rr::LightKind::Point || light.Kind == rr::LightKind::AreaOneSided ||
                            light.Kind == rr::LightKind::AreaTwoSided;
        const uint32 count = isCube == true ? rr::POINT_SHADOW_FACES : 1;
        if (count > rr::SHADOW_REGION_CAPACITY - result.ShadowCount)
        {
            return exceed(InputsLimit::ShadowFaces);
        }
        for (uint32 face = 0; face < count; ++face)
        {
            rr::ShadowRegion& region = result.Shadows[result.ShadowCount];
            region.Light = light;
            region.Interior = {(result.ShadowCount % SHADOW_COLUMNS) * SHADOW_CELL_PIXELS + SHADOW_GUTTER_PIXELS,
                               (result.ShadowCount / SHADOW_COLUMNS) * SHADOW_CELL_PIXELS + SHADOW_GUTTER_PIXELS,
                               SHADOW_INNER_PIXELS,
                               SHADOW_INNER_PIXELS};
            region.NearDistance = math::Min(.01F, light.Range * .01F);
            rhi::RasterStatus status = rhi::RasterStatus::Ready;
            if (isCube == true)
            {
                region.CubeFace = face;
                status = rr::BuildPointShadowMatrix(light.Position,
                                                    face,
                                                    region.NearDistance,
                                                    light.Range,
                                                    region.WorldToClip);
            }
            else if (light.Kind == rr::LightKind::Directional)
            {
                status = rr::BuildDirectionalShadowMatrix(result.Clusters.Bounds,
                                                          light.Direction,
                                                          SHADOW_INNER_PIXELS,
                                                          region.WorldToClip);
            }
            else
            {
                if (light.OuterCos <= 0)
                {
                    return rhi::RasterStatus::Unsupported;
                }
                math::Matrix4 worldToView;
                math::Matrix4 viewToClip;
                const math::Vector3 up =
                    math::Abs(light.Direction.Y) > .9F ? math::Vector3{1, 0, 0} : math::Vector3{0, 1, 0};
                const float32 fov = 2 * math::Atan2(math::Sqrt(1 - light.OuterCos * light.OuterCos), light.OuterCos);
                if (math::TryLookAt(light.Position, light.Position + light.Direction, up, worldToView) !=
                        math::MathStatus::Success ||
                    math::TryPerspectiveReverseZ(fov, 1, region.NearDistance, light.Range, viewToClip) !=
                        math::MathStatus::Success)
                {
                    return rhi::RasterStatus::InvalidDescription;
                }
                for (math::Vector4& column : viewToClip.Columns)
                {
                    column.Z = column.W - column.Z;
                }
                region.WorldToClip = viewToClip * worldToView;
            }
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            ++result.ShadowCount;
        }
    }
    outInputs = Move(result);
    return rhi::RasterStatus::Ready;
}
} // namespace ludus::editor::preview_lighting
