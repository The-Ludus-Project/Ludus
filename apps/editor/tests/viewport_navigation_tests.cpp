#include "internal/editor_camera_controller.h"
#include "internal/orientation_widget.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "traversal_fixture.h"
#include "viewport_fixture.h"
#include "viewport_pacing.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <QWindow>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::foundation;
using namespace ludus::editor;
namespace math = ludus::foundation::math;
namespace camera = ludus::gameplay::camera;
namespace rr = ludus::graphics::renderer;
#if defined(Q_OS_MACOS) && defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace ludus::editor::tests
{
void ActivateViewportForPacing(PreviewViewport& inoutViewport);
}
#endif
namespace
{
/// Length of each sampled pacing window.
constexpr int32 PACING_WINDOW_MILLISECONDS = 1000;
/// Interleaved idle and input windows, starting with idle: five of each.
constexpr usize PACING_WINDOW_COUNT = 10;
/// Camera update period while input is active.
constexpr int32 PACING_INPUT_INTERVAL_MILLISECONDS = 2;
/// Presentation ticks reserved before sampling, well above the windows at any display rate.
constexpr usize PACING_TIMELINE_CAPACITY = 8192;
/// Host conditions observed at the end of one pacing window.
struct PacingWindowHost final
{
    /// PresentedFrames() advance during the window, to cross-check the ImagePresented timeline.
    uint64 PresentedFrames = 0;
    /// Whether the viewport's native window was exposed (not occluded or minimized).
    bool IsExposed = false;
    /// Whether the application was active, as for a real viewport drag.
    bool IsActive = false;
};
/// Raw windows, ticks relative to the first window and gap summaries as JSON, for failure reports
/// and LUDUS_EDITOR_PACING_RECORD.
QString DescribePacingRecord(BorrowedView<const uint64> presentedTicks,
                             BorrowedView<const tests::ViewportPacingWindow> windows,
                             BorrowedView<const PacingWindowHost> hosts,
                             const QString& statistics)
{
    const uint64 origin = windows.IsEmpty() == true ? 0 : windows[0].BeginTicks;
    QJsonArray windowRecords;
    for (usize index = 0; index < windows.GetSize(); ++index)
    {
        const tests::ViewportPacingWindow& window = windows[index];
        const PacingWindowHost host = index < hosts.GetSize() ? hosts[index] : PacingWindowHost{};
        QJsonArray presented;
        QJsonArray intervals;
        uint64 previous = 0;
        for (const uint64 ticks : presentedTicks)
        {
            if (ticks < window.BeginTicks || ticks >= window.EndTicks)
            {
                continue;
            }
            if (presented.isEmpty() == false)
            {
                intervals.append(static_cast<qint64>(ticks - previous));
            }
            presented.append(static_cast<qint64>(ticks - window.BeginTicks));
            previous = ticks;
        }
        tests::ViewportPacingWindowSummary summary;
        const bool isSummarized = tests::SummarizeViewportPacingWindow(presentedTicks, window, summary);
        windowRecords.append(QJsonObject{
            {QStringLiteral("kind"),
             window.Kind == tests::ViewportPacingWindowKind::Input ? QStringLiteral("input") : QStringLiteral("idle")},
            {QStringLiteral("beginNs"), static_cast<qint64>(window.BeginTicks - origin)},
            {QStringLiteral("endNs"), static_cast<qint64>(window.EndTicks - origin)},
            {QStringLiteral("inputCount"), static_cast<qint64>(window.InputCount)},
            {QStringLiteral("images"), static_cast<qint64>(summary.Images)},
            {QStringLiteral("presentedFrames"), static_cast<qint64>(host.PresentedFrames)},
            {QStringLiteral("isExposed"), host.IsExposed},
            {QStringLiteral("isActive"), host.IsActive},
            {QStringLiteral("isSummarized"), isSummarized},
            {QStringLiteral("medianIntervalNs"), static_cast<qint64>(summary.MedianInterval)},
            {QStringLiteral("p95IntervalNs"), static_cast<qint64>(summary.P95Interval)},
            {QStringLiteral("longestGapNs"), static_cast<qint64>(summary.LongestGap)},
            {QStringLiteral("presentedNs"), presented},
            {QStringLiteral("intervalsNs"), intervals},
        });
    }
    const QJsonObject record{
        {QStringLiteral("observationPoint"),
         QStringLiteral("PreviewViewport::ImagePresented (new image handed to Qt)")},
        {QStringLiteral("clock"), QStringLiteral("foundation::time::NowTicks, nanoseconds")},
        {QStringLiteral("windowMilliseconds"), PACING_WINDOW_MILLISECONDS},
        {QStringLiteral("inputIntervalMilliseconds"), PACING_INPUT_INTERVAL_MILLISECONDS},
        {QStringLiteral("statistics"), statistics},
        {QStringLiteral("windows"), windowRecords},
    };
    return QString::fromUtf8(QJsonDocument(record).toJson(QJsonDocument::Compact));
}
constexpr QSize ORIENTATION_TEST_VIEWPORT_SIZE(800, 600);
constexpr int ORIENTATION_TEST_WAIT_MILLISECONDS = 120000;
RenderScene MakeNavigationScene()
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("navigation-fixture");
    scene.Radius = 1000;
    PreviewMesh mesh;
    mesh.Positions = {{-0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, 0.5F}};
    scene.Meshes.push_back(mesh);
    scene.Textures.push_back({});
    scene.Surfaces.push_back({ .Texture = 0 });
    PreviewObject object;
    object.Id = QStringLiteral("selected-cube");
    object.Texture = 0;
    object.Surface = 0;
    object.Transform = math::ToAffine3(math::TransformTRS{});
    scene.Objects.push_back(object);
    PreviewCamera authored;
    authored.Id = QStringLiteral("authored-camera");
    authored.Sample.Pose.Position = {0, 1, 6};
    REQUIRE(math::TryFromAxisAngle({0, 0, 1}, 0.3F, authored.Sample.Pose.Orientation) == math::MathStatus::Success);
    authored.Sample.Lens.Projection = camera::CameraProjection::PerspectiveInfinite;
    authored.Sample.Lens.NearPlane = 0.01F;
    scene.Cameras.push_back(authored);
    return scene;
}
void AddCollisionQuad(PreviewMesh& inoutMesh,
                      math::Vector3 firstWorld,
                      math::Vector3 secondWorld,
                      math::Vector3 thirdWorld,
                      math::Vector3 fourthWorld)
{
    const uint32 first = static_cast<uint32>(inoutMesh.Positions.size());
    inoutMesh.Positions.append({firstWorld, secondWorld, thirdWorld, fourthWorld});
    inoutMesh.Indices.append({first, first + 1, first + 2, first + 2, first + 1, first + 3});
}

RenderScene MakeWalkingScene()
{
    RenderScene scene = MakeNavigationScene();
    scene.StaticColliderEntityIds.insert(scene.Objects[0].Id);
    PreviewMesh& mesh = scene.Meshes[0];
    mesh.Positions.clear();
    AddCollisionQuad(mesh, {-5, 0, -5}, {-5, 0, 5}, {5, 0, -5}, {5, 0, 5});
    AddCollisionQuad(mesh, {1, 0, -2}, {1, 0, 2}, {1, 0.25F, -2}, {1, 0.25F, 2});
    AddCollisionQuad(mesh, {1, 0.25F, -2}, {1, 0.25F, 2}, {3, 0.25F, -2}, {3, 0.25F, 2});
    AddCollisionQuad(mesh, {3, 0, -5}, {3, 0, 5}, {3, 4, -5}, {3, 4, 5});
    // Include an extra triangle pair so the query also crosses the tree split.
    AddCollisionQuad(mesh, {-4, 0, -5}, {-4, 0, 5}, {-4, 4, -5}, {-4, 4, 5});
    return scene;
}
} // namespace
TEST_CASE("Empty project navigation frames the first scene while saved navigation is preserved",
          "[editor][navigation][fallback]")
{
    RenderScene scene = MakeNavigationScene();
    scene.Meshes[0].Positions = {{-100, -100, -100}, {100, 100, 100}};
    RenderPreview preview;
    preview.RestoreNavigation({});
    const float64 initialDistance = preview.Navigation().value(QStringLiteral("distance")).toDouble();
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(preview.Navigation().value(QStringLiteral("distance")).toDouble() > initialDistance);
    preview.Fly({1, 0, 0}, 1, 10);
    const QJsonObject saved = preview.Navigation();
    RenderPreview restored;
    restored.RestoreNavigation(saved);
    REQUIRE(restored.SetScene(scene) == true);
    const QJsonObject actual = restored.Navigation();
    CHECK(actual.value(QStringLiteral("eyeX")).toDouble() ==
          Catch::Approx(saved.value(QStringLiteral("eyeX")).toDouble()));
    CHECK(actual.value(QStringLiteral("eyeY")).toDouble() ==
          Catch::Approx(saved.value(QStringLiteral("eyeY")).toDouble()));
    CHECK(actual.value(QStringLiteral("eyeZ")).toDouble() ==
          Catch::Approx(saved.value(QStringLiteral("eyeZ")).toDouble()));
    CHECK(restored.GetFocusDistance() == Catch::Approx(preview.GetFocusDistance()));
}

TEST_CASE("Detaching an authored viewport camera preserves its pose lens and visible image", "[editor][navigation]")
{
    RenderPreview preview;
    const RenderScene scene = MakeNavigationScene();
    REQUIRE(preview.SetScene(scene) == true);
    preview.Navigate(0, {25, 20}, 3, false);
    rr::ViewDescription before;
    rr::ViewDescription after;
    QString error;
    REQUIRE(preview.DescribeView(800, 600, before, error) == true);
    const QJsonObject authoredState = preview.Navigation();
    preview.Zoom(0);
    preview.Orbit(0, 0);
    preview.Pan(0, 0);
    CHECK(preview.Navigation() == authoredState);
    preview.Navigate(-1, {-80, -40}, 20, false);
    REQUIRE(preview.DescribeView(800, 600, after, error) == true);
    CHECK(after.WorldToClip == before.WorldToClip);
    CHECK(after.CameraPosition == before.CameraPosition);
    CHECK(scene.Cameras[0].Sample.Pose.Position.Z == 6);
    preview.Look(0.25F, 0);
    REQUIRE(preview.DescribeView(800, 600, after, error) == true);
    CHECK(after.CameraPosition == before.CameraPosition);
    CHECK(after.CameraForward != before.CameraForward);
}
TEST_CASE("First person navigation collides without changing the authored camera", "[editor][navigation][first-person]")
{
    RenderPreview preview;
    const RenderScene scene = MakeWalkingScene();
    REQUIRE(preview.SetScene(scene) == true);
    preview.Navigate(0, {0, 0}, 1, false);
    const QJsonObject editorNavigation = preview.Navigation();
    const camera::CameraSample editorCamera = preview.GetVisibleCameraSample();
    PreviewViewport viewport(&preview, nullptr, false);
    viewport.EnableWorldContextMenu();
    QSignalSpy contextMenu(&viewport, &PreviewViewport::WorldContextMenuRequested);
    camera::CameraSample spawn = editorCamera;
    spawn.Pose.Position = {0, 2, 0};
    REQUIRE(math::TryFromAxisAngle({1, 0, 0}, 0.5F, spawn.Pose.Orientation) == math::MathStatus::Success);
    QString error;
    REQUIRE(viewport.BeginFirstPerson(spawn, 3, error) == true);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == spawn.Pose.Position);
    rr::ViewDescription view;
    REQUIRE(preview.DescribeView(800, 600, view, error) == true);
    CHECK(view.CameraPosition == math::Vector3{0, 2, 0});

    for (uint32 frame = 0; frame < 10; ++frame)
    {
        preview.AdvanceFirstPerson({}, 0.1F, 3, false);
    }
    const math::Vector3d groundedWorld = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(groundedWorld.Y == Catch::Approx(1.602).margin(0.003));
    preview.AdvanceFirstPerson({0, 0, -1}, 0.1F, 3, false);
    const camera::CameraSample moved = preview.GetVisibleCameraSample();
    CHECK(moved.Pose.Position.Y == groundedWorld.Y);
    CHECK(moved.Pose.Position.Z == Catch::Approx(-0.3));
    preview.Look(20, 0);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == moved.Pose.Position);
    CHECK(preview.GetVisibleCameraSample().Pose.Orientation != moved.Pose.Orientation);

    QTest::mousePress(&viewport, Qt::RightButton);
    QTest::keyClick(&viewport, Qt::Key_Space);
    constexpr int32 POLL_MILLISECONDS = 10;
    constexpr int32 MOVEMENT_TIMEOUT_MILLISECONDS = 1000;
    QElapsedTimer timer;
    timer.start();
    while (preview.GetVisibleCameraSample().Pose.Position.Y <= moved.Pose.Position.Y &&
           timer.elapsed() < MOVEMENT_TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    QTest::mouseRelease(&viewport, Qt::RightButton);
    CHECK(contextMenu.count() == 0);
    CHECK(preview.GetVisibleCameraSample().Pose.Position.Y > moved.Pose.Position.Y);
    CHECK(preview.Navigation() == editorNavigation);

    QTest::keyClick(&viewport, Qt::Key_Escape);
    CHECK(preview.IsExploringFirstPerson() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == editorCamera.Pose.Position);
    CHECK(preview.GetVisibleCameraSample().Pose.Orientation == editorCamera.Pose.Orientation);
    REQUIRE(viewport.BeginFirstPerson(spawn, 3, error) == true);
    QFocusEvent focusLost(QEvent::FocusOut);
    QApplication::sendEvent(&viewport, &focusLost);
    CHECK(preview.IsExploringFirstPerson() == false);
    CHECK(preview.Navigation() == editorNavigation);
}

