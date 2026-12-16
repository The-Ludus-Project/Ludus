#include "internal/device_world_capture.h"

#include "internal/playable_world.h"
#include "internal/project_files.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTextStream>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using foundation::float64;
using foundation::uint32;

constexpr qsizetype VECTOR_COMPONENTS = 3;
constexpr int EXIT_CAPTURE_FAILED = 1;
constexpr int EXIT_USAGE = 2;
constexpr qsizetype ROOT_ARGUMENT = 2;
constexpr qsizetype WORLD_ARGUMENT = 3;
constexpr qsizetype CAMERA_ARGUMENT = 4;
constexpr qsizetype OUTPUT_ARGUMENT = 5;
constexpr qsizetype APPLIED_ARGUMENT = 6;

QString ComputeDigest(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool IsBoundedVector(const QJsonValue& value)
{
    const QJsonArray components = value.toArray();
    if (value.isArray() == false || components.size() != VECTOR_COMPONENTS)
    {
        return false;
    }
    for (const QJsonValue component : components)
    {
        if (component.isDouble() == false || foundation::math::IsFinite(component.toDouble()) == false ||
            foundation::math::Abs(component.toDouble()) > MAX_DEVICE_CAMERA_COORDINATE)
        {
            return false;
        }
    }
    return true;
}

bool ReadExtent(const QJsonValue& value, uint32& outExtent)
{
    const float64 number = value.toDouble(-1);
    if (value.isDouble() == false || number < 1 || number > MAX_DEVICE_DRAWABLE_EXTENT ||
        number != static_cast<float64>(static_cast<uint32>(number)))
    {
        return false;
    }
    outExtent = static_cast<uint32>(number);
    return true;
}

bool WriteFile(const QString& path, const QByteArray& bytes, QString& outError)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outError = QStringLiteral("Cannot write %1: %2. Choose a writable destination.").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool ReadBoundedFile(const QString& path, qint64 maximum, QByteArray& outBytes, QString& outError)
{
    QFile file(path);
    QByteArray bytes;
    const bool isOpen = file.open(QIODevice::ReadOnly) == true;
    if (isOpen == true)
    {
        bytes = file.read(maximum + 1);
    }
    if (isOpen == false || file.error() != QFileDevice::NoError || bytes.size() > maximum)
    {
        outError = QStringLiteral("Cannot read %1 (at most %2 bytes).").arg(path).arg(maximum);
        return false;
    }
    outBytes = foundation::Move(bytes);
    return true;
}
} // namespace

bool TryParseDeviceCamera(const QJsonObject& camera, DeviceCamera& outCamera, QString& outError)
{
    constexpr qsizetype CAMERA_FIELDS = 6;
    PreviewStartView view;
    uint32 width = 0;
    uint32 height = 0;
    if (camera.size() != CAMERA_FIELDS || IsBoundedVector(camera.value("eye"_L1)) == false ||
        IsBoundedVector(camera.value("target"_L1)) == false || IsBoundedVector(camera.value("up"_L1)) == false ||
        TryParseStartView(camera, view) == false)
    {
        outError = QStringLiteral("Capture a perspective viewport camera away from its target: eye, target and up in "
                                  "world units and fov in radians.");
        return false;
    }
    if (ReadExtent(camera.value("width"_L1), width) == false || ReadExtent(camera.value("height"_L1), height) == false)
    {
        outError = QStringLiteral("The captured drawable width and height must be 1 to %1 pixels.")
                       .arg(MAX_DEVICE_DRAWABLE_EXTENT);
        return false;
    }
    outCamera = { .View = view, .Width = width, .Height = height };
    return true;
}

QJsonObject MakeDeviceCameraJson(const DeviceCamera& camera)
{
    QJsonObject value = MakeStartViewJson(camera.View);
    value.insert("width"_L1, static_cast<qint64>(camera.Width));
    value.insert("height"_L1, static_cast<qint64>(camera.Height));
    return value;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): project root, then the World path inside it
bool CaptureDeviceWorld(const QString& root,
                        const QString& relativeWorld,
                        const WorldDocument& appliedWorld,
                        const DeviceCamera& camera,
                        const QString& destinationDirectory,
                        const content::scene_cook::Cancellation* cancelOrNull,
                        QString& outError)
{
    // Resolve the root itself (macOS /var -> /private/var) as LoadSavedProjectWorld does; links inside the project are
    // still refused.
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QString projectRoot = canonicalRoot.isEmpty() == true ? root : canonicalRoot;
    QByteArray savedBytes;
    WorldDocument saved;
    if (ProjectFiles::Read(projectRoot,
                           QDir(projectRoot).filePath(relativeWorld),
                           WorldDocument::MAX_BYTES,
                           savedBytes,
                           outError) == false ||
        LoadSavedProjectWorld(projectRoot, relativeWorld, saved, outError) == false)
    {
        outError = QStringLiteral("Save %1 once before Play on Device: %2").arg(relativeWorld, outError);
        return false;
    }
    const QJsonObject view = MakeStartViewJson(camera.View);
    QByteArray bundle;
    QJsonObject manifest;
    if (ComposeCookedWorldScene(projectRoot, appliedWorld, &view, cancelOrNull, bundle, manifest, outError) == false)
    {
        return false;
    }
    manifest.insert("world"_L1, relativeWorld);
    manifest.insert("savedWorldSha256"_L1, ComputeDigest(saved.Encode()));
    manifest.insert("savedFileSha256"_L1, ComputeDigest(savedBytes));
    const QDir destination(destinationDirectory);
    // The manifest is written last: a reader that finds it also finds the scene it describes.
    return WriteFile(destination.filePath(QStringLiteral("scene.luscn")), bundle, outError) == true &&
           WriteFile(destination.filePath(QStringLiteral("world.json")),
                     QJsonDocument(manifest).toJson(QJsonDocument::Indented),
                     outError) == true;
}

