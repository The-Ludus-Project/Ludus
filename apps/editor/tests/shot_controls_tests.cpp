#include "internal/shot_controls.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointingDevice>
#include <QPushButton>
#include <QSlider>
#include <QtTest>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint64;

constexpr float64 POSITION_TOLERANCE = 1e-5;
constexpr uint64 FRAME_US = 16000;
constexpr float32 ASPECT = 16.0F / 9.0F;

/// One visible panel driven by a tracked pose.
struct Panel final
{
    ShotControls Controls{};
    camera::CameraSample Tracked{};
    camera::CameraSample Shot{};
    uint64 TimeUs = 0;

    explicit Panel(camera::CameraProjection projection = camera::CameraProjection::PerspectiveInfinite)
    {
        Tracked.Lens = { .Projection = projection, .NearPlane = 0.1F };
        REQUIRE(Controls.Start(Tracked, TimeUs, ASPECT) == true);
        Controls.show();
        Controls.activateWindow();
        REQUIRE(QTest::qWaitFor([this]() { return Controls.isActiveWindow(); }) == true);
    }

    void Move(math::Vector3d step)
    {
        Tracked.Pose.Position = Tracked.Pose.Position + step;
        TimeUs += FRAME_US;
        Shot = Controls.Evaluate(Tracked, TimeUs);
    }

    template <typename WidgetType>
    WidgetType& Get(const char* name)
    {
        WidgetType* widgetOrNull = Controls.findChild<WidgetType*>(QString::fromLatin1(name));
        REQUIRE(widgetOrNull != nullptr);
        return *widgetOrNull;
    }

    void Enter(const char* name, const QString& text)
    {
        QLineEdit& edit = Get<QLineEdit>(name);
        edit.setFocus();
        edit.selectAll();
        QTest::keyClick(&edit, Qt::Key_Delete);
        QTest::keyClicks(&edit, text);
        QTest::keyClick(&edit, Qt::Key_Return);
    }

    void CheckShotAt(math::Vector3d position)
    {
        CAPTURE(Shot.Pose.Position.X, Shot.Pose.Position.Y, Shot.Pose.Position.Z);
        CHECK(math::Distance(Shot.Pose.Position, position) < POSITION_TOLERANCE);
    }
};
} // namespace

TEST_CASE("Touch holds the clutch through a drifting finger and a loss of tracking", "[editor][virtual-camera]")
{
    Panel panel;
    QPushButton& clutch = panel.Get<QPushButton>("shotClutch");
    QPointingDevice* touch = QTest::createTouchDevice();
    const QPoint center = clutch.rect().center();
    QTest::mouseClick(&panel.Get<QPushButton>("shotScale10"), Qt::LeftButton);
    panel.Move({0.5, 0, 0});
    panel.CheckShotAt({5, 0, 0});

    QTest::touchEvent(&clutch, touch).press(0, center, &clutch);
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    CHECK(clutch.isChecked() == true);
    panel.Move({-0.25, 0, 0});
    QTest::touchEvent(&clutch, touch).move(0, center + QPoint(0, 400), &clutch);
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    panel.Move({-0.25, 0, 0});
    panel.CheckShotAt({5, 0, 0});

    // The iPad camera is covered on the way back, and the finger lifts before tracking recovers.
    // The shot is drawn above the panel, so a taller message would zoom the held framing.
    const int32 width = panel.Controls.minimumSizeHint().width();
    const int32 height = panel.Controls.heightForWidth(width);
    panel.Controls.LoseTracking();
    CHECK(panel.Controls.heightForWidth(width) == height);
    QTest::touchEvent(&clutch, touch).release(0, center, &clutch);
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    CHECK(panel.Get<QLabel>("shotState").text().contains(QStringLiteral("clutch stays held")) == true);
    panel.Move({3, 3, 3});
    panel.CheckShotAt({5, 0, 0});
    panel.Controls.Resume();
    CHECK(panel.Controls.GetShot().IsClutched() == false);
    CHECK(panel.Controls.heightForWidth(width) == height);
    panel.Move({});
    panel.CheckShotAt({5, 0, 0});
    panel.Move({0.5, 0, 0});
    panel.CheckShotAt({10, 0, 0});
    CHECK(panel.Shot.DiscontinuityRevision == 0);
}