TEST_CASE("Explore replays ordinary walking through the assisted traversal fixture",
          "[editor][navigation][first-person]")
{
    namespace traversal = ludus::gameplay::traversal::fixture;
    const traversal::Room room(traversal::LandingLayout::Lip);
    RenderScene scene = MakeNavigationScene();
    scene.StaticColliderEntityIds.insert(scene.Objects[0].Id);
    PreviewMesh& mesh = scene.Meshes[0];
    mesh.Positions.clear();
    for (const traversal::Surface& surface : room.GetSurfaces())
    {
        constexpr usize LAST_QUAD_VERTEX = traversal::QUAD_VERTEX_COUNT - 1;
        AddCollisionQuad(mesh, surface[0], surface[1], surface[2], surface[LAST_QUAD_VERTEX]);
    }
    RenderPreview preview;
    REQUIRE(preview.SetScene(scene) == true);
    camera::CameraSample spawn = scene.Cameras[0].Sample;
    constexpr math::Vector3d SPAWN_EYE_WORLD{-1.55, traversal::STANDING_EYE_HEIGHT_METRES, 0};
    spawn.Pose = { .Position = SPAWN_EYE_WORLD, .Orientation = {} };
    QString error;
    REQUIRE(preview.BeginFirstPerson(spawn, error) == true);
    ludus::gameplay::traversal::WalkingController directWalk;
    REQUIRE(room.Start(directWalk, SPAWN_EYE_WORLD) ==
            ludus::gameplay::traversal::WalkingController::StartStatus::Ready);

    constexpr float32 FRAME_SECONDS = 0.1F;
    constexpr float32 SPEED = static_cast<float32>(traversal::WALK_SPEED_METRES_PER_SECOND);
    constexpr math::Vector3d VELOCITY_WORLD{traversal::WALK_SPEED_METRES_PER_SECOND, 0, 0};
    constexpr uint32 FRAMES_TO_LEDGE = 18;
    for (uint32 frame = 0; frame < FRAMES_TO_LEDGE; ++frame)
    {
        preview.AdvanceFirstPerson({1, 0, 0}, FRAME_SECONDS, SPEED, false);
        CHECK(preview.GetVisibleCameraSample().Pose.Position ==
              directWalk.Advance(VELOCITY_WORLD, static_cast<float64>(FRAME_SECONDS), false));
    }
    const camera::CameraSample atLedge = preview.GetVisibleCameraSample();
    constexpr float64 MARGIN_METRES = 0.01;
    CHECK(atLedge.Pose.Position.X ==
          Catch::Approx(static_cast<float64>(traversal::LEDGE_X) -
                        ludus::gameplay::traversal::WalkingDimensions{}.Standing.HalfWidthMetres)
              .margin(MARGIN_METRES));
    CHECK(atLedge.Pose.Position.Y ==
          Catch::Approx(static_cast<float64>(traversal::APPROACH_FOOT_Y) + traversal::STANDING_EYE_HEIGHT_METRES)
              .margin(MARGIN_METRES));
    preview.Look(20, 0);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == atLedge.Pose.Position);
    CHECK(preview.GetVisibleCameraSample().Pose.Orientation != atLedge.Pose.Orientation);
}

TEST_CASE("Explore walks up a step and a fast move cannot tunnel through a thin wall",
          "[editor][navigation][first-person]")
{
    RenderPreview preview;
    RenderScene scene = MakeWalkingScene();
    REQUIRE(preview.SetScene(scene) == true);
    camera::CameraSample spawn = scene.Cameras[0].Sample;
    spawn.Pose = { .Position = {0, 1.61, 0}, .Orientation = {} };
    QString error;
    PreviewViewport viewport(&preview, nullptr, false);
    REQUIRE(viewport.BeginFirstPerson(spawn, 3, error) == true);
    for (uint32 frame = 0; frame < 6; ++frame)
    {
        preview.AdvanceFirstPerson({1, 0, 0}, 0.1F, 3, false);
    }
    const math::Vector3d onStepWorld = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(onStepWorld.X > 1);
    CHECK(onStepWorld.Y == Catch::Approx(1.852).margin(0.003));
    preview.AdvanceFirstPerson({1, 0, 0}, 0.1F, 200, false);
    const math::Vector3d atWallWorld = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(atWallWorld.X == Catch::Approx(2.758).margin(0.005));

    // A failed spawn preserves the current view. Publishing different geometry ends the session.
    spawn.Pose.Position = {3, 2, 0};
    CHECK(preview.BeginFirstPerson(spawn, error) == false);
    CHECK(error.contains(QStringLiteral("clear of walls")) == true);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == atWallWorld);
    scene.Identity = QByteArrayLiteral("replacement-collision-fixture");
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(preview.IsExploringFirstPerson() == false);
    QKeyEvent shortcut(QEvent::ShortcutOverride, Qt::Key_F12, Qt::NoModifier);
    shortcut.ignore();
    QApplication::sendEvent(&viewport, &shortcut);
    CHECK(shortcut.isAccepted() == false);
}

TEST_CASE("Explore lands on a stair tread whichever triangle the riser edge precedes",
          "[editor][navigation][first-person]")
{
    // The falling box straddles the riser's top edge, so the riser and the tread meet it at the
    // same landing time. Only the tread supports the player; a jump proves it is grounded.
    constexpr usize ORDER_COUNT = 2;
    constexpr StaticArray<bool, ORDER_COUNT> RISER_ORDERS{true, false};
    for (const bool isRiserFirst : RISER_ORDERS)
    {
        INFO("riser first: " << isRiserFirst);
        RenderScene scene = MakeNavigationScene();
        scene.StaticColliderEntityIds.insert(scene.Objects[0].Id);
        PreviewMesh& mesh = scene.Meshes[0];
        mesh.Positions.clear();
        constexpr float32 TREAD_HEIGHT_METRES = 0.25F;
        if (isRiserFirst == true)
        {
            AddCollisionQuad(mesh, {1, 0, -2}, {1, 0, 2}, {1, TREAD_HEIGHT_METRES, -2}, {1, TREAD_HEIGHT_METRES, 2});
        }
        AddCollisionQuad(mesh,
                         {1, TREAD_HEIGHT_METRES, -2},
                         {1, TREAD_HEIGHT_METRES, 2},
                         {3, TREAD_HEIGHT_METRES, -2},
                         {3, TREAD_HEIGHT_METRES, 2});
        if (isRiserFirst == false)
        {
            AddCollisionQuad(mesh, {1, 0, -2}, {1, 0, 2}, {1, TREAD_HEIGHT_METRES, -2}, {1, TREAD_HEIGHT_METRES, 2});
        }
        RenderPreview preview;
        REQUIRE(preview.SetScene(scene) == true);
        camera::CameraSample spawn = scene.Cameras[0].Sample;
        spawn.Pose = { .Position = {1, 1.95, 0}, .Orientation = {} };
        QString error;
        REQUIRE(preview.BeginFirstPerson(spawn, error) == true);
        for (uint32 frame = 0; frame < 10; ++frame)
        {
            preview.AdvanceFirstPerson({}, 0.1F, 3, false);
        }
        const math::Vector3d landedWorld = preview.GetVisibleCameraSample().Pose.Position;
        CHECK(landedWorld.Y == Catch::Approx(1.852).margin(0.003));
        preview.AdvanceFirstPerson({}, 0.1F, 3, true);
        CHECK(preview.GetVisibleCameraSample().Pose.Position.Y > landedWorld.Y + 0.1);
    }
}

TEST_CASE("Explore skips degenerate collider triangles and names the coordinate limit",
          "[editor][navigation][first-person]")
{
    RenderScene scene = MakeWalkingScene();
    PreviewMesh& mesh = scene.Meshes[0];
    // Collinear corners have no area. The preview has always left such triangles out.
    const uint32 first = static_cast<uint32>(mesh.Positions.size());
    mesh.Positions.append({{-1, 0, 1}, {0, 0, 1}, {1, 0, 1}});
    mesh.Indices.append({first, first + 1, first + 2});
    RenderPreview preview;
    REQUIRE(preview.SetScene(scene) == true);
    camera::CameraSample spawn = scene.Cameras[0].Sample;
    spawn.Pose = { .Position = {0, 1.61, 0}, .Orientation = {} };
    QString error;
    REQUIRE(preview.BeginFirstPerson(spawn, error) == true);
    preview.EndFirstPerson();

    // A spawn outside the collision envelope fails with the limit and preserves the editor view.
    const camera::CameraSample editorCamera = preview.GetVisibleCameraSample();
    constexpr float64 BEYOND_ENVELOPE_METRES = 200000;
    spawn.Pose.Position = {BEYOND_ENVELOPE_METRES, 1.61, 0};
    CHECK(preview.BeginFirstPerson(spawn, error) == false);
    CHECK(error.contains(QStringLiteral("within 100 km of the World origin before exploring")) == true);
    CHECK(preview.IsExploringFirstPerson() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == editorCamera.Pose.Position);

    // So does collider geometry outside it.
    AddCollisionQuad(mesh,
                     {static_cast<float32>(BEYOND_ENVELOPE_METRES), 0, -1},
                     {static_cast<float32>(BEYOND_ENVELOPE_METRES), 0, 1},
                     {static_cast<float32>(BEYOND_ENVELOPE_METRES) + 1, 0, -1},
                     {static_cast<float32>(BEYOND_ENVELOPE_METRES) + 1, 0, 1});
    scene.Identity = QByteArrayLiteral("distant-collision-fixture");
    REQUIRE(preview.SetScene(scene) == true);
    spawn.Pose.Position = {0, 1.61, 0};
    CHECK(preview.BeginFirstPerson(spawn, error) == false);
    CHECK(error.contains(QStringLiteral("within 100 km of the World origin. Move distant collider entities")) == true);
    CHECK(preview.IsExploringFirstPerson() == false);
}

