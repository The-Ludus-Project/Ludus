#include "internal/world_human_cook.h"
#include "internal/biome_files.h"
#include "internal/render_scene_limits.h"
#include "internal/world_human_files.h"
#include "internal/world_human_shape.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/character/human_hair.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_executor.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/content/scene_format/material.h>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>

#include <string_view>

namespace ludus::editor
{
using namespace foundation;
using namespace content::procedural;
namespace math = foundation::math;
namespace format = content::scene_format;

namespace
{
constexpr usize MEBIBYTE = usize{1} << 20U;
/// Room for a few bodies and faces, which share five stages, surfaces and every style of a library, so that returning
/// to an earlier choice is quick.
constexpr GenerationCacheLimits FACE_CACHE_LIMITS{20, 2 * MEBIBYTE};
constexpr GenerationCacheLimits APPEARANCE_CACHE_LIMITS{16, 16 * MEBIBYTE};
constexpr GenerationCacheLimits HAIR_CACHE_LIMITS{32, 16 * MEBIBYTE};
/// More stages than one human's three cooks evaluate.
constexpr usize TRACE_CAPACITY = 32;
/// Hair cards run their strands along V, a quarter turn from the tangent.
constexpr float32 STRAND_DIRECTION_DEGREES = 90;
constexpr usize POSITION_COMPONENTS = 3;
constexpr usize RGB_TEXEL_BYTES = 3;
constexpr usize RGBA_TEXEL_BYTES = 4;
/// Surface-map channels in internal/render_scene.h order, after the two of the normal.
constexpr usize ROUGHNESS_CHANNEL = 2;
constexpr usize METALLIC_CHANNEL = 3;
/// Green holds the roughness of a cooked roughness texture.
constexpr usize GREEN_CHANNEL = 1;
/// A multiplier of one in an 8-bit map.
constexpr uint8 FULL_CODE = 255;

math::Vector4 ToTint(const math::Vector3d& color)
{
    return {static_cast<float32>(color.X), static_cast<float32>(color.Y), static_cast<float32>(color.Z), 1};
}

/// Whether the recipe shapes the body. A World saved before body recipes keeps the family's own, which a neutral recipe
/// reproduces exactly.
bool HasBody(const HumanRecipe& recipe)
{
    return recipe.Build.isEmpty() == false || recipe.BuildChanges.isEmpty() == false;
}

/// One drawn part, with images by index into HumanParts::Textures.
struct HumanPart final
{
    QString Name;
    PreviewMesh Mesh;
    PreviewSurface Surface;
};
struct HumanParts final
{
    QVector<HumanPart> Parts;
    QVector<PreviewTexture> Textures;
};

/// Every file a cook reads.
struct HumanCookFiles final
{
    HumanShapeFiles Shape;
    HumanSurfaceFiles Surface;
    QByteArray Appearance;
    QByteArray Library;
    HumanDeclaredFiles Hair;
};

bool ReadHumanCookFiles(const QString& projectRoot,
                        const HumanRecipe& recipe,
                        HumanCookFiles& outFiles,
                        QString& outError)
{
    HumanCookFiles files;
    Array<content::ResourcePath> hairNames;
    HumanHairReport report;
    if (ReadHumanFamilyFiles(projectRoot, recipe.Folder, HasBody(recipe), files.Shape, outError) == false ||
        ReadHumanFaceRecipe(projectRoot, recipe, files.Shape, outError) == false ||
        ReadHumanBodyRecipe(projectRoot, recipe, files.Shape, outError) == false ||
        ReadHumanSurfaceFiles(projectRoot, recipe.Folder, files.Surface, outError) == false ||
        ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, recipe.Appearance),
                         files.Appearance,
                         outError,
                         static_cast<int64>(MAX_HUMAN_APPEARANCE_BYTES)) == false ||
        ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, QStringLiteral("hair.json")),
                         files.Library,
                         outError,
                         static_cast<int64>(MAX_HUMAN_HAIR_BYTES)) == false)
    {
        return false;
    }
    if (TryListHumanHairFiles(BorrowBytes(files.Library), hairNames, report) != GenerationStatus::Success)
    {
        outError = DescribeHumanHairReport(report);
        return false;
    }
    if (ReadHumanDeclaredFiles(projectRoot,
                               recipe.Folder,
                               hairNames,
                               math::Max(MAX_HUMAN_HAIR_PART_BYTES, MAX_HUMAN_MAP_BYTES),
                               files.Hair,
                               outError) == false)
    {
        return false;
    }
    outFiles = Move(files);
    return true;
}