TEST_CASE("Resuming while a finger still holds the clutch keeps it held", "[editor][virtual-camera]")
{
    Panel panel;
    QPushButton& clutch = panel.Get<QPushButton>("shotClutch");
    QTest::mousePress(&clutch, Qt::LeftButton);
    panel.Controls.LoseTracking();
    panel.Controls.Resume();
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    panel.Move({1, 0, 0});
    panel.CheckShotAt({});
    QTest::mouseRelease(&clutch, Qt::LeftButton);
    panel.Move({});
    panel.Move({1, 0, 0});
    panel.CheckShotAt({1, 0, 0});
}

TEST_CASE("The keyboard drives the clutch, recenter, cut, scale, locks and smoothing", "[editor][virtual-camera]")
{
    Panel panel;
    QPushButton& clutch = panel.Get<QPushButton>("shotClutch");
    clutch.setFocus();
    QTest::keyPress(&clutch, Qt::Key_Space);
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    panel.Move({2, 0, 0});
    panel.CheckShotAt({});
    QTest::keyRelease(&clutch, Qt::Key_Space);
    CHECK(panel.Controls.GetShot().IsClutched() == false);

    QPushButton& scale = panel.Get<QPushButton>("shotScale10");
    scale.setFocus();
    QTest::keyClick(&scale, Qt::Key_Space);
    CHECK(panel.Controls.GetShot().GetMotion().Scale == 10);
    QCheckBox& lock = panel.Get<QCheckBox>("shotLockUp");
    lock.setFocus();
    QTest::keyClick(&lock, Qt::Key_Space);
    panel.Move({});
    panel.Move({1, 1, 0});
    panel.CheckShotAt({10, 0, 0});

    QSlider& smoothing = panel.Get<QSlider>("shotStabilization");
    smoothing.setFocus();
    QTest::keyClick(&smoothing, Qt::Key_PageUp);
    CHECK(panel.Controls.GetShot().GetMotion().StabilizationHalfLifeSeconds == 0.025F);
    CHECK(panel.Get<QLabel>("shotStabilizationValue").text() == QStringLiteral("Trails 36 ms"));
    QTest::keyClick(&smoothing, Qt::Key_Home);
    CHECK(panel.Get<QLabel>("shotStabilizationValue").text() == QStringLiteral("Off"));

    // The window forwards keys that no field consumed.
    QKeyEvent press(QEvent::KeyPress, Qt::Key_C, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_C, Qt::NoModifier);
    CHECK(panel.Controls.HandleKey(press) == true);
    CHECK(panel.Controls.GetShot().IsClutched() == true);
    CHECK(panel.Controls.HandleKey(release) == true);
    CHECK(panel.Controls.GetShot().IsClutched() == false);

    bool hasNewStart = false;
    bool hasCutRequest = false;
    QObject::connect(&panel.Controls, &ShotControls::StartingViewChanged, &panel.Controls, [&]() {
        hasNewStart = true;
    });
    QObject::connect(&panel.Controls, &ShotControls::TeleportRequested, &panel.Controls, [&]() {
        hasCutRequest = true;
    });
    panel.Move({});
    const camera::CameraPose before = panel.Shot.Pose;
    CHECK(panel.Controls.HandleKey({QEvent::KeyPress, Qt::Key_R, Qt::NoModifier}) == true);
    CHECK(hasNewStart == true);
    panel.Move({});
    CHECK(panel.Shot.Pose == before);
    CHECK(panel.Shot.DiscontinuityRevision == 0);
    CHECK(panel.Controls.HandleKey({QEvent::KeyPress, Qt::Key_T, Qt::NoModifier}) == true);
    CHECK(hasCutRequest == true);
    CHECK(panel.Controls.HandleKey({QEvent::KeyPress, Qt::Key_T, Qt::ControlModifier}) == false);
    panel.Controls.Teleport({ .Position = {100, 0, 0} });
    panel.Move({});
    panel.CheckShotAt({100, 0, 0});
    CHECK(panel.Shot.DiscontinuityRevision == 1);
}

