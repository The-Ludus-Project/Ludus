// Play on Device World capture (#3610): the applied World, seen from the viewport camera, cooked without a spawn or
// a renderer choice, and the request the Editor freezes for the shared `ludus_tools device prepare` job.
#include "internal/builtin_world.h"
#include "internal/device_world_capture.h"
#include "internal/playable_world.h"
#include "internal/world_document.h"
#include "scene_fixture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/runtime/resources/scene.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;
using foundation::float32;
using foundation::uint8;
using foundation::usize;

constexpr float32 CAMERA_FOV = 0.9F;
constexpr foundation::uint32 DRAWABLE_WIDTH = 1640;
constexpr foundation::uint32 DRAWABLE_HEIGHT = 1180;
constexpr double MOVED_X = 2;
constexpr double MOVED_Z = 1;

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

bool WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) == true && file.write(bytes) == bytes.size();
}

QString Digest(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

DeviceCamera MakeCamera()
{
    return
    {
        .View = { .EyeWorld = {3, 2, 4}, .TargetWorld = {0, 0.5, 0}, .UpWorld = {0, 1, 0}, .VerticalFov = CAMERA_FOV },
        .Width = DRAWABLE_WIDTH,
        .Height = DRAWABLE_HEIGHT,
    };
}

/// A saved redistributable World (the CC0 glTF maps fixture) with no First Person Player, and the object it
/// imports. The saved file is `room.world.json` in root.
struct SavedWorld final
{
    WorldDocument World;
    QString ObjectId;
};

void CreateSavedWorld(const QTemporaryDir& temporary, const QString& root, SavedWorld& outSaved)
{
    QString error;
    const QString source = temporary.filePath("source"_L1);
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    REQUIRE(PrepareImportedLevel(root, QStringLiteral("scenes/import.lulevel"), source, error, "scene.gltf") == true);
    const QJsonObject level =
        QJsonDocument::fromJson(ReadBytes(QDir(root).filePath("scenes/import.lulevel"_L1))).object();
    outSaved.ObjectId = level.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(outSaved.World.LoadSchema(schema, error) == true);
    REQUIRE(outSaved.World.New(error) == true);
    REQUIRE(outSaved.World.ImportScene(level, error) == true);
    REQUIRE(WriteBytes(QDir(root).filePath("room.world.json"_L1), outSaved.World.Encode()) == true);
}

void MoveObject(WorldDocument& inoutWorld, const QString& objectId)
{
    QString error;
    const QJsonObject entity = inoutWorld.Entity(objectId);
    QJsonObject placement = inoutWorld.ScenePlacement(entity);
    placement.insert("position"_L1, QJsonArray{MOVED_X, 0, MOVED_Z});
    REQUIRE(inoutWorld.Edit(objectId,
                            entity.value("components"_L1).toObject(),
                            entity.value("name"_L1).toString(),
                            error,
                            &placement) == true);
}

void DecodeScene(const QString& path, resources::SceneDefinition& outScene)
{
    const QByteArray bytes = ReadBytes(path);
    REQUIRE(resources::SceneDefinition::Decode(reinterpret_cast<const uint8*>(bytes.constData()),
                                               static_cast<usize>(bytes.size()),
                                               outScene) == resources::Status::Ok);
}

bool RequestCancellation(void*) noexcept
{
    return true;
}
} // namespace

TEST_CASE("Device camera parses its own JSON and rejects a degenerate view or drawable", "[world][device-package]")
{
    const DeviceCamera camera = MakeCamera();
    DeviceCamera parsed;
    QString error;
    REQUIRE(TryParseDeviceCamera(MakeDeviceCameraJson(camera), parsed, error) == true);
    CHECK(parsed.View.EyeWorld.X == camera.View.EyeWorld.X);
    CHECK(parsed.View.TargetWorld.Y == camera.View.TargetWorld.Y);
    CHECK(parsed.View.VerticalFov == Catch::Approx(CAMERA_FOV));
    CHECK(parsed.Width == DRAWABLE_WIDTH);
    CHECK(parsed.Height == DRAWABLE_HEIGHT);

    QJsonObject degenerate = MakeDeviceCameraJson(camera);
    degenerate.insert("target"_L1, degenerate.value("eye"_L1));
    DeviceCamera unchanged;
    CHECK(TryParseDeviceCamera(degenerate, unchanged, error) == false);
    CHECK(error.contains("perspective"_L1) == true);
    CHECK(unchanged.Width == 0);

    QJsonObject orthographic = MakeDeviceCameraJson(camera);
    orthographic.remove("fov"_L1);
    CHECK(TryParseDeviceCamera(orthographic, unchanged, error) == false);
    QJsonObject empty = MakeDeviceCameraJson(camera);
    empty.insert("width"_L1, 0);
    CHECK(TryParseDeviceCamera(empty, unchanged, error) == false);
    CHECK(error.contains("width and height"_L1) == true);
    QJsonObject fractional = MakeDeviceCameraJson(camera);
    fractional.insert("height"_L1, 1.5);
    CHECK(TryParseDeviceCamera(fractional, unchanged, error) == false);
    QJsonObject distant = MakeDeviceCameraJson(camera);
    distant.insert("eye"_L1, QJsonArray{MAX_DEVICE_CAMERA_COORDINATE * 2, 0, 0});
    CHECK(TryParseDeviceCamera(distant, unchanged, error) == false);
    QJsonObject extra = MakeDeviceCameraJson(camera);
    extra.insert("near"_L1, 0.1);
    CHECK(TryParseDeviceCamera(extra, unchanged, error) == false);
    CHECK(unchanged.Width == 0);
}