TEST_CASE("Selected object framing ignores scene-wide radius and fits portrait and wide viewports",
          "[editor][navigation]")
{
    constexpr usize ASPECT_COUNT = 3;
    constexpr StaticArray<float32, ASPECT_COUNT> aspects{0.25F, 1, 3};
    constexpr uint32 CORNER_COUNT = 8;
    for (const float32 aspect : aspects)
    {
        EditorCameraController controller;
        const math::Quaternion orientation = controller.GetSample().Pose.Orientation;
        REQUIRE(controller.TryFrame({{-0.5F, -0.5F, -0.5F}, {0.5F, 0.5F, 0.5F}}, aspect) == true);
        CHECK(controller.GetSample().Pose.Orientation == orientation);
        const camera::CameraSample sample = controller.GetSample();
        math::TransformTRS pose;
        pose.Translation = {static_cast<float32>(sample.Pose.Position.X),
                            static_cast<float32>(sample.Pose.Position.Y),
                            static_cast<float32>(sample.Pose.Position.Z)};
        pose.Rotation = sample.Pose.Orientation;
        math::Affine3 worldToView;
        math::Matrix4 viewToClip;
        REQUIRE(math::TryInverse(math::ToAffine3(pose), worldToView) == math::MathStatus::Success);
        REQUIRE(
            math::TryPerspectiveReverseZInfinite(sample.Lens.VerticalFov, aspect, sample.Lens.NearPlane, viewToClip) ==
            math::MathStatus::Success);
        for (uint32 corner = 0; corner < CORNER_COUNT; ++corner)
        {
            const math::Vector4 positionWorld{(corner & 1U) == 0 ? -0.5F : 0.5F,
                                              (corner & 2U) == 0 ? -0.5F : 0.5F,
                                              (corner & 4U) == 0 ? -0.5F : 0.5F,
                                              1};
            math::Vector3 positionNdc;
            REQUIRE(math::TryPerspectiveDivide(viewToClip * math::ToMatrix4(worldToView) * positionWorld,
                                               0,
                                               positionNdc) == math::MathStatus::Success);
            CHECK(math::Abs(positionNdc.X) < 1);
            CHECK(math::Abs(positionNdc.Y) < 1);
        }
    }
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    preview.Resize(200, 800);
    preview.SetSelection(QStringLiteral("selected-cube"));
    REQUIRE(preview.FrameSelection() == true);
    CHECK(preview.GetFocusDistance() < 10);
    for (uint32 step = 0; step < 80; ++step)
    {
        preview.Zoom(1);
    }
    CHECK(preview.GetFocusDistance() < 0.001F);
    const QJsonObject accepted = preview.Navigation();
    preview.SetSelection(QStringLiteral("deleted-object"));
    CHECK(preview.FrameSelection() == false);
    CHECK(preview.Navigation() == accepted);
}
TEST_CASE("Orbit retains the pivot and pan scales with drawable height", "[editor][navigation]")
{
    EditorCameraController first;
    EditorCameraController second;
    const math::Vector3d pivotWorld = first.GetPivotWorld();
    REQUIRE(first.TryRotate(60, 10, true) == true);
    CHECK(math::Distance(first.GetPivotWorld(), pivotWorld) < 0.00001);
    REQUIRE(second.TryAdopt(first.GetSample(), first.GetDistance()) == true);
    REQUIRE(first.TryPan(20, 30, 400) == true);
    REQUIRE(second.TryPan(40, 60, 800) == true);
    CHECK(first.GetSample().Pose.Position == second.GetSample().Pose.Position);
}
TEST_CASE("Fly displacement is stable across presentation rates and persists as an owning C0 sample",
          "[editor][navigation]")
{
    constexpr usize RATE_COUNT = 4;
    constexpr StaticArray<uint32, RATE_COUNT> rates{30, 60, 120, 240};
    for (const uint32 rate : rates)
    {
        EditorCameraController controller;
        camera::CameraSample initial = controller.GetSample();
        initial.Pose.Position = {};
        initial.Pose.Orientation = {};
        REQUIRE(controller.TryAdopt(initial, 1) == true);
        for (uint32 frame = 0; frame < rate; ++frame)
        {
            REQUIRE(controller.TryFly({0, 0, -1}, 1 / static_cast<float32>(rate)) == true);
        }
        CHECK(controller.GetSample().Pose.Position.Z == Catch::Approx(-1).margin(0.00001));
    }
    RenderPreview first;
    REQUIRE(first.SetScene(MakeNavigationScene()) == true);
    first.Look(13.25F, -4.5F);
    first.Fly({1, 0, -1}, 0.05F, 3);
    RenderPreview restored;
    restored.RestoreNavigation(first.Navigation());
    REQUIRE(restored.SetScene(MakeNavigationScene()) == true);
    CHECK(restored.Navigation() == first.Navigation());
    const QJsonObject legacy{{QStringLiteral("yaw"), 45},
                             {QStringLiteral("pitch"), 30},
                             {QStringLiteral("zoom"), 0.002},
                             {QStringLiteral("radius"), 1000},
                             {QStringLiteral("x"), 1},
                             {QStringLiteral("y"), 2},
                             {QStringLiteral("z"), 3}};
    restored.RestoreNavigation(legacy);
    CHECK(restored.GetFocusDistance() == Catch::Approx(2));
    CHECK(restored.Navigation().value(QStringLiteral("x")).toDouble() == Catch::Approx(1));
    CHECK(restored.Navigation().value(QStringLiteral("y")).toDouble() == Catch::Approx(2));
    CHECK(restored.Navigation().value(QStringLiteral("z")).toDouble() == Catch::Approx(3));
}
TEST_CASE("Viewport input frames selection, consumes fractional scrolling and stops fly on focus loss",
          "[editor][navigation]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    viewport.activateWindow();
    viewport.setFocus();
    QApplication::processEvents();
    preview.SetSelection(QStringLiteral("selected-cube"));
    QTest::keyClick(&viewport, Qt::Key_F);
    CHECK(preview.GetFocusDistance() < 10);
    preview.Navigate(0, {25, 20}, 3, false);
    const QJsonObject before = preview.Navigation();
    QWheelEvent
        emptyWheel(QPointF(100, 100), QPointF(100, 100), {}, {}, Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(&viewport, &emptyWheel);
    CHECK(preview.Navigation() == before);
    QWheelEvent trackpad(QPointF(100, 100),
                         QPointF(100, 100),
                         QPoint(0, 2),
                         {},
                         Qt::NoButton,
                         Qt::NoModifier,
                         Qt::ScrollUpdate,
                         false);
    QApplication::sendEvent(&viewport, &trackpad);
    CHECK(preview.Navigation().value(QStringLiteral("camera")).toString().isEmpty() == true);
    viewport.EnableWorldContextMenu();
    const QJsonObject beforeFly = preview.Navigation();
    QTest::mousePress(&viewport, Qt::RightButton);
    QTest::keyPress(&viewport, Qt::Key_W);
    REQUIRE(QTest::qWaitFor(
                [&preview, &beforeFly]() {
                    return preview.Navigation().value(QStringLiteral("eyeZ")) !=
                           beforeFly.value(QStringLiteral("eyeZ"));
                },
                2000) == true);
    const QJsonObject moving = preview.Navigation();
    CHECK(moving.value(QStringLiteral("eyeZ")) != beforeFly.value(QStringLiteral("eyeZ")));
    QFocusEvent lostFocus(QEvent::FocusOut);
    QApplication::sendEvent(&viewport, &lostFocus);
    QTest::qWait(40);
    CHECK(preview.Navigation() == moving);
    QTest::mouseRelease(&viewport, Qt::RightButton);
    QTest::mousePress(&viewport, Qt::RightButton);
    QTest::qWait(40);
    CHECK(preview.Navigation() == moving);
    QTest::mouseRelease(&viewport, Qt::RightButton);
}

TEST_CASE("Antialiasing defaults to Fast, persists with the navigation state and follows the View menu",
          "[editor][navigation][antialiasing]")
{
    RenderPreview preview;
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Fast);
    CHECK(preview.Navigation().value(QStringLiteral("antialiasing")).toString() == QStringLiteral("fast"));
    PreviewViewport viewport(&preview);
    QAction* off = viewport.findChild<QAction*>(QStringLiteral("viewportAntialiasing_off"));
    QAction* fast = viewport.findChild<QAction*>(QStringLiteral("viewportAntialiasing_fast"));
    QAction* balanced = viewport.findChild<QAction*>(QStringLiteral("viewportAntialiasing_balanced"));
    REQUIRE(off != nullptr);
    REQUIRE(fast != nullptr);
    REQUIRE(balanced != nullptr);
    CHECK(fast->isChecked() == true);
    balanced->trigger();
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Balanced);
    CHECK(balanced->isChecked() == true);
    CHECK(fast->isChecked() == false);
    const QJsonObject saved = preview.Navigation();
    CHECK(saved.value(QStringLiteral("antialiasing")).toString() == QStringLiteral("balanced"));
    preview.SetAntialiasing(rr::SpatialAntialiasing::Off);
    CHECK(off->isChecked() == true);
    preview.RestoreNavigation(saved);
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Balanced);
    // A state saved before the setting existed, or with an unknown key, starts at the default.
    QJsonObject legacy = saved;
    legacy.remove(QStringLiteral("antialiasing"));
    preview.RestoreNavigation(legacy);
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Fast);
    legacy.insert(QStringLiteral("antialiasing"), QStringLiteral("ultra"));
    preview.RestoreNavigation(legacy);
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Fast);
    off->trigger();
    CHECK(preview.GetAntialiasing() == rr::SpatialAntialiasing::Off);
}

TEST_CASE("Clicking an orientation handle snaps the viewport to that axis view",
          "[editor][navigation][orientation-widget][gpu]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("A native display and GPU presentation path are required");
    }
    QTemporaryDir directory;
    RenderScene scene;
    tests::MakeLitScene(QFileInfo(directory.path()).canonicalFilePath(), scene, {});
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(ORIENTATION_TEST_VIEWPORT_SIZE);
    viewport.show();
    REQUIRE(preview.SetScene(scene) == true);
    preview.SetShading(PreviewShading::Lit);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([&viewport]() { return viewport.PresentedFrames() > 0; },
                            ORIENTATION_TEST_WAIT_MILLISECONDS) == true);
    REQUIRE(viewport.IsOrientationWidgetShown() == true);
    preview.Navigate(0, {25, 20}, 3, false);
    QWidget* surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("viewportRenderSurface"));
    if (surfaceOrNull == nullptr)
    {
        surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    }
    REQUIRE(surfaceOrNull != nullptr);
    const QRectF rect = GetOrientationWidgetRect(static_cast<qreal>(surfaceOrNull->width()));
    const OrientationLayout layout = BuildOrientationLayout(preview.GetVisibleCameraSample(), rect);
    const OrientationHandle& nearest = layout.Handles[ORIENTATION_HANDLE_COUNT - 1];
    const QPoint click = surfaceOrNull->mapTo(&viewport, nearest.CentrePixel.toPoint());
    QTest::mouseClick(&viewport, Qt::LeftButton, Qt::NoModifier, click);
    EditorAxisView found = EditorAxisView::Top;
    REQUIRE(TryGetEditorAxisView(preview.GetVisibleCameraSample(), found) == true);
    CHECK(found == nearest.View);
}

TEST_CASE("Orthographic pan uses the active width constraint and invalid restore preserves the camera",
          "[editor][navigation]")
{
    EditorCameraController controller;
    camera::CameraSample sample = controller.GetSample();
    sample.Lens.Projection = camera::CameraProjection::OrthographicFinite;
    sample.Lens.VerticalSpan = 2;
    sample.Lens.MinimumVisibleWidth = 8;
    sample.Lens.FarPlane = 100;
    REQUIRE(controller.TryAdopt(sample, 3) == true);
    const math::Vector3d before = controller.GetSample().Pose.Position;
    REQUIRE(controller.TryPan(0, 100, 400, 0.5F) == true);
    CHECK(math::Length(controller.GetSample().Pose.Position - before) == Catch::Approx(4));
    REQUIRE(controller.TryDolly(1) == true);
    CHECK(controller.GetSample().Lens.VerticalSpan == Catch::Approx(1.7F));
    const camera::CameraSample accepted = controller.GetSample();
    CHECK(controller.TrySetDistance(-1) == false);
    CHECK(controller.GetSample().Pose.Position == accepted.Pose.Position);
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    const QJsonObject navigation = preview.Navigation();
    QJsonObject invalid = navigation;
    invalid.insert(QStringLiteral("projection"), 256);
    invalid.insert(QStringLiteral("radius"), 123);
    preview.RestoreNavigation(invalid);
    CHECK(preview.Navigation() == navigation);
    invalid = navigation;
    invalid.insert(QStringLiteral("distance"), -1);
    invalid.insert(QStringLiteral("radius"), 123);
    invalid.insert(QStringLiteral("camera"), QStringLiteral("authored-camera"));
    preview.RestoreNavigation(invalid);
    CHECK(preview.Navigation() == navigation);
}