TEST_CASE("Starting keeps the view's framing and its lens edits are refused in place", "[editor][virtual-camera]")
{
    Panel panel;
    QLabel& error = panel.Get<QLabel>("shotError");
    const QString effects = panel.Get<QLabel>("shotLensEffects").text();
    CHECK(effects.contains(QStringLiteral("not shown")) == true);
    CHECK(effects.contains(QStringLiteral("Blur, exposure and motion blur")) == true);
    constexpr float32 FOV_TOLERANCE = 1e-5F;
    CHECK(math::Abs(panel.Controls.GetShot().GetShot().Lens.VerticalFov - panel.Tracked.Lens.VerticalFov) <
          FOV_TOLERANCE);

    panel.Enter("shotFocalLength", QStringLiteral("85"));
    panel.Enter("shotFNumber", QStringLiteral("2"));
    panel.Enter("shotFocus", QStringLiteral("3.5"));
    panel.Enter("shotExposure", QStringLiteral("9"));
    REQUIRE(error.isVisible() == false);
    panel.Move({});
    const camera::CameraSample accepted = panel.Shot;
    CHECK(accepted.Lens.VerticalFov < 0.3F);
    CHECK(accepted.Optics.FocusDistance == 3.5F);
    CHECK(math::Abs(accepted.Optics.ApertureDiameter - 0.0425F) < 1e-6F);
    CHECK(accepted.Optics.ExposureValue100 == 9);
    CHECK(panel.Get<QLabel>("shotLensEffects").text().contains(QStringLiteral("Sharp from 3.")) == true);

    struct Refusal final
    {
        const char* Field;
        const char* Text;
        const char* Message;
    };
    constexpr Refusal REFUSALS[]{
        {"shotFocalLength", "0", "Focal length (mm): 0 is outside"},
        {"shotFNumber", "wide", "not a number"},
        {"shotFocus", "-1", "Focus (m): -1 is outside"},
        {"shotExposure", "500", "Exposure (EV100): 500 is outside"},
    };
    for (const Refusal& refusal : REFUSALS)
    {
        CAPTURE(refusal.Field);
        panel.Enter(refusal.Field, QString::fromLatin1(refusal.Text));
        CHECK(error.isVisible() == true);
        INFO(error.text().toStdString());
        CHECK(error.text().contains(QString::fromLatin1(refusal.Message), Qt::CaseInsensitive) == true);
        CHECK(panel.Get<QLineEdit>(refusal.Field).text() == QString::fromLatin1(refusal.Text));
        CHECK(panel.Controls.GetShot().GetShot().Lens == accepted.Lens);
        CHECK(panel.Controls.GetShot().GetShot().Optics == accepted.Optics);
    }
    panel.Enter("shotExposure", QString());
    CHECK(error.isVisible() == false);
    CHECK(panel.Controls.GetShot().GetShot().Optics.ExposureSource != camera::CameraExposureSource::Camera);
}

TEST_CASE("An orthographic view explains how to use the lens", "[editor][virtual-camera]")
{
    Panel panel(camera::CameraProjection::OrthographicFinite);
    CHECK(panel.Get<QLineEdit>("shotFocalLength").isEnabled() == false);
    CHECK(panel.Get<QLabel>("shotLensEffects").text().contains(QStringLiteral("Perspective")) == true);
    panel.Move({1, 0, 0});
    panel.CheckShotAt({1, 0, 0});
}
} // namespace ludus::editor