/// Digest of every file and choice a cook depends on.
QByteArray IdentifyHuman(const HumanCookFiles& files, const HumanRecipe& recipe)
{
    QCryptographicHash identity(QCryptographicHash::Sha256);
    QVector<QByteArray> parts{files.Shape.Family,
                              files.Shape.Mesh,
                              files.Shape.Face,
                              files.Shape.FaceTargets,
                              files.Shape.FaceRecipe,
                              files.Shape.Body,
                              files.Shape.BodyTargets,
                              files.Shape.BodyRecipe,
                              files.Surface.Surface,
                              files.Surface.SurfaceMesh,
                              files.Appearance,
                              files.Library};
    parts += files.Surface.Maps.Bytes + files.Hair.Bytes;
    for (const QByteArray& bytes : parts)
    {
        identity.addData(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
    }
    identity.addData(QJsonDocument(MakeHumanComponent(recipe)).toJson(QJsonDocument::Compact));
    return identity.result();
}

/// Every part keeps its origin in its vertices, so all parts share the entity's Transform while it is dragged or
/// posed by a Sequencer track.
PreviewMesh MakeMesh(const QString& id, const HumanSlotMesh& source)
{
    PreviewMesh mesh;
    mesh.Id = id;
    const math::Vector3 origin{static_cast<float32>(source.Origin.X),
                               static_cast<float32>(source.Origin.Y),
                               static_cast<float32>(source.Origin.Z)};
    const qsizetype count = static_cast<qsizetype>(source.Positions.GetSize() / POSITION_COMPONENTS);
    mesh.Positions.reserve(count);
    mesh.Normals.reserve(count);
    mesh.Uvs.reserve(count);
    for (usize i = 0; i < static_cast<usize>(count); ++i)
    {
        const usize first = i * POSITION_COMPONENTS;
        mesh.Positions.append(
            origin + math::Vector3{source.Positions[first], source.Positions[first + 1], source.Positions[first + 2]});
        mesh.Normals.append({source.Normals[first], source.Normals[first + 1], source.Normals[first + 2]});
        mesh.Uvs.append({source.TextureCoordinates[i * 2], source.TextureCoordinates[(i * 2) + 1]});
    }
    mesh.Indices.reserve(static_cast<qsizetype>(source.Indices.GetSize()));
    for (const uint32 index : source.Indices)
    {
        mesh.Indices.append(index);
    }
    return mesh;
}

/// Copy tightly packed texels into an image the scene owns.
bool TryMakeImage(const Array<uint8>& texels, uint32 size, usize texelBytes, QImage& outImage)
{
    const int32 extent = static_cast<int32>(size);
    const QImage borrowed(texels.GetData(),
                          extent,
                          extent,
                          static_cast<qsizetype>(static_cast<usize>(size) * texelBytes),
                          texelBytes == RGB_TEXEL_BYTES ? QImage::Format_RGB888 : QImage::Format_RGBA8888);
    // The borrowed texels end with the caller, so the result must be a copy even where the format already matches.
    outImage = borrowed.convertToFormat(QImage::Format_RGBA8888).copy();
    return outImage.isNull() == false;
}

/// Pack the skin's normal and roughness textures into one surface map: RG normal, B roughness, A metallic.
bool TryMakeSurfaceMap(const HumanTextureImage& normal, const HumanTextureImage& roughness, QImage& outImage)
{
    QImage image;
    if (normal.Size == 0 || roughness.Size == 0 ||
        TryMakeImage(normal.Texels, normal.Size, RGB_TEXEL_BYTES, image) == false)
    {
        return false;
    }
    for (usize row = 0; row < normal.Size; ++row)
    {
        uint8* texels = image.scanLine(static_cast<int32>(row));
        const usize sourceRow = row * roughness.Size / normal.Size;
        for (usize column = 0; column < normal.Size; ++column)
        {
            const usize source = (sourceRow * roughness.Size) + (column * roughness.Size / normal.Size);
            texels[(column * RGBA_TEXEL_BYTES) + ROUGHNESS_CHANNEL] =
                roughness.Texels[(source * RGB_TEXEL_BYTES) + GREEN_CHANNEL];
            texels[(column * RGBA_TEXEL_BYTES) + METALLIC_CHANNEL] = FULL_CODE;
        }
    }
    outImage = Move(image);
    return true;
}
} // namespace

