// Issue #3879 evidence: one supplied World through its render graph and both reference path tracers at one camera.
// Run it once for a World whose environment keeps its sun and once for the World that has it as a Sun light.
// docs/development/best-effort-scene-import.md#measure-a-separated-sun-in-a-world explains the variables and results.
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_device_description.h"
#include "internal/viewport_reference_capture.h"
#include "viewport_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>

#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRect>
#include <QSize>
#include <QStringList>
#include <QThread>
#include <QVector>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

/// A cold software adapter compiles the deferred programs and traces millions of triangles.
constexpr int64 CAPTURE_TIMEOUT_MILLISECONDS = 7200000;
constexpr uint64 SERVICE_BUDGET_NANOSECONDS = 50000000;
constexpr int32 DEFAULT_EXTENT = 512;

/// A named pixel rectangle, for example one patch of sunlit floor.
struct MeasuredRegion final
{
    QString Name;
    QRect Pixels;
};
struct CaptureRequest final
{
    QDir Output;
    QString Name;
    QString Runtime;
    QSize Extent;
    /// Image regions whose mean luminance each capture records.
    QVector<MeasuredRegion> Regions;
    /// Display multiplier of every image; the recorded luminance divides it out again.
    float32 Exposure = 1;
};
[[nodiscard]] int32 ReadPositive(const char* variable, int32 fallback)
{
    const int32 value = qEnvironmentVariableIntValue(variable);
    return value > 0 ? value : fallback;
}
void WriteCapture(const QDir& directory, const QString& name, const QByteArray& bytes)
{
    QFile file(directory.filePath(name));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
/// Read `name x y width height` entries separated by semicolons.
[[nodiscard]] QVector<MeasuredRegion> ParseRegions(const QString& text)
{
    constexpr qsizetype REGION_FIELDS = 5;
    QVector<MeasuredRegion> regions;
    for (const QString& entry : text.split(QLatin1Char(';'), Qt::SkipEmptyParts))
    {
        const QStringList fields = entry.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        REQUIRE(fields.size() == REGION_FIELDS);
        regions.append({fields[0], QRect(fields[1].toInt(), fields[2].toInt(), fields[3].toInt(), fields[4].toInt())});
        REQUIRE(regions.last().Pixels.isValid() == true);
    }
    return regions;
}
/// Save the mean Rec.709 luminance in nits of each region of one image to `<capture>-regions.json`.
/// getRadiance(x, y) returns the scene-linear radiance of a pixel, with rows from the top.
template <typename GetRadiance>
void RecordRegions(const CaptureRequest& request, const QString& capture, const GetRadiance& getRadiance)
{
    const math::Vector3 luminanceWeights{0.2126F, 0.7152F, 0.0722F}; // ludus-style: magic-number Rec.709 weights
    QJsonObject means;
    for (const MeasuredRegion& region : request.Regions)
    {
        float64 sum = 0;
        for (int32 y = region.Pixels.top(); y <= region.Pixels.bottom(); ++y)
        {
            for (int32 x = region.Pixels.left(); x <= region.Pixels.right(); ++x)
            {
                sum += static_cast<float64>(math::Dot(getRadiance(x, y), luminanceWeights));
            }
        }
        means.insert(region.Name, sum / (static_cast<float64>(region.Pixels.width()) * region.Pixels.height()));
    }
    if (means.isEmpty() == false)
    {
        WriteCapture(request.Output, capture + QStringLiteral("-regions.json"), QJsonDocument(means).toJson());
    }
}
template <typename IsDone>
void RunGraphUntil(RenderGraphPreview& inoutGraph, const IsDone& isDone)
{
    QElapsedTimer timer;
    timer.start();
    while (isDone() == false && timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS &&
           inoutGraph.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed)
    {
        inoutGraph.Tick();
        QThread::msleep(1);
    }
    INFO(inoutGraph.GetStatus().toStdString());
    INFO(inoutGraph.GetInspectionStatus().toStdString());
    REQUIRE(isDone() == true);
}
/// Draw one lighting view of the World's graph and save its display image.
void CaptureGraphView(const RenderPreview& viewport,
                      const renderer::ViewDescription& view,
                      const QString& suffix,
                      const CaptureRequest& request)
{
    RendererWorkspace workspace({});
    RenderGraphPreview* graphOrNull = workspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    RenderGraphPreview& graph = *graphOrNull;
    REQUIRE(graph.Attach(viewport.GetDevice(), viewport.GetSurface()) == true);
    graph.SetDirectPresentation(false);
    graph.SetReferenceSize(request.Extent);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(viewport.Scene(), view, 1, extraction, error) == true);
    graph.SetExtraction(extraction);
    REQUIRE(graph.Load(request.Runtime) == RenderGraphPreviewLoad::Staged);
    RunGraphUntil(graph, [&graph]() { return graph.GetPresentedRevision() == 1 && graph.HasPendingWork() == false; });
    REQUIRE(graph.GetImage().save(request.Output.filePath(request.Name + suffix + QStringLiteral(".png"))) == true);
    if (view.LightingView == renderer::DeferredLightingView::Final)
    {
        // The default graph shades and tone maps in one pass, so undo its display curve to measure radiance. 8-bit
        // steps average out over a region; a channel above PBR_NEUTRAL_INVERSE_LIMIT is clipped.
        const QImage image = graph.GetImage().convertToFormat(QImage::Format_RGB888);
        RecordRegions(request, request.Name + suffix, [&image, &request](int32 x, int32 y) {
            const QColor color = image.pixelColor(x, y);
            const math::Vector3 display{math::DecodeSrgb(static_cast<float32>(color.redF())),
                                        math::DecodeSrgb(static_cast<float32>(color.greenF())),
                                        math::DecodeSrgb(static_cast<float32>(color.blueF()))};
            return renderer::InvertPbrNeutral(display) / request.Exposure;
        });
    }
    graph.Detach();
}
/// Trace the same camera and save the raw linear image.
void CaptureReference(const RenderPreview& viewport,
                      const renderer::ViewDescription& view,
                      renderer::ReferenceTraversal traversal,
                      const CaptureRequest& request)
{
    constexpr int32 DEFAULT_SAMPLES = 64;
    ViewportReferenceSettings settings;
    settings.Samples = static_cast<uint32>(ReadPositive("LUDUS_ENVIRONMENT_SUN_SAMPLES", DEFAULT_SAMPLES));
    settings.Traversal = traversal;
    settings.ShouldCenterRays = true;
    settings.Display = { .Exposure = request.Exposure, .Curve = renderer::ToneCurve::PbrNeutral };
    ViewportReferenceCapture capture;
    QString error;
    const bool hasStarted = capture.Start(viewport.GetDevice(),
                                          viewport.GetSurface(),
                                          viewport.Scene(),
                                          view,
                                          request.Extent,
                                          settings,
                                          error);
    INFO(error.toStdString());
    REQUIRE(hasStarted == true);
    QElapsedTimer timer;
    timer.start();
    ViewportReferencePhase phase = capture.GetPhase();
    while ((phase == ViewportReferencePhase::Preparing || phase == ViewportReferencePhase::Tracing) &&
           timer.elapsed() < CAPTURE_TIMEOUT_MILLISECONDS)
    {
        QThread::msleep(1);
        phase = capture.Service(SERVICE_BUDGET_NANOSECONDS);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(phase == ViewportReferencePhase::Complete);
    Array<renderer::ReferencePixel> pixels;
    REQUIRE(capture.CopyPixels(pixels, error) == true);
    const usize width = static_cast<usize>(capture.GetExtent().width());
    const QString name =
        request.Name + (traversal == renderer::ReferenceTraversal::CpuOracle ? QStringLiteral("-reference-cpu")
                                                                             : QStringLiteral("-reference-gpu"));
    RecordRegions(request, name, [&pixels, width](int32 x, int32 y) {
        return pixels[static_cast<usize>(y) * width + static_cast<usize>(x)].Radiance;
    });
    REQUIRE(capture.Save(request.Output.filePath(name + QStringLiteral(".luhdr")), error) == true);
}
} // namespace

