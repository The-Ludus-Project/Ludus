// Play in the viewport, P6b: a hosted game's frames as a PreviewViewport frame source.
// The GPU case plays the editor against the RHI test producer, an ordinary RHI
// application that renders a known colour into its hosted window
// (modules/graphics/rhi/tests/hosted_producer.cpp).
#include "hosted_route.h"
#include "internal/play_sky_controls.h"
#include "internal/play_viewport_source.h"
#include "internal/preview_viewport.h"
#include "internal/profiling_controller.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_workspace.h"

#if defined(LUDUS_WORLD_DEMO_PLAYER)
#    include "internal/hosted_producer.h"
#    include "internal/level.h"
#endif

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/hosted_window.h>

#if defined(LUDUS_HOSTED_PRODUCER)
#    include "hosted_test_protocol.h"
#endif

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQuickWindow>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <cstdlib>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;

namespace
{
/// Short parent for the endpoint's socket directory; sockaddr_un paths are at most 103 bytes.
const QString SOCKET_PARENT = QStringLiteral("/tmp");
/// Upper bound for the game to connect, render and close.
constexpr int32 TIMEOUT_MILLISECONDS = 20000;
constexpr int32 POLL_MILLISECONDS = 10;
// The GPU cases below each compile under their own producer, platform and profiling
// conditions; a build with none of them uses none of these shared constants.
/// Frames the viewport presents in each phase of the GPU case.
[[maybe_unused]] constexpr uint64 PRESENTED_FRAMES = 4;
[[maybe_unused]] constexpr int32 VIEWPORT_WIDTH = 320;
[[maybe_unused]] constexpr int32 VIEWPORT_HEIGHT = 240;
/// One 8-bit code of Qt's swapchain rounding on top of the producer's own tolerance.
constexpr int32 DISPLAY_TOLERANCE = 2;

template <typename Condition>
bool AwaitCondition(Condition condition)
{
    QElapsedTimer wait;
    wait.start();
    while (condition() == false && wait.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    return condition();
}

/// A device identity that is never dereferenced by a refused Start or by the Metal
/// consumer. A Vulkan consumer loads its dispatch from the instance, so it needs a live one.
rhi::NativeDeviceIdentity MakeUntouchedIdentity(rhi::Backend api)
{
    static int32 device = 0;
    static int32 queue = 0;
    rhi::NativeDeviceIdentity identity;
    identity.Api = api;
    identity.Device = rhi::NativeLogicalDevice(&device);
    identity.CommandQueue = rhi::NativeCommandQueue(&queue);
    identity.Instance = rhi::NativeInstance(&device);
    identity.PhysicalDevice = rhi::NativePhysicalDevice(&device);
    return identity;
}
#if defined(Q_OS_MACOS)
/// The API the viewport shares with Qt on this target, and one this build cannot import onto.
constexpr rhi::Backend NATIVE_API = rhi::Backend::Metal;
constexpr rhi::Backend FOREIGN_API = rhi::Backend::Vulkan;
#else
// Used only by the macOS channel case; see the note above it.
[[maybe_unused]] constexpr rhi::Backend NATIVE_API = rhi::Backend::Vulkan;
constexpr rhi::Backend FOREIGN_API = rhi::Backend::Metal;
#endif
/// Whether Qt presents on a desktop display through the shared GPU device on this target.
[[maybe_unused]] bool IsSharedDisplay()
{
    const QString platform = QGuiApplication::platformName();
#if defined(Q_OS_MACOS)
    return platform == QStringLiteral("cocoa");
#elif defined(Q_OS_WIN)
    return platform == QStringLiteral("windows");
#else
    return (platform == QStringLiteral("xcb") || platform.startsWith(QStringLiteral("wayland")) == true) &&
           qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT") != QStringLiteral("offscreen");
#endif
}
} // namespace

TEST_CASE("Play in the viewport says why it cannot use a device", "[editor][play][viewport]")
{
    PlayViewportSource source;
    // Browser APIs have no hosted surface.
    CHECK_FALSE(source.Start(SOCKET_PARENT, MakeUntouchedIdentity(rhi::Backend::WebGPU), 64, 48, 1));
    CHECK(source.GetState() == PlaySourceState::Unavailable);
    CHECK(source.GetUnavailableReason() ==
          QStringLiteral("Play in the viewport needs a Metal, Vulkan or Direct3D 12 viewport device."));
    CHECK(source.GetChannelAddress().isEmpty());
    source.Stop();
    // This build imports game images onto its own platform's API only.
    CHECK_FALSE(source.Start(SOCKET_PARENT, MakeUntouchedIdentity(FOREIGN_API), 64, 48, 1));
    CHECK(source.GetState() == PlaySourceState::Unavailable);
    CHECK(source.GetUnavailableReason() ==
          QStringLiteral("Play in the viewport cannot import game images on this GPU device."));
    CHECK(source.GetChannelAddress().isEmpty());
    // Game frames are not RHI images, so readback presentation is never offered.
    ludus::graphics::renderer::ViewportFrame frame;
    ludus::graphics::renderer::ViewportImage image;
    CHECK_FALSE(source.TakeFrame(frame, image));
    source.Stop();
    CHECK(source.GetState() == PlaySourceState::Stopped);
}

// Linux would pass this fake identity to the Vulkan loader, which aborts the process on an
// unknown VkInstance; the [gpu] hosted-frames case below covers Linux with a live device.
#if defined(Q_OS_MACOS)
TEST_CASE("A play source opens a private window channel and closes it on Stop", "[editor][play][viewport]")
{
    PlayViewportSource source;
    int32 resets = 0;
    QObject::connect(&source, &ViewportFrameSource::ResettingFrames, &source, [&resets]() { ++resets; });
    REQUIRE(source.Start(SOCKET_PARENT, MakeUntouchedIdentity(NATIVE_API), 64, 48, 2));
    CHECK(source.GetState() == PlaySourceState::Listening);
    CHECK(source.GetChannelAddress().startsWith(QStringLiteral("1:")));
    CHECK(source.GetEndpoint().GetState() == ludus::platform::HostedConnectionState::Listening);
    CHECK_FALSE(source.HasPendingFrame());
    // A second Start while a session is open is refused.
    CHECK_FALSE(source.Start(SOCKET_PARENT, MakeUntouchedIdentity(NATIVE_API), 64, 48, 2));
    source.Stop();
    CHECK(resets == 1);
    CHECK(source.GetState() == PlaySourceState::Stopped);
    CHECK(source.GetChannelAddress().isEmpty());
}
#endif

TEST_CASE("A hosted game's frames appear in the viewport and return to the game",
          "[editor][play][viewport][gpu][native-hosted-frames]")
{
#if defined(LUDUS_HOSTED_PRODUCER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    if (IsSharedDisplay() == false)
    {
        SKIP("Play in the viewport presents through the shared GPU device (run with QT_QPA_PLATFORM=cocoa on macOS, "
             "xcb or wayland on Linux, windows on Windows)");
    }
    rhi::Shutdown();
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(VIEWPORT_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("play-source");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    scene.Objects.append(PreviewObject{});
    REQUIRE(preview.SetScene(scene) == true);
    if (preview.Start() == false)
    {
#    if defined(Q_OS_WIN)
        FAIL("No shared GPU device for the viewport: " << preview.Status().toStdString());
#    else
        SKIP("No shared GPU device for the viewport: " << preview.Status().toStdString());
#    endif
    }
    REQUIRE(AwaitCondition([&viewport]() { return viewport.PresentedFrames() >= 1; }));
    if (viewport.CanImportHostedImages() == false)
    {
#    if defined(Q_OS_WIN)
        FAIL("The Windows viewport cannot import hosted Direct3D 12 images");
#    else
        SKIP("The viewport's device cannot import hosted images (no VK_KHR_external_memory_fd)");
#    endif
    }

    // The game's images live on the viewport's own device: the one Qt samples with.
    rhi::NativeDeviceLease lease;
    REQUIRE(preview.PinDevice(lease) == rhi::RasterStatus::Ready);
    rhi::NativeDeviceInfo device;
    REQUIRE(rhi::GetNativeDeviceInfo(lease, device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);

    QQuickWindow* windowOrNull = nullptr;
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            windowOrNull = static_cast<QQuickWindow*>(window);
            break;
        }
    }
    REQUIRE(windowOrNull != nullptr);
    const float32 viewportScale = static_cast<float32>(windowOrNull->devicePixelRatio());
    // The Welcome and the viewport resize must supply independent scale snapshots.
    const float32 launchScale = viewportScale == 1 ? 2.0F : 1.0F;
    PlayViewportSource play;
    REQUIRE(play.Start(SOCKET_PARENT, device.Identity, 64, 48, launchScale));
    QProcess game;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE),
                       play.GetChannelAddress());
    game.setProcessEnvironment(environment);
    game.start(QStringLiteral(LUDUS_HOSTED_PRODUCER), {QStringLiteral("render")});
    REQUIRE(game.waitForStarted() == true);
    REQUIRE(AwaitCondition([&play]() { return play.GetState() == PlaySourceState::Playing; }));

    // Switch only once the game has a frame: the edit image stays until then.
    viewport.SetFrameSource(&play);
    CHECK(&viewport.GetFrameSource() == &play);
    const uint64 switched = viewport.PresentedFrames();
    REQUIRE(AwaitCondition([&]() { return viewport.PresentedFrames() >= switched + PRESENTED_FRAMES; }));
    // More frames than the game's three images: every shown image was returned to it.
    CHECK(play.GetTakenFrames() > ludus::platform::HOSTED_SURFACE_IMAGE_COUNT);
    const QImage shown = windowOrNull->grabWindow();
    REQUIRE(shown.isNull() == false);
    const QColor center = shown.pixelColor(shown.width() / 2, shown.height() / 2);
    namespace hosted_test = ludus::graphics::rhi::hosted_test;
    CHECK(std::abs(center.red() - static_cast<int32>(hosted_test::HOSTED_TEST_BYTES[0])) <= DISPLAY_TOLERANCE);
    CHECK(std::abs(center.green() - static_cast<int32>(hosted_test::HOSTED_TEST_BYTES[1])) <= DISPLAY_TOLERANCE);
    CHECK(std::abs(center.blue() - static_cast<int32>(hosted_test::HOSTED_TEST_BYTES[2])) <= DISPLAY_TOLERANCE);

    // Resizing the viewport resizes the game's window; its frames keep coming.
    viewport.resize(VIEWPORT_WIDTH + 80, VIEWPORT_HEIGHT + 40);
    const uint64 resized = viewport.PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport.PresentedFrames() >= resized + PRESENTED_FRAMES; }));

    // Back to edit: the viewport presents the preview's frames again.
    viewport.SetFrameSource(nullptr);
    CHECK(&viewport.GetFrameSource() == &preview);
    const uint64 edited = viewport.PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport.PresentedFrames() >= edited + PRESENTED_FRAMES; }));

    // Stopping closes the game's window; the game exits on its own.
    play.Stop();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitStatus() == QProcess::NormalExit);
    CHECK(game.exitCode() == 0);
    const QByteArray output = game.readAllStandardOutput();
    hosted_test::ProducerStatistics statistics;
    REQUIRE(output.size() == static_cast<qsizetype>(sizeof(statistics)));
    std::memcpy(&statistics, output.constData(), sizeof(statistics));
    CHECK(statistics.LastRenderedScale == viewportScale);
    preview.Stop();