/// Caches and accepted results of one Generated Human. Extractions of the same World may overlap, so a cook holds the
/// mutex from its first read to its last.
class HumanCookSession final
{
public:
    [[nodiscard]] bool Cook(const QString& projectRoot,
                            const HumanPlacement& placement,
                            HumanParts& outParts,
                            QByteArray& outIdentity,
                            QString& outError)
    {
        const QMutexLocker<QMutex> lock(&mMutex);
        HumanCookFiles files;
        HumanCookFailure failure;
        if (ReadHumanCookFiles(projectRoot, placement.Recipe, files, outError) == false)
        {
            return false;
        }
        if (runStages(files, placement.Recipe, failure) == false)
        {
            outError = failure.Problem;
            return false;
        }
        HumanParts parts;
        if (appendFace(placement.Id, parts) == false || appendHair(placement.Id, parts) == false)
        {
            outError = QStringLiteral("Free memory, then try again.");
            return false;
        }
        outIdentity = IdentifyHuman(files, placement.Recipe);
        outParts = Move(parts);
        return true;
    }

    [[nodiscard]] bool Check(const QString& projectRoot, const HumanRecipe& recipe, HumanCookFailure& outFailure)
    {
        const QMutexLocker<QMutex> lock(&mMutex);
        HumanCookFiles files;
        HumanCookFailure failure;
        const bool isCooked = ReadHumanCookFiles(projectRoot, recipe, files, failure.Problem) == true &&
                              runStages(files, recipe, failure) == true;
        outFailure = failure;
        return isCooked;
    }

    [[nodiscard]] uint32 GetExecutedStages()
    {
        const QMutexLocker<QMutex> lock(&mMutex);
        uint32 count = 0;
        for (const GenerationStageRecord& record : mTrace.GetRecords())
        {
            count += record.Outcome == GenerationStageOutcome::Executed ? 1U : 0U;
        }
        return count;
    }

private:
    [[nodiscard]] bool runStages(const HumanCookFiles& files, const HumanRecipe& recipe, HumanCookFailure& outFailure)
    {
        mTrace.Clear();
        const QVector<HumanMapInput> maps = BorrowHumanMaps(files.Surface.Maps);
        QVector<HumanHairFile> hair;
        for (qsizetype i = 0; i < files.Hair.Names.size(); ++i)
        {
            const QByteArray& name = files.Hair.Names[i];
            hair.append({{name.constData(), static_cast<usize>(name.size())}, BorrowBytes(files.Hair.Bytes[i])});
        }
        const HumanAppearanceInputs appearanceInputs
        {
            .Face = files.Shape.Borrow(),
            .Surface = BorrowBytes(files.Surface.Surface),
            .SurfaceMesh = BorrowBytes(files.Surface.SurfaceMesh),
            .Maps = {maps.constData(), static_cast<usize>(maps.size())},
            .Appearance = BorrowBytes(files.Appearance),
        };
        const QByteArray hairRecipe = MakeHumanHairDocument(recipe);
        const HumanHairInputs hairInputs
        {
            .Face = appearanceInputs.Face,
            .Surface = appearanceInputs.Surface,
            .SurfaceMesh = appearanceInputs.SurfaceMesh,
            .Library = BorrowBytes(files.Library),
            .Files = {hair.constData(), static_cast<usize>(hair.size())},
            .Recipe = BorrowBytes(hairRecipe),
        };
        HumanAppearanceReport appearanceReport;
        HumanHairReport hairReport;
        if (TryCookHumanFace(appearanceInputs.Face, mFaceCoordinator, mTrace, mFace, outFailure.Shape) !=
            GenerationStatus::Success)
        {
            outFailure.Stage = HumanCookStage::Shape;
            outFailure.Problem = DescribeHumanFaceReport(outFailure.Shape);
            return false;
        }
        if (TryCookHumanAppearance(appearanceInputs,
                                   mFace,
                                   mAppearanceCoordinator,
                                   mTrace,
                                   mAppearance,
                                   appearanceReport) != GenerationStatus::Success)
        {
            outFailure.Stage = HumanCookStage::Skin;
            outFailure.Problem = DescribeHumanAppearanceReport(appearanceReport);
            return false;
        }
        if (TryCookHumanHair(hairInputs, mFace, mHairCoordinator, mTrace, mHair, hairReport) !=
            GenerationStatus::Success)
        {
            outFailure.Stage = HumanCookStage::Hair;
            outFailure.Region = hairReport.Region;
            outFailure.Problem = DescribeHumanHairReport(hairReport);
            return false;
        }
        return true;
    }

