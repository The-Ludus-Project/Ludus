#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_camera.h"
#include "internal/world_camera_panel.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QAction>
#include <QByteArray>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QString>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace camera = ludus::gameplay::camera;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;

constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 10000;
constexpr float32 WIDE_ASPECT = 16.0F / 9.0F;
/// 36 x 24 mm with a 50 mm lens and a vertical gate, from the design's derivation table.
constexpr float64 FIFTY_MILLIMETRE_FOV_DEGREES = 26.99;

camera::PhysicalCameraSettings MakeFiftyMillimetre()
{
    camera::PhysicalCameraSettings settings;
    settings.Lens.Authority = camera::CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0;
    settings.Lens.FocalLengthMillimetres = 50;
    settings.Effects.DepthOfField = camera::CameraEffectPolicy::Physical;
    return settings;
}

PreviewStartView MakeView(const camera::PhysicalCameraSettings& settings)
{
    PreviewStartView view;
    view.EyeWorld = {0, 0, 4};
    view.TargetWorld = {0, 0, 0};
    SetPhysicalCamera(settings, view);
    return view;
}

/// Type text into a panel field and finish editing, as a user leaving the field does.
void EnterText(const QWidget& panel, const char* objectName, const QString& text)
{
    QLineEdit* editOrNull = panel.findChild<QLineEdit*>(QString::fromUtf8(objectName));
    REQUIRE(editOrNull != nullptr);
    editOrNull->selectAll();
    QTest::keyClicks(editOrNull, text);
    QTest::keyClick(editOrNull, Qt::Key_Return);
}
QString GetLabel(const QWidget& panel, const char* objectName)
{
    const QLabel* labelOrNull = panel.findChild<QLabel*>(QString::fromUtf8(objectName));
    REQUIRE(labelOrNull != nullptr);
    return labelOrNull->text();
}
void Choose(const QWidget& panel, const char* objectName, const QString& text)
{
    QComboBox* comboOrNull = panel.findChild<QComboBox*>(QString::fromUtf8(objectName));
    REQUIRE(comboOrNull != nullptr);
    const int32 index = comboOrNull->findText(text);
    REQUIRE(index >= 0);
    comboOrNull->setCurrentIndex(index);
    Q_EMIT comboOrNull->activated(index);
}