#else
    SKIP("Needs Windows, macOS or Linux, the native GPU preview and the RHI hosted test producer");
#endif
}

#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(Q_OS_MACOS)
TEST_CASE("An imported World viewport presents Metal game frames and returns to editing",
          "[editor][play][viewport][gpu][native-hosted-first-person]")
{
    if (IsSharedDisplay() == false)
    {
        SKIP("Run with the Cocoa desktop and shared GPU viewport.");
    }
    rhi::Shutdown();
    RenderPreview preview;
    // Imported Worlds explicitly admit edit frames through LevelWorkspace.
    PreviewViewport viewport(&preview, nullptr, false);
    const QMetaObject::Connection editAdmission =
        QObject::connect(&preview, &RenderPreview::FrameReady, &viewport, &PreviewViewport::ShowFrame);
    viewport.resize(VIEWPORT_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("first-person-host");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    scene.Objects.append(PreviewObject{});
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(AwaitCondition([&viewport] { return viewport.PresentedFrames() != 0; }));
    REQUIRE(viewport.CanImportHostedImages() == true);
    // The admitted edit source must return without another ShowFrame signal.
    QObject::disconnect(editAdmission);

    QProcess game;
    RenderPanel panel;
    const PlayViewportStartResult started = panel.BeginPlayOn(viewport, preview);
    INFO(started.Reason.toStdString());
    REQUIRE(started.Address.isEmpty() == false);
    PlayViewportSource* playOrNull = panel.GetPlaySourceOrNull();
    REQUIRE(playOrNull != nullptr);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), started.Address);
    game.setProcessEnvironment(environment);

    game.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
               {QStringLiteral(LUDUS_FIRST_PERSON_FIXTURE), QStringLiteral("absent")});
    REQUIRE(AwaitCondition([&game] { return game.state() == QProcess::NotRunning; }));
    REQUIRE(game.exitCode() != 0);
    CHECK(&viewport.GetFrameSource() == &preview);
    CHECK(panel.IsShowingPlayFrames() == false);
    CHECK(playOrNull->GetTakenFrames() == 0);

    game.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
               {QStringLiteral(LUDUS_FIRST_PERSON_FIXTURE), QStringLiteral("start")});
    REQUIRE(game.waitForStarted() == true);
    const bool hasGameFrame = AwaitCondition(
        [&panel, &game] { return panel.IsShowingPlayFrames() == true || game.state() == QProcess::NotRunning; });
    const QByteArray startupOutput = game.readAllStandardOutput() + game.readAllStandardError();
    INFO(startupOutput.toStdString());
    REQUIRE(hasGameFrame == true);
    REQUIRE(panel.IsShowingPlayFrames() == true);
    CHECK(playOrNull->GetEndpoint().ShouldForwardRelativePointer() == true);
    const uint64 switched = viewport.PresentedFrames();
    const bool hasPresented = AwaitCondition([&] {
        return viewport.PresentedFrames() >= switched + PRESENTED_FRAMES || game.state() == QProcess::NotRunning;
    });
    const QByteArray frameOutput = game.readAllStandardOutput() + game.readAllStandardError();
    INFO(frameOutput.toStdString());
    REQUIRE(hasPresented == true);
    REQUIRE(viewport.PresentedFrames() >= switched + PRESENTED_FRAMES);
    CHECK(playOrNull->GetTakenFrames() > ludus::platform::HOSTED_SURFACE_IMAGE_COUNT);
    constexpr int32 RESIZE_PIXELS = 48;
    viewport.resize(VIEWPORT_WIDTH + RESIZE_PIXELS, VIEWPORT_HEIGHT + RESIZE_PIXELS);
    const uint64 resized = viewport.PresentedFrames();
    REQUIRE(AwaitCondition([&] { return viewport.PresentedFrames() >= resized + PRESENTED_FRAMES; }));
    // Return to the edit extent so a resize does not require fresh edit-frame admission after Stop.
    viewport.resize(VIEWPORT_WIDTH, VIEWPORT_HEIGHT);
    const uint64 restoredSize = viewport.PresentedFrames();
    REQUIRE(AwaitCondition([&] { return viewport.PresentedFrames() >= restoredSize + PRESENTED_FRAMES; }));
    const uint64 stopped = viewport.PresentedFrames();
    panel.EndPlay();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitStatus() == QProcess::NormalExit);
    CHECK(game.exitCode() == 0);
    CHECK(panel.IsShowingPlayFrames() == false);
    CHECK(&viewport.GetFrameSource() == &preview);
    REQUIRE(AwaitCondition([&] { return viewport.PresentedFrames() > stopped; }));
    preview.Stop();
}

