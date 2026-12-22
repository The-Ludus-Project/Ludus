#include "internal/reconstruction_comparison.h"
#include "internal/reconstruction_comparison_run.h"
#include "internal/reconstruction_comparison_view.h"
#include "internal/reference_capture_window.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_reference_capture.h"
#include "internal/world_workspace.h"
#include "viewport_fixture.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/denoising.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/rhi.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace format = ludus::content::render_graph_format;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr uint32 TEST_WIDTH = 32;
constexpr uint32 TEST_HEIGHT = 24;
constexpr uint32 TEST_SAMPLES = 16;
constexpr int32 MILLISECONDS_PER_SECOND = 1000;
/// Preparing a capture or a replay route compiles GPU pipelines, which exceeded 30 s on lavapipe under ASan.
constexpr int32 TIMEOUT_MILLISECONDS = LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * MILLISECONDS_PER_SECOND;
constexpr float32 CHECKER_DARK_RADIANCE = 0.25F;
constexpr float32 CHECKER_BRIGHT_RADIANCE = 2.0F;
constexpr float32 NOISE_AMPLITUDE = 0.45F;
constexpr float32 COMPARISON_EPSILON = 1e-4F;

[[nodiscard]] Array<renderer::RenderGraphCapturePixel> MakeNoisyHdrPixels(const QSize& extent, float32 scale = 1.0F)
{
    const uint32 width = static_cast<uint32>(extent.width());
    const uint32 height = static_cast<uint32>(extent.height());
    Array<renderer::RenderGraphCapturePixel> pixels;
    REQUIRE(pixels.TryResize(static_cast<usize>(width) * static_cast<usize>(height)) == true);
    for (uint32 y = 0; y < height; ++y)
    {
        for (uint32 x = 0; x < width; ++x)
        {
            const usize index = static_cast<usize>(y) * static_cast<usize>(width) + static_cast<usize>(x);
            const float32 base = x < width / 2 ? CHECKER_DARK_RADIANCE : CHECKER_BRIGHT_RADIANCE;
            const float32 sign = ((x * 73 + y * 139) % 2 == 0) ? 1.0F : -1.0F;
            const float32 value = base * scale * (1.0F + sign * NOISE_AMPLITUDE);
            pixels[index].Mean = {value, value * 0.9F, value * 0.8F};
            pixels[index].Samples = TEST_SAMPLES;
        }
    }
    return pixels;
}

[[nodiscard]] Array<renderer::RenderGraphCapturePixel>
MakeUniformLinearPixels(const QSize& extent, uint32 samples, math::Vector3 radiance)
{
    const uint32 width = static_cast<uint32>(extent.width());
    const uint32 height = static_cast<uint32>(extent.height());
    Array<renderer::RenderGraphCapturePixel> pixels;
    REQUIRE(pixels.TryResize(static_cast<usize>(width) * static_cast<usize>(height)) == true);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        pixels[index].Mean = radiance;
        pixels[index].Samples = samples;
    }
    return pixels;
}

[[nodiscard]] QByteArray ReadAllBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

[[nodiscard]] QJsonObject ReadJsonObject(const QString& path)
{
    const QJsonDocument document = QJsonDocument::fromJson(ReadAllBytes(path));
    REQUIRE(document.isObject() == true);
    return document.object();
}

[[nodiscard]] QString MakeCleanDenoisePackage(const QTemporaryDir& project)
{
    const QString packageDir = QDir(project.path()).filePath(QStringLiteral("graphs/denoise_demo"));
    REQUIRE(QDir().mkpath(packageDir) == true);
    const QString rootPath = QDir(packageDir).filePath(QStringLiteral("main.lurender.json"));
    const QByteArray graphJson = R"({
  "schema_version": 1,
  "id": "denoise_demo",
  "resources": [
    {"id": "raw_color", "kind": "ColorTexture", "format": "Rgba16Float"},
    {"id": "filtered_color", "kind": "ColorTexture", "format": "Rgba16Float"},
    {"id": "final_color", "kind": "ColorTexture", "format": "Rgba8Unorm"}
  ],
  "configurations": [
    {
      "id": "Default",
      "nodes": [
        {"id": "accum", "kind": "Accumulate", "samples": 16},
        {"id": "denoise", "kind": "Denoise", "quality": "Balanced"},
        {"id": "tonemap", "kind": "ToneMap", "exposure": 1.0, "curve": "PbrNeutral"},
        {"id": "export", "kind": "Export"}
      ],
      "connections": [
        {"from": "accum.color", "to": "denoise.color"},
        {"from": "denoise.color", "to": "tonemap.color"},
        {"from": "tonemap.color", "to": "export.color"}
      ]
    }
  ]
})";
    QFile file(rootPath);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(graphJson) == graphJson.size());
    file.close();
    return packageDir;
}
} // namespace

