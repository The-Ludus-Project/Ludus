#include "internal/camera_composition_evidence.h"
#include "internal/camera_composition_preview.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/comfort_trial.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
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

constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 20000;
constexpr float64 IMAGE_TOLERANCE = 1.0e-4;
constexpr float64 SAFE_LOW = 0.1;
constexpr float64 SAFE_HIGH = 0.9;
constexpr QSize WIDE_SIZE{960, 400};
constexpr QSize TALL_SIZE{420, 760};

/// Pure hues, so a rendered pixel names its object.
constexpr math::Vector4 HERO_TINT{1, 0, 0, 1};
constexpr math::Vector4 RIVAL_TINT{0, 1, 0, 1};
constexpr math::Vector4 WALL_TINT{0, 0, 1, 1};

/// Latitude/longitude sphere of unit radius.
PreviewMesh MakeSphere()
{
    constexpr uint32 RING_COUNT = 16;
    constexpr uint32 SEGMENT_COUNT = 32;
    PreviewMesh mesh;
    for (uint32 ring = 0; ring <= RING_COUNT; ++ring)
    {
        const float32 polar = math::kPiF * static_cast<float32>(ring) / static_cast<float32>(RING_COUNT);
        for (uint32 segment = 0; segment <= SEGMENT_COUNT; ++segment)
        {
            const float32 azimuth =
                2 * math::kPiF * static_cast<float32>(segment) / static_cast<float32>(SEGMENT_COUNT);
            mesh.Positions.append(
                {std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth)});
        }
    }
    for (uint32 ring = 0; ring < RING_COUNT; ++ring)
    {
        for (uint32 segment = 0; segment < SEGMENT_COUNT; ++segment)
        {
            const uint32 first = ring * (SEGMENT_COUNT + 1) + segment;
            const uint32 below = first + SEGMENT_COUNT + 1;
            mesh.Indices.append(first);
            mesh.Indices.append(first + 1);
            mesh.Indices.append(below);
            mesh.Indices.append(first + 1);
            mesh.Indices.append(below + 1);
            mesh.Indices.append(below);
        }
    }
    return mesh;
}

PreviewObject MakeObject(const QString& id, int32 mesh, math::Vector3 centerWorld, float32 scale, math::Vector4 tint)
{
    PreviewObject object;
    object.Id = id;
    object.Name = id;
    object.Mesh = mesh;
    object.Tint = tint;
    object.Transform.Columns[0] = {scale, 0, 0};
    object.Transform.Columns[1] = {0, scale, 0};
    object.Transform.Columns[2] = {0, 0, scale};
    object.Transform.Translation = centerWorld;
    return object;
}

/// Two spheres at different depths, seen from +Z. The wall hides the right one from the start view only.
RenderScene MakeScene(bool hasWall)
{
    RenderScene scene;
    scene.Meshes.append(MakeSphere());
    PreviewMesh wall;
    wall.Positions = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
    wall.Indices = {0, 1, 2, 0, 2, 3};
    scene.Meshes.append(wall);
    scene.Objects.append(MakeObject(QStringLiteral("Hero"), 0, {-1.1F, 0, 0.6F}, 0.4F, HERO_TINT));
    scene.Objects.append(MakeObject(QStringLiteral("Rival"), 0, {1.1F, 0, -0.6F}, 0.4F, RIVAL_TINT));
    if (hasWall == true)
    {
        scene.Objects.append(MakeObject(QStringLiteral("Wall"), 1, {0.75F, 0, 2}, 0.6F, WALL_TINT));
    }
    scene.Identity = hasWall == true ? QByteArrayLiteral("composition-wall") : QByteArrayLiteral("composition");
    scene.HasStartView = true;
    scene.StartView.EyeWorld = {0, 0, 7};
    scene.StartView.TargetWorld = {0, 0, 0};
    scene.StartView.VerticalFov = 0.9F;
    return scene;
}