// Hidden: apps/first_person_player/tests/render_logic_route_fixture.py starts it with the World route and the cooked
// graph to play, and compares the log with a relocated player's.
TEST_CASE("A hosted player runs the World route of its caller", "[.][native-hosted-render-logic]")
{
    if (IsSharedDisplay() == false)
    {
        SKIP("[capability-unavailable:surface-presentation] Run with the Cocoa desktop and shared GPU viewport.");
    }
    const QJsonObject request =
        QJsonDocument::fromJson(qEnvironmentVariable("LUDUS_HOSTED_RENDER_LOGIC").toUtf8()).object();
    if (request.isEmpty() == true)
    {
        SKIP("Run render_logic_route_fixture.py, which names the route in LUDUS_HOSTED_RENDER_LOGIC.");
    }
    QStringList arguments;
    for (const QJsonValue argument : request.value(QStringLiteral("arguments")).toArray())
    {
        arguments.append(argument.toString());
    }
    tests::PlayHostedRoute(request.value(QStringLiteral("player")).toString(),
                           arguments,
                           request.value(QStringLiteral("log")).toString());
}

void ludus::editor::tests::PlayHostedRoute(const QString& player, QStringList arguments, const QString& log)
{
    // The player's own window size, so both routes draw the same view.
    constexpr int32 PLAYER_WIDTH = 640;
    constexpr int32 PLAYER_HEIGHT = 480;
    constexpr int32 ROUTE_MILLISECONDS = 120000;
    rhi::Shutdown();
    RenderPreview preview;
    PreviewViewport viewport(&preview, nullptr, false);
    QObject::connect(&preview, &RenderPreview::FrameReady, &viewport, &PreviewViewport::ShowFrame);
    viewport.resize(PLAYER_WIDTH, PLAYER_HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("render-logic-host");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    scene.Objects.append(PreviewObject{});
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(AwaitCondition([&viewport] { return viewport.PresentedFrames() != 0; }));
    // The toolbar takes part of the viewport. Grow it until the game draws as many pixels as in its own window.
    const QSize playerSize = QSize(PLAYER_WIDTH, PLAYER_HEIGHT) * viewport.devicePixelRatioF();
    const int32 toolbarHeight =
        PLAYER_HEIGHT - qRound(viewport.GetDrawableSize().height() / viewport.devicePixelRatioF());
    viewport.resize(PLAYER_WIDTH, PLAYER_HEIGHT + toolbarHeight);
    REQUIRE(AwaitCondition([&] { return viewport.GetDrawableSize() == playerSize; }));

    RenderPanel panel;
    const PlayViewportStartResult started = panel.BeginPlayOn(viewport, preview);
    INFO(started.Reason.toStdString());
    REQUIRE(started.Address.isEmpty() == false);
    QProcess game;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), started.Address);
    game.setProcessEnvironment(environment);
    game.setProcessChannelMode(QProcess::MergedChannels);
    game.setStandardOutputFile(log);
    PlaySkyControls controls(nullptr);
    arguments.append(QStringLiteral("--sky-control"));
    arguments.append(controls.Begin(false));
    game.start(player, arguments);
    REQUIRE(game.waitForStarted() == true);
    // The player ends the route by itself. The viewport shows its frames until then.
    bool hasShownFrames = false;
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    if (hasShownFrames == false && panel.IsShowingPlayFrames() == true)
                    {
                        hasShownFrames = true;
                        controls.SetControllable(true);
                    }
                    return game.state() == QProcess::NotRunning;
                },
                ROUTE_MILLISECONDS) == true);
    CHECK(hasShownFrames == true);
    CHECK(game.exitStatus() == QProcess::NormalExit);
    CHECK(game.exitCode() == 0);
    panel.EndPlay();
    preview.Stop();
}
#endif