TEST_CASE("Device capture cooks applied unsaved World edits from the viewport camera without a spawn",
          "[world][device-package]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = QDir(temporary.filePath("project"_L1)).absolutePath();
    SavedWorld saved;
    CreateSavedWorld(temporary, root, saved);
    const QString worldFile = QDir(root).filePath("room.world.json"_L1);
    const QByteArray savedBytes = ReadBytes(worldFile);
    WorldDocument applied = saved.World;
    MoveObject(applied, saved.ObjectId);
    const QByteArray appliedBytes = applied.Encode();
    REQUIRE(appliedBytes != saved.World.Encode());

    const QString output = temporary.filePath("capture"_L1);
    REQUIRE(QDir().mkpath(output) == true);
    QString error;
    const bool isCaptured =
        CaptureDeviceWorld(root, "room.world.json"_L1, applied, MakeCamera(), output, nullptr, error);
    INFO(error.toStdString());
    REQUIRE(isCaptured == true);

    // The project keeps its saved World, and the applied document is unchanged.
    CHECK(ReadBytes(worldFile) == savedBytes);
    CHECK(applied.Encode() == appliedBytes);
    const QJsonObject manifest = QJsonDocument::fromJson(ReadBytes(QDir(output).filePath("world.json"_L1))).object();
    // The packager rejects a missing or unknown field: change WORLD_CAPTURE_FIELDS in
    // scripts/python/ludus_tools/device_package.py with this list.
    const QStringList expectedFields{"artifacts"_L1,
                                     "camera"_L1,
                                     "foliage"_L1,
                                     "lights"_L1,
                                     "materialSlots"_L1,
                                     "meshes"_L1,
                                     "objects"_L1,
                                     "savedFileSha256"_L1,
                                     "savedWorldSha256"_L1,
                                     "sceneSha256"_L1,
                                     "textures"_L1,
                                     "version"_L1,
                                     "world"_L1,
                                     "worldSha256"_L1};
    CHECK(manifest.keys() == expectedFields);
    CHECK(manifest.value("world"_L1).toString() == "room.world.json"_L1);
    CHECK(manifest.value("worldSha256"_L1).toString() == Digest(appliedBytes));
    CHECK(manifest.value("savedWorldSha256"_L1).toString() == Digest(saved.World.Encode()));
    CHECK(manifest.value("savedFileSha256"_L1).toString() == Digest(savedBytes));
    const QByteArray scene = ReadBytes(QDir(output).filePath("scene.luscn"_L1));
    CHECK(manifest.value("sceneSha256"_L1).toString() == Digest(scene));
    CHECK(manifest.value("artifacts"_L1).toArray().isEmpty() == false);
    const QJsonObject camera = manifest.value("camera"_L1).toObject();
    CHECK(camera.value("eye"_L1).toArray().at(0).toDouble() == Catch::Approx(3));
    CHECK(camera.value("fov"_L1).toDouble() == Catch::Approx(CAMERA_FOV));

    resources::SceneDefinition cooked;
    DecodeScene(QDir(output).filePath("scene.luscn"_L1), cooked);
    REQUIRE(cooked.Objects.GetSize() >= 1);
    bool hasMovedObject = false;
    for (usize index = 0; index < cooked.Objects.GetSize(); ++index)
    {
        const foundation::math::Vector3 translation = cooked.Objects[index].Transform.Translation;
        hasMovedObject =
            hasMovedObject || (translation.X == Catch::Approx(MOVED_X) && translation.Y == Catch::Approx(0) &&
                               translation.Z == Catch::Approx(MOVED_Z));
    }
    CHECK(hasMovedObject == true);

    // Capturing the saved World records matching applied and saved digests.
    const QString savedOutput = temporary.filePath("saved-capture"_L1);
    REQUIRE(QDir().mkpath(savedOutput) == true);
    REQUIRE(CaptureDeviceWorld(root, "room.world.json"_L1, saved.World, MakeCamera(), savedOutput, nullptr, error) ==
            true);
    const QJsonObject savedManifest =
        QJsonDocument::fromJson(ReadBytes(QDir(savedOutput).filePath("world.json"_L1))).object();
    CHECK(savedManifest.value("worldSha256"_L1) == savedManifest.value("savedWorldSha256"_L1));
    CHECK(savedManifest.value("sceneSha256"_L1) != manifest.value("sceneSha256"_L1));
}

