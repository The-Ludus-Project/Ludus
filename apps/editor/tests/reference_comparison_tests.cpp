#include "internal/reference_comparison.h"
#include "internal/render_scene.h"
#include "internal/texture_inspection.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_raster_capture.h"
#include "internal/viewport_reference_capture.h"
#include "internal/virtual_camera.h"
#include "viewport_fixture.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/rhi.h>

#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;

namespace
{
constexpr uint32 IMAGE_WIDTH = 2;
constexpr uint32 IMAGE_HEIGHT = 2;
constexpr usize RGBA_CHANNELS = 4;
constexpr usize HALF_BYTES = 2;
/// IEEE binary16 encodings of the values the linear tests use.
constexpr uint16 HALF_ZERO = 0x0000;
constexpr uint16 HALF_ONE = 0x3C00;
constexpr uint16 HALF_TWO = 0x4000;
constexpr int32 BYTE_MAXIMUM = 255;
/// Eight-bit rounding bounds a display-space error by half a level.
constexpr float64 EIGHT_BIT_ROUNDING = 0.5 / 255;
/// That rounding as drawn in the difference image, which saturates at REFERENCE_DIFFERENCE_FULL_SCALE.
constexpr int32 DIFFERENCE_ROUNDING_LEVELS = 2;
constexpr uint32 TEST_SAMPLES = 2;
constexpr uint32 TEST_DEPTH = 3;
constexpr uint32 TEST_LONG_SIDE = 24;
constexpr int64 CAPTURE_TIMEOUT_MILLISECONDS = 120000;
/// Extent of the saved World baselines' authored targets.
constexpr int32 SAVED_WORLD_WIDTH = 96;
constexpr int32 SAVED_WORLD_HEIGHT = 64;
constexpr uint64 TEST_SERVICE_BUDGET_NANOSECONDS = 50'000'000;
constexpr uint32 POLL_MICROSECONDS = 200;

/// Relative luminance of an eight-bit sRGB pixel, with Rec. 709 weights.
float32 ComputePixelLuminance(QRgb pixel)
{
    const math::Vector3 weights{0.2126F, 0.7152F, 0.0722F};
    const QColor colour(pixel);
    return math::Dot(weights,
                     math::Vector3{math::DecodeSrgb(colour.redF()),
                                   math::DecodeSrgb(colour.greenF()),
                                   math::DecodeSrgb(colour.blueF())});
}

QVector<renderer::ReferencePixel> MakeReference(float32 radiance)
{
    renderer::ReferencePixel pixel;
    pixel.Radiance = {radiance, radiance, radiance};
    pixel.Samples = TEST_SAMPLES;
    return QVector<renderer::ReferencePixel>(static_cast<qsizetype>(IMAGE_WIDTH * IMAGE_HEIGHT), pixel);
}

InspectedTexture MakeRgba8(uint8 value)
{
    InspectedTexture texture;
    texture.Encoding = TexelEncoding::Rgba8Unorm;
    texture.Width = IMAGE_WIDTH;
    texture.Height = IMAGE_HEIGHT;
    texture.Bytes =
        QByteArray(static_cast<qsizetype>(IMAGE_WIDTH * IMAGE_HEIGHT * RGBA_CHANNELS), static_cast<char>(value));
    return texture;
}

InspectedTexture MakeRgba16Float(uint16 halfBits)
{
    InspectedTexture texture;
    texture.Encoding = TexelEncoding::Rgba16Float;
    texture.Width = IMAGE_WIDTH;
    texture.Height = IMAGE_HEIGHT;
    for (usize i = 0; i < IMAGE_WIDTH * IMAGE_HEIGHT * RGBA_CHANNELS; ++i)
    {
        texture.Bytes.append(static_cast<char>(halfBits & 0xFFU));
        texture.Bytes.append(static_cast<char>(halfBits >> 8U));
    }
    REQUIRE(static_cast<usize>(texture.Bytes.size()) == IMAGE_WIDTH * IMAGE_HEIGHT * RGBA_CHANNELS * HALF_BYTES);
    return texture;
}

bool Compare(const QVector<renderer::ReferencePixel>& reference,
             const InspectedTexture& raster,
             ReferenceComparison& outComparison,
             QImage& outDifference,
             QString& outError)
{
    renderer::ReferenceCaptureInfo information;
    information.Width = IMAGE_WIDTH;
    information.Height = IMAGE_HEIGHT;
    information.TargetSamples = TEST_SAMPLES;
    return CompareRasterWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                      information,
                                      false,
                                      raster,
                                      ViewportDisplayTransform{},
                                      outComparison,
                                      outDifference,
                                      outError);
}

/// One headless device per test; RHI is a process-wide session.
struct DeviceFixture final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    bool IsAvailable = false;
    DeviceFixture()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo failure;
        IsAvailable = rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, Device, Surface, &failure) ==
                      rhi::DeviceStatus::Ready;
        if (IsAvailable == false)
        {
            REQUIRE(failure.Error == rhi::StartupError::AdapterUnavailable);
        }
    }
    ~DeviceFixture()
    {
        if (IsAvailable == true)
        {
            static_cast<void>(rhi::DestroyDevice(Device));
        }
        rhi::Shutdown();
    }
    DeviceFixture(const DeviceFixture&) = delete;
    DeviceFixture& operator=(const DeviceFixture&) = delete;
};
} // namespace