#if (defined(LUDUS_HOSTED_PRODUCER) || defined(LUDUS_WORLD_DEMO_PLAYER)) && LUDUS_PROFILING_ENABLED
namespace
{
QJsonObject ReadRecordedTrace(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) == true ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

/// Every GPU sample identity in a trace belongs to `recording`; returns how many there are.
int32 CountSamplesOfRecording(const QJsonObject& trace, uint64 recording, int32& outOthers)
{
    int32 count = 0;
    outOthers = 0;
    for (const QJsonValue value : trace.value(QStringLiteral("traceEvents")).toArray())
    {
        const QJsonObject event = value.toObject();
        if (event.value(QStringLiteral("name")).toString() != QStringLiteral("GPU sample identity"))
        {
            continue;
        }
        const QJsonObject arguments = event.value(QStringLiteral("args")).toObject();
        if (static_cast<uint64>(arguments.value(QStringLiteral("deviceSession")).toDouble()) == recording)
        {
            ++count;
        }
        else
        {
            ++outOthers;
        }
    }
    return count;
}

#    if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
/// The pass names of the GPU samples a trace attributes to `recording`.
QSet<QString> CollectPassNamesOfRecording(const QJsonObject& trace, uint64 recording)
{
    QSet<QString> names;
    for (const QJsonValue value : trace.value(QStringLiteral("traceEvents")).toArray())
    {
        const QJsonObject event = value.toObject();
        const QJsonObject arguments = event.value(QStringLiteral("args")).toObject();
        if (event.value(QStringLiteral("name")).toString() == QStringLiteral("GPU sample identity") &&
            static_cast<uint64>(arguments.value(QStringLiteral("deviceSession")).toDouble()) == recording)
        {
            names.insert(arguments.value(QStringLiteral("passName")).toString());
        }
    }
    return names;
}
#    endif
} // namespace
#endif

