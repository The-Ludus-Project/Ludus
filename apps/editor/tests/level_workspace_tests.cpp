#include "entropy_fixture.h"
#include "internal/editor_identity.h"
#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "scene_fixture.h"
#include "viewport_fixture.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMetaObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QVector>
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/renderer_workspace.h"
#    include "internal/world_graph_view.h"
#    include <QQuickWindow>
#endif

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
namespace
{
ToolingPaths SceneTools()
{
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    return tools;
}
void Drain(LevelWorkspace& workspace)
{
    QElapsedTimer timer;
    timer.start();
    while (workspace.CanSave() == false && timer.elapsed() < 10000)
    {
        QTest::qWait(10);
    }
    REQUIRE(workspace.CanSave());
}
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
constexpr ludus::foundation::int32 VIEWPORT_TIMEOUT_MILLISECONDS = 30000;

/// Write a scene source of one quad facing its camera, centred at x, and return its path.
QString WriteQuadSource(const QDir& directory, const QString& name, ludus::foundation::float64 centreX)
{
    const auto corner = [centreX](ludus::foundation::float64 x, ludus::foundation::float64 y) {
        return QJsonArray{centreX + x, y, 0};
    };
    const QJsonObject quad{{QStringLiteral("name"), name},
                           {QStringLiteral("material"), QStringLiteral("Matte")},
                           {QStringLiteral("positions"),
                            QJsonArray{corner(-0.5, -0.5), corner(0.5, -0.5), corner(0.5, 0.5), corner(-0.5, 0.5)}},
                           {QStringLiteral("polygons"), QJsonArray{QJsonArray{0, 1, 2, 3}}}};
    const QJsonObject source{{QStringLiteral("version"), 1},
                             {QStringLiteral("name"), name},
                             {QStringLiteral("camera"),
                              QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 4}},
                                          {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                                          {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                                          {QStringLiteral("vertical_fov_degrees"), 50}}},
                             {QStringLiteral("materials"),
                              QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("Matte")},
                                                     {QStringLiteral("model"), QStringLiteral("diffuse")},
                                                     {QStringLiteral("base_color"), QJsonArray{0.8, 0.8, 0.8}}}}},
                             {QStringLiteral("objects"), QJsonArray{quad}}};
    const QString folder = directory.filePath(name);
    REQUIRE(QDir().mkpath(folder) == true);
    const QString path = QDir(folder).filePath(name + QStringLiteral(".luscene.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    // The scene importer reads the format token before the rest of the object.
    const QByteArray bytes =
        QByteArrayLiteral(R"({"format":"ludus.scene",)") + QJsonDocument(source).toJson(QJsonDocument::Compact).mid(1);
    REQUIRE(file.write(bytes) == bytes.size());
    return path;
}

QByteArray ReadCatalog(const QString& root)
{
    QFile file(QDir(root).filePath(QStringLiteral("assets/catalog.json")));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}
#endif
} // namespace
TEST_CASE("3D level workflow saves and opens a fresh scene without an authoring schema", "[editor][level]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto path = QDir(directory.path()).filePath(QStringLiteral("scenes/test.lulevel"));
    LevelWorkspace workspace(SceneTools());
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Create(path));
    REQUIRE(workspace.Dirty());
    REQUIRE(workspace.Save());
    Drain(workspace);
    REQUIRE_FALSE(workspace.Dirty());
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    const auto saved = file.readAll();
    const auto value = QJsonDocument::fromJson(saved).object();
    REQUIRE(value.value(QStringLiteral("objects")).toArray().isEmpty());
    LevelWorkspace reopened(SceneTools());
    reopened.SetProject(directory.path(), 2);
    REQUIRE(reopened.Open(path));
    Drain(reopened);
    REQUIRE(reopened.Document() == value);
    REQUIRE_FALSE(reopened.Dirty());
    REQUIRE_FALSE(QFileInfo::exists(QDir(directory.path()).filePath(QStringLiteral("authoring/world.schema.json"))));
}
TEST_CASE("unsupported scene import and saved-file conflicts retain the active scene", "[editor][level]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto path = QDir(directory.path()).filePath(QStringLiteral("scene.lulevel"));
    LevelWorkspace workspace(SceneTools());
    workspace.SetProject(directory.path(), 1);
    REQUIRE(workspace.Create(path));
    REQUIRE(workspace.Save());
    Drain(workspace);
    const auto original = workspace.Document();
    REQUIRE(workspace.Import(directory.path()));
    Drain(workspace);
    REQUIRE(workspace.Document() == original);
    REQUIRE_FALSE(workspace.Dirty());
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write("external edit") == 13);
    file.close();
    REQUIRE(workspace.Save());
    Drain(workspace);
    REQUIRE(workspace.Document() == original);
    REQUIRE(file.open(QIODevice::ReadOnly));
    REQUIRE(file.readAll() == QByteArray("external edit"));
}
TEST_CASE("new 3D level IDs come from FoundationIdentity and fail without entropy", "[editor][level][identity]")
{
    namespace fixture = ludus::editor::tests;
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("scenes/test.lulevel"));
    LevelWorkspace workspace(SceneTools());
    workspace.SetProject(directory.path(), 1);
    workspace.SetEntropySource(fixture::MakeUnavailableEntropySource());
    CHECK_FALSE(workspace.Create(path));
    CHECK(workspace.StatusText() == DescribeEntropyUnavailable());
    CHECK(workspace.Document().isEmpty());
    CHECK_FALSE(workspace.Dirty());
    workspace.SetEntropySource(fixture::MakeFixedEntropySource());
    REQUIRE(workspace.Create(path));
    CHECK(workspace.Document().value(QStringLiteral("id")) == QJsonValue(QLatin1String(fixture::FIXED_UUID_TEXT)));
    CHECK(workspace.Dirty());
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("Delegated graph failures finish scene opening and permit a raster retry",
          "[.level-native][editor][level][world-graph]")
{
    using namespace ludus::foundation;
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString source = QDir(directory.path()).filePath(QStringLiteral("source"));
    const QString relative = QStringLiteral("scenes/main.lulevel");
    REQUIRE(ludus::editor::tests::CreateFixtureSource(source) == true);
    QString error;
    REQUIRE(ludus::editor::tests::PrepareImportedLevel(root, relative, source, error) == true);
    RendererWorkspace renderer({});
    renderer.SetProject(root, 1);
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    PreviewViewport& viewport = scene.GetViewport();
    viewport.UseProjectGraph(renderer);
    WorldGraphView* graphViewOrNull = viewport.findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    renderer.SetPreviewSource(&scene.GetRenderPreview());
    scene.resize(1000, 700);
    scene.show();
    const QString problem = QStringLiteral("RenderGraphSchema: missing required output flag");
    QSignalSpy finished(&scene, &LevelWorkspace::OperationFinished);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            renderer.ServicePreview();
        }
        return isReady();
    };
    const auto readPresentedImage = [graphViewOrNull]() -> QImage {
        if (graphViewOrNull->GetImage().isNull() == false)
        {
            return graphViewOrNull->GetImage();
        }
        // Direct presentation has no CPU fallback image: inspect the actual Qt GPU framebuffer.
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport"))
            {
                return static_cast<QQuickWindow*>(window)->grabWindow();
            }
        }
        return {};
    };
    QImage previousImage;
    uint64 previousSerial = 0;
    QJsonObject previousDocument;
    QMetaObject::Connection failureConnection;
    SECTION("failure before the candidate starts")
    {
        scene.GetRenderPreview().SetProjectGraphProblem(problem);
    }
    SECTION("failure while waiting for the first frame")
    {
        // Scene preparation can reuse an already admitted device; inject at the operation boundary.
        failureConnection = QObject::connect(&scene, &LevelWorkspace::PreviewStarting, &scene, [&]() {
            QTimer::singleShot(0, &scene, [&]() { scene.GetRenderPreview().SetProjectGraphProblem(problem); });
        });
    }
    SECTION("failure retains the last presented scene")
    {
        REQUIRE(renderer.BuildAndPreview() == true);
        REQUIRE(scene.Open(QDir(root).filePath(relative)) == true);
        REQUIRE(waitFor([&]() { return scene.Busy() == false; }) == true);
        REQUIRE(scene.GetRenderPreview().Frames() != 0);
        REQUIRE(waitFor([&]() { return viewport.HasRetainedGraphFrame() == true && viewport.PresentedFrames() > 0; }) ==
                true);
        // A presented frame ends the preparation notice, which would otherwise stay over the held image.
        REQUIRE(waitFor([&]() {
                    return viewport.GetShaderStatusText().contains(QStringLiteral("Preparing")) == false;
                }) == true);
        previousImage = readPresentedImage();
        previousSerial = viewport.GetPresentedGraphFrameSerial();
        REQUIRE(previousImage.isNull() == false);
        previousDocument = scene.Document();
        QJsonObject replacement = previousDocument;
        QJsonObject camera = replacement.value(QStringLiteral("camera")).toObject();
        camera.insert(QStringLiteral("fov"), 0.5);
        replacement.insert(QStringLiteral("camera"), camera);
        QFile file(QDir(root).filePath(relative));
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        const QByteArray bytes = QJsonDocument(replacement).toJson();
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        scene.GetRenderPreview().SetProjectGraphProblem(problem);
        finished.clear();
    }
    REQUIRE(scene.Open(QDir(root).filePath(relative)) == true);
    REQUIRE(waitFor([&]() { return scene.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == false);
    CHECK(scene.StatusText().contains(problem) == true);
    CHECK(scene.Document() == previousDocument);
    if (previousImage.isNull() == false)
    {
        // WorldWorkspace forwards the failed operation's diagnostic through this production path.
        scene.ShowSceneFailure(problem);
        CHECK(viewport.HasRetainedGraphFrame() == true);
        CHECK(viewport.GetPresentedGraphFrameSerial() == previousSerial);
        CHECK(readPresentedImage() == previousImage);
    }
    QObject::disconnect(failureConnection);
    scene.GetRenderPreview().SetProjectGraphProblem({});
    const uint64 beforeRepair = viewport.PresentedFrames();
    REQUIRE(renderer.BuildAndPreview() == true);
    finished.clear();
    REQUIRE(scene.Open(QDir(root).filePath(relative)) == true);
    REQUIRE(waitFor([&]() { return scene.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);
    CHECK(scene.GetRenderPreview().Frames() != 0);
    REQUIRE(waitFor([&]() {
                return viewport.PresentedFrames() > beforeRepair && viewport.HasRetainedGraphFrame() == true;
            }) == true);
    CHECK(viewport.HasRetainedGraphFrame() == true);
    CHECK(readPresentedImage().isNull() == false);
    scene.StopPreview();
    renderer.SetPreviewSource(nullptr);
}

TEST_CASE("saved cooked level renders after moving the project and removing source inputs", "[.level-native]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const auto source = QDir(directory.path()).filePath(QStringLiteral("external"));
    const auto tools = SceneTools();
    REQUIRE(ludus::editor::tests::CreateFixtureSource(source));
    QString error;
    INFO(error.toStdString());
    REQUIRE(ludus::editor::tests::PrepareImportedLevel(root, QStringLiteral("scenes/main.lulevel"), source, error));
    REQUIRE(QDir(source).removeRecursively());
    const auto moved = QDir(directory.path()).filePath(QStringLiteral("moved"));
    REQUIRE(QDir().rename(root, moved));
    LevelWorkspace workspace(tools);
    workspace.resize(1000, 700);
    workspace.show();
    workspace.SetProject(moved, 1);
    REQUIRE(workspace.Open(QDir(moved).filePath(QStringLiteral("scenes/main.lulevel"))));
    Drain(workspace);
    REQUIRE(workspace.Document().value(QStringLiteral("objects")).toArray().size() == 1);
    QWidget* viewport = workspace.findChild<QWidget*>(QStringLiteral("levelViewport"));
    REQUIRE(viewport != nullptr);
    QTest::qWait(100);
    CHECK(static_cast<PreviewViewport*>(viewport)->PresentedFrames() > 0);
    QImage image;
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            image = static_cast<QQuickWindow*>(window)->grabWindow();
        }
    }
    REQUIRE_FALSE(image.isNull());
    bool hasEmission = false;
    for (ludus::foundation::int32 y = 0; y < image.height(); ++y)
    {
        for (ludus::foundation::int32 x = 0; x < image.width(); ++x)
        {
            hasEmission = hasEmission || qRed(image.pixel(x, y)) > 0;
        }
    }
    CHECK(hasEmission);
    const QJsonObject document = workspace.Document();
    QComboBox* shading = viewport->findChild<QComboBox*>(QStringLiteral("viewportShading"));
    REQUIRE(shading != nullptr);
    CHECK(shading->currentIndex() == 0);
    const PreviewViewport* gpuViewport = static_cast<PreviewViewport*>(viewport);
    const ludus::foundation::uint64 targetFrames = gpuViewport->PresentedFrames() + 2;
    shading->setCurrentIndex(2);
    QElapsedTimer timer;
    timer.start();
    while (gpuViewport->PresentedFrames() < targetFrames && timer.elapsed() < 10000)
    {
        QTest::qWait(20);
    }
    REQUIRE(gpuViewport->PresentedFrames() >= targetFrames);
    QImage litImage;
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            litImage = static_cast<QQuickWindow*>(window)->grabWindow();
        }
    }
    REQUIRE_FALSE(litImage.isNull());
    CHECK(litImage != image);
    CHECK(workspace.Document() == document);
    CHECK(workspace.Navigation().value(QStringLiteral("shading")).toString() == QStringLiteral("lit"));
    workspace.StopPreview();
}
#endif

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("A viewport device that cannot start names its cause in the scene publication failure",
          "[editor][level][viewport]")
{
    using namespace ludus::foundation;
    constexpr int32 TIMEOUT_MILLISECONDS = 10000;
    /// Restores LUDUS_EDITOR_VIEWPORT when the test ends.
    struct ViewportEnvironmentGuard final
    {
        QByteArray Previous = qgetenv("LUDUS_EDITOR_VIEWPORT");
        ~ViewportEnvironmentGuard()
        {
            if (Previous.isEmpty() == true)
            {
                qunsetenv("LUDUS_EDITOR_VIEWPORT");
            }
            else
            {
                qputenv("LUDUS_EDITOR_VIEWPORT", Previous);
            }
        }
    };
    const ViewportEnvironmentGuard guard;
#    if defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
    {
        SKIP("macOS presents only through the Metal-shared device (run with QT_QPA_PLATFORM=cocoa)");
    }
#    elif defined(Q_OS_WIN)
    qunsetenv("LUDUS_EDITOR_VIEWPORT"); // Use the native Windows surface for the injected failure.
#    else
    // Readback presentation reaches the same first-frame wait without a display.
    qputenv("LUDUS_EDITOR_VIEWPORT", QByteArrayLiteral("offscreen"));
#    endif
    REQUIRE(PreviewViewport::CanPresent() == true);
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString source = QDir(directory.path()).filePath(QStringLiteral("source"));
    const QString relative = QStringLiteral("scenes/main.lulevel");
    REQUIRE(ludus::editor::tests::CreateFixtureSource(source) == true);
    QString error;
    REQUIRE(ludus::editor::tests::PrepareImportedLevel(root, relative, source, error) == true);
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    scene.resize(1000, 700);
    scene.show();
    RenderPreview& preview = scene.GetRenderPreview();
    PreviewViewport& viewport = scene.GetViewport();
    // Stand in for the browser viewport when neither WebGPU nor WebGL 2 starts: it reports the final
    // failure synchronously, inside RenderPreview::Start, while the publication waits for a first frame.
    const QString cause = QStringLiteral("The 3D viewport is unavailable: neither WebGPU (not provided by this "
                                         "browser) nor WebGL 2 (not provided by this browser) could start in this "
                                         "browser. World edits remain available. Turn on hardware acceleration.");
    REQUIRE(QObject::disconnect(&preview, &RenderPreview::DeviceRequested, &viewport, nullptr) == true);
    const QMetaObject::Connection unavailable =
        QObject::connect(&preview, &RenderPreview::DeviceRequested, &scene, [&]() {
            preview.ReportBrowserUnavailable(cause);
        });
    QSignalSpy finished(&scene, &LevelWorkspace::OperationFinished);
    REQUIRE(scene.Open(QDir(root).filePath(relative)) == true);
    QElapsedTimer timer;
    timer.start();
    while (scene.Busy() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
    }
    REQUIRE(scene.Busy() == false);
    // Settle deferred stop checks; a second rollback would replace the cause with an empty status.
    QTest::qWait(50);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == false);
    CHECK(scene.StatusText() == cause + QStringLiteral(" Previous scene and level retained."));
    // WorldWorkspace forwards the failed operation's status to the viewport through this path.
    scene.ShowSceneFailure(scene.StatusText());
    const QLabel* messageOrNull = viewport.findChild<QLabel*>(QStringLiteral("emptyWorldView"));
    REQUIRE(messageOrNull != nullptr);
    CHECK(messageOrNull->text().contains(cause) == true);
    QObject::disconnect(unavailable);
    scene.StopPreview();
}
#endif

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("staircase2 imports, saves and renders from a moved project without its source", "[editor][staircase2]")
{
    const auto reference = qEnvironmentVariable("LUDUS_STAGE5_REFERENCE_SOURCE");
    if (reference.isEmpty())
    {
        SUCCEED("Set LUDUS_STAGE5_REFERENCE_SOURCE to run the supplied-scene acceptance test.");
        return;
    }
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const auto source = QDir(directory.path()).filePath(QStringLiteral("external"));
    REQUIRE(QDir().mkpath(root));
    const auto tools = SceneTools();
    REQUIRE(ludus::editor::tests::CopyTree(reference, source));
    LevelWorkspace workspace(tools);
    workspace.SetProject(root, 1);
    const auto path = QDir(root).filePath(QStringLiteral("scenes/main.lulevel"));
    REQUIRE(workspace.Create(path));
    REQUIRE(workspace.Import(source));
    Drain(workspace);
    REQUIRE(workspace.Dirty());
    const auto original = workspace.Document();
    REQUIRE(original.value(QStringLiteral("objects")).toArray().size() == 21);
    REQUIRE(workspace.Save());
    Drain(workspace);
    REQUIRE_FALSE(workspace.Dirty());
    workspace.StopPreview();
    REQUIRE(QDir(source).removeRecursively());
    const auto moved = QDir(directory.path()).filePath(QStringLiteral("moved"));
    REQUIRE(QDir().rename(root, moved));
    LevelWorkspace reopened(tools);
    reopened.resize(1000, 700);
    reopened.show();
    reopened.SetProject(moved, 2);
    REQUIRE(reopened.Open(QDir(moved).filePath(QStringLiteral("scenes/main.lulevel"))));
    Drain(reopened);
    REQUIRE(reopened.Document() == original);
    QWidget* viewport = reopened.findChild<QWidget*>(QStringLiteral("levelViewport"));
    REQUIRE(viewport != nullptr);
    QTest::qWait(100);
    CHECK(static_cast<PreviewViewport*>(viewport)->PresentedFrames() > 0);
    const QString output = qEnvironmentVariable("LUDUS_STAGE5_REFERENCE_IMAGE");
    if (output.isEmpty() == false)
    {
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport"))
            {
                REQUIRE(static_cast<QQuickWindow*>(window)->grabWindow().save(output));
            }
        }
    }
    reopened.StopPreview();
}
#endif

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
TEST_CASE("Import commits only on a completed frame of its own candidate", "[editor][level][viewport][gpu]")
{
    using namespace ludus::foundation;
    ludus::graphics::rhi::Shutdown();
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("offscreen"));
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(root) == true);
    const QString firstSource = WriteQuadSource(QDir(directory.path()), QStringLiteral("first"), -1);
    const QString secondSource = WriteQuadSource(QDir(directory.path()), QStringLiteral("second"), 1);
    const QString path = QDir(root).filePath(QStringLiteral("scenes/main.lulevel"));
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    RenderPreview& preview = scene.GetRenderPreview();
    // This test is the delegated graph producer, so it decides which extraction completes and when.
    preview.UseProjectGraph();
    QSignalSpy finished(&scene, &LevelWorkspace::OperationFinished);
    const auto awaitViewport = [&scene]() {
        return QTest::qWaitFor([&scene]() { return scene.IsAwaitingViewport() || scene.Busy() == false; },
                               VIEWPORT_TIMEOUT_MILLISECONDS) == true &&
               scene.IsAwaitingViewport() == true;
    };
    const auto awaitResult = [&scene, &finished]() {
        REQUIRE(QTest::qWaitFor([&scene]() { return scene.Busy() == false; }, VIEWPORT_TIMEOUT_MILLISECONDS) == true);
        REQUIRE(finished.size() == 1);
        return finished.takeFirst().at(0).toBool();
    };
    REQUIRE(scene.Create(path) == true);
    REQUIRE(scene.Import(firstSource) == true);
    const bool isFirstAwaiting = awaitViewport();
    if (preview.GetDeviceSerial() == 0)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    INFO(scene.StatusText().toStdString());
    REQUIRE(isFirstAwaiting == true);
    const uint64 firstSerial = preview.GetSceneSerial();
    preview.NotifyProjectFrame(firstSerial);
    REQUIRE(awaitResult() == true);
    const QJsonObject firstDocument = scene.Document();
    const QByteArray firstCatalog = ReadCatalog(root);
    const QByteArray firstIdentity = scene.GetPresentedScene().Identity;
    REQUIRE(firstDocument.value(QStringLiteral("objects")).toArray().size() == 1);
    REQUIRE(firstIdentity.isEmpty() == false);
    const auto checkFirstRetained = [&]() {
        CHECK(finished.isEmpty() == true);
        CHECK(scene.Document() == firstDocument);
        CHECK(ReadCatalog(root) == firstCatalog);
        CHECK(scene.GetPresentedScene().Identity == firstIdentity);
    };
    const auto checkStillAwaiting = [&]() {
        CHECK(scene.IsAwaitingViewport() == true);
        CHECK(scene.CanCancel() == true);
        checkFirstRetained();
    };

    // The first scene's frame finishes after the candidate was requested; then the author cancels.
    REQUIRE(scene.Import(secondSource) == true);
    REQUIRE(awaitViewport() == true);
    const uint64 cancelledSerial = preview.GetSceneSerial();
    REQUIRE(cancelledSerial != firstSerial);
    preview.NotifyProjectFrame(firstSerial);
    checkStillAwaiting();
    scene.CancelOperation();
    CHECK(awaitResult() == false);
    checkFirstRetained();
    CHECK(preview.Scene().Identity == firstIdentity);
    preview.NotifyProjectFrame(cancelledSerial);
    checkFirstRetained();
    CHECK(scene.Busy() == false);

    // The same source again, with both earlier frames delivered late; then its renderer fails.
    REQUIRE(scene.Import(secondSource) == true);
    REQUIRE(awaitViewport() == true);
    const uint64 failedSerial = preview.GetSceneSerial();
    preview.NotifyProjectFrame(cancelledSerial);
    checkStillAwaiting();
    preview.NotifyProjectFrame(firstSerial);
    checkStillAwaiting();
    const QString problem = QStringLiteral("The candidate's graph failed.");
    preview.SetProjectGraphProblem(problem);
    CHECK(awaitResult() == false);
    CHECK(scene.StatusText().contains(problem) == true);
    checkFirstRetained();
    preview.SetProjectGraphProblem({});

    // The retry commits once, on its own frame only.
    REQUIRE(scene.Import(secondSource) == true);
    REQUIRE(awaitViewport() == true);
    const uint64 acceptedSerial = preview.GetSceneSerial();
    for (const uint64 staleSerial : {firstSerial, cancelledSerial, failedSerial})
    {
        REQUIRE(staleSerial != acceptedSerial);
        preview.NotifyProjectFrame(staleSerial);
        checkStillAwaiting();
    }
    preview.NotifyProjectFrame(acceptedSerial);
    CHECK(scene.IsAwaitingViewport() == false);
    // Repeated and late frames during catalog publication add no second commit.
    preview.NotifyProjectFrame(acceptedSerial);
    preview.NotifyProjectFrame(firstSerial);
    CHECK(awaitResult() == true);
    preview.NotifyProjectFrame(acceptedSerial);
    QTest::qWait(50);
    CHECK(finished.isEmpty() == true);
    const QJsonObject secondDocument = scene.Document();
    CHECK(secondDocument.value(QStringLiteral("objects")).toArray().size() == 2);
    CHECK(ReadCatalog(root) != firstCatalog);
    CHECK(scene.GetPresentedScene().Identity == preview.Scene().Identity);
    CHECK(preview.GetSceneSerial() == acceptedSerial);

    // An identical scene reuses its completed frame without waiting for another one.
    REQUIRE(scene.Save() == true);
    REQUIRE(awaitResult() == true);
    const RenderScene accepted = preview.Scene();
    REQUIRE(scene.Open(path) == true);
    CHECK(awaitResult() == true);
    CHECK(preview.GetSceneSerial() == acceptedSerial);

    // The scene returned, but the last completed frame is of another one: identical content must wait.
    RenderScene detour = accepted;
    detour.Identity = QByteArrayLiteral("detour");
    REQUIRE(preview.SetScene(detour) == true);
    preview.NotifyProjectFrame(preview.GetSceneSerial());
    REQUIRE(preview.SetScene(accepted) == true);
    REQUIRE(preview.FrameAvailable() == true);
    REQUIRE(scene.Open(path) == true);
    REQUIRE(awaitViewport() == true);
    preview.NotifyProjectFrame(acceptedSerial);
    CHECK(scene.IsAwaitingViewport() == true);
    preview.NotifyProjectFrame(preview.GetSceneSerial());
    CHECK(awaitResult() == true);
    CHECK(scene.Document() == secondDocument);
    scene.StopPreview();
}