    [[nodiscard]] bool appendFace(const QString& id, HumanParts& inoutParts) const
    {
        const GenerationManifest& accepted = mAppearanceCoordinator.GetAccepted();
        StaticArray<HumanTextureImage, HUMAN_TEXTURE_COUNT> images;
        for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
        {
            if (TryReadHumanTexture(accepted, static_cast<HumanTexture>(i), images[i]) == false)
            {
                return false;
            }
        }
        const auto addTexture = [&id, &inoutParts](const QString& name, const QImage& image, bool isLinear) {
            inoutParts.Textures.append({QStringLiteral("human:%1:%2").arg(id, name), image, isLinear});
            return static_cast<int32>(inoutParts.Textures.size() - 1);
        };
        const auto addColor = [&images, &addTexture](const QString& name, HumanTexture texture, int32& outIndex) {
            const HumanTextureImage& source = images[static_cast<usize>(texture)];
            QImage image;
            if (TryMakeImage(source.Texels, source.Size, RGB_TEXEL_BYTES, image) == false)
            {
                return false;
            }
            outIndex = addTexture(name, image, false);
            return true;
        };
        for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
        {
            const HumanSlot slot = static_cast<HumanSlot>(i);
            HumanSlotMesh mesh;
            if (TryReadHumanSlotMesh(accepted, slot, mesh) == false)
            {
                return false;
            }
            const HumanSlotAssignment& assignment = mAppearance.Slots[i];
            HumanPart part;
            part.Name = ToQString(GetHumanSlotName(slot));
            part.Mesh = MakeMesh(QStringLiteral("human:%1:%2").arg(id, part.Name), mesh);
            part.Surface.Tint = ToTint(assignment.BaseColor);
            part.Surface.Roughness = static_cast<float32>(assignment.Roughness);
            if (slot == HumanSlot::Skin)
            {
                QImage surfaceMap;
                if (addColor(QStringLiteral("skin"), HumanTexture::SkinColor, part.Surface.Texture) == false ||
                    TryMakeSurfaceMap(images[static_cast<usize>(HumanTexture::SkinNormal)],
                                      images[static_cast<usize>(HumanTexture::SkinRoughness)],
                                      surfaceMap) == false)
                {
                    return false;
                }
                part.Surface.SurfaceTexture = addTexture(QStringLiteral("skin-surface"), surfaceMap, true);
                part.Surface.NormalScale = 1;
                part.Surface.Scattering.Model = format::MaterialModel::Skin;
                part.Surface.Scattering.K = {{static_cast<float32>(assignment.ScatteringDistance.X),
                                              static_cast<float32>(assignment.ScatteringDistance.Y),
                                              static_cast<float32>(assignment.ScatteringDistance.Z)}};
            }
            if (slot == HumanSlot::LeftEye || slot == HumanSlot::RightEye)
            {
                const bool isLeft = slot == HumanSlot::LeftEye;
                if (addColor(isLeft == true ? QStringLiteral("left-iris") : QStringLiteral("right-iris"),
                             isLeft == true ? HumanTexture::LeftIris : HumanTexture::RightIris,
                             part.Surface.Texture) == false)
                {
                    return false;
                }
                const HumanEyeOptics& eye = mAppearance.Eye;
                part.Surface.Scattering = format::MakeEyeScattering(
                {
                    .CorneaIndex = static_cast<float32>(eye.CorneaIndex),
                    .IrisRadius = static_cast<float32>(eye.IrisRadius),
                    .LimbusRadius = static_cast<float32>(eye.LimbusRadius),
                    .IrisDepth = static_cast<float32>(eye.IrisDepth),
                    .Wetness = static_cast<float32>(eye.Wetness),
                });
            }
            part.Surface.FlatTint = part.Surface.Tint;
            inoutParts.Parts.append(part);
        }
        return true;
    }
    [[nodiscard]] bool appendHair(const QString& id, HumanParts& inoutParts) const
    {
        const GenerationManifest& accepted = mHairCoordinator.GetAccepted();
        int32 strands = -1;
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            const HumanHairAssignment& assignment = mHair.Regions[i];
            if (assignment.IsExcluded == true)
            {
                continue;
            }
            const HumanHairRegion region = static_cast<HumanHairRegion>(i);
            if (strands < 0)
            {
                HumanHairTexture texture;
                QImage image;
                if (TryReadHumanHairTexture(accepted, texture) == false ||
                    TryMakeImage(texture.Texels, texture.Size, RGBA_TEXEL_BYTES, image) == false)
                {
                    return false;
                }
                strands = static_cast<int32>(inoutParts.Textures.size());
                inoutParts.Textures.append({QStringLiteral("human:%1:strands").arg(id), image, false});
            }
            HumanHairMesh hair;
            if (TryReadHumanHairMesh(accepted, region, hair) == false)
            {
                return false;
            }
            HumanPart part;
            part.Name = GetHumanRegionName(region);
            part.Mesh = MakeMesh(QStringLiteral("human:%1:%2").arg(id, part.Name), hair.Mesh);
            part.Surface.Texture = strands;
            part.Surface.Tint = ToTint(assignment.BaseColor);
            part.Surface.FlatTint = part.Surface.Tint;
            part.Surface.Roughness = static_cast<float32>(assignment.Roughness);
            part.Surface.IsAlphaMasked = true;
            part.Surface.AlphaCutoff = static_cast<float32>(mHair.AlphaCutoff);
            part.Surface.Scattering =
                format::MakeHairCardScattering({ .StrandDirectionDegrees = STRAND_DIRECTION_DEGREES });
            inoutParts.Parts.append(part);
        }
        return true;
    }

    QMutex mMutex;
    MemoryGenerationCacheStore mFaceStore{FACE_CACHE_LIMITS};
    MemoryGenerationCacheStore mAppearanceStore{APPEARANCE_CACHE_LIMITS};
    MemoryGenerationCacheStore mHairStore{HAIR_CACHE_LIMITS};
    GenerationCoordinator mFaceCoordinator{mFaceStore};
    GenerationCoordinator mAppearanceCoordinator{mAppearanceStore};
    GenerationCoordinator mHairCoordinator{mHairStore};
    GenerationTrace mTrace{TRACE_CAPACITY};
    HumanFace mFace;
    HumanAppearance mAppearance;
    HumanHair mHair;
};