TEST_CASE("A hosted game's GPU recording names its producer across a disconnect and a reconnect",
          "[editor][play][viewport][gpu][native-hosted-frames][profiling]")
{
#if defined(LUDUS_HOSTED_PRODUCER) && LUDUS_PROFILING_ENABLED &&                                                       \
    (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    if (IsSharedDisplay() == false)
    {
        SKIP("Play in the viewport presents through the shared GPU device (run with QT_QPA_PLATFORM=cocoa on macOS, "
             "xcb or wayland on Linux, windows on Windows)");
    }
    rhi::Shutdown();
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(VIEWPORT_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("play-recording");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    scene.Objects.append(PreviewObject{});
    REQUIRE(preview.SetScene(scene) == true);
    if (preview.Start() == false)
    {
        SKIP("No shared GPU device for the viewport: " << preview.Status().toStdString());
    }
    REQUIRE(AwaitCondition([&viewport]() { return viewport.PresentedFrames() >= 1; }));
    if (viewport.CanImportHostedImages() == false)
    {
        SKIP("The viewport's device cannot import hosted images");
    }
    rhi::NativeDeviceLease lease;
    REQUIRE(preview.PinDevice(lease) == rhi::RasterStatus::Ready);
    rhi::NativeDeviceInfo device;
    REQUIRE(rhi::GetNativeDeviceInfo(lease, device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);
    namespace hosted_test = ludus::graphics::rhi::hosted_test;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    PlayViewportSource play;
    ProfilingController controller(&preview);
    const auto launch = [&](QProcess& outGame) {
        REQUIRE(play.Start(SOCKET_PARENT, device.Identity, 64, 48, 1));
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE),
                           play.GetChannelAddress());
        outGame.setProcessEnvironment(environment);
        outGame.start(QStringLiteral(LUDUS_HOSTED_PRODUCER), {QStringLiteral("record")});
        REQUIRE(outGame.waitForStarted() == true);
        REQUIRE(AwaitCondition([&play]() { return play.GetState() == PlaySourceState::Playing; }));
        viewport.SetFrameSource(&play);
        REQUIRE(controller.SetHostedTarget(&play, &play) == true);
        REQUIRE(controller.GetTargetDescription().contains(QString::number(outGame.processId())) == true);
    };

    // First game: start recording, then lose the game after a sample and before Stop.
    QProcess first;
    launch(first);
    const QString firstPath = directory.filePath(QStringLiteral("first.json"));
    const uint64 takenAtStart = play.GetTakenFrames();
    REQUIRE(controller.Start(ProfilingMode::Gpu, firstPath) == true);
    REQUIRE(AwaitCondition([&controller]() { return controller.GetRecordedSampleCount() >= 1; }));
    const HostedProducerRecord started = controller.GetHostedProducer();
    REQUIRE(started.StartFrame != 0);
    CHECK(started.ProducerName.toStdString() == hosted_test::HOSTED_TEST_PRODUCER_NAME);
    // While recording, more frames than the game's three images were shown and returned.
    REQUIRE(AwaitCondition(
        [&]() { return play.GetTakenFrames() > takenAtStart + ludus::platform::HOSTED_SURFACE_IMAGE_COUNT; }));
    const qint64 firstProcess = first.processId();
    first.kill();
    REQUIRE(first.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    REQUIRE(AwaitCondition([&controller]() { return controller.GetState() == ProfilingState::Complete; }));
    CHECK(controller.GetStatus().contains(QStringLiteral("Incomplete")) == true);
    CHECK(play.GetState() == PlaySourceState::Disconnected);
    // The edit image returns; the lost game's images are released with its session.
    viewport.SetFrameSource(nullptr);
    const uint64 edited = viewport.PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport.PresentedFrames() >= edited + PRESENTED_FRAMES; }));
    play.Stop();
    const QJsonObject firstTrace = ReadRecordedTrace(firstPath);
    REQUIRE(firstTrace.isEmpty() == false);
    const QJsonObject firstProducer = firstTrace.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(firstProducer.value(QStringLiteral("processId")).toString() == QString::number(firstProcess));
    CHECK(firstProducer.value(QStringLiteral("producerName")).toString() ==
          QString::fromUtf8(hosted_test::HOSTED_TEST_PRODUCER_NAME.data(),
                            static_cast<qsizetype>(hosted_test::HOSTED_TEST_PRODUCER_NAME.size())));
    CHECK(firstProducer.value(QStringLiteral("startFrame")).toString() == QString::number(started.StartFrame));
    CHECK(firstProducer.value(QStringLiteral("firstSampleFrame")).toString().toULongLong() >= started.StartFrame);
    CHECK(firstProducer.value(QStringLiteral("complete")).toBool() == false);
    CHECK(firstProducer.value(QStringLiteral("disconnected")).toBool() == true);
    CHECK(firstProducer.value(QStringLiteral("stopAcknowledged")).toBool() == false);
    CHECK(firstProducer.value(QStringLiteral("consumedFrames")).toString().toULongLong() >
          ludus::platform::HOSTED_SURFACE_IMAGE_COUNT);
    // Process-local clocks stay explicit: editor ticks bracket the game's acknowledgement.
    CHECK(firstProducer.value(QStringLiteral("startRequestEditorTicks")).toString().toULongLong() <=
          firstProducer.value(QStringLiteral("startReceivedEditorTicks")).toString().toULongLong());
    CHECK(firstProducer.value(QStringLiteral("startAcknowledgedGameTicks")).toString().toULongLong() != 0);
    // A device without per-pass counters records whole frames, which name no pass.
    CHECK(QJsonDocument(firstTrace).toJson().contains(hosted_test::HOSTED_TEST_PASS_NAME.data()) ==
          started.IsPassTimingSupported);
    CHECK(firstTrace.value(QStringLiteral("ludusGpuTiming"))
              .toObject()
              .value(QStringLiteral("passTimingSupported"))
              .toBool() == started.IsPassTimingSupported);
    int32 others = 0;
    CHECK(CountSamplesOfRecording(firstTrace, started.Recording, others) >= 1);
    CHECK(others == 0);

    // Second game: a new process restarts its frame numbers; only its own recording is admitted.
    QProcess second;
    launch(second);
    const QString secondPath = directory.filePath(QStringLiteral("second.json"));
    REQUIRE(controller.Start(ProfilingMode::Gpu, secondPath) == true);
    REQUIRE(AwaitCondition([&controller]() { return controller.GetRecordedSampleCount() >= 1; }));
    const HostedProducerRecord restarted = controller.GetHostedProducer();
    CHECK(restarted.Recording > started.Recording);
    controller.Stop();
    REQUIRE(AwaitCondition([&controller]() { return controller.GetState() == ProfilingState::Complete; }));
    const QJsonObject secondTrace = ReadRecordedTrace(secondPath);
    const QJsonObject secondProducer = secondTrace.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(secondProducer.value(QStringLiteral("processId")).toString() == QString::number(second.processId()));
    CHECK(secondProducer.value(QStringLiteral("complete")).toBool() == true);
    CHECK(secondProducer.value(QStringLiteral("stopAcknowledged")).toBool() == true);
    CHECK(secondProducer.value(QStringLiteral("stopFrame")).toString().toULongLong() >= restarted.StartFrame);
    CHECK(secondProducer.value(QStringLiteral("submittedFrames")).toString().toULongLong() >= 1);
    CHECK(CountSamplesOfRecording(secondTrace, restarted.Recording, others) >= 1);
    CHECK(others == 0);
    viewport.SetFrameSource(nullptr);
    play.Stop();
    REQUIRE(second.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(second.exitStatus() == QProcess::NormalExit);
    CHECK(second.exitCode() == 0);
    preview.Stop();
#else
    SKIP("Needs Windows, macOS or Linux, a profiling build, the native GPU preview and the RHI hosted test producer");
#endif
}

