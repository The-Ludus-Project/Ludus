#include "internal/voxel_edit_session.h"

#include "internal/editor_file_write.h"
#include "internal/render_scene.h"
#include "internal/render_scene_limits.h"
#include "internal/world_grid_save.h"

#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/content/voxel_format/limits.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace voxel = content::voxel;
namespace rr = graphics::renderer;

constexpr float64 UNORM_SCALE = 1.0 / content::voxel_format::UNORM_MAXIMUM;
constexpr float64 REC709_RED = 0.2126;
constexpr float64 REC709_GREEN = 0.7152;
constexpr float64 REC709_BLUE = 0.0722;
constexpr uint32 NO_REMAP_VERTEX = ~uint32{0};
constexpr QLatin1StringView MAGICA_VOXEL_PREFIX{"VOX "};

[[nodiscard]] bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}

[[nodiscard]] PreviewSurface MakePaletteSurface(const voxel::VoxelMaterial& entry) noexcept
{
    const float32 red = math::DecodeSrgb(static_cast<float32>(static_cast<float64>(entry.Red) * UNORM_SCALE));
    const float32 green = math::DecodeSrgb(static_cast<float32>(static_cast<float64>(entry.Green) * UNORM_SCALE));
    const float32 blue = math::DecodeSrgb(static_cast<float32>(static_cast<float64>(entry.Blue) * UNORM_SCALE));
    PreviewSurface surface;
    surface.Tint = {red, green, blue, 1.0F};
    surface.FlatTint = surface.Tint;
    surface.Roughness = static_cast<float32>(static_cast<float64>(entry.Roughness) * UNORM_SCALE);
    surface.Metallic = static_cast<float32>(static_cast<float64>(entry.Metallic) * UNORM_SCALE);
    if (entry.EmissionNits > 0.0F)
    {
        const float64 nits = static_cast<float64>(entry.EmissionNits);
        const float64 luminance = REC709_RED * static_cast<float64>(red) + REC709_GREEN * static_cast<float64>(green) +
                                  REC709_BLUE * static_cast<float64>(blue);
        if (luminance > 0.0)
        {
            surface.Emission = {static_cast<float32>(static_cast<float64>(red) / luminance * nits),
                                static_cast<float32>(static_cast<float64>(green) / luminance * nits),
                                static_cast<float32>(static_cast<float64>(blue) / luminance * nits)};
        }
        else
        {
            surface.Emission = {static_cast<float32>(nits), static_cast<float32>(nits), static_cast<float32>(nits)};
        }
    }
    return surface;
}

void AppendChunkSectionToPreviewMesh(const voxel::VoxelChunkMesh& chunkMesh,
                                     const voxel::VoxelMeshSection& section,
                                     QVector<uint32>& inoutRemap,
                                     PreviewMesh& inoutPreviewMesh)
{
    const usize chunkVertexCount = chunkMesh.Vertices.GetSize();
    if (static_cast<usize>(inoutRemap.size()) < chunkVertexCount)
    {
        inoutRemap.resize(static_cast<qsizetype>(chunkVertexCount), NO_REMAP_VERTEX);
    }
    const usize end = usize{section.FirstIndex} + section.IndexCount;
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        const uint32 source = chunkMesh.Indices[i];
        if (inoutRemap[static_cast<qsizetype>(source)] == NO_REMAP_VERTEX)
        {
            const voxel::VoxelMeshVertex& vertex = chunkMesh.Vertices[source];
            inoutRemap[static_cast<qsizetype>(source)] = static_cast<uint32>(inoutPreviewMesh.Positions.size());
            inoutPreviewMesh.Positions.append(vertex.PositionGrid);
            inoutPreviewMesh.Normals.append(vertex.NormalGrid);
            inoutPreviewMesh.Uvs.append(vertex.Uv);
        }
        inoutPreviewMesh.Indices.append(inoutRemap[static_cast<qsizetype>(source)]);
    }
    for (usize i = section.FirstIndex; i < end; ++i)
    {
        inoutRemap[static_cast<qsizetype>(chunkMesh.Indices[i])] = NO_REMAP_VERTEX;
    }
}

[[nodiscard]] bool ReadFileBytes(const QString& path, int64 limitBytes, QByteArray& outBytes, QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return Fail(outError,
                    QStringLiteral("Cannot open %1 (%2). Verify the file exists and is readable.")
                        .arg(path, file.errorString()));
    }
    if (file.size() <= 0 || file.size() > limitBytes)
    {
        return Fail(outError,
                    QStringLiteral("The file %1 is empty or exceeds the %2-byte limit. Choose a valid voxel file.")
                        .arg(path)
                        .arg(limitBytes));
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError || bytes.size() != file.size())
    {
        return Fail(outError,
                    QStringLiteral("Could not read all bytes from %1. Retry after checking disk access.").arg(path));
    }
    outBytes = bytes;
    return true;
}

[[nodiscard]] QString DescribeVoxelFailure(const voxel::VoxelResult& result)
{
    QString detail = QString::fromUtf8(result.Field.data(), static_cast<qsizetype>(result.Field.size()));
    if (detail.isEmpty() == true)
    {
        detail = QStringLiteral("voxel data");
    }
    if (result.Index != voxel::VOXEL_NO_INDEX)
    {
        detail += QStringLiteral(" entry %1").arg(result.Index);
    }
    if (result.Offset != voxel::VOXEL_UNKNOWN_OFFSET)
    {
        detail += QStringLiteral(" at byte %1").arg(result.Offset);
    }
    return detail;
}

