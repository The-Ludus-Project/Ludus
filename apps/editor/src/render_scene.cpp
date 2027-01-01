#include "internal/render_scene.h"
#include "internal/builtin_world.h"
#include "internal/editor_camera_controller.h"
#include "internal/qt_numeric_stream.h"
#include "internal/render_scene_limits.h"
#include "internal/voxel_edit_session.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_aperture.h"
#include "internal/world_camera.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_demo_support.h"
#include "internal/world_document.h"
#include "internal/world_foliage.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_scene.h"
#include "internal/world_human.h"
#include "internal/world_human_cook.h"
#include "internal/world_planar_mask.h"
#include "internal/world_planar_screen.h"
#include "internal/world_probe_volume.h"
#include "internal/world_renderable.h"
#include "internal/world_static_groom.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_layers.h"
#include "internal/world_virtual_detector.h"
#include "internal/world_visibility.h"
#include "internal/world_weather_start.h"

#include <ludus/gameplay/playable_world/playable_rain.h>

#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/owned_object.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/world/celestial_transform.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/raster.h>

#include <bit>
#include <limits>
#include <string_view>

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>

#include <QSet>

namespace ludus::editor
{
RenderScene::~RenderScene() = default;
RenderScene::RenderScene(const RenderScene& other) = default;
RenderScene::RenderScene(RenderScene&& other) noexcept = default;
RenderScene& RenderScene::operator=(const RenderScene& other) = default;
RenderScene& RenderScene::operator=(RenderScene&& other) noexcept = default;

namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace format = ludus::content::scene_format;
namespace camera = gameplay::camera;
namespace rr = graphics::renderer;
bool Fail(QString& error, const QString& text)
{
    error = text;
    return false;
}
/// Distinct texture, tint, metallic and roughness combinations an authored World supports; identical surfaces are
/// shared.
constexpr qsizetype MAX_AUTHORED_PREVIEW_SURFACES = 8;

/// Share an identical authored surface or add one within MAX_AUTHORED_PREVIEW_SURFACES.
bool AddPreviewSurface(RenderScene& inoutScene, const PreviewSurface& surface, int32& outIndex, QString& outError)
{
    for (int32 i = 0; i < inoutScene.Surfaces.size(); ++i)
    {
        const PreviewSurface& existing = inoutScene.Surfaces[i];
        if (existing.Texture == surface.Texture && existing.Tint == surface.Tint &&
            existing.FlatTint == surface.FlatTint && existing.Metallic == surface.Metallic &&
            existing.Roughness == surface.Roughness && existing.TerrainControl == surface.TerrainControl)
        {
            outIndex = i;
            return true;
        }
    }
    if (inoutScene.Surfaces.size() == MAX_AUTHORED_PREVIEW_SURFACES)
    {
        outError = QStringLiteral("Preview supports eight distinct surfaces; identical surfaces are shared. Set a "
                                  "terrain's Surface to Plain or remove a textured object.");
        return false;
    }
    outIndex = static_cast<int32>(inoutScene.Surfaces.size());
    inoutScene.Surfaces.append(surface);
    return true;
}
/// Distinct codes of one 8-bit texture channel.
constexpr usize CHANNEL_CODES = 256;
/// Largest 8-bit channel code, which encodes 1.
constexpr float32 MAX_CHANNEL_CODE = 255.0F;
/// Color channels averaged by ComputeLinearMeanRgb; alpha is the fourth texel byte.
constexpr usize COLOR_CHANNELS = 3;
/// Flat base color of a decoded cooked texture for consumers that sample no textures: the
/// unweighted mean of its mip-zero RGB in linear space. Each sRGB byte is decoded before
/// averaging, never averaged as a code. Alpha is ignored: a consumer that samples no texture
/// cannot evaluate a LUSCN v5 alpha mask, so it draws the surface covered. Counting codes per channel makes the result
/// independent of texel order. Decoding already bounded the texture by the SceneFormat texel and
/// byte caps, so the work is linear in at most BundleLimits::TotalTextureBytes per scene.
math::Vector3 ComputeLinearMeanRgb(const resources::SceneTexture& texture) noexcept
{
    const usize texelCount = texture.Pixels.GetSize() / format::TEXEL_BYTES;
    if (texelCount == 0)
    {
        return {};
    }
    StaticArray<uint64, CHANNEL_CODES * COLOR_CHANNELS> counts{};
    const uint8* bytes = texture.Pixels.GetData();
    for (usize texel = 0; texel < texelCount; ++texel)
    {
        for (usize channel = 0; channel < COLOR_CHANNELS; ++channel)
        {
            ++counts[channel * CHANNEL_CODES + bytes[texel * format::TEXEL_BYTES + channel]];
        }
    }
    StaticArray<float64, COLOR_CHANNELS> sums{};
    for (usize code = 0; code < CHANNEL_CODES; ++code)
    {
        const float64 linear = static_cast<float64>(math::DecodeSrgb(static_cast<float32>(code) / MAX_CHANNEL_CODE));
        for (usize channel = 0; channel < COLOR_CHANNELS; ++channel)
        {
            sums[channel] += linear * static_cast<float64>(counts[channel * CHANNEL_CODES + code]);
        }
    }
    const float64 count = static_cast<float64>(texelCount);
    return {static_cast<float32>(sums[0] / count),
            static_cast<float32>(sums[1] / count),
            static_cast<float32>(sums[2] / count)};
}
/// Corners of an axis-aligned box.
constexpr usize AABB_CORNER_COUNT = 8;
/// Largest magnitude of an authored preview coordinate, UV or transformed vertex.
constexpr float64 MAX_PREVIEW_COORDINATE = 1e6;
/// MAX_PREVIEW_COORDINATE for single-precision transformed geometry.
constexpr float32 MAX_PREVIEW_COORDINATE_FLOAT = 1e6F;
/// Orthogonality tolerance for a World object's composed transform.
constexpr float32 WORLD_TRANSFORM_TOLERANCE = 1e-4F;
/// Most positions one preview mesh may declare.
constexpr usize MAX_PREVIEW_MESH_POSITIONS = 4096;
/// Most triangle indices one preview mesh may declare.
constexpr usize MAX_PREVIEW_MESH_INDICES = 12288;
/// Indices per triangle in a preview mesh index list.
constexpr usize TRIANGLE_INDEX_COUNT = 3;
/// Components of a preview mesh position or normal (X, Y and Z).
constexpr usize POSITION_COMPONENT_COUNT = 3;
/// Unitless scale on the farthest scene-bound corner distance, so geometry on the bound is not
/// clipped by rounding at a finite far plane.
constexpr float32 FINITE_FAR_MARGIN = 1.01F;
/// Minimum far-to-near ratio of a finite preview projection; a scene entirely inside the near
/// plane still yields a valid (empty) frustum.
constexpr float32 MIN_FAR_TO_NEAR = 2.0F;
/// Mesh-local positions of scene mesh meshIndex. A cooked scene (Definition set) keeps its
/// geometry only in the decoded definition, whose mesh table parallels RenderScene::Meshes.
/// @pre meshIndex indexes scene.Meshes and, when set, the definition's mesh table.
BorrowedView<const math::Vector3> GetMeshPositions(const RenderScene& scene, int32 meshIndex) noexcept
{
    if (scene.Definition != nullptr)
    {
        const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(meshIndex)];
        return {mesh.Positions.GetData(), mesh.Positions.GetSize()};
    }
    const PreviewMesh& mesh = scene.Meshes[meshIndex];
    return {mesh.Positions.constData(), static_cast<usize>(mesh.Positions.size())};
}
/// Rewrite a finite reverse-Z view (near 1, far 0, Greater) for the conventional convention
/// (near 0, far 1, Less) by replacing clip z with w - z. Exact only for a finite projection: an
/// infinite one would map its absent far plane to the degenerate depth 1 at infinity.
void ConvertToConventionalDepth(rr::ViewDescription& inoutView) noexcept
{
    for (math::Vector4& column : inoutView.WorldToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    inoutView.Depth = rr::DepthConvention::Conventional;
    inoutView.InfiniteFar = false;
}
void ResolveGiProbeReceiverDraws(RenderScene& inoutScene)
{
    inoutScene.GiProbeReceiverIds.clear();
    if (inoutScene.GiProbeReceiverEntityIds.isEmpty() == true)
    {
        return;
    }
    for (qsizetype index = 0; index < inoutScene.Objects.size(); ++index)
    {
        const PreviewObject& object = inoutScene.Objects[index];
        if (inoutScene.GiProbeReceiverEntityIds.contains(object.Id) == true)
        {
            const uint64 sourceId = inoutScene.Definition != nullptr
                                        ? inoutScene.Definition->Objects[static_cast<usize>(index)].SourceId
                                        : ComputeRenderSceneSourceId(object.Id);
            inoutScene.GiProbeReceiverIds.append(sourceId);
        }
    }
}

/// Leave the untextured surfaces out of a scene that stays unlit: its preview draws those objects, such as terrain
/// water, from their tint alone, and an unlit surface always carries a texture.
void RemoveUntexturedSurfaces(RenderScene& inoutScene)
{
    QVector<int32> retainedIndices;
    QVector<PreviewSurface> retained;
    for (const PreviewSurface& surface : inoutScene.Surfaces)
    {
        const bool isTextured = surface.Texture >= 0;
        retainedIndices.append(isTextured == true ? static_cast<int32>(retained.size()) : -1);
        if (isTextured == true)
        {
            retained.append(surface);
        }
    }
    for (PreviewObject& object : inoutScene.Objects)
    {
        if (object.HasGeneratedSurface() == true && object.Surface >= 0 && retainedIndices[object.Surface] < 0)
        {
            object.Tint = inoutScene.Surfaces[object.Surface].Tint;
        }
        object.Surface = object.Surface >= 0 ? retainedIndices[object.Surface] : -1;
    }
    // Plant surfaces are always textured.
    for (PreviewFoliagePart& part : inoutScene.FoliageParts)
    {
        part.Draw.Surface = retainedIndices[part.Draw.Surface];
    }
    inoutScene.Surfaces = foundation::Move(retained);
}

/// Cook a terrain's foliage at its World scale. A terrain without layers leaves an empty build.
[[nodiscard]] bool CookTerrainFoliage(const QJsonObject& recipe,
                                      const math::TransformTRS& localToParent,
                                      const math::Affine3& parentToWorld,
                                      const TerrainBuild& terrain,
                                      WorldFoliageBuild& inoutBuild,
                                      QString& outError)
{
    WorldFoliageSettings settings;
    if (ReadWorldFoliage(recipe, settings, outError) == false)
    {
        return false;
    }
    float32 scale = 1;
    if (settings.Layers.isEmpty() == false)
    {
        math::Affine3 terrainToWorld;
        if (math::TryToAffine3(localToParent, WORLD_TRANSFORM_TOLERANCE, terrainToWorld) != math::MathStatus::Success)
        {
            outError = QStringLiteral("Enter a finite terrain transform with nonzero scales.");
            return false;
        }
        terrainToWorld = math::Compose(parentToWorld, terrainToWorld);
        if (TryGetWorldFoliageScale(terrainToWorld, scale, outError) == false)
        {
            return false;
        }
    }
    return RefreshWorldFoliage(terrain, settings, scale, inoutBuild, outError);
}
/// Carry the authored snapshot's bindings, cameras, luminaires and medium into a composed scene, and fold the authored
/// identities into its own so that an authored edit is a new scene.
void AdoptAuthoredScene(const RenderScene& authored, RenderScene& inoutScene)
{
    inoutScene.TerrainMaterials = authored.TerrainMaterials;
    inoutScene.TerrainWaterLines = authored.TerrainWaterLines;
    inoutScene.Foliage = authored.Foliage;
    inoutScene.Humans = authored.Humans;
    // A composed packet names its parts by index; the snapshot still has their terrain and species.
    if (inoutScene.FoliageParts.size() == authored.FoliageParts.size())
    {
        for (qsizetype index = 0; index < authored.FoliageParts.size(); ++index)
        {
            inoutScene.FoliageParts[index].Draw.Id = authored.FoliageParts[index].Draw.Id;
            inoutScene.FoliageParts[index].Draw.Name = authored.FoliageParts[index].Draw.Name;
            inoutScene.FoliageParts[index].TerrainId = authored.FoliageParts[index].TerrainId;
        }
    }
    inoutScene.StaticColliderEntityIds = authored.StaticColliderEntityIds;
    inoutScene.RenderableBinding = authored.RenderableBinding;
    inoutScene.TransformBinding = authored.TransformBinding;
    inoutScene.BrowserGraphChoices = authored.BrowserGraphChoices;
    inoutScene.BrowserGraphProblem = authored.BrowserGraphProblem;
    // Disabled authored lights stay listed, and switchable, beside the imported ones.
    inoutScene.LightBinding = authored.LightBinding;
    inoutScene.LightFixtures = authored.LightFixtures;
    inoutScene.FixtureGlowLights = authored.FixtureGlowLights;
    inoutScene.LightNames = authored.LightNames;
    // Keep the cooked placement (including any fixture transform) and restore only the optical metadata.
    inoutScene.LightWavelengthsWorld = authored.LightWavelengthsWorld;
    for (uint32 i = 0; i < inoutScene.AuthoredLights.Count; ++i)
    {
        rr::DirectLight& light = inoutScene.AuthoredLights.Lights[i];
        light.WavelengthWorld = inoutScene.LightWavelengthsWorld.value(light.SourceId);
    }
    inoutScene.RasterUnshadowedLightIds = authored.RasterUnshadowedLightIds;
    inoutScene.AlwaysOnLightIds = authored.AlwaysOnLightIds;
    inoutScene.ProbeGrid = authored.ProbeGrid;
    inoutScene.GiProbeReceiverEntityIds = authored.GiProbeReceiverEntityIds;
    inoutScene.ProceduralWaterEntityIds = authored.ProceduralWaterEntityIds;
    ResolveGiProbeReceiverDraws(inoutScene);
    inoutScene.LuminaireBinding = authored.LuminaireBinding;
    inoutScene.Luminaires = authored.Luminaires;
    inoutScene.AnalyticSurfaceBinding = authored.AnalyticSurfaceBinding;
    // A composed packet decodes the authored surfaces without their entity names, which the snapshot still has.
    inoutScene.AnalyticSurfaces = authored.AnalyticSurfaces;
    inoutScene.Voxels = authored.Voxels;
    inoutScene.DistanceFields = authored.DistanceFields;
    inoutScene.Detector = authored.Detector;
    inoutScene.Medium = authored.Medium;
    inoutScene.GroomOrNull = authored.GroomOrNull;
    inoutScene.Rain = authored.Rain;
    inoutScene.Atmosphere = authored.Atmosphere;
    inoutScene.IsAtmosphereSunSwitchedOff = authored.IsAtmosphereSunSwitchedOff;
    inoutScene.IsAtmosphereMoonSwitchedOff = authored.IsAtmosphereMoonSwitchedOff;
    inoutScene.AtmosphereStatus = authored.AtmosphereStatus;
    inoutScene.EarthLights = authored.EarthLights;
    if (authored.Cameras.isEmpty() == false)
    {
        inoutScene.Cameras = authored.Cameras;
    }
    // Composed objects are rebuilt from the cooked packet, which carries no coverage; authored ones keep their IDs.
    for (PreviewObject& object : inoutScene.Objects)
    {
        for (const PreviewObject& source : authored.Objects)
        {
            if (source.Id == object.Id)
            {
                object.Coverage = source.Coverage;
                object.IsVoxelChunkMesh = source.IsVoxelChunkMesh;
                object.IsHumanPart = source.IsHumanPart;
                break;
            }
        }
    }
    inoutScene.AssetsIdentity =
        QCryptographicHash::hash(inoutScene.AssetsIdentity + authored.AssetsIdentity, QCryptographicHash::Sha256);
    inoutScene.Identity = QCryptographicHash::hash(inoutScene.Identity + authored.Identity, QCryptographicHash::Sha256);
}
uint64 ComputeSourceId(const QString& id)
{
    const QByteArray hash = QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256);
    uint64 value = 0;
    for (usize i = 0; i < sizeof(value); ++i)
    {
        value |= static_cast<uint64>(static_cast<uint8>(hash[static_cast<int32>(i)])) << (i * 8);
    }
    return value == 0 ? 1 : value;
}
/// Words of one LUSCN v6 vertex record: position, normal, texture coordinate and tangent.
constexpr usize VERTEX_RECORD_V6_WORDS = sizeof(format::VertexRecordV6) / sizeof(uint32);
static_assert(VERTEX_RECORD_V6_WORDS * sizeof(uint32) == sizeof(format::VertexRecordV6));

/// Little-endian encoder for one mesh's vertex and index words. A mesh is written with one stream call instead of
/// one QDataStream insertion per field, which dominated composing large imported Worlds.
class MeshWordEncoder final
{
public:
    /// Allocate room for exactly wordCount words. @return false when allocation fails.
    [[nodiscard]] bool TryReserve(usize wordCount)
    {
        // QDataStream::writeRawData takes an int length on older Qt releases; one mesh block must fit it.
        if (wordCount > static_cast<usize>(std::numeric_limits<int32>::max()) / sizeof(uint32))
        {
            return false;
        }
        const usize byteCount = wordCount * sizeof(uint32);
        mBlock = QByteArray(static_cast<qsizetype>(byteCount), Qt::Uninitialized);
        mWritten = 0;
        mHasOverflowed = false;
        return static_cast<usize>(mBlock.size()) == byteCount;
    }
    /// Encode one word; a word past the reservation is dropped and makes TryFlush fail.
    void Write(uint32 value) noexcept
    {
        if (mWritten + sizeof(uint32) > static_cast<usize>(mBlock.size()))
        {
            mHasOverflowed = true;
            return;
        }
        uint8* const destination = reinterpret_cast<uint8*>(mBlock.data()) + mWritten;
        static_cast<void>(foundation::TryWriteLittleEndian(value, {destination, sizeof(uint32)}));
        mWritten += sizeof(uint32);
    }
    /// Encode one IEEE binary32 word.
    void Write(float32 value) noexcept
    {
        Write(std::bit_cast<uint32>(value));
    }
    /// Encode one VertexRecordV6 in field order.
    void WriteVertex(const math::Vector3& position,
                     const math::Vector3& normal,
                     const math::Vector2& uv,
                     const math::Vector4& tangent) noexcept
    {
        for (const float32 value : {position.X,
                                    position.Y,
                                    position.Z,
                                    normal.X,
                                    normal.Y,
                                    normal.Z,
                                    uv.X,
                                    uv.Y,
                                    tangent.X,
                                    tangent.Y,
                                    tangent.Z,
                                    tangent.W})
        {
            Write(value);
        }
    }
    /// Append the encoded words; false unless every reserved word was written.
    [[nodiscard]] bool TryFlush(QDataStream& inoutStream)
    {
        if (mHasOverflowed == true || mWritten != static_cast<usize>(mBlock.size()))
        {
            return false;
        }
        // TryReserve bounded the block to the int32 range.
        const int32 byteCount = static_cast<int32>(mWritten);
        return inoutStream.writeRawData(mBlock.constData(), byteCount) == byteCount;
    }

private:
    QByteArray mBlock;
    usize mWritten = 0;
    bool mHasOverflowed = false;
};

// LUSCN v6 mesh: indexed VertexRecordV6s; consumers derive the per-triangle bake charts.
// Meshes without normals are expanded per corner so each triangle keeps its face normal.
// Tangents are copied when supplied (one per vertex); otherwise vertices carry none.
// The bake pass checks chart capacity when requested. Raster uses the indexed mesh directly.
bool WriteSceneMesh(QDataStream& inoutStream,
                    foundation::BorrowedView<const math::Vector3> positions,
                    foundation::BorrowedView<const math::Vector3> normals,
                    foundation::BorrowedView<const math::Vector2> texcoords,
                    foundation::BorrowedView<const math::Vector4> tangents,
                    foundation::BorrowedView<const uint32> indices,
                    usize& inoutVertexCount,
                    usize& inoutIndexCount,
                    QString& outError)
{
    const bool isExpanded = normals.IsEmpty() == true;
    const usize vertexCount = isExpanded == true ? indices.GetSize() : positions.GetSize();
    if (positions.IsValid() == false || normals.IsValid() == false || texcoords.IsValid() == false ||
        indices.IsValid() == false || positions.IsEmpty() == true || indices.IsEmpty() == true ||
        indices.GetSize() % format::TRIANGLE_CORNERS != 0 || texcoords.GetSize() != positions.GetSize() ||
        tangents.IsValid() == false || (tangents.IsEmpty() == false && tangents.GetSize() != positions.GetSize()) ||
        (isExpanded == false && normals.GetSize() != positions.GetSize()) ||
        vertexCount > format::ASSEMBLED_IMPORT_LIMITS.Vertices - inoutVertexCount ||
        indices.GetSize() > format::ASSEMBLED_IMPORT_LIMITS.TotalIndices - inoutIndexCount)
    {
        return Fail(outError, QStringLiteral("World geometry exceeds the scene vertex or index capacity."));
    }
    for (usize i = 0; i < indices.GetSize(); ++i)
    {
        if (indices[i] >= positions.GetSize())
        {
            return Fail(outError, QStringLiteral("Invalid World mesh index."));
        }
    }
    inoutVertexCount += vertexCount;
    inoutIndexCount += indices.GetSize();
    inoutStream << static_cast<uint32>(vertexCount) << static_cast<uint32>(indices.GetSize());
    MeshWordEncoder encoder;
    if (encoder.TryReserve(vertexCount * VERTEX_RECORD_V6_WORDS + indices.GetSize()) == false)
    {
        return Fail(outError, QStringLiteral("World geometry allocation failed."));
    }
    if (isExpanded == false)
    {
        for (usize vertex = 0; vertex < positions.GetSize(); ++vertex)
        {
            encoder.WriteVertex(positions[vertex],
                                normals[vertex],
                                texcoords[vertex],
                                tangents.IsEmpty() == true ? math::Vector4{} : tangents[vertex]);
        }
        for (usize i = 0; i < indices.GetSize(); ++i)
        {
            encoder.Write(indices[i]);
        }
        return encoder.TryFlush(inoutStream) == true ||
               Fail(outError, QStringLiteral("World geometry exceeds its cooked byte budget."));
    }
    for (usize triangle = 0; triangle < indices.GetSize() / 3; ++triangle)
    {
        const math::Vector3 cross =
            math::Cross(positions[indices[triangle * 3 + 1]] - positions[indices[triangle * 3]],
                        positions[indices[triangle * 3 + 2]] - positions[indices[triangle * 3]]);
        if (math::IsFinite(cross) == false)
        {
            return Fail(outError, QStringLiteral("Schema mesh triangle area is not representable."));
        }
        math::Vector3 faceNormal;
        if (math::TryNormalize(cross, faceNormal) != math::MathStatus::Success)
        {
            // A collapsed (zero-area) triangle covers no pixels and has no face
            // normal; any unit normal is inert. The static bake skips and reports it
            // instead of rejecting the World.
            faceNormal = {0, 0, 1};
        }
        for (uint32 corner = 0; corner < 3; ++corner)
        {
            const uint32 index = indices[triangle * 3 + corner];
            const math::Vector3 position = positions[index];
            const math::Vector2 uv = texcoords[index];
            // Expanded faces have no authored frame: absent tangents.
            encoder.WriteVertex(position, faceNormal, uv, math::Vector4{});
        }
    }
    for (usize i = 0; i < indices.GetSize(); ++i)
    {
        encoder.Write(static_cast<uint32>(i));
    }
    return encoder.TryFlush(inoutStream) == true ||
           Fail(outError, QStringLiteral("World geometry exceeds its cooked byte budget."));
}
bool Read(const QString& root,
          const QString& relative,
          QByteArray& outBytes,
          QString& outError,
          int64 maximumBytes = static_cast<int64>(MAX_PREVIEW_DOCUMENT_BYTES))
{
    const QString path = QDir(root).absoluteFilePath(relative);
    const QFileInfo info(path);
    if (relative.isEmpty() == true || QDir::isAbsolutePath(relative) == true ||
        relative.split(QLatin1Char('/')).contains(QStringLiteral("..")) == true ||
        relative.contains(QChar(0)) == true || info.isFile() == false || info.isSymLink() == true ||
        info.canonicalFilePath() != info.absoluteFilePath() || path.startsWith(root + QLatin1Char('/')) == false)
    {
        return Fail(outError, QStringLiteral("Asset must be a regular file inside the project: %1").arg(relative));
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false || file.size() <= 0 || file.size() > maximumBytes)
    {
        return Fail(outError,
                    QStringLiteral("Missing, empty or oversized preview file (%1 bytes maximum): %2")
                        .arg(maximumBytes)
                        .arg(relative));
    }
    outBytes = file.read(maximumBytes + 1);
    return (file.error() == QFileDevice::NoError && outBytes.size() == file.size() &&
            outBytes.size() <= maximumBytes) ||
           Fail(outError, QStringLiteral("Preview file changed or could not be read: %1").arg(relative));
}

} // namespace

bool ReadProjectAsset(const QString& projectRoot,
                      const QString& relative,
                      QByteArray& outBytes,
                      QString& outError,
                      int64 maximumBytes)
{
    return Read(QFileInfo(projectRoot).canonicalFilePath(), relative, outBytes, outError, maximumBytes);
}

namespace
{
/// Decode a bounded PNG as RGBA8.
/// @param outImage Written only on success.
bool DecodePng(QByteArray& inoutBytes, const QString& id, QImage& outImage, QString& outError)
{
    QBuffer buffer(&inoutBytes);
    (void)buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, QByteArrayLiteral("png"));
    const QSize size = reader.size();
    if (size.isValid() == false || size.width() > MAX_PREVIEW_TEXTURE_EXTENT ||
        size.height() > MAX_PREVIEW_TEXTURE_EXTENT)
    {
        return Fail(outError, QStringLiteral("%1: PNG preview must be 1–2048 pixels per axis.").arg(id));
    }
    const QImage image = reader.read().convertToFormat(QImage::Format_RGBA8888);
    if (image.isNull() || image.size() != size)
    {
        return Fail(outError, QStringLiteral("%1: PNG could not be decoded.").arg(id));
    }
    outImage = image;
    return true;
}