TEST_CASE("Device capture writes nothing when cancelled or when its World is unsaved", "[world][device-package]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = QDir(temporary.filePath("project"_L1)).absolutePath();
    SavedWorld saved;
    CreateSavedWorld(temporary, root, saved);
    const QString output = temporary.filePath("capture"_L1);
    REQUIRE(QDir().mkpath(output) == true);
    QString error;
    const content::scene_cook::Cancellation cancel{ .Requested = &RequestCancellation, .ContextOrNull = nullptr };
    CHECK(CaptureDeviceWorld(root, "room.world.json"_L1, saved.World, MakeCamera(), output, &cancel, error) == false);
    CHECK(error.contains("cancelled"_L1) == true);
    CHECK(QDir(output).isEmpty() == true);

    CHECK(CaptureDeviceWorld(root, "missing.world.json"_L1, saved.World, MakeCamera(), output, nullptr, error) ==
          false);
    CHECK(error.contains("Save missing.world.json"_L1) == true);
    CHECK(QDir(output).isEmpty() == true);
}

TEST_CASE("Device capture command reads the frozen request and reports each failure", "[world][device-package]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = QDir(temporary.filePath("project"_L1)).absolutePath();
    SavedWorld saved;
    CreateSavedWorld(temporary, root, saved);
    WorldDocument applied = saved.World;
    MoveObject(applied, saved.ObjectId);
    const QString requestDirectory = temporary.filePath("request"_L1);
    const DevicePackageRequest request
    {
        .ProjectRoot = root,
        .RelativeWorld = "room.world.json"_L1,
        .Camera = MakeCamera(),
        .GraphManifest = "renderer/demo.lushader.json"_L1,
        .Configuration = "Default"_L1,
        .PresentedGeneration = temporary.filePath("presented"_L1),
        .OutputDirectory = temporary.filePath("demo"_L1),
        .EditorExecutable = temporary.filePath("ludus_editor"_L1),
        .Target = "android-vulkan"_L1,
    };
    QStringList arguments{"unchanged"_L1};
    QString error;
    REQUIRE(WriteDevicePackageRequest(request, applied, requestDirectory, arguments, error) == true);
    const QString cameraPath = QDir(requestDirectory).filePath("camera.json"_L1);
    const QString appliedPath = QDir(requestDirectory).filePath("applied.world.json"_L1);
    CHECK(ReadBytes(appliedPath) == applied.Encode());
    CHECK(
        arguments.mid(0, 7) ==
        QStringList{"-m"_L1, "ludus_tools"_L1, "--json"_L1, "device"_L1, "prepare"_L1, root, request.OutputDirectory});
    CHECK(arguments.at(arguments.indexOf("--camera"_L1) + 1) == cameraPath);
    CHECK(arguments.at(arguments.indexOf("--applied-world"_L1) + 1) == appliedPath);
    CHECK(arguments.at(arguments.indexOf("--graph"_L1) + 1) == request.GraphManifest);
    CHECK(arguments.at(arguments.indexOf("--target"_L1) + 1) == "android-vulkan"_L1);
    CHECK(arguments.at(arguments.indexOf("--presented-generation"_L1) + 1) == request.PresentedGeneration);
    QStringList unchanged{"unchanged"_L1};
    DevicePackageRequest relative = request;
    relative.EditorExecutable = "ludus_editor"_L1;
    CHECK(WriteDevicePackageRequest(relative, applied, requestDirectory, unchanged, error) == false);
    CHECK(unchanged == QStringList{"unchanged"_L1});

    const QString output = temporary.filePath("capture"_L1);
    REQUIRE(QDir().mkpath(output) == true);
    const QStringList command{"ludus_editor"_L1,
                              "--capture-device-world"_L1,
                              root,
                              "room.world.json"_L1,
                              cameraPath,
                              output};
    CHECK(RunDeviceWorldCapture(command.mid(0, 4)) == 2);
    REQUIRE(RunDeviceWorldCapture(QStringList(command) << appliedPath) == 0);
    const QJsonObject manifest = QJsonDocument::fromJson(ReadBytes(QDir(output).filePath("world.json"_L1))).object();
    CHECK(manifest.value("worldSha256"_L1).toString() == Digest(applied.Encode()));
    CHECK(manifest.value("worldSha256"_L1) != manifest.value("savedWorldSha256"_L1));

    const QString corruptCamera = temporary.filePath("corrupt-camera.json"_L1);
    REQUIRE(WriteBytes(corruptCamera, "{\"eye\": [0, 0"_ba) == true);
    const QString rejected = temporary.filePath("rejected"_L1);
    REQUIRE(QDir().mkpath(rejected) == true);
    CHECK(RunDeviceWorldCapture(
              {"ludus_editor"_L1, "--capture-device-world"_L1, root, "room.world.json"_L1, corruptCamera, rejected}) ==
          1);
    const QString corruptWorld = temporary.filePath("corrupt.world.json"_L1);
    REQUIRE(WriteBytes(corruptWorld, "{\"version\": 1"_ba) == true);
    CHECK(RunDeviceWorldCapture({"ludus_editor"_L1,
                                 "--capture-device-world"_L1,
                                 root,
                                 "room.world.json"_L1,
                                 cameraPath,
                                 rejected,
                                 corruptWorld}) == 1);
    CHECK(QDir(rejected).isEmpty() == true);
}
} // namespace ludus::editor::tests