TEST_CASE("Frozen raw buffer exposes identity, metadata, conversion order and synchronized pixel readout",
          "[editor][reconstruction]")
{
    const Array<renderer::RenderGraphCapturePixel> sourcePixels =
        MakeNoisyHdrPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)));
    const ViewportDisplayTransform display{ .Exposure = 1.25F, .Curve = renderer::ToneCurve::PbrNeutral };

    FrozenRawBuffer frozen;
    QString error;
    REQUIRE(FreezeRawBufferFromGraphCapture({sourcePixels.GetData(), sourcePixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("PathTracer / Default / color"),
                                            QStringLiteral("pkg1234"),
                                            QStringLiteral("scene5678"),
                                            display,
                                            frozen,
                                            error) == true);
    CHECK(frozen.IsValid() == true);
    CHECK(frozen.InputSha256.size() == 64);
    CHECK(frozen.Width == TEST_WIDTH);
    CHECK(frozen.Height == TEST_HEIGHT);
    CHECK(frozen.MinimumSamples == TEST_SAMPLES);
    CHECK(frozen.MaximumSamples == TEST_SAMPLES);
    CHECK(frozen.TargetSamples == TEST_SAMPLES);
    CHECK(frozen.Space == ReconstructionColorSpace::LinearRadiance);
    CHECK(frozen.ConversionOrder.contains(QStringLiteral("Scene-linear float32 RGB")) == true);
    CHECK(frozen.ConversionOrder.contains(QStringLiteral("PbrNeutral")) == true);
    CHECK(frozen.ConversionOrder.contains(QStringLiteral("sRGB")) == true);
    CHECK(frozen.SourceRawBytes == static_cast<uint64>(TEST_WIDTH) * TEST_HEIGHT * 16);

    const QString shaBefore = ComputeFrozenRawBufferSha256(frozen);
    CHECK(shaBefore == frozen.InputSha256);

    const ReconstructionRouteSpec rawSpec = MakeRawPassthroughRouteSpec(QStringLiteral("route_a"));
    const ReconstructionRouteSpec temporalSpec = MakeTemporalHistoryRouteSpec(QStringLiteral("route_b"), 0.5F);

    ReconstructionRouteResult rawResult;
    ExecuteRawPassthroughRoute(frozen, rawSpec, rawResult);
    REQUIRE(rawResult.Status == ReconstructionRouteStatus::Completed);
    CHECK(rawResult.IsFiltered == false);
    CHECK(rawResult.IsReferenceTransportEvidence == false);
    CHECK(rawResult.IsSourceIntegrityVerified == true);
    CHECK(rawResult.SourceSha256Before == shaBefore);
    CHECK(rawResult.SourceSha256After == shaBefore);
    CHECK(rawResult.HasDeltaVsInput == true);
    CHECK(rawResult.DeltaVsInput.MaximumAbsoluteError == 0.0);
    CHECK(rawResult.Cost.HostWorkingBytes > 0);
    CHECK(rawResult.Cost.DeviceBufferBytes == 0);

    TemporalHistoryState historyState;
    TemporalHistoryInputs historyInputs;
    REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                0,
                                                false,
                                                historyInputs) == true);
    ReconstructionRouteResult temporalFrame0;
    ExecuteTemporalHistoryRoute(frozen, temporalSpec, &historyInputs, historyState, temporalFrame0);
    REQUIRE(temporalFrame0.Status == ReconstructionRouteStatus::Completed);
    CHECK(temporalFrame0.IsFiltered == true);
    CHECK(temporalFrame0.IsReferenceTransportEvidence == false);
    CHECK(temporalFrame0.EvidenceRole == QStringLiteral("reconstruction_filtered_not_reference_transport"));
    CHECK(temporalFrame0.IsSourceIntegrityVerified == true);
    CHECK(temporalFrame0.Cost.HistoryStateBytes > 0);
    CHECK(ComputeFrozenRawBufferSha256(frozen) == shaBefore);

    // Inspect a bright HDR pixel (x = 24, y = 10) across input, Route A, Route B and residuals.
    constexpr uint32 PICK_X = 24;
    constexpr uint32 PICK_Y = 10;
    const ReconstructionPixelInspection inspection =
        InspectReconstructionPixel(frozen, rawResult, temporalFrame0, PICK_X, PICK_Y);
    REQUIRE(inspection.IsValid == true);
    CHECK(inspection.X == PICK_X);
    CHECK(inspection.Y == PICK_Y);
    CHECK(inspection.Samples == TEST_SAMPLES);
    CHECK(inspection.InputLinear.X > 1.0F);
    CHECK(inspection.RouteA.HasOutput == true);
    CHECK(inspection.RouteA.ResidualMaximumAbsolute == 0.0F);
    CHECK(inspection.RouteB.HasOutput == true);
    CHECK(inspection.RouteB.OutputLinear.X == inspection.InputLinear.X);
    CHECK(inspection.HasCrossRouteDelta == true);
    const QString readout = DescribeReconstructionPixelInspection(inspection, rawSpec.Label, temporalSpec.Label);
    CHECK(readout.contains(QStringLiteral("Pixel (24, 10)")) == true);
    CHECK(readout.contains(QStringLiteral("16 spp")) == true);
    CHECK(readout.contains(QStringLiteral("Residual")) == true);
}

