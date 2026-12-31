// The render-script journey of issue 3894 on a real device: a graph made from a shipped template, driven by a script
// through live edits, a shader failure, World A to B to A, two viewports and hidden overlays. The provider is the real
// Luau worker when this build has one (LUDUS_BUILD_RENDER_SCRIPTS), otherwise the stand-in of render_script_fixture.h.
#include "internal/code_editor.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_script_actions.h"
#include "internal/render_script_panel.h"
#include "internal/renderer_workspace.h"
#include "internal/world_graph_view.h"
#include "internal/world_workspace.h"
#include "render_script_fixture.h"

#if defined(LUDUS_EDITOR_WORLD_DEMO)
#    include "internal/level.h"
#endif

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QQuickWindow>
#include <QScopedPointer>
#include <QTimer>
#include <cstdio>
#include <string_view>

namespace ludus::editor
{
#if defined(LUDUS_EDITOR_WORLD_DEMO) && defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;

/// A cold shader build plus pipeline preparation on a loaded host.
constexpr int64 JOURNEY_WAIT_MILLISECONDS = 300000;
/// Longer than the live-build delay, so a queued build starts before the preview counts as settled.
constexpr int64 QUIET_MILLISECONDS = 1000;
constexpr int32 SAMPLE_STEP_PIXELS = 4;
const QString ROOT = QStringLiteral("main.lurender.json");
const QString SCRIPT = QStringLiteral("tonemap_exposure");
const QString TONEMAP = QStringLiteral("tonemap");
const QString COLOR_SHADER = QStringLiteral("main_shaders/color.lusl");

[[nodiscard]] float64 GetMeanLuminance(const QImage& image)
{
    float64 sum = 0;
    int64 count = 0;
    for (int32 y = 0; y < image.height(); y += SAMPLE_STEP_PIXELS)
    {
        for (int32 x = 0; x < image.width(); x += SAMPLE_STEP_PIXELS)
        {
            sum += static_cast<float64>(image.pixelColor(x, y).lightnessF());
            ++count;
        }
    }
    return count == 0 ? 0.0 : sum / static_cast<float64>(count);
}

[[nodiscard]] QByteArray MakeExposureBody(int32 exposure)
{
    return QStringLiteral("--!strict\napi.WriteFloat32(1, %1)\n").arg(exposure).toUtf8();
}

/// Keep a frame beside the evidence when LUDUS_RENDER_SCRIPT_EVIDENCE names a folder.
void KeepEvidence(const QString& name, const QImage& image)
{
    const QString folder = qEnvironmentVariable("LUDUS_RENDER_SCRIPT_EVIDENCE");
    if (folder.isEmpty() == false)
    {
        REQUIRE(image.save(QDir(folder).filePath(name + QStringLiteral(".png"))) == true);
    }
}
} // namespace

