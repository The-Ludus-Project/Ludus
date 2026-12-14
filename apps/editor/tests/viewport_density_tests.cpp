// Report-only native experiment for #1497. Keep all sizing overrides in this test:
// the viewport still presents through its normal Qt window and shared GPU device.
#include "editor_default_graph.h"
#include "internal/graph_display_frames.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_size.h"
#include "viewport_fixture.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/rhi.h>

#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;
namespace format = ludus::content::render_graph_format;
namespace raster = ludus::render_graph_packages::editor_default_graph;

constexpr QSize LOGICAL(960, 540);
constexpr int32 TIMEOUT_MS = 120000;
constexpr int32 FRAME_TIMEOUT_MS = 20000;
constexpr int32 WARMUP = 4;
constexpr int32 FRAMES = 12;
constexpr int32 SLOW_WARMUP = 2;
constexpr int32 SLOW_FRAMES = 4;
constexpr int32 FRAME_BUDGET_MS = 33;
constexpr int32 STEP_MS = 16;
constexpr int32 DRAG_STEPS = 60;
constexpr int32 PAUSE_MS = 300;
constexpr int32 HEADROOM_FRAMES = 8;

QQuickWindow* FindWindowOrNull()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            return qobject_cast<QQuickWindow*>(window);
        }
    }
    return nullptr;
}

// For the unmodified 1:1 raster graph both targets follow RenderSize and
// there is no upscale pass. Feed the resolved 1/2 extent to that same runtime.
QSize ResolveHalf(const QSize& native)
{
    format::Resource target = raster::RESOURCES[0];
    REQUIRE(target.ViewNumerator == 1);
    REQUIRE(target.ViewDenominator == 1);
    target.ViewDenominator = 2;
    format::Resource resolved{};
    REQUIRE(renderer::ResolveRenderGraphResource(target,
                                                 static_cast<uint32>(native.width()),
                                                 static_cast<uint32>(native.height()),
                                                 resolved) == rhi::RasterStatus::Ready);
    return {static_cast<int32>(resolved.Width), static_cast<int32>(resolved.Height)};
}

struct Trial final
{
    RenderPreview& Source;
    PreviewViewport& Viewport;
    RenderGraphPreview& Graph;
    QQuickWindow& Window;
    QTextStream& Output;
    QDir Directory;
    QSize Native;
    QJsonObject Navigation;
    QList<uint64> Samples;
    QStringList Picks;

    bool IsShown(QSize target) const
    {
        GraphDisplayFrames& frames = Graph.GetDisplayFrames();
        return Graph.HasGpuFrame() == true && frames.GetShownSize() == target &&
               Viewport.GetPresentedGraphFrameSerial() != 0 &&
               Viewport.GetPresentedGraphFrameSerial() == frames.GetLatestSerial();
    }