#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
namespace
{
#    if defined(Q_OS_MACOS)
/// macOS kVK_ANSI_D, Qt's native virtual key: the World-demo player moves right while it is held.
constexpr uint32 NATIVE_KEY_D = 0x02;
#    elif defined(Q_OS_WIN)
/// Win32 physical scan code for D.
constexpr uint32 NATIVE_KEY_D = 0x20;
#    else
/// Linux evdev KEY_D as Qt's native scan code, an XKB key code (evdev plus eight).
constexpr uint32 EVDEV_KEY_D = 32;
constexpr uint32 XKB_KEYCODE_OFFSET = 8;
constexpr uint32 NATIVE_KEY_D = EVDEV_KEY_D + XKB_KEYCODE_OFFSET;
#    endif
/// How long the journey holds D, so the player moves a visible distance.
constexpr int32 HOLD_MILLISECONDS = 600;

/// The orange player through the Renderer's display transform (docs/examples/world-demo.md).
bool IsPlayerPixel(const QColor& color)
{
    return color.red() >= 175 && color.red() <= 200 && color.green() >= 155 && color.green() <= 185 &&
           color.blue() >= 85 && color.blue() <= 118;
}
/// Mean x of the player's pixels in the viewport's current image, or a negative value when absent.
float64 GetPlayerCentroid()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() != QStringLiteral("LudusGpuViewport"))
        {
            continue;
        }
        const QImage image = static_cast<QQuickWindow*>(window)->grabWindow();
        float64 sum = 0;
        int32 count = 0;
        for (int32 y = 0; y < image.height(); ++y)
        {
            for (int32 x = 0; x < image.width(); ++x)
            {
                if (IsPlayerPixel(image.pixelColor(x, y)) == true)
                {
                    sum += x;
                    ++count;
                }
            }
        }
        return count == 0 ? -1 : sum / count;
    }
    return -1;
}
/// Send a key as the platform reports it: macOS by virtual key, X11 and Wayland by scan code.
void SendNativeKey(QWidget& inoutTarget, QEvent::Type type, int key, uint32 nativeKey, Qt::KeyboardModifiers modifiers)
{
#    if defined(Q_OS_MACOS)
    QKeyEvent event(type, key, modifiers, 0, nativeKey, 0);
#    else
    QKeyEvent event(type, key, modifiers, nativeKey, 0, 0);
#    endif
    QCoreApplication::sendEvent(&inoutTarget, &event);
}
} // namespace
#endif