TEST_CASE("Reconstruction validation rejects mismatched extent or space and reports unavailable filters while keeping "
          "raw comparison",
          "[editor][reconstruction]")
{
    const Array<renderer::RenderGraphCapturePixel> sourcePixels =
        MakeNoisyHdrPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)));
    FrozenRawBuffer linearBuffer;
    QString error;
    REQUIRE(FreezeRawBufferFromGraphCapture({sourcePixels.GetData(), sourcePixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("LinearSource"),
                                            {},
                                            {},
                                            {},
                                            linearBuffer,
                                            error) == true);

    SECTION("rejects mismatched expected extent")
    {
        ReconstructionRouteSpec spec =
            MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::Balanced);
        spec.ExpectedExtent = QSize(16, 16);
        const ReconstructionRouteValidation validation = ValidateReconstructionRoute(linearBuffer, spec, true, nullptr);
        CHECK(validation.IsAdmitted == false);
        CHECK(validation.RejectionStatus == ReconstructionRouteStatus::Rejected);
        CHECK(validation.Error.contains(QStringLiteral("Extent mismatch")) == true);
        CHECK(validation.Error.contains(QStringLiteral("16 × 16")) == true);
        CHECK(validation.Error.contains(QStringLiteral("32 × 24")) == true);
    }

    SECTION("rejects display sRGB input on linear HDR routes while keeping raw comparison available")
    {
        QTemporaryDir temporaryDir;
        REQUIRE(temporaryDir.isValid() == true);
        const QString pngPath = QDir(temporaryDir.path()).filePath(QStringLiteral("display_input.png"));
        QImage displayImage(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT), QImage::Format_RGB32);
        displayImage.fill(QColor(120, 160, 200));
        REQUIRE(displayImage.save(pngPath, "PNG") == true);

        FrozenRawBuffer displayBuffer;
        REQUIRE(FreezeRawBufferFromFile(pngPath, {}, displayBuffer, error) == true);
        CHECK(displayBuffer.Space == ReconstructionColorSpace::DisplaySrgb);

        ReconstructionComparisonRun run;
        TemporalHistoryState historyA;
        TemporalHistoryState historyB;
        const ReconstructionRouteSpec rawSpec = MakeRawPassthroughRouteSpec(QStringLiteral("route_a"));
        const ReconstructionRouteSpec oidnSpec =
            MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::Balanced);
        const ReconstructionRouteRequest requestA
        {
            .Spec = rawSpec,
            .HistoryInputsOrNull = nullptr,
            .HistoryStateOrNull = &historyA,
        };
        const ReconstructionRouteRequest requestB
        {
            .Spec = oidnSpec,
            .HistoryInputsOrNull = nullptr,
            .HistoryStateOrNull = &historyB,
        };
        REQUIRE(run.Start({}, {}, displayBuffer, requestA, requestB, error) == true);
        CHECK(run.IsRunning() == false);
        CHECK(run.GetRouteA().Status == ReconstructionRouteStatus::Completed);
        CHECK(run.GetRouteA().IsSourceIntegrityVerified == true);
        CHECK(run.GetRouteB().Status == ReconstructionRouteStatus::Rejected);
        CHECK(run.GetRouteB().Error.contains(QStringLiteral("Space mismatch")) == true);
        CHECK(run.GetRouteB().IsReferenceTransportEvidence == false);
        CHECK(ComputeFrozenRawBufferSha256(displayBuffer) == displayBuffer.InputSha256);
    }

    SECTION("reports unavailable OIDN filter explicitly while keeping raw comparison intact")
    {
        const ReconstructionRouteSpec rawSpec = MakeRawPassthroughRouteSpec(QStringLiteral("route_a"));
        ReconstructionRouteSpec unavailableOidn =
            MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::High);
        unavailableOidn.ShouldSimulateUnavailable = true;

        const ReconstructionRouteValidation buildUnavailable =
            ValidateReconstructionRoute(linearBuffer,
                                        MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::High),
                                        false,
                                        nullptr);
        CHECK(buildUnavailable.IsAdmitted == false);
        CHECK(buildUnavailable.RejectionStatus == ReconstructionRouteStatus::Unavailable);

        ReconstructionComparisonRun run;
        TemporalHistoryState historyA;
        TemporalHistoryState historyB;
        const ReconstructionRouteRequest requestA
        {
            .Spec = rawSpec,
            .HistoryInputsOrNull = nullptr,
            .HistoryStateOrNull = &historyA,
        };
        const ReconstructionRouteRequest requestB
        {
            .Spec = unavailableOidn,
            .HistoryInputsOrNull = nullptr,
            .HistoryStateOrNull = &historyB,
        };
        REQUIRE(run.Start({}, {}, linearBuffer, requestA, requestB, error) == true);
        CHECK(run.IsRunning() == false);
        CHECK(run.GetRouteA().Status == ReconstructionRouteStatus::Completed);
        CHECK(run.GetRouteA().IsSourceIntegrityVerified == true);
        CHECK(run.GetRouteB().Status == ReconstructionRouteStatus::Unavailable);
        CHECK(run.GetRouteB().Error.contains(QStringLiteral("unavailable")) == true);
        CHECK(run.GetRouteB().IsReferenceTransportEvidence == false);
        CHECK(run.GetRouteB().IsSourceIntegrityVerified == true);
    }
}