[[nodiscard]] bool AreChunkMeshesEqual(const voxel::VoxelChunkMesh& left, const voxel::VoxelChunkMesh& right) noexcept
{
    if (left.Vertices.GetSize() != right.Vertices.GetSize() || left.Indices.GetSize() != right.Indices.GetSize() ||
        left.Sections.GetSize() != right.Sections.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.Vertices.GetSize(); ++i)
    {
        if (left.Vertices[i].PositionGrid != right.Vertices[i].PositionGrid ||
            left.Vertices[i].NormalGrid != right.Vertices[i].NormalGrid || left.Vertices[i].Uv != right.Vertices[i].Uv)
        {
            return false;
        }
    }
    for (usize i = 0; i < left.Indices.GetSize(); ++i)
    {
        if (left.Indices[i] != right.Indices[i])
        {
            return false;
        }
    }
    for (usize i = 0; i < left.Sections.GetSize(); ++i)
    {
        if (left.Sections[i].Material != right.Sections[i].Material ||
            left.Sections[i].FirstIndex != right.Sections[i].FirstIndex ||
            left.Sections[i].IndexCount != right.Sections[i].IndexCount)
        {
            return false;
        }
    }
    return true;
}

void UpdateSceneVoxelBounds(RenderScene& inoutScene) noexcept
{
    math::Aabb3 boundsWorld;
    if (inoutScene.TryGetBounds({}, boundsWorld) == true)
    {
        inoutScene.Center = (boundsWorld.Min + boundsWorld.Max) * 0.5F;
        inoutScene.Radius = math::Max(math::Length(boundsWorld.Max - boundsWorld.Min) * 0.5F, 1.0F);
    }
}

void AppendIdentityDigest(QByteArray& inoutIdentity, const QString& entityKey, uint64 revision)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(inoutIdentity);
    hash.addData(entityKey.toUtf8());
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&revision), sizeof(revision)));
    inoutIdentity = hash.result();
}

void MaterializeDefinitionForEdit(const QString& replacedEntityKey, RenderScene& inoutScene)
{
    if (inoutScene.Definition == nullptr)
    {
        return;
    }
    const resources::SceneDefinition& definition = *inoutScene.Definition;
    QVector<bool> isRetainedMesh(inoutScene.Meshes.size(), false);
    for (const PreviewObject& object : inoutScene.Objects)
    {
        if (object.IsVoxelChunkMesh == true && object.Id == replacedEntityKey)
        {
            continue;
        }
        if (object.Mesh >= 0 && object.Mesh < isRetainedMesh.size())
        {
            isRetainedMesh[object.Mesh] = true;
        }
    }
    for (int32 i = 0; i < inoutScene.Meshes.size() && static_cast<usize>(i) < definition.Meshes.GetSize(); ++i)
    {
        if (isRetainedMesh[i] == false || inoutScene.Meshes[i].Positions.isEmpty() == false)
        {
            continue;
        }
        const resources::SceneMesh& source = definition.Meshes[static_cast<usize>(i)];
        PreviewMesh& destination = inoutScene.Meshes[i];
        destination.Positions.reserve(static_cast<qsizetype>(source.Positions.GetSize()));
        for (const math::Vector3& position : source.Positions)
        {
            destination.Positions.append(position);
        }
        destination.Normals.reserve(static_cast<qsizetype>(source.Normals.GetSize()));
        for (const math::Vector3& normal : source.Normals)
        {
            destination.Normals.append(normal);
        }
        destination.Uvs.reserve(static_cast<qsizetype>(source.Texcoords.GetSize()));
        for (const math::Vector2& uv : source.Texcoords)
        {
            destination.Uvs.append(uv);
        }
        destination.Indices.reserve(static_cast<qsizetype>(source.Indices.GetSize()));
        for (const uint32 index : source.Indices)
        {
            destination.Indices.append(index);
        }
    }
    // LoadCooked borrows QImage pixel storage from Definition; detach before releasing it.
    for (PreviewTexture& texture : inoutScene.Textures)
    {
        if (texture.Pixels.isNull() == false)
        {
            texture.Pixels = texture.Pixels.copy();
        }
    }
    inoutScene.Definition = {};
}

void RemoveVoxelEntityDrawObjects(const QString& entityKey, RenderScene& inoutScene)
{
    MaterializeDefinitionForEdit(entityKey, inoutScene);
    QVector<int32> retainedMeshIndex(inoutScene.Meshes.size(), -1);
    QVector<PreviewMesh> retainedMeshes;
    QVector<PreviewObject> retainedObjects;
    retainedObjects.reserve(inoutScene.Objects.size());
    for (const PreviewObject& object : inoutScene.Objects)
    {
        if (object.IsVoxelChunkMesh == true && object.Id == entityKey)
        {
            continue;
        }
        PreviewObject updated = object;
        if (updated.Mesh >= 0 && updated.Mesh < retainedMeshIndex.size())
        {
            if (retainedMeshIndex[updated.Mesh] < 0)
            {
                retainedMeshIndex[updated.Mesh] = static_cast<int32>(retainedMeshes.size());
                retainedMeshes.append(inoutScene.Meshes[updated.Mesh]);
            }
            updated.Mesh = retainedMeshIndex[updated.Mesh];
        }
        retainedObjects.append(updated);
    }
    inoutScene.Meshes = foundation::Move(retainedMeshes);
    inoutScene.Objects = foundation::Move(retainedObjects);
}
} // namespace