/// Decode the readable files a layered terrain binds. ComposeTerrainLayers reports an absent one with its material and
/// patches. The identity covers every file, so replacing or restoring one refreshes the World.
QList<PreviewTexture>
ReadTerrainLayerTextures(const QString& root, const TerrainLayerSet& layers, QByteArray& inoutIdentity)
{
    QList<PreviewTexture> textures;
    for (const QString& path : GetTerrainLayerTexturePaths(layers))
    {
        QByteArray bytes;
        QString error;
        QImage image;
        const bool isRead = Read(root, path, bytes, error, static_cast<int64>(MAX_PREVIEW_TEXTURE_FILE_BYTES));
        inoutIdentity += 'L' + path.toUtf8() + '\0' + QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        if (isRead == true && DecodePng(bytes, path, image, error) == true)
        {
            textures.append({path, image});
        }
    }
    return textures;
}

void ReadBrowserGraphChoices(const QJsonValue& value, const QString& root, RenderScene& inoutScene)
{
    if (value.isUndefined() == true)
    {
        return;
    }
    const QJsonArray choices = value.toArray();
    const QString repair = QStringLiteral("Set browserGraph in authoring/render.preview.json to the requested cooked "
                                          "configuration followed by its preferred raster fallbacks.");
    if (choices.isEmpty() == true)
    {
        inoutScene.BrowserGraphProblem = repair;
        return;
    }
    QVector<PreviewBrowserGraphChoice> parsed;
    QSet<QString> names;
    for (const QJsonValue choice : choices)
    {
        const QJsonObject entry = choice.toObject();
        const QString name = entry.value(QStringLiteral("name")).toString();
        const QString package = entry.value(QStringLiteral("package")).toString();
        if (entry.size() != 2 || name.trimmed().isEmpty() == true || name.contains(QChar(0)) == true ||
            names.contains(name) == true || QDir::isAbsolutePath(package) == true ||
            package.contains(QChar(0)) == true || QDir::cleanPath(package) != package ||
            package.startsWith(QStringLiteral("../")) == true || package.endsWith(QStringLiteral(".lurgrt")) == false)
        {
            inoutScene.BrowserGraphProblem =
                QStringLiteral("Each browser configuration needs a unique name and a project-relative .lurgrt file. ") +
                repair;
            return;
        }
        names.insert(name);
        parsed.append({name, QDir(root).filePath(package)});
    }
    inoutScene.BrowserGraphChoices = foundation::Move(parsed);
}
bool Decode(const QByteArray& bytes, parsing::JsonDocument& document, QString& error)
{
    parsing::ParseError diagnostic;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = MAX_PREVIEW_DOCUMENT_BYTES;
    limits.MaxArrayElements = 12288;
    limits.MaxObjectMembers = 64;
    limits.MaxValues = 65536;
    limits.MaxStringBytes = 1024;
    if (document.Read({bytes.constData(), static_cast<usize>(bytes.size())}, diagnostic, limits) !=
            parsing::ParseStatus::Ok ||
        document.Root().Object() == false)
    {
        return Fail(error, QStringLiteral("Invalid preview JSON, duplicate keys or document limits exceeded."));
    }
    return true;
}
// Only the Ludus-owned parser/conversion API reads text. Qt values are private
// presentation copies; no new Qt/std text-to-number parser is introduced.
bool CopyJson(parsing::JsonValue source, QJsonValue& output)
{
    if (source.Object())
    {
        QJsonObject object;
        for (usize i = 0; i < source.MemberCount(); ++i)
        {
            std::string_view key;
            parsing::JsonValue value;
            QJsonValue copy;
            if (source.MemberAt(i, key, value) == false || CopyJson(value, copy) == false)
            {
                return false;
            }
            object.insert(QString::fromUtf8(key.data(), static_cast<isize>(key.size())), copy);
        }
        output = object;
        return true;
    }
    if (source.Array())
    {
        QJsonArray array;
        for (usize i = 0; i < source.Count(); ++i)
        {
            QJsonValue copy;
            if (CopyJson(source.At(i), copy) == false)
            {
                return false;
            }
            array.append(copy);
        }
        output = array;
        return true;
    }
    if (source.Null())
    {
        output = QJsonValue(QJsonValue::Null);
        return true;
    }
    std::string_view string;
    bool boolean = false;
    float64 number = 0;
    if (source.String(string))
    {
        output = QString::fromUtf8(string.data(), static_cast<isize>(string.size()));
        return true;
    }
    if (source.Boolean(boolean))
    {
        output = boolean;
        return true;
    }
    if (source.Number(number) && math::IsFinite(number))
    {
        output = number;
        return true;
    }
    return false;
}
bool Object(const QByteArray& bytes, QJsonObject& output, QString& error)
{
    parsing::JsonDocument document;
    QJsonValue copy;
    if (Decode(bytes, document, error) == false || CopyJson(document.Root(), copy) == false)
    {
        return Fail(error, error.isEmpty() ? QStringLiteral("Preview values could not be copied.") : error);
    }
    output = copy.toObject();
    return true;
}
bool Fields(const QJsonObject& object, const QStringList& fields)
{
    for (auto it = object.begin(); it != object.end(); ++it)
    {
        if (fields.contains(it.key()) == false)
        {
            return false;
        }
    }
    return object.size() == fields.size();
}
bool Number(const QJsonValue& value, float32& output)
{
    if (value.isDouble() == false || math::IsFinite(value.toDouble()) == false ||
        value.toDouble() < -MAX_PREVIEW_COORDINATE || value.toDouble() > MAX_PREVIEW_COORDINATE)
    {
        return false;
    }
    output = static_cast<float32>(value.toDouble());
    return math::IsFinite(output);
}
bool Mesh(const QByteArray& bytes, PreviewMesh& mesh, QString& error)
{
    parsing::JsonDocument document;
    if (Decode(bytes, document, error) == false)
    {
        return false;
    }
    const auto object = document.Root();
    const auto positions = object.Get("positions"), uvs = object.Get("uvs"), indices = object.Get("indices");
    uint64 version = 0;
    // Optional: a mesh without normals is shaded with one normal per triangle.
    const parsing::JsonValue normals = object.Get("normals");
    const bool hasNormals = normals.Valid();
    const bool hasKnownFields = hasNormals == true
                                    ? object.Fields({"version", "positions", "uvs", "indices", "normals"})
                                    : object.Fields({"version", "positions", "uvs", "indices"});
    if (hasKnownFields == false || object.Get("version").Integer(version) == false || version != 1 ||
        positions.Array() == false || positions.Count() == 0 || positions.Count() > MAX_PREVIEW_MESH_POSITIONS ||
        uvs.Array() == false || uvs.Count() != positions.Count() || indices.Array() == false || indices.Count() == 0 ||
        indices.Count() > MAX_PREVIEW_MESH_INDICES || indices.Count() % TRIANGLE_INDEX_COUNT != 0)
    {
        return Fail(error, QStringLiteral("Mesh needs v1, 1–4096 XYZ positions, matching UVs and triangle indices."));
    }
    const auto number = [](parsing::JsonValue source, float32& output) {
        float64 value = 0;
        if (source.Number(value) == false || math::IsFinite(value) == false || value < -MAX_PREVIEW_COORDINATE ||
            value > MAX_PREVIEW_COORDINATE)
        {
            return false;
        }
        output = static_cast<float32>(value);
        return math::IsFinite(output);
    };
    for (usize i = 0; i < positions.Count(); ++i)
    {
        const auto xyz = positions.At(i), uv = uvs.At(i);
        math::Vector3 p;
        math::Vector2 t;
        if (xyz.Array() == false || xyz.Count() != POSITION_COMPONENT_COUNT || uv.Array() == false || uv.Count() != 2 ||
            number(xyz.At(0), p.X) == false || number(xyz.At(1), p.Y) == false || number(xyz.At(2), p.Z) == false ||
            number(uv.At(0), t.X) == false || number(uv.At(1), t.Y) == false)
        {
            return Fail(error, QStringLiteral("Mesh positions/UVs must be finite numbers within ±1,000,000."));
        }
        mesh.Positions.append(p);
        mesh.Uvs.append(t);
    }
    if (hasNormals == true && (normals.Array() == false || normals.Count() != positions.Count()))
    {
        return Fail(error,
                    QStringLiteral("Mesh normals must match the positions, one XYZ direction each. Remove normals to "
                                   "shade each triangle flat."));
    }
    for (usize i = 0; hasNormals == true && i < normals.Count(); ++i)
    {
        const parsing::JsonValue source = normals.At(i);
        math::Vector3 normalMesh;
        if (source.Array() == false || source.Count() != POSITION_COMPONENT_COUNT ||
            number(source.At(0), normalMesh.X) == false || number(source.At(1), normalMesh.Y) == false ||
            number(source.At(2), normalMesh.Z) == false ||
            math::TryNormalize(normalMesh, normalMesh) != math::MathStatus::Success)
        {
            return Fail(error,
                        QStringLiteral("Mesh normals[%1] must be three finite numbers that are not all zero.").arg(i));
        }
        mesh.Normals.append(normalMesh);
    }
    for (usize i = 0; i < indices.Count(); ++i)
    {
        uint64 index = 0;
        if (indices.At(i).Integer(index) == false || index >= positions.Count())
        {
            return Fail(
                error,
                QStringLiteral("Mesh indices must be nonnegative integer JSON tokens within the vertex array."));
        }
        mesh.Indices.append(static_cast<uint32>(index));
    }
    return true;
}
bool Binding(const WorldDocument& world,
             const QJsonObject& descriptor,
             const QString& role,
             const QStringList& names,
             const QStringList& types,
             QJsonObject& output,
             QString& error)
{
    const auto binding = descriptor.value(role).toObject();
    const auto component = world.Component(binding.value(QStringLiteral("component")).toString());
    const auto properties = binding.value(QStringLiteral("properties")).toObject();
    if (Fields(binding, {QStringLiteral("component"), QStringLiteral("properties")}) == false || component.isEmpty() ||
        Fields(properties, names) == false)
    {
        return Fail(error,
                    QStringLiteral("%1 binding must name a declared component and its semantic properties.").arg(role));
    }
    QSet<QString> used;
    for (int32 i = 0; i < names.size(); ++i)
    {
        const auto key = properties.value(names[i]).toString();
        bool found = false;
        for (const auto value : component.value(QStringLiteral("properties")).toArray())
        {
            const auto p = value.toObject();
            if (p.value(QStringLiteral("id")) == QJsonValue(key) &&
                p.value(QStringLiteral("type")) == QJsonValue(types[i]))
            {
                found = true;
            }
        }
        if (key.isEmpty() || used.contains(key) || found == false)
        {
            return Fail(
                error,
                QStringLiteral("%1.%2 must map to a unique property of type %3.").arg(role, names[i], types[i]));
        }
        used.insert(key);
    }
    output = binding;
    return true;
}
QJsonObject Values(const QJsonObject& entity, const QJsonObject& binding)
{
    const auto component = entity.value(QStringLiteral("components"))
                               .toObject()
                               .value(binding.value(QStringLiteral("component")).toString())
                               .toObject();
    QJsonObject values;
    const auto properties = binding.value(QStringLiteral("properties")).toObject();
    for (auto it = properties.begin(); it != properties.end(); ++it)
    {
        values.insert(it.key(), component.value(it.value().toString()));
    }
    return values;
}
bool Attached(const QJsonObject& entity, const QJsonObject& binding)
{
    return entity.value(QStringLiteral("components"))
        .toObject()
        .contains(binding.value(QStringLiteral("component")).toString());
}
bool Transform(const QJsonObject& values, math::TransformTRS& output, QString& error)
{
    math::TransformTRS candidate;
    float32 x = 0, y = 0, z = 0;
    math::Quaternion qx, qy, qz;
    const auto get = [&](const char* key, float32& v) { return Number(values.value(QString::fromLatin1(key)), v); };
    if (get("x", candidate.Translation.X) == false || get("y", candidate.Translation.Y) == false ||
        get("z", candidate.Translation.Z) == false || get("sx", candidate.Scale.X) == false ||
        get("sy", candidate.Scale.Y) == false || get("sz", candidate.Scale.Z) == false || candidate.Scale.X <= 0 ||
        candidate.Scale.Y <= 0 || candidate.Scale.Z <= 0 || get("rx", x) == false || get("ry", y) == false ||
        get("rz", z) == false ||
        math::TryFromAxisAngle({1, 0, 0}, x * 0.01745329252F, qx) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 1, 0}, y * 0.01745329252F, qy) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 0, 1}, z * 0.01745329252F, qz) != math::MathStatus::Success ||
        math::TryNormalize(qz * qy * qx, candidate.Rotation) != math::MathStatus::Success)
    {
        return Fail(error, QStringLiteral("Preview transform needs finite XYZ/degree rotations and positive scales."));
    }
    output = candidate;
    return true;
}

bool LoadVoxel(const QString& root,
               const QString& path,
               const math::TransformTRS& placement,
               const QString& id,
               const QString& name,
               bool shouldAttachSurfaces,
               RenderScene& inoutScene,
               QByteArray& inoutAssetsIdentity,
               QString& outError)
{
    if (static_cast<usize>(inoutScene.Voxels.size()) >= rr::MAX_VOXEL_INSTANCES)
    {
        return Fail(
            outError,
            QStringLiteral("Disable or remove grids to fit the %1 voxel instance limit.").arg(rr::MAX_VOXEL_INSTANCES));
    }
    QByteArray bytes;
    if (Read(root, path, bytes, outError, static_cast<int64>(content::voxel_format::MAX_ASSET_BYTES)) == false)
    {
        return false;
    }
    const BorrowedView<const uint8> byteView(reinterpret_cast<const uint8*>(bytes.constData()),
                                             static_cast<usize>(bytes.size()));
    SharedPtr<rr::VoxelAsset> asset;
    if (TryMakeShared<rr::VoxelAsset>(GetSystemAllocationDomain(), asset) != OwnershipStatus::Ok)
    {
        return Fail(outError, QStringLiteral("Free memory and reopen the voxel asset %1.").arg(path));
    }
    const content::voxel::VoxelResult result = asset->Load(byteView);
    if (result.IsSuccess() == false)
    {
        return Fail(
            outError,
            QStringLiteral("Cannot decode %1 (%2). Select a valid cooked LUVOX file or cook the source again.")
                .arg(path, QString::fromUtf8(result.Field.data(), static_cast<qsizetype>(result.Field.size()))));
    }
    content::voxel::VoxelGrid grid;
    content::voxel::VoxelChunkMeshCache cache;
    const content::voxel::VoxelResult decoded = content::voxel::TryDecodeVoxelAsset(byteView, grid);
    if (decoded.IsSuccess() == false || cache.TryBuild(grid).IsSuccess() == false)
    {
        return Fail(outError,
                    QStringLiteral("Cannot build chunk meshes for %1. Select a valid cooked LUVOX file.").arg(path));
    }
    PreviewVoxel voxel;
    voxel.Id = id;
    voxel.Asset = asset;
    voxel.AssetSha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    voxel.Instance.SourceId = ComputeRenderSceneSourceId(id);
    voxel.Instance.AssetOrNull = asset.Get();
    math::Matrix3 normal;
    if (math::TryToAffine3(placement, WORLD_TRANSFORM_TOLERANCE, voxel.Instance.ObjectToWorld) !=
            math::MathStatus::Success ||
        rr::TryGetVoxelNormalMatrix(voxel.Instance, normal) == false)
    {
        return Fail(outError, QStringLiteral("Use finite, nonzero scales for the Voxel Grid transform."));
    }
    if (AppendVoxelChunkMeshesToScene(id,
                                      name,
                                      grid,
                                      cache,
                                      voxel.Instance.ObjectToWorld,
                                      inoutScene,
                                      outError,
                                      shouldAttachSurfaces) == false)
    {
        return false;
    }
    inoutScene.Voxels.append(voxel);
    inoutAssetsIdentity += voxel.AssetSha256;
    return true;
}

/// Preview descriptor binding of an analytic sphere, plane, half-plane or planar mask.
const QString ANALYTIC_SURFACE = QStringLiteral("analyticSurface");
/// Preview descriptor names of a surface's constant metallic and perceptual roughness.
const QString METALLIC_PROPERTY = QStringLiteral("metallic");
const QString ROUGHNESS_PROPERTY = QStringLiteral("roughness");

/// Whether a component definition declares a property.
bool HasProperty(const QJsonObject& component, const QString& property)
{
    for (const QJsonValue value : component.value(QStringLiteral("properties")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == property)
        {
            return true;
        }
    }
    return false;
}
/// Drop the bundled descriptor's Metallic and Roughness when the World's schema predates them.
void RemoveUndeclaredSurfaceResponse(const WorldDocument& world, QJsonObject& inoutDescriptor)
{
    const QString role = QStringLiteral("renderable");
    QJsonObject binding = inoutDescriptor.value(role).toObject();
    const QJsonObject component = world.Component(binding.value(QStringLiteral("component")).toString());
    QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
    for (const QString& name : {METALLIC_PROPERTY, ROUGHNESS_PROPERTY})
    {
        if (HasProperty(component, properties.value(name).toString()) == false)
        {
            properties.remove(name);
        }
    }
    binding.insert(QStringLiteral("properties"), properties);
    inoutDescriptor.insert(role, binding);
}

/// Read a finite number from 0 to 1. outValue is unspecified on failure.
bool ReadUnitNumber(const QJsonValue& value, float32& outValue)
{
    return Number(value, outValue) == true && outValue >= 0 && outValue <= 1;
}
/// Read the constant Metallic and Roughness of a component. outSurface is unspecified on failure.
template <class Surface>
bool ReadSurfaceResponse(const QJsonObject& values, Surface& outSurface)
{
    // The renderer's admission range for perceptual roughness.
    constexpr float32 MINIMUM_ROUGHNESS = 0.045F;
    return ReadUnitNumber(values.value(METALLIC_PROPERTY), outSurface.Metallic) == true &&
           ReadUnitNumber(values.value(ROUGHNESS_PROPERTY), outSurface.Roughness) == true &&
           outSurface.Roughness >= MINIMUM_ROUGHNESS;
}
/// Read the constant base colour, Metallic and Roughness that a surface without a mesh carries in its component.
template <class Surface>
bool ReadConstantMaterial(const QJsonObject& values, Surface& outSurface)
{
    return ReadUnitNumber(values.value(QStringLiteral("r")), outSurface.BaseColor.X) == true &&
           ReadUnitNumber(values.value(QStringLiteral("g")), outSurface.BaseColor.Y) == true &&
           ReadUnitNumber(values.value(QStringLiteral("b")), outSurface.BaseColor.Z) == true &&
           ReadSurfaceResponse(values, outSurface) == true;
}
/// Read a distance field's shape, step budget, constant material and placement.
bool ReadDistanceField(const QJsonObject& values,
                       const math::TransformTRS& placement,
                       const QString& id,
                       PreviewField& outField,
                       QString& outError)
{
    PreviewField field;
    field.Id = id;
    rr::BoundedField& instance = field.Instance;
    instance.SourceId = ComputeRenderSceneSourceId(id);
    const int32 maximumSteps = values.value(QStringLiteral("maximumSteps")).toInt();
    if (maximumSteps < 1 || static_cast<uint32>(maximumSteps) > rr::MAX_BOUNDED_FIELD_STEPS)
    {
        return Fail(
            outError,
            QStringLiteral("set the Distance Field's Maximum steps from 1 to %1.").arg(rr::MAX_BOUNDED_FIELD_STEPS));
    }
    instance.MaximumSteps = static_cast<uint32>(maximumSteps);
    instance.IsBoundaryExcluded = values.value(QStringLiteral("excludeDiffraction")).toBool();
    if (ReadConstantMaterial(values, field) == false)
    {
        return Fail(outError,
                    QStringLiteral("set the Distance Field colour and Metallic from 0 to 1 and Roughness from 0.045 "
                                   "to 1."));
    }
    if (math::TryToAffine3(placement, WORLD_TRANSFORM_TOLERANCE, instance.FieldToWorld) != math::MathStatus::Success)
    {
        return Fail(outError, QStringLiteral("use finite, nonzero scales for the Distance Field Transform."));
    }
    if (Number(values.value(QStringLiteral("halfX")), instance.HalfExtent.X) == false ||
        Number(values.value(QStringLiteral("halfY")), instance.HalfExtent.Y) == false ||
        Number(values.value(QStringLiteral("halfZ")), instance.HalfExtent.Z) == false ||
        Number(values.value(QStringLiteral("radius")), instance.Radius) == false ||
        rr::IsBoundedFieldValid(instance) == false)
    {
        return Fail(outError,
                    QStringLiteral("give the Distance Field a half size or a Rounding above 0, and a Transform with "
                                   "nonzero scales."));
    }
    outField = foundation::Move(field);
    return true;
}
/// Read an analytic surface's shape, constant material and placement; its identity is the caller's.
bool ReadAnalyticSurface(const QJsonObject& values,
                         const QJsonValue& construction,
                         const WorldPlanarScreens& screens,
                         const math::TransformTRS& placement,
                         WorldScreenMasks& outMasks,
                         PreviewAnalyticSurface& outSurface,
                         QString& outError)
{
    PreviewAnalyticSurface surface;
    const QString shape = values.value(QStringLiteral("shape")).toString();
    if (shape == QStringLiteral("sphere"))
    {
        surface.Kind = rr::AnalyticSurfaceKind::Sphere;
    }
    else if (shape == QStringLiteral("plane"))
    {
        surface.Kind = rr::AnalyticSurfaceKind::Plane;
    }
    else if (shape == QStringLiteral("halfPlane"))
    {
        surface.Kind = rr::AnalyticSurfaceKind::HalfPlane;
    }
    else if (IsWorldPlanarMask(values) == true)
    {
        surface.Kind = rr::AnalyticSurfaceKind::PlanarMask;
        const bool isValid = construction.isUndefined() == true
                                 ? ReadWorldPlanarMask(values, surface.Mask, outError)
                                 : ReadWorldPlanarScreen(construction, screens, outMasks, outError);
        if (construction.isUndefined() == false && outMasks.isEmpty() == true)
        {
            surface.Kind = rr::AnalyticSurfaceKind::Plane;
        }
        if (isValid == false)
        {
            return false;
        }
    }
    else
    {
        return Fail(outError,
                    QStringLiteral("choose the Sphere, Plane, Half Plane or Planar Mask shape for the Analytic "
                                   "Surface."));
    }
    if (ReadConstantMaterial(values, surface) == false)
    {
        return Fail(outError,
                    QStringLiteral("set the Analytic Surface colour and Metallic from 0 to 1 and Roughness from 0.045 "
                                   "to 1."));
    }
    if (math::TryToAffine3(placement, WORLD_TRANSFORM_TOLERANCE, surface.ShapeToWorld) != math::MathStatus::Success)
    {
        return Fail(outError, QStringLiteral("invalid Analytic Surface Transform."));
    }
    if (construction.isObject() == true)
    {
        surface.ShapeToWorld = math::Compose(surface.ShapeToWorld, GetScreenToEntity(construction.toObject()));
    }
    outSurface = foundation::Move(surface);
    return true;
}

/// Serialized shape tag of an analytic surface.
uint32 EncodeAnalyticKind(rr::AnalyticSurfaceKind kind) noexcept
{
    switch (kind)
    {
        case rr::AnalyticSurfaceKind::Plane:
            return format::ANALYTIC_PLANE;
        case rr::AnalyticSurfaceKind::HalfPlane:
            return format::ANALYTIC_HALF_PLANE;
        case rr::AnalyticSurfaceKind::PlanarMask:
            return format::ANALYTIC_PLANAR_MASK;
        case rr::AnalyticSurfaceKind::Sphere:
            break;
    }
    return format::ANALYTIC_SPHERE;
}
template <class T>
int32 Find(const QVector<T>& values, const QString& id)
{
    for (int32 i = 0; i < values.size(); ++i)
    {
        if (values[i].Id == id)
        {
            return i;
        }
    }
    return -1;
}

struct AtmosphereLight final
{
    math::Vector3 DirectionWorld{};
    math::Vector3 Illuminance{};
    gameplay::world::EarthCelestialLighting Earth{};
    bool IsAutomatic = false;
    bool IsEnabled = false;
};

/// The light's values with the World's shared Earth date, time and location applied.
QJsonObject GetAtmosphereLightValues(const QJsonObject& entity, const WorldDocument& world)
{
    return MakeWorldLightValues(
        entity.value(QStringLiteral("components")).toObject().value(QStringLiteral("light")).toObject(),
        world.Draft());
}

bool TrySetEarthNightSky(const QJsonObject& light, rr::CelestialBackgroundDescription& inoutCelestial)
{
    gameplay::world::EarthNightSkySample sky;
    if (inoutCelestial.StarRadiance == 0 || TrySampleWorldEarthNightSky(light, sky) == false)
    {
        return false;
    }
    // Scene-linear nits for the procedural band, whose brightest point is 2.25 times this scale. That peak is set
    // near 8e-4 cd/m^2, about four times the 2e-4 cd/m^2 (21.8 mag/arcsec^2) truly dark sky in Wikipedia's
    // "Surface brightness" article (https://en.wikipedia.org/wiki/Surface_brightness), an estimate for the
    // brightest star clouds. Physical values let a metered night exposure show the band without saturating it.
    constexpr float32 MILKY_WAY_RADIANCE = 0.00036F;
    inoutCelestial.MilkyWayRadiance = MILKY_WAY_RADIANCE;
    inoutCelestial.GalacticNorthWorld = sky.GalacticNorthWorld;
    inoutCelestial.GalacticCenterWorld = sky.GalacticCenterWorld;
    static_assert(gameplay::world::EARTH_VISIBLE_PLANET_COUNT <= rr::ATMOSPHERE_PLANET_CAPACITY);
    for (usize i = 0; i < sky.Planets.GetSize(); ++i)
    {
        const gameplay::world::EarthPlanetSample& planet = sky.Planets[i];
        inoutCelestial.Planets[i] = { .DirectionWorld = planet.DirectionWorld, .Illuminance = planet.Illuminance };
    }
    return true;
}