TEST_CASE("Capture a World's environment sun through its render graph and both reference path tracers",
          "[.environment-sun-capture]")
{
    const QString project = qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_PROJECT");
    if (project.isEmpty() == true)
    {
        SKIP("Set LUDUS_ENVIRONMENT_SUN_PROJECT to a project prepared with [.prepare-full-sponza].");
    }
    const int32 extent = ReadPositive("LUDUS_ENVIRONMENT_SUN_EXTENT", DEFAULT_EXTENT);
    const int32 exposureStops = qEnvironmentVariableIntValue("LUDUS_ENVIRONMENT_SUN_EXPOSURE_STOPS");
    const CaptureRequest request
    {
        .Output = QDir(qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_OUTPUT")),
        .Name = qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_NAME", QStringLiteral("world")),
        .Runtime = qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_GRAPH", GetDefaultRenderGraphRuntime()),
        .Extent = QSize(extent, extent),
        .Regions = ParseRegions(qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_REGIONS")),
        .Exposure = static_cast<float32>(math::Exp2(static_cast<float64>(exposureStops))),
    };
    REQUIRE(request.Output.exists() == true);
    RenderPreview viewport;
    REQUIRE(viewport.SetScene(tests::LoadSuppliedWorld(
                project,
                qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_WORLD", QStringLiteral("sponza.world.json")))) == true);
    const QString navigation = qEnvironmentVariable("LUDUS_ENVIRONMENT_SUN_NAVIGATION");
    if (navigation.isEmpty() == false)
    {
        viewport.RestoreNavigation(QJsonDocument::fromJson(tests::ReadTestFile(navigation)).object());
    }
    REQUIRE(viewport.Start() == true);
    REQUIRE(viewport.AdmitOffscreenDevice() == true);
    viewport.SetShading(PreviewShading::Lit);
    renderer::ViewDescription view;
    QString error;
    REQUIRE(viewport.DescribeGraphView(static_cast<uint32>(extent), static_cast<uint32>(extent), view, error) == true);
    view.WorldGrid.IsVisible = false;
    view.RasterExposureStops = static_cast<float32>(exposureStops);
    CaptureGraphView(viewport, view, QStringLiteral("-final"), request);
    renderer::ViewDescription diagnostic = view;
    diagnostic.LightingView = renderer::DeferredLightingView::SkyVisibility;
    CaptureGraphView(viewport, diagnostic, QStringLiteral("-sky-visibility"), request);
    bool hasSun = false;
    for (const ludus::resources::SceneLight& light : viewport.Scene().Definition->Lights)
    {
        if (light.AngularRadiusRadians > 0)
        {
            REQUIRE(hasSun == false);
            hasSun = true;
            diagnostic.LightingView = renderer::DeferredLightingView::ShadowCoverage;
            diagnostic.LightingViewSourceId = light.SourceId;
            CaptureGraphView(viewport, diagnostic, QStringLiteral("-shadow-coverage"), request);
        }
    }
    CHECK(hasSun == (qEnvironmentVariableIntValue("LUDUS_ENVIRONMENT_SUN_EXPECT_LIGHT") == 1));
    if (qEnvironmentVariableIntValue("LUDUS_ENVIRONMENT_SUN_SKIP_REFERENCE") == 0)
    {
        // The reference tracer admits the conventional depth range of the same camera.
        renderer::ViewDescription referenceView;
        REQUIRE(viewport.DescribeConventionalView(static_cast<uint32>(extent),
                                                  static_cast<uint32>(extent),
                                                  referenceView,
                                                  error) == true);
        CaptureReference(viewport, referenceView, renderer::ReferenceTraversal::CpuOracle, request);
        CaptureReference(viewport, referenceView, renderer::ReferenceTraversal::GpuCompute, request);
    }
    viewport.Stop();
    rhi::Shutdown();
}