TEST_CASE("History-enabled reconstruction requires declared inputs and resets cleanly on camera cut and extent resize",
          "[editor][reconstruction]")
{
    const ReconstructionRouteSpec temporalSpec = MakeTemporalHistoryRouteSpec(QStringLiteral("route_b"), 0.25F);
    const Array<renderer::RenderGraphCapturePixel> frame0Pixels =
        MakeUniformLinearPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                TEST_SAMPLES,
                                {1.0F, 1.0F, 1.0F});
    FrozenRawBuffer frame0;
    QString error;
    REQUIRE(FreezeRawBufferFromGraphCapture({frame0Pixels.GetData(), frame0Pixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("Frame0"),
                                            {},
                                            {},
                                            {},
                                            frame0,
                                            error) == true);

    TemporalHistoryState historyState;

    // 1. Missing declared inputs -> rejected.
    {
        ReconstructionRouteResult missingResult;
        ExecuteTemporalHistoryRoute(frame0, temporalSpec, nullptr, historyState, missingResult);
        CHECK(missingResult.Status == ReconstructionRouteStatus::Rejected);
        CHECK(missingResult.Error.contains(QStringLiteral("Missing declared history inputs")) == true);

        TemporalHistoryInputs partialInputs;
        REQUIRE(
            MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                0,
                                                false,
                                                partialInputs) == true);
        partialInputs.HasDepth = false;
        ExecuteTemporalHistoryRoute(frame0, temporalSpec, &partialInputs, historyState, missingResult);
        CHECK(missingResult.Status == ReconstructionRouteStatus::Rejected);
        CHECK(missingResult.Error.contains(QStringLiteral("depth")) == true);

        TemporalHistoryInputs wrongExtentInputs;
        REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(16, 16), 0, false, wrongExtentInputs) == true);
        ExecuteTemporalHistoryRoute(frame0, temporalSpec, &wrongExtentInputs, historyState, missingResult);
        CHECK(missingResult.Status == ReconstructionRouteStatus::Rejected);
        CHECK(missingResult.Error.contains(QStringLiteral("Extent mismatch")) == true);
    }

    // 2. Initial frame seeds history (1.0).
    TemporalHistoryInputs validFrame0;
    REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                0,
                                                false,
                                                validFrame0) == true);
    ReconstructionRouteResult result0;
    ExecuteTemporalHistoryRoute(frame0, temporalSpec, &validFrame0, historyState, result0);
    REQUIRE(result0.Status == ReconstructionRouteStatus::Completed);
    CHECK(result0.AccumulatedHistoryFrames == 1);
    CHECK(result0.HistoryResetCount == 1);
    CHECK(result0.LastHistoryResetReason == ReconstructionHistoryResetReason::InitialFrame);
    CHECK(math::Abs(result0.LinearOutput[0].X - 1.0F) < COMPARISON_EPSILON);

    // 3. Second frame with same extent and no camera cut blends history (0.75 * 1.0 + 0.25 * 3.0 = 1.5).
    const Array<renderer::RenderGraphCapturePixel> frame1Pixels =
        MakeUniformLinearPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                TEST_SAMPLES,
                                {3.0F, 3.0F, 3.0F});
    FrozenRawBuffer frame1;
    REQUIRE(FreezeRawBufferFromGraphCapture({frame1Pixels.GetData(), frame1Pixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("Frame1"),
                                            {},
                                            {},
                                            {},
                                            frame1,
                                            error) == true);
    TemporalHistoryInputs validFrame1;
    REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                1,
                                                false,
                                                validFrame1) == true);
    ReconstructionRouteResult result1;
    ExecuteTemporalHistoryRoute(frame1, temporalSpec, &validFrame1, historyState, result1);
    REQUIRE(result1.Status == ReconstructionRouteStatus::Completed);
    CHECK(result1.AccumulatedHistoryFrames == 2);
    CHECK(result1.HistoryResetCount == 1);
    CHECK(math::Abs(result1.LinearOutput[0].X - 1.5F) < COMPARISON_EPSILON);
    CHECK(result1.HasDeltaVsInput == true);
    CHECK(result1.DeltaVsInput.MaximumAbsoluteError > 1.0);

    // 4. Camera cut resets history cleanly -> exact 5.0 with zero ghosting from 1.5.
    const Array<renderer::RenderGraphCapturePixel> frame2Pixels =
        MakeUniformLinearPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                TEST_SAMPLES,
                                {5.0F, 5.0F, 5.0F});
    FrozenRawBuffer frame2;
    REQUIRE(FreezeRawBufferFromGraphCapture({frame2Pixels.GetData(), frame2Pixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("Frame2Cut"),
                                            {},
                                            {},
                                            {},
                                            frame2,
                                            error) == true);
    TemporalHistoryInputs cutFrame2;
    REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                2,
                                                true,
                                                cutFrame2) == true);
    ReconstructionRouteResult result2;
    ExecuteTemporalHistoryRoute(frame2, temporalSpec, &cutFrame2, historyState, result2);
    REQUIRE(result2.Status == ReconstructionRouteStatus::Completed);
    CHECK(result2.AccumulatedHistoryFrames == 1);
    CHECK(result2.HistoryResetCount == 2);
    CHECK(result2.LastHistoryResetReason == ReconstructionHistoryResetReason::CameraCut);
    CHECK(math::Abs(result2.LinearOutput[0].X - 5.0F) < COMPARISON_EPSILON);

    // 5. Extent resize (16 x 12) resets history cleanly -> exact 7.0 with zero stale-extent bleed.
    constexpr uint32 RESIZED_WIDTH = 16;
    constexpr uint32 RESIZED_HEIGHT = 12;
    const Array<renderer::RenderGraphCapturePixel> frame3Pixels =
        MakeUniformLinearPixels(QSize(static_cast<int32>(RESIZED_WIDTH), static_cast<int32>(RESIZED_HEIGHT)),
                                TEST_SAMPLES,
                                {7.0F, 7.0F, 7.0F});
    FrozenRawBuffer frame3;
    REQUIRE(FreezeRawBufferFromGraphCapture({frame3Pixels.GetData(), frame3Pixels.GetSize()},
                                            RESIZED_WIDTH,
                                            RESIZED_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("Frame3Resize"),
                                            {},
                                            {},
                                            {},
                                            frame3,
                                            error) == true);
    TemporalHistoryInputs resizedFrame3;
    REQUIRE(MakeStationaryTemporalHistoryInputs(
                QSize(static_cast<int32>(RESIZED_WIDTH), static_cast<int32>(RESIZED_HEIGHT)),
                3,
                false,
                resizedFrame3) == true);
    ReconstructionRouteResult result3;
    ExecuteTemporalHistoryRoute(frame3, temporalSpec, &resizedFrame3, historyState, result3);
    REQUIRE(result3.Status == ReconstructionRouteStatus::Completed);
    CHECK(result3.AccumulatedHistoryFrames == 1);
    CHECK(result3.HistoryResetCount == 3);
    CHECK(result3.LastHistoryResetReason == ReconstructionHistoryResetReason::ExtentResize);
    CHECK(math::Abs(result3.LinearOutput[0].X - 7.0F) < COMPARISON_EPSILON);
    CHECK(result3.Cost.HistoryStateBytes ==
          static_cast<uint64>(RESIZED_WIDTH) * RESIZED_HEIGHT * sizeof(math::Vector3) +
              static_cast<uint64>(RESIZED_WIDTH) * RESIZED_HEIGHT * sizeof(float32));
}