bool ReadAtmosphereLight(const QJsonObject& entity,
                         const WorldDocument& world,
                         const QJsonObject& transformBinding,
                         AtmosphereLight& outLight,
                         QString& outError)
{
    if (IsWorldAtmosphereLight(entity) == false)
    {
        outError = QStringLiteral("Select an existing directional light.");
        return false;
    }
    math::TransformTRS transform;
    if (Transform(Values(entity, transformBinding), transform, outError) == false)
    {
        return false;
    }
    const QJsonObject light = GetAtmosphereLightValues(entity, world);
    bool isAboveHorizon = true;
    gameplay::world::EarthCelestialLighting earth;
    if (TryResolveWorldCelestialRotation(light, transform.Rotation, isAboveHorizon, earth) == false)
    {
        outError = QStringLiteral("Repair the selected light's celestial driver fields in Properties.");
        return false;
    }
    // Evaluate planet occlusion along the view ray. The observer flag belongs to direct scene lighting.
    const bool isEnabled = light.value(QStringLiteral("enabled")).toBool();
    const float32 intensity =
        isEnabled == true ? static_cast<float32>(light.value(QStringLiteral("intensity")).toDouble()) : 0;
    outLight =
    {
        .DirectionWorld = math::Rotate(transform.Rotation, {0, 0, 1}),
        .Illuminance = {intensity * static_cast<float32>(light.value(QStringLiteral("r")).toDouble()),
                        intensity * static_cast<float32>(light.value(QStringLiteral("g")).toDouble()),
                        intensity * static_cast<float32>(light.value(QStringLiteral("b")).toDouble())},
        .Earth = earth,
        .IsAutomatic =
            earth.AngularRadiusRadians > 0 && light.value(WORLD_CELESTIAL_MANUAL_PHOTOMETRY).toBool() == false,
        .IsEnabled = isEnabled,
    };
    return true;
}

bool TryApplyCelestialDirection(const QJsonObject& properties,
                                math::Quaternion rotation,
                                rr::DirectLight& inoutLight,
                                gameplay::world::EarthCelestialLighting& outEarth)
{
    bool isAboveHorizon = true;
    if (TryResolveWorldCelestialRotation(properties, rotation, isAboveHorizon, outEarth) == false)
    {
        return false;
    }
    inoutLight.AngularRadiusRadians =
        math::Min(outEarth.AngularRadiusRadians, rr::MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS);
    if (outEarth.AngularRadiusRadians > 0 && properties.value(WORLD_CELESTIAL_MANUAL_PHOTOMETRY).toBool() == false)
    {
        const math::Vector3 illuminance = outEarth.GroundIlluminance;
        inoutLight.Intensity = math::Max(illuminance.X, math::Max(illuminance.Y, illuminance.Z));
        inoutLight.Color = inoutLight.Intensity > 0 ? illuminance / inoutLight.Intensity : math::Vector3{1, 1, 1};
    }
    inoutLight.Direction = math::Rotate(rotation, {0, 0, -1});
    if (isAboveHorizon == false)
    {
        inoutLight.Intensity = 0;
    }
    return true;
}

void SetAtmosphereMoon(const AtmosphereLight& moon, rr::CelestialBackgroundDescription& inoutCelestial)
{
    inoutCelestial.DirectionToMoonWorld = moon.DirectionWorld;
    if (moon.IsEnabled == false)
    {
        return;
    }
    if (moon.IsAutomatic == true && moon.Earth.DirectionToSunAtMoonWorld != math::Vector3{})
    {
        inoutCelestial.LunarAngularRadiusRadians = moon.Earth.AngularRadiusRadians;
        inoutCelestial.LunarPeakRadiance = moon.Earth.LunarPeakRadiance;
        inoutCelestial.DirectionToSunAtMoonWorld = moon.Earth.DirectionToSunAtMoonWorld;
    }
    else if (math::LengthSquared(moon.Illuminance) > 0)
    {
        constexpr float32 LAMBERTIAN_FULL_PHASE_SCALE = 1.5F; // The mean cosine over the projected disk is two thirds.
        const float32 radius = moon.Earth.AngularRadiusRadians > 0
                                   ? moon.Earth.AngularRadiusRadians
                                   : rr::CelestialBackgroundDescription::DEFAULT_LUNAR_RADIUS_RADIANS;
        const float32 sine = math::Sin(radius);
        inoutCelestial.LunarAngularRadiusRadians = radius;
        inoutCelestial.LunarPeakRadiance =
            moon.Illuminance * (LAMBERTIAN_FULL_PHASE_SCALE / (math::kPiF * sine * sine));
        inoutCelestial.DirectionToSunAtMoonWorld = moon.Earth.DirectionToSunAtMoonWorld;
    }
}

/// Read the Atmosphere component's cloud layer fields. A World saved before they existed keeps the schema defaults,
/// with the layer off. The layer's frame follows the Atmosphere entity's rotation.
void ExtractWorldCloudLayer(const QJsonObject& properties,
                            const math::TransformTRS& placement,
                            rr::CloudLayerDescription& outClouds)
{
    using Clouds = rr::CloudLayerDescription;
    const auto read = [&properties](const char* key, float32 fallback) {
        return static_cast<float32>(properties.value(QLatin1StringView(key)).toDouble(static_cast<float64>(fallback)));
    };
    outClouds =
    {
        .IsEnabled = properties.value(QStringLiteral("clouds")).toBool(false),
        .BaseHeightMetres = read("cloudBase", Clouds::DEFAULT_BASE_HEIGHT_METRES),
        .ThicknessMetres = read("cloudThickness", Clouds::DEFAULT_THICKNESS_METRES),
        .SizeXMetres = read("cloudSizeX", Clouds::DEFAULT_SIZE_METRES),
        .SizeZMetres = read("cloudSizeZ", Clouds::DEFAULT_SIZE_METRES),
        .EdgeFadeMetres = read("cloudEdgeFade", Clouds::DEFAULT_EDGE_FADE_METRES),
        .Density = read("cloudDensity", 1),
        .ExtinctionPerMetre = read("cloudExtinction", Clouds::DEFAULT_EXTINCTION_PER_METRE),
        .SingleScatteringAlbedo = read("cloudAlbedo", Clouds::DEFAULT_SINGLE_SCATTERING_ALBEDO),
        .PhaseAsymmetry = read("cloudForwardScattering", Clouds::DEFAULT_PHASE_ASYMMETRY),
        .AxisXWorld = math::Rotate(placement.Rotation, {1, 0, 0}),
    };
}

/// Footprint and edge fade, in metres, of the cloud layer a World climate drives. It is centred on the Atmosphere
/// anchor and is as wide as the renderer admits for a curved weather layer, so the deck reaches the true horizon from
/// anywhere in a playable World.
constexpr float32 CLIMATE_CLOUD_SIZE_METRES = rr::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
constexpr float32 CLIMATE_CLOUD_EDGE_FADE_METRES = 30000;

/// With a World climate, its weather drives the Atmosphere's cloud layer in place of the Atmosphere's manual cloud
/// fields. The shared sampling path resolves regional controls and the reference deck at Play's first tick
/// (WORLD_WEATHER_START). The climate's temperature and humidity describe the air at the World
/// origin, so the deck's base is the lifting condensation level above the origin's height over the Atmosphere anchor.
/// Cloud displacement and the exposed film come from one replay of the saved World clock.
void ApplyWorldClimateClouds(const gameplay::weather::WeatherSimulation& simulation,
                             const math::TransformTRS& placement,
                             rr::AtmosphereDescription& inoutAtmosphere)
{
    first_person::PlayableClouds deck;
    if (simulation.IsMounted() == false || first_person::TrySamplePlayableClouds(simulation, deck) == false)
    {
        return;
    }
    using Clouds = rr::CloudLayerDescription;
    rr::AtmosphereDescription candidate = inoutAtmosphere;
    candidate.Clouds =
    {
        .IsEnabled = true,
        .SizeXMetres = CLIMATE_CLOUD_SIZE_METRES,
        .SizeZMetres = CLIMATE_CLOUD_SIZE_METRES,
        .EdgeFadeMetres = CLIMATE_CLOUD_EDGE_FADE_METRES,
        .SingleScatteringAlbedo = Clouds::DEFAULT_SINGLE_SCATTERING_ALBEDO,
        .PhaseAsymmetry = Clouds::DEFAULT_PHASE_ASYMMETRY,
        .AxisXWorld = math::Rotate(placement.Rotation, {1, 0, 0}),
        .TestField = {},
        .Weather =
        {
            .IsEnabled = true,
            .FeatureSizeMetres = rr::CloudLayerWeather::DEFAULT_FEATURE_SIZE_METRES,
        },
    };
    if (first_person::TryApplyPlayableClouds(deck, simulation.GetCloudDisplacementWorld(), candidate) == true)
    {
        inoutAtmosphere.Clouds = candidate.Clouds;
        inoutAtmosphere.Fog = candidate.Fog;
    }
}

bool TryExtractWorldFog(const WorldDocument& world,
                        const QJsonObject& transformBinding,
                        const rr::LightSelection& lights,
                        const QJsonObject& properties,
                        rr::FogDescription& outFog,
                        QString& outError)
{
    rr::FogDescription fog;
    fog.ShouldUseClimate = properties.value(QStringLiteral("climateFog")).toBool();
    fog.HeightExtinctionPerMetre = static_cast<float32>(properties.value(QStringLiteral("heightFog")).toDouble());
    fog.ScaleHeightMetres =
        static_cast<float32>(properties.value(QStringLiteral("fogScaleHeight"))
                                 .toDouble(static_cast<float64>(rr::FogDescription::DEFAULT_SCALE_HEIGHT_METRES)));
    fog.LocalExtinctionPerMetre = static_cast<float32>(properties.value(QStringLiteral("localFog")).toDouble());
    fog.Albedo = static_cast<float32>(properties.value(QStringLiteral("fogAlbedo")).toDouble(1));
    const auto readBox = [&](const QString& key, rr::FogBox& outBox) {
        const QString id = properties.value(key).toString();
        if (id.isEmpty() == true)
        {
            return true;
        }
        math::TransformTRS placement;
        QString error;
        if (Transform(Values(world.Entity(id), transformBinding), placement, error) == false)
        {
            return Fail(
                outError,
                QStringLiteral("Select an entity with a valid Transform for Atmosphere %1. %2").arg(key, error));
        }
        outBox = {placement.Translation, placement.Scale * 0.5F};
        return true;
    };
    if (readBox(QStringLiteral("fogVolume"), fog.Volume) == false ||
        readBox(QStringLiteral("fogShelter"), fog.Shelter) == false ||
        readBox(QStringLiteral("fogBlocker"), fog.Blocker) == false ||
        readBox(QStringLiteral("fogSecondBlocker"), fog.SecondBlocker) == false)
    {
        return false;
    }
    if (fog.LocalExtinctionPerMetre > 0 && fog.Volume.HalfSizeWorld.X == 0)
    {
        return Fail(outError, QStringLiteral("Choose a Fog volume on the Atmosphere or set Local extinction to zero."));
    }
    const QString lightId = properties.value(QStringLiteral("fogLight")).toString();
    if (lightId.isEmpty() == false)
    {
        const uint64 sourceId = ComputeSourceId(lightId);
        for (usize index = 0; index < lights.Count; ++index)
        {
            const rr::DirectLight& light = lights.Lights[index];
            if (light.SourceId == sourceId && light.Kind == rr::LightKind::Point)
            {
                fog.LightPositionWorld = light.Position;
                fog.LightIntensity = light.Color * (light.Intensity * light.RasterIntensityMultiplier);
                fog.LightRangeMetres = light.Range;
                break;
            }
        }
        if (fog.LightRangeMetres == 0)
        {
            // Disabled lights and lights on hidden fixtures are absent from AuthoredLights.
            // Keep their fog and dry interval, with no point source until the light returns.
            const QJsonObject light = GetAtmosphereLightValues(world.Entity(lightId), world);
            const bool isHidden =
                GetHiddenSceneEntityKeys(world.Draft()).contains(light.value(WORLD_LIGHT_FIXTURE_MESH).toString());
            if (light.value(QStringLiteral("kind")).toString() != QStringLiteral("point") ||
                (light.value(QStringLiteral("enabled")).toBool() == true && isHidden == false))
            {
                return Fail(outError,
                            QStringLiteral("Choose a point light for Atmosphere Fog light or clear the reference."));
            }
        }
    }
    outFog = fog;
    return true;
}

