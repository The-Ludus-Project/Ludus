#include "internal/world_human_files.h"
#include "internal/biome_files.h"
#include "internal/render_scene.h"
#include "internal/world_human_shape.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
using namespace foundation;
using namespace content::procedural;

namespace
{
const QString CONTROLS = QStringLiteral("controls");
const QString MEASUREMENTS = QStringLiteral("measurements");
const QString BODY_FILE = QStringLiteral("body.json");
/// The family's own body: nothing set, nothing measured.
constexpr QByteArrayView NEUTRAL_BODY_RECIPE{R"({"schema":1,"controls":{},"measurements":{}})"};

/// The recipe with the changed controls in it. A document that is no recipe stays as it is, so that the cook names it.
/// @param calibration Measurement to control, from `body.json`: a changed control replaces the measurement that set it.
QByteArray Merge(const QByteArray& bytes, const HumanControlValues& changes, const QJsonObject& calibration)
{
    QJsonObject recipe = QJsonDocument::fromJson(bytes).object();
    if (changes.isEmpty() == true || recipe.value(CONTROLS).isObject() == false)
    {
        return bytes;
    }
    QJsonObject controls = recipe.value(CONTROLS).toObject();
    for (HumanControlValues::const_iterator change = changes.cbegin(); change != changes.cend(); ++change)
    {
        controls.insert(change.key(), change.value());
    }
    recipe.insert(CONTROLS, controls);
    if (recipe.value(MEASUREMENTS).isObject() == true)
    {
        QJsonObject measurements = recipe.value(MEASUREMENTS).toObject();
        for (const QString& measurement : calibration.keys())
        {
            if (changes.contains(calibration.value(measurement).toString()) == true)
            {
                measurements.remove(measurement);
            }
        }
        recipe.insert(MEASUREMENTS, measurements);
    }
    return QJsonDocument(recipe).toJson(QJsonDocument::Compact);
}

/// Reads the files of one folder until the first failure.
class FolderReader final
{
public:
    FolderReader(const QString& projectRoot, const QString& folder, QString& outError)
        : mProjectRoot(projectRoot), mFolder(folder), mError(outError)
    {
    }
    [[nodiscard]] bool Read(const QString& file, usize maximumBytes, QByteArray& outBytes)
    {
        return ReadProjectAsset(mProjectRoot,
                                GetHumanFilePath(mFolder, file),
                                outBytes,
                                mError,
                                static_cast<int64>(maximumBytes));
    }

private:
    const QString& mProjectRoot;
    const QString& mFolder;
    QString& mError;
};

bool DoesExist(const QString& projectRoot, const QString& folder, const QString& file)
{
    return QFileInfo::exists(QDir(projectRoot).absoluteFilePath(GetHumanFilePath(folder, file)));
}
} // namespace

BorrowedView<const uint8> BorrowBytes(const QByteArray& bytes)
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

bool ReadHumanDeclaredFiles(const QString& projectRoot,
                            const QString& folder,
                            const Array<content::ResourcePath>& names,
                            usize maximumBytes,
                            HumanDeclaredFiles& outFiles,
                            QString& outError)
{
    FolderReader reader(projectRoot, folder, outError);
    HumanDeclaredFiles files;
    for (const content::ResourcePath& name : names)
    {
        const QString file = ToQString(name.View());
        QByteArray bytes;
        if (DoesExist(projectRoot, folder, file) == false)
        {
            continue;
        }
        if (reader.Read(file, maximumBytes, bytes) == false)
        {
            return false;
        }
        files.Names.append(file.toUtf8());
        files.Bytes.append(bytes);
    }
    outFiles = Move(files);
    return true;
}

HumanFaceInputs HumanShapeFiles::Borrow() const
{
    return
    {
        .Family = BorrowBytes(Family),
        .Mesh = BorrowBytes(Mesh),
        .Face = BorrowBytes(Face),
        .Targets = BorrowBytes(FaceTargets),
        .Recipe = BorrowBytes(FaceRecipe),
        .Body = BorrowBytes(Body),
        .BodyTargets = BorrowBytes(BodyTargets),
        .BodyRecipe = BorrowBytes(BodyRecipe),
    };
}

bool HasHumanBodyFiles(const QString& projectRoot, const QString& folder)
{
    return DoesExist(projectRoot, folder, BODY_FILE);
}