/// One viewport with its composition window open.
struct Fixture final
{
    explicit Fixture(bool hasWall)
    {
        RenderPreview& preview = GetPreview();
        REQUIRE(preview.SetScene(MakeScene(hasWall)) == true);
        REQUIRE(preview.GoToStartView() == true);
        Viewport.resize(WIDE_SIZE);
        Viewport.show();
        preview.Resize(WIDE_SIZE.width(), WIDE_SIZE.height());
        QAction* openOrNull = Viewport.findChild<QAction*>(QStringLiteral("viewportCameraComposition"));
        REQUIRE(openOrNull != nullptr);
        Free = preview.GetVisibleCameraSample();
        openOrNull->trigger();
        DialogOrNull = Viewport.findChild<QDialog*>(QStringLiteral("cameraCompositionPreview"));
        REQUIRE(DialogOrNull != nullptr);
    }

    [[nodiscard]] RenderPreview& GetPreview()
    {
        return Source;
    }

    template <typename Widget>
    [[nodiscard]] Widget& Get(const char* name)
    {
        Widget* widgetOrNull = DialogOrNull->findChild<Widget*>(QString::fromLatin1(name));
        REQUIRE(widgetOrNull != nullptr);
        return *widgetOrNull;
    }

    void Set(const char* name, float64 value)
    {
        Get<QDoubleSpinBox>(name).setValue(value);
    }

    void Choose(const char* name, const QString& text)
    {
        QComboBox& field = Get<QComboBox>(name);
        const int32 index = field.findText(text);
        REQUIRE(index >= 0);
        field.setCurrentIndex(index);
    }

    void Click(const char* name)
    {
        QTest::mouseClick(&Get<QPushButton>(name), Qt::LeftButton);
    }

    [[nodiscard]] QString GetText(const char* name)
    {
        return Get<QLabel>(name).text();
    }

    /// Resize the drawable, as a presenting viewport does, and let the window follow it.
    void Resize(QSize size)
    {
        Viewport.resize(size);
        GetPreview().Resize(size.width(), size.height());
        QTest::qWait(400);
    }

    RenderPreview Source;
    PreviewViewport Viewport{&Source};
    camera::CameraSample Free;
    QDialog* DialogOrNull = nullptr;
};

struct ImageBounds final
{
    float64 Left = 1;
    float64 Right = 0;
    float64 Top = 1;
    float64 Bottom = 0;
};

/// Image bounds of a sphere's drawn vertices from the pose, lens and physical extent alone.
ImageBounds ProjectObject(RenderPreview& inoutPreview, const QString& id)
{
    const camera::CameraSample& sample = inoutPreview.GetVisibleCameraSample();
    const QSize extent = inoutPreview.GetDrawableSize();
    const float64 aspect = static_cast<float64>(extent.width()) / static_cast<float64>(extent.height());
    const math::Quaternion worldToCamera = math::Conjugate(sample.Pose.Orientation);
    ImageBounds bounds;
    bool hasObject = false;
    for (const PreviewObject& object : inoutPreview.Scene().Objects)
    {
        if (object.Id != id)
        {
            continue;
        }
        hasObject = true;
        for (const math::Vector3& positionMesh : inoutPreview.Scene().Meshes[object.Mesh].Positions)
        {
            const math::Vector3 positionWorld =
                math::TransformPoint(inoutPreview.GetObjectPreviewTransform(object), positionMesh);
            const math::Vector3 offset{positionWorld.X - static_cast<float32>(sample.Pose.Position.X),
                                       positionWorld.Y - static_cast<float32>(sample.Pose.Position.Y),
                                       positionWorld.Z - static_cast<float32>(sample.Pose.Position.Z)};
            const math::Vector3 positionCamera = math::Rotate(worldToCamera, offset);
            const float64 depth = -static_cast<float64>(positionCamera.Z);
            REQUIRE(depth > 0);
            const float64 height = 2 * depth * std::tan(static_cast<float64>(sample.Lens.VerticalFov) / 2);
            const float64 x = 0.5 + static_cast<float64>(positionCamera.X) / (height * aspect);
            const float64 y = 0.5 - static_cast<float64>(positionCamera.Y) / height;
            bounds.Left = std::fmin(bounds.Left, x);
            bounds.Right = std::fmax(bounds.Right, x);
            bounds.Top = std::fmin(bounds.Top, y);
            bounds.Bottom = std::fmax(bounds.Bottom, y);
        }
    }
    REQUIRE(hasObject == true);
    return bounds;
}