void ExtractWorldAtmosphere(const WorldDocument& world,
                            const QJsonObject& transformBinding,
                            const gameplay::weather::WeatherSimulation& simulation,
                            RenderScene& inoutScene)
{
    if (world.HasBuiltInSchema() == false)
    {
        return;
    }
    const QJsonArray atmospheres = FindWorldAtmosphereEntities(world.Draft());
    if (atmospheres.isEmpty() == true)
    {
        return;
    }
    if (atmospheres.size() > 1)
    {
        QStringList names;
        for (const QJsonValue value : atmospheres)
        {
            const QJsonObject entity = value.toObject();
            names.append(QStringLiteral("%1 (%2)").arg(entity.value(QStringLiteral("name")).toString(),
                                                       world.GetEntityLabel(entity)));
        }
        inoutScene.AtmosphereStatus =
            QStringLiteral("Keep one Atmosphere and remove the others: %1.").arg(names.join(QStringLiteral(", ")));
        return;
    }
    const QJsonObject entity = atmospheres.first().toObject();
    const QJsonObject properties =
        entity.value(QStringLiteral("components")).toObject().value(GetWorldAtmosphereComponentId()).toObject();
    const QString sunId = properties.value(QStringLiteral("sun")).toString();
    math::TransformTRS placement;
    QString error;
    if (Transform(Values(entity, transformBinding), placement, error) == false)
    {
        inoutScene.AtmosphereStatus = QStringLiteral("Repair the Atmosphere Transform in Properties. %1").arg(error);
        return;
    }
    AtmosphereLight sun;
    const QJsonObject sunEntity = world.Entity(sunId);
    if (ReadAtmosphereLight(sunEntity, world, transformBinding, sun, error) == false)
    {
        inoutScene.AtmosphereStatus = QStringLiteral("Check Atmosphere → Sun. %1").arg(error);
        return;
    }
    const uint64 sunSourceId = ComputeSourceId(sunId);
    inoutScene.Atmosphere =
    {
        .IsEnabled = true,
        .SurfaceAnchorWorld = placement.Translation,
        .SurfaceUpWorld = math::Rotate(placement.Rotation, {0, 1, 0}),
        .DirectionToSunWorld = sun.DirectionWorld,
        .SolarIlluminance = sun.IsAutomatic == true
                                ? (sun.IsEnabled == true ? sun.Earth.BoundaryIlluminance : math::Vector3{})
                                : sun.Illuminance,
        .SolarAngularRadiusRadians = sun.Earth.AngularRadiusRadians > 0
                                         ? sun.Earth.AngularRadiusRadians
                                         : math::DegreesToRadians(static_cast<float32>(
                                               properties.value(QStringLiteral("solarRadius")).toDouble())),
        .SunSourceId = sunSourceId,
        .ShouldLightScene = true,
    };
    ExtractWorldCloudLayer(properties, placement, inoutScene.Atmosphere.Clouds);
    if (TryExtractWorldFog(world,
                           transformBinding,
                           inoutScene.AuthoredLights,
                           properties,
                           inoutScene.Atmosphere.Fog,
                           error) == false)
    {
        inoutScene.AtmosphereStatus = error;
    }
    ApplyWorldClimateClouds(simulation, placement, inoutScene.Atmosphere);
    inoutScene.Atmosphere.Aurora =
    {
        .IsEnabled = properties.value(QStringLiteral("aurora")).toBool(false),
        .EmissionPerMetre = static_cast<float32>(
            properties.value(QStringLiteral("auroraEmission"))
                .toDouble(static_cast<float64>(rr::AuroraLayerDescription::DEFAULT_EMISSION_PER_METRE))),
        .TimeSeconds = static_cast<float32>(properties.value(QStringLiteral("auroraTime")).toDouble()),
        .AxisXWorld = math::Rotate(placement.Rotation, {1, 0, 0}),
    };
    rr::CelestialBackgroundDescription& celestial = inoutScene.Atmosphere.Celestial;
    celestial.IsEnabled = true;
    celestial.StarRadiance = properties.value(QStringLiteral("stars")).toBool(true) == true ? 1.0F : 0.0F;
    const bool hasEarthSky = TrySetEarthNightSky(GetAtmosphereLightValues(sunEntity, world), celestial);
    const QString moonId = properties.value(QStringLiteral("moon")).toString();
    if (moonId.isEmpty() == true)
    {
        return;
    }
    if (moonId == sunId)
    {
        inoutScene.AtmosphereStatus = QStringLiteral("Select a different directional light in Atmosphere → Moon.");
        return;
    }
    AtmosphereLight moon;
    const QJsonObject moonEntity = world.Entity(moonId);
    if (ReadAtmosphereLight(moonEntity, world, transformBinding, moon, error) == false)
    {
        inoutScene.AtmosphereStatus = QStringLiteral("Check Atmosphere → Moon. %1").arg(error);
        return;
    }
    if (hasEarthSky == false)
    {
        static_cast<void>(TrySetEarthNightSky(GetAtmosphereLightValues(moonEntity, world), celestial));
    }
    SetAtmosphereMoon(moon, celestial);
    if (moon.IsEnabled == true)
    {
        // Like the Sun, the Moon's light reaches surfaces from above the air, through it and the cloud layer.
        inoutScene.Atmosphere.MoonSourceId = ComputeSourceId(moonId);
        inoutScene.Atmosphere.LunarIlluminance =
            moon.IsAutomatic == true ? moon.Earth.BoundaryIlluminance : moon.Illuminance;
    }
}
} // namespace
RenderSceneSource RenderScene::GetSource(const QString& root, const WorldDocument& world)
{
    if (world.Loaded() == false)
    {
        return RenderSceneSource::None;
    }
    if (HasWorldDemoSchema(world) == true)
    {
        return RenderSceneSource::WorldDemo;
    }
    const bool hasBindings =
        root.isEmpty() == false &&
        QFileInfo(QDir(root).filePath(QStringLiteral("authoring/render.preview.json"))).isFile() == true;
    return hasBindings == true || IsBuiltInWorld(world) == true ? RenderSceneSource::ProjectBindings
                                                                : RenderSceneSource::None;
}
bool RenderScene::Load(const QString& root,
                       const WorldDocument& world,
                       RenderScene& outScene,
                       QString& outError,
                       bool shouldComposeLighting,
                       const TerrainMaterialCache& previousMaterials,
                       const WorldFoliageCache& previousFoliage,
                       const WorldHumanCache& previousHumans)
{
    outError.clear();
    if (GetSource(root, world) == RenderSceneSource::WorldDemo)
    {
        // The game's own extraction, so the World viewport draws exactly what the player draws.
        const WorldDemoSupport* supportOrNull = GetWorldDemoSupportOrNull();
        if (supportOrNull == nullptr)
        {
            outError = DescribeWorldDemoUnavailable();
            return false;
        }
        return supportOrNull->LoadScene(world, outScene, outError);
    }
    const auto canonical = QFileInfo(root).canonicalFilePath();
    QByteArray bytes;
    QJsonObject descriptor;
    const QFileInfo descriptorFile(QDir(root).filePath(QStringLiteral("authoring/render.preview.json")));
    const bool isBuiltIn =
        IsBuiltInWorld(world) == true && descriptorFile.exists() == false && descriptorFile.isSymLink() == false;
    const bool isDescriptorRead =
        isBuiltIn == true ? ReadBuiltInWorldAsset(QStringLiteral("render.preview.json"), bytes, outError)
                          : Read(canonical, QStringLiteral("authoring/render.preview.json"), bytes, outError);
    if (world.Loaded() == false || canonical.isEmpty() || isDescriptorRead == false ||
        Object(bytes, descriptor, outError) == false)
    {
        return Fail(outError,
                    outError.isEmpty() ? QStringLiteral("Open a world in a project with authoring/render.preview.json.")
                                       : outError);
    }
    if (isBuiltIn == true && world.HasBuiltInSchema() == false)
    {
        // A project may keep an older copy of the default schema, which has no analytic surfaces to bind.
        descriptor.remove(ANALYTIC_SURFACE);
        RemoveUndeclaredSurfaceResponse(world, descriptor);
    }
    QJsonObject requiredDescriptor = descriptor;
    requiredDescriptor.remove(QStringLiteral("light"));
    requiredDescriptor.remove(QStringLiteral("luminaire"));
    requiredDescriptor.remove(ANALYTIC_SURFACE);
    requiredDescriptor.remove(QStringLiteral("browserGraph"));
    if (Fields(requiredDescriptor,
               {QStringLiteral("version"),
                QStringLiteral("schema"),
                QStringLiteral("transform"),
                QStringLiteral("renderable"),
                QStringLiteral("camera"),
                QStringLiteral("meshes"),
                QStringLiteral("textures")}) == false ||
        descriptor.value(QStringLiteral("version")) != QJsonValue(1) ||
        descriptor.value(QStringLiteral("schema")) != world.Schema().value(QStringLiteral("id")) ||
        descriptor.value(QStringLiteral("meshes")).isArray() == false ||
        descriptor.value(QStringLiteral("textures")).isArray() == false)
    {
        return Fail(outError,
                    QStringLiteral("Preview descriptor must use v1, this world schema and explicit bindings/assets."));
    }
    QJsonObject transform;
    QJsonObject renderable;
    QJsonObject cameraBinding;
    QJsonObject lightBinding;
    const QString number = QStringLiteral("number");
    QStringList renderableNames{QStringLiteral("mesh"),
                                QStringLiteral("texture"),
                                QStringLiteral("visible"),
                                QStringLiteral("r"),
                                QStringLiteral("g"),
                                QStringLiteral("b")};
    QStringList renderableTypes{QStringLiteral("asset"),
                                QStringLiteral("asset"),
                                QStringLiteral("boolean"),
                                number,
                                number,
                                number};
    // A project schema opts in to renderable coverage with a coverage-type property the descriptor maps.
    const QJsonObject renderableProperties =
        descriptor.value(QStringLiteral("renderable")).toObject().value(QStringLiteral("properties")).toObject();
    if (renderableProperties.contains(GetWorldCoverageKey()) == true)
    {
        renderableNames.append(GetWorldCoverageKey());
        renderableTypes.append(GetWorldCoveragePropertyType());
    }
    // Metallic and Roughness are optional, so a descriptor written before them still binds.
    for (const QString& name : {METALLIC_PROPERTY, ROUGHNESS_PROPERTY})
    {
        if (renderableProperties.contains(name) == true)
        {
            renderableNames.append(name);
            renderableTypes.append(number);
        }
    }
    if (Binding(world,
                descriptor,
                QStringLiteral("transform"),
                {QStringLiteral("x"),
                 QStringLiteral("y"),
                 QStringLiteral("z"),
                 QStringLiteral("rx"),
                 QStringLiteral("ry"),
                 QStringLiteral("rz"),
                 QStringLiteral("sx"),
                 QStringLiteral("sy"),
                 QStringLiteral("sz")},
                {number, number, number, number, number, number, number, number, number},
                transform,
                outError) == false ||
        Binding(world,
                descriptor,
                QStringLiteral("renderable"),
                renderableNames,
                renderableTypes,
                renderable,
                outError) == false ||
        (descriptor.value(QStringLiteral("camera")).isNull() == false &&
         Binding(world,
                 descriptor,
                 QStringLiteral("camera"),
                 {QStringLiteral("projection"),
                  QStringLiteral("fov"),
                  QStringLiteral("span"),
                  QStringLiteral("near"),
                  QStringLiteral("far"),
                  QStringLiteral("follow")},
                 {QStringLiteral("enum"), number, number, number, number, QStringLiteral("entity")},
                 cameraBinding,
                 outError) == false))
    {
        return false;
    }
    if (descriptor.contains(QStringLiteral("light")) == true &&
        descriptor.value(QStringLiteral("light")).isNull() == false &&
        Binding(
            world,
            descriptor,
            QStringLiteral("light"),
            {QStringLiteral("kind"),
             QStringLiteral("enabled"),
             QStringLiteral("r"),
             QStringLiteral("g"),
             QStringLiteral("b"),
             QStringLiteral("intensity"),
             QStringLiteral("range"),
             QStringLiteral("innerAngle"),
             QStringLiteral("outerAngle")},
            {QStringLiteral("enum"), QStringLiteral("boolean"), number, number, number, number, number, number, number},
            lightBinding,
            outError) == false)
    {
        return false;
    }
    QJsonObject luminaireBinding;
    if (descriptor.contains(QStringLiteral("luminaire")) == true &&
        descriptor.value(QStringLiteral("luminaire")).isNull() == false &&
        Binding(world,
                descriptor,
                QStringLiteral("luminaire"),
                {QStringLiteral("enabled"),
                 QStringLiteral("halfExtent"),
                 QStringLiteral("radianceScale"),
                 QStringLiteral("beamWidth"),
                 QStringLiteral("beamSteering"),
                 QStringLiteral("beamSpread"),
                 QStringLiteral("beamTwist")},
                {QStringLiteral("boolean"), number, number, number, number, number, number},
                luminaireBinding,
                outError) == false)
    {
        return false;
    }
    // A project descriptor written before planar masks maps no openings; only a World with a mask then needs them.
    QStringList analyticNames{QStringLiteral("shape"),
                              QStringLiteral("enabled"),
                              QStringLiteral("r"),
                              QStringLiteral("g"),
                              QStringLiteral("b"),
                              QStringLiteral("metallic"),
                              QStringLiteral("roughness")};
    QStringList
        analyticTypes{QStringLiteral("enum"), QStringLiteral("boolean"), number, number, number, number, number};
    const QJsonObject analyticProperties =
        descriptor.value(ANALYTIC_SURFACE).toObject().value(QStringLiteral("properties")).toObject();
    const bool hasMaskBinding = analyticProperties.contains(QStringLiteral("maskOpenings"));
    if (hasMaskBinding == true)
    {
        analyticNames.append(GetWorldPlanarMaskProperties());
        analyticTypes.append({QStringLiteral("integer"),
                              number,
                              number,
                              number,
                              number,
                              QStringLiteral("boolean"),
                              QStringLiteral("boolean")});
    }
    QJsonObject analyticBinding;
    if (descriptor.contains(ANALYTIC_SURFACE) == true && descriptor.value(ANALYTIC_SURFACE).isNull() == false &&
        Binding(world, descriptor, ANALYTIC_SURFACE, analyticNames, analyticTypes, analyticBinding, outError) == false)
    {
        return false;
    }
    RenderScene candidate;
    ReadBrowserGraphChoices(descriptor.value(QStringLiteral("browserGraph")), canonical, candidate);
    candidate.RenderableBinding = renderable;
    candidate.TransformBinding = transform;
    candidate.LightBinding = lightBinding;
    candidate.LuminaireBinding = luminaireBinding;
    candidate.AnalyticSurfaceBinding = analyticBinding;
    candidate.StaticColliderEntityIds = GetWorldStaticColliderEntityIds(world);
    StaticArray<rr::PanelLuminaire, rr::MAX_PANEL_LUMINAIRES> luminaires{};
    usize luminaireCount = 0;
    // Light switches are not authored content: ApplyLightSwitches folds them into the presented identity,
    // so a World presents the same identity whether its switches were published directly or assembled.
    QJsonObject identityWorld = world.Draft();
    identityWorld.remove(QStringLiteral("disabled_lights"));
    QByteArray identity = QJsonDocument(identityWorld).toJson(QJsonDocument::Compact) + '\n' + bytes;
    QByteArray assetsIdentity;
    const auto meshes = descriptor.value(QStringLiteral("meshes")).toArray();
    const auto textures = descriptor.value(QStringLiteral("textures")).toArray();
    if (meshes.isEmpty() || meshes.size() > 6 || textures.size() > 8)
    {
        return Fail(outError, QStringLiteral("Preview supports 1–6 meshes and 0–8 PNG textures."));
    }
    for (const bool texture : {false, true})
    {
        QSet<QString> seen;
        for (const auto value : texture ? textures : meshes)
        {
            const auto entry = value.toObject();
            const auto id = entry.value(QStringLiteral("id")).toString();
            bool declared = false;
            for (const auto asset : world.Schema().value(QStringLiteral("assets")).toArray())
            {
                const auto a = asset.toObject();
                declared = declared || (a.value(QStringLiteral("id")) == QJsonValue(id) &&
                                        a.value(QStringLiteral("kind")) ==
                                            QJsonValue(texture ? QStringLiteral("texture") : QStringLiteral("mesh")));
            }
            if (Fields(entry, {QStringLiteral("id"), QStringLiteral("path")}) == false || declared == false ||
                seen.contains(id) == true ||
                (isBuiltIn == true
                     ? ReadBuiltInWorldAsset(entry.value(QStringLiteral("path")).toString(), bytes, outError)
                     : Read(canonical,
                            entry.value(QStringLiteral("path")).toString(),
                            bytes,
                            outError,
                            static_cast<int64>(texture == true ? MAX_PREVIEW_TEXTURE_FILE_BYTES
                                                               : MAX_PREVIEW_DOCUMENT_BYTES))) == false)
            {
                return Fail(
                    outError,
                    QStringLiteral("%1: invalid/duplicate asset or unreadable project file. %2").arg(id, outError));
            }
            seen.insert(id);
            assetsIdentity += texture ? 'T' : 'M';
            assetsIdentity += id.toUtf8() + '\0' + QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
            if (texture)
            {
                QImage image;
                if (DecodePng(bytes, id, image, outError) == false)
                {
                    return false;
                }
                candidate.Textures.append({id, image});
            }
            else
            {
                PreviewMesh mesh;
                mesh.Id = id;
                if (Mesh(bytes, mesh, outError) == false)
                {
                    outError = id + QStringLiteral(": ") + outError;
                    return false;
                }
                candidate.Meshes.append(mesh);
            }
        }
    }
    gameplay::weather::WeatherSimulation simulation;
    if (world.Draft().contains(WORLD_CLIMATE) == true)
    {
        first_person::PlayableRain rain;
        if (TryReadWorldRain(world.Draft().value(WORLD_RAIN), rain, outError) == false ||
            TryMountWorldStartWeather(world.Draft(), simulation, outError) == false)
        {
            return false;
        }
        candidate.Rain = first_person::MakePlayableRain(rain, simulation);
    }
    bool bounds = false;
    bool hasAuthoredLighting = false;
    usize terrainVertices = 0;
    const bool canGenerateTerrain = world.HasBuiltInTerrain();
    const QString terrainComponent = GetTerrainComponentId();
    const bool canGenerateApertures = world.HasBuiltInAperture();
    const QString apertureComponent = GetApertureComponentId();
    // Imported instances WorldDocument::SceneLevel leaves out of the cooked level.
    const QSet<QString> hiddenSceneEntities = GetHiddenSceneEntityKeys(world.Draft());
    const bool hasBuiltInSchema = world.HasBuiltInSchema();
    const QString mediumComponent = GetAbsorbingMediumComponentId();
    const QString fluidComponent = QString::fromLatin1(format::PLAYABLE_FLUID_SURFACE.data());
    const QString proceduralWater = QString::fromLatin1(format::PLAYABLE_FLUID_PROCEDURAL_WATER);
    math::Vector3 low{}, high{};
    QList<HumanPlacement> humans;
    for (const auto value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString id = world.GetEntityKey(entity);
        const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        const WorldRenderable meshSlot = ReadWorldRenderable(entity, renderable);
        if (IsBuiltInWorld(world) == true && meshSlot.IsVisible() == true &&
            hiddenSceneEntities.contains(id) == false && components.contains(GetGiProbeReceiverComponentId()) == true)
        {
            candidate.GiProbeReceiverEntityIds.insert(id);
        }
        if (hasBuiltInSchema == true && meshSlot.IsVisible() == true && hiddenSceneEntities.contains(id) == false &&
            components.value(fluidComponent).toObject().value(proceduralWater).toBool() == true)
        {
            candidate.ProceduralWaterEntityIds.insert(id);
        }
        if (meshSlot.Source == WorldRenderableSource::ImportedMesh)
        {
            continue; // The scene cooker resolves imported mesh, material and parent-local placement.
        }
        if (IsBuiltInWorld(world) == true && components.contains(GetGiProbeVolumeComponentId()) == true &&
            ReadWorldGiProbeGrid(components, candidate.ProbeGrid, outError) == false)
        {
            return false;
        }
        const QJsonObject terrain =
            canGenerateTerrain == true
                ? entity.value(QStringLiteral("components")).toObject().value(terrainComponent).toObject()
                : QJsonObject{};
        const bool hasTerrain = terrain.isEmpty() == false;
        const QJsonObject aperture =
            canGenerateApertures == true
                ? entity.value(QStringLiteral("components")).toObject().value(apertureComponent).toObject()
                : QJsonObject{};
        const bool hasAperture = aperture.isEmpty() == false;
        const QJsonObject medium =
            hasBuiltInSchema == true ? components.value(mediumComponent).toObject() : QJsonObject{};
        const bool hasMedium = medium.isEmpty() == false;
        const QJsonObject voxel =
            hasBuiltInSchema == true ? components.value(GetVoxelComponentId()).toObject() : QJsonObject{};
        const QString voxelPath = voxel.value(QStringLiteral("asset")).toString();
        const bool hasVoxel = voxel.value(QStringLiteral("enabled")).toBool() == true && voxelPath.isEmpty() == false;
        const QJsonObject human =
            hasBuiltInSchema == true ? components.value(GetGeneratedHumanComponentId()).toObject() : QJsonObject{};
        const HumanRecipe humanRecipe = ReadHumanRecipe(human);
        // A human draws nothing until its folder is chosen in Properties.
        const bool hasHuman = humanRecipe.Folder.isEmpty() == false;
        const QJsonObject fieldValues =
            hasBuiltInSchema == true ? components.value(GetDistanceFieldComponentId()).toObject() : QJsonObject{};
        const bool hasField = fieldValues.value(QStringLiteral("enabled")).toBool() == true;
        const QJsonObject detector =
            hasBuiltInSchema == true ? components.value(GetVirtualDetectorComponentId()).toObject() : QJsonObject{};
        const bool hasDetector = detector.value(QStringLiteral("enabled")).toBool() == true;
        const bool hasRenderable = meshSlot.Source == WorldRenderableSource::WorldAsset;
        if (hasField == false && hasDetector == false && hasVoxel == false && hasHuman == false &&
            hasTerrain == false && hasAperture == false && hasMedium == false && hasRenderable == false &&
            Attached(entity, cameraBinding) == false && Attached(entity, lightBinding) == false &&
            Attached(entity, luminaireBinding) == false && Attached(entity, analyticBinding) == false)
        {
            continue;
        }
        const auto name = entity.value(QStringLiteral("name")).toString();
        math::TransformTRS trs;
        if (Attached(entity, transform) == false || Transform(Values(entity, transform), trs, outError) == false)
        {
            return Fail(outError, name + QStringLiteral(": missing or invalid transform. ") + outError);
        }
        math::TransformTRS opticalPlacement = trs;
        if (hasBuiltInSchema == true && components.contains(WORLD_TRANSFORM_PARENT) == true &&
            (hasDetector == true || Attached(entity, analyticBinding) == true ||
             Attached(entity, lightBinding) == true))
        {
            const QString parent = world.GetHierarchyParent(entity);
            if (parent.isEmpty() == false)
            {
                const math::TransformTRS hinge = world.GetHingeToWorld(parent);
                opticalPlacement.Translation = hinge.Translation + math::Rotate(hinge.Rotation, trs.Translation);
                if (math::TryNormalize(hinge.Rotation * trs.Rotation, opticalPlacement.Rotation) !=
                        math::MathStatus::Success ||
                    math::IsFinite(opticalPlacement.Translation) == false)
                {
                    return Fail(outError, name + QStringLiteral(": use a finite, rigid hinge transform."));
                }
                // The local values below already contribute to the identity. Include the composed parent pose.
                const math::Affine3 hingeToWorld = math::ToAffine3(hinge);
                const auto encodeVector = [](math::Vector3 value) {
                    return QJsonArray{static_cast<float64>(value.X),
                                      static_cast<float64>(value.Y),
                                      static_cast<float64>(value.Z)};
                };
                QJsonArray pose{parent, encodeVector(hinge.Translation)};
                for (const math::Vector3 axis : hingeToWorld.Columns)
                {
                    pose.append(encodeVector(axis));
                }
                assetsIdentity += QJsonDocument(pose).toJson(QJsonDocument::Compact);
            }
        }
        if (hasMedium == true)
        {
            // An invisible boundary: no mesh or object, so raster and render graph views never see it. The box is
            // regenerated from its fields on every extraction, so an applied edit reaches the next capture.
            math::Affine3 boxToWorld;
            PreviewMedium extracted;
            extracted.Id = id;
            extracted.Name = name;
            if (candidate.Medium.IsPresent() == true)
            {
                return Fail(outError,
                            QStringLiteral("'%1' and '%2' are both Absorbing Media; a World supports one. Remove one.")
                                .arg(candidate.Medium.Name, name));
            }
            if (math::TryToAffine3(trs, WORLD_TRANSFORM_TOLERANCE, boxToWorld) != math::MathStatus::Success ||
                BuildAbsorbingMediumBoundary(medium, boxToWorld, extracted.BoundaryCornersWorld, outError) == false)
            {
                return Fail(outError,
                            name + QStringLiteral(": ") +
                                (outError.isEmpty() == true ? QStringLiteral("invalid Absorbing Medium Transform.")
                                                            : outError));
            }
            const math::Vector3d absorption = GetAbsorbingMediumAbsorption(medium);
            extracted.AbsorptionPerWorld = {static_cast<float32>(absorption.X),
                                            static_cast<float32>(absorption.Y),
                                            static_cast<float32>(absorption.Z)};
            candidate.Medium = foundation::Move(extracted);
        }
        if (Attached(entity, lightBinding) == true)
        {
            hasAuthoredLighting = true;
            const QJsonObject values = Values(entity, lightBinding);
            const QJsonObject fixtureLight = components.value(QStringLiteral("light")).toObject();
            const QString glowFixture = fixtureLight.value(WORLD_LIGHT_FIXTURE_MESH).toString();
            if (world.HasBuiltInSchema() == true && glowFixture.isEmpty() == false &&
                fixtureLight.value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true)
            {
                candidate.FixtureGlowLights.insert(glowFixture, ComputeSourceId(id));
                assetsIdentity +=
                    QJsonDocument(QJsonObject{{WORLD_LIGHT_FIXTURE_GLOW, glowFixture}}).toJson(QJsonDocument::Compact);
            }
            // A light attached to a hidden fixture mesh is hidden with it; the fixture has no cooked placement.
            const bool isFixtureHidden = hiddenSceneEntities.contains(
                components.value(QStringLiteral("light")).toObject().value(WORLD_LIGHT_FIXTURE_MESH).toString());
            if (values.value(QStringLiteral("enabled")).toBool() == true && isFixtureHidden == false)
            {
                rr::DirectLight light;
                const QString kind = values.value(QStringLiteral("kind")).toString();
                light.Kind = kind == QStringLiteral("directional") ? rr::LightKind::Directional
                             : kind == QStringLiteral("point")     ? rr::LightKind::Point
                                                                   : rr::LightKind::Spot;
                float32 innerDegrees = 0;
                float32 outerDegrees = 0;
                if ((kind != QStringLiteral("directional") && kind != QStringLiteral("point") &&
                     kind != QStringLiteral("spot")) ||
                    Number(values.value(QStringLiteral("r")), light.Color.X) == false ||
                    Number(values.value(QStringLiteral("g")), light.Color.Y) == false ||
                    Number(values.value(QStringLiteral("b")), light.Color.Z) == false ||
                    Number(values.value(QStringLiteral("intensity")), light.Intensity) == false ||
                    Number(values.value(QStringLiteral("range")), light.Range) == false ||
                    Number(values.value(QStringLiteral("innerAngle")), innerDegrees) == false ||
                    Number(values.value(QStringLiteral("outerAngle")), outerDegrees) == false || innerDegrees < 0 ||
                    innerDegrees >= outerDegrees || outerDegrees >= 90 || trs.Scale != math::Vector3{1, 1, 1})
                {
                    return Fail(outError, name + QStringLiteral(": invalid light terms, cone or non-unit scale."));
                }
                const QJsonObject lightProperties = MakeWorldLightValues(
                    entity.value(QStringLiteral("components")).toObject().value(QStringLiteral("light")).toObject(),
                    world.Draft());
                light.Position = opticalPlacement.Translation;
                light.Direction = math::Rotate(opticalPlacement.Rotation, {0, 0, -1});
                light.InnerCos = math::Cos(math::DegreesToRadians(innerDegrees));
                light.OuterCos = math::Cos(math::DegreesToRadians(outerDegrees));
                light.SourceId = ComputeSourceId(id);
                const bool isBuiltInLight =
                    IsBuiltInWorld(world) == true &&
                    lightBinding.value(QStringLiteral("component")) == QJsonValue(QStringLiteral("light"));
                if (isBuiltInLight == true)
                {
                    const QJsonValue wavelength =
                        components.value(QStringLiteral("light")).toObject().value(QStringLiteral("wavelength"));
                    light.WavelengthWorld = static_cast<float32>(wavelength.toDouble());
                    if (light.WavelengthWorld != 0)
                    {
                        candidate.LightWavelengthsWorld.insert(light.SourceId, light.WavelengthWorld);
                        assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("wavelength"), wavelength}})
                                              .toJson(QJsonDocument::Compact);
                    }
                }
                const QString fixtureMesh = lightProperties.value(WORLD_LIGHT_FIXTURE_MESH).toString();
                if (world.HasBuiltInSchema() == true && isBuiltInLight == true && fixtureMesh.isEmpty() == false)
                {
                    candidate.LightFixtures.insert(light.SourceId, fixtureMesh);
                    assetsIdentity += QJsonDocument(QJsonObject{{WORLD_LIGHT_FIXTURE_MESH, fixtureMesh}})
                                          .toJson(QJsonDocument::Compact);
                }
                if (world.HasBuiltInSchema() == true && light.Kind == rr::LightKind::Directional)
                {
                    if (IsWorldEarthLight(lightProperties) == true)
                    {
                        candidate.EarthLights.append({lightProperties, light});
                    }
                    gameplay::world::EarthCelestialLighting earth;
                    if (TryApplyCelestialDirection(lightProperties, trs.Rotation, light, earth) == false)
                    {
                        return Fail(outError,
                                    name + QStringLiteral(
                                               ": set the active celestial preset fields within their shown ranges."));
                    }
                }
                if (candidate.AuthoredLights.Count >= sizeof(candidate.AuthoredLights.Lights) / sizeof(rr::DirectLight))
                {
                    return Fail(outError, QStringLiteral("World exceeds the authored-light capacity."));
                }
                candidate.AuthoredLights.Lights[candidate.AuthoredLights.Count++] = light;
                candidate.LightNames.insert(light.SourceId, name.isEmpty() == true ? id : name);
                if (isBuiltInLight == true && lightProperties.value(WORLD_RASTER_SHADOWS).toBool(true) == false)
                {
                    candidate.RasterUnshadowedLightIds.append(light.SourceId);
                }
                if (isBuiltInLight == true &&
                    lightProperties.value(QStringLiteral("staticTransform")).toBool() == true &&
                    lightProperties.value(QStringLiteral("bakeAlwaysOn")).toBool() == true)
                {
                    candidate.AlwaysOnLightIds.append(light.SourceId);
                }
                if (isBuiltInLight == true && light.Kind == rr::LightKind::Directional)
                {
                    assetsIdentity += QJsonDocument(lightProperties).toJson(QJsonDocument::Compact);
                }
                assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("id"), id},
                                                            {QStringLiteral("light"), values},
                                                            {QStringLiteral("transform"), Values(entity, transform)}})
                                      .toJson(QJsonDocument::Compact);
            }
        }
        if (Attached(entity, luminaireBinding) == true)
        {
            const QJsonObject values = Values(entity, luminaireBinding);
            if (values.value(QStringLiteral("enabled")).toBool() == true)
            {
                rr::PanelLuminaire luminaire;
                if (Number(values.value(QStringLiteral("halfExtent")), luminaire.HalfExtentWorld) == false ||
                    Number(values.value(QStringLiteral("radianceScale")), luminaire.RadianceScale) == false ||
                    Number(values.value(QStringLiteral("beamWidth")), luminaire.BeamWidth) == false ||
                    Number(values.value(QStringLiteral("beamSteering")), luminaire.BeamSteering) == false ||
                    Number(values.value(QStringLiteral("beamSpread")), luminaire.BeamSpread) == false ||
                    Number(values.value(QStringLiteral("beamTwist")), luminaire.BeamTwist) == false ||
                    trs.Scale != math::Vector3{1, 1, 1})
                {
                    return Fail(outError, name + QStringLiteral(": invalid luminaire terms or non-unit scale."));
                }
                if (luminaireCount >= rr::MAX_PANEL_LUMINAIRES)
                {
                    return Fail(outError,
                                QStringLiteral("World exceeds the %1-luminaire capacity; disable or remove a "
                                               "luminaire.")
                                    .arg(rr::MAX_PANEL_LUMINAIRES));
                }
                // Like a light, the panel emits along the transform's -Z; +X runs along the tile columns.
                luminaire.SourceId = ComputeSourceId(id);
                luminaire.CenterWorld = trs.Translation;
                luminaire.TangentWorld = math::Rotate(trs.Rotation, {1, 0, 0});
                luminaire.BitangentWorld = math::Rotate(trs.Rotation, {0, -1, 0});
                luminaires[luminaireCount++] = luminaire;
                assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("id"), id},
                                                            {QStringLiteral("luminaire"), values},
                                                            {QStringLiteral("transform"), Values(entity, transform)}})
                                      .toJson(QJsonDocument::Compact);
            }
        }
        if (hasHuman == true)
        {
            HumanPlacement placement{ .Id = id, .Name = name, .Recipe = humanRecipe, .HumanToWorld = {} };
            if (math::TryToAffine3(trs, WORLD_TRANSFORM_TOLERANCE, placement.HumanToWorld) != math::MathStatus::Success)
            {
                return Fail(outError, name + QStringLiteral(": use finite, nonzero scales for the human's transform."));
            }
            const QString parent = world.GetHierarchyParent(entity);
            if (parent.isEmpty() == false)
            {
                placement.HumanToWorld =
                    math::Compose(math::ToAffine3(world.GetHingeToWorld(parent)), placement.HumanToWorld);
            }
            assetsIdentity += QJsonDocument(entity).toJson(QJsonDocument::Compact);
            humans.append(placement);
        }
        if (hasVoxel == true)
        {
            if (LoadVoxel(canonical,
                          voxelPath,
                          trs,
                          id,
                          name,
                          shouldComposeLighting,
                          candidate,
                          assetsIdentity,
                          outError) == false)
            {
                return Fail(outError, name + QStringLiteral(": ") + outError);
            }
            math::Aabb3 voxelBounds;
            if (candidate.TryGetBounds(id, voxelBounds) == true)
            {
                if (bounds == false)
                {
                    low = voxelBounds.Min;
                    high = voxelBounds.Max;
                    bounds = true;
                }
                else
                {
                    low = {math::Min(low.X, voxelBounds.Min.X),
                           math::Min(low.Y, voxelBounds.Min.Y),
                           math::Min(low.Z, voxelBounds.Min.Z)};
                    high = {math::Max(high.X, voxelBounds.Max.X),
                            math::Max(high.Y, voxelBounds.Max.Y),
                            math::Max(high.Z, voxelBounds.Max.Z)};
                }
            }
            assetsIdentity += QJsonDocument(entity).toJson(QJsonDocument::Compact);
        }
        if (hasField == true)
        {
            if (static_cast<usize>(candidate.DistanceFields.size()) >= rr::MAX_BOUNDED_FIELDS)
            {
                return Fail(
                    outError,
                    QStringLiteral("World exceeds the %1-object limit for distance fields; disable or remove one.")
                        .arg(rr::MAX_BOUNDED_FIELDS));
            }
            PreviewField field;
            if (ReadDistanceField(fieldValues, trs, id, field, outError) == false)
            {
                return Fail(outError, name + QStringLiteral(": ") + outError);
            }
            field.Name = name;
            candidate.DistanceFields.append(field);
            assetsIdentity += QJsonDocument(entity).toJson(QJsonDocument::Compact);
        }
        if (hasDetector == true)
        {
            if (candidate.Detector.IsPresent() == true)
            {
                return Fail(outError,
                            QStringLiteral("'%1' and '%2' are both enabled Virtual Detectors; a World measures one. "
                                           "Disable or remove one.")
                                .arg(candidate.Detector.Name, name));
            }
            PreviewVirtualDetector extracted;
            extracted.Id = id;
            extracted.Name = name;
            extracted.WindowWidth = static_cast<float32>(detector.value(QStringLiteral("width")).toDouble());
            extracted.WindowHeight = static_cast<float32>(detector.value(QStringLiteral("height")).toDouble());
            if (ReadWorldVirtualDetector(detector,
                                         opticalPlacement,
                                         ComputeSourceId(id),
                                         extracted.Detector,
                                         outError) == false)
            {
                return Fail(outError, name + QStringLiteral(": ") + outError);
            }
            candidate.Detector = extracted;
            assetsIdentity += QJsonDocument(entity).toJson(QJsonDocument::Compact);
        }
        if (Attached(entity, analyticBinding) == true)
        {
            const QJsonObject values = Values(entity, analyticBinding);
            if (values.value(QStringLiteral("enabled")).toBool() == true)
            {
                PreviewAnalyticSurface surface;
                if (hasRenderable == true || hasTerrain == true || hasAperture == true)
                {
                    return Fail(outError,
                                name + QStringLiteral(": an Analytic Surface needs its own entity. Move it to one "
                                                      "without a mesh."));
                }
                if (hasMaskBinding == false && IsWorldPlanarMask(values) == true)
                {
                    return Fail(outError,
                                name + QStringLiteral(": the project's authoring/render.preview.json maps no planar "
                                                      "mask openings. Add %1 to analyticSurface.properties, or "
                                                      "choose another Shape.")
                                           .arg(GetWorldPlanarMaskProperties().join(QStringLiteral(", "))));
                }
                const QJsonValue construction =
                    hasBuiltInSchema == true && analyticBinding.value(QStringLiteral("component")).toString() ==
                                                    GetAnalyticSurfaceComponentId()
                        ? components.value(GetAnalyticSurfaceComponentId()).toObject().value(WORLD_PLANAR_SCREEN)
                        : QJsonValue(QJsonValue::Undefined);
                WorldScreenMasks masks;
                if (ReadAnalyticSurface(values,
                                        construction,
                                        world.GetPlanarScreens(),
                                        opticalPlacement,
                                        masks,
                                        surface,
                                        outError) == false)
                {
                    return Fail(outError, name + QStringLiteral(": ") + outError);
                }
                if (masks.isEmpty() == true)
                {
                    masks.append(surface.Mask);
                }
                if (static_cast<usize>(candidate.AnalyticSurfaces.size() + masks.size()) > rr::MAX_ANALYTIC_SURFACES)
                {
                    return Fail(outError,
                                QStringLiteral("World exceeds the %1-surface limit for analytic surfaces; "
                                               "disable or remove one.")
                                    .arg(rr::MAX_ANALYTIC_SURFACES));
                }
                surface.Id = id;
                surface.Name = name;
                surface.SourceId = ComputeSourceId(id);
                if (hasBuiltInSchema == true && surface.Kind == rr::AnalyticSurfaceKind::HalfPlane &&
                    components.value(GetAnalyticSurfaceComponentId())
                            .toObject()
                            .value(QStringLiteral("flipCoveredSide"))
                            .toBool() == true)
                {
                    surface.IsCoveredSideFlipped = true;
                    surface.ShapeToWorld.Columns[0] = surface.ShapeToWorld.Columns[0] * -1.0F;
                    assetsIdentity += QByteArrayLiteral("flipCoveredSide");
                }
                for (qsizetype part = 0; part < masks.size(); ++part)
                {
                    // The viewport selects the one World entity. Cooked analytic records require unique source IDs.
                    surface.SourceId = ComputeScreenIntervalSourceId(id, part);
                    surface.Mask = masks.at(part);
                    candidate.AnalyticSurfaces.append(surface);
                }
                if (construction.isObject() == true)
                {
                    assetsIdentity += QJsonDocument(construction.toObject()).toJson(QJsonDocument::Compact);
                }
                assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("id"), id},
                                                            {ANALYTIC_SURFACE, values},
                                                            {QStringLiteral("transform"), Values(entity, transform)}})
                                      .toJson(QJsonDocument::Compact);
            }
        }
        if (hasRenderable == true || hasTerrain == true || hasAperture == true)
        {
            const QJsonObject& values = meshSlot.Properties;
            if (hasRenderable == false || meshSlot.IsVisible() == true)
            {
                PreviewObject object;
                object.Id = id;
                object.Name = name;
                // A generated terrain surface and its water, resolved after the renderable's own texture.
                int32 terrainTexture = -1;
                int32 terrainSurface = -1;
                int32 waterMesh = -1;
                int32 waterSurface = -1;
                WorldFoliageBuild foliage;
                if (hasTerrain == true)
                {
                    TerrainBuild build;
                    build.Mesh.Id = QStringLiteral("terrain:") + id;
                    build.Water.Id = QStringLiteral("water:") + id;
                    if (static_cast<usize>(candidate.Meshes.size()) >= MAX_PREVIEW_MESHES)
                    {
                        return Fail(outError,
                                    QStringLiteral("World exceeds the %1-mesh viewport limit. Hide or remove "
                                                   "a terrain before adding another.")
                                        .arg(MAX_PREVIEW_MESHES));
                    }
                    build.Materials = previousMaterials.value(id);
                    if (RefreshTerrain(terrain, build, outError) == false)
                    {
                        return Fail(outError, name + QStringLiteral(": ") + outError);
                    }
                    const QString parent = world.GetHierarchyParent(entity);
                    foliage = previousFoliage.value(id);
                    if (CookTerrainFoliage(terrain,
                                           trs,
                                           math::ToAffine3(parent.isEmpty() == true ? math::TransformTRS{}
                                                                                    : world.GetHingeToWorld(parent)),
                                           build,
                                           foliage,
                                           outError) == false)
                    {
                        return Fail(outError, name + QStringLiteral(": ") + outError);
                    }
                    if (build.Waterways.LinesMesh.isEmpty() == false)
                    {
                        candidate.TerrainWaterLines.insert(id, foundation::Move(build.Waterways.LinesMesh));
                    }
                    if (build.Materials.Weights.isEmpty() == false)
                    {
                        candidate.TerrainMaterials.insert(id, foundation::Move(build.Materials));
                    }
                    terrainVertices += static_cast<usize>(build.Mesh.Positions.size()) +
                                       static_cast<usize>(build.Water.Positions.size());
                    if (terrainVertices > format::RESIDENT_REFERENCE_LIMITS.Vertices)
                    {
                        return Fail(outError,
                                    QStringLiteral("Terrain exceeds %1 combined vertices. Reduce Samples per "
                                                   "side or remove a terrain.")
                                        .arg(format::RESIDENT_REFERENCE_LIMITS.Vertices));
                    }
                    object.Mesh = static_cast<int32>(candidate.Meshes.size());
                    assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("terrain"), terrain},
                                                                {QStringLiteral("mesh"), build.Mesh.Id}})
                                          .toJson(QJsonDocument::Compact);
                    candidate.Meshes.append(foundation::Move(build.Mesh));
                    if (build.BaseColor.isNull() == false)
                    {
                        terrainTexture = static_cast<int32>(candidate.Textures.size());
                        candidate.Textures.append({id + QStringLiteral("#surface"), foundation::Move(build.BaseColor)});
                        PreviewSurface surface;
                        surface.Texture = terrainTexture;
                        surface.FlatTint = {build.BaseColorMean.X, build.BaseColorMean.Y, build.BaseColorMean.Z, 1};
                        surface.Roughness = TERRAIN_SURFACE_ROUGHNESS;
                        if (build.Layers.IsEnabled == true)
                        {
                            TerrainLayerImages layers;
                            if (ComposeTerrainLayers(build.Layers,
                                                     candidate.TerrainMaterials[id],
                                                     build.Tint,
                                                     ReadTerrainLayerTextures(canonical, build.Layers, assetsIdentity),
                                                     layers,
                                                     outError) == false)
                            {
                                return Fail(outError, name + QStringLiteral(": ") + outError);
                            }
                            surface.TerrainColorAtlas = static_cast<int32>(candidate.Textures.size());
                            candidate.Textures.append(
                                {id + QStringLiteral("#layer-colours"), foundation::Move(layers.ColorAtlas)});
                            surface.TerrainSurfaceAtlas = static_cast<int32>(candidate.Textures.size());
                            candidate.Textures.append(
                                {id + QStringLiteral("#layer-surfaces"), foundation::Move(layers.SurfaceAtlas), true});
                            surface.TerrainControl = static_cast<int32>(candidate.Textures.size());
                            candidate.Textures.append(
                                {id + QStringLiteral("#layer-control"), foundation::Move(layers.Control), true});
                        }
                        if (AddPreviewSurface(candidate, surface, terrainSurface, outError) == false)
                        {
                            return Fail(outError, name + QStringLiteral(": ") + outError);
                        }
                    }
                    if (build.Water.Positions.isEmpty() == false)
                    {
                        if (static_cast<usize>(candidate.Meshes.size()) >= MAX_PREVIEW_MESHES)
                        {
                            return Fail(outError,
                                        QStringLiteral("World exceeds the %1-mesh viewport limit with river water. "
                                                       "Turn off Carve rivers or remove a terrain.")
                                            .arg(MAX_PREVIEW_MESHES));
                        }
                        PreviewSurface surface;
                        surface.Tint = TERRAIN_WATER_TINT;
                        surface.FlatTint = TERRAIN_WATER_TINT;
                        surface.Roughness = TERRAIN_WATER_ROUGHNESS;
                        if (AddPreviewSurface(candidate, surface, waterSurface, outError) == false)
                        {
                            return Fail(outError, name + QStringLiteral(": ") + outError);
                        }
                        waterMesh = static_cast<int32>(candidate.Meshes.size());
                        candidate.Meshes.append(foundation::Move(build.Water));
                    }
                }
                else if (hasAperture == true)
                {
                    // The screen is regenerated from its sizes on every extraction, so an edited
                    // opening reaches the viewport and the ray templates without a reimport.
                    PreviewMesh mesh;
                    mesh.Id = QStringLiteral("aperture:") + id;
                    if (static_cast<usize>(candidate.Meshes.size()) >= MAX_PREVIEW_MESHES)
                    {
                        return Fail(outError,
                                    QStringLiteral("World exceeds the %1-mesh viewport limit. Remove an aperture "
                                                   "or another generated object.")
                                        .arg(MAX_PREVIEW_MESHES));
                    }
                    if (BuildApertureMesh(aperture, mesh, outError) == false)
                    {
                        return Fail(outError, name + QStringLiteral(": ") + outError);
                    }
                    object.Mesh = static_cast<int32>(candidate.Meshes.size());
                    object.Tint = GetApertureReflectance(aperture);
                    object.IsGeneratedAperture = true;
                    assetsIdentity += QJsonDocument(QJsonObject{{QStringLiteral("aperture"), aperture},
                                                                {QStringLiteral("mesh"), mesh.Id}})
                                          .toJson(QJsonDocument::Compact);
                    candidate.Meshes.append(foundation::Move(mesh));
                }
                else
                {
                    object.Mesh = Find(candidate.Meshes, meshSlot.GetMesh());
                }
                const auto textureId = values.value(QStringLiteral("texture")).toString();
                object.Texture = textureId.isEmpty() ? -1 : Find(candidate.Textures, textureId);
                if (object.Mesh < 0 || (textureId.isEmpty() == false && object.Texture < 0) ||
                    (hasRenderable == true && (Number(values.value(QStringLiteral("r")), object.Tint.X) == false ||
                                               Number(values.value(QStringLiteral("g")), object.Tint.Y) == false ||
                                               Number(values.value(QStringLiteral("b")), object.Tint.Z) == false)) ||
                    object.Tint.X < 0 || object.Tint.X > 1 || object.Tint.Y < 0 || object.Tint.Y > 1 ||
                    object.Tint.Z < 0 || object.Tint.Z > 1 ||
                    math::TryToAffine3(trs, WORLD_TRANSFORM_TOLERANCE, object.Transform) != math::MathStatus::Success)
                {
                    return Fail(outError, name + QStringLiteral(": choose mapped mesh/texture, RGB in [0,1]."));
                }
                // An unmapped property, or one a World saved before it existed omits, keeps the default response.
                QJsonObject response{{METALLIC_PROPERTY, static_cast<float64>(object.Metallic)},
                                     {ROUGHNESS_PROPERTY, static_cast<float64>(object.Roughness)}};
                for (const QString& responseName : {METALLIC_PROPERTY, ROUGHNESS_PROPERTY})
                {
                    if (hasRenderable == true && values.contains(responseName) == true)
                    {
                        response.insert(responseName, values.value(responseName));
                        object.HasAuthoredResponse = true;
                    }
                }
                if (ReadSurfaceResponse(response, object) == false)
                {
                    return Fail(outError,
                                name + QStringLiteral(": set Metallic from 0 to 1 and Roughness from 0.045 to 1."));
                }
                const QString parent = world.GetHierarchyParent(entity);
                if (parent.isEmpty() == false)
                {
                    object.Transform = math::Compose(math::ToAffine3(world.GetHingeToWorld(parent)), object.Transform);
                }
                // A mapped coverage property, or the default World's built-in renderable field.
                const bool hasMappedCoverage =
                    renderable.value(QStringLiteral("properties")).toObject().contains(GetWorldCoverageKey());
                const QJsonValue coverage =
                    hasMappedCoverage == true ? values.value(GetWorldCoverageKey())
                    : IsBuiltInWorld(world) == true
                        ? components.value(renderable.value(QStringLiteral("component")).toString())
                              .toObject()
                              .value(GetWorldCoverageKey())
                        : QJsonValue(QJsonValue::Undefined);
                if (hasRenderable == true && coverage.isUndefined() == false &&
                    ParseWorldCoverage(coverage, object.Coverage, outError) == false)
                {
                    return Fail(outError, name + QStringLiteral(": ") + outError);
                }
                if (terrainSurface >= 0)
                {
                    object.Texture = terrainTexture;
                    object.Surface = terrainSurface;
                    object.Tint = {1, 1, 1, 1};
                }
                if (object.Texture >= 0 && object.Surface < 0)
                {
                    for (int32 i = 0; i < candidate.Surfaces.size(); ++i)
                    {
                        if (candidate.Surfaces[i].Texture == object.Texture &&
                            candidate.Surfaces[i].Tint == object.Tint &&
                            candidate.Surfaces[i].Metallic == object.Metallic &&
                            candidate.Surfaces[i].Roughness == object.Roughness)
                        {
                            object.Surface = i;
                            break;
                        }
                    }
                    if (object.Surface < 0)
                    {
                        if (candidate.Surfaces.size() == MAX_AUTHORED_PREVIEW_SURFACES)
                        {
                            return Fail(outError,
                                        QStringLiteral("Preview supports eight distinct combinations of texture, tint, "
                                                       "Metallic and Roughness; identical surfaces are shared."));
                        }
                        object.Surface = static_cast<int32>(candidate.Surfaces.size());
                        PreviewSurface surface;
                        surface.Texture = object.Texture;
                        surface.Tint = object.Tint;
                        surface.FlatTint = object.Tint;
                        surface.Metallic = object.Metallic;
                        surface.Roughness = object.Roughness;
                        candidate.Surfaces.append(surface);
                    }
                }
                float32 topWorld = -MAX_PREVIEW_COORDINATE_FLOAT;
                for (const auto vertex : candidate.Meshes[object.Mesh].Positions)
                {
                    const auto p = math::TransformPoint(object.Transform, vertex);
                    if (math::IsFinite(p) == false || math::Abs(p.X) > MAX_PREVIEW_COORDINATE_FLOAT ||
                        math::Abs(p.Y) > MAX_PREVIEW_COORDINATE_FLOAT || math::Abs(p.Z) > MAX_PREVIEW_COORDINATE_FLOAT)
                    {
                        return Fail(outError, name + QStringLiteral(": transformed geometry exceeds preview bounds."));
                    }
                    if (bounds == false)
                    {
                        low = high = p;
                        bounds = true;
                    }
                    low = {math::Min(low.X, p.X), math::Min(low.Y, p.Y), math::Min(low.Z, p.Z)};
                    high = {math::Max(high.X, p.X), math::Max(high.Y, p.Y), math::Max(high.Z, p.Z)};
                    topWorld = math::Max(topWorld, p.Y);
                }
                candidate.Objects.append(object);
                if (foliage.State.isNull() == false)
                {
                    if (AppendWorldFoliage(object, foliage, candidate, outError) == false)
                    {
                        return Fail(outError, outError);
                    }
                    if (static_cast<usize>(candidate.Meshes.size()) > MAX_PREVIEW_MESHES)
                    {
                        return Fail(outError,
                                    QStringLiteral("World exceeds the %1-mesh viewport limit with foliage. Remove a "
                                                   "foliage layer or a mesh.")
                                        .arg(MAX_PREVIEW_MESHES));
                    }
                    high.Y = math::Max(high.Y, topWorld + foliage.TallestPlantMetres);
                    candidate.Foliage.insert(id, foundation::Move(foliage));
                }
                if (waterMesh >= 0)
                {
                    // Water is presentation of the terrain entity: it has its own identifier so brushes,
                    // colliders and picking, which address the entity, skip it.
                    PreviewObject water;
                    water.Id = GetTerrainWaterObjectId(id);
                    water.Name = name;
                    water.Mesh = waterMesh;
                    water.Surface = waterSurface;
                    water.Transform = object.Transform;
                    water.Tint = TERRAIN_WATER_TINT;
                    candidate.Objects.append(water);
                }
            }
        }
        if (Attached(entity, cameraBinding))
        {
            const auto values = Values(entity, cameraBinding);
            if (trs.Scale != math::Vector3{1, 1, 1})
            {
                return Fail(outError, name + QStringLiteral(": cameras require unit scale (a rigid pose)."));
            }
            camera::CameraRigDefinition definition;
            const auto authoredPose = Values(entity, transform);
            definition.Pose.Position = {authoredPose.value(QStringLiteral("x")).toDouble(),
                                        authoredPose.value(QStringLiteral("y")).toDouble(),
                                        authoredPose.value(QStringLiteral("z")).toDouble()};
            definition.Pose.Orientation = trs.Rotation;
            const auto projection = values.value(QStringLiteral("projection")).toString();
            definition.Lens.Projection =
                projection == QStringLiteral("perspective") ? camera::CameraProjection::PerspectiveFinite
                : projection == QStringLiteral("infinite")  ? camera::CameraProjection::PerspectiveInfinite
                                                            : camera::CameraProjection::OrthographicFinite;
            if ((projection != QStringLiteral("perspective") && projection != QStringLiteral("infinite") &&
                 projection != QStringLiteral("orthographic")) ||
                Number(values.value(QStringLiteral("fov")), definition.Lens.VerticalFov) == false ||
                Number(values.value(QStringLiteral("span")), definition.Lens.VerticalSpan) == false ||
                Number(values.value(QStringLiteral("near")), definition.Lens.NearPlane) == false ||
                Number(values.value(QStringLiteral("far")), definition.Lens.FarPlane) == false)
            {
                return Fail(outError, name + QStringLiteral(": invalid camera lens."));
            }
            definition.Lens.VerticalFov *= 0.01745329252F;
            camera::CameraTargetSample target;
            const auto follow = values.value(QStringLiteral("follow")).toString();
            if (follow.isEmpty() == false)
            {
                const auto e = world.Entity(follow);
                math::TransformTRS targetTransform;
                if (Attached(e, transform) == false ||
                    Transform(Values(e, transform), targetTransform, outError) == false)
                {
                    return Fail(outError, name + QStringLiteral(": follow target needs a valid transform."));
                }
                definition.Recipe = camera::CameraRecipe::OrthographicFollow;
                const auto targetValues = Values(e, transform);
                target.Position = {targetValues.value(QStringLiteral("x")).toDouble(),
                                   targetValues.value(QStringLiteral("y")).toDouble(),
                                   targetValues.value(QStringLiteral("z")).toDouble()};
            }
            PreviewCamera rig;
            rig.Id = id;
            rig.Name = name;
            rig.FollowId = follow;
            if (camera::TryEvaluateCamera(definition,
                                          {},
                                          follow.isEmpty() ? nullptr : &target,
                                          rig.Sample,
                                          &rig.Trace) != camera::CameraStatus::Success)
            {
                return Fail(outError, name + QStringLiteral(": lens/follow is unsupported by the C0 camera contract."));
            }
            candidate.Cameras.append(rig);
        }
    }
    // Humans come last: their materials do not count toward the limit of authored surfaces.
    for (const HumanPlacement& placement : humans)
    {
        if (AppendHumanToScene(canonical, placement, previousHumans, candidate, assetsIdentity, outError) == false)
        {
            return Fail(outError, placement.Name + QStringLiteral(": ") + outError);
        }
        math::Aabb3 humanBounds;
        if (candidate.TryGetBounds(placement.Id, humanBounds) == false)
        {
            return Fail(outError, placement.Name + QStringLiteral(": move the human closer to the World origin."));
        }
        const math::Aabb3 combined = bounds == true ? math::Merge({low, high}, humanBounds) : humanBounds;
        low = combined.Min;
        high = combined.Max;
        bounds = true;
    }
    rr::LightSelection normalized;
    if (rr::NormalizeDirectLights(candidate.AuthoredLights.Lights, candidate.AuthoredLights.Count, normalized) !=
        graphics::rhi::RasterStatus::Ready)
    {
        return Fail(outError, QStringLiteral("Invalid light color/intensity/range or conflicting source identity."));
    }
    candidate.AuthoredLights = normalized;
    ExtractWorldAtmosphere(world, transform, simulation, candidate);
    if (rr::NormalizePanelLuminaires(luminaires.GetData(), luminaireCount, candidate.Luminaires) !=
        graphics::rhi::RasterStatus::Ready)
    {
        return Fail(outError,
                    QStringLiteral("Invalid luminaire half extent, beam profile or position, or a conflicting source "
                                   "identity."));
    }
    if (world.Draft().contains(WORLD_STATIC_GROOM) == true)
    {
        content::scene_cook::StaticGroomSettings settings;
        QByteArray source;
        if (ParseWorldGroom(world.Draft().value(WORLD_STATIC_GROOM).toObject(), settings, outError) == false ||
            Read(canonical,
                 QString::fromUtf8(settings.Source.Data),
                 source,
                 outError,
                 static_cast<int64>(content::scene_cook::MAX_GROOM_SOURCE_BYTES)) == false)
        {
            outError += QStringLiteral(" Check staticGroom.source and reduce the file to %1 bytes or less.")
                            .arg(content::scene_cook::MAX_GROOM_SOURCE_BYTES);
            return false;
        }
        if (AttachWorldGroom(settings, source, candidate, outError) == false)
        {
            return false;
        }
        assetsIdentity += QCryptographicHash::hash(source, QCryptographicHash::Sha256);
        const math::Aabb3 groomBounds = candidate.GroomOrNull->BoundsWorld;
        const math::Aabb3 combined = bounds == true ? math::Merge({low, high}, groomBounds) : groomBounds;
        low = combined.Min;
        high = combined.Max;
        bounds = true;
    }
    candidate.Center = (low + high) * 0.5F;
    candidate.Radius = bounds ? math::Max(0.001F, math::Length(high - low) * 0.5F) : 1.0F;
    candidate.AssetsIdentity = QCryptographicHash::hash(assetsIdentity, QCryptographicHash::Sha256);
    candidate.Identity = QCryptographicHash::hash(identity + candidate.AssetsIdentity, QCryptographicHash::Sha256);
    ResolveGiProbeReceiverDraws(candidate);
    if (shouldComposeLighting == true && hasAuthoredLighting == true && candidate.Objects.isEmpty() == false)
    {
        const math::Vector3 eye = candidate.Center + math::Vector3{0, 0, candidate.Radius * 3};
        const QJsonObject camera{
            {QStringLiteral("eye"),
             QJsonArray{static_cast<float64>(eye.X), static_cast<float64>(eye.Y), static_cast<float64>(eye.Z)}},
            {QStringLiteral("target"),
             QJsonArray{static_cast<float64>(candidate.Center.X),
                        static_cast<float64>(candidate.Center.Y),
                        static_cast<float64>(candidate.Center.Z)}},
            {QStringLiteral("up"), QJsonArray{0, 1, 0}},
            {QStringLiteral("fov"), 1.0}};
        const QJsonObject level{{QStringLiteral("id"), QStringLiteral("schema-preview")},
                                {QStringLiteral("objects"), QJsonArray{}},
                                {QStringLiteral("camera"), camera}};
        return Merge(candidate, {}, level, outScene, outError, {});
    }
    if (shouldComposeLighting == true)
    {
        RemoveUntexturedSurfaces(candidate);
    }
    outScene = foundation::Move(candidate);
    outError.clear();
    return true;
}
QVector<math::Vector3> ComputePreviewMeshNormals(const PreviewMesh& mesh)
{
    QVector<math::Vector3> normals(mesh.Positions.size(), math::Vector3{});
    for (qsizetype i = 0; i + 2 < mesh.Indices.size(); i += TRIANGLE_INDEX_COUNT)
    {
        const uint32 first = mesh.Indices[i];
        const uint32 second = mesh.Indices[i + 1];
        const uint32 third = mesh.Indices[i + 2];
        const uint32 vertexCount = static_cast<uint32>(normals.size());
        if (first >= vertexCount || second >= vertexCount || third >= vertexCount)
        {
            continue; // Mesh consumers reject this mesh; never read outside its positions here.
        }
        const math::Vector3 faceMesh =
            math::Cross(mesh.Positions[second] - mesh.Positions[first], mesh.Positions[third] - mesh.Positions[first]);
        normals[first] = normals[first] + faceMesh;
        normals[second] = normals[second] + faceMesh;
        normals[third] = normals[third] + faceMesh;
    }
    for (math::Vector3& normal : normals)
    {
        if (math::TryNormalize(normal, 0.0F, normal) != math::MathStatus::Success)
        {
            normal = {0, 1, 0};
        }
    }
    return normals;
}
BorrowedView<const math::Vector3> GetRenderSceneMeshPositions(const RenderScene& scene, int32 meshIndex) noexcept
{
    if (scene.Definition != nullptr)
    {
        const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(meshIndex)];
        return {mesh.Positions.GetData(), mesh.Positions.GetSize()};
    }
    const PreviewMesh& mesh = scene.Meshes[meshIndex];
    return {mesh.Positions.constData(), static_cast<usize>(mesh.Positions.size())};
}
BorrowedView<const uint32> GetRenderSceneMeshIndices(const RenderScene& scene, int32 meshIndex) noexcept
{
    if (scene.Definition != nullptr)
    {
        const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(meshIndex)];
        return {mesh.Indices.GetData(), mesh.Indices.GetSize()};
    }
    const PreviewMesh& mesh = scene.Meshes[meshIndex];
    return {mesh.Indices.constData(), static_cast<usize>(mesh.Indices.size())};
}
BorrowedView<const math::Vector2> GetRenderSceneMeshUvs(const RenderScene& scene, int32 meshIndex) noexcept
{
    if (scene.Definition != nullptr)
    {
        const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(meshIndex)];
        return {mesh.Texcoords.GetData(), mesh.Texcoords.GetSize()};
    }
    const PreviewMesh& mesh = scene.Meshes[meshIndex];
    return {mesh.Uvs.constData(), static_cast<usize>(mesh.Uvs.size())};
}
namespace
{
/// Emission-map lookups for one object, shared by its triangles. Each triangle keeps at least one.
constexpr usize EMISSION_MEAN_SAMPLE_BUDGET = usize{8} * 1024;
// Thanks to Martin Roberts, "The Unreasonable Effectiveness of Quasirandom Sequences" (2018,
// https://extremelearning.com.au/unreasonable-effectiveness-of-quasirandom-sequences/), for the two-dimensional R2
// sequence: steps of 1/g and 1/g^2, where g is the real root of g^3 = g + 1. ComputeEmissionMapMean offsets each
// undersampled patch with it.
constexpr float64 SEQUENCE_STEP_AB = 0.7548776662466927;
constexpr float64 SEQUENCE_STEP_AC = 0.5698402909980532;

/// One image axis: its texel count and how the renderer's sampler addresses it.
struct TexelAxis final
{
    int32 Extent = 0;
    bool ShouldRepeat = false;
};

/// The two texels that linear filtering blends along one image axis.
struct TexelSpan final
{
    int32 First = 0;
    int32 Second = 0;
    float64 SecondWeight = 0;
};

[[nodiscard]] float64 ComputeFraction(float64 value) noexcept
{
    return value - math::Floor(value);
}

/// Texels around a finite texture coordinate, repeated or clamped at the borders like the renderer's linear sampler.
[[nodiscard]] TexelSpan GetTexelSpan(float64 coordinate, const TexelAxis& axis) noexcept
{
    const float64 wrapped = axis.ShouldRepeat == true ? ComputeFraction(coordinate) : math::Clamp(coordinate, 0.0, 1.0);
    const float64 position = wrapped * static_cast<float64>(axis.Extent) - 0.5; // Texel centres are whole numbers.
    const int32 first = static_cast<int32>(math::Floor(position));
    const int32 last = axis.Extent - 1;
    TexelSpan span;
    span.SecondWeight = position - static_cast<float64>(first);
    span.First = first;
    span.Second = first + 1;
    if (first < 0)
    {
        span.First = axis.ShouldRepeat == true ? last : 0;
    }
    if (first >= last)
    {
        span.Second = axis.ShouldRepeat == true ? 0 : last;
    }
    return span;
}
} // namespace
math::Vector3 ComputeEmissionMapMean(const RenderScene& scene, const PreviewObject& object) noexcept
{
    constexpr math::Vector3 UNSCALED{1, 1, 1};
    if (object.Surface < 0 || object.Surface >= scene.Surfaces.size() || object.Mesh < 0 ||
        object.Mesh >= scene.Meshes.size())
    {
        return UNSCALED;
    }
    const PreviewSurface& surface = scene.Surfaces[object.Surface];
    if (surface.EmissionTexture < 0 || surface.EmissionTexture >= scene.Textures.size())
    {
        return UNSCALED;
    }
    const PreviewTexture& texture = scene.Textures[surface.EmissionTexture];
    const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(scene, object.Mesh);
    const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(scene, object.Mesh);
    const BorrowedView<const math::Vector2> uvs = GetRenderSceneMeshUvs(scene, object.Mesh);
    const usize triangleCount = indices.GetSize() / TRIANGLE_INDEX_COUNT;
    if (texture.Pixels.isNull() == true || texture.Pixels.format() != QImage::Format_RGBA8888 || triangleCount == 0 ||
        uvs.GetSize() != positions.GetSize())
    {
        return UNSCALED;
    }
    StaticArray<float64, CHANNEL_CODES> decoded{};
    for (usize code = 0; code < CHANNEL_CODES; ++code)
    {
        const float32 value = static_cast<float32>(code) / MAX_CHANNEL_CODE;
        decoded[code] = static_cast<float64>(texture.IsLinear == true ? value : math::DecodeSrgb(value));
    }
    const TexelAxis widthAxis{ .Extent = texture.Pixels.width(), .ShouldRepeat = surface.Repeat };
    const TexelAxis heightAxis{ .Extent = texture.Pixels.height(), .ShouldRepeat = surface.Repeat };
    const float64 samplesPerTriangle =
        static_cast<float64>(EMISSION_MEAN_SAMPLE_BUDGET) / static_cast<float64>(triangleCount);
    const float64 divisionLimit = math::Max(1.0, math::Floor(math::Sqrt(samplesPerTriangle)));
    math::Vector3d weighted{};
    float64 totalAreaWorld = 0;
    usize sequenceIndex = 0;
    for (usize triangle = 0; triangle < triangleCount; ++triangle)
    {
        const uint32 a = indices[triangle * TRIANGLE_INDEX_COUNT];
        const uint32 b = indices[triangle * TRIANGLE_INDEX_COUNT + 1];
        const uint32 c = indices[triangle * TRIANGLE_INDEX_COUNT + 2];
        if (a >= positions.GetSize() || b >= positions.GetSize() || c >= positions.GetSize())
        {
            continue; // Mesh consumers reject this mesh; never read outside its vertices here.
        }
        const math::Vector3 originWorld = math::TransformPoint(object.Transform, positions[a]);
        const float64 areaWorld =
            0.5 * static_cast<float64>(
                      math::Length(math::Cross(math::TransformPoint(object.Transform, positions[b]) - originWorld,
                                               math::TransformPoint(object.Transform, positions[c]) - originWorld)));
        if (areaWorld <= 0 || math::IsFinite(areaWorld) == false)
        {
            continue;
        }
        const math::Vector2 uvA = uvs[a];
        const math::Vector2 uvAb = uvs[b] - uvA;
        const math::Vector2 uvAc = uvs[c] - uvA;
        const float64 extentTexels =
            math::Max(math::Max(math::Abs(static_cast<float64>(uvAb.X)), math::Abs(static_cast<float64>(uvAc.X))) *
                          static_cast<float64>(widthAxis.Extent),
                      math::Max(math::Abs(static_cast<float64>(uvAb.Y)), math::Abs(static_cast<float64>(uvAc.Y))) *
                          static_cast<float64>(heightAxis.Extent));
        if (math::IsFinite(uvA) == false || math::IsFinite(uvAb) == false || math::IsFinite(uvAc) == false)
        {
            continue; // A non-finite coordinate names no texel.
        }
        const usize divisions = static_cast<usize>(math::Clamp(math::Ceil(extentTexels), 1.0, divisionLimit));
        const float64 step = 1.0 / static_cast<float64>(divisions);
        math::Vector3d sum{};
        const auto addSample = [&](float64 alongAb, float64 alongAc) {
            const TexelSpan x = GetTexelSpan(static_cast<float64>(uvA.X) + static_cast<float64>(uvAb.X) * alongAb +
                                                 static_cast<float64>(uvAc.X) * alongAc,
                                             widthAxis);
            const TexelSpan y = GetTexelSpan(static_cast<float64>(uvA.Y) + static_cast<float64>(uvAb.Y) * alongAb +
                                                 static_cast<float64>(uvAc.Y) * alongAc,
                                             heightAxis);
            const auto blendRow = [&](int32 row) -> math::Vector3d {
                const uint8* line = texture.Pixels.constScanLine(row);
                const uint8* first = line + static_cast<usize>(x.First) * format::TEXEL_BYTES;
                const uint8* second = line + static_cast<usize>(x.Second) * format::TEXEL_BYTES;
                return math::Vector3d{decoded[first[0]], decoded[first[1]], decoded[first[2]]} * (1 - x.SecondWeight) +
                       math::Vector3d{decoded[second[0]], decoded[second[1]], decoded[second[2]]} * x.SecondWeight;
            };
            sum = sum + blendRow(y.First) * (1 - y.SecondWeight) + blendRow(y.Second) * y.SecondWeight;
        };
        // Split each edge into divisions equal parts, which makes divisions squared congruent patches: one points up in
        // every row and column, and one fills the gap beside it. A patch within one texel is sampled at its centroid.
        // A larger patch skips texels, and equal steps could then miss every lit stripe of a regular pattern, so its
        // position follows a sequence that no pattern repeats with.
        const bool isResolved = extentTexels <= static_cast<float64>(divisions);
        const auto addPatch = [&](usize column, usize row, bool isInverted) {
            constexpr float64 CENTROID = 1.0 / 3.0;
            float64 alongAb = CENTROID;
            float64 alongAc = CENTROID;
            if (isResolved == false)
            {
                ++sequenceIndex;
                alongAb = ComputeFraction(static_cast<float64>(sequenceIndex) * SEQUENCE_STEP_AB);
                alongAc = ComputeFraction(static_cast<float64>(sequenceIndex) * SEQUENCE_STEP_AC);
                if (alongAb + alongAc > 1) // Fold the unit square onto the patch.
                {
                    alongAb = 1 - alongAb;
                    alongAc = 1 - alongAc;
                }
            }
            if (isInverted == true)
            {
                alongAb = 1 - alongAb;
                alongAc = 1 - alongAc;
            }
            addSample((static_cast<float64>(column) + alongAb) * step, (static_cast<float64>(row) + alongAc) * step);
        };
        for (usize row = 0; row < divisions; ++row)
        {
            for (usize column = 0; row + column < divisions; ++column)
            {
                addPatch(column, row, false);
                if (row + column + 1 < divisions)
                {
                    addPatch(column, row, true);
                }
            }
        }
        weighted = weighted + sum * (areaWorld * step * step);
        totalAreaWorld += areaWorld;
    }
    if (totalAreaWorld <= 0)
    {
        return UNSCALED;
    }
    const math::Vector3d mean = weighted * (1 / totalAreaWorld);
    return {static_cast<float32>(mean.X), static_cast<float32>(mean.Y), static_cast<float32>(mean.Z)};
}
bool IntersectRenderSceneTriangle(const math::Ray3& rayMesh,
                                  math::Vector3 positionMeshA,
                                  math::Vector3 positionMeshB,
                                  math::Vector3 positionMeshC,
                                  float64& outDistance) noexcept
{
    // Mesh units need not match world metres. Double products avoid a fixed
    // determinant threshold rejecting tiny meshes whose instance scales them up.
    const auto widen = [](math::Vector3 value) noexcept -> math::Vector3d {
        return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
    };
    const math::Vector3d edge1Mesh = widen(positionMeshB) - widen(positionMeshA);
    const math::Vector3d edge2Mesh = widen(positionMeshC) - widen(positionMeshA);
    const math::Vector3d crossMesh = math::Cross(widen(rayMesh.Direction), edge2Mesh);
    const float64 determinant = math::Dot(edge1Mesh, crossMesh);
    if (determinant == 0 || math::IsFinite(determinant) == false)
    {
        return false;
    }
    const math::Vector3d offsetMesh = widen(rayMesh.Origin) - widen(positionMeshA);
    const float64 u = math::Dot(offsetMesh, crossMesh) / determinant;
    const math::Vector3d secondCrossMesh = math::Cross(offsetMesh, edge1Mesh);
    const float64 v = math::Dot(widen(rayMesh.Direction), secondCrossMesh) / determinant;
    const float64 distance = math::Dot(edge2Mesh, secondCrossMesh) / determinant;
    if (u < 0 || v < 0 || u + v > 1 || distance < 0 || math::IsFinite(distance) == false)
    {
        return false;
    }
    outDistance = distance;
    return true;
}
uint64 ComputeRenderSceneSourceId(const QString& entityKey)
{
    return ComputeSourceId(entityKey);
}
uint64 ComputeScreenIntervalSourceId(const QString& entityKey, qsizetype interval)
{
    return ComputeSourceId(interval == 0 ? entityKey : entityKey + QStringLiteral("/screen/%1").arg(interval));
}
bool TryTraceRenderSceneRay(const RenderScene& scene,
                            const math::Ray3& rayWorld,
                            float64& outDistanceWorld,
                            usize* outObjectIndexOrNull) noexcept
{
    constexpr usize TRIANGLE_CORNERS = 3;
    bool hasHit = false;
    float64 nearest = 0;
    usize nearestObject = 0;
    for (usize objectIndex = 0; objectIndex < static_cast<usize>(scene.Objects.size()); ++objectIndex)
    {
        const PreviewObject& object = scene.Objects[static_cast<qsizetype>(objectIndex)];
        math::Affine3 worldToMesh;
        if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size() ||
            math::TryInverse(object.Transform, worldToMesh) != math::MathStatus::Success)
        {
            continue;
        }
        // An affine map preserves the ray parameter, so mesh-space distances compare across objects.
        const math::Ray3 rayMesh{math::TransformPoint(worldToMesh, rayWorld.Origin),
                                 math::TransformVector(worldToMesh, rayWorld.Direction)};
        const BorrowedView<const math::Vector3> positionsMesh = GetRenderSceneMeshPositions(scene, object.Mesh);
        const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(scene, object.Mesh);
        for (usize index = 0; index + TRIANGLE_CORNERS <= indices.GetSize(); index += TRIANGLE_CORNERS)
        {
            const uint32 first = indices[index];
            const uint32 second = indices[index + 1];
            const uint32 third = indices[index + 2];
            float64 distance = 0;
            if (first < positionsMesh.GetSize() && second < positionsMesh.GetSize() &&
                third < positionsMesh.GetSize() &&
                IntersectRenderSceneTriangle(rayMesh,
                                             positionsMesh[first],
                                             positionsMesh[second],
                                             positionsMesh[third],
                                             distance) == true &&
                (hasHit == false || distance < nearest))
            {
                nearest = distance;
                nearestObject = objectIndex;
                hasHit = true;
            }
        }
    }
    if (hasHit == true)
    {
        outDistanceWorld = nearest;
        if (outObjectIndexOrNull != nullptr)
        {
            *outObjectIndexOrNull = nearestObject;
        }
    }
    return hasHit;
}
bool RenderScene::TryExcludeCaptureObject(const QString& objectId, RenderScene& outScene, QString& outError) const
{
    qsizetype objectIndex = -1;
    for (qsizetype index = 0; index < Objects.size(); ++index)
    {
        if (Objects[index].Id == objectId)
        {
            if (objectIndex >= 0)
            {
                outError =
                    QStringLiteral("This selection matches more than one mesh instance. Pick a single mesh to omit.");
                return false;
            }
            objectIndex = index;
        }
    }
    if (objectId.isEmpty() == true || objectIndex < 0)
    {
        outError = QStringLiteral("The selected mesh is no longer in this World. Pick it again in the viewport.");
        return false;
    }
    RenderScene candidate = *this;
    if (Definition != nullptr)
    {
        if (Definition->Objects.GetSize() != static_cast<usize>(Objects.size()) ||
            Definition->Textures.GetSize() != static_cast<usize>(Textures.size()))
        {
            outError = QStringLiteral(
                "The selected mesh could not be matched to the render snapshot. Recook the World and pick it again.");
            return false;
        }
        SharedPtr<resources::SceneDefinition> definition;
        if (TryMakeShared<resources::SceneDefinition>(GetSystemAllocationDomain(), definition) != OwnershipStatus::Ok ||
            Definition->TryCopyTo(*definition) != resources::Status::Ok)
        {
            outError = QStringLiteral(
                "Could not allocate the capture without the mesh. Close other Worlds or load captures from disk.");
            return false;
        }
        definition->Objects.RemoveAt(static_cast<usize>(objectIndex));
        for (qsizetype index = 0; index < candidate.Textures.size(); ++index)
        {
            const resources::SceneTexture& texture = definition->Textures[static_cast<usize>(index)];
            candidate.Textures[index].Pixels = QImage(texture.Pixels.GetData(),
                                                      static_cast<int32>(texture.Width),
                                                      static_cast<int32>(texture.Height),
                                                      QImage::Format_RGBA8888);
            if (candidate.Textures[index].Pixels.isNull() == true)
            {
                outError = QStringLiteral(
                    "Could not retain the capture textures. Close other Worlds or load captures from disk.");
                return false;
            }
        }
        candidate.Definition = Move(definition);
    }
    candidate.Objects.removeAt(objectIndex);
    candidate.GiProbeReceiverEntityIds.remove(objectId);
    candidate.ProceduralWaterEntityIds.remove(objectId);
    ResolveGiProbeReceiverDraws(candidate);
    candidate.StaticColliderEntityIds.remove(objectId);
    QCryptographicHash identity(QCryptographicHash::Sha256);
    identity.addData(Identity);
    identity.addData(QByteArrayLiteral("capture-without-object"));
    identity.addData(objectId.toUtf8());
    candidate.Identity = identity.result();
    outScene = Move(candidate);
    return true;
}