    void WaitForFrame(QSize target, uint64 previous, bool shouldTime)
    {
        const qsizetype count = Samples.size();
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < (previous == 0 ? TIMEOUT_MS : FRAME_TIMEOUT_MS))
        {
            QTest::qWait(1);
            if (Graph.GetPresentedRevision() > previous && IsShown(target) == true &&
                (shouldTime == false || Samples.size() > count))
            {
                return;
            }
        }
        INFO(Graph.GetStatus().toStdString());
        INFO(Source.Status().toStdString());
        CAPTURE(target.width(),
                target.height(),
                Source.GetDrawableSize().width(),
                Graph.GetDisplayFrames().GetShownSize().width(),
                Window.isExposed(),
                Samples.size());
        FAIL("No matching native viewport frame. Keep the window visible and check GPU timing support.");
    }

    void CheckImage(const QString& name, QSize target)
    {
        REQUIRE(Window.size() == LOGICAL);
        REQUIRE(Viewport.IsOrientationWidgetShown() == true);
        const QImage display = Window.grabWindow();
        REQUIRE(display.size() == Native);
        REQUIRE(display.save(Directory.filePath(name + QStringLiteral("-display.png"))) == true);
        const QString path = Directory.filePath(name + QStringLiteral(".png"));
        QString error;
        REQUIRE(Viewport.SaveScreenshot(path, error) == true);
        REQUIRE(QTest::qWaitFor([this]() { return Viewport.IsTakingScreenshot() == false; }, TIMEOUT_MS) == true);
        INFO(Viewport.GetScreenshotError().toStdString());
        const QImage image(path);
        REQUIRE(image.size() == target);
        const QRectF frame = Viewport.GetInteractionFrame();
        REQUIRE(frame.size() == QSizeF(LOGICAL));
        renderer::ViewDescription shown;
        REQUIRE(Graph.TryGetPresentedView(shown) == true);
        math::Matrix4 inverse;
        Output << "INVERSE," << name << ',' << static_cast<uint32>(math::TryInverse(shown.WorldToClip, inverse))
               << '\n';
        QStringList hits;
        for (int32 y = 1; y <= 3; ++y)
        {
            for (int32 x = 1; x <= 3; ++x)
            {
                const QPointF point = frame.topLeft() + QPointF(frame.width() * x / 4, frame.height() * y / 4);
                hits.append(Viewport.GetObjectInteraction().Pick(point, frame));
            }
        }
        if (Picks.isEmpty() == true)
        {
            Picks = hits;
            if (Picks.join(QString()).isEmpty() == true)
            {
                WARN("No geometry hit at the nine probes. Verify picking with the viewport-size interaction test.");
            }
        }
        CHECK(hits == Picks);
        Output << "PICKS," << name << ',' << hits.join(QLatin1Char('|')) << '\n';
    }

    void Measure(const QString& name, QSize target, usize preset)
    {
        Output << "BEGIN," << name << Qt::endl;
        const uint64 revision = Graph.GetPresentedRevision();
        Source.RestoreNavigation(Navigation);
        if (preset == 0 && target == Native)
        {
            REQUIRE(Source.GetDrawableSize() == Native);
        }
        Source.SetViewportSize(preset);
        QTest::qWait(50);
        if (preset == 0 && target != Native)
        {
            Source.Resize(target.width(), target.height());
        }
        REQUIRE(Source.GetDrawableSize() == target);
        Source.Orbit(1, 0);
        WaitForFrame(target, revision, false);
        const bool isSlow = qEnvironmentVariableIsSet("LUDUS_DENSITY_SHORT");
        const int32 warmup = isSlow == true ? SLOW_WARMUP : WARMUP;
        const int32 frames = isSlow == true ? SLOW_FRAMES : FRAMES;
        for (int32 i = -warmup; i < frames; ++i)
        {
            const uint64 previous = Graph.GetPresentedRevision();
            QElapsedTimer elapsed;
            elapsed.start();
            Source.Orbit(i % 2 == 0 ? -1 : 1, 0);
            WaitForFrame(target, previous, true);
            if (i >= 0)
            {
                Output << "FRAME," << name << ',' << i << ',' << target.width() << ',' << target.height() << ','
                       << Samples.last() << ',' << elapsed.nsecsElapsed() << '\n';
            }
        }
        const uint64 previous = Graph.GetPresentedRevision();
        Source.Orbit(-1, 0);
        WaitForFrame(target, previous, true);
        CheckImage(name, target);
        Output.flush();
    }

    // Thanks to Tang and Linton, Pacers: Time-Elastic Objects (UIST 1993, sections 3–5).
    // https://sites.cc.gatech.edu/classes/AY2002/cs4470_fall/p35-tang.pdf#page=3
    // Trial scene extent as the detail level. Require consecutive fast presentations
    // before upgrading, with the final release always returning to the initial extent.
    void Drag(const QString& name, QSize initial, bool isTemporary)
    {
        Output << "BEGIN," << name << Qt::endl;
        usize logical = 0;
        REQUIRE(TryParseViewportSizeKey(QStringLiteral("logical"), logical) == true);
        QJsonObject start = Navigation;
        start.insert(QStringLiteral("viewportSize"), GetViewportSizeKey(initial == Native ? 0 : logical));
        const uint64 previous = Graph.GetPresentedRevision();
        Source.RestoreNavigation(start);
        Source.Orbit(1, 0);
        WaitForFrame(initial, previous, false);
        for (int32 i = 0; i < WARMUP; ++i)
        {
            const uint64 current = Graph.GetPresentedRevision();
            Source.Orbit(i % 2 == 0 ? -1 : 1, 0);
            WaitForFrame(initial, current, true);
        }
        QSize requested = initial;
        QSize shown = initial;
        QElapsedTimer clock;
        clock.start();
        int64 last = 0;
        int32 fast = 0;
        int32 slow = 0;
        uint64 serial = Viewport.GetPresentedGraphFrameSerial();
        const auto observe = [&]() {
            const uint64 next = Viewport.GetPresentedGraphFrameSerial();
            if (next == serial || next == 0)
            {
                return;
            }
            const int64 now = clock.nsecsElapsed();
            const int64 gap = now - last;
            last = now;
            serial = next;
            if (IsShown(requested) == true)
            {
                shown = requested;
            }
            Output << "PRESENT," << name << ',' << now << ',' << gap << ',' << shown.width() << ',' << shown.height()
                   << '\n';
            if (requested == shown)
            {
                fast = gap < FRAME_BUDGET_MS * 750000 ? fast + 1 : 0;
                slow = gap > FRAME_BUDGET_MS * 1000000 ? slow + 1 : 0;
            }
        };
        const auto request = [&](QSize size) {
            if (size != requested)
            {
                Source.SetViewportSize(size == Native ? 0 : logical);
                requested = size;
                Output << "SWITCH," << name << ',' << clock.nsecsElapsed() << ',' << size.width() << '\n';
                fast = 0;
                slow = 0;
            }
        };
        for (int32 step = 0; step < 2 * DRAG_STEPS; ++step)
        {
            const int32 due = step * STEP_MS + (step >= DRAG_STEPS ? PAUSE_MS : 0);
            while (clock.elapsed() < due)
            {
                QTest::qWait(1);
                observe();
            }
            if (step == DRAG_STEPS)
            {
                fast = 0;
                slow = 0;
                last = clock.nsecsElapsed();
            }
            if (isTemporary == true && slow >= 2)
            {
                request(LOGICAL);
            }
            if (isTemporary == true && fast >= HEADROOM_FRAMES)
            {
                request(Native);
            }
            Source.Orbit(step < DRAG_STEPS ? 1 : -1, 0);
        }
        const int64 release = clock.nsecsElapsed();
        const uint64 before = Graph.GetPresentedRevision();
        request(initial);
        Source.RestoreNavigation(start);
        Output.flush();
        int64 firstFull = -1;
        while (clock.elapsed() < FRAME_TIMEOUT_MS)
        {
            QTest::qWait(1);
            observe();
            if (IsShown(initial) == true && Graph.GetPresentedRevision() > before && last >= release)
            {
                if (firstFull < 0)
                {
                    firstFull = last;
                }
                if (Graph.HasPendingWork() == false)
                {
                    break;
                }
            }
        }
        INFO(Graph.GetStatus().toStdString());
        CAPTURE(Source.GetDrawableSize().width(),
                Graph.GetDisplayFrames().GetShownSize().width(),
                Graph.GetPresentedRevision(),
                before,
                Graph.HasPendingWork(),
                Window.isExposed());
        REQUIRE(IsShown(initial) == true);
        REQUIRE(Graph.GetPresentedRevision() > before);
        REQUIRE(Graph.HasPendingWork() == false);
        REQUIRE(firstFull >= release);
        Output << "RELEASE," << name << ',' << release << ',' << firstFull - release << '\n';
        CheckImage(name, initial);
        Output.flush();
    }
};
} // namespace