bool AppendVoxelChunkMeshesToScene(const QString& entityKey,
                                   const QString& entityName,
                                   const voxel::VoxelGrid& grid,
                                   const voxel::VoxelChunkMeshCache& cache,
                                   const math::Affine3& objectToWorld,
                                   RenderScene& inoutScene,
                                   QString& outError,
                                   bool shouldAttachSurfaces)
{
    if (cache.IsEmpty() == true)
    {
        return true;
    }
    const voxel::VoxelChunkCoordinate counts = cache.GetChunkCounts();
    const float32 cellMetres = static_cast<float32>(static_cast<float64>(grid.CellSizeMicrometres) /
                                                    content::voxel_format::CELL_SIZE_UNITS_PER_METRE);
    math::Affine3 scale{};
    scale.Columns[0].X = cellMetres;
    scale.Columns[1].Y = cellMetres;
    scale.Columns[2].Z = cellMetres;
    const math::Affine3 meshToWorld = math::Compose(objectToWorld, scale);

    // Keep colliding sections independent so Play cooks the same chunk triangles that were drawn.
    const bool isCollider = inoutScene.StaticColliderEntityIds.contains(entityKey);
    QHash<uint16, int32> meshByMaterial;
    QVector<uint16> orderedMaterials;
    QVector<PreviewMesh> newMeshes;
    QVector<uint32> remap;

    for (uint32 chunkZ = 0; chunkZ < counts.Z; ++chunkZ)
    {
        for (uint32 chunkY = 0; chunkY < counts.Y; ++chunkY)
        {
            for (uint32 chunkX = 0; chunkX < counts.X; ++chunkX)
            {
                const voxel::VoxelChunkMesh* chunkOrNull = cache.GetChunkMeshOrNull({chunkX, chunkY, chunkZ});
                if (chunkOrNull == nullptr || chunkOrNull->Sections.IsEmpty() == true)
                {
                    continue;
                }
                if (isCollider == true)
                {
                    meshByMaterial.clear();
                }
                for (const voxel::VoxelMeshSection& section : chunkOrNull->Sections)
                {
                    if (section.Material == content::voxel_format::EMPTY_CELL ||
                        section.Material > grid.Palette.GetSize())
                    {
                        return Fail(outError,
                                    QStringLiteral("Voxel mesh section references palette index %1 outside 1..%2. "
                                                   "Re-cook the voxel asset.")
                                        .arg(section.Material)
                                        .arg(grid.Palette.GetSize()));
                    }
                    int32 localMeshIndex = meshByMaterial.value(section.Material, -1);
                    if (localMeshIndex < 0)
                    {
                        if (static_cast<usize>(inoutScene.Meshes.size() + newMeshes.size()) >= MAX_PREVIEW_MESHES ||
                            static_cast<usize>(inoutScene.Objects.size() + newMeshes.size()) >= MAX_PREVIEW_OBJECTS)
                        {
                            return Fail(outError,
                                        QStringLiteral("Voxel sections exceed the preview limits. Reduce occupied "
                                                       "chunks or palette materials."));
                        }
                        localMeshIndex = static_cast<int32>(newMeshes.size());
                        meshByMaterial.insert(section.Material, localMeshIndex);
                        orderedMaterials.append(section.Material);
                        PreviewMesh mesh;
                        mesh.Id = QStringLiteral("voxel:%1:material:%2").arg(entityKey).arg(section.Material);
                        if (isCollider == true)
                        {
                            mesh.Id += QStringLiteral(":chunk:%1:%2:%3").arg(chunkX).arg(chunkY).arg(chunkZ);
                        }
                        newMeshes.append(foundation::Move(mesh));
                    }
                    AppendChunkSectionToPreviewMesh(*chunkOrNull, section, remap, newMeshes[localMeshIndex]);
                }
            }
        }
    }

    if (newMeshes.isEmpty() == true)
    {
        return true;
    }
    QVector<PreviewSurface> nextSurfaces = inoutScene.Surfaces;
    QVector<int32> surfaceIndices;
    QVector<math::Vector4> objectTints;
    surfaceIndices.reserve(orderedMaterials.size());
    objectTints.reserve(orderedMaterials.size());
    for (const uint16 materialIndex : orderedMaterials)
    {
        const PreviewSurface surface = MakePaletteSurface(grid.Palette[materialIndex - 1]);
        objectTints.append(surface.Tint);
        if (shouldAttachSurfaces == false)
        {
            surfaceIndices.append(-1);
            continue;
        }
        int32 matchedIndex = -1;
        for (int32 existingIndex = 0; existingIndex < nextSurfaces.size(); ++existingIndex)
        {
            const PreviewSurface& existing = nextSurfaces[existingIndex];
            if (existing.Texture == -1 && existing.SurfaceTexture == -1 && existing.EmissionTexture == -1 &&
                existing.HasUnresolvedMaterial == false && existing.Tint == surface.Tint &&
                existing.FlatTint == surface.FlatTint && existing.Roughness == surface.Roughness &&
                existing.Metallic == surface.Metallic && existing.Emission == surface.Emission)
            {
                matchedIndex = existingIndex;
                break;
            }
        }
        if (matchedIndex < 0)
        {
            if (static_cast<usize>(nextSurfaces.size()) >= MAX_PREVIEW_SURFACES)
            {
                return Fail(outError,
                            QStringLiteral("Voxel palette exceeds the %1-material preview limit. Reduce distinct "
                                           "palette materials in the voxel asset.")
                                .arg(MAX_PREVIEW_SURFACES));
            }
            matchedIndex = static_cast<int32>(nextSurfaces.size());
            nextSurfaces.append(surface);
        }
        surfaceIndices.append(matchedIndex);
    }

    if (shouldAttachSurfaces == true)
    {
        inoutScene.Surfaces = foundation::Move(nextSurfaces);
    }
    for (qsizetype i = 0; i < newMeshes.size(); ++i)
    {
        const int32 meshIndex = static_cast<int32>(inoutScene.Meshes.size());
        inoutScene.Meshes.append(foundation::Move(newMeshes[i]));
        PreviewObject object;
        object.Id = entityKey;
        object.Name = QStringLiteral("%1 · Palette %2").arg(entityName).arg(orderedMaterials[i]);
        object.Mesh = meshIndex;
        object.Surface = surfaceIndices[i];
        object.Transform = meshToWorld;
        object.Tint = shouldAttachSurfaces == true ? math::Vector4{1.0F, 1.0F, 1.0F, 1.0F} : objectTints[i];
        object.IsVoxelChunkMesh = true;
        inoutScene.Objects.append(object);
    }
    return true;
}