TEST_CASE("Orthographic viewport projection agrees with its minimum visible width", "[editor][navigation]")
{
    RenderScene scene = MakeNavigationScene();
    scene.Cameras[0].Sample.Lens.Projection = camera::CameraProjection::OrthographicFinite;
    scene.Cameras[0].Sample.Lens.VerticalSpan = 2;
    scene.Cameras[0].Sample.Lens.MinimumVisibleWidth = 8;
    scene.Cameras[0].Sample.Lens.FarPlane = 100;
    const PreviewViewOptions options{ .Camera = 0, .Width = 300, .Height = 600 };
    rr::ViewDescription constrained;
    rr::ViewDescription equivalent;
    QString error;
    REQUIRE(scene.View(options, constrained, error) == true);
    scene.Cameras[0].Sample.Lens.VerticalSpan = 16;
    scene.Cameras[0].Sample.Lens.MinimumVisibleWidth = 0;
    REQUIRE(scene.View(options, equivalent, error) == true);
    CHECK(constrained.WorldToClip == equivalent.WorldToClip);
}

TEST_CASE("Lit viewport gives the render surface its available height without baking",
          "[editor][viewport][layout][gpu]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("A native display and GPU presentation path are required");
    }
    QTemporaryDir directory;
    RenderScene scene;
    tests::MakeLitScene(QFileInfo(directory.path()).canonicalFilePath(), scene, { .HasCollapsedTriangle = true });
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    REQUIRE(preview.SetScene(scene) == true);
    preview.SetShading(PreviewShading::Lit);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([&viewport]() { return viewport.PresentedFrames() > 0; }, 120000) == true);
    CHECK(viewport.findChild<QWidget*>(QStringLiteral("viewportBakeAction")) == nullptr);
    CHECK(viewport.findChild<QWidget*>(QStringLiteral("viewportBakeNotice")) == nullptr);
    CHECK(preview.Status().contains(QStringLiteral("direct lighting")) == true);
    CHECK(preview.Status().contains(QStringLiteral("bake")) == false);
    QWidget* surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("viewportRenderSurface"));
    if (surfaceOrNull == nullptr)
    {
        surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    }
    REQUIRE(surfaceOrNull != nullptr);
    for (const QSize& size : {QSize(800, 600), QSize(500, 360), QSize(1000, 700)})
    {
        const uint64 presented = viewport.PresentedFrames();
        viewport.resize(size);
        preview.Orbit(1, 1);
        REQUIRE(QTest::qWaitFor([&viewport, presented]() { return viewport.PresentedFrames() > presented; }, 30000) ==
                true);
        CHECK(surfaceOrNull->height() > viewport.height() / 2);
        CHECK(surfaceOrNull->width() == viewport.width());
        CHECK(viewport.rect().contains(surfaceOrNull->geometry()) == true);
        CHECK(preview.Running() == true);
    }
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(viewport.grab().save(capture) == true);
    }
    preview.Stop();
}

TEST_CASE("Axis views look along world axes orthographically and keep the pivot and visible height",
          "[editor][navigation][axis-view]")
{
    EditorCameraController controller;
    REQUIRE(controller.TrySetOrbit({1, 2, 3}, {25, 20}, 4) == true);
    const math::Vector3d pivotWorld = controller.GetPivotWorld();
    const camera::CameraLens perspective = controller.GetSample().Lens;
    const float32 visibleHeight =
        2 * 4 * math::Sin(perspective.VerticalFov * 0.5F) / math::Cos(perspective.VerticalFov * 0.5F);
    const math::Aabb3 boundsWorld{{-10, -1, -10}, {10, 5, 10}};
    struct Expectation final
    {
        EditorAxisView View;
        math::Vector3 ForwardWorld;
    };
    for (const Expectation& expectation : {Expectation{EditorAxisView::Top, {0, -1, 0}},
                                           Expectation{EditorAxisView::Bottom, {0, 1, 0}},
                                           Expectation{EditorAxisView::Front, {0, 0, -1}},
                                           Expectation{EditorAxisView::Back, {0, 0, 1}},
                                           Expectation{EditorAxisView::Right, {-1, 0, 0}},
                                           Expectation{EditorAxisView::Left, {1, 0, 0}}})
    {
        INFO(GetEditorAxisViewLabel(expectation.View));
        REQUIRE(controller.TrySetAxisView(expectation.View, &boundsWorld) == true);
        const camera::CameraSample& sample = controller.GetSample();
        CHECK(controller.IsOrthographic() == true);
        const math::Vector3 forwardWorld = math::Rotate(sample.Pose.Orientation, {0, 0, -1});
        CHECK(math::Dot(forwardWorld, expectation.ForwardWorld) > 0.9999F);
        EditorAxisView found = EditorAxisView::Top;
        REQUIRE(TryGetEditorAxisView(sample, found) == true);
        CHECK(found == expectation.View);
        CHECK(sample.Lens.VerticalSpan == Catch::Approx(visibleHeight));
        CHECK(math::Distance(controller.GetPivotWorld(), pivotWorld) < 0.0001);
        // The eye is outside the bounding sphere and the far plane reaches past it.
        const math::Vector3d centerWorld{0, 2, 0};
        const float64 radius = math::Length(math::Vector3d{10, 3, 10});
        CHECK(math::Distance(sample.Pose.Position, centerWorld) >= radius);
        CHECK(static_cast<float64>(sample.Lens.FarPlane) >= math::Distance(sample.Pose.Position, centerWorld) + radius);
        // The vertical views keep yaw defined, so orbiting continues from them.
        CHECK(math::IsFinite(controller.GetYawDegrees()) == true);
    }
    // Orbiting away from the axis keeps the orthographic lens but no longer names an axis.
    REQUIRE(controller.TryRotate(40, 0, true) == true);
    EditorAxisView unchanged = EditorAxisView::Back;
    CHECK(TryGetEditorAxisView(controller.GetSample(), unchanged) == false);
    CHECK(unchanged == EditorAxisView::Back);

    // Perspective returns at the same pivot and visible height, with the kept field of view.
    REQUIRE(controller.TrySetOrthographic(false, &boundsWorld) == true);
    CHECK(controller.IsOrthographic() == false);
    CHECK(controller.GetSample().Lens.VerticalFov == Catch::Approx(perspective.VerticalFov));
    CHECK(controller.GetDistance() == Catch::Approx(4).epsilon(0.001));
    CHECK(math::Distance(controller.GetPivotWorld(), pivotWorld) < 0.001);
    CHECK(controller.TrySetOrthographic(false, &boundsWorld) == false);
    CHECK(TryGetEditorAxisView(controller.GetSample(), unchanged) == false);
}

TEST_CASE("Axis view pans stay in the plane across the viewed world axis", "[editor][navigation][axis-view]")
{
    const math::Aabb3 boundsWorld{{-10, -1, -10}, {10, 5, 10}};
    const float32 deltaX = 37;
    const float32 deltaY = -53;
    const float32 heightLogical = 400;
    const float32 aspect = 1.5F;
    struct Expectation final
    {
        EditorAxisView View;
        math::Vector3d AxisWorld;
    };
    for (const Expectation& expectation : {Expectation{EditorAxisView::Top, {0, 1, 0}},
                                           Expectation{EditorAxisView::Bottom, {0, 1, 0}},
                                           Expectation{EditorAxisView::Front, {0, 0, 1}},
                                           Expectation{EditorAxisView::Back, {0, 0, 1}},
                                           Expectation{EditorAxisView::Right, {1, 0, 0}},
                                           Expectation{EditorAxisView::Left, {1, 0, 0}}})
    {
        INFO(GetEditorAxisViewLabel(expectation.View));
        EditorCameraController controller;
        REQUIRE(controller.TrySetOrbit({1, 2, 3}, {25, 20}, 4) == true);
        REQUIRE(controller.TrySetAxisView(expectation.View, &boundsWorld) == true);
        // Both passes pan the same view; the second first turns it about the viewed axis where the
        // view allows it (Top and Bottom), so the screen axes no longer follow world axes.
        for (const float32 turnPixels : {0.0F, 130.0F})
        {
            INFO(turnPixels);
            if (turnPixels != 0)
            {
                REQUIRE(controller.TryRotate(turnPixels, 0, true) == true);
            }
            EditorAxisView found = EditorAxisView::Top;
            if (TryGetEditorAxisView(controller.GetSample(), found) == false || found != expectation.View)
            {
                continue;
            }
            const camera::CameraSample before = controller.GetSample();
            const math::Vector3d pivotBeforeWorld = controller.GetPivotWorld();
            REQUIRE(controller.TryPan(deltaX, deltaY, heightLogical, aspect) == true);
            const math::Vector3d travelWorld = controller.GetSample().Pose.Position - before.Pose.Position;
            // Exactly no movement along the viewed axis, for the eye and for the orbit pivot.
            CHECK(math::Dot(travelWorld, expectation.AxisWorld) == 0);
            CHECK(math::Dot(controller.GetPivotWorld() - pivotBeforeWorld, expectation.AxisWorld) == 0);
            // The scene still follows the pointer: the eye moves by the drag across the screen.
            const float64 worldUnitsPerPixel = static_cast<float64>(
                math::Max(before.Lens.VerticalSpan, before.Lens.MinimumVisibleWidth / aspect) / heightLogical);
            const math::Vector3 rightWorld = math::Rotate(before.Pose.Orientation, {1, 0, 0});
            const math::Vector3 upWorld = math::Rotate(before.Pose.Orientation, {0, 1, 0});
            const float64 tolerance = 0.000001;
            CHECK(math::Dot(travelWorld,
                            math::Vector3d{static_cast<float64>(rightWorld.X),
                                           static_cast<float64>(rightWorld.Y),
                                           static_cast<float64>(rightWorld.Z)}) ==
                  Catch::Approx(static_cast<float64>(-deltaX) * worldUnitsPerPixel).margin(tolerance));
            CHECK(math::Dot(travelWorld,
                            math::Vector3d{static_cast<float64>(upWorld.X),
                                           static_cast<float64>(upWorld.Y),
                                           static_cast<float64>(upWorld.Z)}) ==
                  Catch::Approx(static_cast<float64>(deltaY) * worldUnitsPerPixel).margin(tolerance));
            CHECK(controller.GetSample().Pose.Orientation == before.Pose.Orientation);
        }
    }
    // The 0.1 degree tilt of Top is what a camera-local pan would leak along Y: an orthographic view
    // just off the axis tolerance still pans along its own screen axes.
    EditorCameraController tilted;
    REQUIRE(tilted.TrySetAxisView(EditorAxisView::Top, &boundsWorld) == true);
    REQUIRE(tilted.TryRotate(0, -20, true) == true);
    EditorAxisView unchanged = EditorAxisView::Back;
    REQUIRE(TryGetEditorAxisView(tilted.GetSample(), unchanged) == false);
    const math::Vector3d tiltedBeforeWorld = tilted.GetSample().Pose.Position;
    REQUIRE(tilted.TryPan(0, deltaY, heightLogical, aspect) == true);
    CHECK(tilted.GetSample().Pose.Position.Y != tiltedBeforeWorld.Y);
}

TEST_CASE("Editor field of view stays in its admitted range and keeps the pose", "[editor][navigation][axis-view]")
{
    EditorCameraController controller;
    const camera::CameraSample before = controller.GetSample();
    REQUIRE(controller.TrySetVerticalFov(math::DegreesToRadians(90.0F)) == true);
    CHECK(controller.GetSample().Lens.VerticalFov == Catch::Approx(math::DegreesToRadians(90.0F)));
    CHECK(math::Distance(controller.GetSample().Pose.Position, before.Pose.Position) == 0);
    for (const float32 degrees : {MINIMUM_EDITOR_VERTICAL_FOV_DEGREES - 1,
                                  MAXIMUM_EDITOR_VERTICAL_FOV_DEGREES + 1,
                                  std::numeric_limits<float32>::quiet_NaN()})
    {
        CHECK(controller.TrySetVerticalFov(math::DegreesToRadians(degrees)) == false);
        CHECK(controller.GetSample().Lens.VerticalFov == Catch::Approx(math::DegreesToRadians(90.0F)));
    }

    // The preview applies it, persists it and the toolbar reflects projection changes.
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    QDoubleSpinBox* fieldOfView = viewport.findChild<QDoubleSpinBox*>(QStringLiteral("viewportFieldOfView"));
    QPushButton* view = viewport.findChild<QPushButton*>(QStringLiteral("viewportView"));
    REQUIRE(fieldOfView != nullptr);
    REQUIRE(view != nullptr);
    CHECK(view->text() == QStringLiteral("Perspective"));
    fieldOfView->setValue(75);
    CHECK(preview.GetVisibleCameraSample().Lens.VerticalFov == Catch::Approx(math::DegreesToRadians(75.0F)));
    CHECK(preview.Navigation().value(QStringLiteral("fov")).toDouble() == Catch::Approx(math::DegreesToRadians(75.0F)));
    preview.SetAxisView(EditorAxisView::Top);
    CHECK(view->text() == QStringLiteral("Top"));
    CHECK(fieldOfView->isEnabled() == false);
    QKeyEvent front(QEvent::KeyPress, Qt::Key_1, Qt::KeypadModifier);
    QApplication::sendEvent(&viewport, &front);
    CHECK(view->text() == QStringLiteral("Front"));
    QKeyEvent toggle(QEvent::KeyPress, Qt::Key_5, Qt::KeypadModifier);
    QApplication::sendEvent(&viewport, &toggle);
    CHECK(view->text() == QStringLiteral("Perspective"));
    CHECK(fieldOfView->isEnabled() == true);
    CHECK(fieldOfView->value() == Catch::Approx(75));
}