TEST_CASE("Display comparison of the reference's own display encoding has only rounding error",
          "[editor][reference-comparison]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(Compare(reference, MakeRgba8(EncodeReferenceDisplayChannel(1)), comparison, difference, error) == true);
    CHECK(comparison.Space == ReferenceComparisonSpace::Display);
    CHECK(comparison.ComparedPixels == IMAGE_WIDTH * IMAGE_HEIGHT);
    CHECK(comparison.MinimumReferenceSamples == TEST_SAMPLES);
    CHECK(comparison.MaximumAbsoluteError <= EIGHT_BIT_ROUNDING);
    CHECK(comparison.VisiblyDifferentFraction == 0);
    CHECK(comparison.PeakSignalToNoiseRatio > 50);
    CHECK(difference.size() == QSize(IMAGE_WIDTH, IMAGE_HEIGHT));
    // Half an eight-bit level, scaled to the difference image's full-scale range, rounds to two.
    CHECK(qRed(difference.pixel(0, 0)) + qBlue(difference.pixel(0, 0)) <= DIFFERENCE_ROUNDING_LEVELS);
}

TEST_CASE("Display comparison exposes the reference with the viewport output's transform",
          "[editor][reference-comparison][exposure]")
{
    // Physical daylight radiance that a physical camera exposes to a grey of 0.3.
    constexpr float32 DAYLIGHT_RADIANCE = 3000;
    constexpr float32 EXPOSED_GREY = 0.3F;
    const ViewportDisplayTransform display{ .Exposure = EXPOSED_GREY / DAYLIGHT_RADIANCE };
    const QVector<renderer::ReferencePixel> reference = MakeReference(DAYLIGHT_RADIANCE);
    renderer::ReferenceCaptureInfo information;
    information.Width = IMAGE_WIDTH;
    information.Height = IMAGE_HEIGHT;
    information.TargetSamples = TEST_SAMPLES;
    const InspectedTexture raster = MakeRgba8(EncodeReferenceDisplayChannel(EXPOSED_GREY));
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareRasterWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                       information,
                                       false,
                                       raster,
                                       display,
                                       comparison,
                                       difference,
                                       error) == true);
    CHECK(comparison.MaximumAbsoluteError <= EIGHT_BIT_ROUNDING);
    CHECK(comparison.VisiblyDifferentFraction == 0);
    // At exposure one the same reference saturates, and the correctly exposed output reads as far darker.
    REQUIRE(Compare(reference, raster, comparison, difference, error) == true);
    CHECK(comparison.MeanSignedLuminanceError < 0);
    CHECK(comparison.VisiblyDifferentFraction == 1);
}

TEST_CASE("A darker raster reports negative luminance bias and a blue difference", "[editor][reference-comparison]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(Compare(reference, MakeRgba8(0), comparison, difference, error) == true);
    const float64 expected = static_cast<float64>(EncodeReferenceDisplayValue(1));
    CHECK(comparison.MeanAbsoluteError == Catch::Approx(expected));
    CHECK(comparison.RootMeanSquareError == Catch::Approx(expected));
    CHECK(comparison.MaximumAbsoluteError == Catch::Approx(expected));
    CHECK(comparison.MeanSignedLuminanceError == Catch::Approx(-expected));
    CHECK(comparison.VisiblyDifferentFraction == 1);
    CHECK(qBlue(difference.pixel(1, 1)) == BYTE_MAXIMUM);
    CHECK(qRed(difference.pixel(1, 1)) == 0);
    const QJsonObject json = MakeReferenceComparisonJson(comparison);
    CHECK(json.value(QStringLiteral("space")).toString() == QStringLiteral("display"));
    CHECK(json.contains(QStringLiteral("peakSignalToNoiseRatio")) == true);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("darker")) == true);
}

TEST_CASE("Equal gains and losses look equally strong in the difference image", "[editor][reference-comparison]")
{
    constexpr int32 BASELINE_GREY = 100;
    // The smallest eight-bit step that counts as visibly different, and one beyond full scale.
    const int32 step = GENERATE(13, 70);
    CAPTURE(step);
    QImage baseline(2, 1, QImage::Format_RGB32);
    baseline.fill(qRgb(BASELINE_GREY, BASELINE_GREY, BASELINE_GREY));
    QImage candidate(baseline.size(), baseline.format());
    candidate.setPixel(0, 0, qRgb(BASELINE_GREY + step, BASELINE_GREY + step, BASELINE_GREY + step));
    candidate.setPixel(1, 0, qRgb(BASELINE_GREY - step, BASELINE_GREY - step, BASELINE_GREY - step));
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareDisplayImages(baseline, candidate, {}, comparison, difference, error) == true);
    REQUIRE(comparison.VisiblyDifferentFraction == 1);
    const QRgb brighter = difference.pixel(0, 0);
    const QRgb darker = difference.pixel(1, 0);
    CHECK(qRed(brighter) > qBlue(brighter));
    CHECK(qBlue(darker) > qRed(darker));
    // Equal luminance means equal CIELAB lightness. Rounding to eight bits moves the faint pair by a few percent.
    constexpr float32 LUMINANCE_TOLERANCE = 0.06F;
    CHECK(ComputePixelLuminance(darker) == Catch::Approx(ComputePixelLuminance(brighter)).epsilon(LUMINANCE_TOLERANCE));
}