bool ReplaceVoxelEntityInScene(const QString& entityKey,
                               const QString& entityName,
                               const voxel::VoxelGrid& grid,
                               const voxel::VoxelChunkMeshCache& cache,
                               const SharedPtr<const rr::VoxelAsset>& asset,
                               const math::Affine3& objectToWorld,
                               uint64 revision,
                               RenderScene& inoutScene,
                               QString& outError)
{
    RenderScene staged = inoutScene;
    RemoveVoxelEntityDrawObjects(entityKey, staged);
    if (AppendVoxelChunkMeshesToScene(entityKey,
                                      entityName,
                                      grid,
                                      cache,
                                      objectToWorld,
                                      staged,
                                      outError,
                                      staged.Lit) == false)
    {
        return false;
    }
    bool hasFoundVoxel = false;
    for (PreviewVoxel& entry : staged.Voxels)
    {
        if (entry.Id == entityKey)
        {
            entry.Asset = asset;
            entry.Instance.SourceId = ComputeRenderSceneSourceId(entityKey);
            entry.Instance.ObjectToWorld = objectToWorld;
            entry.Instance.AssetOrNull = asset.Get();
            entry.Revision = revision;
            hasFoundVoxel = true;
            break;
        }
    }
    if (hasFoundVoxel == false)
    {
        PreviewVoxel voxelEntry;
        voxelEntry.Id = entityKey;
        voxelEntry.Asset = asset;
        voxelEntry.Instance.SourceId = ComputeRenderSceneSourceId(entityKey);
        voxelEntry.Instance.ObjectToWorld = objectToWorld;
        voxelEntry.Instance.AssetOrNull = asset.Get();
        voxelEntry.Revision = revision;
        staged.Voxels.append(voxelEntry);
    }
    AppendIdentityDigest(staged.Identity, entityKey, revision);
    AppendIdentityDigest(staged.AssetsIdentity, entityKey, revision);
    UpdateSceneVoxelBounds(staged);
    if (staged.Lit == true)
    {
        const math::Vector3 eye = staged.Center + math::Vector3{0, 0, staged.Radius * 3};
        const QJsonObject camera{
            {QStringLiteral("eye"),
             QJsonArray{static_cast<float64>(eye.X), static_cast<float64>(eye.Y), static_cast<float64>(eye.Z)}},
            {QStringLiteral("target"),
             QJsonArray{static_cast<float64>(staged.Center.X),
                        static_cast<float64>(staged.Center.Y),
                        static_cast<float64>(staged.Center.Z)}},
            {QStringLiteral("up"), QJsonArray{0, 1, 0}},
            {QStringLiteral("fov"), 1.0}};
        const QJsonObject level{{QStringLiteral("id"), QStringLiteral("voxel-edit")},
                                {QStringLiteral("objects"), QJsonArray{}},
                                {QStringLiteral("camera"), camera}};
        RenderScene merged;
        if (RenderScene::Merge(staged, {}, level, merged, outError, {}) == false)
        {
            return false;
        }
        merged.HasStartView = inoutScene.HasStartView;
        merged.StartView = inoutScene.StartView;
        AppendIdentityDigest(merged.Identity, entityKey, revision);
        AppendIdentityDigest(merged.AssetsIdentity, entityKey, revision);
        inoutScene = foundation::Move(merged);
        return true;
    }
    inoutScene = foundation::Move(staged);
    return true;
}

bool VoxelEditSession::buildAssetFromGrid(const voxel::VoxelGrid& grid,
                                          SharedPtr<const rr::VoxelAsset>& outAsset,
                                          QString& outError) const
{
    Array<uint8> cookedBytes;
    const voxel::VoxelResult cookResult = voxel::TryCookVoxelGrid(grid, cookedBytes);
    if (cookResult.IsSuccess() == false)
    {
        return Fail(outError,
                    QStringLiteral("Could not cook voxel asset (%1). Check grid size and palette limits, then retry.")
                        .arg(DescribeVoxelFailure(cookResult)));
    }
    SharedPtr<rr::VoxelAsset> asset;
    if (TryMakeShared<rr::VoxelAsset>(GetSystemAllocationDomain(), asset) != OwnershipStatus::Ok)
    {
        return Fail(outError,
                    QStringLiteral("Not enough memory to load the updated voxel asset. Free memory and retry."));
    }
    const voxel::VoxelResult loadResult =
        asset->Load(BorrowedView<const uint8>(cookedBytes.GetData(), cookedBytes.GetSize()));
    if (loadResult.IsSuccess() == false)
    {
        return Fail(outError,
                    QStringLiteral("Could not decode the cooked voxel asset (%1). Re-cook the source file.")
                        .arg(DescribeVoxelFailure(loadResult)));
    }
    outAsset = asset;
    return true;
}