TEST_CASE("Viewport size menu letterboxes the frame and persists with navigation", "[editor][viewport][viewport-size]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    QComboBox* menu = viewport.findChild<QComboBox*>(QStringLiteral("viewportSize"));
    REQUIRE(menu != nullptr);
    QWidget* message = viewport.findChild<QWidget*>(QStringLiteral("emptyWorldView"));
    REQUIRE(message != nullptr);
    QApplication::processEvents();
    CHECK(menu->currentText() == QStringLiteral("Fill"));
    CHECK(message->width() == viewport.width());
    const QRect filled = message->geometry();
#if !defined(Q_OS_WASM)
    usize logical = 0;
    REQUIRE(TryParseViewportSizeKey(QStringLiteral("logical"), logical) == true);
    menu->setCurrentIndex(menu->findData(QVariant::fromValue(logical)));
    QApplication::processEvents();
    CHECK(message->geometry() == filled);
    const QJsonObject logicalState = preview.Navigation();
    CHECK(logicalState.value(QStringLiteral("viewportSize")).toString() == QStringLiteral("logical"));
    preview.SetViewportSize(0);
    preview.RestoreNavigation(logicalState);
    CHECK(menu->currentText() == QStringLiteral("Logical"));
#endif

    usize square = 0;
    REQUIRE(TryParseViewportSizeKey(QStringLiteral("1:1"), square) == true);
    menu->setCurrentIndex(menu->findData(QVariant::fromValue(square)));
    QApplication::processEvents();
    CHECK(preview.GetViewportSize() == square);
    CHECK(preview.Navigation().value(QStringLiteral("viewportSize")).toString() == QStringLiteral("1:1"));
    // The square frame takes the full available height and is centred in the former area.
    CHECK(message->width() == message->height());
    CHECK(message->height() == filled.height());
    CHECK(message->geometry().center().x() == Catch::Approx(filled.center().x()).margin(1));

    viewport.resize(400, 900);
    QApplication::processEvents();
    CHECK(message->width() == message->height());
    CHECK(message->width() == viewport.width());

    // Restoring preferences selects the saved preset; an unknown key falls back to Fill.
    QJsonObject state = preview.Navigation();
    state.insert(QStringLiteral("viewportSize"), QStringLiteral("1920x1080"));
    preview.RestoreNavigation(state);
    QApplication::processEvents();
    CHECK(menu->currentText() == QStringLiteral("1080p"));
    CHECK(message->width() * 9 == Catch::Approx(message->height() * 16).margin(16));
    state.insert(QStringLiteral("viewportSize"), QStringLiteral("unknown"));
    preview.RestoreNavigation(state);
    QApplication::processEvents();
    CHECK(preview.GetViewportSize() == 0);
    CHECK(message->width() == viewport.width());
}

TEST_CASE("Fixed viewport sizes request exact drawable pixels from the renderer",
          "[editor][viewport][viewport-size][gpu]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("A native display and GPU presentation path are required");
    }
    QTemporaryDir directory;
    RenderScene scene;
    tests::MakeLitScene(QFileInfo(directory.path()).canonicalFilePath(), scene);
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([&viewport]() { return viewport.PresentedFrames() > 0; }, 120000) == true);
    QWidget* surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("viewportRenderSurface"));
    if (surfaceOrNull == nullptr)
    {
        surfaceOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    }
    REQUIRE(surfaceOrNull != nullptr);
    const QRect filled = surfaceOrNull->geometry();
    CHECK(filled.width() == viewport.width());

    usize fixed = 0;
    REQUIRE(TryParseViewportSizeKey(QStringLiteral("1280x720"), fixed) == true);
    const uint64 presented = viewport.PresentedFrames();
    preview.SetViewportSize(fixed);
    REQUIRE(QTest::qWaitFor([&viewport, presented]() { return viewport.PresentedFrames() > presented; }, 30000) ==
            true);
    CHECK(preview.GetDrawableSize() == QSize(1280, 720));
    CHECK(surfaceOrNull->width() * 9 == Catch::Approx(surfaceOrNull->height() * 16).margin(16));
    CHECK(filled.contains(surfaceOrNull->geometry()) == true);
    // The drawable no longer follows the panel: resizing only rescales the presented image.
    viewport.resize(1000, 700);
    QApplication::processEvents();
    CHECK(preview.GetDrawableSize() == QSize(1280, 720));

    preview.SetViewportSize(0);
    QApplication::processEvents();
    const qreal ratio = surfaceOrNull->devicePixelRatioF();
    CHECK(surfaceOrNull->width() == viewport.width());
    CHECK(preview.GetDrawableSize().width() == qRound(static_cast<float64>(surfaceOrNull->width()) * ratio));
    preview.Stop();
}

TEST_CASE("Continuous camera input does not postpone viewport frames",
          "[.render-native][editor][viewport][navigation-cadence][gpu]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("A native display and GPU presentation path are required");
    }
    QTemporaryDir directory;
    RenderScene scene;
    tests::MakeLitScene(QFileInfo(directory.path()).canonicalFilePath(), scene);
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
#if defined(Q_OS_MACOS) && defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    tests::ActivateViewportForPacing(viewport);
    REQUIRE(QTest::qWaitFor([]() { return QGuiApplication::applicationState() == Qt::ApplicationActive; }) == true);
#endif
    // Observation point: the viewport hands Qt a new image (Qt Quick updatePaintNode on the native
    // path, the readback canvas on the offscreen path), before Qt draws it and before scanout.
    Array<uint64> presentedTicks;
    REQUIRE(presentedTicks.TryEnsureCapacity(PACING_TIMELINE_CAPACITY) == true);
    bool hasDroppedTicks = false;
    QObject::connect(&viewport,
                     &PreviewViewport::ImagePresented,
                     &viewport,
                     [&presentedTicks, &hasDroppedTicks](uint64 ticks) {
                         hasDroppedTicks = presentedTicks.TryAdd(ticks) == false || hasDroppedTicks == true;
                     });
    REQUIRE(preview.SetScene(scene) == true);
    preview.SetStatisticsVisible(true);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([&viewport]() { return viewport.PresentedFrames() > 0; }, 120000) == true);
    const auto sampleWindow = [](tests::ViewportPacingWindow& inoutWindow) {
        QEventLoop loop;
        QTimer::singleShot(PACING_WINDOW_MILLISECONDS, Qt::PreciseTimer, &loop, &QEventLoop::quit);
        inoutWindow.BeginTicks = time::NowTicks();
        loop.exec();
        inoutWindow.EndTicks = time::NowTicks();
    };
    // Let startup presentation settle before the first measured window.
    tests::ViewportPacingWindow warmup;
    sampleWindow(warmup);
    uint32 inputCount = 0;
    QTimer input;
    input.setTimerType(Qt::PreciseTimer);
    QObject::connect(&input, &QTimer::timeout, &viewport, [&preview, &inputCount]() {
        ++inputCount;
        preview.Look(0, inputCount % 2 == 0 ? 1 : -1);
    });
    // Thanks to The Qt Company, "QScreen Class", refreshRate property, and "QTimer Class", accuracy:
    // https://doc.qt.io/qt-6/qscreen.html#refreshRate-prop
    // https://doc.qt.io/qt-6/qtimer.html#accuracy-and-timer-resolution
    // The reported refresh rate is approximate and hosted display pacing and sanitizer overhead
    // change idle and input throughput differently, so the check compares medians of interleaved
    // windows and new-image gaps rather than one input/idle ratio. The frame-pump regression
    // separately checks the timer identity and deadline.
    StaticArray<tests::ViewportPacingWindow, PACING_WINDOW_COUNT> windows;
    StaticArray<PacingWindowHost, PACING_WINDOW_COUNT> hosts;
    bool isExposedThroughout = true;
    for (usize index = 0; index < PACING_WINDOW_COUNT; ++index)
    {
        tests::ViewportPacingWindow& window = windows[index];
        window.Kind = index % 2 == 0 ? tests::ViewportPacingWindowKind::Idle : tests::ViewportPacingWindowKind::Input;
        const uint32 previousInputCount = inputCount;
        const uint64 previousFrames = viewport.PresentedFrames();
        if (window.Kind == tests::ViewportPacingWindowKind::Input)
        {
            input.start(PACING_INPUT_INTERVAL_MILLISECONDS);
        }
        sampleWindow(window);
        input.stop();
        window.InputCount = inputCount - previousInputCount;
        const QWindow* nativeWindowOrNull = viewport.window()->windowHandle();
        hosts[index] =
        {
            .PresentedFrames = viewport.PresentedFrames() - previousFrames,
            .IsExposed = nativeWindowOrNull != nullptr && nativeWindowOrNull->isExposed() == true,
            .IsActive = QGuiApplication::applicationState() == Qt::ApplicationActive,
        };
        isExposedThroughout = isExposedThroughout == true && hosts[index].IsExposed == true;
    }
    const QString statistics = viewport.GetStatisticsText();
    preview.Stop();
    const BorrowedView<const uint64> timeline = presentedTicks.AsView();
    const BorrowedView<const tests::ViewportPacingWindow> sampled(windows.GetData(), windows.GetSize());
    const QString record = DescribePacingRecord(timeline,
                                                sampled,
                                                BorrowedView<const PacingWindowHost>(hosts.GetData(), hosts.GetSize()),
                                                statistics);
    const QString recordPath = qEnvironmentVariable("LUDUS_EDITOR_PACING_RECORD");
    if (recordPath.isEmpty() == false)
    {
        QFile file(recordPath);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(file.write(record.toUtf8()) > 0);
    }
    tests::ViewportPacingVerdict verdict;
    REQUIRE(tests::EvaluateViewportPacing(timeline, sampled, verdict) == true);
    // An occluded window stops presenting on macOS; report that rather than only a pacing failure.
    CAPTURE(record.toStdString(),
            isExposedThroughout,
            verdict.IdleMedianImages,
            verdict.InputMedianImages,
            verdict.IdleMedianLongestGap,
            verdict.InputMedianLongestGap,
            verdict.InputLongestGapLimit);
    CHECK(hasDroppedTicks == false);
    CHECK(verdict.IsInputSustained == true);
    CHECK(verdict.HasProgress == true);
    CHECK(verdict.IsThroughputKept == true);
    CHECK(verdict.IsCadenceKept == true);
}