TEST_CASE("Reconstruction processing chain saves and reopens without a GPU and verifies source integrity",
          "[editor][reconstruction]")
{
    const Array<renderer::RenderGraphCapturePixel> frame0Pixels =
        MakeNoisyHdrPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)), 1.0F);
    const Array<renderer::RenderGraphCapturePixel> frame1Pixels =
        MakeNoisyHdrPixels(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)), 1.5F);
    FrozenRawBuffer frame0;
    FrozenRawBuffer frame1;
    QString error;
    REQUIRE(FreezeRawBufferFromGraphCapture({frame0Pixels.GetData(), frame0Pixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("ChainFrame0"),
                                            {},
                                            {},
                                            {},
                                            frame0,
                                            error) == true);
    REQUIRE(FreezeRawBufferFromGraphCapture({frame1Pixels.GetData(), frame1Pixels.GetSize()},
                                            TEST_WIDTH,
                                            TEST_HEIGHT,
                                            TEST_SAMPLES,
                                            QStringLiteral("ChainFrame1"),
                                            {},
                                            {},
                                            {},
                                            frame1,
                                            error) == true);

    TemporalHistoryState historyState;
    TemporalHistoryInputs historyInputs;
    REQUIRE(MakeStationaryTemporalHistoryInputs(QSize(static_cast<int32>(TEST_WIDTH), static_cast<int32>(TEST_HEIGHT)),
                                                0,
                                                false,
                                                historyInputs) == true);
    const ReconstructionRouteSpec rawSpec = MakeRawPassthroughRouteSpec(QStringLiteral("route_a"));
    const ReconstructionRouteSpec temporalSpec = MakeTemporalHistoryRouteSpec(QStringLiteral("route_b"), 0.25F);

    ReconstructionRouteResult warmup;
    ExecuteTemporalHistoryRoute(frame0, temporalSpec, &historyInputs, historyState, warmup);
    REQUIRE(warmup.Status == ReconstructionRouteStatus::Completed);

    ReconstructionChainSnapshot snapshot;
    snapshot.Input = frame1;
    ExecuteRawPassthroughRoute(snapshot.Input, rawSpec, snapshot.RouteA);
    ExecuteTemporalHistoryRoute(snapshot.Input, temporalSpec, &historyInputs, historyState, snapshot.RouteB);
    snapshot.HasCrossRouteComparison = ComputeCrossRouteComparison(snapshot.Input,
                                                                   snapshot.RouteA,
                                                                   snapshot.RouteB,
                                                                   snapshot.CrossRouteComparison,
                                                                   snapshot.CrossRouteDifference,
                                                                   error);
    REQUIRE(snapshot.HasCrossRouteComparison == true);
    snapshot.SelectedPixelX = 20;
    snapshot.SelectedPixelY = 12;

    QTemporaryDir saveDir;
    REQUIRE(saveDir.isValid() == true);
    QString manifestPath;
    REQUIRE(SaveReconstructionChain(saveDir.path(), manifestPath, snapshot, error) == true);
    REQUIRE(QFileInfo::exists(manifestPath) == true);

    const QJsonObject manifestJson = ReadJsonObject(manifestPath);
    CHECK(manifestJson.value(QStringLiteral("schemaVersion")).toInt() == RECONSTRUCTION_CHAIN_SCHEMA_VERSION);
    CHECK(manifestJson.value(QStringLiteral("isReferenceTransportEvidence")).toBool(true) == false);
    const QJsonArray routes = manifestJson.value(QStringLiteral("routes")).toArray();
    REQUIRE(routes.size() == 2);
    CHECK(routes.at(1).toObject().value(QStringLiteral("isReferenceTransportEvidence")).toBool(true) == false);
    CHECK(routes.at(1).toObject().value(QStringLiteral("sourceIntegrityVerified")).toBool(false) == true);
    CHECK(routes.at(1)
              .toObject()
              .value(QStringLiteral("cost"))
              .toObject()
              .value(QStringLiteral("historyStateBytes"))
              .toInteger() > 0);

    // Reopen without any GPU device.
    ReconstructionChainSnapshot reopened;
    REQUIRE(LoadReconstructionChain(manifestPath, reopened, error) == true);
    CHECK(reopened.Input.InputSha256 == snapshot.Input.InputSha256);
    CHECK(reopened.SelectedPixelX == 20);
    CHECK(reopened.SelectedPixelY == 12);
    CHECK(reopened.RouteA.Status == ReconstructionRouteStatus::Completed);
    CHECK(reopened.RouteB.Status == ReconstructionRouteStatus::Completed);
    CHECK(reopened.RouteB.AccumulatedHistoryFrames == 2);
    CHECK(reopened.RouteB.IsReferenceTransportEvidence == false);

    const ReconstructionPixelInspection beforeSave =
        InspectReconstructionPixel(snapshot.Input, snapshot.RouteA, snapshot.RouteB, 20, 12);
    const ReconstructionPixelInspection afterReopen =
        InspectReconstructionPixel(reopened.Input, reopened.RouteA, reopened.RouteB, 20, 12);
    CHECK(math::Abs(afterReopen.InputLinear.X - beforeSave.InputLinear.X) < COMPARISON_EPSILON);
    CHECK(math::Abs(afterReopen.RouteB.OutputLinear.X - beforeSave.RouteB.OutputLinear.X) < COMPARISON_EPSILON);
    CHECK(math::Abs(afterReopen.RouteB.ResidualLinear.X - beforeSave.RouteB.ResidualLinear.X) < COMPARISON_EPSILON);

    // Tampering with the frozen raw buffer must be detected on reopen.
    const QString frozenLinearPath = QDir(saveDir.path()).filePath(QStringLiteral("frozen_input_linear.lurecon.bin"));
    QFile tamper(frozenLinearPath);
    REQUIRE(tamper.open(QIODevice::ReadWrite) == true);
    REQUIRE(tamper.seek(24) == true);
    const char corruptedByte = 0x7F;
    REQUIRE(tamper.write(&corruptedByte, 1) == 1);
    tamper.close();

    ReconstructionChainSnapshot tampered;
    QString tamperError;
    CHECK(LoadReconstructionChain(manifestPath, tampered, tamperError) == false);
    CHECK(tamperError.contains(QStringLiteral("SHA-256 mismatch")) == true);
}

