// Measurement harness for the Editor's frame interval while a capture shares the World viewport's GPU (#3214).
// See "Editor frame interval during captures" in docs/architecture/render-graph-frame-capture.md, which records
// the budget, how to run this case on each backend and the measurements.
//
// Thanks to Matt Pettineo, "Breaking Down Barriers", part 4 ("Having the Hardware Help Us Out") and part 6
// ("Preemption Analysis"), The Danger Zone blog, 2018: a long dispatch was not preempted for a compositor on the
// Nvidia GPU measured there, so this harness measures what a capture band does to the Editor rather than assuming
// a second queue or priority helps.
// https://mynameismjp.wordpress.com/2018/07/03/breaking-down-barriers-part-4-gpu-preemption/
// https://mynameismjp.wordpress.com/2018/12/09/breaking-down-barriers-part-6-experimenting-with-overlap-and-preemption/

#include "internal/editor_style.h"
#include "internal/preview_viewport.h"
#include "internal/reference_capture_window.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_reference_capture.h"
#include "viewport_fixture.h"
#include "viewport_pacing.h"
#include "viewport_project_graph.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/ray.h>

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QList>
#include <QMouseEvent>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QPushButton>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSpinBox>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::editor;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

namespace ludus::editor::tests
{
#if defined(Q_OS_MACOS)
void ActivateViewportForPacing(PreviewViewport& inoutViewport);
#endif
} // namespace ludus::editor::tests

namespace
{
/// Interval between synthetic input events, about one 60 Hz display refresh.
constexpr int32 INPUT_INTERVAL_MILLISECONDS = 16;
/// Default length of each interaction window.
constexpr int32 DEFAULT_WINDOW_MILLISECONDS = 4000;
/// Startup presentation settles for this long before the first measured window.
constexpr int32 SETTLE_MILLISECONDS = 1000;
/// A capture runs this long, after it starts rendering, before the Stop measurement presses Stop.
constexpr int32 STOP_AFTER_MILLISECONDS = 2000;
/// The Editor's budget for every frame interval and for Stop, in milliseconds (stated on #3214).
constexpr uint64 UI_BUDGET_MILLISECONDS = 100;
/// Longest wait for a viewport's first frame, a capture's preparation or its completion.
constexpr int32 PREPARATION_TIMEOUT_MILLISECONDS = 600000;
constexpr int32 DEFAULT_COMPLETION_TIMEOUT_MINUTES = 30;
constexpr int32 MILLISECONDS_PER_MINUTE = 60000;
constexpr int32 MAXIMUM_COMPLETION_TIMEOUT_MINUTES = 24 * 60;
/// Longest wait for the window to respond after Stop.
constexpr int32 STOP_RESPONSE_TIMEOUT_MILLISECONDS = 30000;
/// Initial host window and the splitter's initial split.
constexpr int32 HOST_WIDTH = 1600;
constexpr int32 HOST_HEIGHT = 1000;
constexpr int32 PANEL_WIDTH = 400;
/// The splitter handle moves back and forth by this many pixels, this many pixels per input event.
constexpr int32 DRAG_AMPLITUDE_PIXELS = 240;
constexpr int32 DRAG_STEP_PIXELS = 12;
/// Characters typed before the field is cleared, so its text stays one short line.
constexpr int32 TYPED_LINE_CHARACTERS = 40;
constexpr int32 ALPHABET_LETTERS = 26;
/// Timeline storage for one run: two interaction windows per phase at input cadence, with headroom.
constexpr usize TIMELINE_CAPACITY = 65536;
/// Default polygonal-light capture: lamps (emissive triangles), extent and samples.
constexpr uint32 DEFAULT_PROFILE_LAMPS = 32;
constexpr uint32 DEFAULT_RUNTIME_LAMPS = 8;
constexpr int32 DEFAULT_GRAPH_WIDTH = 1920;
constexpr int32 DEFAULT_GRAPH_HEIGHT = 1080;
constexpr uint32 DEFAULT_GRAPH_SAMPLES = 16;
/// Default RT1 capture: the Editor's largest long side, its default depth, and enough samples to outlast the windows.
constexpr int32 CAPTURE_REFERENCE_LONG_SIDE = static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE);
constexpr int32 CAPTURE_REFERENCE_SAMPLES = 256;
constexpr int32 CAPTURE_REFERENCE_DEPTH = 8;
/// Default samples of the Reference window's graph captures. The compute ray-tracing template takes about 15 s for
/// each at the default long side on an Apple M5, so these outlast the interaction windows.
constexpr int32 CAPTURE_WINDOW_GRAPH_SAMPLES = 4;
/// Emissive lamp row geometry above the sample cube, in world units, and its radiance.
/// The graph scene: a wall at z = 0, wide enough to fill the viewport camera's view of the sample World, and a row
/// of emissive triangles in front of it facing the wall, in world units.
constexpr float32 WALL_HALF_WIDTH = 60;
constexpr float32 WALL_HALF_HEIGHT = 40;
constexpr float32 LAMP_ROW_HALF_WIDTH = 3;
constexpr float32 LAMP_EDGE = .15F;
constexpr float32 LAMP_ROW_HEIGHT = 2.5F;
constexpr float32 LAMP_ROW_DEPTH = 1.5F;
constexpr float32 LAMP_RADIANCE = 8;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
constexpr uint64 NANOSECONDS_PER_MILLISECOND_INTEGER = 1'000'000;

/// Monotonic tick timeline, appended from the GUI thread or Qt Quick's render thread.
class TickTimeline final
{
public:
    TickTimeline()
    {
        REQUIRE(mTicks.TryEnsureCapacity(TIMELINE_CAPACITY) == true);
    }

    void Add(uint64 ticks)
    {
        const QMutexLocker locker(&mMutex);
        mHasDropped = mTicks.TryAdd(ticks) == false || mHasDropped == true;
    }

