// The Reference window converts and compares its images a few rows at a time (#4026). These cases check that the
// sliced results equal the whole-image conversions, on real captures and through the window.

#include "internal/reference_capture_window.h"
#include "internal/reference_comparison.h"
#include "internal/reference_comparison_pass.h"
#include "internal/reference_display_pass.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/saved_graph_comparison_view.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_reference_capture.h"
#include "viewport_fixture.h"
#include "viewport_project_graph.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/rhi/ray.h>
#include <ludus/graphics/rhi/rhi.h>

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QSize>
#include <QSpinBox>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

namespace
{
constexpr int32 VIEWPORT_EXTENT = 64;
constexpr int32 TEST_LONG_SIDE = 48;
constexpr int32 TEST_SAMPLES = 2;
constexpr int32 TEST_DEPTH = 2;
/// Bound for preparing the graph's pipelines and for one small capture on a loaded machine.
constexpr int32 TIMEOUT_MILLISECONDS = 120000;

/// The lit sample World on an offscreen viewport device, with a project graph the Reference window can capture.
class WindowFixture final
{
public:
    /// Skips the test where the device cannot run the graph.
    explicit WindowFixture(bool shouldForceRaster)
    {
        rhi::Shutdown();
        REQUIRE(mDirectory.isValid() == true);
        RenderScene scene;
        tests::MakeLitScene(mDirectory.path(), scene);
        mPreview.Resize(VIEWPORT_EXTENT, VIEWPORT_EXTENT);
        REQUIRE(mPreview.SetScene(scene) == true);
        REQUIRE(mPreview.Start() == true);
        if (mPreview.AdmitOffscreenDevice() == false)
        {
            SKIP("No offscreen viewport GPU adapter");
        }
        rhi::RayCapabilities capabilities;
        if (shouldForceRaster == false &&
            (rhi::GetRayCapabilities(mPreview.GetDevice(), capabilities) != rhi::RasterStatus::Ready ||
             capabilities.MaxRays == 0))
        {
            SKIP("[capability-unavailable:inline-ray-queries] The progressive ray fixture needs native ray queries");
        }
        QString error;
        const bool hasPresented = mGraph.Present(mPreview,
                                                 QStringLiteral(LUDUS_EDITOR_PROGRESSIVE_RAY_FIXTURE),
                                                 shouldForceRaster,
                                                 QSize(VIEWPORT_EXTENT, VIEWPORT_EXTENT),
                                                 TIMEOUT_MILLISECONDS,
                                                 error);
        INFO(error.toStdString());
        REQUIRE(hasPresented == true);
    }