TEST_CASE("An empty viewport draws a navigable coordinate grid without a renderer", "[editor][navigation][grid]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    QApplication::processEvents();
    QLabel* gridOrNull = viewport.findChild<QLabel*>(QStringLiteral("emptyWorldView"));
    REQUIRE(gridOrNull != nullptr);
    REQUIRE(gridOrNull->isVisible() == true);
    const QImage initial = gridOrNull->grab().toImage();
    REQUIRE(initial.isNull() == false);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_EMPTY_VIEW_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(initial.save(capture) == true);
    }
    // Inspect the drawable center, excluding explanatory text at the edges.
    const auto countLines = [](const QImage& image) {
        usize count = 0;
        for (int32 y = image.height() / 4; y < image.height() * 3 / 4; ++y)
        {
            for (int32 x = image.width() / 4; x < image.width() * 3 / 4; ++x)
            {
                if (image.pixelColor(x, y) != QColor(9, 12, 15))
                {
                    ++count;
                }
            }
        }
        return count;
    };
    CHECK(countLines(initial) > 100);
    preview.Orbit(60, 20);
    CHECK(gridOrNull->grab().toImage() != initial);
    const QImage orbited = gridOrNull->grab().toImage();
    preview.Pan(30, 20, static_cast<float32>(gridOrNull->height()));
    CHECK(gridOrNull->grab().toImage() != orbited);
    const QImage panned = gridOrNull->grab().toImage();
    preview.Zoom(2);
    CHECK(gridOrNull->grab().toImage() != panned);
    viewport.resize(400, 800);
    QApplication::processEvents();
    CHECK(countLines(gridOrNull->grab().toImage()) > 100);
    CHECK(preview.Scene().Identity.isEmpty() == true);
    CHECK(preview.Scene().Objects.isEmpty() == true);
    CHECK(preview.Running() == false);
    CHECK(preview.HasDevice() == false);
    viewport.ClearFrame(QStringLiteral("No visible scene instances."));
    CHECK(gridOrNull->isVisible() == true);
    CHECK(countLines(gridOrNull->grab().toImage()) > 100);
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    viewport.ClearFrame(QStringLiteral("Preparing scene."));
    CHECK(countLines(gridOrNull->grab().toImage()) == 0);
    REQUIRE(preview.SetScene({}) == true);
    viewport.ClearFrame(QStringLiteral("No visible scene instances."));
    CHECK(countLines(gridOrNull->grab().toImage()) > 100);
}

TEST_CASE("Empty orthographic views draw the facing Cartesian plane", "[editor][navigation][grid]")
{
    constexpr usize DIRECTION_COUNT = 3;
    const StaticArray<math::Vector3, DIRECTION_COUNT> eyes{{{0, 0, 5}, {5, 0, 0}, {0, 5, 0}}};
    const StaticArray<math::Vector3, DIRECTION_COUNT> axes{{{0, 1, 0}, {0, 1, 0}, {1, 0, 0}}};
    constexpr StaticArray<float32, DIRECTION_COUNT> ANGLES{0, math::kHalfPiF, -math::kHalfPiF};
    for (usize direction = 0; direction < DIRECTION_COUNT; ++direction)
    {
        RenderPreview preview;
        QJsonObject navigation = preview.Navigation();
        math::Quaternion rotation;
        REQUIRE(math::TryFromAxisAngle(axes[direction], ANGLES[direction], rotation) == math::MathStatus::Success);
        navigation.insert(QStringLiteral("projection"),
                          static_cast<int32>(camera::CameraProjection::OrthographicFinite));
        navigation.insert(QStringLiteral("span"), 10);
        navigation.insert(QStringLiteral("near"), 0.01);
        navigation.insert(QStringLiteral("far"), 100);
        navigation.insert(QStringLiteral("eyeX"), static_cast<float64>(eyes[direction].X));
        navigation.insert(QStringLiteral("eyeY"), static_cast<float64>(eyes[direction].Y));
        navigation.insert(QStringLiteral("eyeZ"), static_cast<float64>(eyes[direction].Z));
        navigation.insert(QStringLiteral("rotationX"), static_cast<float64>(rotation.X));
        navigation.insert(QStringLiteral("rotationY"), static_cast<float64>(rotation.Y));
        navigation.insert(QStringLiteral("rotationZ"), static_cast<float64>(rotation.Z));
        navigation.insert(QStringLiteral("rotationW"), static_cast<float64>(rotation.W));
        preview.RestoreNavigation(navigation);
        rr::ViewDescription view;
        QString error;
        REQUIRE(preview.DescribeView(400, 400, view, error) == true);
        REQUIRE(view.OrthographicCamera == true);
        PreviewViewport viewport(&preview);
        viewport.resize(600, 600);
        viewport.show();
        QApplication::processEvents();
        QLabel* gridOrNull = viewport.findChild<QLabel*>(QStringLiteral("emptyWorldView"));
        REQUIRE(gridOrNull != nullptr);
        const QImage image = gridOrNull->grab().toImage();
        const QString capture = qEnvironmentVariable("LUDUS_EDITOR_EMPTY_VIEW_CAPTURE");
        if (capture.isEmpty() == false)
        {
            REQUIRE(image.save(capture + QString::number(direction) + QStringLiteral(".png")) == true);
        }
        // Each facing plane must have both horizontal and vertical lines away from its axes.
        usize horizontalChanges = 0;
        usize verticalChanges = 0;
        for (int32 i = 1; i < image.width() - 1; ++i)
        {
            horizontalChanges += image.pixel(i, image.height() / 3) != image.pixel(i - 1, image.height() / 3) ? 1 : 0;
        }
        for (int32 i = image.height() / 4; i < image.height() * 3 / 4; ++i)
        {
            verticalChanges += image.pixel(image.width() / 3, i) != image.pixel(image.width() / 3, i - 1) ? 1 : 0;
        }
        CHECK(horizontalChanges > 10);
        CHECK(verticalChanges > 10);
        CHECK(preview.HasDevice() == false);
    }
}

TEST_CASE("Selection preserves authored camera focus and framing preserves keyboard flight speed",
          "[editor][viewport][navigation][grid]")
{
    RenderScene scene = MakeNavigationScene();
    PreviewObject terrain = scene.Objects[0];
    terrain.Id = QStringLiteral("terrain");
    terrain.Transform.Translation = {0, 0, -1000};
    terrain.Transform.Columns[0].X = 1000;
    scene.Objects.push_back(terrain);
    RenderPreview preview;
    REQUIRE(preview.SetScene(scene) == true);
    preview.Navigate(0, {25, 20}, 3, false);
    preview.SetFlySpeed(2);
    preview.SetSelection(terrain.Id);
    const float32 focus = preview.GetFocusDistance();
    QString error;
    rr::ViewDescription before;
    REQUIRE(preview.DescribeView(640, 480, before, error) == true);
    preview.SetSelection(scene.Objects[0].Id);
    CHECK(preview.GetFocusDistance() == focus);
    rr::ViewDescription after;
    REQUIRE(preview.DescribeGraphView(640, 480, after, error) == true);
    CHECK(after.WorldGrid.FocusDistance == before.WorldGrid.FocusDistance);

    REQUIRE(preview.FrameSelection() == true);
    const float32 nearDistance = preview.GetFocusDistance();
    const auto checkFlight = [&preview]() {
        const math::Vector3d startWorld = preview.GetVisibleCameraSample().Pose.Position;
        preview.Fly({1, 0, 0}, 0.05F, preview.GetFlyMetresPerSecond());
        CHECK(math::Distance(preview.GetVisibleCameraSample().Pose.Position, startWorld) == Catch::Approx(0.3));
    };
    checkFlight();
    REQUIRE(preview.FrameEntity(terrain.Id) == true);
    REQUIRE(preview.GetFocusDistance() > nearDistance * 100);
    checkFlight();
}

TEST_CASE("Perspective grid follows the eye independently of orbit depth", "[editor][viewport][grid]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    QJsonObject state = preview.Navigation();
    state.insert(QStringLiteral("eyeY"), 2);
    state.insert(QStringLiteral("distance"), 1);
    preview.RestoreNavigation(state);
    rr::ViewDescription view;
    QString error;
    REQUIRE(preview.DescribeView(640, 480, view, error) == true);
    const float32 gridDepth = view.WorldGrid.FocusDistance;
    state.insert(QStringLiteral("distance"), 1000);
    preview.RestoreNavigation(state);
    REQUIRE(preview.GetFocusDistance() == 1000);
    REQUIRE(preview.DescribeConventionalView(640, 480, view, error) == true);
    CHECK(view.WorldGrid.FocusDistance == gridDepth);
    state.insert(QStringLiteral("eyeY"), 200);
    preview.RestoreNavigation(state);
    REQUIRE(preview.DescribeView(640, 480, view, error) == true);
    CHECK(view.WorldGrid.FocusDistance == Catch::Approx(gridDepth * 100));
}

TEST_CASE("Loaded editor cameras enable the world grid without adding scene objects", "[editor][viewport][grid]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    rr::ViewDescription view;
    QString error;
    REQUIRE(preview.DescribeView(400, 300, view, error) == true);
    CHECK(view.WorldGrid.IsVisible == true);
    CHECK(view.WorldGrid.Width == 400);
    CHECK(view.WorldGrid.Height == 300);
    const float32 gridDistance = view.WorldGrid.FocusDistance;
    CHECK(gridDistance > 0);
    REQUIRE(preview.DescribeConventionalView(640, 480, view, error) == true);
    CHECK(view.WorldGrid.IsVisible == true);
    CHECK(view.WorldGrid.FocusDistance == gridDistance);
    CHECK(view.WorldGrid.Width == 640);
    CHECK(view.WorldGrid.Height == 480);
    CHECK(view.Depth == rr::DepthConvention::Conventional);
    CHECK(preview.Scene().Objects.size() == 1);
    CHECK(preview.Scene().Meshes.size() == 1);
    CHECK(preview.HasDevice() == false);
}

TEST_CASE("Vertical look pitches about camera right after yaw without rolling", "[editor][navigation]")
{
    constexpr usize YAW_COUNT = 4;
    constexpr StaticArray<float32, YAW_COUNT> YAW_DEGREES{0, 45, 90, -135};
    for (const float32 yaw : YAW_DEGREES)
    {
        EditorCameraController controller;
        REQUIRE(controller.TrySetOrbit({}, {yaw, 20}, 3) == true);
        const camera::CameraSample before = controller.GetSample();
        const math::Vector3 rightWorld = math::Rotate(before.Pose.Orientation, {1, 0, 0});
        const math::Vector3 forwardWorld = math::Rotate(before.Pose.Orientation, {0, 0, -1});
        REQUIRE(controller.TryRotate(0, 40, false) == true);
        const camera::CameraSample after = controller.GetSample();
        CHECK(after.Pose.Position == before.Pose.Position);
        CHECK(math::Distance(math::Rotate(after.Pose.Orientation, {1, 0, 0}), rightWorld) < 0.00001F);
        CHECK(math::Distance(math::Rotate(after.Pose.Orientation, {0, 0, -1}), forwardWorld) > 0.1F);
        CHECK(controller.GetPitchDegrees() == Catch::Approx(30).margin(0.0001));
        const math::Vector3 upWorld = math::Rotate(after.Pose.Orientation, {0, 1, 0});
        CHECK(math::Dot(rightWorld, math::Vector3{0, 1, 0}) == Catch::Approx(0).margin(0.00001));
        CHECK(upWorld.Y > 0);
    }
}

TEST_CASE("Viewport sensitivity scales look and orbit and persists without moving the camera", "[editor][navigation]")
{
    for (const bool isOrbit : {false, true})
    {
        RenderPreview first;
        RenderPreview second;
        REQUIRE(first.SetScene(MakeNavigationScene()) == true);
        REQUIRE(second.SetScene(MakeNavigationScene()) == true);
        const QJsonObject before = first.Navigation();
        first.SetLookSensitivity(0.5F);
        CHECK(first.Navigation().value(QStringLiteral("eyeX")) == before.value(QStringLiteral("eyeX")));
        CHECK(first.Navigation().value(QStringLiteral("rotationX")) == before.value(QStringLiteral("rotationX")));
        if (isOrbit == true)
        {
            first.Orbit(40, 20);
            second.Orbit(20, 10);
        }
        else
        {
            first.Look(40, 20);
            second.Look(20, 10);
        }
        QJsonObject scaled = first.Navigation();
        scaled.remove(QStringLiteral("lookSensitivity"));
        QJsonObject normal = second.Navigation();
        normal.remove(QStringLiteral("lookSensitivity"));
        CHECK(scaled == normal);
        RenderPreview restored;
        restored.RestoreNavigation(first.Navigation());
        CHECK(restored.GetLookSensitivity() == 0.5F);
        restored.SetLookSensitivity(0);
        restored.SetLookSensitivity(RenderPreview::MAXIMUM_LOOK_SENSITIVITY + 1);
        CHECK(restored.GetLookSensitivity() == 0.5F);
        PreviewViewport viewport(&restored, nullptr, false);
        QDoubleSpinBox* sensitivityOrNull =
            viewport.findChild<QDoubleSpinBox*>(QStringLiteral("viewportLookSensitivity"));
        REQUIRE(sensitivityOrNull != nullptr);
        CHECK(sensitivityOrNull->value() == 0.5);
        sensitivityOrNull->setValue(2);
        CHECK(restored.GetLookSensitivity() == 2);
        restored.SetLookSensitivity(1);
        CHECK(sensitivityOrNull->value() == 1);
    }
}