TEST_CASE("Play runs the World-demo game in the World viewport, with keys, resize, Stop and a crash",
          "[editor][play][viewport][gpu][.play-native]")
{
#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    // Run it through the native display plugin.
    REQUIRE(IsSharedDisplay());
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString path =
        QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(QStringLiteral("room.world.json"));
    const std::string_view sample = ludus::world_demo::ExampleLevel();
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write(sample.data(), static_cast<int64>(sample.size())) == static_cast<int64>(sample.size()));
    }
    WorldWorkspace workspace;
    workspace.resize(1200, 850);
    workspace.show();
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Open(path));
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(AwaitCondition([&preview]() { return preview.Running() == true && preview.Frames() >= 2; }));
    // PreviewViewport has no Q_OBJECT; the bound viewport is found by its object name.
    PreviewViewport* viewport =
        static_cast<PreviewViewport*>(workspace.findChild<QWidget*>(QStringLiteral("worldViewport")));
    REQUIRE(viewport != nullptr);
    const auto startGame = [&](QProcess& inoutGame) {
        QString address;
        const PlayWindow window = workspace.PreparePlay(PlayMode::InViewport, address);
        INFO(workspace.GetPlayUnavailableText().toStdString());
        REQUIRE(window == PlayWindow::InViewport);
        REQUIRE(address.isEmpty() == false);
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), address);
        inoutGame.setProcessEnvironment(environment);
        inoutGame.start(QStringLiteral(LUDUS_WORLD_DEMO_PLAYER), {QStringLiteral("--level"), path});
        REQUIRE(inoutGame.waitForStarted() == true);
        // The viewport switches to the game at its first frame.
        REQUIRE(AwaitCondition([&]() { return &viewport->GetFrameSource() != &preview; }));
        const uint64 shown = viewport->PresentedFrames();
        REQUIRE(AwaitCondition([&]() { return viewport->PresentedFrames() >= shown + PRESENTED_FRAMES; }));
    };

    QProcess game;
    startGame(game);
    CHECK(workspace.IsPlayingInViewport());
    // The game draws its own room: the player is on screen in the game's own frame.
    const float64 before = GetPlayerCentroid();
    REQUIRE(before >= 0);

    // The viewport is the game's window: focus, then a held physical D moves the player right.
    QFocusEvent focusIn(QEvent::FocusIn, Qt::MouseFocusReason);
    QCoreApplication::sendEvent(viewport, &focusIn);
    SendNativeKey(*viewport, QEvent::KeyPress, Qt::Key_D, NATIVE_KEY_D, Qt::NoModifier);
    QTest::qWait(HOLD_MILLISECONDS);
    SendNativeKey(*viewport, QEvent::KeyRelease, Qt::Key_D, NATIVE_KEY_D, Qt::NoModifier);
    const uint64 moved = viewport->PresentedFrames();
    REQUIRE(AwaitCondition([&]() { return viewport->PresentedFrames() >= moved + PRESENTED_FRAMES; }));
    const float64 after = GetPlayerCentroid();
    CHECK(after > before);

    // Editor shortcuts do not take the game's keys while it has the keyboard.
    QKeyEvent shortcut(QEvent::ShortcutOverride, Qt::Key_S, Qt::ControlModifier);
    QCoreApplication::sendEvent(viewport, &shortcut);
    CHECK(shortcut.isAccepted());
    // Shift+F6 stays the editor's Stop shortcut.
    QKeyEvent stop(QEvent::ShortcutOverride, Qt::Key_F6, Qt::ShiftModifier);
    stop.ignore();
    QCoreApplication::sendEvent(viewport, &stop);
    CHECK_FALSE(stop.isAccepted());

    // Resizing the World viewport resizes the game's window; its frames keep coming.
    workspace.resize(1000, 700);
    const uint64 resized = viewport->PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport->PresentedFrames() >= resized + PRESENTED_FRAMES; }));

    // Stop closes the game's window like its close button; the game exits normally.
    workspace.RequestPlayClose();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitStatus() == QProcess::NormalExit);
    CHECK(game.exitCode() == 0);
    REQUIRE(AwaitCondition([&]() { return workspace.IsPlayingInViewport() == false; }));
    CHECK(&viewport->GetFrameSource() == &preview);
    const uint64 edited = viewport->PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport->PresentedFrames() >= edited + PRESENTED_FRAMES; }));

    // A crash ends Play too: the viewport edits again and the World is untouched.
    const QJsonObject draft = workspace.Document().Draft();
    QProcess crashing;
    startGame(crashing);
    crashing.kill();
    REQUIRE(crashing.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    REQUIRE(AwaitCondition([&]() { return workspace.IsPlayingInViewport() == false; }));
    CHECK(&viewport->GetFrameSource() == &preview);
    CHECK(workspace.Document().Draft() == draft);
    const uint64 recovered = viewport->PresentedFrames();
    CHECK(AwaitCondition([&]() { return viewport->PresentedFrames() >= recovered + PRESENTED_FRAMES; }));
    workspace.StopPreview();
#else
    SKIP("Needs Windows, macOS or Linux, the native GPU preview and the World-demo player");
#endif
}