TEST_CASE("Import holds the previous image while a frame of that scene finishes late", "[editor][level][viewport][gpu]")
{
    using namespace ludus::foundation;
    ludus::graphics::rhi::Shutdown();
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("offscreen"));
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(root) == true);
    const QString firstSource = WriteQuadSource(QDir(directory.path()), QStringLiteral("first"), -1);
    const QString secondSource = WriteQuadSource(QDir(directory.path()), QStringLiteral("second"), 1);
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    scene.resize(1000, 700);
    scene.show();
    RenderPreview& preview = scene.GetRenderPreview();
    PreviewViewport& viewport = scene.GetViewport();
    QSignalSpy finished(&scene, &LevelWorkspace::OperationFinished);
    const auto awaitResult = [&scene, &finished]() {
        REQUIRE(QTest::qWaitFor([&scene]() { return scene.Busy() == false; }, VIEWPORT_TIMEOUT_MILLISECONDS) == true);
        REQUIRE(finished.size() == 1);
        return finished.takeFirst().at(0).toBool();
    };
    const auto awaitPresentation = [&viewport]() {
        const uint64 presented = viewport.PresentedFrames();
        return QTest::qWaitFor([&viewport, presented]() { return viewport.PresentedFrames() > presented; },
                               VIEWPORT_TIMEOUT_MILLISECONDS);
    };
    const auto readImage = [&viewport]() {
        QWidget* canvasOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
        REQUIRE(canvasOrNull != nullptr);
        return canvasOrNull->grab().toImage();
    };
    REQUIRE(scene.Create(QDir(root).filePath(QStringLiteral("scenes/main.lulevel"))) == true);
    REQUIRE(scene.Import(firstSource) == true);
    const bool isFirstAccepted = awaitResult();
    if (preview.GetDeviceSerial() == 0)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    INFO(scene.StatusText().toStdString());
    REQUIRE(isFirstAccepted == true);
    REQUIRE(awaitPresentation() == true);
    const QImage firstImage = readImage();
    const QJsonObject firstDocument = scene.Document();
    const QByteArray firstCatalog = ReadCatalog(root);
    const uint64 firstSerial = preview.GetSceneSerial();

    // PreviewStarting is the last moment before the candidate replaces the scene. Leave a frame of the
    // first scene in flight there; only a later Tick can observe its completion.
    bool hasFrameInFlight = false;
    QObject::connect(&scene, &LevelWorkspace::PreviewStarting, &scene, [&preview, &hasFrameInFlight]() {
        const uint64 next = preview.GetNextProfileFrameId();
        QElapsedTimer timer;
        timer.start();
        while (preview.GetNextProfileFrameId() == next && timer.elapsed() < VIEWPORT_TIMEOUT_MILLISECONDS)
        {
            // Without the event loop the viewport cannot return images, so release a finished one here.
            ludus::graphics::renderer::ViewportFrame frame;
            ludus::graphics::renderer::ViewportImage image;
            if (preview.TakeFrame(frame, image) == true)
            {
                preview.ReleaseFrame(frame);
            }
            preview.Tick();
        }
        hasFrameInFlight = preview.GetNextProfileFrameId() != next;
    });
    QVector<uint64> completedSerials;
    uint32 overtakenFrames = 0;
    // Connected after the workspace, so this observes the state it left behind.
    QObject::connect(&preview, &RenderPreview::FrameReady, &scene, [&]() {
        completedSerials.append(preview.GetCompletedSceneSerial());
        if (preview.HasCurrentSceneFrame() == false)
        {
            ++overtakenFrames;
            CHECK(scene.IsAwaitingViewport() == true);
            CHECK(scene.Document() == firstDocument);
            CHECK(ReadCatalog(root) == firstCatalog);
            CHECK(readImage() == firstImage);
        }
    });
    REQUIRE(scene.Import(secondSource) == true);
    REQUIRE(QTest::qWaitFor([&]() { return overtakenFrames != 0 || scene.Busy() == false; },
                            VIEWPORT_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(hasFrameInFlight == true);
    REQUIRE(completedSerials.contains(firstSerial) == true);
    CHECK(readImage() == firstImage);
    CHECK(awaitResult() == true);
    CHECK(completedSerials.contains(preview.GetSceneSerial()) == true);
    CHECK(scene.Document().value(QStringLiteral("objects")).toArray().size() == 2);
    CHECK(ReadCatalog(root) != firstCatalog);
    REQUIRE(awaitPresentation() == true);
    const QImage secondImage = readImage();
    CHECK(secondImage != firstImage);
    const QString captureDirectory = qEnvironmentVariable("LUDUS_EDITOR_IMPORT_FRAME_CAPTURE");
    if (captureDirectory.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(captureDirectory) == true);
        CHECK(firstImage.save(QDir(captureDirectory).filePath(QStringLiteral("import-held-first.png"))) == true);
        CHECK(secondImage.save(QDir(captureDirectory).filePath(QStringLiteral("import-committed-second.png"))) == true);
    }
    scene.StopPreview();
}

TEST_CASE("Import commits without a frame when the viewport cannot present", "[editor][level][viewport]")
{
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("disabled"));
    REQUIRE(PreviewViewport::CanPresent() == false);
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(root) == true);
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    QSignalSpy finished(&scene, &LevelWorkspace::OperationFinished);
    QSignalSpy frames(&scene.GetRenderPreview(), &RenderPreview::FrameReady);
    REQUIRE(scene.Create(QDir(root).filePath(QStringLiteral("scenes/main.lulevel"))) == true);
    REQUIRE(scene.Import(WriteQuadSource(QDir(directory.path()), QStringLiteral("only"), 0)) == true);
    REQUIRE(QTest::qWaitFor([&scene]() { return scene.Busy() == false; }, VIEWPORT_TIMEOUT_MILLISECONDS) == true);
    INFO(scene.StatusText().toStdString());
    REQUIRE(finished.size() == 1);
    CHECK(finished.first().at(0).toBool() == true);
    CHECK(frames.isEmpty() == true);
    CHECK(scene.Document().value(QStringLiteral("objects")).toArray().size() == 1);
    CHECK(ReadCatalog(root).isEmpty() == false);
}
#endif