bool VoxelEditSession::failWithMessage(QString& outError, const QString& message)
{
    mLastError = message;
    outError = message;
    return false;
}

bool VoxelEditSession::LoadFromAsset(const QString& entityKey,
                                     const QString& entityName,
                                     const QString& projectRelativePath,
                                     const QString& absolutePath,
                                     uint64 initialRevision,
                                     QString& outError)
{
    QByteArray bytes;
    if (ReadFileBytes(absolutePath, static_cast<int64>(content::voxel_format::MAX_ASSET_BYTES), bytes, outError) ==
        false)
    {
        return failWithMessage(outError, outError);
    }
    return loadBytes(entityKey, entityName, projectRelativePath, absolutePath, initialRevision, bytes, outError);
}

bool VoxelEditSession::loadBytes(const QString& entityKey,
                                 const QString& entityName,
                                 const QString& projectRelativePath,
                                 const QString& absolutePath,
                                 uint64 initialRevision,
                                 const QByteArray& bytes,
                                 QString& outError)
{
    voxel::VoxelGrid decoded;
    const voxel::VoxelResult decodeResult = voxel::TryDecodeVoxelAsset(
        BorrowedView<const uint8>(reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())),
        decoded);
    if (decodeResult.IsSuccess() == false)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Cannot decode voxel asset %1 (%2). Select a valid LUVOX file or import a "
                           ".vox / .luvox.json source.")
                .arg(projectRelativePath, DescribeVoxelFailure(decodeResult)));
    }
    voxel::VoxelChunkMeshCache cache;
    usize rebuiltChunks = 0;
    const voxel::VoxelResult cacheResult = cache.TryBuild(decoded, &rebuiltChunks);
    if (cacheResult.IsSuccess() == false)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Cannot build chunk meshes for %1 (%2). Free memory or use a smaller grid.")
                .arg(projectRelativePath, DescribeVoxelFailure(cacheResult)));
    }
    SharedPtr<rr::VoxelAsset> asset;
    if (TryMakeShared<rr::VoxelAsset>(GetSystemAllocationDomain(), asset) != OwnershipStatus::Ok)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Not enough memory to open %1. Free memory and retry.").arg(projectRelativePath));
    }
    const voxel::VoxelResult assetResult = asset->Load(
        BorrowedView<const uint8>(reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())));
    if (assetResult.IsSuccess() == false)
    {
        return failWithMessage(outError,
                               QStringLiteral("Cannot load %1 for ray queries (%2). Re-cook the voxel asset.")
                                   .arg(projectRelativePath, DescribeVoxelFailure(assetResult)));
    }

    mIsOpen = true;
    mEntityKey = entityKey;
    mEntityName = entityName;
    mProjectRelativePath = projectRelativePath;
    mAbsolutePath = absolutePath;
    mSavedDigest = ComputeSaveDigest(bytes);
    mOtherAssets.clear();
    mWorkingGrid = decoded;
    mPublishedGrid = decoded;
    mPublishedCache = foundation::Move(cache);
    mPublishedAsset = asset;
    mRevisionState.Reset(initialRevision);
    mWorkingRevision = initialRevision;
    mSavedRevision = initialRevision;
    mEdits.clear();
    mPendingPatches.clear();
    mLastReport = voxel::VoxelEditReport{};
    mLastReport.Revision = initialRevision;
    mLastReport.RebuiltChunkCount = rebuiltChunks;
    mLastError.clear();
    return true;
}

namespace
{
bool CookVoxelSource(const QString& sourcePath, uint32 cellSizeMicrometres, QByteArray& outBytes, QString& outError)
{
    QByteArray sourceBytes;
    const int64 limitBytes = sourcePath.endsWith(QStringLiteral(".vox"), Qt::CaseInsensitive) == true
                                 ? static_cast<int64>(voxel::MAX_MAGICA_VOXEL_BYTES)
                                 : static_cast<int64>(voxel::MAX_VOXEL_SOURCE_BYTES);
    if (ReadFileBytes(sourcePath, limitBytes, sourceBytes, outError) == false)
    {
        return false;
    }
    voxel::VoxelGrid grid;
    const bool isMagicaVoxel = sourceBytes.startsWith(MAGICA_VOXEL_PREFIX) == true;
    const voxel::VoxelResult parseResult =
        isMagicaVoxel == true ? voxel::TryImportMagicaVoxel(
                                    BorrowedView<const uint8>(reinterpret_cast<const uint8*>(sourceBytes.constData()),
                                                              static_cast<usize>(sourceBytes.size())),
                                    cellSizeMicrometres,
                                    grid)
                              : voxel::TryParseVoxelSource(
                                    std::string_view(sourceBytes.constData(), static_cast<usize>(sourceBytes.size())),
                                    grid);
    if (parseResult.IsSuccess() == false)
    {
        return Fail(outError,
                    QStringLiteral("Cannot import %1 (%2). Choose a valid .vox or .luvox.json voxel source.")
                        .arg(sourcePath, DescribeVoxelFailure(parseResult)));
    }
    Array<uint8> cooked;
    const voxel::VoxelResult cookResult = voxel::TryCookVoxelGrid(grid, cooked);
    if (cookResult.IsSuccess() == false)
    {
        return Fail(outError,
                    QStringLiteral("Cannot cook %1 (%2). Check grid and palette limits and retry.")
                        .arg(sourcePath, DescribeVoxelFailure(cookResult)));
    }
    outBytes = QByteArray(reinterpret_cast<const char*>(cooked.GetData()), static_cast<qsizetype>(cooked.GetSize()));
    return true;
}
} // namespace