bool AppendHumanToScene(const QString& projectRoot,
                        const HumanPlacement& placement,
                        const WorldHumanCache& previous,
                        RenderScene& inoutScene,
                        QByteArray& inoutAssetsIdentity,
                        QString& outError)
{
    QSharedPointer<HumanCookSession> session = previous.value(placement.Id);
    if (session.isNull() == true)
    {
        session = QSharedPointer<HumanCookSession>::create();
    }
    HumanParts human;
    QByteArray identity;
    if (session->Cook(projectRoot, placement, human, identity, outError) == false)
    {
        return false;
    }
    const auto exceeds = [](qsizetype existing, qsizetype added, usize limit) {
        return static_cast<usize>(existing) + static_cast<usize>(added) > limit;
    };
    if (exceeds(inoutScene.Meshes.size(), human.Parts.size(), MAX_PREVIEW_MESHES) == true ||
        exceeds(inoutScene.Objects.size(), human.Parts.size(), MAX_PREVIEW_OBJECTS) == true ||
        exceeds(inoutScene.Surfaces.size(), human.Parts.size(), MAX_PREVIEW_SURFACES) == true ||
        exceeds(inoutScene.Textures.size(), human.Textures.size(), MAX_PREVIEW_TEXTURES) == true)
    {
        outError = QStringLiteral("The World has too many meshes or materials for another human. Remove a Generated "
                                  "Human or another object.");
        return false;
    }
    const int32 firstTexture = static_cast<int32>(inoutScene.Textures.size());
    inoutScene.Textures.append(human.Textures);
    for (const HumanPart& part : human.Parts)
    {
        PreviewSurface surface = part.Surface;
        surface.Texture = surface.Texture < 0 ? -1 : surface.Texture + firstTexture;
        surface.SurfaceTexture = surface.SurfaceTexture < 0 ? -1 : surface.SurfaceTexture + firstTexture;
        PreviewObject object;
        object.Id = placement.Id;
        object.Name = QStringLiteral("%1 · %2").arg(placement.Name, part.Name);
        object.Mesh = static_cast<int32>(inoutScene.Meshes.size());
        object.Texture = surface.Texture;
        object.Surface = static_cast<int32>(inoutScene.Surfaces.size());
        object.Transform = placement.HumanToWorld;
        object.IsHumanPart = true;
        inoutScene.Meshes.append(part.Mesh);
        inoutScene.Surfaces.append(surface);
        inoutScene.Objects.append(object);
    }
    inoutScene.Humans.insert(placement.Id, session);
    inoutAssetsIdentity += identity;
    return true;
}