TEST_CASE("Wheel while flying scales the fly speed geometrically, shows it and persists it",
          "[editor][navigation][fly-speed]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    PreviewViewport viewport(&preview, nullptr, false);
    viewport.EnableWorldContextMenu();
    preview.Navigate(0, {25, 20}, 3, false);
    const auto sendWheel = [&viewport](int32 angleY, int32 pixelY, Qt::MouseButtons buttons) {
        QWheelEvent wheel(QPointF(100, 100),
                          QPointF(100, 100),
                          pixelY == 0 ? QPoint{} : QPoint(0, pixelY),
                          QPoint(0, angleY),
                          buttons,
                          Qt::NoModifier,
                          Qt::ScrollUpdate,
                          false);
        QApplication::sendEvent(&viewport, &wheel);
    };
    constexpr int32 WHEEL_NOTCH = 120;
    constexpr int32 TRACKPAD_NOTCH_PIXELS = 80;
    const float32 notchFactor = RenderPreview::FLY_SPEED_NOTCH_FACTOR;
    CHECK(preview.GetFlySpeed() == 1);

    // Without the right button the wheel dollies and leaves the speed alone.
    const float32 distanceBefore = preview.GetFocusDistance();
    sendWheel(WHEEL_NOTCH, 0, Qt::NoButton);
    CHECK(preview.GetFocusDistance() != distanceBefore);
    CHECK(preview.GetFlySpeed() == 1);
    CHECK(viewport.GetShaderStatusText().isEmpty() == true);

    // While flying it scales the speed without dollying and shows the multiplier.
    const float32 flyingDistance = preview.GetFocusDistance();
    const QJsonObject beforeWheel = preview.Navigation();
    QTest::mousePress(&viewport, Qt::RightButton);
    sendWheel(WHEEL_NOTCH, 0, Qt::RightButton);
    CHECK(preview.GetFocusDistance() == flyingDistance);
    CHECK(preview.GetFlySpeed() == Catch::Approx(notchFactor));
    CHECK(viewport.GetShaderStatusText() == QStringLiteral("Fly speed 1.25×"));
    QJsonObject afterWheel = preview.Navigation();
    CHECK(afterWheel.take(QStringLiteral("flySpeed")).toDouble() == Catch::Approx(notchFactor));
    QJsonObject beforeWithoutSpeed = beforeWheel;
    beforeWithoutSpeed.remove(QStringLiteral("flySpeed"));
    CHECK(afterWheel == beforeWithoutSpeed);
    sendWheel(2 * WHEEL_NOTCH, 0, Qt::RightButton);
    CHECK(preview.GetFlySpeed() == Catch::Approx(notchFactor * notchFactor * notchFactor));
    CHECK(viewport.GetShaderStatusText() == QStringLiteral("Fly speed 1.95×"));
    // Three notches back undo three notches forward; a trackpad notch is 80 logical pixels.
    sendWheel(-3 * WHEEL_NOTCH, 0, Qt::RightButton);
    CHECK(preview.GetFlySpeed() == Catch::Approx(1));
    sendWheel(0, TRACKPAD_NOTCH_PIXELS, Qt::RightButton);
    CHECK(preview.GetFlySpeed() == Catch::Approx(notchFactor));
    sendWheel(0, -TRACKPAD_NOTCH_PIXELS / 2, Qt::RightButton);
    sendWheel(0, -TRACKPAD_NOTCH_PIXELS / 2, Qt::RightButton);
    CHECK(preview.GetFlySpeed() == Catch::Approx(1));
    QTest::mouseRelease(&viewport, Qt::RightButton);
    CHECK(viewport.GetShaderStatusText().isEmpty() == true);

    // The readout outlives a wheel change only for its timeout.
    QTest::mousePress(&viewport, Qt::RightButton);
    sendWheel(WHEEL_NOTCH, 0, Qt::RightButton);
    REQUIRE(viewport.GetShaderStatusText().isEmpty() == false);
    REQUIRE(QTest::qWaitFor([&viewport]() { return viewport.GetShaderStatusText().isEmpty() == true; },
                            2 * PreviewViewport::FLY_SPEED_STATUS_MILLISECONDS) == true);
    QTest::mouseRelease(&viewport, Qt::RightButton);

    // Scaling stops at the admitted range and ignores empty or nonfinite input.
    constexpr float32 FAR_BEYOND_RANGE_NOTCHES = 1000;
    CHECK(preview.ScaleFlySpeed(FAR_BEYOND_RANGE_NOTCHES) == true);
    CHECK(preview.GetFlySpeed() == RenderPreview::MAXIMUM_FLY_SPEED);
    CHECK(preview.ScaleFlySpeed(1) == false);
    CHECK(preview.ScaleFlySpeed(-FAR_BEYOND_RANGE_NOTCHES) == true);
    CHECK(preview.GetFlySpeed() == RenderPreview::MINIMUM_FLY_SPEED);
    CHECK(preview.ScaleFlySpeed(-1) == false);
    CHECK(preview.ScaleFlySpeed(0) == false);
    CHECK(preview.ScaleFlySpeed(std::numeric_limits<float32>::quiet_NaN()) == false);
    CHECK(preview.GetFlySpeed() == RenderPreview::MINIMUM_FLY_SPEED);

    // The multiplier restores with navigation, rejects invalid values and follows the View menu control.
    preview.SetFlySpeed(2);
    RenderPreview restored;
    restored.RestoreNavigation(preview.Navigation());
    CHECK(restored.GetFlySpeed() == 2);
    restored.SetFlySpeed(0);
    restored.SetFlySpeed(RenderPreview::MAXIMUM_FLY_SPEED * 2);
    restored.SetFlySpeed(std::numeric_limits<float32>::infinity());
    CHECK(restored.GetFlySpeed() == 2);
    PreviewViewport restoredViewport(&restored, nullptr, false);
    QDoubleSpinBox* flySpeedOrNull = restoredViewport.findChild<QDoubleSpinBox*>(QStringLiteral("viewportFlySpeed"));
    REQUIRE(flySpeedOrNull != nullptr);
    CHECK(flySpeedOrNull->value() == 2);
    flySpeedOrNull->setValue(0.5);
    CHECK(restored.GetFlySpeed() == 0.5F);
    REQUIRE(restored.ScaleFlySpeed(1) == true);
    // The control shows two decimals, so it rounds the exact 0.625 to within half a hundredth.
    CHECK(flySpeedOrNull->value() == Catch::Approx(0.5 * static_cast<float64>(notchFactor)).margin(0.005));
    RenderPreview legacy;
    QJsonObject legacyState = preview.Navigation();
    legacyState.remove(QStringLiteral("flySpeed"));
    legacy.RestoreNavigation(legacyState);
    CHECK(legacy.GetFlySpeed() == 1);

    // Exploring as the player keeps its authored walking speed: the wheel changes nothing.
    RenderPreview walking;
    const RenderScene walkingScene = MakeWalkingScene();
    REQUIRE(walking.SetScene(walkingScene) == true);
    PreviewViewport walkingViewport(&walking, nullptr, false);
    camera::CameraSample spawn = walkingScene.Cameras[0].Sample;
    spawn.Pose = { .Position = {0, 1.61, 0}, .Orientation = {} };
    QString error;
    REQUIRE(walkingViewport.BeginFirstPerson(spawn, 3, error) == true);
    const math::Vector3d walkingEyeWorld = walking.GetVisibleCameraSample().Pose.Position;
    QWheelEvent walkingWheel(QPointF(100, 100),
                             QPointF(100, 100),
                             QPoint{},
                             QPoint(0, WHEEL_NOTCH),
                             Qt::RightButton,
                             Qt::NoModifier,
                             Qt::ScrollUpdate,
                             false);
    QApplication::sendEvent(&walkingViewport, &walkingWheel);
    CHECK(walking.GetFlySpeed() == 1);
    CHECK(walking.GetVisibleCameraSample().Pose.Position == walkingEyeWorld);
    CHECK(walkingViewport.GetShaderStatusText().isEmpty() == true);
    walkingViewport.EndFirstPerson();
}

// Thanks to The Qt Company, "QCursor Class", setPos documentation:
// https://doc.qt.io/qt-6/qcursor.html#setPos
// Keep this fixture hidden: injected events must not mix with native cursor warps,
// whose OS button state can differ. This checks Qt input mapping, not physical Cocoa input.
TEST_CASE("Right drag vertical input preserves the rendered horizontal camera axis", "[editor][navigation]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeNavigationScene()) == true);
    PreviewViewport viewport(&preview, nullptr, false);
    viewport.EnableWorldContextMenu();
    QSignalSpy contextMenu(&viewport, &PreviewViewport::WorldContextMenuRequested);
    viewport.resize(800, 600);
    rr::ViewDescription before;
    rr::ViewDescription after;
    QString error;
    REQUIRE(preview.DescribeView(800, 600, before, error) == true);
    const QJsonObject initial = preview.Navigation();
    const math::Quaternion orientation{static_cast<float32>(initial.value(QStringLiteral("rotationX")).toDouble()),
                                       static_cast<float32>(initial.value(QStringLiteral("rotationY")).toDouble()),
                                       static_cast<float32>(initial.value(QStringLiteral("rotationZ")).toDouble()),
                                       static_cast<float32>(initial.value(QStringLiteral("rotationW")).toDouble())};
    const math::Vector3 rightWorld = math::Rotate(orientation, {1, 0, 0});
    const QPointF startLocal(200, 200);
    const QPointF startGlobal = viewport.mapToGlobal(startLocal.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress,
                      startLocal,
                      startGlobal,
                      Qt::RightButton,
                      Qt::RightButton,
                      Qt::NoModifier);
    QApplication::sendEvent(&viewport, &press);
    const QPointF movementLocal(0, 40);
    QMouseEvent move(QEvent::MouseMove,
                     startLocal + movementLocal,
                     startGlobal + movementLocal,
                     Qt::NoButton,
                     Qt::RightButton,
                     Qt::NoModifier);
    QApplication::sendEvent(&viewport, &move);
    QMouseEvent release(QEvent::MouseButtonRelease,
                        startLocal + movementLocal,
                        startGlobal + movementLocal,
                        Qt::RightButton,
                        Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(&viewport, &release);
    CHECK(contextMenu.isEmpty() == true);
    REQUIRE(preview.DescribeView(800, 600, after, error) == true);
    CHECK(after.CameraPosition == before.CameraPosition);
    CHECK(math::Distance(after.CameraForward, before.CameraForward) > 0.1F);
    const math::Vector4 rightClip = after.WorldToClip * math::Vector4{rightWorld.X, rightWorld.Y, rightWorld.Z, 0};
    CHECK(rightClip.X > 0);
    CHECK(rightClip.Y == Catch::Approx(0).margin(0.00001));
    CHECK(rightClip.W == Catch::Approx(0).margin(0.00001));
}

TEST_CASE("Force raster is a saved local viewport preference", "[editor][viewport][selection]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    QAction* buttonOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportForceRasterAction"));
    REQUIRE(buttonOrNull != nullptr);
    // A renderer switch in the Rendering menu, whose state column shows its tick.
    CHECK(buttonOrNull->isCheckable() == true);
    const QMenu* renderingOrNull = viewport.findChild<QMenu*>(QStringLiteral("viewportRenderingMenu"));
    REQUIRE(renderingOrNull != nullptr);
    CHECK(renderingOrNull->actions().contains(buttonOrNull) == true);
    QToolButton* statisticsOrNull = viewport.findChild<QToolButton*>(QStringLiteral("viewportStatistics"));
    REQUIRE(statisticsOrNull != nullptr);
    CHECK(statisticsOrNull->property("visualRole").toString() == QStringLiteral("toggle"));
    CHECK(preview.ShouldForceRaster() == false);
    buttonOrNull->trigger();
    CHECK(preview.ShouldForceRaster() == true);
    CHECK(preview.Navigation().value(QStringLiteral("forceRaster")).toBool() == true);
    RenderPreview restored;
    restored.RestoreNavigation(preview.Navigation());
    CHECK(restored.ShouldForceRaster() == true);
    preview.RestoreNavigation({});
    CHECK(preview.ShouldForceRaster() == false);
    CHECK(buttonOrNull->isChecked() == false);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("Rendering switches select direct, serial and merged graph recording", "[editor][viewport][ordered-graph]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    QAction* orderedOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportOrderedGraphAction"));
    QAction* mergeOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportMergePassesAction"));
    REQUIRE(orderedOrNull != nullptr);
    REQUIRE(mergeOrNull != nullptr);
    const QMenu* renderingOrNull = viewport.findChild<QMenu*>(QStringLiteral("viewportRenderingMenu"));
    REQUIRE(renderingOrNull != nullptr);
    CHECK(renderingOrNull->actions().contains(orderedOrNull) == true);
    CHECK(renderingOrNull->actions().contains(mergeOrNull) == true);
    QVector<rr::RenderGraphExecution> changes;
    QObject::connect(&preview, &RenderPreview::GraphExecutionChanged, [&changes](rr::RenderGraphExecution execution) {
        changes.append(execution);
    });
    // Merging needs the ordered graph: it stays unavailable until that is on.
    CHECK(preview.GetGraphExecution() == rr::RenderGraphExecution::Direct);
    CHECK(mergeOrNull->isEnabled() == false);
    orderedOrNull->trigger();
    CHECK(preview.GetGraphExecution() == rr::RenderGraphExecution::OrderedGraph);
    REQUIRE(mergeOrNull->isEnabled() == true);
    mergeOrNull->trigger();
    CHECK(preview.GetGraphExecution() == rr::RenderGraphExecution::MergedOrderedGraph);
    // Turning the ordered graph off records directly and keeps the merge choice for the next comparison.
    orderedOrNull->trigger();
    CHECK(preview.GetGraphExecution() == rr::RenderGraphExecution::Direct);
    CHECK(mergeOrNull->isEnabled() == false);
    CHECK(mergeOrNull->isChecked() == true);
    orderedOrNull->trigger();
    CHECK(preview.GetGraphExecution() == rr::RenderGraphExecution::MergedOrderedGraph);
    const QVector<rr::RenderGraphExecution> expected{rr::RenderGraphExecution::OrderedGraph,
                                                     rr::RenderGraphExecution::MergedOrderedGraph,
                                                     rr::RenderGraphExecution::Direct,
                                                     rr::RenderGraphExecution::MergedOrderedGraph};
    CHECK(changes == expected);
}
#endif