bool ReadHumanFamilyFiles(const QString& projectRoot,
                          const QString& folder,
                          bool isBodyWanted,
                          HumanShapeFiles& outFiles,
                          QString& outError)
{
    FolderReader reader(projectRoot, folder, outError);
    HumanShapeFiles files;
    if (reader.Read(QStringLiteral("family.json"), MAX_HUMAN_MANIFEST_BYTES, files.Family) == false ||
        reader.Read(QStringLiteral("mesh.json"), MAX_HUMAN_MESH_BYTES, files.Mesh) == false ||
        reader.Read(QStringLiteral("face.json"), MAX_HUMAN_FACE_BYTES, files.Face) == false ||
        reader.Read(QStringLiteral("face-targets.json"), MAX_HUMAN_FACE_TARGETS_BYTES, files.FaceTargets) == false)
    {
        return false;
    }
    if (isBodyWanted == true &&
        (reader.Read(BODY_FILE, MAX_HUMAN_BODY_BYTES, files.Body) == false ||
         reader.Read(QStringLiteral("targets.json"), MAX_HUMAN_TARGETS_BYTES, files.BodyTargets) == false))
    {
        return false;
    }
    outFiles = Move(files);
    return true;
}

bool ReadHumanBodyRecipe(const QString& projectRoot,
                         const HumanRecipe& recipe,
                         HumanShapeFiles& inoutFiles,
                         QString& outError)
{
    FolderReader reader(projectRoot, recipe.Folder, outError);
    QByteArray body = NEUTRAL_BODY_RECIPE.toByteArray();
    inoutFiles.BodyRecipe.clear();
    if (inoutFiles.Body.isEmpty() == true)
    {
        return true;
    }
    if (recipe.Build.isEmpty() == false && reader.Read(recipe.Build, MAX_HUMAN_RECIPE_BYTES, body) == false)
    {
        return false;
    }
    const QJsonObject calibration =
        QJsonDocument::fromJson(inoutFiles.Body).object().value(QStringLiteral("calibration")).toObject();
    inoutFiles.BodyRecipe = Merge(body, recipe.BuildChanges, calibration);
    return true;
}

bool ReadHumanFaceRecipe(const QString& projectRoot,
                         const HumanRecipe& recipe,
                         HumanShapeFiles& inoutFiles,
                         QString& outError)
{
    FolderReader reader(projectRoot, recipe.Folder, outError);
    if (reader.Read(recipe.Face, MAX_HUMAN_FACE_RECIPE_BYTES, inoutFiles.FaceRecipe) == false)
    {
        return false;
    }
    MergeHumanFaceChanges(recipe.FaceChanges, inoutFiles);
    return true;
}

void MergeHumanFaceChanges(const HumanControlValues& changes, HumanShapeFiles& inoutFiles)
{
    inoutFiles.FaceRecipe = Merge(inoutFiles.FaceRecipe, changes, {});
}

HumanControlValues ReadHumanRecipeControls(const QByteArray& recipe)
{
    HumanControlValues values;
    const QJsonObject controls = QJsonDocument::fromJson(recipe).object().value(CONTROLS).toObject();
    for (const QString& control : controls.keys())
    {
        const QJsonValue value = controls.value(control);
        if (value.isDouble() == true)
        {
            values.insert(control, value.toDouble());
        }
    }
    return values;
}

bool ReadHumanSurfaceFiles(const QString& projectRoot,
                           const QString& folder,
                           HumanSurfaceFiles& outFiles,
                           QString& outError)
{
    FolderReader reader(projectRoot, folder, outError);
    HumanSurfaceFiles files;
    if (reader.Read(QStringLiteral("surface.json"), MAX_HUMAN_SURFACE_BYTES, files.Surface) == false ||
        reader.Read(QStringLiteral("surface-mesh.json"), MAX_HUMAN_SURFACE_MESH_BYTES, files.SurfaceMesh) == false)
    {
        return false;
    }
    Array<content::ResourcePath> names;
    HumanAppearanceReport report;
    if (TryListHumanMaps(BorrowBytes(files.Surface), names, report) != GenerationStatus::Success)
    {
        outError = DescribeHumanAppearanceReport(report);
        return false;
    }
    if (ReadHumanDeclaredFiles(projectRoot, folder, names, MAX_HUMAN_MAP_BYTES, files.Maps, outError) == false)
    {
        return false;
    }
    outFiles = Move(files);
    return true;
}

QVector<HumanMapInput> BorrowHumanMaps(const HumanDeclaredFiles& maps)
{
    QVector<HumanMapInput> inputs;
    for (qsizetype i = 0; i < maps.Names.size(); ++i)
    {
        const QByteArray& name = maps.Names[i];
        inputs.append({{name.constData(), static_cast<usize>(name.size())}, BorrowBytes(maps.Bytes[i])});
    }
    return inputs;
}
} // namespace ludus::editor