    [[nodiscard]] RenderPreview& GetPreview() noexcept
    {
        return mPreview;
    }
    [[nodiscard]] RendererWorkspace& GetWorkspace() noexcept
    {
        return mGraph.GetWorkspace();
    }

private:
    QTemporaryDir mDirectory;
    RenderPreview mPreview;
    tests::ViewportProjectGraph mGraph;
};

template <typename Widget>
Widget& FindControl(const ReferenceCaptureWindow& window, const char* name)
{
    Widget* widgetOrNull = window.findChild<Widget*>(QString::fromLatin1(name));
    INFO(name);
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// Capture through the window's controls and wait for CaptureFinished.
void CaptureInWindow(ReferenceCaptureWindow& inoutWindow, bool shouldCaptureGraph, bool shouldCompare)
{
    FindControl<QSpinBox>(inoutWindow, "referenceLongSide").setValue(TEST_LONG_SIDE);
    FindControl<QSpinBox>(inoutWindow, "referenceSamples").setValue(TEST_SAMPLES);
    FindControl<QSpinBox>(inoutWindow, "referenceGraphSamples").setValue(TEST_SAMPLES);
    FindControl<QSpinBox>(inoutWindow, "referenceMaxDepth").setValue(TEST_DEPTH);
    if (shouldCaptureGraph == true)
    {
        FindControl<QComboBox>(inoutWindow, "referenceSource").setCurrentIndex(CAPTURE_SOURCE_GRAPH_INDEX);
    }
    QComboBox& traversal = FindControl<QComboBox>(inoutWindow, "referenceTraversal");
    const int32 oracle = static_cast<int32>(renderer::ReferenceTraversal::CpuOracle);
    traversal.setCurrentIndex(oracle);
    Q_EMIT traversal.activated(oracle);
    if (shouldCompare == true)
    {
        FindControl<QPushButton>(inoutWindow, "referenceCompareWith").click();
    }
    QSignalSpy finished(&inoutWindow, &ReferenceCaptureWindow::CaptureFinished);
    const bool hasStarted = inoutWindow.StartCapture();
    INFO(inoutWindow.GetStatusText().toStdString());
    REQUIRE(hasStarted == true);
    REQUIRE(finished.wait(TIMEOUT_MILLISECONDS) == true);
}

/// Every statistic, exactly: the sums of a sliced comparison run in the same order as a whole-image one's.
void CheckEqualComparisons(const ReferenceComparison& actual, const ReferenceComparison& expected)
{
    CHECK(MakeReferenceComparisonJson(actual) == MakeReferenceComparisonJson(expected));
    CHECK(actual.MeanAbsoluteError == expected.MeanAbsoluteError);
    CHECK(actual.RootMeanSquareError == expected.RootMeanSquareError);
    CHECK(actual.MeanSignedLuminanceError == expected.MeanSignedLuminanceError);
    CHECK(actual.RelativeMeanSquareError == expected.RelativeMeanSquareError);
    CHECK(actual.PeakSignalToNoiseRatio == expected.PeakSignalToNoiseRatio);
}

/// Compare the finished captures of a window over the whole image at once.
void CompareWholeImages(const ReferenceCaptureWindow& window, ReferenceComparison& outComparison, QImage& outDifference)
{
    Array<renderer::ReferencePixel> pixels;
    renderer::ReferenceCaptureInfo information;
    QString error;
    REQUIRE(window.GetCapture().CopyPixels(pixels, error) == true);
    REQUIRE(window.GetCapture().GetInfo(information) == true);
    const renderer::RenderGraphCaptureInfo graph = window.GetGraphCapture().GetInfo();
    REQUIRE(CompareGraphCaptureWithReference({pixels.GetData(), pixels.GetSize()},
                                             information,
                                             false,
                                             window.GetGraphCapture().GetPixels(),
                                             graph.Width,
                                             graph.Height,
                                             window.GetDisplayTransform(),
                                             outComparison,
                                             outDifference,
                                             error) == true);
}

/// Run a pass with no time budget, so every call converts one block of rows.
template <typename AdvancePass>
int32 CountSlices(const AdvancePass& advancePass)
{
    int32 slices = 1;
    while (advancePass() == ReferenceDisplayPassStatus::Converting)
    {
        ++slices;
        REQUIRE(slices <= TEST_LONG_SIDE);
    }
    return slices;
}

void CheckReopenedComparison(const QString& path, const ReferenceComparison& comparison)
{
    QWidget parent;
    QString error;
    SavedGraphComparisonView* viewOrNull = CreateSavedGraphComparisonView(
        ReferenceCaptureWindow::GetComparisonPath(path, QStringLiteral("comparison.json")),
        &parent,
        error);
    INFO(error.toStdString());
    REQUIRE(viewOrNull != nullptr);
    constexpr int32 IMAGE_COUNT = 3;
    CHECK(viewOrNull->findChildren<QLabel*>(QStringLiteral("savedComparisonThumbnail")).size() == IMAGE_COUNT);
    constexpr int32 METRIC_PRECISION = 6;
    const QString expected = QString::number(comparison.RootMeanSquareError, 'g', METRIC_PRECISION);
    bool hasMetric = false;
    for (const QLabel* label : viewOrNull->findChildren<QLabel*>())
    {
        if (label->text().contains(QStringLiteral("RMSE")) == true && label->text().contains(expected) == true)
        {
            hasMetric = true;
        }
    }
    CHECK(hasMetric == true);
}
} // namespace

TEST_CASE("The Render graph source shows and saves the whole-image conversion of its final pixels",
          "[editor][render-graph][reference-capture][capture-refresh]")
{
    WindowFixture fixture(false);
    ReferenceCaptureWindow window(&fixture.GetPreview());
    window.SetProjectGraph(&fixture.GetWorkspace());
    CaptureInWindow(window, true, false);
    INFO(window.GetStatusText().toStdString());
    REQUIRE(window.IsCapturingGraph() == true);
    const ViewportGraphCapture& capture = window.GetGraphCapture();
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    const QImage whole = capture.MakeDisplayImage(window.GetDisplayTransform());
    REQUIRE(whole.isNull() == false);
    CHECK(window.GetImage() == whole);
    CHECK(FindControl<QPushButton>(window, "referenceSave").isEnabled() == true);
    CHECK(FindControl<QPushButton>(window, "referenceStop").isEnabled() == false);

    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("graph.lurgcap"));
    QString error;
    REQUIRE(window.SaveCapture(path, error) == true);
    const QImage saved(ViewportGraphCapture::GetDisplayImagePath(path));
    CHECK(saved.convertToFormat(whole.format()) == whole);