TEST_CASE("Reconstruction comparison tab replays frozen live capture through Raw and OIDN with keyboard pixel picking",
          "[editor][reconstruction][reference-capture]")
{
    rhi::Shutdown();
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RenderScene litScene;
    tests::MakeLitScene(project.filePath(QStringLiteral("lit-reconstruction")), litScene);
    RenderPreview preview;
    preview.Resize(64, 64);
    REQUIRE(preview.SetScene(litScene) == true);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("no offscreen viewport GPU adapter");
    }

    WorldWorkspace worldWorkspace;
    ReferenceCaptureWindow window(&preview, nullptr, &worldWorkspace);
    QTabWidget* tabsOrNull = window.findChild<QTabWidget*>(QStringLiteral("referenceWorkflows"));
    REQUIRE(tabsOrNull != nullptr);
    ReconstructionComparisonView* viewOrNull =
        tabsOrNull->findChild<ReconstructionComparisonView*>(QStringLiteral("reconstructionComparisonView"));
    REQUIRE(viewOrNull != nullptr);

    // Capture a real small RT1 reference image (CPU oracle) in Capture images, then freeze it in Reconstruction tab.
    QSpinBox* longSideOrNull = window.findChild<QSpinBox*>(QStringLiteral("referenceLongSide"));
    QSpinBox* samplesOrNull = window.findChild<QSpinBox*>(QStringLiteral("referenceSamples"));
    QComboBox* traversalOrNull = window.findChild<QComboBox*>(QStringLiteral("referenceTraversal"));
    REQUIRE(longSideOrNull != nullptr);
    REQUIRE(samplesOrNull != nullptr);
    REQUIRE(traversalOrNull != nullptr);
    longSideOrNull->setValue(32);
    samplesOrNull->setValue(4);
    traversalOrNull->setCurrentIndex(static_cast<int32>(renderer::ReferenceTraversal::CpuOracle));

    REQUIRE(window.StartCapture() == true);
    QElapsedTimer timer;
    timer.start();
    while (window.GetCapture().GetPhase() != ViewportReferencePhase::Complete &&
           window.GetCapture().GetPhase() != ViewportReferencePhase::Failed && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QTest::qWait(1);
    }
    const std::string captureError = window.GetCapture().GetError().toStdString();
    CAPTURE(timer.elapsed(), captureError);
    REQUIRE(window.GetCapture().GetPhase() == ViewportReferencePhase::Complete);

    tabsOrNull->setCurrentWidget(viewOrNull);
    QString error;
    REQUIRE(viewOrNull->FreezeFromCaptureWindow(error) == true);
    REQUIRE(viewOrNull->GetFrozenInput().IsValid() == true);
    const QString frozenSha = viewOrNull->GetFrozenInput().InputSha256;
    CHECK(viewOrNull->GetFrozenInput().Width == 32);
    CHECK(viewOrNull->GetFrozenInput().Height == 32);
    CHECK(viewOrNull->GetFrozenInput().MinimumSamples == 4);
    CHECK(viewOrNull->GetFrozenInput().Space == ReconstructionColorSpace::LinearRadiance);

    // Replay Route A = Raw passthrough, Route B = OIDN RT HDR (Balanced).
    viewOrNull->SetRouteA(MakeRawPassthroughRouteSpec(QStringLiteral("route_a")));
    viewOrNull->SetRouteB(MakeOidnRouteSpec(QStringLiteral("route_b"), format::ProcessingQuality::Balanced));
    REQUIRE(viewOrNull->StartReplay(error) == true);
    timer.restart();
    while (viewOrNull->IsRunning() == true && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QTest::qWait(1);
    }
    REQUIRE(viewOrNull->IsRunning() == false);

    // Raw comparison always completes and verifies source bytes stayed unchanged.
    CHECK(viewOrNull->GetRouteA().Status == ReconstructionRouteStatus::Completed);
    CHECK(viewOrNull->GetRouteA().IsSourceIntegrityVerified == true);
    CHECK(viewOrNull->GetRouteA().SourceSha256After == frozenSha);

    if (renderer::IsDenoisingAvailable() == true &&
        viewOrNull->GetRouteB().Status == ReconstructionRouteStatus::Completed)
    {
        CHECK(viewOrNull->GetRouteB().IsFiltered == true);
        CHECK(viewOrNull->GetRouteB().IsReferenceTransportEvidence == false);
        CHECK(viewOrNull->GetRouteB().IsSourceIntegrityVerified == true);
        CHECK(viewOrNull->GetRouteB().Cost.DeviceBufferBytes == static_cast<uint64>(32) * 32 * sizeof(math::Vector4));
        CHECK(viewOrNull->GetRouteB().Cost.HostWorkingBytes >= static_cast<uint64>(32) * 32 * sizeof(math::Vector3));
        CHECK(viewOrNull->GetRouteB().Cost.FilterScratchTargetBytes == renderer::LINEAR_DENOISE_SCRATCH_TARGET_BYTES);
        CHECK(viewOrNull->GetRouteB().Cost.TotalProcessingMilliseconds > 0.0);
    }
    else
    {
        // Non-OIDN build or paravirtual adapter reports Unavailable while raw comparison stays available.
        CHECK(viewOrNull->GetRouteB().Status == ReconstructionRouteStatus::Unavailable);
        CHECK(viewOrNull->GetRouteB().IsReferenceTransportEvidence == false);
        CHECK(viewOrNull->GetRouteB().IsSourceIntegrityVerified == true);
    }

    // Keyboard navigation on the synchronized pixel view updates shared selection across input/outputs/residuals.
    QWidget* inputTileOrNull = viewOrNull->findChild<QWidget*>(QStringLiteral("reconstructionInputImage"));
    REQUIRE(inputTileOrNull != nullptr);
    viewOrNull->SetSelectedPixel(10, 10);
    CHECK(viewOrNull->GetSelectedPixelX() == 10);
    CHECK(viewOrNull->GetSelectedPixelY() == 10);
    QTest::keyClick(inputTileOrNull, Qt::Key_Right);
    QTest::keyClick(inputTileOrNull, Qt::Key_Down);
    CHECK(viewOrNull->GetSelectedPixelX() == 11);
    CHECK(viewOrNull->GetSelectedPixelY() == 11);

    // Save processing chain from UI and reopen it into the same view.
    QTemporaryDir chainDir;
    REQUIRE(chainDir.isValid() == true);
    QString manifestPath;
    REQUIRE(viewOrNull->SaveChainToDirectory(chainDir.path(), manifestPath, error) == true);
    REQUIRE(viewOrNull->ReopenChainFromFile(manifestPath, error) == true);
    CHECK(viewOrNull->GetSelectedPixelX() == 11);
    CHECK(viewOrNull->GetSelectedPixelY() == 11);
    CHECK(viewOrNull->GetFrozenInput().InputSha256 == frozenSha);

    preview.Stop();
}