TEST_CASE("Linear comparison uses raw radiance and relative MSE for RGBA16F output", "[editor][reference-comparison]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(Compare(reference, MakeRgba16Float(HALF_ONE), comparison, difference, error) == true);
    CHECK(comparison.Space == ReferenceComparisonSpace::Linear);
    CHECK(comparison.MeanAbsoluteError == 0);
    CHECK(comparison.RelativeMeanSquareError == 0);

    REQUIRE(Compare(reference, MakeRgba16Float(HALF_TWO), comparison, difference, error) == true);
    CHECK(comparison.MeanAbsoluteError == Catch::Approx(1));
    CHECK(comparison.MeanSignedLuminanceError == Catch::Approx(1));
    CHECK(comparison.RelativeMeanSquareError == Catch::Approx(1 / (1 + REFERENCE_RELATIVE_ERROR_EPSILON)));
    // The viewport's tone curve compresses highlights: 1 and 2 display 0.94 and 0.98, closer than the visible
    // threshold even though the linear error is one, so the difference image is faint but not empty.
    CHECK(comparison.VisiblyDifferentFraction == 0);
    CHECK(qRed(difference.pixel(0, 0)) > 0);
    CHECK(MakeReferenceComparisonJson(comparison).contains(QStringLiteral("relativeMeanSquareError")) == true);
}

TEST_CASE("Pixels without reference samples are excluded and shown grey", "[editor][reference-comparison]")
{
    QVector<renderer::ReferencePixel> reference = MakeReference(1);
    reference[0].Samples = 0;
    reference[0].Radiance = {};
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(Compare(reference, MakeRgba16Float(HALF_ONE), comparison, difference, error) == true);
    CHECK(comparison.ComparedPixels == IMAGE_WIDTH * IMAGE_HEIGHT - 1);
    CHECK(comparison.IsReferenceComplete == false);
    CHECK(comparison.MinimumImageSamples == 0);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("INCOMPLETE")) == true);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("3/4 pixels sampled (75.0%)")) == true);
    CHECK(MakeReferenceComparisonJson(comparison).value(QStringLiteral("referenceComplete")).toBool() == false);
    CHECK(comparison.MeanAbsoluteError == 0);
    CHECK(qRed(difference.pixel(0, 0)) == qBlue(difference.pixel(0, 0)));
    CHECK(qRed(difference.pixel(0, 0)) > 0);

    for (renderer::ReferencePixel& pixel : reference)
    {
        pixel.Samples = 0;
    }
    const ReferenceComparison previous = comparison;
    CHECK(Compare(reference, MakeRgba16Float(HALF_ZERO), comparison, difference, error) == false);
    CHECK(error.contains(QStringLiteral("No reference pixel")) == true);
    CHECK(comparison.ComparedPixels == previous.ComparedPixels);
}

TEST_CASE("A graph capture compares its linear means with the reference and skips unsampled pixels",
          "[editor][reference-comparison][render-graph-capture]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    renderer::ReferenceCaptureInfo information;
    information.Width = IMAGE_WIDTH;
    information.Height = IMAGE_HEIGHT;
    information.TargetSamples = TEST_SAMPLES;
    constexpr float32 BRIGHTER = 1.5F;
    QVector<renderer::RenderGraphCapturePixel> capture(IMAGE_WIDTH * IMAGE_HEIGHT,
                                                       {{BRIGHTER, BRIGHTER, BRIGHTER}, TEST_SAMPLES});
    // A pixel that latched a failure before its first sample has nothing to compare.
    capture[0].Samples = 0;
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareGraphCaptureWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                             information,
                                             false,
                                             {capture.constData(), static_cast<usize>(capture.size())},
                                             IMAGE_WIDTH,
                                             IMAGE_HEIGHT,
                                             ViewportDisplayTransform{},
                                             comparison,
                                             difference,
                                             error) == true);
    CHECK(comparison.Space == ReferenceComparisonSpace::Linear);
    CHECK(comparison.ComparedPixels == IMAGE_WIDTH * IMAGE_HEIGHT - 1);
    CHECK(comparison.MeanAbsoluteError == Catch::Approx(BRIGHTER - 1));
    CHECK(comparison.MeanSignedLuminanceError > 0);
    CHECK(qRed(difference.pixel(0, 0)) == qBlue(difference.pixel(0, 0)));
    CHECK(qRed(difference.pixel(1, 1)) > 0);
    // A capture of another extent is rejected without touching the outputs.
    const ReferenceComparison before = comparison;
    CHECK(CompareGraphCaptureWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                           information,
                                           false,
                                           {capture.constData(), static_cast<usize>(capture.size())},
                                           IMAGE_WIDTH + 1,
                                           IMAGE_HEIGHT,
                                           ViewportDisplayTransform{},
                                           comparison,
                                           difference,
                                           error) == false);
    CHECK(error.contains(QStringLiteral("graph capture")) == true);
    CHECK(comparison.MeanAbsoluteError == before.MeanAbsoluteError);
}