    // The same pixels in slices: the unfinished image is withheld, and the finished one is the same.
    ReferenceDisplayPass pass;
    REQUIRE(pass.Begin(capture) == true);
    CHECK(pass.TakeImage().isNull() == true);
    const int32 slices = CountSlices([&]() { return pass.Advance(capture, window.GetDisplayTransform(), 0); });
    CHECK(slices == (whole.height() + REFERENCE_DISPLAY_ROWS_PER_BLOCK - 1) / REFERENCE_DISPLAY_ROWS_PER_BLOCK);
    CHECK(pass.TakeImage() == whole);

    // Rows outside the image or an image of another size are refused before anything is written.
    QImage target(whole.size(), QImage::Format_RGB32);
    target.fill(Qt::magenta);
    const QImage untouched = target.copy();
    const ViewportDisplayTransform& display = window.GetDisplayTransform();
    CHECK(capture.EncodeDisplayRows(display, whole.height(), 1, target, error) == false);
    CHECK(capture.EncodeDisplayRows(display, -1, 1, target, error) == false);
    CHECK(capture.EncodeDisplayRows(display, 0, 0, target, error) == false);
    CHECK(target == untouched);
    QImage other(whole.size() + QSize(1, 0), QImage::Format_RGB32);
    CHECK(capture.EncodeDisplayRows(display, 0, 1, other, error) == false);
}