rr::AtmosphereDescription RenderScene::GetAtmosphereForView() const noexcept
{
    rr::AtmosphereDescription atmosphere = Atmosphere;
    if (IsAtmosphereSunSwitchedOff == true)
    {
        atmosphere.SolarIlluminance = {};
    }
    if (IsAtmosphereMoonSwitchedOff == true)
    {
        atmosphere.Celestial.LunarAngularRadiusRadians = 0;
        atmosphere.LunarIlluminance = {};
    }
    return atmosphere;
}

bool RenderScene::TrySampleEarthTime(float64 utcDays, QString& outError)
{
    if (EarthLights.isEmpty() == true)
    {
        return Fail(outError,
                    QStringLiteral("Set an enabled directional light to Dynamic Celestial → Earth Sun "
                                   "or Earth Moon in the World, then reopen Time-lapse."));
    }
    rr::LightSelection lights = AuthoredLights;
    rr::AtmosphereDescription atmosphere = Atmosphere;
    bool hasNightSky = false;
    bool hasActiveLight = false;
    for (const PreviewEarthLight& binding : EarthLights)
    {
        QJsonObject properties = binding.Properties;
        properties.insert(WORLD_CELESTIAL_TIME, utcDays);
        rr::DirectLight light = binding.Authored;
        gameplay::world::EarthCelestialLighting earth;
        if (TryApplyCelestialDirection(properties, {}, light, earth) == false)
        {
            return Fail(outError, QStringLiteral("Set the time range and Earth observer inside the celestial limits."));
        }
        for (uint32 index = 0; index < lights.Count; ++index)
        {
            if (lights.Lights[index].SourceId == light.SourceId)
            {
                lights.Lights[index] = light;
                hasActiveLight = true;
                break;
            }
        }
        const bool isAutomatic = properties.value(WORLD_CELESTIAL_MANUAL_PHOTOMETRY).toBool() == false;
        const math::Vector3 authoredIlluminance = binding.Authored.Color * binding.Authored.Intensity;
        if (atmosphere.IsEnabled == true && light.SourceId == atmosphere.SunSourceId)
        {
            atmosphere.DirectionToSunWorld = -light.Direction;
            atmosphere.SolarIlluminance = isAutomatic == true ? earth.BoundaryIlluminance : authoredIlluminance;
            atmosphere.SolarAngularRadiusRadians = earth.AngularRadiusRadians;
            hasNightSky = TrySetEarthNightSky(properties, atmosphere.Celestial);
        }
        if (atmosphere.IsEnabled == true && light.SourceId == atmosphere.MoonSourceId)
        {
            atmosphere.LunarIlluminance = isAutomatic == true ? earth.BoundaryIlluminance : authoredIlluminance;
            const AtmosphereLight moon
            {
                .DirectionWorld = -light.Direction,
                .Illuminance = authoredIlluminance,
                .Earth = earth,
                .IsAutomatic = isAutomatic,
                .IsEnabled = true,
            };
            SetAtmosphereMoon(moon, atmosphere.Celestial);
            if (hasNightSky == false)
            {
                hasNightSky = TrySetEarthNightSky(properties, atmosphere.Celestial);
            }
        }
    }
    if (hasActiveLight == false)
    {
        return Fail(outError, QStringLiteral("Enable an Earth Sun or Earth Moon in the viewport Lights list."));
    }
    AuthoredLights = lights;
    Atmosphere = atmosphere;
    return true;
}

