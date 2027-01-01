#include "internal/world_human_cook.h"
#include "internal/render_scene_limits.h"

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
/// Room for a few faces, surfaces and every style of a library, so that returning to an earlier choice is quick.
constexpr GenerationCacheLimits FACE_CACHE_LIMITS{8, MEBIBYTE};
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

QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

BorrowedView<const uint8> Borrow(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

math::Vector4 ToTint(const math::Vector3d& color)
{
    return {static_cast<float32>(color.X), static_cast<float32>(color.Y), static_cast<float32>(color.Z), 1};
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

/// Files a manifest names. A missing one is left out: the cook reports it only if a choice needs it.
struct DeclaredFiles final
{
    QVector<QByteArray> Names;
    QVector<QByteArray> Bytes;
};

QString DescribeFaceReport(const HumanFaceReport& report)
{
    const QString control = GetHumanChoiceName(ToText(report.FirstControl.View()));
    switch (report.Issue)
    {
        case HumanFaceIssue::InvalidDocument:
            return QStringLiteral("The family, face or face recipe is malformed. Restore the folder's files.");
        case HumanFaceIssue::StaleTargets:
            return QStringLiteral("The face files come from different revisions. Restore the folder's files from one "
                                  "revision.");
        case HumanFaceIssue::UnknownControl:
            return QStringLiteral("The face recipe sets “%1”, which this face does not have. Remove it or choose "
                                  "another face.")
                .arg(control);
        case HumanFaceIssue::ControlOutOfRange:
            return QStringLiteral("The face recipe sets “%1” to %2. Use a value from %3 to %4, or choose another face.")
                .arg(control)
                .arg(report.Value)
                .arg(report.SupportedMinimum)
                .arg(report.SupportedMaximum);
        case HumanFaceIssue::None:
            return QStringLiteral("The face could not be cooked. Free memory, then try again.");
        default:
            break;
    }
    return report.HasRepair == true
               ? QStringLiteral("The face does not keep its shape. Set “%1” to %2 in the face recipe, or choose "
                                "another face.")
                     .arg(GetHumanChoiceName(ToText(report.RepairControl.View())))
                     .arg(report.RepairValue)
               : QStringLiteral("The face does not keep its shape. Choose another face.");
}

QString DescribeAppearanceReport(const HumanAppearanceReport& report)
{
    const QString file = ToText(report.File.View());
    const QString choice = ToText(report.Choice.View());
    const QString slot = ToText(GetHumanSlotName(report.Slot));
    switch (report.Issue)
    {
        case HumanAppearanceIssue::InvalidFace:
            return DescribeFaceReport(report.Face);
        case HumanAppearanceIssue::InvalidDocument:
            return QStringLiteral("The surface or appearance recipe is malformed. Restore the folder's files.");
        case HumanAppearanceIssue::StaleSurface:
            return QStringLiteral("The surface was made for another face. Restore the folder's files from one "
                                  "revision.");
        case HumanAppearanceIssue::UnknownChoice:
            return QStringLiteral("The surface has no “%1” for %2. Edit the appearance recipe or choose another "
                                  "appearance.")
                .arg(choice, slot);
        case HumanAppearanceIssue::StrengthOutOfRange:
            return QStringLiteral("The appearance recipe sets “%1” to %2. Use %3, or choose another appearance.")
                .arg(choice)
                .arg(report.Value)
                .arg(report.RepairValue);
        case HumanAppearanceIssue::MissingMap:
            return QStringLiteral("%1 needs %2, which is missing. Restore the file or choose another appearance.")
                .arg(slot, file);
        case HumanAppearanceIssue::ChangedMap:
            return QStringLiteral("%1 changed after the surface recorded it. Restore the file or choose another "
                                  "appearance.")
                .arg(file);
        case HumanAppearanceIssue::WrongUvRevision:
        case HumanAppearanceIssue::WrongEncoding:
        case HumanAppearanceIssue::InvalidMap:
            return QStringLiteral("%1 does not match the surface's description of it. Restore the file or choose "
                                  "another appearance.")
                .arg(file);
        case HumanAppearanceIssue::None:
            return QStringLiteral("The skin and eyes could not be cooked. Free memory, then try again.");
        default:
            break;
    }
    return QStringLiteral("The skin does not fit this face. Choose another face or appearance.");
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
        mTrace.Clear();
        QCryptographicHash identity(QCryptographicHash::Sha256);
        const HumanRecipe& recipe = placement.Recipe;
        const auto read = [&projectRoot, &recipe, &identity, &outError](const QString& file,
                                                                        usize maximumBytes,
                                                                        QByteArray& outBytes) {
            if (ReadProjectAsset(projectRoot,
                                 GetHumanFilePath(recipe.Folder, file),
                                 outBytes,
                                 outError,
                                 static_cast<int64>(maximumBytes)) == false)
            {
                return false;
            }
            identity.addData(QCryptographicHash::hash(outBytes, QCryptographicHash::Sha256));
            return true;
        };
        const auto readDeclared = [&projectRoot, &recipe, &read](const Array<content::ResourcePath>& names,
                                                                 usize maximumBytes,
                                                                 DeclaredFiles& outFiles) {
            for (const content::ResourcePath& name : names)
            {
                const QString file = ToText(name.View());
                const QString path = GetHumanFilePath(recipe.Folder, file);
                if (QFileInfo::exists(QDir(projectRoot).absoluteFilePath(path)) == false)
                {
                    continue;
                }
                QByteArray bytes;
                if (read(file, maximumBytes, bytes) == false)
                {
                    return false;
                }
                outFiles.Names.append(file.toUtf8());
                outFiles.Bytes.append(bytes);
            }
            return true;
        };
        QByteArray family;
        QByteArray mesh;
        QByteArray faceManifest;
        QByteArray targets;
        QByteArray faceRecipe;
        QByteArray surface;
        QByteArray surfaceMesh;
        QByteArray appearanceRecipe;
        QByteArray library;
        if (read(QStringLiteral("family.json"), MAX_HUMAN_MANIFEST_BYTES, family) == false ||
            read(QStringLiteral("mesh.json"), MAX_HUMAN_MESH_BYTES, mesh) == false ||
            read(QStringLiteral("face.json"), MAX_HUMAN_FACE_BYTES, faceManifest) == false ||
            read(QStringLiteral("face-targets.json"), MAX_HUMAN_FACE_TARGETS_BYTES, targets) == false ||
            read(recipe.Face, MAX_HUMAN_FACE_RECIPE_BYTES, faceRecipe) == false ||
            read(QStringLiteral("surface.json"), MAX_HUMAN_SURFACE_BYTES, surface) == false ||
            read(QStringLiteral("surface-mesh.json"), MAX_HUMAN_SURFACE_MESH_BYTES, surfaceMesh) == false ||
            read(recipe.Appearance, MAX_HUMAN_APPEARANCE_BYTES, appearanceRecipe) == false ||
            read(QStringLiteral("hair.json"), MAX_HUMAN_HAIR_BYTES, library) == false)
        {
            return false;
        }
        Array<content::ResourcePath> mapNames;
        HumanAppearanceReport appearanceReport;
        if (TryListHumanMaps(Borrow(surface), mapNames, appearanceReport) != GenerationStatus::Success)
        {
            outError = DescribeAppearanceReport(appearanceReport);
            return false;
        }
        Array<content::ResourcePath> hairNames;
        HumanHairReport hairReport;
        if (TryListHumanHairFiles(Borrow(library), hairNames, hairReport) != GenerationStatus::Success)
        {
            outError = DescribeHumanHairReport(hairReport);
            return false;
        }
        DeclaredFiles maps;
        DeclaredFiles hairFiles;
        if (readDeclared(mapNames, MAX_HUMAN_MAP_BYTES, maps) == false ||
            readDeclared(hairNames, math::Max(MAX_HUMAN_HAIR_PART_BYTES, MAX_HUMAN_MAP_BYTES), hairFiles) == false)
        {
            return false;
        }
        QVector<HumanMapInput> mapInputs;
        for (qsizetype i = 0; i < maps.Names.size(); ++i)
        {
            const QByteArray& name = maps.Names[i];
            mapInputs.append({{name.constData(), static_cast<usize>(name.size())}, Borrow(maps.Bytes[i])});
        }
        QVector<HumanHairFile> hairInputs;
        for (qsizetype i = 0; i < hairFiles.Names.size(); ++i)
        {
            const QByteArray& name = hairFiles.Names[i];
            hairInputs.append({{name.constData(), static_cast<usize>(name.size())}, Borrow(hairFiles.Bytes[i])});
        }
        const HumanFaceInputs faceInputs
        {
            .Family = Borrow(family),
            .Mesh = Borrow(mesh),
            .Face = Borrow(faceManifest),
            .Targets = Borrow(targets),
            .Recipe = Borrow(faceRecipe),
        };
        const HumanAppearanceInputs appearanceInputs
        {
            .Face = faceInputs,
            .Surface = Borrow(surface),
            .SurfaceMesh = Borrow(surfaceMesh),
            .Maps = {mapInputs.constData(), static_cast<usize>(mapInputs.size())},
            .Appearance = Borrow(appearanceRecipe),
        };
        const QByteArray hairRecipe = MakeHumanHairDocument(recipe);
        const HumanHairInputs hairCookInputs
        {
            .Face = faceInputs,
            .Surface = Borrow(surface),
            .SurfaceMesh = Borrow(surfaceMesh),
            .Library = Borrow(library),
            .Files = {hairInputs.constData(), static_cast<usize>(hairInputs.size())},
            .Recipe = Borrow(hairRecipe),
        };
        HumanFaceReport faceReport;
        if (TryCookHumanFace(faceInputs, mFaceCoordinator, mTrace, mFace, faceReport) != GenerationStatus::Success)
        {
            outError = DescribeFaceReport(faceReport);
            return false;
        }
        if (TryCookHumanAppearance(appearanceInputs,
                                   mFace,
                                   mAppearanceCoordinator,
                                   mTrace,
                                   mAppearance,
                                   appearanceReport) != GenerationStatus::Success)
        {
            outError = DescribeAppearanceReport(appearanceReport);
            return false;
        }
        if (TryCookHumanHair(hairCookInputs, mFace, mHairCoordinator, mTrace, mHair, hairReport) !=
            GenerationStatus::Success)
        {
            outError = DescribeHumanHairReport(hairReport);
            return false;
        }
        HumanParts parts;
        if (appendFace(placement.Id, parts) == false || appendHair(placement.Id, parts) == false)
        {
            outError = QStringLiteral("Free memory, then try again.");
            return false;
        }
        identity.addData(QJsonDocument(MakeHumanComponent(recipe)).toJson(QJsonDocument::Compact));
        outIdentity = identity.result();
        outParts = Move(parts);
        return true;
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
            part.Name = ToText(GetHumanSlotName(slot));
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
    // A manifest that cannot be read names no files; its own entry still changes once it is repaired.
    QString ignoredError;
    QByteArray manifest;
    Array<content::ResourcePath> names;
    const auto appendNames = [&files, &names]() {
        for (const content::ResourcePath& name : names)
        {
            files.append(ToText(name.View()));
        }
    };
    HumanAppearanceReport appearanceReport;
    if (ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, surfaceFile),
                         manifest,
                         ignoredError,
                         static_cast<int64>(MAX_HUMAN_SURFACE_BYTES)) == true &&
        TryListHumanMaps(Borrow(manifest), names, appearanceReport) == GenerationStatus::Success)
    {
        appendNames();
    }
    HumanHairReport hairReport;
    if (ReadProjectAsset(projectRoot,
                         GetHumanFilePath(recipe.Folder, libraryFile),
                         manifest,
                         ignoredError,
                         static_cast<int64>(MAX_HUMAN_HAIR_BYTES)) == true &&
        TryListHumanHairFiles(Borrow(manifest), names, hairReport) == GenerationStatus::Success)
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
} // namespace ludus::editor