TEST_CASE("Comparing rows in groups equals comparing the whole image", "[editor][reference-comparison]")
{
    constexpr uint32 WIDTH = 13;
    constexpr uint32 HEIGHT = 11;
    constexpr usize COUNT = usize{WIDTH} * HEIGHT;
    // Values whose sums round differently in another order, and a few pixels without samples on either side.
    constexpr float32 RADIANCE_STEP = .0371F;
    constexpr uint32 UNSAMPLED_REFERENCE_PERIOD = 17;
    constexpr uint32 UNSAMPLED_CAPTURE_PERIOD = 23;
    QVector<renderer::ReferencePixel> reference;
    QVector<renderer::RenderGraphCapturePixel> capture;
    InspectedTexture raster;
    raster.Encoding = TexelEncoding::Rgba8Unorm;
    raster.Width = WIDTH;
    raster.Height = HEIGHT;
    for (uint32 index = 0; index < COUNT; ++index)
    {
        const float32 value = RADIANCE_STEP * static_cast<float32>(index * index % COUNT);
        renderer::ReferencePixel pixel;
        pixel.Radiance = {value, value / 3, value * value};
        pixel.Samples = index % UNSAMPLED_REFERENCE_PERIOD == 0 ? 0 : TEST_SAMPLES + index;
        reference.append(pixel);
        capture.append({{value / 3, value, 1 / (1 + value)}, index % UNSAMPLED_CAPTURE_PERIOD == 0 ? 0 : TEST_SAMPLES});
        for (usize channel = 0; channel < RGBA_CHANNELS; ++channel)
        {
            raster.Bytes.append(static_cast<char>(index * (channel + 1) % BYTE_MAXIMUM));
        }
    }
    renderer::ReferenceCaptureInfo information;
    information.Width = WIDTH;
    information.Height = HEIGHT;
    information.TargetSamples = TEST_SAMPLES;
    const BorrowedView<const renderer::ReferencePixel> pixels(reference.constData(), COUNT);
    const BorrowedView<const renderer::RenderGraphCapturePixel> graph(capture.constData(), COUNT);
    ViewportDisplayTransform display;
    display.Exposure = 2;
    const bool isGraph = GENERATE(false, true);
    const uint32 group = GENERATE(1U, 4U, 11U);
    CAPTURE(isGraph, group);
    ReferenceComparison whole;
    QImage wholeDifference;
    QString error;
    const bool isCompared =
        isGraph == true
            ? CompareGraphCaptureWithReference(pixels,
                                               information,
                                               false,
                                               graph,
                                               WIDTH,
                                               HEIGHT,
                                               display,
                                               whole,
                                               wholeDifference,
                                               error)
            : CompareRasterWithReference(pixels, information, false, raster, display, whole, wholeDifference, error);
    REQUIRE(isCompared == true);
    CHECK(whole.ComparedPixels < COUNT);

    ReferenceComparisonRows rows;
    REQUIRE((isGraph == true ? BeginGraphComparison(information, false, graph, WIDTH, HEIGHT, display, rows, error)
                             : BeginRasterComparison(information, false, raster, display, rows, error)) == true);
    const auto compareRows = [&](BorrowedView<const renderer::ReferencePixel> referenceRows) {
        return isGraph == true ? CompareGraphRows(referenceRows, graph, rows)
                               : CompareRasterRows(referenceRows, raster, rows);
    };
    ReferenceComparison sliced;
    QImage difference;
    while (rows.NextRow < HEIGHT)
    {
        // An unfinished comparison has no result, and partial or surplus rows are refused.
        CHECK(FinishComparison(rows, sliced, difference, error) == false);
        CHECK(difference.isNull() == true);
        const uint32 first = rows.NextRow;
        CHECK(compareRows({pixels.GetDataOrNull(), WIDTH - 1}) == false);
        CHECK(compareRows({pixels.GetDataOrNull(), COUNT + WIDTH}) == false);
        REQUIRE(rows.NextRow == first);
        const uint32 count = math::Min(group, HEIGHT - first);
        REQUIRE(compareRows({pixels.GetDataOrNull() + usize{first} * WIDTH, usize{count} * WIDTH}) == true);
        REQUIRE(rows.NextRow == first + count);
    }
    REQUIRE(FinishComparison(rows, sliced, difference, error) == true);
    CHECK(MakeReferenceComparisonJson(sliced) == MakeReferenceComparisonJson(whole));
    CHECK(difference == wholeDifference);
}

