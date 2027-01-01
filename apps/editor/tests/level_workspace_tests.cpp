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
                           {QStringLiteral("polygons"), QJsonArray{QJsonValue(QJsonArray{0, 1, 2, 3})}}};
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

TEST_CASE("Pending scene import requires a matching frame before publishing its catalog",
          "[editor][level][pending-frame]")
{
    using namespace ludus::foundation;
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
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
    const ViewportEnvironmentGuard environmentGuard;
#    if defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
    {
        SKIP("macOS presents only through the Metal-shared device (run with QT_QPA_PLATFORM=cocoa)");
    }
#    endif
    qputenv("LUDUS_EDITOR_VIEWPORT", QByteArrayLiteral("offscreen"));
    REQUIRE(PreviewViewport::CanPresent() == true);

    const auto writeTriangleMesh = [](const QString& path, float64 offsetX) {
        QFile file(path);
        const QByteArray contents = QStringLiteral("v %1 -1 0\nv %2 -1 0\nv %3 1 0\nf 1 2 3\n")
                                        .arg(offsetX - 0.5)
                                        .arg(offsetX + 0.5)
                                        .arg(offsetX)
                                        .toUtf8();
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
    };
    const auto readFile = [](const QString& path) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) == false)
        {
            return QByteArray{};
        }
        return file.readAll();
    };
    const auto waitFor = [](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(5);
        }
        return isReady();
    };
    const auto makeCurrentIdentity = [](const RenderPreview& preview) {
        return PreviewFrameIdentity
        {
            .ValidationRequest = preview.GetActiveValidationRequest(),
            .WorldRevision = preview.GetWorldRevision(),
            .DeviceSerial = preview.GetDeviceSerial(),
            .SceneIdentity = preview.Scene().Identity,
        };
    };

    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString sourceA = QDir(directory.path()).filePath(QStringLiteral("scene_a.obj"));
    const QString sourceB = QDir(directory.path()).filePath(QStringLiteral("scene_b.obj"));
    const QString levelPath = QDir(root).filePath(QStringLiteral("scenes/main.lulevel"));
    const QString catalogPath = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    REQUIRE(QDir().mkpath(QDir(root).filePath(QStringLiteral("scenes"))) == true);
    REQUIRE(writeTriangleMesh(sourceA, -1.0) == true);
    REQUIRE(writeTriangleMesh(sourceB, 1.0) == true);

    LevelWorkspace workspace(SceneTools());
    workspace.resize(640, 480);
    workspace.show();
    workspace.SetProject(root, 1);
    RenderPreview& preview = workspace.GetRenderPreview();
    preview.UseProjectGraph();
    // A shared native device attaches after the wait begins, and the preview ignores frames sent before that.
    const auto canAcceptFrame = [&]() { return workspace.IsAwaitingViewport() == true && preview.HasDevice() == true; };
    REQUIRE(workspace.Create(levelPath) == true);
    REQUIRE(workspace.Save() == true);
    Drain(workspace);

    QSignalSpy finished(&workspace, &LevelWorkspace::OperationFinished);
    REQUIRE(workspace.Import(sourceA) == true);
    REQUIRE(waitFor(canAcceptFrame) == true);
    const PreviewFrameIdentity frameA = makeCurrentIdentity(preview);
    preview.NotifyProjectFrame(frameA);
    REQUIRE(waitFor([&]() { return workspace.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);

    const QJsonObject documentA = workspace.Document();
    const QByteArray catalogA = readFile(catalogPath);
    const QByteArray identityA = workspace.GetPresentedScene().Identity;
    const QJsonObject presentedLevelA = workspace.GetPresentedLevel();
    REQUIRE(catalogA.isEmpty() == false);
    REQUIRE(identityA.isEmpty() == false);

    // 1. Stale A frame (both direct FrameReady and NotifyProjectFrame) cannot authorize distinct B.
    finished.clear();
    REQUIRE(workspace.Import(sourceB) == true);
    REQUIRE(waitFor(canAcceptFrame) == true);
    const PreviewFrameIdentity frameBAttempt1 = makeCurrentIdentity(preview);
    REQUIRE(frameBAttempt1.ValidationRequest != 0);
    REQUIRE(frameBAttempt1.SceneIdentity != identityA);

    Q_EMIT preview.FrameReady();
    preview.NotifyProjectFrame(frameA);
    QTest::qWait(50);
    CHECK(workspace.IsAwaitingViewport() == true);
    CHECK(workspace.Busy() == true);
    CHECK(finished.isEmpty() == true);
    CHECK(workspace.Document() == documentA);
    CHECK(readFile(catalogPath) == catalogA);
    CHECK(workspace.GetPresentedScene().Identity == identityA);
    CHECK(workspace.GetPresentedLevel() == presentedLevelA);

    // 2. Cancel B, reopen the same B source, and verify delayed completion from attempt 1 cannot authorize attempt 2.
    workspace.CancelOperation();
    REQUIRE(waitFor([&]() { return workspace.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == false);
    CHECK(workspace.Document() == documentA);
    CHECK(readFile(catalogPath) == catalogA);
    CHECK(workspace.GetPresentedScene().Identity == identityA);

    finished.clear();
    REQUIRE(workspace.Import(sourceB) == true);
    REQUIRE(waitFor(canAcceptFrame) == true);
    const PreviewFrameIdentity frameBAttempt2 = makeCurrentIdentity(preview);
    REQUIRE(frameBAttempt2.ValidationRequest != frameBAttempt1.ValidationRequest);
    preview.NotifyProjectFrame(frameBAttempt1);
    Q_EMIT preview.FrameReady();
    QTest::qWait(50);
    CHECK(workspace.IsAwaitingViewport() == true);
    CHECK(workspace.Busy() == true);
    CHECK(finished.isEmpty() == true);
    CHECK(workspace.Document() == documentA);
    CHECK(readFile(catalogPath) == catalogA);
    CHECK(workspace.GetPresentedScene().Identity == identityA);

    // 3. Reject attempt 2 via failure, then retry successfully and commit once only on attempt 3's match.
    Q_EMIT preview.Failed(QStringLiteral("Injected candidate viewport failure"));
    REQUIRE(waitFor([&]() { return workspace.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == false);
    CHECK(workspace.Document() == documentA);
    CHECK(readFile(catalogPath) == catalogA);
    CHECK(workspace.GetPresentedScene().Identity == identityA);

    finished.clear();
    REQUIRE(workspace.Import(sourceB) == true);
    REQUIRE(waitFor(canAcceptFrame) == true);
    const PreviewFrameIdentity frameBAttempt3 = makeCurrentIdentity(preview);
    REQUIRE(frameBAttempt3.ValidationRequest != frameBAttempt2.ValidationRequest);
    preview.NotifyProjectFrame(frameBAttempt2);
    CHECK(workspace.IsAwaitingViewport() == true);
    CHECK(finished.isEmpty() == true);

    preview.NotifyProjectFrame(frameBAttempt3);
    REQUIRE(waitFor([&]() { return workspace.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);
    CHECK(workspace.Document() != documentA);
    CHECK(readFile(catalogPath) != catalogA);
    CHECK(workspace.GetPresentedScene().Identity != identityA);

    // 4. Identical-frame reuse: assembling the active document commits immediately without awaiting a new frame.
    finished.clear();
    REQUIRE(preview.FrameAvailable() == true);
    REQUIRE(workspace.Assemble(workspace.Document()) == true);
    REQUIRE(waitFor([&]() { return workspace.Busy() == false; }) == true);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);
    CHECK(workspace.IsAwaitingViewport() == false);

    workspace.StopPreview();
}

TEST_CASE("Explicit no-presentation viewport commits an import without waiting for a frame",
          "[editor][level][pending-frame]")
{
    using namespace ludus::foundation;
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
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
    const ViewportEnvironmentGuard environmentGuard;
    qunsetenv("LUDUS_EDITOR_VIEWPORT");
    if (QGuiApplication::platformName() != QStringLiteral("offscreen") || PreviewViewport::CanPresent() == true)
    {
        SKIP("Explicit no-presentation check runs under QT_QPA_PLATFORM=offscreen without LUDUS_EDITOR_VIEWPORT");
    }

    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString source = QDir(directory.path()).filePath(QStringLiteral("scene.obj"));
    const QString levelPath = QDir(root).filePath(QStringLiteral("scenes/main.lulevel"));
    const QString catalogPath = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    REQUIRE(QDir().mkpath(QDir(root).filePath(QStringLiteral("scenes"))) == true);
    QFile meshFile(source);
    const QByteArray contents = QByteArrayLiteral("v -1 -1 0\nv 1 -1 0\nv 0 1 0\nf 1 2 3\n");
    REQUIRE(meshFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(meshFile.write(contents) == contents.size());
    meshFile.close();

    LevelWorkspace workspace(SceneTools());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(levelPath) == true);
    REQUIRE(workspace.Save() == true);
    Drain(workspace);

    QSignalSpy finished(&workspace, &LevelWorkspace::OperationFinished);
    REQUIRE(workspace.Import(source) == true);
    QElapsedTimer timer;
    timer.start();
    while (workspace.Busy() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(5);
    }
    REQUIRE(workspace.Busy() == false);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);
    CHECK(workspace.IsAwaitingViewport() == false);
    CHECK(QFileInfo::exists(catalogPath) == true);
    const QLabel* messageOrNull = workspace.GetViewport().findChild<QLabel*>(QStringLiteral("emptyWorldView"));
    REQUIRE(messageOrNull != nullptr);
    CHECK(messageOrNull->text().contains(QStringLiteral("cannot show the GPU viewport here")) == true);
}

TEST_CASE("Native built-in import commits only after the pending scene frame completes",
          "[editor][level][pending-frame][gpu]")
{
    using namespace ludus::foundation;
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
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
    const ViewportEnvironmentGuard environmentGuard;
#    if defined(Q_OS_MACOS)
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
    {
        SKIP("macOS presents only through the Metal-shared device (run with QT_QPA_PLATFORM=cocoa)");
    }
#    endif
    qputenv("LUDUS_EDITOR_VIEWPORT", QByteArrayLiteral("offscreen"));
    REQUIRE(PreviewViewport::CanPresent() == true);

    const auto writeTriangleMesh = [](const QString& path, float64 offsetX) {
        QFile file(path);
        const QByteArray contents = QStringLiteral("v %1 -1 0\nv %2 -1 0\nv %3 1 0\nf 1 2 3\n")
                                        .arg(offsetX - 0.5)
                                        .arg(offsetX + 0.5)
                                        .arg(offsetX)
                                        .toUtf8();
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
    };
    const auto readFile = [](const QString& path) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) == false)
        {
            return QByteArray{};
        }
        return file.readAll();
    };

    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    const QString sourceA = QDir(directory.path()).filePath(QStringLiteral("native_a.obj"));
    const QString sourceB = QDir(directory.path()).filePath(QStringLiteral("native_b.obj"));
    const QString levelPath = QDir(root).filePath(QStringLiteral("scenes/main.lulevel"));
    const QString catalogPath = QDir(root).filePath(QStringLiteral("assets/catalog.json"));
    REQUIRE(QDir().mkpath(QDir(root).filePath(QStringLiteral("scenes"))) == true);
    REQUIRE(writeTriangleMesh(sourceA, -1.0) == true);
    REQUIRE(writeTriangleMesh(sourceB, 1.0) == true);

    LevelWorkspace workspace(SceneTools());
    workspace.resize(640, 480);
    workspace.show();
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(levelPath) == true);
    REQUIRE(workspace.Save() == true);
    Drain(workspace);

    QSignalSpy finished(&workspace, &LevelWorkspace::OperationFinished);
    REQUIRE(workspace.Import(sourceA) == true);
    QElapsedTimer timer;
    timer.start();
    while (workspace.Busy() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(5);
    }
    REQUIRE(workspace.Busy() == false);
    REQUIRE(finished.size() == 1);
    REQUIRE(finished.at(0).at(0).toBool() == true);
    const QByteArray catalogA = readFile(catalogPath);
    const QByteArray identityA = workspace.GetPresentedScene().Identity;
    REQUIRE(catalogA.isEmpty() == false);
    REQUIRE(identityA.isEmpty() == false);

    // Emit a stale FrameReady during PreviewStarting for B; only B's real built-in frame commits B.
    finished.clear();
    const QMetaObject::Connection staleEmit =
        QObject::connect(&workspace, &LevelWorkspace::PreviewStarting, &workspace, [&workspace]() {
            QTimer::singleShot(0, &workspace, [&workspace]() {
                if (workspace.IsAwaitingViewport() == true)
                {
                    Q_EMIT workspace.GetRenderPreview().FrameReady();
                }
            });
        });
    REQUIRE(workspace.Import(sourceB) == true);
    timer.restart();
    while (workspace.Busy() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(5);
    }
    QObject::disconnect(staleEmit);
    REQUIRE(workspace.Busy() == false);
    REQUIRE(finished.size() == 1);
    CHECK(finished.at(0).at(0).toBool() == true);
    CHECK(readFile(catalogPath) != catalogA);
    CHECK(workspace.GetPresentedScene().Identity != identityA);
    CHECK(workspace.GetRenderPreview().GetCompletedFrameIdentity().SceneIdentity ==
          workspace.GetPresentedScene().Identity);
    workspace.StopPreview();
}
#endif

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
TEST_CASE("Identical content waits when the completed frame is of another scene", "[editor][level][pending-frame][gpu]")
{
    ludus::graphics::rhi::Shutdown();
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("offscreen"));
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(root) == true);
    const QString source = WriteQuadSource(QDir(directory.path()), QStringLiteral("quad"), 1);
    LevelWorkspace scene(SceneTools());
    scene.SetProject(root, 1);
    RenderPreview& preview = scene.GetRenderPreview();
    // This test is the delegated graph producer, so it decides when a frame completes.
    preview.UseProjectGraph();
    const auto notifyFrame = [&preview]() {
        const PreviewFrameIdentity frame
        {
            .ValidationRequest = preview.GetActiveValidationRequest(),
            .WorldRevision = preview.GetWorldRevision(),
            .DeviceSerial = preview.GetDeviceSerial(),
            .SceneIdentity = preview.Scene().Identity,
        };
        preview.NotifyProjectFrame(frame);
    };
    const auto awaitOutcome = [&scene]() {
        return QTest::qWaitFor([&scene]() { return scene.IsAwaitingViewport() == true || scene.Busy() == false; },
                               VIEWPORT_TIMEOUT_MILLISECONDS);
    };
    REQUIRE(scene.Create(QDir(root).filePath(QStringLiteral("scenes/main.lulevel"))) == true);
    REQUIRE(scene.Import(source) == true);
    REQUIRE(awaitOutcome() == true);
    if (preview.GetDeviceSerial() == 0)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    REQUIRE(scene.IsAwaitingViewport() == true);
    notifyFrame();
    REQUIRE(QTest::qWaitFor([&scene]() { return scene.Busy() == false; }, VIEWPORT_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(scene.Document().value(QStringLiteral("objects")).toArray().size() == 1);

    // The scene returned, but the last completed frame drew the detour.
    const RenderScene accepted = preview.Scene();
    RenderScene detour = accepted;
    detour.Identity = QByteArrayLiteral("detour");
    REQUIRE(preview.SetScene(detour) == true);
    notifyFrame();
    REQUIRE(preview.SetScene(accepted) == true);
    REQUIRE(preview.FrameAvailable() == true);
    REQUIRE(preview.HasCurrentSceneFrame() == false);
    REQUIRE(scene.Assemble(scene.Document()) == true);
    REQUIRE(awaitOutcome() == true);
    REQUIRE(scene.IsAwaitingViewport() == true);
    notifyFrame();
    CHECK(QTest::qWaitFor([&scene]() { return scene.Busy() == false; }, VIEWPORT_TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.HasCurrentSceneFrame() == true);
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
    const uint64 firstRevision = preview.GetWorldRevision();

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
    QVector<uint64> completedRevisions;
    uint32 overtakenFrames = 0;
    // Connected after the workspace, so this observes the state it left behind.
    QObject::connect(&preview, &RenderPreview::FrameReady, &scene, [&]() {
        completedRevisions.append(preview.GetCompletedFrameIdentity().WorldRevision);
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
    REQUIRE(completedRevisions.contains(firstRevision) == true);
    CHECK(readImage() == firstImage);
    CHECK(awaitResult() == true);
    CHECK(completedRevisions.contains(preview.GetWorldRevision()) == true);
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
#endif