void RenderScene::ApplyEnvironment(const PreviewEnvironment& environment)
{
    if (environment.HasCalendar == true)
    {
        // Without an Earth light the sky keeps its authored light; the comparison reports that.
        QString error;
        static_cast<void>(TrySampleEarthTime(environment.UtcDays, error));
    }
    if (environment.HasWeather == true)
    {
        Rain = environment.Rain;
        FoliageWind = environment.FoliageWind;
    }
    if (environment.HasWeather == true && Atmosphere.IsEnabled == true && Atmosphere.Clouds.Weather.IsEnabled == true)
    {
        static_cast<void>(first_person::TryApplyPlayableClouds(environment.CloudDeck,
                                                               environment.CloudDisplacementWorld,
                                                               Atmosphere));
    }
}

bool RenderScene::DescribeSavedView(uint32 width,
                                    uint32 height,
                                    bool shouldUseConventionalDepth,
                                    rr::ViewDescription& outView,
                                    QString& outError) const
{
    EditorCameraController camera;
    if (HasStartView == false ||
        camera.TrySetLookAt(
            StartView.EyeWorld,
            StartView.TargetWorld,
            StartView.UpWorld,
            ComputeStartViewFov(StartView, static_cast<float32>(width) / static_cast<float32>(height))) == false)
    {
        return Fail(
            outError,
            QStringLiteral("Use View → Set start view from this view to save the camera before opening Time-lapse."));
    }
    const PreviewViewOptions options
    {
        .Width = width,
        .Height = height,
        .EditorCameraOrNull = &camera.GetSample(),
        .ShouldUseConventionalDepth = shouldUseConventionalDepth,
    };
    return View(options, outView, outError);
}

float64 RenderScene::MeterDirectionalIlluminance(math::Vector3 upWorld) const noexcept
{
    // ITU-R BT.709 relative luminance of a display-linear light colour.
    constexpr math::Vector3 LUMINANCE_WEIGHTS{0.2126F, 0.7152F, 0.0722F};
    float64 illuminance = 0;
    for (uint32 i = 0; i < AuthoredLights.Count; ++i)
    {
        const rr::DirectLight& light = AuthoredLights.Lights[i];
        if (light.Kind != rr::LightKind::Directional ||
            (Atmosphere.IsEnabled == true && light.SourceId == Atmosphere.SunSourceId))
        {
            continue;
        }
        math::Vector3 towardLightWorld;
        if (math::TryNormalize(-light.Direction, towardLightWorld) != math::MathStatus::Success)
        {
            continue;
        }
        const float32 cosine = math::Dot(towardLightWorld, upWorld);
        if (cosine > 0)
        {
            illuminance += static_cast<float64>(math::Dot(light.Color, LUMINANCE_WEIGHTS) * light.Intensity * cosine);
        }
    }
    return illuminance;
}

bool RenderScene::IsFixtureGlowDark(const QString& entityId) const noexcept
{
    const QHash<QString, uint64>::const_iterator link = FixtureGlowLights.constFind(entityId);
    if (link == FixtureGlowLights.constEnd())
    {
        return false;
    }
    for (uint32 index = 0; index < AuthoredLights.Count; ++index)
    {
        if (AuthoredLights.Lights[index].SourceId == link.value())
        {
            return AuthoredLights.Lights[index].Intensity <= 0;
        }
    }
    return true;
}

bool RenderScene::ShouldUseEmptyWorldView() const noexcept
{
    return GroomOrNull == nullptr && Identity.isEmpty() == false && Objects.isEmpty() == true &&
           Voxels.isEmpty() == true && DistanceFields.isEmpty() == true && Detector.IsPresent() == false &&
           AnalyticSurfaces.isEmpty() == true && Atmosphere.IsEnabled == false && AtmosphereStatus.isEmpty() == true;
}
QHash<QString, math::Aabb3> CollectSceneObjectBounds(const RenderScene& scene)
{
    QHash<QString, math::Aabb3> objectBounds;
    QVector<math::Aabb3> meshBounds(scene.Meshes.size(), math::EmptyAabb3());
    QVector<bool> isMeshMeasured(scene.Meshes.size(), false);
    QVector<bool> isMeshValid(scene.Meshes.size(), false);
    const auto include = [](math::Aabb3& inoutBounds, math::Vector3 point) {
        inoutBounds.Min = {math::Min(inoutBounds.Min.X, point.X),
                           math::Min(inoutBounds.Min.Y, point.Y),
                           math::Min(inoutBounds.Min.Z, point.Z)};
        inoutBounds.Max = {math::Max(inoutBounds.Max.X, point.X),
                           math::Max(inoutBounds.Max.Y, point.Y),
                           math::Max(inoutBounds.Max.Z, point.Z)};
    };
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size() || object.Id.isEmpty() == true)
        {
            continue;
        }
        if (isMeshMeasured[object.Mesh] == false)
        {
            isMeshMeasured[object.Mesh] = true;
            const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(scene, object.Mesh);
            math::Aabb3 bounds = math::EmptyAabb3();
            bool isValid = positions.GetSize() != 0;
            for (usize i = 0; i < positions.GetSize(); ++i)
            {
                isValid = isValid == true && math::IsFinite(positions[i]) == true;
                include(bounds, positions[i]);
            }
            meshBounds[object.Mesh] = bounds;
            isMeshValid[object.Mesh] = isValid;
        }
        if (isMeshValid[object.Mesh] == false)
        {
            continue;
        }
        const math::Aabb3& boundsMesh = meshBounds[object.Mesh];
        math::Aabb3 boundsWorld = math::EmptyAabb3();
        bool isFinite = true;
        for (usize corner = 0; corner < AABB_CORNER_COUNT; ++corner)
        {
            const math::Vector3 cornerMesh{(corner & 1U) != 0 ? boundsMesh.Max.X : boundsMesh.Min.X,
                                           (corner & 2U) != 0 ? boundsMesh.Max.Y : boundsMesh.Min.Y,
                                           (corner & 4U) != 0 ? boundsMesh.Max.Z : boundsMesh.Min.Z};
            const math::Vector3 cornerWorld = math::TransformPoint(object.Transform, cornerMesh);
            isFinite = isFinite == true && math::IsFinite(cornerWorld) == true;
            include(boundsWorld, cornerWorld);
        }
        if (isFinite == false)
        {
            continue;
        }
        const QHash<QString, math::Aabb3>::iterator existing = objectBounds.find(object.Id);
        if (existing == objectBounds.end())
        {
            objectBounds.insert(object.Id, boundsWorld);
            continue;
        }
        include(existing.value(), boundsWorld.Min);
        include(existing.value(), boundsWorld.Max);
    }
    return objectBounds;
}