TEST_CASE("A slow viewport offers Force raster and changes nothing when declined", "[editor][viewport][selection]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    QAction* forceRasterOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportForceRasterAction"));
    REQUIRE(forceRasterOrNull != nullptr);
    constexpr float64 FRAME_MILLISECONDS = 2894.8;

    QPointer<QMessageBox> declined = SuggestRasterFallback(viewport, preview, FRAME_MILLISECONDS);
    REQUIRE(declined.isNull() == false);
    CHECK(declined->objectName() == QStringLiteral("viewportSlowFrameSuggestion"));
    CHECK(declined->text().contains(QStringLiteral("2.9 s per frame")) == true);
    CHECK(declined->text().contains(QStringLiteral("last 3 frames")) == true);
    QPushButton* switchOrNull = declined->findChild<QPushButton*>(QStringLiteral("viewportSlowFrameSwitch"));
    QPushButton* keepOrNull = declined->findChild<QPushButton*>(QStringLiteral("viewportSlowFrameKeep"));
    REQUIRE(switchOrNull != nullptr);
    REQUIRE(keepOrNull != nullptr);
    CHECK(declined->defaultButton() == switchOrNull);
    CHECK(declined->escapeButton() == keepOrNull);
    keepOrNull->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(declined.isNull() == true);
    CHECK(preview.ShouldForceRaster() == false);
    CHECK(forceRasterOrNull->isChecked() == false);

    QPointer<QMessageBox> accepted = SuggestRasterFallback(viewport, preview, FRAME_MILLISECONDS);
    REQUIRE(accepted.isNull() == false);
    QPushButton* acceptOrNull = accepted->findChild<QPushButton*>(QStringLiteral("viewportSlowFrameSwitch"));
    REQUIRE(acceptOrNull != nullptr);
    acceptOrNull->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(accepted.isNull() == true);
    // The same saved preference and toolbar state as pressing Force raster.
    CHECK(preview.ShouldForceRaster() == true);
    CHECK(forceRasterOrNull->isChecked() == true);
    CHECK(preview.Navigation().value(QStringLiteral("forceRaster")).toBool() == true);
}

TEST_CASE("Look-at poses aim and roll the editor camera, clamp its lens and reject degenerate views",
          "[editor][navigation][start-view]")
{
    EditorCameraController controller;
    REQUIRE(controller.TrySetLookAt({1, 2, 3}, {1, 2, -1}, {1, 0, 0}, math::DegreesToRadians(50.0F)) == true);
    const camera::CameraSample& sample = controller.GetSample();
    CHECK(math::Distance(sample.Pose.Position, math::Vector3d{1, 2, 3}) == Catch::Approx(0).margin(0.000001));
    CHECK(math::Rotate(sample.Pose.Orientation, {0, 0, -1}).Z == Catch::Approx(-1).margin(0.00001));
    CHECK(math::Rotate(sample.Pose.Orientation, {0, 1, 0}).X == Catch::Approx(1).margin(0.00001));
    CHECK(controller.GetDistance() == Catch::Approx(4));
    CHECK(math::Distance(controller.GetPivotWorld(), math::Vector3d{1, 2, -1}) == Catch::Approx(0).margin(0.00001));
    CHECK(sample.Lens.Projection == camera::CameraProjection::PerspectiveInfinite);
    CHECK(sample.Lens.VerticalFov == Catch::Approx(math::DegreesToRadians(50.0F)));

    // Looking back along +Z is the opposite of the default view; up must still come out upright.
    REQUIRE(controller.TrySetOrthographic(true, nullptr) == true);
    REQUIRE(controller.TrySetLookAt({0, 0, 0}, {0, 0, 5}, {0, 2, 0}, math::DegreesToRadians(170.0F)) == true);
    CHECK(math::Rotate(controller.GetSample().Pose.Orientation, {0, 0, -1}).Z == Catch::Approx(1).margin(0.00001));
    CHECK(math::Rotate(controller.GetSample().Pose.Orientation, {0, 1, 0}).Y == Catch::Approx(1).margin(0.00001));
    CHECK(controller.IsOrthographic() == false);
    CHECK(controller.GetSample().Lens.VerticalFov ==
          Catch::Approx(math::DegreesToRadians(MAXIMUM_EDITOR_VERTICAL_FOV_DEGREES)));

    const camera::CameraSample before = controller.GetSample();
    CHECK(controller.TrySetLookAt({0, 0, 0}, {0, 0, 0}, {0, 1, 0}, 1) == false);
    CHECK(controller.TrySetLookAt({0, 0, 0}, {0, 3, 0}, {0, 1, 0}, 1) == false);
    CHECK(controller.TrySetLookAt({0, 0, 0}, {0, 0, 1}, {0, 1, 0}, std::numeric_limits<float32>::quiet_NaN()) == false);
    CHECK(math::Distance(controller.GetSample().Pose.Position, before.Pose.Position) == 0);
    CHECK(controller.GetSample().Lens.VerticalFov == before.Lens.VerticalFov);
    CHECK(controller.GetDistance() == Catch::Approx(5));
}

TEST_CASE("Imported scenes open at their start view and the View menu and Shift+Home return there",
          "[editor][navigation][start-view]")
{
    const math::Vector3d eyeWorld{4, 3, 2};
    RenderScene scene = MakeNavigationScene();
    scene.HasStartView = true;
    scene.StartView =
    {
        .EyeWorld = eyeWorld,
        .TargetWorld = {0, 1, 0},
        .UpWorld = {0, 1, 0},
        .VerticalFov = math::DegreesToRadians(40.0F),
    };
    RenderPreview preview;
    preview.RestoreNavigation({});
    REQUIRE(preview.SetScene(scene) == true);
    CHECK(math::Distance(preview.GetVisibleCameraSample().Pose.Position, eyeWorld) == Catch::Approx(0).margin(0.00001));
    CHECK(preview.GetVisibleCameraSample().Lens.VerticalFov == Catch::Approx(math::DegreesToRadians(40.0F)));
    CHECK(preview.GetFocusDistance() == Catch::Approx(math::Length(math::Vector3d{4, 2, 2})));

    PreviewViewport viewport(&preview);
    viewport.resize(800, 600);
    viewport.show();
    viewport.activateWindow();
    viewport.setFocus();
    QApplication::processEvents();
    preview.Fly({1, 0, 0}, 1, 50);
    REQUIRE(math::Distance(preview.GetVisibleCameraSample().Pose.Position, eyeWorld) > 1);
    QTest::keyClick(&viewport, Qt::Key_Home, Qt::ShiftModifier);
    CHECK(math::Distance(preview.GetVisibleCameraSample().Pose.Position, eyeWorld) == Catch::Approx(0).margin(0.00001));
    QAction* goToStartView = viewport.findChild<QAction*>(QStringLiteral("viewportViewStart"));
    REQUIRE(goToStartView != nullptr);
    QMenu* viewMenu = qobject_cast<QMenu*>(goToStartView->parent());
    REQUIRE(viewMenu != nullptr);
    Q_EMIT viewMenu->aboutToShow();
    CHECK(goToStartView->isEnabled() == true);
    preview.Fly({0, 0, 1}, 1, 10);
    goToStartView->trigger();
    CHECK(math::Distance(preview.GetVisibleCameraSample().Pose.Position, eyeWorld) == Catch::Approx(0).margin(0.00001));
    // Storing a start view needs an owner (the World); the viewport alone keeps the action hidden.
    QAction* saveStartView = viewport.findChild<QAction*>(QStringLiteral("viewportSaveStartView"));
    REQUIRE(saveStartView != nullptr);
    CHECK(saveStartView == &viewport.GetStartViewSaveAction());
    CHECK(saveStartView->isVisible() == false);

    // The description of the current view round-trips through the level camera.
    PreviewStartView described;
    REQUIRE(preview.TryDescribeStartView(described) == true);
    PreviewStartView parsed;
    REQUIRE(TryParseStartView(MakeStartViewJson(described), parsed) == true);
    CHECK(math::Distance(parsed.EyeWorld, eyeWorld) == Catch::Approx(0).margin(0.00001));
    CHECK(math::Distance(parsed.TargetWorld, math::Vector3d{0, 1, 0}) == Catch::Approx(0).margin(0.0001));
    CHECK(math::Dot(parsed.UpWorld, math::Vector3{0, 1, 0}) > 0.9F);
    CHECK(parsed.VerticalFov == Catch::Approx(math::DegreesToRadians(40.0F)));
    QJsonObject degenerate = MakeStartViewJson(described);
    degenerate.insert(QStringLiteral("fov"), math::kPi);
    CHECK(TryParseStartView(degenerate, parsed) == false);
    CHECK(parsed.VerticalFov == Catch::Approx(math::DegreesToRadians(40.0F)));
    preview.SetOrthographic(true);
    PreviewStartView orthographic = described;
    CHECK(preview.TryDescribeStartView(orthographic) == false);
    CHECK(math::Distance(orthographic.EyeWorld, described.EyeWorld) == 0);

    // Saved navigation wins over the start view when the scene loads again.
    preview.SetOrthographic(false);
    preview.Fly({1, 0, 0}, 1, 10);
    const QJsonObject saved = preview.Navigation();
    RenderPreview restored;
    restored.RestoreNavigation(saved);
    REQUIRE(restored.SetScene(scene) == true);
    CHECK(restored.Navigation().value(QStringLiteral("eyeX")).toDouble() ==
          Catch::Approx(saved.value(QStringLiteral("eyeX")).toDouble()));
    // A changed start view arrives with the same scene identity, without a reload.
    RenderScene moved = scene;
    moved.StartView.EyeWorld = {-4, 3, 2};
    REQUIRE(restored.SetScene(moved) == true);
    REQUIRE(restored.GoToStartView() == true);
    CHECK(math::Distance(restored.GetVisibleCameraSample().Pose.Position, math::Vector3d{-4, 3, 2}) ==
          Catch::Approx(0).margin(0.00001));

    // Scenes without a start view keep framing their bounds and refuse to go to one.
    RenderPreview plain;
    REQUIRE(plain.SetScene(MakeNavigationScene()) == true);
    const QJsonObject framed = plain.Navigation();
    CHECK(plain.HasStartView() == false);
    CHECK(plain.GoToStartView() == false);
    CHECK(plain.Navigation() == framed);
}