bool VoxelEditSession::ImportSourceToAsset(const QString& sourcePath,
                                           const QString& destinationLuvoxPath,
                                           uint32 cellSizeMicrometres,
                                           QString& outError)
{
    QByteArray bytes;
    return CookVoxelSource(sourcePath, cellSizeMicrometres, bytes, outError) == true &&
           WriteEditorFileAtomically(destinationLuvoxPath, bytes, outError) == true;
}

bool VoxelEditSession::PrepareImport(const VoxelEditSession& current,
                                     const QString& sourcePath,
                                     uint32 cellSizeMicrometres,
                                     QString& outError)
{
    QByteArray bytes;
    if (CookVoxelSource(sourcePath, cellSizeMicrometres, bytes, outError) == false ||
        loadBytes(current.mEntityKey,
                  current.mEntityName,
                  current.mProjectRelativePath,
                  current.mAbsolutePath,
                  current.GetRequestedRevision() + 1,
                  bytes,
                  outError) == false)
    {
        return false;
    }
    // The import replaces the revision the user has open, not one another writer saved since.
    mSavedDigest = current.mSavedDigest;
    mOtherAssets = current.mOtherAssets;
    return true;
}

void VoxelEditSession::Clear() noexcept
{
    mIsOpen = false;
    mEntityKey.clear();
    mEntityName.clear();
    mProjectRelativePath.clear();
    mAbsolutePath.clear();
    mSavedDigest.clear();
    mOtherAssets.clear();
    mWorkingGrid = voxel::VoxelGrid{};
    mPublishedGrid = voxel::VoxelGrid{};
    mPublishedCache.Clear();
    mPublishedAsset = {};
    mRevisionState.Reset(0);
    mEdits.clear();
    mPendingPatches.clear();
    mWorkingRevision = 0;
    mSavedRevision = 0;
    mLastReport = voxel::VoxelEditReport{};
    mLastError.clear();
}

bool VoxelEditSession::RequestEdit(const voxel::VoxelEditRequest& request,
                                   QString& outError,
                                   bool shouldPublishImmediately,
                                   uint64* outRequestedRevisionOrNull)
{
    if (mIsOpen == false)
    {
        return failWithMessage(outError,
                               QStringLiteral("Open a Voxel Grid with a valid LUVOX asset before editing cells."));
    }
    voxel::VoxelEditPatch patch;
    const voxel::VoxelResult result = voxel::TryApplyVoxelEdit(mWorkingGrid, request, patch);
    if (result.IsSuccess() == false)
    {
        const std::string_view message = voxel::DescribeVoxelEditFailure(result, request.Operation);
        return failWithMessage(outError, QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size())));
    }
    const uint64 nextRevision = mRevisionState.RequestNext();
    patch.Revision = nextRevision;
    while (mEdits.isEmpty() == false && mEdits.last().Patch.Revision != mWorkingRevision)
    {
        mEdits.removeLast();
    }
    if (static_cast<usize>(mEdits.size()) >= MAX_VOXEL_UNDO_STEPS)
    {
        mEdits.removeFirst();
    }
    mEdits.append(Edit{ .BeforeRevision = mWorkingRevision, .Patch = patch });
    mWorkingRevision = nextRevision;
    mPendingPatches.append(foundation::Move(patch));
    mLastError.clear();
    if (outRequestedRevisionOrNull != nullptr)
    {
        *outRequestedRevisionOrNull = nextRevision;
    }
    if (shouldPublishImmediately == true)
    {
        return TryPublishPendingRebuild(nextRevision, outError, false);
    }
    return true;
}

bool VoxelEditSession::Replay(const QVector<uint64>& revisions, bool isUndo, QString& outError)
{
    uint64 head = mWorkingRevision;
    QVector<voxel::VoxelEditPatch> patches;
    for (const uint64 revision : revisions)
    {
        const Edit* foundOrNull = nullptr;
        for (const Edit& edit : mEdits)
        {
            if (edit.Patch.Revision == revision && (isUndo == true ? revision : edit.BeforeRevision) == head)
            {
                foundOrNull = &edit;
                break;
            }
        }
        if (foundOrNull == nullptr)
        {
            return failWithMessage(outError,
                                   QStringLiteral("Voxel history changed. Review the current grid and retry."));
        }
        patches.append(foundOrNull->Patch);
        head = isUndo == true ? foundOrNull->BeforeRevision : revision;
    }
    voxel::VoxelGrid candidate = mWorkingGrid;
    for (const voxel::VoxelEditPatch& patch : patches)
    {
        const voxel::VoxelResult result =
            isUndo == true ? voxel::TryUndoVoxelEdit(candidate, patch) : voxel::TryRedoVoxelEdit(candidate, patch);
        if (result.IsSuccess() == false)
        {
            return failWithMessage(outError,
                                   QStringLiteral("Cannot replay the grid edit (%1). Reload the asset and retry.")
                                       .arg(DescribeVoxelFailure(result)));
        }
    }
    mWorkingGrid = foundation::Move(candidate);
    mWorkingRevision = head;
    mPendingPatches.append(patches);
    static_cast<void>(mRevisionState.RequestNext());
    return true;
}