void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
/// Create an empty project folder and return its canonical path.
QString MakeProject(const QTemporaryDir& directory)
{
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    return QFileInfo(projectPath).canonicalFilePath();
}
/// A lit scene whose camera looks down at a floor triangle around the origin.
QString WriteRoomScene(const QTemporaryDir& directory)
{
    const QString source = directory.filePath(QStringLiteral("room/scene.pbrt"));
    WriteFixtureFile(source,
                     QByteArrayLiteral("LookAt 0 2 4  0 0 0  0 1 0\n"
                                       "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                                       "LightSource \"point\" \"rgb I\" [1 1 1] \"point3 from\" [0 2 0]\n"
                                       "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-1 0 -1  1 0 -1  0 0 1]\n"
                                       "\"integer indices\" [0 1 2]\n"));
    WriteFixtureFile(directory.filePath(QStringLiteral("room/LICENSE.txt")),
                     QByteArrayLiteral("CC0 synthetic fixture\n"));
    return source;
}
void WaitForWorld(WorldWorkspace& inoutWorkspace)
{
    REQUIRE(QTest::qWaitFor([&inoutWorkspace]() { return inoutWorkspace.CanSave() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
}
PreviewStartView GetStoredView(const WorldWorkspace& workspace)
{
    PreviewStartView view;
    REQUIRE(TryParseStartView(workspace.Document().SceneLevel().value(QStringLiteral("camera")).toObject(), view) ==
            true);
    return view;
}
} // namespace

TEST_CASE("A start view keeps physical camera settings through its JSON", "[editor][world-camera]")
{
    camera::PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.FNumber = 1.4F;
    settings.Lens.FocusDistance = 2.5F;
    settings.Lens.BladeCount = 7;
    const PreviewStartView view = MakeView(settings);
    PreviewStartView parsed;
    REQUIRE(TryParseStartView(MakeStartViewJson(view), parsed) == true);
    CHECK(parsed.HasPhysicalSettings == true);
    CHECK(parsed.Physical == settings);
    CHECK(math::RadiansToDegrees(parsed.VerticalFov) == Catch::Approx(FIFTY_MILLIMETRE_FOV_DEGREES).margin(0.01));

    // Without settings the level camera keeps its original members.
    PreviewStartView plain;
    CHECK(MakeStartViewJson(plain).contains(QStringLiteral("physical")) == false);

    QJsonObject invalid = MakeStartViewJson(view);
    QJsonObject physical = invalid.value(QStringLiteral("physical")).toObject();
    QJsonObject lens = physical.value(QStringLiteral("lens")).toObject();
    lens.insert(QStringLiteral("f_number"), 0);
    physical.insert(QStringLiteral("lens"), lens);
    invalid.insert(QStringLiteral("physical"), physical);
    CHECK(TryParseStartView(invalid, parsed) == false);
    CHECK(parsed.Physical == settings);
    QString error;
    CHECK(TryReadPhysicalCamera(invalid, parsed, error) == false);
    CHECK(error.contains(QStringLiteral("f_number")) == true);
    CHECK(error.contains(QStringLiteral("0.1 to 1000")) == true);
}

TEST_CASE("The World camera resolves through the visible lens", "[editor][world-camera]")
{
    camera::PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.FNumber = 2;
    const PreviewStartView view = MakeView(settings);
    camera::CameraLens lens{ .Projection = camera::CameraProjection::PerspectiveInfinite };
    lens.VerticalFov = ComputeStartViewFov(view, WIDE_ASPECT);
    ResolvedWorldCamera resolved;
    REQUIRE(TryResolveWorldCamera(view, lens, WIDE_ASPECT, resolved) == true);
    // f / N = 25 mm at one metre per world unit.
    CHECK(resolved.Resolution.Optics.ApertureDiameter == Catch::Approx(0.025));

    // Zooming the viewport keeps the f-number: twice the image scale is twice the focal length and aperture.
    lens.VerticalFov = 2 * std::atan(0.5F * std::tan(0.5F * lens.VerticalFov));
    REQUIRE(TryResolveWorldCamera(view, lens, WIDE_ASPECT, resolved) == true);
    CHECK(resolved.Resolution.Optics.FocalLengthMillimetres == Catch::Approx(100));
    CHECK(resolved.Resolution.Optics.ApertureDiameter == Catch::Approx(0.05));
    CHECK(MatchPhysicalCameraFov(settings, lens.VerticalFov, WIDE_ASPECT).Lens.FocalLengthMillimetres ==
          Catch::Approx(100));
    CHECK(MatchPhysicalCameraFov(settings, ComputeStartViewFov(view, WIDE_ASPECT), WIDE_ASPECT) == settings);

    const QJsonObject report = MakeCameraReport(resolved, true);
    CHECK(report.value(QStringLiteral("lens_applied")).toBool() == true);
    CHECK(report.value(QStringLiteral("physical")).toObject() == MakePhysicalCameraJson(settings));
    const QJsonObject values = report.value(QStringLiteral("resolved")).toObject();
    CHECK(values.value(QStringLiteral("aperture_diameter")).toDouble() == Catch::Approx(0.05));
    CHECK(values.value(QStringLiteral("focal_length_mm")).toDouble() == Catch::Approx(100));

    const ResolvedWorldCamera before = resolved;
    lens.Projection = camera::CameraProjection::OrthographicFinite;
    CHECK(TryResolveWorldCamera(view, lens, WIDE_ASPECT, resolved) == false);
    CHECK(TryResolveWorldCamera(PreviewStartView{}, camera::CameraLens{}, WIDE_ASPECT, resolved) == false);
    CHECK(resolved.Settings == before.Settings);
}

TEST_CASE("The viewport keeps the World camera's lens when it is resized or the camera changes",
          "[editor][world-camera]")
{
    constexpr int32 HEIGHT = 200;
    constexpr int32 NARROW_WIDTH = 300;
    constexpr int32 WIDE_WIDTH = 600;
    camera::PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Sensor.GateFit = camera::CameraGateFit::Horizontal;
    RenderScene scene;
    scene.Meshes.append(PreviewMesh{});
    scene.Identity = QByteArrayLiteral("resized");
    scene.HasStartView = true;
    scene.StartView = MakeView(settings);
    RenderPreview preview;
    preview.Resize(NARROW_WIDTH, HEIGHT, 1);
    REQUIRE(preview.SetScene(scene) == true);
    const auto getFov = [&preview]() { return preview.GetVisibleCameraSample().Lens.VerticalFov; };
    const auto getFocalLength = [&preview]() {
        ResolvedWorldCamera resolved;
        REQUIRE(preview.TryResolveCamera(resolved) == true);
        return resolved.Resolution.Optics.FocalLengthMillimetres;
    };
    // The 36 mm gate width is fitted, so twice the aspect images half the gate height.
    CHECK(getFov() == Catch::Approx(2 * std::atan(24.0 / 100)));
    preview.Resize(WIDE_WIDTH, HEIGHT, 1);
    CHECK(getFov() == Catch::Approx(2 * std::atan(12.0 / 100)));
    CHECK(getFocalLength() == 50.0F);

    // A zoom stays a zoom: 80 mm remains 80 mm at the other aspect and back.
    const float32 zoomedFov = 2 * std::atan(12.0F / 160);
    preview.SetVerticalFovDegrees(math::RadiansToDegrees(zoomedFov));
    REQUIRE(getFocalLength() == Catch::Approx(80));
    preview.Resize(NARROW_WIDTH, HEIGHT, 1);
    CHECK(getFov() == Catch::Approx(2 * std::atan(24.0 / 160)));
    CHECK(getFocalLength() == Catch::Approx(80));
    preview.Resize(WIDE_WIDTH, HEIGHT, 1);
    CHECK(getFov() == Catch::Approx(zoomedFov));

    // Settings that arrive with the World, as from Undo, move only a viewport that shows the camera's own lens.
    settings.Lens.FocalLengthMillimetres = 25;
    scene.StartView = MakeView(settings);
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(getFov() == Catch::Approx(zoomedFov));
    REQUIRE(preview.GoToStartView() == true);
    preview.Fly({1, 0, 0}, 1, 1);
    const math::Vector3d eyeWorld = preview.GetVisibleCameraSample().Pose.Position;
    settings.Lens.FocalLengthMillimetres = 50;
    scene.StartView = MakeView(settings);
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(getFov() == Catch::Approx(2 * std::atan(12.0 / 100)));
    CHECK(preview.GetVisibleCameraSample().Pose.Position == eyeWorld);

    // A camera without physical settings has no gate, so neither change moves its field of view.
    scene.StartView = {};
    scene.StartView.EyeWorld = {0, 0, 3};
    REQUIRE(preview.SetScene({}) == true);
    REQUIRE(preview.SetScene(scene) == true);
    const float32 plainFov = getFov();
    preview.Resize(NARROW_WIDTH, HEIGHT, 1);
    scene.StartView.VerticalFov = 0.5F;
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(getFov() == plainFov);
}

TEST_CASE("The Camera tab edits one authority and derives the other", "[editor][world-camera]")
{
    WorldCameraPanel panel;
    panel.SetViewportAspect(WIDE_ASPECT);
    // Without stored settings the tab shows the Game default at the view's own field of view.
    PreviewStartView plain;
    plain.VerticalFov = math::DegreesToRadians(45.0F);
    panel.SetCamera(WorldCameraAvailability::Editable, plain);
    panel.show();
    CHECK(panel.GetSettings().Lens.VerticalFov == plain.VerticalFov);
    const QLineEdit* fovOrNull = panel.findChild<QLineEdit*>(QStringLiteral("worldCameraVerticalFov"));
    const QLineEdit* focalOrNull = panel.findChild<QLineEdit*>(QStringLiteral("worldCameraFocalLengthEdit"));
    REQUIRE(fovOrNull != nullptr);
    REQUIRE(focalOrNull != nullptr);
    CHECK(fovOrNull->text() == QStringLiteral("45"));
    CHECK(fovOrNull->isVisibleTo(&panel) == true);
    CHECK(focalOrNull->isVisibleTo(&panel) == false);

    // Accept every valid edit, as the World does.
    QString refusal;
    QObject::connect(&panel,
                     &WorldCameraPanel::SettingsEdited,
                     &panel,
                     [&](const camera::PhysicalCameraSettings& next) {
                         if (CheckPhysicalCamera(next, refusal) == false)
                         {
                             panel.ShowError(refusal);
                             return;
                         }
                         refusal.clear();
                         panel.SetCamera(WorldCameraAvailability::Editable, MakeView(next));
                     });
    Choose(panel, "worldCameraMode", QStringLiteral("Physical"));
    CHECK(fovOrNull->isVisibleTo(&panel) == false);
    CHECK(focalOrNull->isVisibleTo(&panel) == true);
    CHECK(panel.GetSettings().Lens.VerticalFov == 0);
    EnterText(panel, "worldCameraFocalLengthEdit", QStringLiteral("50"));
    CHECK(panel.GetSettings().Lens.FocalLengthMillimetres == 50);
    CHECK(GetLabel(panel, "worldCameraFieldOfView").endsWith(QStringLiteral("× 26.99°")) == true);
    EnterText(panel, "worldCameraFNumber", QStringLiteral("2"));
    CHECK(GetLabel(panel, "worldCameraApertureDiameter") == QStringLiteral("25 mm"));
    EnterText(panel, "worldCameraExposureTime", QStringLiteral("1/50"));
    CHECK(panel.GetSettings().Shutter.ExposureTimeSeconds == 1.0F / 50.0F);
    EnterText(panel, "worldCameraFNumber", QStringLiteral("2.8"));
    Choose(panel, "worldCameraExposurePolicy", QStringLiteral("Physical"));
    // f/2.8, 1/50 s, ISO 100 from the design's derivation table.
    CHECK(GetLabel(panel, "worldCameraExposureValue") == QStringLiteral("8.615"));

    // A refused number names its range, keeps the draft and leaves the settings alone.
    const camera::PhysicalCameraSettings accepted = panel.GetSettings();
    EnterText(panel, "worldCameraFNumber", QStringLiteral("0"));
    CHECK(GetLabel(panel, "worldCameraStatus").contains(QStringLiteral("0.1 to 1000")) == true);
    CHECK(panel.findChild<QLineEdit*>(QStringLiteral("worldCameraFNumber"))->text() == QStringLiteral("0"));
    CHECK(panel.GetSettings() == accepted);
    EnterText(panel, "worldCameraFNumber", QStringLiteral("wide"));
    CHECK(GetLabel(panel, "worldCameraStatus").contains(QStringLiteral("is not a number")) == true);
    EnterText(panel, "worldCameraFNumber", QStringLiteral("4"));
    CHECK(panel.findChild<QLabel*>(QStringLiteral("worldCameraStatus"))->isVisibleTo(&panel) == false);
    CHECK(panel.GetSettings().Lens.FNumber == 4);
}

TEST_CASE("The Camera tab fits a narrow dock without horizontal scrolling", "[editor][world-camera][layout]")
{
    // Content width of the World lists beside a viewport in the default layout.
    constexpr int32 NARROW_WIDTH = 256;
    constexpr int32 HEIGHT = 700;
    for (const bool isPhysical : {false, true})
    {
        INFO("Physical: " << isPhysical);
        camera::PhysicalCameraSettings settings;
        if (isPhysical == true)
        {
            settings = MakeFiftyMillimetre();
        }
        WorldCameraPanel panel;
        panel.SetCamera(WorldCameraAvailability::Editable, MakeView(settings));
        panel.resize(NARROW_WIDTH, HEIGHT);
        panel.show();
        QCoreApplication::processEvents();
        const QScrollArea* scrollOrNull = panel.findChild<QScrollArea*>();
        REQUIRE(scrollOrNull != nullptr);
        CHECK(scrollOrNull->horizontalScrollBar()->maximum() == 0);
        const QLineEdit* isoOrNull = panel.findChild<QLineEdit*>(QStringLiteral("worldCameraMaximumIso"));
        REQUIRE(isoOrNull != nullptr);
        CHECK(isoOrNull->text() == QStringLiteral("10000000"));
        CHECK(isoOrNull->cursorPosition() == 0);
        const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
        if (captures.isEmpty() == false)
        {
            REQUIRE(scrollOrNull->widget()->grab().save(
                        captures + (isPhysical == true ? QStringLiteral("-camera-physical.png")
                                                       : QStringLiteral("-camera-simple.png"))) == true);
        }
    }
}

TEST_CASE("Every camera preset applies and Game default keeps the framing", "[editor][world-camera]")
{
    WorldCameraPanel panel;
    camera::PhysicalCameraSettings settings = MakeFiftyMillimetre();
    settings.Lens.FocusDistance = 3;
    panel.SetViewportAspect(WIDE_ASPECT);
    const PreviewStartView view = MakeView(settings);
    const QComboBox* presetsOrNull = panel.findChild<QComboBox*>(QStringLiteral("worldCameraPreset"));
    REQUIRE(presetsOrNull != nullptr);
    REQUIRE(presetsOrNull->count() > 1);
    camera::PhysicalCameraSettings applied;
    QObject::connect(&panel,
                     &WorldCameraPanel::SettingsEdited,
                     &panel,
                     [&applied](const camera::PhysicalCameraSettings& next) { applied = next; });
    for (int32 index = 0; index < presetsOrNull->count(); ++index)
    {
        panel.SetCamera(WorldCameraAvailability::Editable, view);
        Choose(panel, "worldCameraPreset", presetsOrNull->itemText(index));
        QString error;
        INFO(presetsOrNull->itemText(index).toStdString());
        CHECK(CheckPhysicalCamera(applied, error) == true);
        CHECK(applied.Lens.FocusDistance == 3);
        if (index == 0)
        {
            CHECK(applied.Effects.DepthOfField == camera::CameraEffectPolicy::Off);
            CHECK(ComputeStartViewFov(MakeView(applied), WIDE_ASPECT) ==
                  Catch::Approx(ComputeStartViewFov(view, WIDE_ASPECT)));
        }
    }
}

TEST_CASE("Surface picking returns the nearest world position for the focus gesture", "[editor][world-camera]")
{
    RenderScene scene;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("plate");
    object.Mesh = 0;
    object.Transform.Translation = {0, 0, -1.25F};
    scene.Objects.append(object);
    scene.Identity = QByteArrayLiteral("focus-pick");
    scene.HasStartView = true;
    scene.StartView = MakeView(MakeFiftyMillimetre());
    scene.StartView.EyeWorld = {0, 0, 3};
    RenderPreview preview;
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.GoToStartView() == true);
    CHECK(math::RadiansToDegrees(preview.GetVisibleCameraSample().Lens.VerticalFov) ==
          Catch::Approx(FIFTY_MILLIMETRE_FOV_DEGREES).margin(0.01));
    ResolvedWorldCamera resolved;
    CHECK(preview.TryResolveCamera(resolved) == true);
    ViewportObjectInteraction interaction(preview, nullptr);
    const QRectF frame{0, 0, 800, 600};
    math::Vector3d positionWorld;
    REQUIRE(interaction.TryPickSurfacePoint(frame.center(), frame, positionWorld) == true);
    CHECK(positionWorld.Z == Catch::Approx(-1.25));
    const math::Vector3d before = positionWorld;
    CHECK(interaction.TryPickSurfacePoint(frame.topLeft(), frame, positionWorld) == false);
    CHECK(positionWorld == before);
}

TEST_CASE("Camera edits are undoable World edits and the start view keeps them", "[editor][world-camera][world]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = MakeProject(directory);
    const QString source = WriteRoomScene(directory);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("room.world.json"))) == true);
    WorldCameraPanel* panelOrNull = workspace.findChild<WorldCameraPanel*>();
    REQUIRE(panelOrNull != nullptr);
    CHECK(GetLabel(*panelOrNull, "worldCameraEmptyText").contains(QStringLiteral("Import a scene")) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    WaitForWorld(workspace);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    RenderPreview& preview = levelOrNull->GetRenderPreview();
    const PreviewStartView imported = GetStoredView(workspace);
    CHECK(imported.HasPhysicalSettings == false);

    Choose(*panelOrNull, "worldCameraMode", QStringLiteral("Physical"));
    REQUIRE(GetStoredView(workspace).HasPhysicalSettings == true);
    WaitForWorld(workspace);
    EnterText(*panelOrNull, "worldCameraFocalLengthEdit", QStringLiteral("50"));
    WaitForWorld(workspace);
    PreviewStartView stored = GetStoredView(workspace);
    REQUIRE(stored.HasPhysicalSettings == true);
    CHECK(stored.Physical.Lens.FocalLengthMillimetres == 50);
    CHECK(stored.EyeWorld == imported.EyeWorld);
    // The viewport shows the new lens, and the reference capture reads the same settings.
    CHECK(math::RadiansToDegrees(preview.GetVisibleCameraSample().Lens.VerticalFov) ==
          Catch::Approx(FIFTY_MILLIMETRE_FOV_DEGREES).margin(0.01));
    ResolvedWorldCamera resolved;
    REQUIRE(QTest::qWaitFor([&]() { return preview.TryResolveCamera(resolved) == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    CHECK(resolved.Settings == stored.Physical);

    // The focus gesture finishes through the viewport's signal; the View menu offers it as well.
    CHECK(levelOrNull->GetViewport().GetFocusPickAction().isVisible() == true);
    Q_EMIT levelOrNull->GetViewport().FocusPickFinished(2.5F, {});
    WaitForWorld(workspace);
    CHECK(GetStoredView(workspace).Physical.Lens.FocusDistance == 2.5F);
    CHECK(GetLabel(*panelOrNull, "worldCameraStatus").contains(QStringLiteral("2.5")) == true);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(GetStoredView(workspace).Physical == stored.Physical);
    CHECK(panelOrNull->GetSettings() == stored.Physical);

    // Undo and Redo of a lens edit show that lens and leave the camera where it is.
    const math::Vector3d eyeWorld = preview.GetVisibleCameraSample().Pose.Position;
    const auto showsFov = [&preview](float32 radians) {
        return QTest::qWaitFor(
            [&]() {
                return std::abs(preview.GetVisibleCameraSample().Lens.VerticalFov - radians) <= 1.0e-3F * radians;
            },
            SETTLE_TIMEOUT_MILLISECONDS);
    };
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(showsFov(imported.VerticalFov) == true);
    workspace.Redo();
    WaitForWorld(workspace);
    CHECK(showsFov(static_cast<float32>(math::DegreesToRadians(FIFTY_MILLIMETRE_FOV_DEGREES))) == true);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == eyeWorld);

    // The document rejects a hand-edited block and says what to change.
    WorldDocument document = workspace.Document();
    QJsonObject cameraJson = document.SceneLevel().value(QStringLiteral("camera")).toObject();
    QString documentError;
    cameraJson.insert(QStringLiteral("physical"), QJsonObject{{QStringLiteral("aperture"), 2}});
    CHECK(document.SetSceneStartView(cameraJson, documentError) == false);
    CHECK(documentError.contains(QStringLiteral("physical settings: aperture")) == true);
    cameraJson.remove(QStringLiteral("physical"));
    cameraJson.insert(QStringLiteral("lens"), QJsonObject{});
    CHECK(document.SetSceneStartView(cameraJson, documentError) == false);

    // A refused edit is explained in the tab and leaves the World alone.
    EnterText(*panelOrNull, "worldCameraIso", QStringLiteral("0"));
    CHECK(GetLabel(*panelOrNull, "worldCameraStatus").startsWith(QStringLiteral("ISO: 0 is outside 1 to")) == true);
    QString refusal;
    camera::PhysicalCameraSettings refused = stored.Physical;
    refused.Lens.FocalLengthMillimetres = 0;
    CHECK(CheckPhysicalCamera(refused, refusal) == false);
    CHECK(refusal.startsWith(QStringLiteral("Focal length: 0 is outside")) == true);
    CHECK(GetStoredView(workspace).Physical == stored.Physical);

    // Setting the start view moves the camera and keeps its lens.
    preview.Fly({1, 0, 0}, 1, 30);
    levelOrNull->GetViewport().GetStartViewSaveAction().trigger();
    WaitForWorld(workspace);
    const PreviewStartView moved = GetStoredView(workspace);
    CHECK(math::Distance(moved.EyeWorld, stored.EyeWorld) > 1);
    CHECK(moved.Physical == stored.Physical);
    workspace.StopPreview();
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
namespace
{
/// A software adapter compiles the first frame's shaders within it.
constexpr int32 FRAME_TIMEOUT_MILLISECONDS = 60000;

/// Sets an environment variable for one test and restores its value.
class ScopedEnvironment final
{
public:
    ScopedEnvironment(const char* name, const QByteArray& value)
        : mName(name), mPrevious(qgetenv(name)), mHasPrevious(qEnvironmentVariableIsSet(name))
    {
        qputenv(name, value);
    }
    ~ScopedEnvironment()
    {
        if (mHasPrevious == true)
        {
            qputenv(mName, mPrevious);
        }
        else
        {
            qunsetenv(mName);
        }
    }
    ScopedEnvironment(const ScopedEnvironment&) = delete;
    ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

private:
    const char* mName;
    QByteArray mPrevious;
    bool mHasPrevious;
};

bool HasRasterDevice()
{
    namespace rhi = ludus::graphics::rhi;
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const bool isReady =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface) == rhi::DeviceStatus::Ready;
    rhi::Shutdown();
    return isReady;
}
} // namespace

TEST_CASE("A viewport click focuses the World camera on the surface under it",
          "[editor][world-camera][viewport][offscreen][gpu]")
{
    if (HasRasterDevice() == false)
    {
        SKIP("No Vulkan device (install lavapipe for this test)");
    }
    const ScopedEnvironment presentation("LUDUS_EDITOR_VIEWPORT", QByteArrayLiteral("offscreen"));
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = MakeProject(directory);
    const QString source = WriteRoomScene(directory);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.resize(1280, 900);
    workspace.show();
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("room.world.json"))) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    WaitForWorld(workspace);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    PreviewViewport& viewport = levelOrNull->GetViewport();
    const WorldCameraPanel* panelOrNull = workspace.findChild<WorldCameraPanel*>();
    REQUIRE(panelOrNull != nullptr);
    const auto waitForFrame = [&viewport]() {
        const uint64 frames = viewport.PresentedFrames();
        REQUIRE(QTest::qWaitFor([&viewport, frames]() { return viewport.PresentedFrames() > frames; },
                                FRAME_TIMEOUT_MILLISECONDS) == true);
    };
    waitForFrame();
    // The gesture starts from the tab or from the View menu, which needs no panel.
    QPushButton* pickOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldCameraPickFocus"));
    REQUIRE(pickOrNull != nullptr);
    pickOrNull->click();
    QTest::keyClick(&viewport, Qt::Key_Escape);
    CHECK(GetStoredView(workspace).HasPhysicalSettings == false);
    INFO(GetLabel(*panelOrNull, "worldCameraStatus").toStdString());

    const QPoint center = viewport.GetInteractionFrame().center().toPoint();
    viewport.GetFocusPickAction().trigger();
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, center);
    WaitForWorld(workspace);
    const PreviewStartView stored = GetStoredView(workspace);
    REQUIRE(stored.HasPhysicalSettings == true);
    // The view's axis meets the floor at the origin.
    CHECK(static_cast<float64>(stored.Physical.Lens.FocusDistance) ==
          Catch::Approx(math::Length(stored.EyeWorld)).epsilon(0.02));

    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (captures.isEmpty() == false)
    {
        for (QTabWidget* tabs : workspace.findChildren<QTabWidget*>())
        {
            if (tabs->indexOf(panelOrNull) >= 0)
            {
                tabs->setCurrentWidget(const_cast<WorldCameraPanel*>(panelOrNull));
            }
        }
        waitForFrame();
        REQUIRE(workspace.grab().save(captures + QStringLiteral("-world-camera.png")) == true);
    }

    // An orthographic view has no lens to focus.
    levelOrNull->GetRenderPreview().SetOrthographic(true);
    QString refusal;
    CHECK(viewport.BeginFocusPick(refusal) == false);
    CHECK(refusal.contains(QStringLiteral("Perspective")) == true);
    workspace.StopPreview();
}
#endif

