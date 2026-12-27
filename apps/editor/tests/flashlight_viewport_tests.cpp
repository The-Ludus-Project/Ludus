// The hall and Luau package come from the same two-World fixture as the standalone and Release checks.
// Use the actual Properties controls and the embedded player's keyboard and presented image here.
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/platform/hosted_window.h>

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;

constexpr int32 WAIT_MILLISECONDS = 30'000;
constexpr uint64 SETTLE_FRAMES = 8;
constexpr int32 VIEW_WIDTH = 1200;
constexpr int32 VIEW_HEIGHT = 800;
// Physical ANSI keys reported by Cocoa, independent of keyboard layout.
constexpr uint32 PICKUP_KEY = 0x0E;
constexpr uint32 TOGGLE_KEY = 0x03;

struct BeamSettings final
{
    QString Intensity = QStringLiteral("180");
    QString Range = QStringLiteral("9");
    QString Offset = QStringLiteral("0.02");
    QString Mount = QStringLiteral("Camera");
    QString Inner = QStringLiteral("5");
    QString Outer = QStringLiteral("9");
};

void AuthorBeam(WorldWorkspace& inoutWorkspace, const BeamSettings& settings)
{
    const auto wait = [&]() {
        REQUIRE(QTest::qWaitFor([&]() { return inoutWorkspace.CanSave() == true; }, WAIT_MILLISECONDS) == true);
    };
    const auto type = [&](const QString& key, const QString& value) {
        QLineEdit* fieldOrNull = inoutWorkspace.findChild<QLineEdit*>("worldField:"_L1 + key);
        REQUIRE(fieldOrNull != nullptr);
        fieldOrNull->selectAll();
        QTest::keyClicks(fieldOrNull, value);
    };
    const auto apply = [&]() {
        QPushButton* buttonOrNull = inoutWorkspace.findChild<QPushButton*>("worldApply"_L1);
        REQUIRE(buttonOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([&]() { return buttonOrNull->isEnabled() == true; }, WAIT_MILLISECONDS) == true);
        buttonOrNull->click();
        wait();
    };
    wait();
    REQUIRE(inoutWorkspace.SelectEntity("beam"_L1) == true);
    type("light/intensity"_L1, settings.Intensity);
    type("light/range"_L1, settings.Range);
    type("light/innerAngle"_L1, settings.Inner);
    type("light/outerAngle"_L1, settings.Outer);
    apply();
    REQUIRE(inoutWorkspace.SelectEntity("eye"_L1) == true);
    QAction* attachOrNull = inoutWorkspace.findChild<QAction*>("worldAttach:flashlight"_L1);
    REQUIRE(attachOrNull != nullptr);
    attachOrNull->trigger();
    const auto choose = [&](const QString& key, const QString& value) {
        QComboBox* fieldOrNull = inoutWorkspace.findChild<QComboBox*>("worldField:flashlight/"_L1 + key);
        REQUIRE(fieldOrNull != nullptr);
        const int32 index = fieldOrNull->findData(value);
        REQUIRE(index >= 0);
        fieldOrNull->setCurrentIndex(index);
    };
    choose("player"_L1, "eye"_L1);
    choose("pickup"_L1, "torch"_L1);
    choose("light"_L1, "beam"_L1);
    choose("attachment"_L1, settings.Mount);
    choose("action"_L1, "Flashlight (F)"_L1);
    type("flashlight/offsetX"_L1, settings.Offset);
    apply();
    REQUIRE(inoutWorkspace.Save() == true);
    wait();
}

int32 SampleViewport(PreviewViewport& inoutViewport)
{
    const uint64 before = inoutViewport.PresentedFrames();
    REQUIRE(QTest::qWaitFor([&]() { return inoutViewport.PresentedFrames() >= before + SETTLE_FRAMES; },
                            WAIT_MILLISECONDS) == true);
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == "LudusGpuViewport"_L1 && window->isVisible() == true)
        {
            const QImage frame = static_cast<QQuickWindow*>(window)->grabWindow();
            REQUIRE(frame.isNull() == false);
            const QColor sample = frame.pixelColor(frame.width() / 2, frame.height() / 2);
            return sample.red() + sample.green() + sample.blue();
        }
    }
    FAIL("The World viewport has no visible GPU surface");
    return -1;
}

struct Samples final
{
    int32 Off;
    int32 On;
};