TEST_CASE("Two graph captures compare candidate minus baseline in linear space",
          "[editor][reference-comparison][render-graph-capture]")
{
    constexpr usize PIXELS = usize{IMAGE_WIDTH} * IMAGE_HEIGHT;
    constexpr float32 BRIGHTER = 1.5F;
    QVector<renderer::RenderGraphCapturePixel> baseline(static_cast<qsizetype>(PIXELS), {{1, 1, 1}, TEST_SAMPLES});
    QVector<renderer::RenderGraphCapturePixel> candidate(static_cast<qsizetype>(PIXELS),
                                                         {{BRIGHTER, BRIGHTER, BRIGHTER}, TEST_SAMPLES});
    // A pixel either side has not sampled stays uncompared.
    baseline[0].Samples = 0;
    candidate[1].Samples = 0;
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareGraphCaptures({baseline.constData(), PIXELS},
                                 TEST_SAMPLES,
                                 false,
                                 {candidate.constData(), PIXELS},
                                 IMAGE_WIDTH,
                                 IMAGE_HEIGHT,
                                 ViewportDisplayTransform{},
                                 comparison,
                                 difference,
                                 error) == true);
    CHECK(comparison.Space == ReferenceComparisonSpace::Linear);
    CHECK(comparison.ComparedPixels == PIXELS - 2);
    CHECK(comparison.MeanAbsoluteError == Catch::Approx(BRIGHTER - 1));
    CHECK(comparison.MeanSignedLuminanceError > 0);
    CHECK(comparison.IsReferenceComplete == false);
    CHECK(comparison.TargetReferenceSamples == TEST_SAMPLES);
    CHECK(qRed(difference.pixel(0, 0)) == qBlue(difference.pixel(0, 0)));
    CHECK(qRed(difference.pixel(1, 1)) > qBlue(difference.pixel(1, 1)));

    // A fully sampled baseline is complete; swapping the sides reverses the sign.
    baseline[0].Samples = TEST_SAMPLES;
    candidate[1].Samples = TEST_SAMPLES;
    ReferenceComparison reversed;
    REQUIRE(CompareGraphCaptures({candidate.constData(), PIXELS},
                                 TEST_SAMPLES,
                                 false,
                                 {baseline.constData(), PIXELS},
                                 IMAGE_WIDTH,
                                 IMAGE_HEIGHT,
                                 ViewportDisplayTransform{},
                                 reversed,
                                 difference,
                                 error) == true);
    CHECK(reversed.IsReferenceComplete == true);
    CHECK(reversed.MeanSignedLuminanceError < 0);

    // Mismatched extents leave the outputs unchanged.
    const ReferenceComparison before = reversed;
    CHECK(CompareGraphCaptures({baseline.constData(), PIXELS},
                               TEST_SAMPLES,
                               false,
                               {candidate.constData(), PIXELS},
                               IMAGE_WIDTH + 1,
                               IMAGE_HEIGHT,
                               ViewportDisplayTransform{},
                               reversed,
                               difference,
                               error) == false);
    CHECK(error.contains(QStringLiteral("graph captures")) == true);
    CHECK(reversed.MeanSignedLuminanceError == before.MeanSignedLuminanceError);
}

TEST_CASE("Comparison rejects mismatched extents and depth outputs", "[editor][reference-comparison]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    InspectedTexture wide = MakeRgba8(0);
    wide.Width = IMAGE_WIDTH * 2;
    wide.Bytes.append(wide.Bytes);
    CHECK(Compare(reference, wide, comparison, difference, error) == false);
    CHECK(error.contains(QStringLiteral("does not match")) == true);
    InspectedTexture depth;
    depth.Encoding = TexelEncoding::Depth32Float;
    depth.Width = IMAGE_WIDTH;
    depth.Height = IMAGE_HEIGHT;
    depth.Bytes = QByteArray(static_cast<qsizetype>(IMAGE_WIDTH * IMAGE_HEIGHT * sizeof(float32)), '\0');
    CHECK(Compare(reference, depth, comparison, difference, error) == false);
    CHECK(error.contains(QStringLiteral("depth")) == true);
    CHECK(difference.isNull() == true);
}

TEST_CASE("Virtual Camera presents the next replay pose through the same private raster graph",
          "[editor][virtual-camera][gpu]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] The replay monitor requires a raster device.");
    }
    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    tests::MakeLitScene(root.path(), scene);
    ViewportRasterSource source;
    source.PackagePath = QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE);
    ViewportRasterCapture raster;
    QSize extent;
    QString error;
    REQUIRE(raster.Load(device.Device, device.Surface, source, QSize(160, 90), extent, error) == true);
    raster.EnableContinuousPresentation();
    ludus::gameplay::camera::CameraSample primary;
    primary.Pose.Position = {0, 0, 4};
    primary.Lens.Projection = ludus::gameplay::camera::CameraProjection::PerspectiveInfinite;
    primary.Lens.NearPlane = 0.1F;
    VirtualCameraReplay replay;
    REQUIRE(replay.Start(primary, 1) == true);
    ludus::gameplay::camera::CameraSample shot;
    renderer::ViewDescription view;
    const auto waitForImage = [&raster, extent]() {
        QElapsedTimer timer;
        timer.start();
        while (raster.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
        {
            QThread::usleep(POLL_MICROSECONDS);
        }
        INFO(raster.GetError().toStdString());
        REQUIRE(raster.GetPhase() == ViewportRasterPhase::Complete);
        REQUIRE(raster.GetImage().size() == extent);
    };
    REQUIRE(replay.Present(0, shot) == true);
    REQUIRE(PrepareCameraView(scene, extent, shot, view, error) == true);
    REQUIRE(raster.Begin(scene, view, error) == true);
    waitForImage();
    const QImage first = raster.GetImage();
    REQUIRE(replay.Present(2000000, shot) == true);
    REQUIRE(PrepareCameraView(scene, extent, shot, view, error) == true);
    REQUIRE(raster.AdvanceCamera(view) == true);
    CHECK(raster.GetImage() == first);
    waitForImage();
    CHECK(raster.GetImage() != first);
    raster.Release();
    CHECK(raster.AdvanceCamera(view) == false);
}