TEST_CASE("Compare native World scene density on a shared device", "[.viewport-density]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    const QString root = qEnvironmentVariable("LUDUS_DENSITY_PROJECT");
    const QString file = qEnvironmentVariable("LUDUS_DENSITY_WORLD");
    const QString output = qEnvironmentVariable("LUDUS_DENSITY_OUTPUT");
    const QString camera = qEnvironmentVariable("LUDUS_DENSITY_CAMERA");
    REQUIRE(root.isEmpty() == false);
    REQUIRE(file.isEmpty() == false);
    REQUIRE(output.isEmpty() == false);
    REQUIRE(QDir().mkpath(output) == true);
    rhi::Shutdown();
    RenderScene scene = tests::LoadSuppliedWorld(root, file);
    if (camera.isEmpty() == true)
    {
        const QString path = QDir(root).filePath(QStringLiteral("assets/") + file);
        const QJsonObject world = QJsonDocument::fromJson(tests::ReadTestFile(path)).object();
        const QJsonObject level = world.value(QStringLiteral("scene")).toObject();
        scene.HasStartView = TryParseStartView(level.value(QStringLiteral("camera")).toObject(), scene.StartView);
        REQUIRE(scene.HasStartView == true);
    }
    int32 emitters = 0;
    for (PreviewSurface& surface : scene.Surfaces)
    {
        if (surface.Emission != math::Vector3{} && surface.IsEmissionDisplayOnly == false)
        {
            ++emitters;
            if (qEnvironmentVariableIsSet("LUDUS_DENSITY_DISPLAY_ONLY") == true)
            {
                surface.IsEmissionDisplayOnly = true;
            }
        }
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    REQUIRE(workspace.PreviewRuntime() == true);
    REQUIRE(source.SetScene(scene) == true);
    if (camera.isEmpty() == false)
    {
        const QJsonDocument navigation = QJsonDocument::fromJson(tests::ReadTestFile(camera));
        REQUIRE(navigation.isObject() == true);
        source.RestoreNavigation(navigation.object());
    }
    source.SetForceRaster(true);
    source.SetStatisticsVisible(false);
    source.SetViewportSize(0);
    viewport.resize(LOGICAL);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    REQUIRE(source.Start() == true);
    REQUIRE(QTest::qWaitFor([]() { return FindWindowOrNull() != nullptr; }, TIMEOUT_MS) == true);
    QQuickWindow* windowOrNull = FindWindowOrNull();
    REQUIRE(windowOrNull != nullptr);
    QQuickWindow& window = *windowOrNull;
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    viewport.resize(viewport.size() + LOGICAL - window.size());
    REQUIRE(QTest::qWaitFor([&window]() { return window.size() == LOGICAL; }) == true);
    const QSize native = ComputeViewportDrawableSize({}, LOGICAL, window.devicePixelRatio());
    QTextStream stream(stdout);
    Trial trial{source,
                viewport,
                *workspace.GetPreviewOrNull(),
                window,
                stream,
                QDir(output),
                native,
                source.Navigation(),
                {},
                {}};
    trial.WaitForFrame(native, 0, false);
    REQUIRE(source.SetGpuProfilingEnabled(true) == true);
    const QMetaObject::Connection connection =
        QObject::connect(&source,
                         &RenderPreview::GpuProfileSample,
                         &source,
                         [&trial](uint64, uint64, uint64, uint64 duration, bool isValid) {
                             if (isValid == true)
                             {
                                 trial.Samples.append(duration);
                             }
                         });
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(source.GetDevice(), adapter) == rhi::RasterStatus::Ready);
    stream << "DEVICE," << adapter.Name << ',' << window.devicePixelRatio() << ',' << scene.Objects.size() << ','
           << scene.AuthoredLights.Count << ',' << trial.Graph.GetExtractionLights().size() << ',' << emitters << '\n';
    stream.flush();
    trial.Measure(QStringLiteral("fill"), native, 0);
    trial.Measure(QStringLiteral("half"), ResolveHalf(native), 0);
    usize logical = 0;
    REQUIRE(TryParseViewportSizeKey(QStringLiteral("logical"), logical) == true);
    trial.Measure(QStringLiteral("logical"), LOGICAL, logical);
    usize fixed = 0;
    REQUIRE(TryParseViewportSizeKey(QStringLiteral("1280x720"), fixed) == true);
    trial.Measure(QStringLiteral("fixed"),
                  ComputeViewportDrawableSize(GetViewportSizePreset(fixed), LOGICAL, window.devicePixelRatio()),
                  fixed);
    if (native != LOGICAL && qEnvironmentVariableIsSet("LUDUS_DENSITY_SKIP_DRAG") == false)
    {
        trial.Drag(QStringLiteral("native-drag"), native, false);
        trial.Drag(QStringLiteral("logical-drag"), LOGICAL, false);
        trial.Drag(QStringLiteral("temporary"), native, true);
    }
    QObject::disconnect(connection);
    source.Stop();
    workspace.SetPreviewSource(nullptr);
    viewport.hide();
    rhi::Shutdown();
}