Samples PlayHall(const BeamSettings& settings)
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).canonicalPath();
    const QString path = QDir(root).filePath("hall.world.json"_L1);
    REQUIRE(QFile::copy(qEnvironmentVariable("LUDUS_FLASHLIGHT_HALL"), path) == true);
    WorldWorkspace workspace;
    workspace.resize(VIEW_WIDTH, VIEW_HEIGHT);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    AuthorBeam(workspace, settings);
    REQUIRE(workspace.Open(path) == true);
    workspace.show();
    REQUIRE(QTest::qWaitFor([&]() { return workspace.IsPlayViewportReady() == true; }, WAIT_MILLISECONDS) == true);
    QString relative;
    QString error;
    REQUIRE(workspace.CheckBuiltInPlaySpawn("eye"_L1, relative, error) == true);
    const QString snapshot = QDir(root).filePath("hall.luplay"_L1);
    QFile package(qEnvironmentVariable("LUDUS_FLASHLIGHT_PACKAGE"));
    REQUIRE(package.open(QIODevice::ReadOnly) == true);
    const bool isPrepared =
        PrepareSavedPlayableWorld(root, relative, "raster"_L1, snapshot, error, nullptr, package.readAll());
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);

    PreviewViewport* viewportOrNull = static_cast<PreviewViewport*>(workspace.findChild<QWidget*>("worldViewport"_L1));
    REQUIRE(viewportOrNull != nullptr);
    QString address;
    REQUIRE(workspace.PreparePlay(PlayMode::InViewport, address) == PlayWindow::InViewport);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), address);
    QProcess player;
    player.setProcessEnvironment(environment);
    player.setProcessChannelMode(QProcess::MergedChannels);
    player.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER), {snapshot, "eye"_L1, "--project-behavior"_L1});
    REQUIRE(player.waitForStarted() == true);
    const bool isPlaying = QTest::qWaitFor(
        [&]() {
            return &viewportOrNull->GetFrameSource() != &workspace.GetRenderPreview() ||
                   player.state() == QProcess::NotRunning;
        },
        WAIT_MILLISECONDS);
    INFO(player.peek(player.bytesAvailable()).toStdString());
    REQUIRE(isPlaying == true);
    REQUIRE(player.state() == QProcess::Running);
    REQUIRE(workspace.IsPlayingInViewport() == true);
    QFocusEvent focus(QEvent::FocusIn, Qt::MouseFocusReason);
    QCoreApplication::sendEvent(viewportOrNull, &focus);
    const auto press = [&](int32 key, uint32 code) {
        QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier, 0, code, 0);
        QCoreApplication::sendEvent(viewportOrNull, &down);
        const int32 sample = SampleViewport(*viewportOrNull);
        QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier, 0, code, 0);
        QCoreApplication::sendEvent(viewportOrNull, &up);
        return sample;
    };
    const int32 available = SampleViewport(*viewportOrNull);
    CHECK(press(Qt::Key_F, TOGGLE_KEY) == available);
    const int32 off = press(Qt::Key_E, PICKUP_KEY);
    CHECK(off != available);
    const int32 on = press(Qt::Key_F, TOGGLE_KEY);
    workspace.RequestPlayClose();
    REQUIRE(QTest::qWaitFor(
                [&]() { return player.state() == QProcess::NotRunning && workspace.IsPlayingInViewport() == false; },
                WAIT_MILLISECONDS) == true);
    const QByteArray output = player.readAll();
    INFO(output.toStdString());
    REQUIRE(player.exitCode() == 0);
    CHECK(output.count("Flashlight carried and off.") == 1);
    CHECK(output.count("Flashlight carried and on.") == 1);
    workspace.StopPreview();
    return {off, on};
}
} // namespace

TEST_CASE("Saved flashlight fields change the embedded Play viewport", "[.flashlight-viewport]")
{
    const Samples baseline = PlayHall({});
    const int32 dim = PlayHall({ .Intensity = "5"_L1 }).On;
    const Samples shortRange = PlayHall({ .Range = "2"_L1 });
    const QString edgeOffset = QStringLiteral("0.5");
    const int32 edge = PlayHall({ .Offset = edgeOffset }).On;
    const int32 shoulder = PlayHall({ .Offset = edgeOffset, .Mount = "Right shoulder"_L1 }).On;
    const int32 wider = PlayHall({ .Offset = edgeOffset, .Inner = "8"_L1 }).On;
    const int32 narrower = PlayHall({ .Offset = edgeOffset, .Outer = "6"_L1 }).On;
    qInfo() << "Flashlight viewport RGB sums (off, on, dim, short, offset, shoulder, wider, narrower)" << baseline.Off
            << baseline.On << dim << shortRange.On << edge << shoulder << wider << narrower;
    CHECK(baseline.Off < dim);
    CHECK(dim < baseline.On);
    // The beam ends before the wall. Separate Play sessions can round the same unlit wall to adjacent colour codes, so
    // the exact comparison stays within one session.
    CHECK(shortRange.On == shortRange.Off);
    CHECK(baseline.Off < edge);
    CHECK(edge < baseline.On);
    CHECK(shoulder < edge);
    CHECK(narrower < edge);
    CHECK(edge < wider);
}