TEST_CASE("The viewport's forward-lit graph is captured and compared with a reference at its extent",
          "[editor][reference-comparison][gpu]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    tests::MakeLitScene(root.path(), scene);
    ViewportRasterSource source;
    source.PackagePath = QStringLiteral(LUDUS_EDITOR_FORWARD_GRAPH_FIXTURE);
    const QSize requested = ComputeReferenceExtent(QSize(640, 480), TEST_LONG_SIDE);
    ViewportRasterCapture raster;
    QSize extent;
    QString error;
    REQUIRE(raster.Load(device.Device, device.Surface, source, requested, extent, error) == true);
    // The template renders at the viewport size, so its output keeps the requested extent.
    CHECK(extent == requested);
    PreviewViewOptions options;
    options.Width = static_cast<uint32>(extent.width());
    options.Height = static_cast<uint32>(extent.height());
    options.ShouldUseConventionalDepth = true;
    renderer::ViewDescription conventional;
    REQUIRE(scene.View(options, conventional, error) == true);
    REQUIRE(raster.Begin(scene, conventional, error) == true);
    QElapsedTimer timer;
    timer.start();
    while (raster.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        QThread::usleep(POLL_MICROSECONDS);
    }
    INFO(raster.GetError().toStdString());
    REQUIRE(raster.GetPhase() == ViewportRasterPhase::Complete);
    CHECK(raster.GetImage().size() == extent);
    CHECK(raster.GetTexture().Width == static_cast<uint32>(extent.width()));
    CHECK(raster.GetTexture().Height == static_cast<uint32>(extent.height()));
    CHECK(raster.GetFrameCount() >= 1);
    CHECK(raster.WasStillAccumulating() == false);

    options.ShouldUseConventionalDepth = false;
    renderer::ViewDescription view;
    REQUIRE(scene.View(options, view, error) == true);
    ViewportReferenceSettings settings;
    settings.LongSide = TEST_LONG_SIDE;
    settings.Samples = TEST_SAMPLES;
    settings.MaxDepth = TEST_DEPTH;
    ViewportReferenceCapture reference;
    REQUIRE(reference.Start(device.Device, device.Surface, scene, view, extent, settings, error) == true);
    timer.restart();
    ViewportReferencePhase phase = reference.GetPhase();
    while ((phase == ViewportReferencePhase::Preparing || phase == ViewportReferencePhase::Tracing) &&
           timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        phase = reference.Service(TEST_SERVICE_BUDGET_NANOSECONDS);
    }
    INFO(reference.GetError().toStdString());
    REQUIRE(phase == ViewportReferencePhase::Complete);
    Array<renderer::ReferencePixel> pixels;
    REQUIRE(reference.CopyPixels(pixels, error) == true);
    ReferenceComparison comparison;
    QImage difference;
    renderer::ReferenceCaptureInfo information;
    REQUIRE(reference.GetInfo(information) == true);
    REQUIRE(CompareRasterWithReference({pixels.GetData(), pixels.GetSize()},
                                       information,
                                       false,
                                       raster.GetTexture(),
                                       ViewportDisplayTransform{},
                                       comparison,
                                       difference,
                                       error) == true);
    CHECK(comparison.ComparedPixels == static_cast<uint64>(extent.width()) * static_cast<uint64>(extent.height()));
    CHECK(comparison.MinimumReferenceSamples == TEST_SAMPLES);
    CHECK(comparison.MeanAbsoluteError >= 0);
    CHECK(comparison.MaximumAbsoluteError <= 1);
    CHECK(difference.size() == extent);
    reference.Release();
    raster.Release();
    CHECK(raster.GetPhase() == ViewportRasterPhase::Complete);
}

TEST_CASE("Raster capture reports a missing render graph package", "[editor][reference-comparison][gpu]")
{
    DeviceFixture device;
    if (device.IsAvailable == false)
    {
        SKIP("No GPU adapter on this host");
    }
    ViewportRasterCapture raster;
    ViewportRasterSource source;
    QSize extent;
    QString error;
    CHECK(raster.Load(device.Device, device.Surface, source, QSize(8, 8), extent, error) == false);
    CHECK(error.contains(QStringLiteral("no project graph")) == true);
    source.PackagePath = QDir(QDir::tempPath()).filePath(QStringLiteral("missing-ludus-graph.lurgrt"));
    error.clear();
    CHECK(raster.Load(device.Device, device.Surface, source, QSize(8, 8), extent, error) == false);
    CHECK(error.isEmpty() == false);
    CHECK(raster.GetPhase() == ViewportRasterPhase::Idle);
    CHECK(extent.isEmpty() == true);
}

