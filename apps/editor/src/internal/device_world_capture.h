#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_scene.h"

#include <ludus/content/scene_cook/scene_cook.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDocument;

/// The viewport view frozen for Play on Device: the perspective start view and the size of the drawable it was
/// captured from. The device fits that aspect inside its own drawable and maps touch through the same rectangle.
struct DeviceCamera final
{
    /// Eye, target, up and vertical field of view in radians, as Set Start View records them.
    PreviewStartView View;
    /// Captured drawable width in pixels, in [1, MAX_DRAWABLE_EXTENT].
    foundation::uint32 Width = 0;
    /// Captured drawable height in pixels, in [1, MAX_DRAWABLE_EXTENT].
    foundation::uint32 Height = 0;
};

/// Largest captured drawable extent, in pixels; mirrors MAX_DRAWABLE_EXTENT in ludus_tools/device_package.py.
inline constexpr foundation::uint32 MAX_DEVICE_DRAWABLE_EXTENT = 16384;
/// Largest absolute camera coordinate, in world units; mirrors MAX_COORDINATE in device_package.py.
inline constexpr foundation::float64 MAX_DEVICE_CAMERA_COORDINATE = 1.0e7;
/// Largest camera or request JSON file the capture reads; mirrors MAX_REQUEST_BYTES in device_package.py.
inline constexpr qint64 MAX_DEVICE_REQUEST_BYTES = qint64{64} * 1024;

/// Parse a captured camera ({eye, target, up, fov, width, height}: world units, radians and pixels).
/// @return True with outCamera replaced; false with outCamera unchanged and outError naming the repair.
[[nodiscard]] bool TryParseDeviceCamera(const QJsonObject& camera, DeviceCamera& outCamera, QString& outError);

/// The JSON object TryParseDeviceCamera reads for camera.
[[nodiscard]] QJsonObject MakeDeviceCameraJson(const DeviceCamera& camera);

/// Capture an applied World as the device demo starts it: the cooked scene seen from camera, with no player spawn
/// and no renderer selection. Writes `scene.luscn` and its manifest `world.json` into destinationDirectory. The
/// manifest adds the World path, the digest of the applied document (`worldSha256`) and of the saved one
/// (`savedWorldSha256`, both canonical encodings) and the saved file's byte digest (`savedFileSha256`) to the
/// export manifest of ComposeCookedWorldScene. Neither the document nor any project file changes.
/// @param root Canonical project directory; relativeWorld names the saved World inside it.
/// @param appliedWorld Frozen copy of the World with every applied edit, saved or not.
/// @param cancelOrNull Checked around import assembly; cancellation fails with no files written.
/// @return True when both files are written; false with outError naming the repair. GUI or worker thread.
[[nodiscard]] bool CaptureDeviceWorld(const QString& root,
                                      const QString& relativeWorld,
                                      const WorldDocument& appliedWorld,
                                      const DeviceCamera& camera,
                                      const QString& destinationDirectory,
                                      const content::scene_cook::Cancellation* cancelOrNull,
                                      QString& outError);

/// Inputs of the shared Play on Device job (`ludus_tools device prepare`) that the Editor freezes when the author
/// starts it. The CLI takes the same inputs as files and arguments.
struct DevicePackageRequest final
{
    /// Canonical project directory.
    QString ProjectRoot;
    /// Project-relative saved World.
    QString RelativeWorld;
    /// Viewport camera and drawable size.
    DeviceCamera Camera;
    /// Project-relative RG1 build manifest (.lushader.json) of the active graph.
    QString GraphManifest;
    /// Graph configuration the viewport presents.
    QString Configuration;
    /// RG1 generation directory the viewport presents; empty when none is known.
    QString PresentedGeneration;
    /// Demo output tree outside the project's graph package.
    QString OutputDirectory;
    /// Absolute Editor executable whose --capture-device-world captures the World.
    QString EditorExecutable;
    /// Package target of `device prepare`, such as `ipados-metal` or `android-vulkan`.
    QString Target;
};

/// Freeze request into requestDirectory: `camera.json` and `applied.world.json`, the applied World's encoding. Then
/// build the arguments of `python -m ludus_tools --json device prepare` for that request.
/// @param appliedWorld Frozen World with every applied edit; its bytes are written now, so later edits belong to the
/// next run.
/// @return True with outArguments replaced; false with outError naming the repair and outArguments unchanged.
[[nodiscard]] bool WriteDevicePackageRequest(const DevicePackageRequest& request,
                                             const WorldDocument& appliedWorld,
                                             const QString& requestDirectory,
                                             QStringList& outArguments,
                                             QString& outError);

/// Run `ludus_editor --capture-device-world PROJECT_ROOT RELATIVE_WORLD CAMERA.json OUTPUT_DIRECTORY
/// [APPLIED_WORLD.json]`. arguments are the application arguments, the executable first.
/// @return The process exit code: 0 on success, 1 on a capture failure, 2 on a usage error.
[[nodiscard]] int RunDeviceWorldCapture(const QStringList& arguments);
} // namespace ludus::editor