TEST_CASE("A comparison in the Reference window equals the whole-image comparison of its final pixels",
          "[editor][render-graph][reference-capture][reference-comparison][capture-refresh]")
{
    WindowFixture fixture(false);
    ReferenceCaptureWindow window(&fixture.GetPreview());
    window.SetProjectGraph(&fixture.GetWorkspace());
    CaptureInWindow(window, false, true);
    INFO(window.GetStatusText().toStdString());
    REQUIRE(window.IsGraphComparison() == true);
    REQUIRE(window.GetCapture().GetPhase() == ViewportReferencePhase::Complete);
    REQUIRE(window.HasComparison() == true);
    ReferenceComparison whole;
    QImage difference;
    CompareWholeImages(window, whole, difference);
    CHECK(whole.IsReferenceComplete == true);
    CheckEqualComparisons(window.GetComparison(), whole);
    CHECK(window.GetDifferenceImage() == difference);
    const ViewportGraphCapture& capture = window.GetGraphCapture();
    CHECK(window.GetRasterImage() == capture.MakeDisplayImage(window.GetDisplayTransform()));
    QImage reference;
    QString error;
    REQUIRE(window.GetCapture().CopyDisplayImage(reference, error) == true);
    CHECK(window.GetImage() == reference);

    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("reference.luhdr"));
    REQUIRE(window.SaveCapture(path, error) == true);
    const QImage saved(ReferenceCaptureWindow::GetComparisonPath(path, QStringLiteral("difference.png")));
    CHECK(saved.convertToFormat(difference.format()) == difference);
    QFile report(ReferenceCaptureWindow::GetComparisonPath(path, QStringLiteral("comparison.json")));
    REQUIRE(report.open(QIODevice::ReadOnly) == true);
    CHECK(QJsonDocument::fromJson(report.readAll()).object().value(QStringLiteral("metrics")).toObject() ==
          QJsonDocument::fromJson(QJsonDocument(MakeReferenceComparisonJson(whole)).toJson()).object());

    CheckReopenedComparison(path, whole);

    // The same pixels in slices.
    ReferenceComparisonPass pass;
    REQUIRE(pass.Begin(window.GetCapture(), capture, window.GetDisplayTransform()) == true);
    ReferenceComparison sliced;
    QImage slicedDifference;
    CHECK(pass.TakeResult(sliced, slicedDifference) == false);
    const int32 slices = CountSlices([&]() { return pass.Advance(window.GetCapture(), capture, 0); });
    CHECK(slices == (difference.height() + REFERENCE_DISPLAY_ROWS_PER_BLOCK - 1) / REFERENCE_DISPLAY_ROWS_PER_BLOCK);
    REQUIRE(pass.TakeResult(sliced, slicedDifference) == true);
    CHECK(pass.GetStatus() == ReferenceDisplayPassStatus::Idle);
    CheckEqualComparisons(sliced, whole);
    CHECK(slicedDifference == difference);

    // Stopping releases both captures, so a pass over them fails instead of returning a partial comparison.
    REQUIRE(pass.Begin(window.GetCapture(), capture, window.GetDisplayTransform()) == true);
    REQUIRE(pass.Advance(window.GetCapture(), capture, 0) == ReferenceDisplayPassStatus::Converting);
    window.StopCapture();
    CHECK(pass.Advance(window.GetCapture(), capture, 0) == ReferenceDisplayPassStatus::Failed);
    CHECK(pass.GetError().isEmpty() == false);
    CHECK(pass.TakeResult(sliced, slicedDifference) == false);
    pass.Cancel();
    CHECK(pass.Begin(window.GetCapture(), capture, window.GetDisplayTransform()) == false);
}

TEST_CASE("A comparison with one raster frame equals the whole-image comparison of its final pixels",
          "[editor][render-graph][reference-capture][reference-comparison][capture-refresh]")
{
    WindowFixture fixture(true);
    ReferenceCaptureWindow window(&fixture.GetPreview());
    window.SetProjectGraph(&fixture.GetWorkspace());
    CaptureInWindow(window, false, true);
    INFO(window.GetStatusText().toStdString());
    REQUIRE(window.IsGraphComparison() == false);
    REQUIRE(window.HasComparison() == true);
    // The raster side is stored as displayed, so its image holds the texels the comparison read.
    REQUIRE(window.GetComparison().Space == ReferenceComparisonSpace::Display);
    const QImage frame = window.GetRasterImage().convertToFormat(QImage::Format_RGBA8888);
    InspectedTexture raster;
    raster.Encoding = TexelEncoding::Rgba8Unorm;
    raster.Width = static_cast<uint32>(frame.width());
    raster.Height = static_cast<uint32>(frame.height());
    for (int32 y = 0; y < frame.height(); ++y)
    {
        raster.Bytes.append(reinterpret_cast<const char*>(frame.constScanLine(y)), qsizetype{frame.width()} * 4);
    }
    Array<renderer::ReferencePixel> pixels;
    renderer::ReferenceCaptureInfo information;
    QString error;
    REQUIRE(window.GetCapture().CopyPixels(pixels, error) == true);
    REQUIRE(window.GetCapture().GetInfo(information) == true);
    ReferenceComparison whole;
    QImage difference;
    REQUIRE(CompareRasterWithReference({pixels.GetData(), pixels.GetSize()},
                                       information,
                                       false,
                                       raster,
                                       window.GetDisplayTransform(),
                                       whole,
                                       difference,
                                       error) == true);
    CheckEqualComparisons(window.GetComparison(), whole);
    CHECK(window.GetDifferenceImage() == difference);
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("edited.light.luhdr"));
    REQUIRE(window.SaveCapture(path, error) == true);
    CheckReopenedComparison(path, whole);
}