float64 GetCenter(const ImageBounds& bounds)
{
    return (bounds.Left + bounds.Right) / 2;
}

void CheckInside(const ImageBounds& bounds)
{
    CHECK(bounds.Left >= SAFE_LOW - IMAGE_TOLERANCE);
    CHECK(bounds.Right <= SAFE_HIGH + IMAGE_TOLERANCE);
    CHECK(bounds.Top >= SAFE_LOW - IMAGE_TOLERANCE);
    CHECK(bounds.Bottom <= SAFE_HIGH + IMAGE_TOLERANCE);
}
} // namespace

TEST_CASE("Composition edits frame the subjects in wide and tall viewports", "[editor][camera-composition]")
{
    Fixture fixture(false);
    RenderPreview& preview = fixture.GetPreview();
    fixture.Choose("cameraCompositionFirst", QStringLiteral("Hero"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    fixture.Set("cameraCompositionX", 0.42);
    fixture.Set("cameraCompositionY", 0.55);
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionMessage").isEmpty() == true);
    for (const QSize size : {WIDE_SIZE, TALL_SIZE})
    {
        fixture.Resize(size);
        INFO(fixture.GetText("cameraCompositionReadout").toStdString());
        CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Fits inside")) == true);
        CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("Second subject “Rival”")) == true);
        CheckInside(ProjectObject(preview, QStringLiteral("Hero")));
        CheckInside(ProjectObject(preview, QStringLiteral("Rival")));
        CHECK(preview.GetVisibleCameraSample().Pose.Orientation == fixture.Free.Pose.Orientation);
    }

    // One subject at the center and at a third keeps its size and only moves.
    fixture.Resize(WIDE_SIZE);
    fixture.Choose("cameraCompositionSecond", QStringLiteral("None"));
    fixture.Set("cameraCompositionX", 0.5);
    fixture.Set("cameraCompositionY", 0.5);
    fixture.Click("cameraCompositionApply");
    const ImageBounds centered = ProjectObject(preview, QStringLiteral("Hero"));
    CHECK(GetCenter(centered) == Catch::Approx(0.5).margin(0.005));
    fixture.Set("cameraCompositionX", 0.333);
    fixture.Set("cameraCompositionY", 0.333);
    fixture.Click("cameraCompositionApply");
    const ImageBounds third = ProjectObject(preview, QStringLiteral("Hero"));
    CHECK(GetCenter(third) == Catch::Approx(0.333).margin(0.005));
    CHECK((third.Top + third.Bottom) / 2 == Catch::Approx(0.333).margin(0.005));
    CHECK(third.Bottom - third.Top == Catch::Approx(centered.Bottom - centered.Top).epsilon(0.02));
    CHECK(preview.GetVisibleCameraSample().Pose.Orientation == fixture.Free.Pose.Orientation);

    // Closing returns the free camera.
    fixture.DialogOrNull->close();
    REQUIRE(QTest::qWaitFor([&]() { return preview.GetVisibleCameraSample() == fixture.Free; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
}

TEST_CASE("A limited composition names the subject, edge, limit and a working change", "[editor][camera-composition]")
{
    Fixture fixture(false);
    RenderPreview& preview = fixture.GetPreview();
    fixture.Choose("cameraCompositionFirst", QStringLiteral("Hero"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    fixture.Resize(TALL_SIZE);
    fixture.Set("cameraCompositionDolly", 0);
    fixture.Set("cameraCompositionX", 0.35);
    fixture.Click("cameraCompositionApply");
    QString readout = fixture.GetText("cameraCompositionReadout");
    INFO(readout.toStdString());
    CHECK(readout.contains(QStringLiteral("limited by the maximum dolly and lens")) == true);
    CHECK(readout.contains(QStringLiteral("“Hero” crosses the left edge")) == true);
    CHECK(ProjectObject(preview, QStringLiteral("Hero")).Left < SAFE_LOW);
    CHECK(camera::ValidateCameraSample(preview.GetVisibleCameraSample()) == camera::CameraStatus::Success);

    // The offered value is enough, and it is a value the field holds.
    const QRegularExpressionMatch offer =
        QRegularExpression(QStringLiteral("Set Maximum dolly to ([0-9.]+)\\.\\n")).match(readout);
    REQUIRE(offer.hasMatch() == true);
    fixture.Set("cameraCompositionDolly", offer.captured(1).toDouble());
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Fits inside")) == true);
    CheckInside(ProjectObject(preview, QStringLiteral("Hero")));

    fixture.Set("cameraCompositionDolly", 0);
    fixture.Set("cameraCompositionX", 0.65);
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("“Rival” crosses the right edge")) ==
          true);
    CHECK(ProjectObject(preview, QStringLiteral("Rival")).Right > SAFE_HIGH);

    // Beside the edge of the safe rectangle, only an extreme dolly would fit, so it is not offered.
    fixture.Set("cameraCompositionX", 0.101);
    fixture.Click("cameraCompositionApply");
    readout = fixture.GetText("cameraCompositionReadout");
    INFO(readout.toStdString());
    CHECK(readout.contains(QStringLiteral("limited by the maximum dolly and lens")) == true);
    CHECK(readout.contains(QStringLiteral("“Hero” crosses the left edge")) == true);
    CHECK(camera::ValidateCameraSample(preview.GetVisibleCameraSample()) == camera::CameraStatus::Success);
    const QRegularExpressionMatch pair =
        QRegularExpression(QStringLiteral("No single change fits this group. Set Composition X and Y to ([0-9.]+) and "
                                          "([0-9.]+), and Maximum dolly to ([0-9.]+)\\.\\n"))
            .match(readout);
    REQUIRE(pair.hasMatch() == true);
    // Either half of the offer alone stays limited.
    fixture.Set("cameraCompositionDolly", pair.captured(3).toDouble());
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Framing limited")) == true);
    fixture.Set("cameraCompositionDolly", 0);
    fixture.Set("cameraCompositionX", pair.captured(1).toDouble());
    fixture.Set("cameraCompositionY", pair.captured(2).toDouble());
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Framing limited")) == true);
    fixture.Set("cameraCompositionDolly", pair.captured(3).toDouble());
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Fits inside")) == true);
    CheckInside(ProjectObject(preview, QStringLiteral("Hero")));
    CheckInside(ProjectObject(preview, QStringLiteral("Rival")));
}

TEST_CASE("A refused composition edit names its field and keeps the accepted camera", "[editor][camera-composition]")
{
    Fixture fixture(false);
    RenderPreview& preview = fixture.GetPreview();
    const camera::CameraSample accepted = preview.GetVisibleCameraSample();
    const auto checkRefused = [&](const char* field, const QString& reason) {
        fixture.Click("cameraCompositionApply");
        const QString message = fixture.GetText("cameraCompositionMessage");
        INFO(message.toStdString());
        CHECK(message.contains(reason) == true);
        CHECK(message.contains(QStringLiteral("still shows the last accepted camera")) == true);
        CHECK(fixture.DialogOrNull->focusWidget() == &fixture.Get<QWidget>(field));
        CHECK(preview.GetVisibleCameraSample().Pose == accepted.Pose);
        CHECK(preview.GetVisibleCameraSample().Lens == accepted.Lens);
    };
    fixture.Set("cameraCompositionX", 0.95);
    checkRefused("cameraCompositionX", QStringLiteral("Composition X is 0.95"));
    fixture.Set("cameraCompositionX", 0.5);
    fixture.Set("cameraCompositionY", 0.1);
    checkRefused("cameraCompositionY", QStringLiteral("between 0.1 and 0.9"));
    fixture.Set("cameraCompositionY", 0.5);
    fixture.Set("cameraCompositionLens", 0.4);
    checkRefused("cameraCompositionLens", QStringLiteral("at least 0.900"));
    fixture.Set("cameraCompositionLens", 0);
    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the left"));
    checkRefused("cameraCompositionSecond", QStringLiteral("Choose a second subject"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Hero"));
    checkRefused("cameraCompositionSecond", QStringLiteral("already the first subject"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionMessage").isEmpty() == true);

    // The result text is reachable and selectable from the keyboard.
    for (const char* name : {"cameraCompositionMessage", "cameraCompositionReadout", "cameraCompositionRouteReadout"})
    {
        const QLabel& label = fixture.Get<QLabel>(name);
        CHECK((label.focusPolicy() & Qt::TabFocus) == Qt::TabFocus);
        CHECK(label.textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard) == true);
    }
}

TEST_CASE("Screen order and hidden subjects choose another side or say why not", "[editor][camera-composition]")
{
    Fixture fixture(true);
    RenderPreview& preview = fixture.GetPreview();
    fixture.Choose("cameraCompositionFirst", QStringLiteral("Hero"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    fixture.Click("cameraCompositionApply");
    // Fitting alone accepts the original view and reports the hidden subject separately.
    QString readout = fixture.GetText("cameraCompositionReadout");
    INFO(readout.toStdString());
    CHECK(readout.startsWith(QStringLiteral("Fits inside")) == true);
    CHECK(readout.contains(QStringLiteral("original view")) == true);
    CHECK(readout.contains(QStringLiteral("“Hero” 100%, “Rival” 0%")) == true);

    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the right"));
    fixture.Click("cameraCompositionApply");
    CHECK(GetCenter(ProjectObject(preview, QStringLiteral("Hero"))) >
          GetCenter(ProjectObject(preview, QStringLiteral("Rival"))));
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("opposite side")) == true);

    // Keeping the order, a lateral view reveals the hidden subject.
    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the left"));
    fixture.Set("cameraCompositionVisible", 0.9);
    fixture.Click("cameraCompositionApply");
    readout = fixture.GetText("cameraCompositionReadout");
    INFO(readout.toStdString());
    CHECK(readout.contains(QStringLiteral("view turned to the")) == true);
    CHECK(readout.contains(QStringLiteral("“Hero” 100%, “Rival” 100%")) == true);
    CHECK(GetCenter(ProjectObject(preview, QStringLiteral("Hero"))) <
          GetCenter(ProjectObject(preview, QStringLiteral("Rival"))));
    CheckInside(ProjectObject(preview, QStringLiteral("Hero")));
    CheckInside(ProjectObject(preview, QStringLiteral("Rival")));

    // Without other views the blocked shot stays drawable, with its reason and repair.
    fixture.Get<QCheckBox>("cameraCompositionOtherViews").setChecked(false);
    fixture.Click("cameraCompositionApply");
    readout = fixture.GetText("cameraCompositionReadout");
    CHECK(readout.contains(QStringLiteral("Other meshes hide more than the shot allows")) == true);
    CHECK(readout.contains(QStringLiteral("Allow other sides")) == true);
    CHECK(preview.GetVisibleCameraSample().Pose.Orientation == fixture.Free.Pose.Orientation);
    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the right"));
    fixture.Click("cameraCompositionApply");
    CHECK(
        fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("“Hero” is not on the right of “Rival”")) ==
        true);
}

TEST_CASE("Moving an occluder in the Sequencer refreshes the chosen view", "[editor][camera-composition]")
{
    Fixture fixture(true);
    RenderPreview& preview = fixture.GetPreview();
    fixture.Choose("cameraCompositionFirst", QStringLiteral("Hero"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    fixture.Click("cameraCompositionApply");
    const auto waitForReadout = [&fixture](const QString& text) {
        const bool hasText =
            QTest::qWaitFor([&]() { return fixture.GetText("cameraCompositionReadout").contains(text); },
                            SETTLE_TIMEOUT_MILLISECONDS);
        INFO(fixture.GetText("cameraCompositionReadout").toStdString());
        CHECK(hasText == true);
    };
    waitForReadout(QStringLiteral("“Hero” 100%, “Rival” 0%"));

    // The subjects and the scene stay the same; only the wall changes.
    SequencePreviewSample hidden;
    hidden.HiddenObjects.insert(QStringLiteral("Wall"));
    preview.SetSequencePreview(hidden);
    waitForReadout(QStringLiteral("“Hero” 100%, “Rival” 100%"));

    SequencePreviewSample moved;
    math::Affine3 wallToWorld = preview.Scene().Objects.back().Transform;
    wallToWorld.Translation.X = -wallToWorld.Translation.X;
    moved.Transforms.insert(QStringLiteral("Wall"), wallToWorld);
    preview.SetSequencePreview(moved);
    waitForReadout(QStringLiteral("“Hero” 0%, “Rival” 100%"));

    // With a required visibility, the wall's return changes the view.
    preview.SetSequencePreview(hidden);
    fixture.Set("cameraCompositionVisible", 0.9);
    fixture.Click("cameraCompositionApply");
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("original view")) == true);
    preview.SetSequencePreview({});
    waitForReadout(QStringLiteral("view turned to the"));
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("“Rival” 100%")) == true);
}

TEST_CASE("The comfort route moves the subject, reports its settings and stops at once", "[editor][camera-composition]")
{
    Fixture fixture(false);
    RenderPreview& preview = fixture.GetPreview();
    const camera::CameraSample composed = preview.GetVisibleCameraSample();
    fixture.Set("cameraCompositionLag", 0.25);
    fixture.Set("cameraCompositionRoll", 0.25);
    fixture.Click("cameraCompositionRunRoute");
    CHECK(fixture.Get<QPushButton>("cameraCompositionStopRoute").isEnabled() == true);
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return fixture.GetText("cameraCompositionRouteReadout")
                        .contains(QStringLiteral("sudden turn without look input"));
                },
                SETTLE_TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.HasSequencePreview() == true);
    CHECK(preview.GetVisibleCameraSample().Pose != composed.Pose);
    fixture.Click("cameraCompositionStopRoute");
    const QString stopped = fixture.GetText("cameraCompositionRouteReadout");
    INFO(stopped.toStdString());
    CHECK(stopped.startsWith(QStringLiteral("Stopped during sudden turn")) == true);
    CHECK(stopped.contains(QStringLiteral("Roll strength 0.25, follow lag 0.25 s, impulse on")) == true);
    CHECK(preview.HasSequencePreview() == false);
    CHECK(preview.GetVisibleCameraSample().Pose == composed.Pose);
    CHECK(fixture.Get<QPushButton>("cameraCompositionRunRoute").isEnabled() == true);

    // Immediate follow keeps the subject in place on the whole route.
    fixture.Set("cameraCompositionLag", 0);
    fixture.Click("cameraCompositionRunRoute");
    REQUIRE(
        QTest::qWaitFor(
            [&]() {
                return fixture.GetText("cameraCompositionRouteReadout").startsWith(QStringLiteral("Route: finished"));
            },
            SETTLE_TIMEOUT_MILLISECONDS) == true);
    CHECK(fixture.GetText("cameraCompositionRouteReadout").contains(QStringLiteral("after the turn 0.000")) == true);
    CHECK(preview.HasSequencePreview() == false);

    // Closing the window during a route puts the subject and the free camera back.
    fixture.Click("cameraCompositionRunRoute");
    fixture.DialogOrNull->close();
    REQUIRE(QTest::qWaitFor([&]() { return preview.GetVisibleCameraSample() == fixture.Free; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.HasSequencePreview() == false);
}

TEST_CASE("Closing a viewport with the composition window open returns its camera", "[editor][camera-composition]")
{
    RenderPreview preview;
    REQUIRE(preview.SetScene(MakeScene(false)) == true);
    REQUIRE(preview.GoToStartView() == true);
    const camera::CameraSample free = preview.GetVisibleCameraSample();
    {
        PreviewViewport viewport(&preview);
        viewport.resize(WIDE_SIZE);
        viewport.show();
        preview.Resize(WIDE_SIZE.width(), WIDE_SIZE.height());
        QAction* openOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportCameraComposition"));
        REQUIRE(openOrNull != nullptr);
        openOrNull->trigger();
        QPushButton* runOrNull = viewport.findChild<QPushButton*>(QStringLiteral("cameraCompositionRunRoute"));
        REQUIRE(runOrNull != nullptr);
        QTest::mouseClick(runOrNull, Qt::LeftButton);
        REQUIRE(QTest::qWaitFor([&preview]() { return preview.HasSequencePreview(); }) == true);
    }
    // The returned camera and transforms notify the viewport, so they are restored while its controls still exist.
    CHECK(preview.HasSequencePreview() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == free.Pose.Position);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
namespace
{
/// A software adapter compiles the first frame's shaders within it.
constexpr int32 FRAME_TIMEOUT_MILLISECONDS = 60000;
/// More frames than the renderer and the readback hold at once.
constexpr uint64 STALE_FRAMES = 6;
/// A viewport that presents nothing new for this long already shows the current camera.
constexpr int32 SETTLE_FRAME_MILLISECONDS = 5000;

/// Present through the readback canvas, whose frames the test can read.
class OffscreenPresentation final
{
public:
    OffscreenPresentation() : mPrevious(qgetenv(VARIABLE))
    {
        qputenv(VARIABLE, QByteArrayLiteral("offscreen"));
    }
    ~OffscreenPresentation()
    {
        ludus::graphics::rhi::Shutdown();
        if (mPrevious.isEmpty() == true)
        {
            qunsetenv(VARIABLE);
        }
        else
        {
            qputenv(VARIABLE, mPrevious);
        }
    }
    OffscreenPresentation(const OffscreenPresentation&) = delete;
    OffscreenPresentation& operator=(const OffscreenPresentation&) = delete;

private:
    static constexpr const char* VARIABLE = "LUDUS_EDITOR_VIEWPORT";
    QByteArray mPrevious;
};

/// Rendered pixels of one subject: its share of the image and its horizontal extent.
struct RenderedMask final
{
    int32 PixelCount = 0;
    float64 Left = 1;
    float64 Right = 0;
};

RenderedMask MeasureMask(const QImage& image, math::Vector4 tint)
{
    constexpr int32 HUE_MARGIN = 60;
    RenderedMask mask;
    for (int32 y = 0; y < image.height(); ++y)
    {
        for (int32 x = 0; x < image.width(); ++x)
        {
            const QRgb pixel = image.pixel(x, y);
            const int32 own = tint.X > 0 ? qRed(pixel) : qGreen(pixel);
            const int32 other = tint.X > 0 ? qGreen(pixel) : qRed(pixel);
            if (own > other + HUE_MARGIN && own > qBlue(pixel) + HUE_MARGIN)
            {
                ++mask.PixelCount;
                mask.Left = std::fmin(mask.Left, static_cast<float64>(x) / image.width());
                mask.Right = std::fmax(mask.Right, static_cast<float64>(x + 1) / image.width());
            }
        }
    }
    return mask;
}
} // namespace

TEST_CASE("Rendered images agree with the composition readout",
          "[editor][camera-composition][viewport][offscreen][gpu]")
{
    const OffscreenPresentation presentation;
    ludus::graphics::rhi::Shutdown();
    Fixture fixture(true);
    RenderPreview& preview = fixture.GetPreview();
    preview.SetShading(PreviewShading::Albedo);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([&]() { return fixture.Viewport.PresentedFrames() >= 2 || preview.Running() == false; },
                            FRAME_TIMEOUT_MILLISECONDS) == true);
    if (preview.HasDevice() == false)
    {
        SKIP("No Vulkan device (install lavapipe for this test)");
    }
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    // Render the camera shown now, and check each subject's silhouette against its own projection.
    const auto render = [&](const QString& name) {
        fixture.Click("cameraCompositionApply");
        CHECK(fixture.GetText("cameraCompositionMessage").isEmpty() == true);
        // Frames already in flight still show the previous camera, so skip as many as can be.
        const uint64 frames = fixture.Viewport.PresentedFrames();
        static_cast<void>(QTest::qWaitFor([&]() { return fixture.Viewport.PresentedFrames() > frames + STALE_FRAMES; },
                                          SETTLE_FRAME_MILLISECONDS));
        const QString path = directory.filePath(name + QStringLiteral(".png"));
        QString error;
        const bool isStarted = fixture.Viewport.SaveScreenshot(path, error);
        INFO(error.toStdString());
        REQUIRE(isStarted == true);
        REQUIRE(QTest::qWaitFor([&]() { return fixture.Viewport.IsTakingScreenshot() == false; },
                                FRAME_TIMEOUT_MILLISECONDS) == true);
        const QImage image(path);
        REQUIRE(image.isNull() == false);
        if (captures.isEmpty() == false)
        {
            REQUIRE(image.save(QStringLiteral("%1-composition-%2.png").arg(captures, name)) == true);
            REQUIRE(fixture.DialogOrNull->grab().save(
                        QStringLiteral("%1-composition-%2-window.png").arg(captures, name)) == true);
        }
        return image;
    };
    const auto checkMask = [&](const QImage& image, const QString& id, math::Vector4 tint) {
        constexpr float64 MARGIN = 0.006;
        const RenderedMask mask = MeasureMask(image, tint);
        const ImageBounds bounds = ProjectObject(preview, id);
        INFO(id.toStdString() << ": " << mask.PixelCount << " pixels");
        REQUIRE(mask.PixelCount > 0);
        CHECK(mask.Left == Catch::Approx(bounds.Left).margin(MARGIN));
        CHECK(mask.Right == Catch::Approx(bounds.Right).margin(MARGIN));
        // The readout bounds a sphere, so it may be slightly wider than the drawn silhouette but never narrower.
        constexpr float64 READOUT_SLACK = 0.012;
        constexpr float64 ROUNDING = 0.0005;
        const QRegularExpression pattern(
            QStringLiteral("“%1”: \\((-?[0-9.]+), -?[0-9.]+\\) to \\((-?[0-9.]+), ").arg(id));
        const QRegularExpressionMatch match = pattern.match(fixture.GetText("cameraCompositionReadout"));
        REQUIRE(match.hasMatch() == true);
        const float64 left = match.captured(1).toDouble();
        const float64 right = match.captured(2).toDouble();
        CHECK(left <= bounds.Left + ROUNDING);
        CHECK(left >= bounds.Left - READOUT_SLACK);
        CHECK(right >= bounds.Right - ROUNDING);
        CHECK(right <= bounds.Right + READOUT_SLACK);
    };

    fixture.Choose("cameraCompositionFirst", QStringLiteral("Hero"));
    fixture.Choose("cameraCompositionSecond", QStringLiteral("Rival"));
    const QImage hidden = render(QStringLiteral("hidden"));
    CHECK(fixture.GetText("cameraCompositionReadout").startsWith(QStringLiteral("Fits inside")) == true);
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("“Rival” 0%")) == true);
    checkMask(hidden, QStringLiteral("Hero"), HERO_TINT);
    CHECK(MeasureMask(hidden, RIVAL_TINT).PixelCount == 0);

    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the left"));
    fixture.Set("cameraCompositionVisible", 0.9);
    const QImage revealed = render(QStringLiteral("revealed"));
    checkMask(revealed, QStringLiteral("Hero"), HERO_TINT);
    checkMask(revealed, QStringLiteral("Rival"), RIVAL_TINT);
    CHECK(MeasureMask(revealed, HERO_TINT).Right < MeasureMask(revealed, RIVAL_TINT).Left);

    fixture.Choose("cameraCompositionOrder", QStringLiteral("First subject on the right"));
    const QImage reversed = render(QStringLiteral("reversed"));
    checkMask(reversed, QStringLiteral("Hero"), HERO_TINT);
    CHECK(MeasureMask(reversed, HERO_TINT).Left > MeasureMask(reversed, RIVAL_TINT).Right);

    fixture.Choose("cameraCompositionOrder", QStringLiteral("Any"));
    fixture.Set("cameraCompositionVisible", 0);
    fixture.Set("cameraCompositionX", 0.18);
    fixture.Set("cameraCompositionDolly", 0);
    const QImage limited = render(QStringLiteral("limited"));
    CHECK(fixture.GetText("cameraCompositionReadout").contains(QStringLiteral("“Hero” crosses the left edge")) == true);
    CHECK(MeasureMask(limited, HERO_TINT).Left < SAFE_LOW);
    preview.Stop();
}
#endif