bool WriteDevicePackageRequest(const DevicePackageRequest& request,
                               const WorldDocument& appliedWorld,
                               const QString& requestDirectory,
                               QStringList& outArguments,
                               QString& outError)
{
    if (request.ProjectRoot.isEmpty() == true || request.RelativeWorld.isEmpty() == true ||
        request.GraphManifest.isEmpty() == true || request.Configuration.isEmpty() == true ||
        request.OutputDirectory.isEmpty() == true || QFileInfo(request.EditorExecutable).isAbsolute() == false)
    {
        outError = QStringLiteral("Select a saved World, the active graph and its configuration before Play on "
                                  "Device.");
        return false;
    }
    const QDir directory(requestDirectory);
    const QString cameraPath = directory.filePath(QStringLiteral("camera.json"));
    const QString worldPath = directory.filePath(QStringLiteral("applied.world.json"));
    if (directory.mkpath(QStringLiteral(".")) == false ||
        WriteFile(cameraPath,
                  QJsonDocument(MakeDeviceCameraJson(request.Camera)).toJson(QJsonDocument::Compact),
                  outError) == false ||
        WriteFile(worldPath, appliedWorld.Encode(), outError) == false)
    {
        return false;
    }
    QStringList arguments{QStringLiteral("-m"),
                          QStringLiteral("ludus_tools"),
                          QStringLiteral("--json"),
                          QStringLiteral("device"),
                          QStringLiteral("prepare"),
                          request.ProjectRoot,
                          request.OutputDirectory,
                          QStringLiteral("--world"),
                          request.RelativeWorld,
                          QStringLiteral("--camera"),
                          cameraPath,
                          QStringLiteral("--graph"),
                          request.GraphManifest,
                          QStringLiteral("--configuration"),
                          request.Configuration,
                          QStringLiteral("--target"),
                          QStringLiteral("ipados-metal"),
                          QStringLiteral("--applied-world"),
                          worldPath,
                          QStringLiteral("--editor"),
                          request.EditorExecutable};
    if (request.PresentedGeneration.isEmpty() == false)
    {
        arguments << QStringLiteral("--presented-generation") << request.PresentedGeneration;
    }
    outArguments = arguments;
    return true;
}

int RunDeviceWorldCapture(const QStringList& arguments)
{
    QTextStream errors(stderr);
    if (arguments.size() != APPLIED_ARGUMENT && arguments.size() != APPLIED_ARGUMENT + 1)
    {
        errors << QStringLiteral("Usage: --capture-device-world PROJECT_ROOT RELATIVE_WORLD CAMERA.json "
                                 "OUTPUT_DIRECTORY [APPLIED_WORLD.json]\n");
        return EXIT_USAGE;
    }
    const QString root = QFileInfo(arguments[ROOT_ARGUMENT]).canonicalFilePath();
    const QString& relativeWorld = arguments[WORLD_ARGUMENT];
    QString error;
    QByteArray cameraBytes;
    DeviceCamera camera;
    WorldDocument world;
    bool isCaptured =
        root.isEmpty() == false &&
        ReadBoundedFile(arguments[CAMERA_ARGUMENT], MAX_DEVICE_REQUEST_BYTES, cameraBytes, error) == true &&
        TryParseDeviceCamera(QJsonDocument::fromJson(cameraBytes).object(), camera, error) == true &&
        LoadSavedProjectWorld(root, relativeWorld, world, error) == true;
    if (isCaptured == true && arguments.size() == APPLIED_ARGUMENT + 1)
    {
        // The applied document validates against the same project schema as the saved World.
        QByteArray applied;
        isCaptured = ReadBoundedFile(arguments[APPLIED_ARGUMENT], WorldDocument::MAX_BYTES, applied, error) == true &&
                     world.Load(applied, error) == true;
    }
    if (isCaptured == true)
    {
        isCaptured = CaptureDeviceWorld(root, relativeWorld, world, camera, arguments[OUTPUT_ARGUMENT], nullptr, error);
    }
    if (isCaptured == false)
    {
        errors << relativeWorld << QStringLiteral(": ")
               << (root.isEmpty() == true ? QStringLiteral("The project directory is missing.") : error) << Qt::endl;
        return EXIT_CAPTURE_FAILED;
    }
    return 0;
}
} // namespace ludus::editor