QByteArray DescribeHumanFiles(const QString& projectRoot, const HumanRecipe& recipe)
{
    const QDir root(projectRoot);
    const QString surfaceFile = QStringLiteral("surface.json");
    const QString libraryFile = QStringLiteral("hair.json");
    QStringList files{QStringLiteral("family.json"),
                      QStringLiteral("mesh.json"),
                      QStringLiteral("face.json"),
                      QStringLiteral("face-targets.json"),
                      recipe.Face,
                      surfaceFile,
                      QStringLiteral("surface-mesh.json"),
                      recipe.Appearance,
                      libraryFile};
    if (HasBody(recipe) == true)
    {
        files += {QStringLiteral("body.json"), QStringLiteral("targets.json"), recipe.Build};
    }
    // A manifest that cannot be read names no files; its own entry still changes once it is repaired.
    QString ignoredError;
    QByteArray manifest;
    Array<content::ResourcePath> names;
    const auto appendNames = [&files, &names]() {
        for (const content::ResourcePath& name : names)
        {
            files.append(ToQString(name.View()));
        }
    };
    HumanAppearanceReport appearanceReport;
    if (ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, surfaceFile),
                         manifest,
                         ignoredError,
                         static_cast<int64>(MAX_HUMAN_SURFACE_BYTES)) == true &&
        TryListHumanMaps(BorrowBytes(manifest), names, appearanceReport) == GenerationStatus::Success)
    {
        appendNames();
    }
    HumanHairReport hairReport;
    if (ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, libraryFile),
                         manifest,
                         ignoredError,
                         static_cast<int64>(MAX_HUMAN_HAIR_BYTES)) == true &&
        TryListHumanHairFiles(BorrowBytes(manifest), names, hairReport) == GenerationStatus::Success)
    {
        appendNames();
    }
    QCryptographicHash state(QCryptographicHash::Sha256);
    for (const QString& file : files)
    {
        const QFileInfo info(root.absoluteFilePath(GetHumanFilePath(recipe.Folder, file)));
        const int64 modified = info.exists() == true ? info.lastModified().toMSecsSinceEpoch() : -1;
        state.addData(QStringLiteral("%1|%2|%3\n").arg(file).arg(info.size()).arg(modified).toUtf8());
    }
    return state.result();
}

uint32 GetExecutedHumanStages(HumanCookSession& inoutSession)
{
    return inoutSession.GetExecutedStages();
}

QSharedPointer<HumanCookSession> MakeHumanCookSession()
{
    return QSharedPointer<HumanCookSession>::create();
}

bool CheckHumanCook(HumanCookSession& inoutSession,
                    const QString& projectRoot,
                    const HumanRecipe& recipe,
                    HumanCookFailure& outFailure)
{
    return inoutSession.Check(projectRoot, recipe, outFailure);
}
} // namespace ludus::editor