TEST_CASE("Comparison labels full-coverage under-sampling and failures as partial diagnostics",
          "[editor][reference-comparison]")
{
    const QVector<renderer::ReferencePixel> reference = MakeReference(1);
    renderer::ReferenceCaptureInfo information;
    information.Width = IMAGE_WIDTH;
    information.Height = IMAGE_HEIGHT;
    information.TargetSamples = TEST_SAMPLES + 1;
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareRasterWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                       information,
                                       false,
                                       MakeRgba16Float(HALF_ONE),
                                       ViewportDisplayTransform{},
                                       comparison,
                                       difference,
                                       error) == true);
    CHECK(comparison.IsReferenceComplete == false);
    CHECK(comparison.MinimumImageSamples == TEST_SAMPLES);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("INCOMPLETE")) == true);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("Partial diagnostic metrics only")) == true);
    information.TargetSamples = TEST_SAMPLES;
    REQUIRE(CompareRasterWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                       information,
                                       true,
                                       MakeRgba16Float(HALF_ONE),
                                       ViewportDisplayTransform{},
                                       comparison,
                                       difference,
                                       error) == true);
    CHECK(comparison.IsReferenceComplete == false);
    CHECK(comparison.HasReferenceFailed == true);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("FAILED / INCOMPLETE")) == true);
    CHECK(MakeReferenceComparisonJson(comparison).value(QStringLiteral("referenceFailed")).toBool() == true);
    REQUIRE(CompareRasterWithReference({reference.constData(), static_cast<usize>(reference.size())},
                                       information,
                                       false,
                                       MakeRgba16Float(HALF_ONE),
                                       ViewportDisplayTransform{},
                                       comparison,
                                       difference,
                                       error) == true);
    CHECK(comparison.IsReferenceComplete == true);
    CHECK(comparison.HasReferenceFailed == false);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("Reference complete")) == true);
    CHECK(DescribeReferenceComparison(comparison).contains(QStringLiteral("Partial diagnostic")) == false);
}

TEST_CASE("Display comparison uses supplied sRGB values and masks missing graph samples",
          "[editor][reference-comparison]")
{
    QImage baseline(2, 1, QImage::Format_RGB32);
    QImage candidate(2, 1, QImage::Format_RGB32);
    baseline.fill(Qt::red);
    candidate.fill(Qt::blue);
    candidate.setPixelColor(1, 0, Qt::red);
    constexpr usize PIXEL_COUNT = 2;
    const StaticArray<renderer::RenderGraphCapturePixel, PIXEL_COUNT> samples{
        renderer::RenderGraphCapturePixel{},
        renderer::RenderGraphCapturePixel{ .Samples = 1 },
    };
    ReferenceComparison comparison;
    QImage difference;
    QString error;
    REQUIRE(CompareDisplayImages(baseline,
                                 candidate,
                                 {samples.GetData(), samples.GetSize()},
                                 comparison,
                                 difference,
                                 error) == true);
    CHECK(comparison.Space == ReferenceComparisonSpace::Display);
    CHECK(comparison.ComparedPixels == 1);
    CHECK(comparison.MeanAbsoluteError == 0);
    CHECK(difference.pixelColor(0, 0).red() == 64);
}

namespace
{
/// One authored Export and the PNG that receives its raw RGBA8 bytes.
struct SavedWorldExport final
{
    QString Export;
    QString Image;
};

/// Capture Exports of a cooked package from a saved World's camera through the viewport raster capture.
/// The World, its authoring files and the package come from the working directory, where each PNG is
/// written. A PNG holds the exported texture's bytes unchanged, so a label export keeps its alpha identity.
void CaptureSavedWorldExports(const QString& worldName,
                              const QString& packageName,
                              qsizetype objectCount,
                              const QVector<SavedWorldExport>& exports,
                              QSize expected = {SAVED_WORLD_WIDTH, SAVED_WORLD_HEIGHT},
                              rhi::Backend backend = rhi::Backend::Vulkan,
                              QSize requested = {},
                              bool shouldKeepAntialiasing = false)
{
    const QString root = QDir::currentPath();
    const QString package = QDir(root).filePath(packageName);
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(tests::ReadTestFile(root + QStringLiteral("/authoring/world.schema.json")), error) ==
            true);
    REQUIRE(world.Load(tests::ReadTestFile(QDir(root).filePath(worldName)), error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, world, scene, error) == true);
    REQUIRE(scene.Cameras.size() == 1);
    REQUIRE(scene.Objects.size() == objectCount);