    /// Copy the timeline, so a summary never reads ticks while the render thread appends.
    [[nodiscard]] bool CopyTo(Array<uint64>& outTicks) const
    {
        const QMutexLocker locker(&mMutex);
        outTicks.Clear();
        if (outTicks.TryEnsureCapacity(mTicks.GetSize()) == false)
        {
            return false;
        }
        for (const uint64 ticks : mTicks)
        {
            static_cast<void>(outTicks.TryAdd(ticks));
        }
        return mHasDropped == false;
    }

    /// First tick at or after the given tick; zero when none arrived yet.
    [[nodiscard]] uint64 FindFirstAfter(uint64 ticks) const
    {
        const QMutexLocker locker(&mMutex);
        for (const uint64 recorded : mTicks)
        {
            if (recorded >= ticks)
            {
                return recorded;
            }
        }
        return 0;
    }

private:
    mutable QMutex mMutex;
    Array<uint64> mTicks;
    bool mHasDropped = false;
};

/// Records each paint of one widget: the Editor's frame for that widget, since widgets repaint on the GUI thread.
class PaintProbe final : public QObject
{
public:
    PaintProbe(QWidget& inoutWidget, TickTimeline& inoutTimeline) : mWidget(&inoutWidget), mTimeline(inoutTimeline)
    {
        inoutWidget.installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == mWidget && event->type() == QEvent::Paint)
        {
            mTimeline.Add(time::NowTicks());
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QPointer<QWidget> mWidget;
    TickTimeline& mTimeline;
};

[[nodiscard]] float64 ToMilliseconds(uint64 nanoseconds) noexcept
{
    return static_cast<float64>(nanoseconds) / NANOSECONDS_PER_MILLISECOND;
}

[[nodiscard]] int32 ReadIntegerSetting(const char* name, int32 fallback)
{
    bool isNumber = false;
    const int32 value = qEnvironmentVariable(name).toInt(&isNumber);
    return isNumber == true && value > 0 ? value : fallback;
}

/// Summarize one timeline over one window, as median, p95 and longest gap in milliseconds.
[[nodiscard]] QJsonObject SummarizeTimeline(const TickTimeline& timeline, const tests::ViewportPacingWindow& window)
{
    Array<uint64> ticks;
    const bool isComplete = timeline.CopyTo(ticks);
    tests::ViewportPacingWindowSummary summary;
    const bool isSummarized =
        tests::SummarizeViewportPacingWindow(BorrowedView<const uint64>(ticks.GetData(), ticks.GetSize()),
                                             window,
                                             summary);
    return QJsonObject{
        {QStringLiteral("frames"), static_cast<qint64>(summary.Images)},
        {QStringLiteral("medianMilliseconds"), ToMilliseconds(summary.MedianInterval)},
        {QStringLiteral("p95Milliseconds"), ToMilliseconds(summary.P95Interval)},
        {QStringLiteral("maximumMilliseconds"), ToMilliseconds(summary.LongestGap)},
        {QStringLiteral("maximumOffsetMilliseconds"), ToMilliseconds(summary.LongestGapOffset)},
        {QStringLiteral("isWithinBudget"),
         isSummarized == true && summary.LongestGap <= UI_BUDGET_MILLISECONDS * NANOSECONDS_PER_MILLISECOND_INTEGER},
        {QStringLiteral("isComplete"), isComplete == true && isSummarized == true},
    };
}

/// Run the event loop for a duration, starting the given timer for its length.
/// @return The measured window, in NowTicks.
[[nodiscard]] tests::ViewportPacingWindow RunWindow(QTimer& inoutInput, int32 milliseconds)
{
    QEventLoop loop;
    QTimer::singleShot(milliseconds, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    tests::ViewportPacingWindow window;
    window.BeginTicks = time::NowTicks();
    inoutInput.start(INPUT_INTERVAL_MILLISECONDS);
    loop.exec();
    inoutInput.stop();
    window.EndTicks = time::NowTicks();
    return window;
}

/// One capture source as the Editor drives it on the viewport's device.
class CaptureDriver
{
public:
    virtual ~CaptureDriver() = default;
    /// Begin a capture; false with an explanation in outError.
    [[nodiscard]] virtual bool Start(QString& outError) = 0;
    /// Whether the capture has started submitting samples, past scene and pipeline preparation.
    [[nodiscard]] virtual bool IsRendering() const = 0;
    [[nodiscard]] virtual bool IsRunning() const = 0;
    /// Press Stop, as the Reference window does.
    virtual void Stop() = 0;
    /// Settings and progress of the last capture, for the record.
    [[nodiscard]] virtual QJsonObject Describe() const = 0;
};

/// A render-graph capture, serviced the way ReferenceCaptureWindow::service services one: a zero-interval timer on
/// the GUI thread that yields to an open viewport submission, with the viewport's preparation paused meanwhile.
class GraphCaptureDriver final : public CaptureDriver
{
public:
    // The package and its capture profile are different files; the names say which is which.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters)
    GraphCaptureDriver(RenderPreview& inoutPreview,
                       const RenderScene& scene,
                       const QString& packagePath,
                       const QString& profilePath,
                       const QSize& requestedSize,
                       uint32 samples)
        // NOLINTEND(bugprone-easily-swappable-parameters)
        : mPreview(inoutPreview), mScene(scene), mProfilePath(profilePath), mRequestedSize(requestedSize),
          mSamples(samples)
    {
        mSource.PackagePath = packagePath;
        mService.setInterval(0);
        QObject::connect(&mService, &QTimer::timeout, &mService, [this]() { service(); });
    }

    ~GraphCaptureDriver() override
    {
        Stop();
    }

    bool Start(QString& outError) override
    {
        QSize extent;
        if (mCapture.Load(mPreview.GetDevice(),
                          mPreview.GetSurface(),
                          mSource,
                          mProfilePath,
                          mRequestedSize,
                          mSamples,
                          extent,
                          outError,
                          mScene.Identity) == false)
        {
            return false;
        }
        renderer::ViewDescription view;
        if (mPreview.DescribeConventionalView(static_cast<uint32>(extent.width()),
                                              static_cast<uint32>(extent.height()),
                                              view,
                                              outError) == false ||
            mCapture.Begin(mScene, view, outError) == false)
        {
            mCapture.Release();
            return false;
        }
        mExtent = extent;
        mStartTicks = time::NowTicks();
        mRenderingTicks = 0;
        mFinishTicks = 0;
        mInfo = {};
        mLongestBandNanoseconds = 0;
        mBandsBySample = {};
        mPreview.BeginGpuCapture();
        mService.start();
        return true;
    }

    [[nodiscard]] bool IsRendering() const override
    {
        return mRenderingTicks != 0;
    }

    [[nodiscard]] bool IsRunning() const override
    {
        return mService.isActive() == true;
    }

    void Stop() override
    {
        if (mService.isActive() == true)
        {
            mService.stop();
            mPreview.EndGpuCapture();
        }
        // The Reference window discards a stopped graph capture.
        mCapture.Release();
    }

    [[nodiscard]] QJsonObject Describe() const override
    {
        return QJsonObject{
            {QStringLiteral("source"), QStringLiteral("render graph")},
            {QStringLiteral("package"), QFileInfo(mSource.PackagePath).fileName()},
            {QStringLiteral("captureProfile"), QFileInfo(mProfilePath).fileName()},
            {QStringLiteral("width"), mExtent.width()},
            {QStringLiteral("height"), mExtent.height()},
            {QStringLiteral("targetSamples"), static_cast<qint64>(mInfo.TargetSamples)},
            {QStringLiteral("submittedSamples"), static_cast<qint64>(mInfo.SubmittedSamples)},
            {QStringLiteral("bandsPerSample"), static_cast<qint64>(mInfo.TileCount)},
            {QStringLiteral("bandsBySample"), mBandsBySample},
            {QStringLiteral("longestBandMilliseconds"), ToMilliseconds(mLongestBandNanoseconds)},
            {QStringLiteral("phase"), static_cast<int32>(mInfo.Phase)},
            {QStringLiteral("error"), mCapture.GetError()},
            {QStringLiteral("pixelDigest"), mPixelDigest},
            {QStringLiteral("preparationMilliseconds"),
             mRenderingTicks == 0 ? 0 : ToMilliseconds(mRenderingTicks - mStartTicks)},
            {QStringLiteral("totalMilliseconds"), mFinishTicks == 0 ? 0 : ToMilliseconds(mFinishTicks - mStartTicks)},
            {QStringLiteral("renderingMilliseconds"),
             mFinishTicks == 0 || mRenderingTicks == 0 ? 0 : ToMilliseconds(mFinishTicks - mRenderingTicks)},
        };
    }

    [[nodiscard]] LUDUS_INLINE const ViewportGraphCapture& GetCapture() const noexcept
    {
        return mCapture;
    }

private:
    void service()
    {
        if (mPreview.HasOpenViewportSubmission() == true)
        {
            return;
        }
        const renderer::RenderGraphCapturePhase phase = mCapture.Service();
        const uint32 previousSamples = mInfo.SubmittedSamples;
        mInfo = mCapture.GetInfo();
        // Every measured sample's longest band, including the last sample's, which no later sample reports.
        mLongestBandNanoseconds = math::Max(mLongestBandNanoseconds, mInfo.LongestTileNanoseconds);
        // The layout of each sample, and the longest band of the sample before it, which sized it.
        if (mInfo.SubmittedSamples != previousSamples && mInfo.TileCount != 0)
        {
            mBandsBySample.append(QJsonObject{
                {QStringLiteral("sample"), static_cast<qint64>(mInfo.SubmittedSamples)},
                {QStringLiteral("bands"), static_cast<qint64>(mInfo.TileCount)},
                {QStringLiteral("previousLongestBandMilliseconds"), ToMilliseconds(mInfo.LongestTileNanoseconds)},
            });
        }
        if (mRenderingTicks == 0 && phase == renderer::RenderGraphCapturePhase::Rendering && mInfo.TileCount != 0)
        {
            mRenderingTicks = time::NowTicks();
        }
        if (mCapture.IsRunning() == false)
        {
            mFinishTicks = time::NowTicks();
            // The linear means and counts, so a capture with other bands can be compared with this one bit for bit.
            const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = mCapture.GetPixels();
            mPixelDigest =
                phase == renderer::RenderGraphCapturePhase::Complete
                    ? QString::fromLatin1(
                          QCryptographicHash::hash(
                              QByteArrayView(
                                  reinterpret_cast<const char*>(pixels.GetDataOrNull()),
                                  static_cast<qsizetype>(pixels.GetSize() * sizeof(renderer::RenderGraphCapturePixel))),
                              QCryptographicHash::Sha256)
                              .toHex())
                    : QString{};
            mService.stop();
            mPreview.EndGpuCapture();
        }
    }

    RenderPreview& mPreview;
    const RenderScene& mScene;
    ViewportRasterSource mSource;
    QString mProfilePath;
    QSize mRequestedSize;
    QSize mExtent;
    uint32 mSamples = 0;
    ViewportGraphCapture mCapture;
    renderer::RenderGraphCaptureInfo mInfo{};
    QString mPixelDigest;
    uint64 mLongestBandNanoseconds = 0;
    QJsonArray mBandsBySample;
    QTimer mService;
    uint64 mStartTicks = 0;
    uint64 mRenderingTicks = 0;
    uint64 mFinishTicks = 0;
};

/// What the Reference window captures.
enum class WindowCaptureMode : uint8
{
    /// RT1 alone.
    Reference,
    /// The Render graph source.
    Graph,
    /// RT1 compared with a converged graph capture.
    GraphComparison,
    /// RT1 compared with one raster frame.
    RasterComparison,
};

/// A capture through the Editor's own Reference window, its controls and its Stop button.
class ReferenceCaptureDriver final : public CaptureDriver
{
public:
    /// @param projectGraphOrNull The viewport's presented project graph; required unless mode is Reference.
    ReferenceCaptureDriver(RenderPreview& inoutPreview,
                           WindowCaptureMode mode,
                           tests::ViewportProjectGraph* projectGraphOrNull,
                           renderer::ReferenceTraversal traversal,
                           int32 longSide,
                           int32 samples,
                           int32 depth)
        : mWindow(&inoutPreview), mMode(mode), mTraversal(traversal)
    {
        if (projectGraphOrNull != nullptr)
        {
            mWindow.SetProjectGraph(&projectGraphOrNull->GetWorkspace());
        }
        mWindow.show();
        QSpinBox* longSideOrNull = mWindow.findChild<QSpinBox*>(QStringLiteral("referenceLongSide"));
        QSpinBox* samplesOrNull = mWindow.findChild<QSpinBox*>(QStringLiteral("referenceSamples"));
        QSpinBox* depthOrNull = mWindow.findChild<QSpinBox*>(QStringLiteral("referenceMaxDepth"));
        mTraversalChoiceOrNull = mWindow.findChild<QComboBox*>(QStringLiteral("referenceTraversal"));
        mStopOrNull = mWindow.findChild<QPushButton*>(QStringLiteral("referenceStop"));
        REQUIRE(longSideOrNull != nullptr);
        REQUIRE(samplesOrNull != nullptr);
        REQUIRE(depthOrNull != nullptr);
        REQUIRE(mTraversalChoiceOrNull != nullptr);
        REQUIRE(mStopOrNull != nullptr);
        longSideOrNull->setValue(longSide);
        samplesOrNull->setValue(samples);
        depthOrNull->setValue(depth);
        if (mode == WindowCaptureMode::Graph)
        {
            QComboBox* sourceOrNull = mWindow.findChild<QComboBox*>(QStringLiteral("referenceSource"));
            QSpinBox* graphSamplesOrNull = mWindow.findChild<QSpinBox*>(QStringLiteral("referenceGraphSamples"));
            REQUIRE(sourceOrNull != nullptr);
            REQUIRE(graphSamplesOrNull != nullptr);
            sourceOrNull->setCurrentIndex(CAPTURE_SOURCE_GRAPH_INDEX);
            graphSamplesOrNull->setValue(samples);
        }
        else if (mode != WindowCaptureMode::Reference)
        {
            QPushButton* compareOrNull = mWindow.findChild<QPushButton*>(QStringLiteral("referenceCompareWith"));
            REQUIRE(compareOrNull != nullptr);
            REQUIRE(compareOrNull->isEnabled() == true);
            compareOrNull->click();
        }
        QObject::connect(&mWindow, &ReferenceCaptureWindow::CaptureFinished, &mWindow, [this]() {
            mFinishTicks = time::NowTicks();
        });
    }

    bool Start(QString& outError) override
    {
        // The window refreshes availability when it starts, so choose the traversal just before.
        // A user's choice arrives as activated(); without it the window restores its default traversal.
        mTraversalChoiceOrNull->setCurrentIndex(static_cast<int32>(mTraversal));
        Q_EMIT mTraversalChoiceOrNull->activated(static_cast<int32>(mTraversal));
        mStartTicks = time::NowTicks();
        mFinishTicks = 0;
        if (mWindow.StartCapture() == false ||
            mTraversalChoiceOrNull->currentIndex() != static_cast<int32>(mTraversal) ||
            mWindow.IsCapturingGraph() != (mMode == WindowCaptureMode::Graph) ||
            mWindow.IsGraphComparison() != (mMode == WindowCaptureMode::GraphComparison))
        {
            outError = mWindow.GetStatusText();
            mWindow.StopCapture();
            return false;
        }
        return true;
    }

    [[nodiscard]] bool IsRendering() const override
    {
        if (mMode == WindowCaptureMode::Graph)
        {
            return mWindow.GetGraphCapture().GetPixels().IsEmpty() == false;
        }
        if (mMode != WindowCaptureMode::Reference)
        {
            return mWindow.HasComparison() == true;
        }
        renderer::ReferenceCaptureInfo info;
        return mWindow.GetCapture().GetPhase() == ViewportReferencePhase::Tracing &&
               mWindow.GetCapture().GetInfo(info) == true;
    }

    [[nodiscard]] bool IsRunning() const override
    {
        // The window converts the final image for a few ticks after the last sample, then emits CaptureFinished.
        return mFinishTicks == 0 && (mWindow.GetCapture().GetPhase() != ViewportReferencePhase::Idle ||
                                     mWindow.GetGraphCapture().GetPhase() != renderer::RenderGraphCapturePhase::Idle);
    }

    void Stop() override
    {
        QTest::mouseClick(mStopOrNull, Qt::LeftButton);
    }

    [[nodiscard]] QJsonObject Describe() const override
    {
        if (mMode == WindowCaptureMode::Graph)
        {
            const renderer::RenderGraphCaptureInfo graph = mWindow.GetGraphCapture().GetInfo();
            return QJsonObject{
                {QStringLiteral("source"), QStringLiteral("render graph in the Reference window")},
                {QStringLiteral("width"), static_cast<qint64>(graph.Width)},
                {QStringLiteral("height"), static_cast<qint64>(graph.Height)},
                {QStringLiteral("minimumSamples"), static_cast<qint64>(graph.MinimumSamples)},
                {QStringLiteral("status"), mWindow.GetStatusText()},
                {QStringLiteral("totalMilliseconds"),
                 mFinishTicks == 0 ? 0 : ToMilliseconds(mFinishTicks - mStartTicks)},
            };
        }
        renderer::ReferenceCaptureInfo info;
        const bool hasInfo = mWindow.GetCapture().GetInfo(info);
        return QJsonObject{
            {QStringLiteral("source"),
             mMode == WindowCaptureMode::GraphComparison    ? QStringLiteral("RT1 compared with a graph capture")
             : mMode == WindowCaptureMode::RasterComparison ? QStringLiteral("RT1 compared with a raster frame")
                                                            : QStringLiteral("RT1 reference")},
            {QStringLiteral("traversal"), DescribeReferenceTraversal(mTraversal)},
            {QStringLiteral("width"), mWindow.GetCapture().GetExtent().width()},
            {QStringLiteral("height"), mWindow.GetCapture().GetExtent().height()},
            {QStringLiteral("minimumSamples"), hasInfo == true ? static_cast<qint64>(info.MinimumSamples) : 0},
            {QStringLiteral("status"), mWindow.GetStatusText()},
            {QStringLiteral("totalMilliseconds"), mFinishTicks == 0 ? 0 : ToMilliseconds(mFinishTicks - mStartTicks)},
        };
    }

private:
    ReferenceCaptureWindow mWindow;
    WindowCaptureMode mMode = WindowCaptureMode::Reference;
    renderer::ReferenceTraversal mTraversal = renderer::ReferenceTraversal::GpuCompute;
    QComboBox* mTraversalChoiceOrNull = nullptr;
    QPushButton* mStopOrNull = nullptr;
    uint64 mStartTicks = 0;
    uint64 mFinishTicks = 0;
};

/// The graph capture's frozen scene: a lit wall and a row of small emissive triangles, the polygonal lights the
/// template samples. A lit World needs cooked geometry for the viewport, so the capture freezes this scene instead
/// of the viewport's; it still renders on the viewport's device, which is what this harness measures.
[[nodiscard]] RenderScene MakeGraphScene(uint32 lamps)
{
    RenderScene scene;
    scene.Lit = true;
    PreviewSurface wall;
    PreviewSurface lamp;
    lamp.Emission = {LAMP_RADIANCE, LAMP_RADIANCE, LAMP_RADIANCE};
    scene.Surfaces = {wall, lamp};
    PreviewMesh wallMesh;
    wallMesh.Id = QStringLiteral("capture-wall");
    wallMesh.Positions = {{-WALL_HALF_WIDTH, -WALL_HALF_HEIGHT, 0},
                          {WALL_HALF_WIDTH, -WALL_HALF_HEIGHT, 0},
                          {WALL_HALF_WIDTH, WALL_HALF_HEIGHT, 0},
                          {-WALL_HALF_WIDTH, WALL_HALF_HEIGHT, 0}};
    wallMesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    wallMesh.Indices = {0, 1, 2, 0, 2, 3};
    PreviewMesh lampMesh;
    lampMesh.Id = QStringLiteral("capture-lamps");
    const float32 spacing = lamps > 1 ? 2 * LAMP_ROW_HALF_WIDTH / static_cast<float32>(lamps - 1) : 0;
    for (uint32 index = 0; index < lamps; ++index)
    {
        const float32 x = -LAMP_ROW_HALF_WIDTH + spacing * static_cast<float32>(index);
        const uint32 first = static_cast<uint32>(lampMesh.Positions.size());
        // Wound so the face normal points at the wall, along -z.
        lampMesh.Positions.append({{x, LAMP_ROW_HEIGHT, LAMP_ROW_DEPTH},
                                   {x, LAMP_ROW_HEIGHT + LAMP_EDGE, LAMP_ROW_DEPTH},
                                   {x + LAMP_EDGE, LAMP_ROW_HEIGHT, LAMP_ROW_DEPTH}});
        lampMesh.Normals.append({{0, 0, -1}, {0, 0, -1}, {0, 0, -1}});
        lampMesh.Indices.append({first, first + 1, first + 2});
    }
    scene.Meshes = {wallMesh, lampMesh};
    PreviewObject wallObject;
    wallObject.Id = QStringLiteral("capture-wall");
    wallObject.Mesh = 0;
    wallObject.Surface = 0;
    PreviewObject lampObject;
    lampObject.Id = QStringLiteral("capture-lamps");
    lampObject.Mesh = 1;
    lampObject.Surface = 1;
    scene.Objects = {wallObject, lampObject};
    scene.Identity = QCryptographicHash::hash(QByteArrayLiteral("capture-ui-frame-interval wall, lamps ") +
                                                  QByteArray::number(lamps),
                                              QCryptographicHash::Sha256);
    return scene;
}

[[nodiscard]] QJsonObject DescribeHost(const RenderPreview& preview, QQuickWindow* quickWindowOrNull)
{
    rhi::DeviceInfo info{};
    const bool hasInfo = rhi::GetDeviceInfo(preview.GetDevice(), info) == rhi::DeviceStatus::Ready;
    QString api = QStringLiteral("unknown");
    if (quickWindowOrNull != nullptr && quickWindowOrNull->rendererInterface() != nullptr)
    {
        switch (quickWindowOrNull->rendererInterface()->graphicsApi())
        {
            case QSGRendererInterface::Metal:
                api = QStringLiteral("Metal");
                break;
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
            // Qt 6.6 added Direct3D12; Linux distributions ship older Qt.
            case QSGRendererInterface::Direct3D12:
                api = QStringLiteral("Direct3D 12");
                break;
#endif
            case QSGRendererInterface::Vulkan:
                api = QStringLiteral("Vulkan");
                break;
            default:
                break;
        }
    }
    return QJsonObject{
        {QStringLiteral("qtGraphicsApi"), api},
        {QStringLiteral("qtVersion"), QString::fromLatin1(qVersion())},
        {QStringLiteral("qtRenderLoop"), qEnvironmentVariable("QSG_RENDER_LOOP", QStringLiteral("default"))},
        {QStringLiteral("adapter"),
         hasInfo == true
             ? QString::fromUtf8(info.Adapter.Name.GetData(), static_cast<qsizetype>(info.Adapter.Name.GetSize()))
             : QString{}},
        {QStringLiteral("driver"),
         hasInfo == true ? QString::fromUtf8(info.Adapter.Driver.Info.GetData(),
                                             static_cast<qsizetype>(info.Adapter.Driver.Info.GetSize()))
                         : QString{}},
        {QStringLiteral("driverVersion"), hasInfo == true ? static_cast<qint64>(info.Adapter.DriverVersion) : 0},
    };
}

/// Whether RT1 can trace with native ray queries on this device: the Editor needs room for one closest and one
/// visibility query per tile pixel.
[[nodiscard]] bool HasNativeQueries(rhi::DeviceHandle device)
{
    rhi::RayCapabilities capabilities;
    return rhi::GetRayCapabilities(device, capabilities) == rhi::RasterStatus::Ready && capabilities.MaxRays >= 2;
}

[[nodiscard]] QQuickWindow* FindViewportQuickWindow()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        QQuickWindow* quickOrNull = qobject_cast<QQuickWindow*>(window);
        if (quickOrNull != nullptr)
        {
            return quickOrNull;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("Measure the Editor's frame interval while a capture shares the viewport's GPU",
          "[.capture-ui-frame-interval]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("A native display and GPU presentation path are required");
    }
    const QString scenario = qEnvironmentVariable("LUDUS_CAPTURE_UI_SCENARIO", QStringLiteral("graph"));
    const int32 windowMilliseconds =
        ReadIntegerSetting("LUDUS_CAPTURE_UI_WINDOW_MILLISECONDS", DEFAULT_WINDOW_MILLISECONDS);
    // The record is written after the capture completes, so a slow GPU needs a longer limit to keep its measurements.
    const int32 completionMinutes =
        ReadIntegerSetting("LUDUS_CAPTURE_UI_COMPLETION_MINUTES", DEFAULT_COMPLETION_TIMEOUT_MINUTES);
    REQUIRE(completionMinutes <= MAXIMUM_COMPLETION_TIMEOUT_MINUTES);

    QTemporaryDir directory;
    RenderScene scene;
    // The viewport shows the lit sample World with its authored point lamps; RT1 captures it.
    tests::MakeLitScene(QFileInfo(directory.path()).canonicalFilePath(), scene);
    const QString profilePath = qEnvironmentVariable("LUDUS_CAPTURE_UI_GRAPH_PROFILE");
    const uint32 lamps = static_cast<uint32>(ReadIntegerSetting(
        "LUDUS_CAPTURE_UI_LAMPS",
        static_cast<int32>(profilePath.isEmpty() == true ? DEFAULT_RUNTIME_LAMPS : DEFAULT_PROFILE_LAMPS)));
    const RenderScene graphScene = MakeGraphScene(lamps);

    // Every Editor window draws its controls with this style. The platform's own style can cost far more per repaint,
    // which would charge the capture for work the Editor never does.
    InstallEditorStyle();
    // The Editor's arrangement: the World viewport beside a panel with a field, divided by a splitter.
    // The preview outlives the viewport that the host window owns.
    RenderPreview preview;
    QWidget host;
    host.resize(HOST_WIDTH, HOST_HEIGHT);
    QHBoxLayout* hostLayout = new QHBoxLayout(&host);
    hostLayout->setContentsMargins(0, 0, 0, 0);
    QSplitter* splitter = new QSplitter(Qt::Horizontal, &host);
    hostLayout->addWidget(splitter);
    PreviewViewport* viewport = new PreviewViewport(&preview, splitter);
    QWidget* panel = new QWidget(splitter);
    QVBoxLayout* panelLayout = new QVBoxLayout(panel);
    QLineEdit* field = new QLineEdit(panel);
    panelLayout->addWidget(field);
    panelLayout->addStretch();
    splitter->addWidget(viewport);
    splitter->addWidget(panel);
    splitter->setSizes({HOST_WIDTH - PANEL_WIDTH, PANEL_WIDTH});
    host.show();
#if defined(Q_OS_MACOS)
    tests::ActivateViewportForPacing(*viewport);
#endif
    REQUIRE(QTest::qWaitForWindowExposed(&host) == true);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    REQUIRE(QTest::qWaitFor([viewport]() { return viewport->PresentedFrames() > 0; },
                            PREPARATION_TIMEOUT_MILLISECONDS) == true);
    if (scenario == QStringLiteral("rt1-native-queries") && HasNativeQueries(preview.GetDevice()) == false)
    {
        preview.Stop();
        SKIP("[capability-unavailable:inline-ray-queries] The World viewport's device has no native ray queries");
    }
    QQuickWindow* quickWindowOrNull = FindViewportQuickWindow();
    REQUIRE(quickWindowOrNull != nullptr);
    // Read now: stopping the preview at the end destroys the viewport's Qt Quick window.
    const QJsonObject hostRecord = DescribeHost(preview, quickWindowOrNull);

    TickTimeline panelPaints;
    TickTimeline fieldPaints;
    TickTimeline viewportFrames;
    TickTimeline inputEvents;
    const PaintProbe panelProbe(*panel, panelPaints);
    const PaintProbe fieldProbe(*field, fieldPaints);
    // frameSwapped is emitted on Qt Quick's render thread after it presents.
    QObject::connect(
        quickWindowOrNull,
        &QQuickWindow::frameSwapped,
        quickWindowOrNull,
        [&viewportFrames]() { viewportFrames.Add(time::NowTicks()); },
        Qt::DirectConnection);

    // Drag: press on the handle once per window, then move it in a triangle wave.
    QSplitterHandle* handle = splitter->handle(1);
    REQUIRE(handle != nullptr);
    QPoint pressGlobal;
    int32 dragOffset = 0;
    int32 dragDirection = 1;
    QTimer drag;
    drag.setTimerType(Qt::PreciseTimer);
    QObject::connect(&drag, &QTimer::timeout, &host, [&]() {
        inputEvents.Add(time::NowTicks());
        if (dragOffset + dragDirection * DRAG_STEP_PIXELS > DRAG_AMPLITUDE_PIXELS ||
            dragOffset + dragDirection * DRAG_STEP_PIXELS < -DRAG_AMPLITUDE_PIXELS)
        {
            dragDirection = -dragDirection;
        }
        dragOffset += dragDirection * DRAG_STEP_PIXELS;
        const QPoint global = pressGlobal + QPoint(dragOffset, 0);
        QMouseEvent move(QEvent::MouseMove,
                         QPointF(handle->mapFromGlobal(global)),
                         QPointF(global),
                         Qt::NoButton,
                         Qt::LeftButton,
                         Qt::NoModifier);
        QApplication::sendEvent(handle, &move);
    });
    int32 typed = 0;
    QTimer type;
    type.setTimerType(Qt::PreciseTimer);
    QObject::connect(&type, &QTimer::timeout, &host, [&]() {
        inputEvents.Add(time::NowTicks());
        if (typed % TYPED_LINE_CHARACTERS == 0)
        {
            field->clear();
        }
        QTest::keyClick(field, static_cast<char>('a' + typed % ALPHABET_LETTERS));
        ++typed;
    });
    const QList<int32> initialSizes = splitter->sizes();
    const auto measureDrag = [&]() {
        pressGlobal = handle->mapToGlobal(handle->rect().center());
        dragOffset = 0;
        dragDirection = 1;
        QMouseEvent press(QEvent::MouseButtonPress,
                          QPointF(handle->rect().center()),
                          QPointF(pressGlobal),
                          Qt::LeftButton,
                          Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(handle, &press);
        const tests::ViewportPacingWindow window = RunWindow(drag, windowMilliseconds);
        QMouseEvent release(QEvent::MouseButtonRelease,
                            QPointF(handle->mapFromGlobal(pressGlobal + QPoint(dragOffset, 0))),
                            QPointF(pressGlobal + QPoint(dragOffset, 0)),
                            Qt::LeftButton,
                            Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(handle, &release);
        // A drag ends wherever the window ran out. Successive drags would otherwise shrink the panel, up to hiding the
        // field, and change the viewport extent that the capture takes.
        splitter->setSizes(initialSizes);
        return QJsonObject{
            {QStringLiteral("widget"), SummarizeTimeline(panelPaints, window)},
            {QStringLiteral("viewport"), SummarizeTimeline(viewportFrames, window)},
            {QStringLiteral("input"), SummarizeTimeline(inputEvents, window)},
        };
    };
    const auto measureTyping = [&]() {
        field->setFocus();
        const tests::ViewportPacingWindow window = RunWindow(type, windowMilliseconds);
        return QJsonObject{
            {QStringLiteral("widget"), SummarizeTimeline(fieldPaints, window)},
            {QStringLiteral("input"), SummarizeTimeline(inputEvents, window)},
        };
    };
    QTest::qWait(SETTLE_MILLISECONDS);
    const QList<int32> dragSizes = splitter->sizes();

    QJsonObject control{
        {QStringLiteral("drag"), measureDrag()},
        {QStringLiteral("typing"), measureTyping()},
    };
    // The capture's drag travels the control's path. From wherever the control ended, the handle can reach the
    // panel's minimum width and stay there for several events, which reads as a frame gap with nothing to repaint.
    // Restored before the capture starts, so its window still opens on the first band.
    splitter->setSizes(dragSizes);
    QTest::qWait(SETTLE_MILLISECONDS);

    // The capture under test, created only now so the Reference window does not change the control.
    // The Reference window borrows the project graph, so the graph is declared first and destroyed last.
    core::UniquePtr<tests::ViewportProjectGraph> projectGraph;
    core::UniquePtr<CaptureDriver> driver;
    if (scenario == QStringLiteral("graph"))
    {
        const QSize extent(ReadIntegerSetting("LUDUS_CAPTURE_UI_GRAPH_WIDTH", DEFAULT_GRAPH_WIDTH),
                           ReadIntegerSetting("LUDUS_CAPTURE_UI_GRAPH_HEIGHT", DEFAULT_GRAPH_HEIGHT));
        const uint32 samples = static_cast<uint32>(
            ReadIntegerSetting("LUDUS_CAPTURE_UI_SAMPLES", static_cast<int32>(DEFAULT_GRAPH_SAMPLES)));
        driver.Reset(new GraphCaptureDriver(preview,
                                            graphScene,
                                            qEnvironmentVariable("LUDUS_CAPTURE_UI_GRAPH_PACKAGE",
                                                                 QStringLiteral(LUDUS_EDITOR_POLYGONAL_LIGHT_FIXTURE)),
                                            profilePath,
                                            extent,
                                            samples));
    }
    else
    {
        renderer::ReferenceTraversal traversal = renderer::ReferenceTraversal::GpuCompute;
        WindowCaptureMode mode = WindowCaptureMode::Reference;
        if (scenario == QStringLiteral("window-graph"))
        {
            mode = WindowCaptureMode::Graph;
        }
        else if (scenario == QStringLiteral("comparison-graph"))
        {
            mode = WindowCaptureMode::GraphComparison;
        }
        else if (scenario == QStringLiteral("comparison-raster"))
        {
            mode = WindowCaptureMode::RasterComparison;
        }
        else if (scenario == QStringLiteral("rt1-native-queries"))
        {
            traversal = renderer::ReferenceTraversal::NativeQueries;
        }
        else if (scenario == QStringLiteral("rt1-cpu-oracle"))
        {
            traversal = renderer::ReferenceTraversal::CpuOracle;
        }
        else
        {
            REQUIRE(scenario == QStringLiteral("rt1-gpu-compute"));
        }
        if (mode != WindowCaptureMode::Reference)
        {
            projectGraph.Reset(new tests::ViewportProjectGraph);
            QString graphError;
            const bool hasPresented = projectGraph->Present(preview,
                                                            QStringLiteral(LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE),
                                                            mode == WindowCaptureMode::RasterComparison,
                                                            preview.GetDrawableSize(),
                                                            PREPARATION_TIMEOUT_MILLISECONDS,
                                                            graphError);
            INFO(graphError.toStdString());
            REQUIRE(hasPresented == true);
        }
        driver.Reset(new ReferenceCaptureDriver(
            preview,
            mode,
            projectGraph.Get(),
            traversal,
            ReadIntegerSetting("LUDUS_CAPTURE_UI_REFERENCE_LONG_SIDE", CAPTURE_REFERENCE_LONG_SIDE),
            ReadIntegerSetting("LUDUS_CAPTURE_UI_SAMPLES",
                               mode == WindowCaptureMode::Graph || mode == WindowCaptureMode::GraphComparison
                                   ? CAPTURE_WINDOW_GRAPH_SAMPLES
                                   : CAPTURE_REFERENCE_SAMPLES),
            ReadIntegerSetting("LUDUS_CAPTURE_UI_REFERENCE_DEPTH", CAPTURE_REFERENCE_DEPTH)));
        host.activateWindow();
    }
    REQUIRE(driver.Get() != nullptr);

    // Interaction while the capture renders, then its completion.
    QString error;
    const bool isStarted = driver->Start(error);
    INFO(error.toStdString());
    REQUIRE(isStarted == true);
    REQUIRE(QTest::qWaitFor([&driver]() { return driver->IsRendering() == true || driver->IsRunning() == false; },
                            PREPARATION_TIMEOUT_MILLISECONDS) == true);
    INFO(QJsonDocument(driver->Describe()).toJson().toStdString());
    REQUIRE(driver->IsRendering() == true);
    QJsonObject during{
        {QStringLiteral("drag"), measureDrag()},
        {QStringLiteral("typing"), measureTyping()},
    };
    const bool hasOutlastedInteraction = driver->IsRunning() == true;
    REQUIRE(QTest::qWaitFor([&driver]() { return driver->IsRunning() == false; },
                            completionMinutes * MILLISECONDS_PER_MINUTE) == true);
    const QJsonObject completed = driver->Describe();

    // Stop: press Stop mid-capture, then type a key and nudge the splitter, and time the next paint and frame.
    const bool isRestarted = driver->Start(error);
    INFO(error.toStdString());
    REQUIRE(isRestarted == true);
    REQUIRE(QTest::qWaitFor([&driver]() { return driver->IsRendering() == true || driver->IsRunning() == false; },
                            PREPARATION_TIMEOUT_MILLISECONDS) == true);
    QTest::qWait(STOP_AFTER_MILLISECONDS);
    const bool wasRunningAtStop = driver->IsRunning();
    field->setFocus();
    const uint64 stopTicks = time::NowTicks();
    driver->Stop();
    const uint64 stoppedTicks = time::NowTicks();
    QTest::keyClick(field, 'z');
    const QList<int32> sizes = splitter->sizes();
    splitter->setSizes({sizes[0] + 1, sizes[1] - 1});
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return fieldPaints.FindFirstAfter(stoppedTicks) != 0 &&
                           viewportFrames.FindFirstAfter(stoppedTicks) != 0;
                },
                STOP_RESPONSE_TIMEOUT_MILLISECONDS) == true);
    const uint64 fieldResponse = fieldPaints.FindFirstAfter(stoppedTicks) - stopTicks;
    const uint64 viewportResponse = viewportFrames.FindFirstAfter(stoppedTicks) - stopTicks;
    const QJsonObject stop{
        {QStringLiteral("wasRunning"), wasRunningAtStop},
        {QStringLiteral("stopCallMilliseconds"), ToMilliseconds(stoppedTicks - stopTicks)},
        {QStringLiteral("fieldResponseMilliseconds"), ToMilliseconds(fieldResponse)},
        {QStringLiteral("viewportResponseMilliseconds"), ToMilliseconds(viewportResponse)},
        {QStringLiteral("isWithinBudget"),
         fieldResponse <= UI_BUDGET_MILLISECONDS * NANOSECONDS_PER_MILLISECOND_INTEGER &&
             viewportResponse <= UI_BUDGET_MILLISECONDS * NANOSECONDS_PER_MILLISECOND_INTEGER},
    };
    driver.Reset();
    projectGraph.Reset();
    preview.Stop();

    const QJsonObject record{
        {QStringLiteral("scenario"), scenario},
        {QStringLiteral("budgetMilliseconds"), static_cast<qint64>(UI_BUDGET_MILLISECONDS)},
        {QStringLiteral("inputIntervalMilliseconds"), INPUT_INTERVAL_MILLISECONDS},
        {QStringLiteral("windowMilliseconds"), windowMilliseconds},
        {QStringLiteral("emissiveTriangles"), static_cast<qint64>(lamps)},
        {QStringLiteral("pointLights"), tests::LAMP_COUNT},
        {QStringLiteral("host"), hostRecord},
        {QStringLiteral("control"), control},
        {QStringLiteral("capture"), during},
        {QStringLiteral("captureOutlastedInteraction"), hasOutlastedInteraction},
        {QStringLiteral("completed"), completed},
        {QStringLiteral("stop"), stop},
    };
    const QByteArray json = QJsonDocument(record).toJson(QJsonDocument::Indented);
    const QString recordPath = qEnvironmentVariable("LUDUS_CAPTURE_UI_RECORD");
    if (recordPath.isEmpty() == false)
    {
        QFile file(recordPath);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(file.write(json) == json.size());
    }
    WARN(json.toStdString());
    // A measurement, not a gate: the record must be complete, and the capture must have covered the interaction.
    CHECK(hasOutlastedInteraction == true);
    CHECK(wasRunningAtStop == true);
}