TEST_CASE("A project script drives a template graph live through edits, failures and World switches",
          "[.render-script-journey]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    QScopedPointer<StandInProvider> standInOrNull;
    ToolingPaths tooling = GetRealTooling();
    if (qEnvironmentVariableIsEmpty("LUDUS_RENDER_SCRIPT_WORKER") == true)
    {
        standInOrNull.reset(new StandInProvider());
        tooling = standInOrNull->GetTooling();
    }
    std::fprintf(stdout, "Provider: %s\n", standInOrNull.isNull() == true ? "Luau worker" : "stand-in");
    QTemporaryDir folder;
    const QDir project(QFileInfo(folder.path()).canonicalFilePath());
    const std::string_view room = world_demo::ExampleLevel();
    const QByteArray roomBytes(room.data(), static_cast<qsizetype>(room.size()));
    WriteFixture(project.filePath(WORLD_A), roomBytes);
    WriteFixture(project.filePath(WORLD_B), roomBytes);

    RendererWorkspace renderer(tooling);
    WorldWorkspace world(tooling, nullptr);
    renderer.SetProject(project.path(), 1);
    renderer.SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                               .filePath(QStringLiteral("helper")),
                           QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc"));
    world.UseProjectGraph(renderer);
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &renderer, [&]() {
        renderer.SetPreviewSource(&world.GetRenderPreview());
    });
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    world.SetProject(project.path(), 1);
    world.resize(1000, 700);
    world.show();
    renderer.resize(1200, 800);
    renderer.show();

    const auto waitFor = [&renderer](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < JOURNEY_WAIT_MILLISECONDS)
        {
            QTest::qWait(1);
            renderer.ServicePreview();
        }
        return isReady();
    };

    // 1. Template: a new graph from the shipped raster starter draws World A.
    REQUIRE(renderer.CreateGraph(QStringLiteral("Main"), QStringLiteral("raster")) == true);
    const bool isGraphBuilt =
        waitFor([&]() { return renderer.IsJobActive() == false && renderer.IsUsingDefaultRenderer() == false; });
    INFO(renderer.GetStatusText().toStdString());
    REQUIRE(isGraphBuilt == true);
    REQUIRE(world.Open(project.filePath(WORLD_A)) == true);
    world.ResumePreview();
    RenderGraphPreview& graph = *renderer.GetPreviewOrNull();
    RenderScriptController& scripts = renderer.GetRenderScripts();
    const bool isDrawing = waitFor([&]() {
        return renderer.GetLastResult().IsSuccessful == true && graph.HasGpuFrame() == true &&
               graph.GetActivePackagePath() == renderer.GetRuntimePackagePath() &&
               scripts.GetContext().IsDrawing == true;
    });
    INFO(renderer.GetStatusText().toStdString());
    INFO(renderer.GetRenderProblem().toStdString());
    INFO(graph.GetStatus().toStdString());
    REQUIRE(isDrawing == true);
    CHECK(scripts.GetContext().Target == GraphBindingScope{GraphBindingTarget::World, WORLD_A});

    PreviewViewport* viewportOrNull = world.findChild<PreviewViewport*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportOrNull != nullptr);
    // Builds, compiling candidates, open renders and queued revisions have all stayed finished for a while.
    const auto settle = [&]() {
        QElapsedTimer quiet;
        quiet.start();
        return waitFor([&]() {
            if (renderer.IsJobActive() == true || graph.HasPendingWork() == true ||
                (graph.HasGpuFrame() == true &&
                 viewportOrNull->GetPresentedGraphFrameSerial() < graph.GetDisplayFrames().GetLatestSerial()))
            {
                quiet.restart();
            }
            return quiet.elapsed() >= QUIET_MILLISECONDS;
        });
    };
    // Measure the settled image. A World switch can recreate the window, so look it up every time.
    const auto capture = [&](const QString& name) {
        REQUIRE(settle() == true);
        QQuickWindow* windowOrNull = nullptr;
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
            {
                windowOrNull = qobject_cast<QQuickWindow*>(window);
            }
        }
        REQUIRE(windowOrNull != nullptr);
        const QImage image = windowOrNull->grabWindow();
        REQUIRE(image.isNull() == false);
        KeepEvidence(name, image);
        const float64 luminance = GetMeanLuminance(image);
        std::fprintf(stdout, "%-28s mean luminance %.4f\n", qPrintable(name), luminance);
        return luminance;
    };
    const auto getValue = [&scripts]() {
        const RenderScriptValue* valueOrNull =
            scripts.FindValueOrNull(QStringLiteral("Main/tonemap"), QStringLiteral("exposure"));
        return valueOrNull == nullptr ? 0.0 : valueOrNull->Value;
    };
    const auto isLiveAt = [&](float64 value) {
        return getValue() == value && FindRow(scripts, SCRIPT).Report.State == RenderScriptState::Live;
    };
    const float64 authored = capture(QStringLiteral("1-template"));

    // 2. Add from the canvas with Properties hidden.
    QWidget* propertiesOrNull = renderer.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    REQUIRE(renderer.SelectNode(ROOT, QStringLiteral("Default"), TONEMAP) == true);
    RenderGraphCanvas& canvas = renderer.GetCanvas();
    QTimer::singleShot(0, &canvas, [&canvas]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* addOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderScriptAddAction"));
        REQUIRE(addOrNull != nullptr);
        QTimer::singleShot(0, &canvas, []() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QPushButton* acceptOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("renderScriptAccept"));
            REQUIRE(acceptOrNull != nullptr);
            REQUIRE(QTest::qWaitFor([acceptOrNull]() { return acceptOrNull->isEnabled(); },
                                    CHECK_TIMEOUT_MILLISECONDS) == true);
            acceptOrNull->click();
            REQUIRE(dialogOrNull->isVisible() == false);
        });
        menuOrNull->close();
        addOrNull->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(TONEMAP) + QPointF(20, 10));
    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &menuEvent);
    REQUIRE(waitFor([&]() { return isLiveAt(1); }) == true);
    REQUIRE(renderer.Save() == true);
    // Adding edits the graph's saved endpoints, so let the build it started finish before counting builds.
    REQUIRE(settle() == true);
    REQUIRE(isLiveAt(1) == true);
    CHECK(renderer.GetLastResult().IsSuccessful == true);

    // 3. Live edit: the image follows the body while the package, generation and build count stay.
    QByteArray submittedPackage;
    QObject::connect(&graph,
                     &RenderGraphPreview::SubmissionRecorded,
                     &renderer,
                     [&submittedPackage](const QByteArray& identity) { submittedPackage = identity; });
    world.GetRenderPreview().Orbit(-1, 0);
    REQUIRE(waitFor([&]() { return submittedPackage.isEmpty() == false; }) == true);
    REQUIRE(settle() == true);
    const QByteArray package = submittedPackage;
    const uint64 generation = graph.GetPresentedGeneration();
    const uint64 revision = renderer.GetDocument().GetRevision();
    int32 jobCount = 0;
    QObject::connect(&renderer, &RendererWorkspace::JobFinished, &renderer, [&jobCount]() { ++jobCount; });
    renderer.ShowScriptsView(SCRIPT);
    RenderScriptPanel* panelOrNull = renderer.findChild<RenderScriptPanel*>(QStringLiteral("renderScriptsPanel"));
    REQUIRE(panelOrNull != nullptr);
    const auto type = [panelOrNull](const QByteArray& text) {
        CodeEditor& editor = panelOrNull->GetEditor();
        editor.selectAll();
        editor.insertPlainText(QString::fromUtf8(text));
    };
    QElapsedTimer latency;
    latency.start();
    type(MakeExposureBody(4));
    REQUIRE(waitFor([&]() { return isLiveAt(4); }) == true);
    std::fprintf(stdout, "Body edit to live value: %lld ms\n", static_cast<long long>(latency.elapsed()));
    const float64 bright = capture(QStringLiteral("2-live-edit"));
    CHECK(bright > authored);
    CHECK(submittedPackage == package);
    CHECK(graph.GetPresentedGeneration() == generation);
    CHECK(renderer.GetDocument().GetRevision() == revision);
    CHECK(jobCount == 0);

    // Rerun: an unrelated camera move asks the script again and keeps its value.
    const uint32 runs = FindRow(scripts, SCRIPT).Report.Runs;
    world.GetRenderPreview().Orbit(20, 0);
    REQUIRE(waitFor([&]() { return FindRow(scripts, SCRIPT).Report.Runs > runs && isLiveAt(4); }) == true);

    const bool isProbingBefore = qEnvironmentVariableIsSet("PROBE_BEFORE");
    const auto report = [&](const char* label) {
        QWidget* noticeOrNull = viewportOrNull->findChild<QWidget*>(QStringLiteral("viewportRenderRecovery"));
        std::fprintf(stdout,
                     "PROBE %s: value %.1f revision %llu generation %llu frame %llu/%llu pending %d viewport %dx%d "
                     "notice %d %dx%d status [%s] problem [%s]\n",
                     label,
                     getValue(),
                     static_cast<unsigned long long>(graph.GetPresentedRevision()),
                     static_cast<unsigned long long>(graph.GetPresentedGeneration()),
                     static_cast<unsigned long long>(viewportOrNull->GetPresentedGraphFrameSerial()),
                     static_cast<unsigned long long>(graph.GetDisplayFrames().GetLatestSerial()),
                     graph.HasPendingWork() == true ? 1 : 0,
                     viewportOrNull->width(),
                     viewportOrNull->height(),
                     noticeOrNull != nullptr && noticeOrNull->isVisible() == true ? 1 : 0,
                     noticeOrNull != nullptr ? noticeOrNull->width() : 0,
                     noticeOrNull != nullptr ? noticeOrNull->height() : 0,
                     qPrintable(graph.GetStatus()),
                     qPrintable(renderer.GetRenderProblem()));
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport"))
            {
                std::fprintf(stdout,
                             "PROBE   window %dx%d exposed %d\n",
                             window->width(),
                             window->height(),
                             window->isExposed() == true ? 1 : 0);
            }
        }
        std::fflush(stdout);
    };
    if (isProbingBefore == true)
    {
        static_cast<void>(capture(QStringLiteral("2b-moved-camera-at-4")));
        report("moved camera, exposure 4");
    }
    // 4. A body that does not compile keeps the accepted version; repair it in place.
    type("--!strict\nlocal broken = \n");
    REQUIRE(waitFor([&]() { return FindRow(scripts, SCRIPT).Report.State == RenderScriptState::Problem; }) == true);
    CHECK(getValue() == 4.0);
    type(MakeExposureBody(4));
    REQUIRE(waitFor([&]() { return isLiveAt(4); }) == true);

    // 5. A failing shader build keeps the last graph and its script value, and the script still edits live.
    const QByteArray shader = renderer.GetDocument().GetDraft(COLOR_SHADER);
    REQUIRE(shader.isEmpty() == false);
    REQUIRE(renderer.GetDocument().SetText(COLOR_SHADER, shader + "\nnot a shader\n") == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE(waitFor([&]() { return jobCount > 0 && renderer.IsJobActive() == false; }) == true);
    CHECK(renderer.GetLastResult().IsSuccessful == false);
    CHECK(submittedPackage == package);
    CHECK(graph.GetPresentedGeneration() == generation);
    if (isProbingBefore == true)
    {
        static_cast<void>(capture(QStringLiteral("2c-failed-build-at-4")));
        report("failed build, exposure 4");
    }
    report("before exposure 2");
    type(MakeExposureBody(2));
    REQUIRE(waitFor([&]() { return isLiveAt(2); }) == true);
    report("exposure 2 live, not settled");
    const float64 middle = capture(QStringLiteral("3-shader-failure"));
    report("exposure 2 settled");
    {
        // The Editor widgets around the viewport, with the GPU window's image drawn where that window is.
        QImage picture = world.grab().toImage();
        QPainter painter(&picture);
        for (QWindow* window : QGuiApplication::allWindows())
        {
            QQuickWindow* gpuOrNull = qobject_cast<QQuickWindow*>(window);
            if (gpuOrNull != nullptr && window->objectName() == QStringLiteral("LudusGpuViewport") &&
                window->isExposed() == true)
            {
                painter.drawImage(QRect(world.mapFromGlobal(window->mapToGlobal(QPoint(0, 0))), window->size()),
                                  gpuOrNull->grabWindow());
            }
        }
        painter.end();
        KeepEvidence(QStringLiteral("editor-after-failed-build"), picture);
    }
    static_cast<void>(waitFor([timer = [] {
        QElapsedTimer started;
        started.start();
        return started;
    }()]() { return timer.elapsed() > 5000; }));
    static_cast<void>(capture(QStringLiteral("3b-five-seconds-later")));
    report("five seconds later");
    type(MakeExposureBody(1));
    static_cast<void>(waitFor([&]() { return isLiveAt(1); }));
    static_cast<void>(capture(QStringLiteral("3c-exposure-1")));
    report("exposure 1");
    type(MakeExposureBody(4));
    static_cast<void>(waitFor([&]() { return isLiveAt(4); }));
    static_cast<void>(capture(QStringLiteral("3d-exposure-4")));
    report("exposure 4");
    type(MakeExposureBody(2));
    static_cast<void>(waitFor([&]() { return isLiveAt(2); }));
    static_cast<void>(capture(QStringLiteral("3e-exposure-2-again")));
    report("exposure 2 again");
    if (QWidget* noticeOrNull = viewportOrNull->findChild<QWidget*>(QStringLiteral("viewportRenderRecovery"));
        noticeOrNull != nullptr)
    {
        const bool wasVisible = noticeOrNull->isVisible();
        noticeOrNull->hide();
        static_cast<void>(capture(QStringLiteral("3f-notice-hidden")));
        report("notice hidden");
        noticeOrNull->setVisible(wasVisible);
    }
    CHECK(middle > authored);
    CHECK(middle < bright);
    REQUIRE(renderer.GetDocument().SetText(COLOR_SHADER, shader) == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE(waitFor([&]() {
                return renderer.IsJobActive() == false && renderer.GetLastResult().IsSuccessful == true && isLiveAt(2);
            }) == true);

    // 6. World A to B to A: the script is limited to A, so B draws the authored value and A starts again.
    REQUIRE(renderer.Save() == true);
    const uint64 beforeSwitch = graph.GetPresentedRevision();
    REQUIRE(world.Open(project.filePath(WORLD_B)) == true);
    world.ResumePreview();
    REQUIRE(waitFor([&]() {
                return FindRow(scripts, SCRIPT).Report.State == RenderScriptState::Inactive && getValue() == 0.0 &&
                       graph.HasGpuFrame() == true;
            }) == true);
    CHECK(scripts.GetContext().Target.Path == WORLD_B);
    REQUIRE(waitFor([&]() { return graph.GetPresentedRevision() > beforeSwitch; }) == true);
    CHECK(capture(QStringLiteral("4-world-b")) < middle);
    REQUIRE(world.Open(project.filePath(WORLD_A)) == true);
    world.ResumePreview();
    const bool isBack = waitFor([&]() { return isLiveAt(2); });
    const RenderScriptRow returned = FindRow(scripts, SCRIPT);
    INFO(DescribeRenderScriptState(returned.Report.State).toStdString()
         << ": " << returned.Report.Message.toStdString());
    INFO("value " << getValue() << ", runs " << returned.Report.Runs << ", target "
                  << scripts.GetContext().Target.Path.toStdString() << ", drawing " << scripts.GetContext().IsDrawing);
    REQUIRE(isBack == true);

    // 7. Hidden overlays and a hidden Scripts view leave the script running.
    world.GetRenderPreview().SetStatisticsVisible(false);
    renderer.hide();
    const uint32 hiddenRuns = FindRow(scripts, SCRIPT).Report.Runs;
    world.GetRenderPreview().Orbit(-20, 0);
    REQUIRE(waitFor([&]() { return FindRow(scripts, SCRIPT).Report.Runs > hiddenRuns && isLiveAt(2); }) == true);
    capture(QStringLiteral("5-hidden-overlays"));

    // 8. Two viewports show one rendered graph: a move asks the script once, not once per viewport. One GPU window owns
    // the shared device, so views of one graph share its readback image.
    graph.SetDirectPresentation(false);
    WorldGraphView second(renderer, nullptr);
    second.resize(480, 320);
    second.show();
    world.GetRenderPreview().Orbit(5, 0);
    REQUIRE(waitFor([&]() { return second.GetPresentedFrames() > 0 && isLiveAt(2); }) == true);
    REQUIRE(settle() == true);
    const uint64 firstFrames = viewportOrNull->PresentedFrames();
    const uint64 secondFrames = second.GetPresentedFrames();
    const uint32 sharedRuns = FindRow(scripts, SCRIPT).Report.Runs;
    world.GetRenderPreview().Orbit(10, 0);
    REQUIRE(waitFor([&]() {
                return viewportOrNull->PresentedFrames() > firstFrames && second.GetPresentedFrames() > secondFrames &&
                       FindRow(scripts, SCRIPT).Report.Runs > sharedRuns && isLiveAt(2);
            }) == true);
    REQUIRE(settle() == true);
    CHECK(FindRow(scripts, SCRIPT).Report.Runs == sharedRuns + 1);
    second.hide();
    world.StopPreview();
    renderer.SetPreviewSource(nullptr);
}
#endif
} // namespace ludus::editor