bool VoxelEditSession::TryPublishPendingRebuild(uint64 candidateRevision, QString& outError, bool shouldSimulateFailure)
{
    if (mIsOpen == false)
    {
        return failWithMessage(outError, QStringLiteral("No voxel asset is open. Select a Voxel Grid first."));
    }
    if (candidateRevision <= mRevisionState.GetPublishedRevision() ||
        candidateRevision != mRevisionState.GetRequestedRevision())
    {
        return failWithMessage(outError,
                               QStringLiteral("Ignored stale chunk rebuild revision %1; current request is %2 and "
                                              "published revision is %3.")
                                   .arg(candidateRevision)
                                   .arg(mRevisionState.GetRequestedRevision())
                                   .arg(mRevisionState.GetPublishedRevision()));
    }
    if (shouldSimulateFailure == true)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Chunk rebuild for revision %1 failed; keeping published revision %2 visible. Retry the "
                           "edit or save and reload the asset.")
                .arg(candidateRevision)
                .arg(mRevisionState.GetPublishedRevision()));
    }

    // Collect every changed cell across pending patches so rapid edits coalesce without rebuilding untouched chunks.
    voxel::VoxelEditPatch coalesced;
    coalesced.Revision = candidateRevision;
    for (const voxel::VoxelEditPatch& pending : mPendingPatches)
    {
        for (const voxel::VoxelCellChange& change : pending.Changes)
        {
            if (coalesced.Changes.TryAdd(change) == false)
            {
                return failWithMessage(
                    outError,
                    QStringLiteral("Not enough memory to gather touched chunks; keeping published revision %1 visible. "
                                   "Free memory and retry.")
                        .arg(mRevisionState.GetPublishedRevision()));
            }
        }
    }

    voxel::VoxelEditReport report;
    const voxel::VoxelResult updateResult = mPublishedCache.TryApplyPatchAndUpdate(mWorkingGrid, coalesced, report);
    if (updateResult.IsSuccess() == false)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Chunk rebuild failed (%1); keeping published revision %2 visible. Free memory and retry.")
                .arg(DescribeVoxelFailure(updateResult))
                .arg(mRevisionState.GetPublishedRevision()));
    }
    SharedPtr<const rr::VoxelAsset> updatedAsset;
    if (buildAssetFromGrid(mWorkingGrid, updatedAsset, outError) == false)
    {
        // Roll back the chunk cache to PublishedGrid so mesh and ray-query assets remain on the same revision.
        QString rollbackError;
        usize ignored = 0;
        static_cast<void>(mPublishedCache.TryUpdateChunks(
            mPublishedGrid,
            BorrowedView<const voxel::VoxelChunkCoordinate>(report.RebuiltChunks.GetData(),
                                                            report.RebuiltChunks.GetSize()),
            ignored));
        return failWithMessage(outError, outError + rollbackError);
    }

    mPublishedGrid = mWorkingGrid;
    mPublishedAsset = updatedAsset;
    static_cast<void>(mRevisionState.TryPublish(candidateRevision));
    mPendingPatches.clear();
    mLastReport = foundation::Move(report);
    mLastError.clear();
    return true;
}

bool VoxelEditSession::CookWorkingGrid(QByteArray& outBytes, QString& outError)
{
    if (mIsOpen == false)
    {
        return failWithMessage(outError, QStringLiteral("No voxel asset is open to save."));
    }
    Array<uint8> cookedBytes;
    const voxel::VoxelResult cookResult = voxel::TryCookVoxelGrid(mWorkingGrid, cookedBytes);
    if (cookResult.IsSuccess() == false)
    {
        return failWithMessage(outError,
                               QStringLiteral("Could not cook voxel asset before saving (%1). Fix the grid and retry.")
                                   .arg(DescribeVoxelFailure(cookResult)));
    }
    outBytes =
        QByteArray(reinterpret_cast<const char*>(cookedBytes.GetData()), static_cast<qsizetype>(cookedBytes.GetSize()));
    return true;
}

bool VoxelEditSession::Save(QString& outError, SaveFileWriter& inoutWriter)
{
    QByteArray bytes;
    if (CookWorkingGrid(bytes, outError) == false)
    {
        return false;
    }
    const WorldGridSaveResult result = SaveGridRevision(mAbsolutePath, mSavedDigest, bytes, inoutWriter);
    if (result.Status != WorldGridSaveStatus::Saved)
    {
        // A write that landed although it reported a failure is this session's own revision, not a conflict.
        const QByteArray digest = ComputeSaveDigest(bytes);
        if (result.Status == WorldGridSaveStatus::Interrupted &&
            CheckGridRevision(mAbsolutePath, digest) == WorldGridSaveStatus::Saved)
        {
            ExpectSavedDigest(digest);
        }
        return failWithMessage(outError, DescribeGridSaveFailure(mProjectRelativePath, result));
    }
    AcknowledgeSave(bytes);
    return true;
}

void VoxelEditSession::AcknowledgeSave(const QByteArray& savedBytes)
{
    ExpectSavedDigest(ComputeSaveDigest(savedBytes));
    mSavedRevision = mWorkingRevision;
    mLastError.clear();
}

void VoxelEditSession::ExpectSavedDigest(const QByteArray& digest)
{
    mSavedDigest = digest;
}