bool RenderScene::TryGetBounds(const QString& id, math::Aabb3& outBoundsWorld) const noexcept
{
    math::Aabb3 candidate = math::EmptyAabb3();
    bool hasPoint = false;
    if (id.isEmpty() == true && GroomOrNull != nullptr)
    {
        candidate = GroomOrNull->BoundsWorld;
        hasPoint = true;
    }
    if (Definition != nullptr && Definition->Meshes.GetSize() != static_cast<usize>(Meshes.size()))
    {
        return false;
    }
    for (const PreviewObject& object : Objects)
    {
        if (id.isEmpty() == false && object.Id != id)
        {
            continue;
        }
        if (object.Mesh < 0 || object.Mesh >= Meshes.size())
        {
            return false;
        }
        const BorrowedView<const math::Vector3> positions = GetMeshPositions(*this, object.Mesh);
        for (usize i = 0; i < positions.GetSize(); ++i)
        {
            const math::Vector3 positionMesh = positions[i];
            const math::Vector3 positionWorld = math::TransformPoint(object.Transform, positionMesh);
            if (math::IsFinite(positionWorld) == false)
            {
                return false;
            }
            candidate.Min = {math::Min(candidate.Min.X, positionWorld.X),
                             math::Min(candidate.Min.Y, positionWorld.Y),
                             math::Min(candidate.Min.Z, positionWorld.Z)};
            candidate.Max = {math::Max(candidate.Max.X, positionWorld.X),
                             math::Max(candidate.Max.Y, positionWorld.Y),
                             math::Max(candidate.Max.Z, positionWorld.Z)};
            hasPoint = true;
        }
    }
    for (const PreviewVoxel& voxel : Voxels)
    {
        if (id.isEmpty() == false && voxel.Id != id)
        {
            continue;
        }
        const rr::VoxelCoordinates size = voxel.Asset->GetSize();
        const float32 edge = static_cast<float32>(voxel.Asset->GetCellSize());
        const math::Vector3 extent = {static_cast<float32>(size[0]) * edge,
                                      static_cast<float32>(size[1]) * edge,
                                      static_cast<float32>(size[2]) * edge};
        for (const float32 x : {0.0F, extent.X})
        {
            for (const float32 y : {0.0F, extent.Y})
            {
                for (const float32 z : {0.0F, extent.Z})
                {
                    const math::Vector3 point = math::TransformPoint(voxel.Instance.ObjectToWorld, {x, y, z});
                    if (math::IsFinite(point) == false)
                    {
                        return false;
                    }
                    candidate.Min = {math::Min(candidate.Min.X, point.X),
                                     math::Min(candidate.Min.Y, point.Y),
                                     math::Min(candidate.Min.Z, point.Z)};
                    candidate.Max = {math::Max(candidate.Max.X, point.X),
                                     math::Max(candidate.Max.Y, point.Y),
                                     math::Max(candidate.Max.Z, point.Z)};
                    hasPoint = true;
                }
            }
        }
    }
    for (const PreviewField& field : DistanceFields)
    {
        if (id.isEmpty() == false && field.Id != id)
        {
            continue;
        }
        const math::Vector3 extent = rr::GetBoundedFieldExtent(field.Instance);
        math::Aabb3 boundsWorld;
        if (math::TryTransformAabb(field.Instance.FieldToWorld, {-extent, extent}, boundsWorld) !=
            math::MathStatus::Success)
        {
            return false;
        }
        candidate = math::Merge(candidate, boundsWorld);
        hasPoint = true;
    }
    if (Detector.IsPresent() == true && (id.isEmpty() == true || Detector.Id == id))
    {
        const rr::VirtualDetector& window = Detector.Detector;
        for (const float32 across : {-0.5F * window.WidthWorld, 0.5F * window.WidthWorld})
        {
            for (const float32 along : {-0.5F * window.HeightWorld, 0.5F * window.HeightWorld})
            {
                const math::Vector3 cornerWorld =
                    window.CenterWorld + window.AxisXWorld * across + window.AxisYWorld * along;
                candidate.Min = {math::Min(candidate.Min.X, cornerWorld.X),
                                 math::Min(candidate.Min.Y, cornerWorld.Y),
                                 math::Min(candidate.Min.Z, cornerWorld.Z)};
                candidate.Max = {math::Max(candidate.Max.X, cornerWorld.X),
                                 math::Max(candidate.Max.Y, cornerWorld.Y),
                                 math::Max(candidate.Max.Z, cornerWorld.Z)};
                hasPoint = true;
            }
        }
    }
    for (const PreviewAnalyticSurface& surface : AnalyticSurfaces)
    {
        if (surface.Kind != rr::AnalyticSurfaceKind::Sphere || (id.isEmpty() == false && surface.Id != id))
        {
            continue;
        }
        // An affine image of the unit sphere reaches, along each world axis, the length of that row of the map.
        const math::Vector3& columnX = surface.ShapeToWorld.Columns[0];
        const math::Vector3& columnY = surface.ShapeToWorld.Columns[1];
        const math::Vector3& columnZ = surface.ShapeToWorld.Columns[2];
        const math::Vector3 extentWorld{math::Length(math::Vector3{columnX.X, columnY.X, columnZ.X}),
                                        math::Length(math::Vector3{columnX.Y, columnY.Y, columnZ.Y}),
                                        math::Length(math::Vector3{columnX.Z, columnY.Z, columnZ.Z})};
        const math::Vector3 lowWorld = surface.ShapeToWorld.Translation - extentWorld;
        const math::Vector3 highWorld = surface.ShapeToWorld.Translation + extentWorld;
        candidate.Min = {math::Min(candidate.Min.X, lowWorld.X),
                         math::Min(candidate.Min.Y, lowWorld.Y),
                         math::Min(candidate.Min.Z, lowWorld.Z)};
        candidate.Max = {math::Max(candidate.Max.X, highWorld.X),
                         math::Max(candidate.Max.Y, highWorld.Y),
                         math::Max(candidate.Max.Z, highWorld.Z)};
        hasPoint = true;
    }
    if (hasPoint == false)
    {
        return false;
    }
    outBoundsWorld = candidate;
    return true;
}
bool RenderScene::View(const PreviewViewOptions& options, rr::ViewDescription& outView, QString& outError) const
{
    const int32 selected = options.Camera;
    const float32 yaw = options.OrbitDegrees.X;
    const float32 pitch = options.OrbitDegrees.Y;
    const float32 distance = options.Distance;
    const uint32 width = options.Width;
    const uint32 height = options.Height;
    const bool isReference = options.Reference;
    const math::Vector3* orbitCenterOrNull = options.OrbitCenter;
    const float32 orbitRadius = options.OrbitRadius;
    rr::ViewMapping mapping;
    rr::ProjectionDescription projection;
    math::Vector3 position;
    math::Vector3 forward;
    if (selected < -1 || selected >= Cameras.size() ||
        rr::ResolveViewMapping({static_cast<float32>(width), static_cast<float32>(height), rr::ScreenFit::Stretch},
                               {0, 0, width, height},
                               width,
                               height,
                               mapping) != graphics::rhi::RasterStatus::Ready)
    {
        return Fail(outError, QStringLiteral("Camera selection or drawable dimensions are unavailable."));
    }
    if (selected == -1 && options.EditorCameraOrNull == nullptr)
    {
        const math::Vector3 center = orbitCenterOrNull == nullptr ? Center : *orbitCenterOrNull;
        const float32 radius = orbitCenterOrNull == nullptr ? Radius : orbitRadius;
        if (math::IsFinite(yaw) == false || math::IsFinite(pitch) == false || math::IsFinite(distance) == false ||
            distance <= 0 || distance > 10000000 || pitch < -89.9F || pitch > 89.9F)
        {
            return Fail(outError, QStringLiteral("Editor orbit is outside its safe navigation range."));
        }
        const float32 y = math::DegreesToRadians(yaw);
        const float32 p = math::DegreesToRadians(pitch);
        position =
            center + math::Vector3{math::Sin(y) * math::Cos(p), math::Sin(p), math::Cos(y) * math::Cos(p)} * distance;
        if (math::TryLookAt(position, center, {0, 1, 0}, projection.WorldToView) != math::MathStatus::Success ||
            math::TryNormalize(center - position, forward) != math::MathStatus::Success)
        {
            return Fail(outError, QStringLiteral("Editor orbit cannot produce a valid view."));
        }
        projection.Kind = rr::ProjectionKind::PerspectiveInfinite;
        projection.Near = math::Max(0.000001F, radius * 0.001F);
    }
    else
    {
        const camera::CameraSample& sample = selected == -1 ? *options.EditorCameraOrNull : Cameras[selected].Sample;
        if (camera::ValidateCameraSample(sample) != camera::CameraStatus::Success)
        {
            return Fail(outError, QStringLiteral("Editor camera publication is invalid."));
        }
        math::TransformTRS pose;
        if (math::TryMakeRelative(sample.Pose.Position, {}, 10000000.0, pose.Translation) != math::MathStatus::Success)
        {
            return Fail(outError, QStringLiteral("Camera position exceeds the renderer's origin-zero range."));
        }
        pose.Rotation = sample.Pose.Orientation;
        math::Affine3 inverse;
        if (math::TryInverse(math::ToAffine3(pose), inverse) != math::MathStatus::Success)
        {
            return Fail(outError, QStringLiteral("Authored camera pose cannot be inverted."));
        }
        projection.WorldToView = math::ToMatrix4(inverse);
        projection.Kind = sample.Lens.Projection == camera::CameraProjection::PerspectiveFinite
                              ? rr::ProjectionKind::Perspective
                          : sample.Lens.Projection == camera::CameraProjection::PerspectiveInfinite
                              ? rr::ProjectionKind::PerspectiveInfinite
                              : rr::ProjectionKind::Orthographic;
        projection.VerticalFovRadians = sample.Lens.VerticalFov;
        projection.OrthographicHeight =
            math::Max(sample.Lens.VerticalSpan,
                      sample.Lens.MinimumVisibleWidth * static_cast<float32>(height) / static_cast<float32>(width));
        projection.Near = sample.Lens.NearPlane;
        projection.Far = sample.Lens.FarPlane;
        position = pose.Translation;
        forward = math::Rotate(pose.Rotation, {0, 0, -1});
    }
    const bool shouldUseFiniteFar = options.ShouldUseFiniteFar == true || options.ShouldUseConventionalDepth == true;
    if (shouldUseFiniteFar == true && projection.Kind == rr::ProjectionKind::PerspectiveInfinite)
    {
        // The conventional flip is exact only for a finite projection, and the render graph admits only finite
        // ones, so bound the far plane by the farthest corner of the World's geometry from this camera.
        math::Aabb3 boundsWorld;
        if (options.BoundsWorldOrNull != nullptr)
        {
            boundsWorld = *options.BoundsWorldOrNull;
        }
        else if (TryGetBounds({}, boundsWorld) == false)
        {
            // A sky-only World (loaded, no objects, an Atmosphere request) has no geometry to
            // bound, and neither has one of unbounded analytic planes. The existing minimum far
            // distance admits its camera rays and the editor's depth-tested grid. Any other scene
            // without bounds, including one never loaded, keeps the documented failure.
            const bool isUnboundedWorld = Identity.isEmpty() == false && Objects.isEmpty() == true &&
                                          (Atmosphere.IsEnabled == true || AtmosphereStatus.isEmpty() == false ||
                                           AnalyticSurfaces.isEmpty() == false);
            if (isUnboundedWorld == false)
            {
                return Fail(outError,
                            QStringLiteral("The World has no finite geometry bounds for a finite projection."));
            }
            boundsWorld = {position, position};
        }
        float32 farthest = 0;
        for (usize corner = 0; corner < AABB_CORNER_COUNT; ++corner)
        {
            const math::Vector3 cornerWorld{(corner & 1U) != 0 ? boundsWorld.Max.X : boundsWorld.Min.X,
                                            (corner & 2U) != 0 ? boundsWorld.Max.Y : boundsWorld.Min.Y,
                                            (corner & 4U) != 0 ? boundsWorld.Max.Z : boundsWorld.Min.Z};
            farthest = math::Max(farthest, math::Length(cornerWorld - position));
        }
        projection.Kind = rr::ProjectionKind::Perspective;
        projection.Far = math::Max(farthest * FINITE_FAR_MARGIN, projection.Near * MIN_FAR_TO_NEAR);
    }
    rr::ViewDescription view;
    if (rr::BuildViewDescription(projection, mapping, view) != graphics::rhi::RasterStatus::Ready)
    {
        return Fail(outError, QStringLiteral("Camera lens cannot be represented by the renderer."));
    }
    if (options.ShouldUseConventionalDepth == true)
    {
        ConvertToConventionalDepth(view);
    }
    view.CameraPosition = position;
    view.CameraForward = forward;
    view.OrthographicCamera = projection.Kind == rr::ProjectionKind::Orthographic;
    view.Reference = isReference;
    view.EnableLod = isReference == false;
    view.LodWidth = width;
    view.LodHeight = height;
    outView = foundation::Move(view);
    outError.clear();
    return true;
}
namespace
{
void WriteSourceMaterialExtension(QDataStream& inoutStream, const resources::SceneMaterial& material, uint32 version)
{
    inoutStream << material.SourceIdentity << static_cast<uint32>(material.Name.View().size());
    inoutStream.writeRawData(material.Name.View().data(), static_cast<int32>(material.Name.View().size()));
    for (usize byte = material.Name.View().size(); byte < content::scene_format::MAX_MATERIAL_NAME_BYTES; ++byte)
    {
        inoutStream << uint8{0};
    }
    inoutStream << static_cast<uint32>(material.Scattering.Model);
    const math::Vector3 reflectance = material.HasSourceMaterial == true                      ? material.Reflectance
                                      : material.Texture == content::scene_format::NO_TEXTURE ? math::Vector3{}
                                                                                              : math::Vector3{1, 1, 1};
    inoutStream << reflectance.X << reflectance.Y << reflectance.Z;
    for (const float32 value : material.Scattering.Eta)
    {
        inoutStream << value;
    }
    for (const float32 value : material.Scattering.K)
    {
        inoutStream << value;
    }
    inoutStream << material.Scattering.AlphaU << material.Scattering.AlphaV << material.Scattering.CoatingEta
                << material.Scattering.CoatingThickness;
    // LUSCN v11 follows a program material's extension with its fixed-width program record. The bundle version
    // already admits programs (GetMaterialModelBundleVersion), so omitting the record breaks the decode.
    if (material.Scattering.Model == content::scene_format::MaterialModel::Program)
    {
        content::scene_format::MaterialProgramBytes program{};
        content::scene_format::EncodeMaterialProgram(material.Program, program);
        inoutStream.writeRawData(reinterpret_cast<const char*>(program.GetData()),
                                 static_cast<int32>(program.GetSize()));
    }
    // LUSCN v19 follows every rough conductor's extension with its measured index spectrum record.
    if (content::scene_format::HasConductorSpectrumRecord(version, material.Scattering.Model) == true)
    {
        inoutStream << static_cast<uint32>(material.Scattering.IndexSpectrum);
    }
    if (version >= content::scene_format::VERSION_20)
    {
        inoutStream << material.CliffRepeatMetres;
    }
    if (content::scene_format::HasTerrainLayerMaps(version) == true)
    {
        inoutStream << material.TerrainColorAtlas << material.TerrainSurfaceAtlas << material.TerrainControl;
    }
}
} // namespace