TEST_CASE("A GPU recording of the World-demo game in the World viewport names its viewport passes and process",
          "[editor][play][viewport][gpu][.play-native]")
{
#if defined(LUDUS_WORLD_DEMO_PLAYER) && LUDUS_PROFILING_ENABLED &&                                                     \
    (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    // Run it through the native display plugin.
    REQUIRE(IsSharedDisplay());
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString path =
        QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(QStringLiteral("room.world.json"));
    const std::string_view sample = ludus::world_demo::ExampleLevel();
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write(sample.data(), static_cast<int64>(sample.size())) == static_cast<int64>(sample.size()));
    }
    QTemporaryDir traces;
    REQUIRE(traces.isValid());
    WorldWorkspace workspace;
    workspace.resize(1200, 850);
    workspace.show();
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Open(path));
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(AwaitCondition([&preview]() { return preview.Running() == true && preview.Frames() >= 2; }));
    // The statistics overlay arms per-pass timestamps on the editor's device. A device without
    // them, such as the hosted runners' Apple Paravirtual device, records frame timing only; the
    // game on the same GPU must report the same answer for its own device.
    // Preview frames that arm and resolve per-pass timestamps before the device's support is known.
    constexpr uint64 PASS_PROBE_FRAMES = 4;
    preview.SetStatisticsVisible(true);
    const uint64 probeFrame = preview.Frames();
    REQUIRE(AwaitCondition([&preview, probeFrame]() {
        return preview.CanProfileGpuPasses() == true || preview.Frames() >= probeFrame + PASS_PROBE_FRAMES;
    }));
    const bool canTimePasses = preview.CanProfileGpuPasses();
    preview.SetStatisticsVisible(false);
    PreviewViewport* viewport =
        static_cast<PreviewViewport*>(workspace.findChild<QWidget*>(QStringLiteral("worldViewport")));
    REQUIRE(viewport != nullptr);
    ProfilingController controller(&preview);

    QString address;
    const PlayWindow window = workspace.PreparePlay(PlayMode::InViewport, address);
    INFO(workspace.GetPlayUnavailableText().toStdString());
    REQUIRE(window == PlayWindow::InViewport);
    QProcess game;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), address);
    game.setProcessEnvironment(environment);
    game.start(QStringLiteral(LUDUS_WORLD_DEMO_PLAYER), {QStringLiteral("--level"), path});
    REQUIRE(game.waitForStarted() == true);
    REQUIRE(AwaitCondition([&]() { return &viewport->GetFrameSource() != &preview; }));
    // The main window binds the playing game as the GPU target; this test binds it the same way.
    PlayViewportSource* playOrNull = workspace.GetPlaySourceOrNull();
    REQUIRE(playOrNull != nullptr);
    REQUIRE(controller.SetHostedTarget(playOrNull, playOrNull) == true);
    CHECK(controller.GetTargetDescription().contains(QString::number(game.processId())) == true);

    // The game's viewport passes, as the Renderer's RasterViewport names them.
    const QSet<QString> expectedPasses = {
        QStringLiteral("Viewport/Scene"),
        QStringLiteral("Viewport/Composite"),
        QStringLiteral("Viewport/Present"),
    };
    const QString tracePath = traces.filePath(QStringLiteral("world-demo.json"));
    REQUIRE(controller.Start(ProfilingMode::Gpu, tracePath) == true);
    // The game's Start acknowledgement says whether its device times passes or whole frames.
    REQUIRE(AwaitCondition([&controller]() { return controller.GetHostedProducer().StartFrame != 0; }));
    const HostedProducerRecord started = controller.GetHostedProducer();
    CHECK(started.ProducerName.toStdString() == ludus::world_demo::HOSTED_PRODUCER_NAME);
    INFO("Editor device per-pass counters: " << canTimePasses << "; game device: " << started.IsPassTimingSupported);
    CHECK(started.IsPassTimingSupported == canTimePasses);
    const QString frameTimingOnly =
        QStringLiteral("Per-pass counters unavailable on the game's device; frame timing only.");
    CHECK(controller.GetStatus().contains(frameTimingOnly) == (started.IsPassTimingSupported == false));
    // Several measured frames, each with every viewport pass, or one whole-frame sample each.
    const usize samplesPerFrame = started.IsPassTimingSupported == true ? static_cast<usize>(expectedPasses.size()) : 1;
    REQUIRE(
        AwaitCondition([&]() { return controller.GetRecordedSampleCount() >= samplesPerFrame * PRESENTED_FRAMES; }));
    controller.Stop();
    REQUIRE(AwaitCondition([&controller]() { return controller.GetState() == ProfilingState::Complete; }));
    CHECK(controller.GetStatus().contains(frameTimingOnly) == (started.IsPassTimingSupported == false));

    const QJsonObject trace = ReadRecordedTrace(tracePath);
    REQUIRE(trace.isEmpty() == false);
    const QJsonObject producer = trace.value(QStringLiteral("ludusHostedProducer")).toObject();
    CHECK(producer.value(QStringLiteral("processId")).toString() == QString::number(game.processId()));
    CHECK(producer.value(QStringLiteral("producerName")).toString() ==
          QString::fromUtf8(ludus::world_demo::HOSTED_PRODUCER_NAME.data(),
                            static_cast<qsizetype>(ludus::world_demo::HOSTED_PRODUCER_NAME.size())));
    CHECK(producer.value(QStringLiteral("complete")).toBool() == true);
    CHECK(producer.value(QStringLiteral("stopAcknowledged")).toBool() == true);
    CHECK(producer.value(QStringLiteral("disconnected")).toBool() == false);
    CHECK(producer.value(QStringLiteral("acknowledgementTimedOut")).toBool() == false);
    CHECK(producer.value(QStringLiteral("stopFrame")).toString().toULongLong() >= started.StartFrame);
    CHECK(producer.value(QStringLiteral("measuredFrames")).toString().toULongLong() >= 1);
    CHECK(producer.value(QStringLiteral("deliveredSamples")).toString().toULongLong() >=
          static_cast<uint64>(samplesPerFrame));
    CHECK(producer.value(QStringLiteral("rejectedSamples")).toString() == QStringLiteral("0"));
    CHECK(producer.value(QStringLiteral("passTimingSupported")).toBool() == started.IsPassTimingSupported);
    const QJsonObject timing = trace.value(QStringLiteral("ludusGpuTiming")).toObject();
    CHECK(timing.value(QStringLiteral("passTimingSupported")).toBool() == started.IsPassTimingSupported);
    int32 others = 0;
    CHECK(CountSamplesOfRecording(trace, started.Recording, others) >= static_cast<int32>(samplesPerFrame));
    CHECK(others == 0);
    const QSet<QString> recordedPasses = CollectPassNamesOfRecording(trace, started.Recording);
    INFO("Recorded passes: " << QStringList(recordedPasses.values()).join(QStringLiteral(", ")).toStdString());
    if (started.IsPassTimingSupported == true)
    {
        CHECK(recordedPasses.contains(expectedPasses) == true);
        CHECK(timing.value(QStringLiteral("frameSampleCount")).toInt() == 0);
    }
    else
    {
        // Without per-pass counters every sample is a whole frame that names no pass.
        CHECK(recordedPasses == QSet<QString>{QString()});
        CHECK(timing.value(QStringLiteral("passSampleCount")).toInt() == 0);
        CHECK(timing.value(QStringLiteral("frameSampleCount")).toInt() >= static_cast<int32>(PRESENTED_FRAMES));
    }

    // Recording leaves Play untouched: Stop still closes the game normally.
    workspace.RequestPlayClose();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitStatus() == QProcess::NormalExit);
    CHECK(game.exitCode() == 0);
    REQUIRE(AwaitCondition([&]() { return workspace.IsPlayingInViewport() == false; }));
    workspace.StopPreview();
#else
    SKIP("Needs Windows, macOS or Linux, a profiling build, the native GPU preview and the World-demo player");
#endif
}