bool VoxelEditSession::SaveAsCopy(const QString& projectRelativePath,
                                  const QString& absolutePath,
                                  QString& outError,
                                  SaveFileWriter& inoutWriter)
{
    QByteArray bytes;
    if (CookWorkingGrid(bytes, outError) == false)
    {
        return false;
    }
    const WorldGridSaveResult result = CreateGridFile(absolutePath, bytes, inoutWriter);
    if (result.Status != WorldGridSaveStatus::Saved)
    {
        return failWithMessage(
            outError,
            QStringLiteral("Could not create %1%2. Your cells remain open. Check write access and "
                           "available space, then retry.")
                .arg(projectRelativePath,
                     result.Detail.isEmpty() == true ? QString() : QStringLiteral(" (%1)").arg(result.Detail)));
    }
    mOtherAssets.append(
    {
        .ProjectRelativePath = mProjectRelativePath,
        .AbsolutePath = mAbsolutePath,
        .SavedDigest = mSavedDigest,
        .SavedRevision = mSavedRevision,
    });
    mProjectRelativePath = projectRelativePath;
    mAbsolutePath = absolutePath;
    AcknowledgeSave(bytes);
    return true;
}

bool VoxelEditSession::UseAsset(const QString& projectRelativePath)
{
    for (OtherAsset& other : mOtherAssets)
    {
        if (other.ProjectRelativePath == projectRelativePath)
        {
            const OtherAsset next = other;
            other =
            {
                .ProjectRelativePath = mProjectRelativePath,
                .AbsolutePath = mAbsolutePath,
                .SavedDigest = mSavedDigest,
                .SavedRevision = mSavedRevision,
            };
            mProjectRelativePath = next.ProjectRelativePath;
            mAbsolutePath = next.AbsolutePath;
            mSavedDigest = next.SavedDigest;
            mSavedRevision = next.SavedRevision;
            return true;
        }
    }
    return false;
}

bool VoxelEditSession::ApplyToRenderScene(const math::Affine3& objectToWorld,
                                          RenderScene& inoutScene,
                                          QString& outError) const
{
    if (mIsOpen == false)
    {
        return Fail(outError, QStringLiteral("Open a Voxel Grid asset before updating the viewport."));
    }
    return ReplaceVoxelEntityInScene(mEntityKey,
                                     mEntityName,
                                     mPublishedGrid,
                                     mPublishedCache,
                                     mPublishedAsset,
                                     objectToWorld,
                                     mRevisionState.GetPublishedRevision(),
                                     inoutScene,
                                     outError);
}

bool VoxelEditSession::InspectCell(const voxel::VoxelCellCoordinate& cell,
                                   voxel::VoxelCellInspection& outInspection,
                                   bool shouldInspectWorking) const noexcept
{
    if (mIsOpen == false)
    {
        return false;
    }
    const voxel::VoxelGrid& grid = shouldInspectWorking == true ? mWorkingGrid : mPublishedGrid;
    return voxel::InspectVoxelCell(grid, cell, outInspection).IsSuccess();
}

bool VoxelEditSession::VerifyPublishedCacheMatchesCleanCook(QString& outError) const
{
    if (mIsOpen == false)
    {
        return Fail(outError, QStringLiteral("No voxel asset is open."));
    }
    const voxel::VoxelChunkCoordinate counts = voxel::GetVoxelChunkCounts(mPublishedGrid);
    voxel::VoxelChunkMesh fresh;
    for (uint32 chunkZ = 0; chunkZ < counts.Z; ++chunkZ)
    {
        for (uint32 chunkY = 0; chunkY < counts.Y; ++chunkY)
        {
            for (uint32 chunkX = 0; chunkX < counts.X; ++chunkX)
            {
                const voxel::VoxelChunkCoordinate chunk{ .X = chunkX, .Y = chunkY, .Z = chunkZ };
                if (voxel::TryBuildVoxelChunkMesh(mPublishedGrid, chunk, fresh).IsSuccess() == false)
                {
                    return Fail(outError, QStringLiteral("Could not build clean chunk mesh for comparison."));
                }
                const voxel::VoxelChunkMesh* cachedOrNull = mPublishedCache.GetChunkMeshOrNull(chunk);
                if (cachedOrNull == nullptr || AreChunkMeshesEqual(*cachedOrNull, fresh) == false)
                {
                    return Fail(outError,
                                QStringLiteral("Chunk (%1, %2, %3) differs from a clean cook.")
                                    .arg(chunkX)
                                    .arg(chunkY)
                                    .arg(chunkZ));
                }
            }
        }
    }
    return true;
}

QString VoxelEditSession::FormatStatusSummary() const
{
    if (mIsOpen == false)
    {
        return QStringLiteral("No voxel asset loaded.");
    }
    const QString dirtyText = IsDirty() == true ? QStringLiteral(" · unsaved") : QStringLiteral(" · saved");
    const QString pendingText = HasPendingRebuild() == true
                                    ? QStringLiteral(" · rebuild pending (rev %1)").arg(GetRequestedRevision())
                                    : QString();
    return QStringLiteral("Rev %1 · rebuilt %2 of %3 chunk(s) · %4 changed cell(s)%5%6")
        .arg(GetPublishedRevision())
        .arg(mLastReport.RebuiltChunkCount)
        .arg(mPublishedCache.GetLinearChunkCount())
        .arg(mLastReport.ChangedCellCount)
        .arg(dirtyText, pendingText);
}
} // namespace ludus::editor