namespace
{
/// Merge's composition; loadedOrNull, when it carries a decoded definition, is the LoadCooked result of cooked.
bool ComposeWorldScene(const RenderScene& authored,
                       const QByteArray& cooked,
                       const QJsonObject& level,
                       const RenderScene* loadedOrNull,
                       QByteArray* encodedOrNull,
                       RenderScene& outScene,
                       QString& outError,
                       const QJsonObject& revisions)
{
    QString& error = outError;
    RenderScene& output = outScene;
    // A loaded scene decoded from these cooked bytes stands in for decoding them again.
    const bool hasLoaded = loadedOrNull != nullptr && loadedOrNull->Definition != nullptr;
    // Only an encoded packet needs the analytic surfaces written into it: the snapshot already carries them.
    const bool hasAnalyticToEncode = encodedOrNull != nullptr && authored.AnalyticSurfaces.isEmpty() == false;
    if (authored.Objects.isEmpty() == true && authored.AuthoredLights.Count == 0 &&
        (cooked.isEmpty() == true || hasAnalyticToEncode == false))
    {
        if (cooked.isEmpty() == false)
        {
            // No authored geometry or lights to compose, but the World's bindings, cameras and luminaires still apply.
            RenderScene candidate;
            if (hasLoaded == true)
            {
                candidate = *loadedOrNull;
            }
            else if (RenderScene::LoadCooked(cooked, level, candidate, error, revisions) == false)
            {
                return false;
            }
            AdoptAuthoredScene(authored, candidate);
            if (encodedOrNull != nullptr)
            {
                *encodedOrNull = cooked;
            }
            output = foundation::Move(candidate);
            return true;
        }
        if (encodedOrNull != nullptr)
        {
            encodedOrNull->clear();
        }
        // A cooked packet needs a mesh, so a World of only analytic surfaces, grids, fields and a detector previews
        // without one.
        const bool isEmpty = authored.AnalyticSurfaces.isEmpty() == true && authored.Voxels.isEmpty() == true &&
                             authored.DistanceFields.isEmpty() == true && authored.Detector.IsPresent() == false;
        RenderScene uncooked = isEmpty == true ? RenderScene{} : authored;
        output = foundation::Move(uncooked);
        error.clear();
        return true;
    }
    // Shares the loaded scene's immutable decode; output may alias the loaded scene and is replaced only at the end.
    foundation::SharedPtr<const resources::SceneDefinition> loadedDefinition;
    resources::SceneDefinition decoded;
    if (hasLoaded == true && cooked.isEmpty() == false)
    {
        loadedDefinition = loadedOrNull->Definition;
    }
    else if (cooked.isEmpty() == false &&
             resources::SceneDefinition::Decode(reinterpret_cast<const uint8*>(cooked.constData()),
                                                static_cast<usize>(cooked.size()),
                                                decoded) != resources::Status::Ok)
    {
        return Fail(error, QStringLiteral("Invalid imported scene during World composition."));
    }
    const resources::SceneDefinition& imported = loadedDefinition != nullptr ? *loadedDefinition : decoded;
    if (imported.FoliageSets.IsEmpty() == false)
    {
        return Fail(error,
                    QStringLiteral("The imported scene already has foliage. Paint it on World terrain instead."));
    }
    if (imported.AnalyticSurfaces.IsEmpty() == false)
    {
        return Fail(error,
                    QStringLiteral("The imported scene already has analytic surfaces. Author them in the World."));
    }
    const usize meshCount = imported.Meshes.GetSize() +
                            (authored.Objects.isEmpty() == true ? 0 : static_cast<usize>(authored.Meshes.size()));
    // Plant parts share a few surfaces, so each distinct one becomes one material and texture after all others.
    QList<int32> foliageSurfaces;
    for (const PreviewFoliagePart& part : authored.FoliageParts)
    {
        if (foliageSurfaces.contains(part.Draw.Surface) == false)
        {
            foliageSurfaces.append(part.Draw.Surface);
        }
    }
    const usize foliageMaterialBase = imported.Materials.GetSize() + static_cast<usize>(authored.Objects.size()) +
                                      static_cast<usize>(authored.AnalyticSurfaces.size());
    const usize materialCount = foliageMaterialBase + static_cast<usize>(foliageSurfaces.size());
    // Layered terrain images, three per layered object, and human surface maps follow the objects' base textures in
    // object order, then the plant textures.
    QList<int32> sharedTextures;
    for (const PreviewObject& object : authored.Objects)
    {
        if (object.Surface >= 0 && object.Surface < authored.Surfaces.size() &&
            authored.Surfaces[object.Surface].TerrainControl >= 0)
        {
            const PreviewSurface& surface = authored.Surfaces[object.Surface];
            sharedTextures.append({surface.TerrainColorAtlas, surface.TerrainSurfaceAtlas, surface.TerrainControl});
        }
        if (object.IsHumanPart == true && authored.Surfaces[object.Surface].SurfaceTexture >= 0)
        {
            sharedTextures.append(authored.Surfaces[object.Surface].SurfaceTexture);
        }
    }
    const usize foliageTextureBase = imported.Textures.GetSize() + static_cast<usize>(authored.Objects.size()) +
                                     static_cast<usize>(sharedTextures.size());
    for (const int32 surface : foliageSurfaces)
    {
        sharedTextures.append(authored.Surfaces[surface].Texture);
    }
    const usize textureCount = foliageTextureBase + static_cast<usize>(foliageSurfaces.size());
    const usize objectCount = imported.Objects.GetSize() + static_cast<usize>(authored.Objects.size());
    const format::BundleLimits& limits = format::ASSEMBLED_IMPORT_LIMITS;
    if (meshCount > limits.Meshes || materialCount > limits.Materials || textureCount > limits.Textures ||
        objectCount > limits.Objects)
    {
        return Fail(error,
                    QStringLiteral("Combined World exceeds 256 meshes, materials or textures or 1024 visible "
                                   "instances."));
    }
    QByteArray bytes;
    // The composed bundle is about the imported one plus the authored records: reserve it so streaming hundreds of
    // megabytes of texels and vertices does not reallocate the partial bundle.
    bytes.reserve(cooked.size());
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream.writeRawData(format::MAGIC.data(), static_cast<int32>(format::MAGIC.size()));
    uint32 version = format::VERSION_7;
    for (const resources::SceneMaterial& material : imported.Materials)
    {
        version = math::Max(version, format::GetMaterialScatteringBundleVersion(material.Scattering));
        if (material.CliffRepeatMetres > 0)
        {
            version = math::Max(version, format::VERSION_20);
        }
        if (material.IsEmissionDisplayOnly == true)
        {
            version = math::Max(version, format::VERSION_18);
        }
        if (material.TerrainControl != format::NO_TEXTURE)
        {
            version = math::Max(version, format::VERSION_22);
        }
    }
    if (authored.AnalyticSurfaces.isEmpty() == false)
    {
        version = math::Max(version, format::VERSION_21);
    }
    if (HasTerrainLayers(authored) == true)
    {
        version = math::Max(version, format::VERSION_22);
    }
    for (const PreviewObject& object : authored.Objects)
    {
        if (object.IsHumanPart == true)
        {
            version =
                math::Max(version,
                          format::GetMaterialScatteringBundleVersion(authored.Surfaces[object.Surface].Scattering));
        }
    }
    if (authored.FoliageParts.isEmpty() == false)
    {
        version = math::Max(version, format::VERSION_24);
    }
    for (const PreviewAnalyticSurface& surface : authored.AnalyticSurfaces)
    {
        if (surface.Kind == rr::AnalyticSurfaceKind::HalfPlane)
        {
            version = math::Max(version, format::VERSION_23);
        }
        if (surface.Kind == rr::AnalyticSurfaceKind::PlanarMask)
        {
            version = math::Max(version, surface.Mask.SegmentCount != 0 ? format::VERSION_26 : format::VERSION_25);
        }
    }
    stream << version << static_cast<uint32>(meshCount) << static_cast<uint32>(materialCount)
           << static_cast<uint32>(textureCount) << static_cast<uint32>(objectCount);
    const auto camera = level.value(QStringLiteral("camera")).toObject();
    for (const auto& key : {QStringLiteral("eye"), QStringLiteral("target"), QStringLiteral("up")})
    {
        for (const auto n : camera.value(key).toArray())
        {
            stream << static_cast<float32>(n.toDouble());
        }
    }
    stream << static_cast<float32>(camera.value(QStringLiteral("fov")).toDouble());
    for (const auto& texture : imported.Textures)
    {
        stream << texture.Width << texture.Height << static_cast<uint32>(texture.Pixels.GetSize());
        stream.writeRawData(reinterpret_cast<const char*>(texture.Pixels.GetData()),
                            static_cast<int32>(texture.Pixels.GetSize()));
    }
    // The reference profile has no base-color multiplier. Bake the validated
    // schema tint into transient sRGB pixels; durable source assets stay intact.
    for (const auto& object : authored.Objects)
    {
        QImage image = object.Texture < 0 ? QImage(1, 1, QImage::Format_RGBA8888)
                                          : authored.Textures[object.Texture].Pixels.copy();
        if (image.isNull())
        {
            return Fail(error, QStringLiteral("World texture allocation failed."));
        }
        if (object.Texture < 0)
        {
            image.fill(Qt::white);
        }
        for (int32 y = 0; y < image.height(); ++y)
        {
            auto* pixels = image.scanLine(y);
            for (int32 x = 0; x < image.width(); ++x)
            {
                const math::Vector4 resolvedTint = object.HasGeneratedSurface() == true && object.Surface >= 0 &&
                                                           object.Surface < authored.Surfaces.size()
                                                       ? authored.Surfaces[object.Surface].Tint
                                                       : object.Tint;
                const float32 tint[COLOR_CHANNELS]{resolvedTint.X, resolvedTint.Y, resolvedTint.Z};
                for (int32 channel = 0; channel < 3; ++channel)
                {
                    const auto linear = math::DecodeSrgb(static_cast<float32>(pixels[x * 4 + channel]) / 255.0F);
                    pixels[x * 4 + channel] = static_cast<uint8>(
                        math::Floor(static_cast<float64>(math::EncodeSrgb(linear * tint[channel])) * 255.0 + .5));
                }
            }
        }
        stream << static_cast<uint32>(image.width()) << static_cast<uint32>(image.height())
               << static_cast<uint32>(image.width() * image.height() * 4);
        const int32 rowBytes = image.width() * 4; // Preview textures are bounded to 2048 pixels per axis.
        for (int32 y = 0; y < image.height(); ++y)
        {
            stream.writeRawData(reinterpret_cast<const char*>(image.constScanLine(y)), rowBytes);
        }
    }
    for (const int32 index : sharedTextures)
    {
        const QImage& image = authored.Textures[index].Pixels;
        LUDUS_REQUIRE(image.format() == QImage::Format_RGBA8888 &&
                      image.bytesPerLine() ==
                          static_cast<qsizetype>(image.width()) * static_cast<qsizetype>(format::TEXEL_BYTES));
        stream << static_cast<uint32>(image.width()) << static_cast<uint32>(image.height())
               << static_cast<uint32>(image.sizeInBytes());
        stream.writeRawData(reinterpret_cast<const char*>(image.constBits()), static_cast<int32>(image.sizeInBytes()));
    }
    for (const resources::SceneMaterial& material : imported.Materials)
    {
        stream << material.Texture << uint32{material.Repeat ? 1U : 0U} << material.Metallic << material.Roughness
               << material.Emission.X << material.Emission.Y << material.Emission.Z;
        const uint32 flags = (material.IsEmissionTwoSided == true ? format::EMISSION_TWO_SIDED : 0U) |
                             (material.HasEmissionPower == true ? format::EMISSION_HAS_POWER : 0U) |
                             (material.IsEmissionDisplayOnly == true ? format::EMISSION_DISPLAY_ONLY : 0U);
        stream << flags;
        WriteLittleEndianUint64(stream, material.AreaSourceId);
        stream << material.EmissionPower
               << (material.IsAlphaMasked == true ? format::ALPHA_MASKED : format::ALPHA_OPAQUE)
               << (material.IsAlphaMasked == true ? material.AlphaCutoff : float32{0}) << material.SurfaceTexture
               << material.EmissionTexture << material.NormalScale;
        WriteSourceMaterialExtension(stream, material, version);
    }
    uint32 nextLayerTexture =
        static_cast<uint32>(imported.Textures.GetSize()) + static_cast<uint32>(authored.Objects.size());
    for (int32 i = 0; i < authored.Objects.size(); ++i)
    {
        // A surface holds the response of textured and generated objects; a tint-only object holds its own.
        const PreviewObject& object = authored.Objects[i];
        const bool hasSurface = object.Surface >= 0 && object.Surface < authored.Surfaces.size();
        const float32 roughness = hasSurface == true ? authored.Surfaces[object.Surface].Roughness : object.Roughness;
        const float32 metallic = hasSurface == true ? authored.Surfaces[object.Surface].Metallic : object.Metallic;
        const math::Vector3 emission = hasSurface == true && object.HasGeneratedSurface() == true
                                           ? authored.Surfaces[object.Surface].Emission
                                           : math::Vector3{};
        stream << static_cast<uint32>(imported.Textures.GetSize() + static_cast<usize>(i)) << uint32{0} << metallic
               << roughness << emission.X << emission.Y << emission.Z << uint32{0};
        WriteLittleEndianUint64(stream, 0);
        const PreviewSurface human = object.IsHumanPart == true ? authored.Surfaces[object.Surface] : PreviewSurface{};
        const uint32 surfaceMap = human.SurfaceTexture >= 0 ? nextLayerTexture++ : format::NO_TEXTURE;
        stream << float32{0} << (human.IsAlphaMasked == true ? format::ALPHA_MASKED : format::ALPHA_OPAQUE)
               << human.AlphaCutoff << surfaceMap << format::NO_TEXTURE << human.NormalScale;
        resources::SceneMaterial material;
        material.HasSourceMaterial = true;
        material.Reflectance = {1, 1, 1};
        material.Scattering = human.Scattering;
        if (object.IsGeneratedAperture == true)
        {
            material.Scattering.Model = format::MaterialModel::Diffuse;
        }
        if (object.Surface >= 0 && object.Surface < authored.Surfaces.size() &&
            authored.Surfaces[object.Surface].TerrainControl >= 0)
        {
            material.TerrainColorAtlas = nextLayerTexture++;
            material.TerrainSurfaceAtlas = nextLayerTexture++;
            material.TerrainControl = nextLayerTexture++;
        }
        WriteSourceMaterialExtension(stream, material, version);
    }
    for (const PreviewAnalyticSurface& surface : authored.AnalyticSurfaces)
    {
        stream << format::NO_TEXTURE << uint32{0} << surface.Metallic << surface.Roughness << float32{0} << float32{0}
               << float32{0} << uint32{0};
        WriteLittleEndianUint64(stream, 0);
        stream << float32{0} << format::ALPHA_OPAQUE << float32{0} << format::NO_TEXTURE << format::NO_TEXTURE
               << float32{0};
        resources::SceneMaterial material;
        material.HasSourceMaterial = true;
        material.Reflectance = surface.BaseColor;
        WriteSourceMaterialExtension(stream, material, version);
    }
    for (qsizetype index = 0; index < foliageSurfaces.size(); ++index)
    {
        const PreviewSurface& surface = authored.Surfaces[foliageSurfaces[index]];
        stream << static_cast<uint32>(foliageTextureBase + static_cast<usize>(index)) << uint32{0} << surface.Metallic
               << surface.Roughness << float32{0} << float32{0} << float32{0} << uint32{0};
        WriteLittleEndianUint64(stream, 0);
        stream << float32{0} << (surface.IsAlphaMasked == true ? format::ALPHA_MASKED : format::ALPHA_OPAQUE)
               << (surface.IsAlphaMasked == true ? surface.AlphaCutoff : float32{0}) << format::NO_TEXTURE
               << format::NO_TEXTURE << float32{0};
        resources::SceneMaterial material;
        material.HasSourceMaterial = true;
        material.Reflectance = {1, 1, 1};
        WriteSourceMaterialExtension(stream, material, version);
    }
    usize vertexCount = 0;
    usize indexCount = 0;
    for (const resources::SceneMesh& mesh : imported.Meshes)
    {
        if (WriteSceneMesh(stream,
                           {mesh.Positions.GetData(), mesh.Positions.GetSize()},
                           {mesh.Normals.GetData(), mesh.Normals.GetSize()},
                           {mesh.Texcoords.GetData(), mesh.Texcoords.GetSize()},
                           {mesh.Tangents.GetData(), mesh.Tangents.GetSize()},
                           {mesh.Indices.GetData(), mesh.Indices.GetSize()},
                           vertexCount,
                           indexCount,
                           error) == false)
        {
            return false;
        }
    }
    if (authored.Objects.isEmpty() == false)
    {
        for (const PreviewMesh& mesh : authored.Meshes)
        {
            if (WriteSceneMesh(stream,
                               {mesh.Positions.constData(), static_cast<usize>(mesh.Positions.size())},
                               {mesh.Normals.constData(), static_cast<usize>(mesh.Normals.size())},
                               {mesh.Uvs.constData(), static_cast<usize>(mesh.Uvs.size())},
                               {},
                               {mesh.Indices.constData(), static_cast<usize>(mesh.Indices.size())},
                               vertexCount,
                               indexCount,
                               error) == false)
            {
                return false;
            }
        }
    }
    for (const resources::SceneObject& object : imported.Objects)
    {
        stream << object.Mesh << object.Material;
        for (const auto column : object.Transform.Columns)
        {
            stream << column.X << column.Y << column.Z;
        }
        stream << object.Transform.Translation.X << object.Transform.Translation.Y << object.Transform.Translation.Z;
        WriteLittleEndianUint64(stream, object.SourceId);
    }
    QJsonObject mergedLevel = level;
    QJsonArray objects = level.value(QStringLiteral("objects")).toArray();
    QHash<QString, math::Affine3> fixtureTransforms;
    if (authored.LightFixtures.isEmpty() == false)
    {
        if (objects.size() != static_cast<qsizetype>(imported.Objects.GetSize()))
        {
            return Fail(error, QStringLiteral("Assemble the imported mesh placements to resolve the fixture lights."));
        }
        for (qsizetype index = 0; index < objects.size(); ++index)
        {
            fixtureTransforms.insert(objects[index].toObject().value(QStringLiteral("id")).toString(),
                                     imported.Objects[static_cast<usize>(index)].Transform);
        }
    }
    for (int32 i = 0; i < authored.Objects.size(); ++i)
    {
        const PreviewObject& object = authored.Objects[i];
        stream << static_cast<uint32>(imported.Meshes.GetSize() + static_cast<usize>(object.Mesh))
               << static_cast<uint32>(imported.Materials.GetSize() + static_cast<usize>(i));
        for (const math::Vector3 column : object.Transform.Columns)
        {
            stream << column.X << column.Y << column.Z;
        }
        stream << object.Transform.Translation.X << object.Transform.Translation.Y << object.Transform.Translation.Z;
        const QString sourceKey = object.HasGeneratedSurface() == true ? authored.Meshes[object.Mesh].Id : object.Id;
        WriteLittleEndianUint64(stream, ComputeSourceId(sourceKey));
        objects.append(
            QJsonObject{{QStringLiteral("id"), object.Id},
                        {QStringLiteral("name"), object.Name},
                        {QStringLiteral("mesh"), QStringLiteral("preview/") + authored.Meshes[object.Mesh].Id},
                        {QStringLiteral("material"), QStringLiteral("preview/") + object.Id}});
    }
    const usize lightCount = imported.Lights.GetSize() + authored.AuthoredLights.Count;
    if (lightCount > format::MAX_LIGHTS)
    {
        return Fail(error, QStringLiteral("Combined authored lights exceed the scene capacity."));
    }
    stream << format::LIGHTING_PROFILE_REC709_PHOTOMETRIC << static_cast<uint32>(lightCount)
           << imported.Environment.Width << imported.Environment.Height << imported.Environment.Rgb.X
           << imported.Environment.Rgb.Y << imported.Environment.Rgb.Z;
    for (const resources::SceneLight& light : imported.Lights)
    {
        WriteLittleEndianUint64(stream, light.SourceId);
        stream << static_cast<uint32>(light.Kind) << uint32{light.IsEnabled == true ? format::LIGHT_ENABLED : 0}
               << light.IntensityRgb.X << light.IntensityRgb.Y << light.IntensityRgb.Z << light.PositionWorld.X
               << light.PositionWorld.Y << light.PositionWorld.Z << light.DirectionWorld.X << light.DirectionWorld.Y
               << light.DirectionWorld.Z << light.Range << light.InnerCos << light.OuterCos;
    }
    for (usize i = 0; i < authored.AuthoredLights.Count; ++i)
    {
        rr::DirectLight light = authored.AuthoredLights.Lights[i];
        const QString fixtureMesh = authored.LightFixtures.value(light.SourceId);
        if (fixtureMesh.isEmpty() == false)
        {
            const QHash<QString, math::Affine3>::const_iterator fixture = fixtureTransforms.constFind(fixtureMesh);
            if (fixture == fixtureTransforms.constEnd())
            {
                return Fail(error,
                            QStringLiteral("Restore the imported fixture mesh for “%1” or clear its assignment.")
                                .arg(authored.LightNames.value(light.SourceId)));
            }
            light.Position = math::TransformPoint(fixture.value(), light.Position);
            const math::Vector3 directionWorld = math::TransformVector(fixture.value(), light.Direction);
            if (math::TryNormalize(directionWorld, light.Direction) != math::MathStatus::Success)
            {
                return Fail(error,
                            QStringLiteral("Use a nondegenerate fixture transform for “%1”.")
                                .arg(authored.LightNames.value(light.SourceId)));
            }
        }
        const math::Vector3 rgb = light.Color * light.Intensity;
        WriteLittleEndianUint64(stream, light.SourceId);
        stream << static_cast<uint32>(light.Kind) << format::LIGHT_ENABLED << rgb.X << rgb.Y << rgb.Z
               << light.Position.X << light.Position.Y << light.Position.Z << light.Direction.X << light.Direction.Y
               << light.Direction.Z << light.Range << light.InnerCos << light.OuterCos;
    }
    for (const math::Vector3 pixel : imported.Environment.Pixels)
    {
        stream << pixel.X << pixel.Y << pixel.Z;
    }
    if (format::HasAnalyticSurfaces(version) == true)
    {
        stream << static_cast<uint32>(authored.AnalyticSurfaces.size());
        usize material = imported.Materials.GetSize() + static_cast<usize>(authored.Objects.size());
        for (const PreviewAnalyticSurface& surface : authored.AnalyticSurfaces)
        {
            WriteLittleEndianUint64(stream, surface.SourceId);
            stream << EncodeAnalyticKind(surface.Kind) << static_cast<uint32>(material);
            ++material;
            for (const math::Vector3 column : surface.ShapeToWorld.Columns)
            {
                stream << column.X << column.Y << column.Z;
            }
            const math::Vector3 translation = surface.ShapeToWorld.Translation;
            stream << translation.X << translation.Y << translation.Z;
        }
        for (const PreviewAnalyticSurface& surface : authored.AnalyticSurfaces)
        {
            if (surface.Kind != rr::AnalyticSurfaceKind::PlanarMask)
            {
                continue;
            }
            if (surface.Mask.SegmentCount != 0)
            {
                stream << uint32{0} << uint32{surface.Mask.IsOccupiedAtInfinity} << surface.Mask.SegmentCount;
                for (uint32 index = 0; index < surface.Mask.SegmentCount; ++index)
                {
                    const format::PlanarMaskSegment& edge = surface.Mask.Segments[index];
                    stream << edge.BeginU << edge.BeginV << edge.EndU << edge.EndV;
                }
                continue;
            }
            // format::PlanarMaskRecord; an end that the mask does not have is zero.
            stream << surface.Mask.OpeningCount << surface.Mask.Flags;
            for (uint32 opening = 0; opening < format::MAX_PLANAR_MASK_OPENINGS; ++opening)
            {
                const bool isUsed = opening < surface.Mask.OpeningCount;
                const rr::PlanarMaskOpening& ends = surface.Mask.Openings[opening];
                const bool hasBegin = isUsed == true && format::HasPlanarMaskBegin(surface.Mask, opening) == true;
                const bool hasEnd = isUsed == true && format::HasPlanarMaskEnd(surface.Mask, opening) == true;
                stream << (hasBegin == true ? ends.BeginLocal : 0.0F) << (hasEnd == true ? ends.EndLocal : 0.0F);
            }
        }
    }
    if (format::HasFoliage(version) == true)
    {
        stream << static_cast<uint32>(authored.FoliageSets.size()) << static_cast<uint32>(authored.FoliageParts.size());
        for (const PreviewFoliageSet& set : authored.FoliageSets)
        {
            WriteLittleEndianUint64(stream, set.SourceId);
            WriteLittleEndianUint64(stream, set.DomainId);
            WriteLittleEndianUint64(stream, set.TerrainRevision);
            stream << set.SampleMetres << set.OriginWorld.X << set.OriginWorld.Y << set.OriginWorld.Z
                   << static_cast<uint32>(set.Pages.size());
            stream.writeRawData(set.Pages.constData(), static_cast<int32>(set.Pages.size()));
        }
        const uint32 meshBase = static_cast<uint32>(imported.Meshes.GetSize());
        for (const PreviewFoliagePart& part : authored.FoliageParts)
        {
            WriteLittleEndianUint64(stream, part.SpeciesKey);
            const uint32 mesh = meshBase + static_cast<uint32>(part.Draw.Mesh);
            stream << part.Set << part.Variant << mesh
                   << static_cast<uint32>(foliageMaterialBase +
                                          static_cast<usize>(foliageSurfaces.indexOf(part.Draw.Surface)))
                   << (part.Draw.FoliageLodPixels > 0 ? meshBase + part.Draw.FoliageLodMesh : mesh)
                   << part.Draw.FoliageLodPixels << (part.IsCosmetic == true ? format::FOLIAGE_PART_COSMETIC : 0U)
                   << uint32{0};
        }
    }
    mergedLevel.insert(QStringLiteral("objects"), objects);
    if (stream.status() != QDataStream::Ok || bytes.size() > static_cast<qsizetype>(limits.BundleBytes))
    {
        return Fail(error, QStringLiteral("Combined World exceeds its cooked byte budget."));
    }
    RenderScene candidate;
    if (RenderScene::LoadCooked(bytes, mergedLevel, candidate, error, revisions) == false)
    {
        return false;
    }
    AdoptAuthoredScene(authored, candidate);
    if (encodedOrNull != nullptr)
    {
        *encodedOrNull = foundation::Move(bytes);
    }
    output = foundation::Move(candidate);
    return true;
}
} // namespace
bool HasTerrainLayers(const RenderScene& scene) noexcept
{
    for (const PreviewSurface& surface : scene.Surfaces)
    {
        if (surface.TerrainControl >= 0)
        {
            return true;
        }
    }
    return false;
}

bool RenderScene::Merge(const RenderScene& authored,
                        const QByteArray& cooked,
                        const QJsonObject& level,
                        RenderScene& outScene,
                        QString& outError,
                        const QJsonObject& revisions,
                        QByteArray* encodedOrNull)
{
    return ComposeWorldScene(authored, cooked, level, nullptr, encodedOrNull, outScene, outError, revisions);
}
bool RenderScene::MergeLoaded(const RenderScene& authored,
                              const QByteArray& cooked,
                              const QJsonObject& level,
                              const RenderScene& loaded,
                              RenderScene& outScene,
                              QString& outError,
                              const QJsonObject& revisions)
{
    return ComposeWorldScene(authored, cooked, level, &loaded, nullptr, outScene, outError, revisions);
}
uint64 ComputeEntitySourceId(const QString& entityKey)
{
    return ComputeSourceId(entityKey);
}
bool RenderScene::LoadCookedLights(const resources::SceneDefinition& scene,
                                   rr::LightSelection& outLights,
                                   QString& outError)
{
    rr::LightSelection lights;
    for (const resources::SceneLight& source : scene.Lights)
    {
        if (source.IsEnabled == false)
        {
            continue;
        }
        if (lights.Count == rr::MAX_DIRECT_LIGHTS)
        {
            return Fail(outError, QStringLiteral("Cooked light table exceeds viewport capacity."));
        }
        rr::DirectLight& light = lights.Lights[lights.Count++];
        light.SourceId = source.SourceId;
        light.Kind = static_cast<rr::LightKind>(source.Kind);
        light.Intensity = math::Max(source.IntensityRgb.X, math::Max(source.IntensityRgb.Y, source.IntensityRgb.Z));
        light.Color = light.Intensity > 0 ? source.IntensityRgb / light.Intensity : math::Vector3{};
        light.Position = source.PositionWorld;
        light.Direction = source.DirectionWorld;
        light.Range = source.Range;
        light.InnerCos = source.InnerCos;
        light.OuterCos = source.OuterCos;
    }
    outLights = lights;
    return true;
}
bool RenderScene::LoadCooked(const QByteArray& bytes,
                             const QJsonObject& level,
                             RenderScene& output,
                             QString& error,
                             const QJsonObject& revisions)
{
    RenderScene candidate;
    SharedPtr<resources::SceneDefinition> decoded;
    if (TryMakeShared<resources::SceneDefinition>(GetSystemAllocationDomain(), decoded) != OwnershipStatus::Ok)
    {
        return Fail(error, QStringLiteral("Cooked scene allocation failed. Previous viewport retained."));
    }
    if (resources::SceneDefinition::Decode(reinterpret_cast<const uint8*>(bytes.constData()),
                                           static_cast<usize>(bytes.size()),
                                           *decoded) != resources::Status::Ok)
    {
        return Fail(error,
                    QStringLiteral("Cooked scene failed bounded runtime validation. Previous viewport retained."));
    }
    // Publish only the complete decode; no holder mutates it afterwards.
    candidate.Definition = Move(decoded);
    const auto& scene = *candidate.Definition;
    candidate.Lit = true;
    candidate.LogicalId = QStringLiteral("level/") + level.value(QStringLiteral("id")).toString();
    for (const auto& source : scene.Meshes)
    {
        PreviewMesh mesh;
        (void)source; // Geometry stays in the immutable leased definition.
        candidate.Meshes.append(mesh);
    }
    // One linear mean per texture, shared by every material that samples it.
    QVector<math::Vector3> textureMeans;
    for (const auto& source : scene.Textures)
    {
        textureMeans.append(ComputeLinearMeanRgb(source));
        PreviewTexture texture;
        texture.IsLinear = source.IsLinear;
        texture.Pixels = QImage(source.Pixels.GetData(),
                                static_cast<int32>(source.Width),
                                static_cast<int32>(source.Height),
                                QImage::Format_RGBA8888);
        if (texture.Pixels.isNull())
        {
            return Fail(error, QStringLiteral("Texture allocation failed."));
        }
        candidate.Textures.append(texture);
    }
    for (const auto& source : scene.Materials)
    {
        if (source.Scattering.Model == format::MaterialModel::MediumInterface)
        {
            // The boundary is invisible and only RT1 reference captures transport its medium.
            return Fail(error,
                        QStringLiteral("Material '%1' is the boundary of an absorbing medium, which a World cannot "
                                       "import yet. Remove its medium_interface objects from the scene source and add "
                                       "the medium with Add World Preset → Absorbing Medium, or render the cooked "
                                       "bundle with a CPU-oracle or GPU-compute reference capture.")
                            .arg(QString::fromUtf8(source.Name.View().data(),
                                                   static_cast<qsizetype>(source.Name.View().size()))));
        }
        PreviewSurface surface;
        surface.Texture = source.Texture == ~uint32{0} ? -1 : static_cast<int32>(source.Texture);
        surface.Tint = surface.Texture < 0 ? math::Vector4{0, 0, 0, 1} : math::Vector4{1, 1, 1, 1};
        if (source.HasSourceMaterial == true)
        {
            surface.Tint = {source.Reflectance.X, source.Reflectance.Y, source.Reflectance.Z, 1};
        }
        surface.FlatTint = surface.Tint;
        if (surface.Texture >= 0)
        {
            if (surface.Texture >= textureMeans.size())
            {
                return Fail(error, QStringLiteral("Cooked material names a missing texture."));
            }
            const math::Vector3& mean = textureMeans[surface.Texture];
            surface.FlatTint = {surface.Tint.X * mean.X, surface.Tint.Y * mean.Y, surface.Tint.Z * mean.Z, 1};
        }
        surface.Repeat = source.Repeat;
        surface.Metallic = source.Metallic;
        surface.Roughness = source.Roughness;
        surface.Scattering = source.Scattering;
        surface.Program = source.Program;
        surface.Emission = source.Emission;
        surface.IsEmissionTwoSided = source.IsEmissionTwoSided;
        surface.IsEmissionDisplayOnly = source.IsEmissionDisplayOnly;
        surface.HasEmissionPower = source.HasEmissionPower;
        surface.EmissionPower = source.EmissionPower;
        surface.IsAlphaMasked = source.IsAlphaMasked;
        surface.AlphaCutoff = source.AlphaCutoff;
        // The decoder validated both map indices against the texture list.
        surface.SurfaceTexture =
            source.SurfaceTexture == format::NO_TEXTURE ? -1 : static_cast<int32>(source.SurfaceTexture);
        surface.EmissionTexture =
            source.EmissionTexture == format::NO_TEXTURE ? -1 : static_cast<int32>(source.EmissionTexture);
        surface.NormalScale = source.NormalScale;
        surface.CliffRepeatMetres = source.CliffRepeatMetres;
        if (source.TerrainControl != format::NO_TEXTURE)
        {
            surface.TerrainColorAtlas = static_cast<int32>(source.TerrainColorAtlas);
            surface.TerrainSurfaceAtlas = static_cast<int32>(source.TerrainSurfaceAtlas);
            surface.TerrainControl = static_cast<int32>(source.TerrainControl);
        }
        if (source.Scattering.Model == format::MaterialModel::Unresolved)
        {
            surface = {};
            surface.HasUnresolvedMaterial = true;
            surface.Tint = UNRESOLVED_MATERIAL_TINT;
            surface.FlatTint = surface.Tint;
        }
        candidate.Surfaces.append(surface);
    }
    if (LoadCookedLights(scene, candidate.AuthoredLights, error) == false)
    {
        return false;
    }
    const auto objects = level.value(QStringLiteral("objects")).toArray();
    if (objects.size() != static_cast<qsizetype>(scene.Objects.GetSize()))
    {
        return Fail(error, QStringLiteral("Level object count mismatch."));
    }
    for (usize i = 0; i < scene.Objects.GetSize(); ++i)
    {
        const auto& source = scene.Objects[i];
        const auto persistent = objects[static_cast<qsizetype>(i)].toObject();
        PreviewObject object;
        object.Id = persistent.value(QStringLiteral("id")).toString();
        object.Name = persistent.value(QStringLiteral("name")).toString();
        object.Mesh = static_cast<int32>(source.Mesh);
        object.Surface = static_cast<int32>(source.Material);
        object.Texture = candidate.Surfaces[object.Surface].Texture;
        object.Transform = source.Transform;
        candidate.Objects.append(object);
    }
    if (LoadCookedFoliage(candidate, error) == false)
    {
        return false;
    }
    candidate.PacketIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    QJsonArray bindings;
    QStringList resourceIds;
    for (const auto& value : objects)
    {
        const auto object = value.toObject();
        const auto mesh = object.value(QStringLiteral("mesh")).toString();
        const auto material = object.value(QStringLiteral("material")).toString();
        bindings.append(QJsonObject{{QStringLiteral("id"), object.value(QStringLiteral("id"))},
                                    {QStringLiteral("mesh"), mesh},
                                    {QStringLiteral("material"), material}});
        if (resourceIds.contains(mesh) == false)
        {
            resourceIds.append(mesh);
        }
        if (resourceIds.contains(material) == false)
        {
            resourceIds.append(material);
        }
    }
    resourceIds.sort();
    const auto identities = QJsonDocument(QJsonArray::fromStringList(resourceIds)).toJson(QJsonDocument::Compact);
    QCryptographicHash assets(QCryptographicHash::Sha256);
    assets.addData(identities);
    assets.addData(QJsonDocument(revisions).toJson(QJsonDocument::Compact));
    candidate.AssetsIdentity = assets.result();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(candidate.PacketIdentity);
    hash.addData(candidate.AssetsIdentity);
    hash.addData(QJsonDocument(QJsonObject{{QStringLiteral("level"), level.value(QStringLiteral("id"))},
                                           {QStringLiteral("bindings"), bindings},
                                           {QStringLiteral("resources"), QJsonArray::fromStringList(resourceIds)}})
                     .toJson(QJsonDocument::Compact));
    candidate.Identity = hash.result();
    output = foundation::Move(candidate);
    error.clear();
    return true;
}
bool TryParseStartView(const QJsonObject& camera, PreviewStartView& outView)
{
    constexpr usize COMPONENT_COUNT = 3;
    StaticArray<math::Vector3d, COMPONENT_COUNT> vectors{};
    usize index = 0;
    for (const QString& key : {QStringLiteral("eye"), QStringLiteral("target"), QStringLiteral("up")})
    {
        const QJsonArray values = camera.value(key).toArray();
        if (values.size() != static_cast<qsizetype>(COMPONENT_COUNT))
        {
            return false;
        }
        for (qsizetype axis = 0; axis < values.size(); ++axis)
        {
            if (values[axis].isDouble() == false || math::IsFinite(values[axis].toDouble()) == false)
            {
                return false;
            }
        }
        vectors[index++] = {values[0].toDouble(), values[1].toDouble(), values[2].toDouble()};
    }
    const QJsonValue fov = camera.value(QStringLiteral("fov"));
    const math::Vector3d forwardWorld = vectors[1] - vectors[0];
    if (fov.isDouble() == false || math::IsFinite(fov.toDouble()) == false || fov.toDouble() <= 0 ||
        fov.toDouble() >= math::kPi || math::Length(forwardWorld) <= 0 ||
        math::Length(math::Cross(forwardWorld, vectors[2])) <= 0)
    {
        return false;
    }
    PreviewStartView view
    {
        .EyeWorld = vectors[0],
        .TargetWorld = vectors[1],
        .UpWorld = {static_cast<float32>(vectors[2].X),
                    static_cast<float32>(vectors[2].Y),
                    static_cast<float32>(vectors[2].Z)},
        .VerticalFov = static_cast<float32>(fov.toDouble()),
    };
    QString error;
    if (TryReadPhysicalCamera(camera, view, error) == false)
    {
        return false;
    }
    outView = view;
    return true;
}
QJsonObject MakeStartViewJson(const PreviewStartView& view)
{
    QJsonObject camera{
        {QStringLiteral("eye"), QJsonArray{view.EyeWorld.X, view.EyeWorld.Y, view.EyeWorld.Z}},
        {QStringLiteral("target"), QJsonArray{view.TargetWorld.X, view.TargetWorld.Y, view.TargetWorld.Z}},
        {QStringLiteral("up"),
         QJsonArray{static_cast<float64>(view.UpWorld.X),
                    static_cast<float64>(view.UpWorld.Y),
                    static_cast<float64>(view.UpWorld.Z)}},
        {QStringLiteral("fov"), static_cast<float64>(view.VerticalFov)}};
    if (view.HasPhysicalSettings == true)
    {
        camera.insert(QStringLiteral("physical"), MakePhysicalCameraJson(view.Physical));
    }
    return camera;
}
} // namespace ludus::editor