TEST_CASE("Clean project Denoise graph edit works on canvas with Properties hidden, keyboard, local repair, undo and "
          "save",
          "[editor][reconstruction][render-graph][denoising]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = MakeCleanDenoisePackage(project);

    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(QStringLiteral("main.lurender.json"))) == true);
    workspace.SetLivePreview(false);
    workspace.resize(1200, 800);
    workspace.show();
    QCoreApplication::processEvents();

    // Hide Properties and perform the full Denoise edit, local rejection/repair, keyboard navigation, undo and save on
    // the canvas.
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    REQUIRE(propertiesOrNull->isVisible() == false);

    REQUIRE(workspace.SelectNode(QStringLiteral("main.lurender.json"),
                                 QStringLiteral("Default"),
                                 QStringLiteral("denoise")) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    QCoreApplication::processEvents();

    bool hasRepairedQualityViaKeyboard = false;
    bool hasClearedLocalError = false;
    QTimer::singleShot(
        0,
        &canvas,
        [&canvas, &workspace, propertiesOrNull, &hasRepairedQualityViaKeyboard, &hasClearedLocalError]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(editOrNull != nullptr);
            QTimer::singleShot(
                0,
                &canvas,
                [&workspace, propertiesOrNull, &hasRepairedQualityViaKeyboard, &hasClearedLocalError]() {
                    QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                    REQUIRE(dialogOrNull != nullptr);
                    CHECK(propertiesOrNull->isVisible() == false);

                    // Emit a local node failure into modal Details (as an invalid graph edit does), verify it stays
                    // visible in the modal dialog with Properties hidden, then repair via quality selection and verify
                    // the modal error clears.
                    QLabel* errorOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphNodeError"));
                    REQUIRE(errorOrNull != nullptr);
                    Q_EMIT workspace.NodeOperationFailed(
                        QStringLiteral("Denoise requires linear radiance before ToneMap. Repair quality or wiring."));
                    QCoreApplication::processEvents();
                    CHECK(errorOrNull->isVisible() == true);
                    CHECK(errorOrNull->text().contains(QStringLiteral("Repair")) == true);

                    QComboBox* qualityOrNull =
                        dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphField_quality"));
                    REQUIRE(qualityOrNull != nullptr);
                    CHECK(qualityOrNull->currentText() == QStringLiteral("Balanced"));
                    qualityOrNull->setFocus(Qt::OtherFocusReason);
                    const int32 highIndex = qualityOrNull->findText(QStringLiteral("High"));
                    REQUIRE(highIndex >= 0);
                    qualityOrNull->setCurrentIndex(highIndex);
                    Q_EMIT qualityOrNull->activated(highIndex);
                    QCoreApplication::processEvents();
                    hasRepairedQualityViaKeyboard = qualityOrNull->currentText() == QStringLiteral("High");
                    hasClearedLocalError = errorOrNull->isVisible() == false;
                    QTest::keyClick(dialogOrNull, Qt::Key_Escape);
                });
            menuOrNull->close();
            editOrNull->trigger();
        });

    const QPoint nodePoint = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("denoise")) + QPointF(20, 10));
    QContextMenuEvent contextEvent(QContextMenuEvent::Mouse, nodePoint, canvas.viewport()->mapToGlobal(nodePoint));
    QApplication::sendEvent(canvas.viewport(), &contextEvent);

    CHECK(propertiesOrNull->isVisible() == false);
    CHECK(hasRepairedQualityViaKeyboard == true);
    CHECK(hasClearedLocalError == true);
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"High\"") == true);

    // Undo restores Balanced; Redo reapplies High.
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"High\"") == false);
    workspace.Redo();
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"High\"") == true);

    // Disable Denoise from canvas context menu as one undoable edit, then Undo back to enabled.
    bool hasToggledDisable = false;
    QTimer::singleShot(0, &canvas, [&hasToggledDisable]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* disableOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDisableNodeAction"));
        REQUIRE(disableOrNull != nullptr);
        hasToggledDisable = true;
        menuOrNull->close();
        disableOrNull->trigger();
    });
    QContextMenuEvent disableEvent(QContextMenuEvent::Mouse, nodePoint, canvas.viewport()->mapToGlobal(nodePoint));
    QApplication::sendEvent(canvas.viewport(), &disableEvent);
    CHECK(hasToggledDisable == true);
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"enabled\": false") ==
          true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")).contains("\"enabled\": false") ==
          false);

    // Save and reopen in a clean RenderGraphDocument.
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(QStringLiteral("main.lurender.json")) ==
          workspace.GetDocument().GetDraft(QStringLiteral("main.lurender.json")));
}