TEST_CASE("Editor maps resolved physical World camera optics into camera aperture diffraction settings and report",
          "[editor][world-camera][camera-aperture]")
{
    PreviewStartView view;
    camera::PhysicalCameraSettings physical = MakeFiftyMillimetre();
    physical.Lens.FNumber = 16.0F;
    physical.Lens.BladeCount = renderer::CAMERA_APERTURE_HEXAGON_BLADES;
    physical.Lens.BladeRotation = math::DegreesToRadians(30.0F);
    physical.Sensor.WidthMillimetres = 0.12F;
    physical.Sensor.HeightMillimetres = 0.12F;
    SetPhysicalCamera(physical, view);

    camera::CameraLens lens;
    lens.Projection = camera::CameraProjection::PerspectiveFinite;
    lens.VerticalFov = ComputeStartViewFov(view, 1.0F);
    ResolvedWorldCamera resolved;
    REQUIRE(TryResolveWorldCamera(view, lens, 1.0F, resolved) == true);

    constexpr float64 SENSOR_WAVELENGTH_M = renderer::DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES;
    constexpr float64 SCENE_COMPARISON_WAVELENGTH_M = 0.005;
    const renderer::CameraApertureSettings settings =
        MakeCameraApertureSettings(resolved,
                                   renderer::CameraApertureMode::IntensityMean,
                                   SENSOR_WAVELENGTH_M,
                                   SCENE_COMPARISON_WAVELENGTH_M,
                                   1.0);
    CHECK(settings.BladeCount == renderer::CAMERA_APERTURE_HEXAGON_BLADES);
    CHECK(settings.FocalLengthMetres == Catch::Approx(0.05));
    CHECK(settings.GateWidthMetres == Catch::Approx(0.00012));
    CHECK(settings.GateHeightMetres == Catch::Approx(0.00012));
    CHECK(settings.ApertureDiameterMetres == Catch::Approx(0.05 / 16.0));
    CHECK(settings.SensorWavelengthMetres == SENSOR_WAVELENGTH_M);
    CHECK(settings.SceneComparisonWavelengthMetres == SCENE_COMPARISON_WAVELENGTH_M);

    renderer::CameraApertureGeometry geometry;
    renderer::CameraApertureValidation validation;
    REQUIRE(renderer::ResolveCameraApertureGeometry(settings, 64, 64, geometry, validation) == true);
    CHECK(geometry.FNumber == Catch::Approx(16.0));
    CHECK(geometry.PixelPitchXMetres == Catch::Approx(0.00012 / 64.0));

    renderer::CameraApertureMetrics metrics;
    metrics.Seed = 3803ULL;
    metrics.RealizationCount = 1;
    metrics.OutputIdentity = 0x12345678ULL;
    const QJsonObject report = MakeCameraApertureReport(settings, geometry, metrics);
    CHECK(report.value(QStringLiteral("format")).toString() == QStringLiteral("ludus.camera_aperture_diffraction"));
    CHECK(report.value(QStringLiteral("mode")).toString() == QStringLiteral("intensity_mean"));
    CHECK(report.value(QStringLiteral("blade_count")).toInt() == 6);
    CHECK(report.value(QStringLiteral("sensor_wavelength_m")).toDouble() == Catch::Approx(SENSOR_WAVELENGTH_M));
    CHECK(report.value(QStringLiteral("scene_comparison_wavelength_m")).toDouble() ==
          Catch::Approx(SCENE_COMPARISON_WAVELENGTH_M));
    CHECK(report.value(QStringLiteral("output_identity")).toString() == QStringLiteral("12345678"));
}