    DeviceFixture device;
    INFO("The saved World milestone requires an available portable raster device.");
    REQUIRE(device.IsAvailable == true);
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device.Device, information) == rhi::DeviceStatus::Ready);
    REQUIRE(information.Startup.SelectedBackend == backend);
    for (const SavedWorldExport& request : exports)
    {
        INFO(request.Export.toStdString());
        ViewportRasterSource source;
        source.PackagePath = package;
        source.ShouldKeepAntialiasing = shouldKeepAntialiasing;
        REQUIRE(ViewportGraphCapture::FindExportResource(package,
                                                         request.Export,
                                                         source.OutputResource,
                                                         error,
                                                         &source.OutputTarget) == true);
        ViewportRasterCapture capture;
        QSize extent;
        REQUIRE(capture.Load(device.Device,
                             device.Surface,
                             source,
                             requested.isEmpty() == true ? expected : requested,
                             extent,
                             error) == true);
        REQUIRE(extent == expected);
        renderer::ViewDescription view;
        REQUIRE(scene.View(
                    {
                        .Camera = 0,
                        .Width = static_cast<uint32>(extent.width()),
                        .Height = static_cast<uint32>(extent.height()),
                        .ShouldUseConventionalDepth = true,
                    },
                    view,
                    error) == true);
        REQUIRE(capture.Begin(scene, view, error) == true);
        QElapsedTimer timer;
        timer.start();
        while (capture.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
        {
            QThread::msleep(1);
        }
        INFO(capture.GetError().toStdString());
        REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
        REQUIRE(capture.GetRenderedPackagePath() == package);
        const InspectedTexture& texture = capture.GetTexture();
        REQUIRE(texture.Encoding == TexelEncoding::Rgba8Unorm);
        REQUIRE(texture.IsValid() == true);
        REQUIRE(texture.Width == static_cast<uint32>(extent.width()));
        REQUIRE(texture.Height == static_cast<uint32>(extent.height()));
        // The QImage borrows the texel bytes; saving encodes them before the capture is released.
        const QImage image(reinterpret_cast<const uchar*>(texture.Bytes.constData()),
                           extent.width(),
                           extent.height(),
                           extent.width() * static_cast<int32>(RGBA_CHANNELS),
                           QImage::Format_RGBA8888);
        REQUIRE(image.save(request.Image) == true);
        qInfo() << "Editor raster" << request.Export << "resource" << source.OutputResource << "adapter"
                << information.Adapter.Name.GetData();
    }
}
} // namespace

TEST_CASE("Saved World raster export from the authored camera", "[.sdk-raster-baseline]")
{
    CaptureSavedWorldExports(QStringLiteral("cube.world.json"),
                             QStringLiteral("graph.lurgrt"),
                             1,
                             {{QStringLiteral("Main/output"), QStringLiteral("capture.png")}});
}

TEST_CASE("World preview captures the fixed pixel grid on Metal", "[.sdk-pixel-grid]")
{
    constexpr qsizetype TOWER_BLOCKS = 5;
    CaptureSavedWorldExports(QStringLiteral("tower.world.json"),
                             QStringLiteral("graph.lurgrt"),
                             TOWER_BLOCKS,
                             {{QStringLiteral("Main/output"), QStringLiteral("preview.png")}},
                             {320, 240},
                             rhi::Backend::Metal,
                             {854, 602});
}

TEST_CASE("Saved World antialiased default graph matches the installed SDK on Metal", "[.sdk-antialiasing-baseline]")
{
    // Run beside `raster_capture --keep-antialiasing` (tests/sdk_consumer/raster_baseline) with one cooked copy of the
    // default graph.
    CaptureSavedWorldExports(QStringLiteral("cube.world.json"),
                             QStringLiteral("graph.lurgrt"),
                             1,
                             {{QStringLiteral("Main/output"), QStringLiteral("capture.png")}},
                             {SAVED_WORLD_WIDTH, SAVED_WORLD_HEIGHT},
                             rhi::Backend::Metal,
                             {},
                             true);
}

TEST_CASE("Saved World masked producer and resolve exports from the authored camera", "[.sdk-masked-baseline]")
{
    // A masked near cube over an opaque rear cube; each renderable's coverage supplies Mask.Threshold by name.
    // The split producer's labels and resolve, and the forward control that colours fragments without the split.
    constexpr qsizetype MASKED_OBJECTS = 2;
    CaptureSavedWorldExports(QStringLiteral("masked.world.json"),
                             QStringLiteral("masked.lurgrt"),
                             MASKED_OBJECTS,
                             {
                                 {QStringLiteral("Main/labels"), QStringLiteral("labels.png")},
                                 {QStringLiteral("Main/resolved"), QStringLiteral("resolved.png")},
                                 {QStringLiteral("Main/forward"), QStringLiteral("forward.png")},
                             });
}

TEST_CASE("Saved World label and colour exports from the authored camera", "[.sdk-label-baseline]")
{
    // A foreground and a rear cube: the label export stores each extraction instance plus one in alpha.
    constexpr qsizetype LABELLED_OBJECTS = 2;
    CaptureSavedWorldExports(QStringLiteral("labels.world.json"),
                             QStringLiteral("labels.lurgrt"),
                             LABELLED_OBJECTS,
                             {
                                 {QStringLiteral("Main/labels"), QStringLiteral("labels.png")},
                                 {QStringLiteral("Main/color"), QStringLiteral("color.png")},
                             });
}
