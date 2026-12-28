#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/viewport_reference_capture.h"
#include "internal/world_document.h"
#include "internal/world_static_groom.h"

#include "../../../tests/sdk_consumer/static_groom/study.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace groom_study;
namespace rhi = ludus::graphics::rhi;
namespace cook = ludus::content::scene_cook;

constexpr char WORLD_FILE[] = "lock.world.json";
constexpr char SOURCE_FILE[] = "black_hair.pbrt";
constexpr char SHAPE[] = R"(Shape "curve" "string type" ["cylinder"] "string basis" ["bspline"] "point3 P" [)";
constexpr char WIDTH_FIELD[] = R"(] "float width" [0.08]
)";

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void ReopenWorld(const QDir& root, RenderScene& outScene, WorldDocument& outWorld)
{
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument original;
    REQUIRE(original.LoadSchema(schema, error) == true);
    const QString path = root.filePath(QString::fromLatin1(WORLD_FILE));
    const bool isLoaded = original.Load(ReadFile(path), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    RenderScene before;
    const bool isCooked = RenderScene::Load(root.path(), original, before, error);
    INFO(error.toStdString());
    REQUIRE(isCooked == true);
    REQUIRE(before.GroomOrNull != nullptr);
    const QString saved = root.filePath(QStringLiteral("saved.world.json"));
    WriteFile(saved, original.Encode());
    original.AcknowledgeSave();
    REQUIRE(outWorld.LoadSchema(schema, error) == true);
    REQUIRE(outWorld.Load(ReadFile(saved), error) == true);
    REQUIRE(outWorld.Draft() == original.Draft());
    REQUIRE(RenderScene::Load(root.path(), outWorld, outScene, error) == true);
    REQUIRE(outScene.GroomOrNull != nullptr);
    REQUIRE(outScene.Identity == before.Identity);
    const Array<geometry::StrandSpan>& spans = outScene.GroomOrNull->Spans;
    REQUIRE(spans.GetSize() == before.GroomOrNull->Spans.GetSize());
    for (usize i = 0; i < spans.GetSize(); ++i)
    {
        const geometry::StrandSpan& span = spans[i];
        const geometry::StrandSpan& prior = before.GroomOrNull->Spans[i];
        if (span.Strand != prior.Strand || span.Caps != prior.Caps || span.StartRadiusWorld != prior.StartRadiusWorld ||
            span.EndRadiusWorld != prior.EndRadiusWorld)
        {
            FAIL("Changed strand identity, width or cap at span " << i);
        }
        for (usize control = 0; control < 4; ++control)
        {
            if (span.CurveWorld.Control[control] != prior.CurveWorld.Control[control])
            {
                FAIL("Changed control " << control << " at span " << i);
            }
        }
    }
}

struct DeviceSession final
{
    DeviceSession()
    {
        rhi::Shutdown();
    }
    ~DeviceSession()
    {
        rhi::Shutdown();
    }
    DeviceSession(const DeviceSession&) = delete;
    DeviceSession& operator=(const DeviceSession&) = delete;
};

void CaptureWorld(const QDir& root, bool isFullLock)
{
    RenderScene scene;
    WorldDocument world;
    ReopenWorld(root, scene, world);
    REQUIRE(scene.DefaultCamera == 0);
    const Array<geometry::StrandSpan>& spans = scene.GroomOrNull->Spans;
    if (isFullLock == true)
    {
        REQUIRE(spans.GetSize() == cook::MAX_GROOM_SPANS);
        constexpr usize SPANS_PER_STRAND = 64;
        for (usize i = 0; i < spans.GetSize(); ++i)
        {
            const uint32 caps = i % SPANS_PER_STRAND == 0                      ? geometry::STRAND_START_CAP
                                : i % SPANS_PER_STRAND == SPANS_PER_STRAND - 1 ? geometry::STRAND_END_CAP
                                                                               : 0;
            if (spans[i].Strand != i / SPANS_PER_STRAND || spans[i].Caps != caps)
            {
                FAIL("Wrong strand ID or cap at span " << i);
            }
        }
    }
    else
    {
        REQUIRE(spans.GetSize() == 4);
        CHECK(spans[0].Strand == 0);
        CHECK(spans[1].Strand == 0);
        CHECK(spans[2].Strand == 1);
        CHECK(spans[0].StartRadiusWorld == 0.04F);
        CHECK(spans[1].EndRadiusWorld == 0.04F);
        CHECK(spans[0].Caps == geometry::STRAND_START_CAP);
        CHECK(spans[1].Caps == geometry::STRAND_END_CAP);
        CHECK(spans[0].CurveWorld.Control[3] == spans[1].CurveWorld.Control[0]);
    }
    DeviceSession session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    request.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, request, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No compute adapter for World groom capture.");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    QString error;
    renderer::ViewDescription view;
    PreviewViewOptions options;
    options.Camera = scene.DefaultCamera;
    options.Width = WIDTH;
    options.Height = HEIGHT;
    REQUIRE(scene.View(options, view, error) == true);
    REQUIRE(view.OrthographicCamera == true);
    ViewportReferenceSettings settings;
    settings.LongSide = WIDTH;
    settings.Samples = SAMPLES;
    settings.MaxDepth = DEPTH;
    Array<renderer::ReferencePixel> cpu;
    for (const uint64 seed : SEEDS)
    {
        settings.Seed = seed;
        for (const renderer::ReferenceTraversal traversal :
             {renderer::ReferenceTraversal::CpuOracle, renderer::ReferenceTraversal::GpuCompute})
        {
#if !defined(LUDUS_EDITOR_REFERENCE_COMPUTE)
            if (traversal == renderer::ReferenceTraversal::GpuCompute)
            {
                SKIP("[capability-unavailable:compute-storage] This Editor build omits the reference compute kernel.");
            }
#endif
            settings.Traversal = traversal;
            ViewportReferenceCapture capture;
            const bool hasStarted = capture.Start(device, surface, scene, view, QSize(WIDTH, HEIGHT), settings, error);
            INFO(error.toStdString());
            REQUIRE(hasStarted == true);
            QElapsedTimer timer;
            timer.start();
            constexpr int64 SERVICE_BUDGET_NS = 10000000;
            constexpr int64 COLD_MS = int64{LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS} * 1000;
            constexpr int64 STUDY_MS = 600000;
            while ((capture.GetPhase() == ViewportReferencePhase::Preparing ||
                    capture.GetPhase() == ViewportReferencePhase::Tracing) &&
                   timer.elapsed() < (isFullLock == true ? STUDY_MS : COLD_MS))
            {
                static_cast<void>(capture.Service(SERVICE_BUDGET_NS));
                threading::SleepFor(time::Milliseconds(1));
            }
            INFO(capture.GetError().toStdString());
            REQUIRE(capture.GetPhase() == ViewportReferencePhase::Complete);
            Array<renderer::ReferencePixel> pixels;
            REQUIRE(capture.CopyPixels(pixels, error) == true);
            REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
            if (isFullLock == true)
            {
                REQUIRE(WritePixels(root.filePath(QStringLiteral("editor")).toStdString(),
                                    traversal,
                                    seed,
                                    {pixels.GetData(), pixels.GetSize()}) == true);
                continue;
            }
            const QString path = root.filePath(QString::fromLatin1(SOURCE_FILE));
            const QByteArray accepted = ReadFile(path);
            const QByteArray identity = scene.Identity;
            WriteFile(path, accepted.repeated(static_cast<qsizetype>(cook::MAX_GROOM_STRANDS) / 2 + 1));
            REQUIRE(RenderScene::Load(root.path(), world, scene, error) == false);
            CHECK(error.contains(QStringLiteral("1 GiB")) == true);
            CHECK(error.contains(QStringLiteral("Reduce")) == true);
            CHECK(scene.Identity == identity);
            WriteFile(path, accepted);
            Array<renderer::ReferencePixel> retained;
            REQUIRE(capture.CopyPixels(retained, error) == true);
            REQUIRE(retained.GetSize() == pixels.GetSize());
            float32 crossStrand = 0;
            for (usize i = 0; i < pixels.GetSize(); ++i)
            {
                CHECK(pixels[i].Samples == SAMPLES);
                CHECK(retained[i].Radiance == pixels[i].Radiance);
                crossStrand += pixels[i].Indirect.X;
                if (traversal == renderer::ReferenceTraversal::GpuCompute)
                {
                    constexpr float32 TOLERANCE = 0.008F;
                    CHECK(math::Length(pixels[i].Radiance - cpu[i].Radiance) <= TOLERANCE);
                    CHECK(math::Length(pixels[i].Indirect - cpu[i].Indirect) <= TOLERANCE);
                }
            }
            CHECK(crossStrand > 0);
            if (traversal == renderer::ReferenceTraversal::CpuOracle)
            {
                cpu = Move(pixels);
            }
        }
        if (isFullLock == false)
        {
            break;
        }
    }
}
} // namespace

TEST_CASE("Saved static groom retains its accepted World and capture on over-budget replacement",
          "[reference-compute][static-groom]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir root(temporary.path());
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/static_groom/lock.world.json"),
                        root.filePath(QString::fromLatin1(WORLD_FILE))) == true);
    const QByteArray shapes = QByteArray(SHAPE) + "-4 2 0 -4 2.5 0 -4 3 0 -4 3.5 0 -4 4 0" + WIDTH_FIELD + SHAPE +
                              "-4 2 0.15 -4 2.5 0.15 -4 3 0.15 -4 3.5 0.15 -4 4 0.15" + WIDTH_FIELD;
    WriteFile(root.filePath(QString::fromLatin1(SOURCE_FILE)), shapes);
    CaptureWorld(root, false);
}

TEST_CASE("Reopen the complete Hair Curls lock and save paired Editor means", "[.hair-curls-study][reference-compute]")
{
    const QString path = qEnvironmentVariable("LUDUS_GROOM_STUDY");
    if (path.isEmpty() == true)
    {
        SKIP("Set LUDUS_GROOM_STUDY to the directory containing lock.world.json and black_hair.pbrt.");
    }
    CaptureWorld(QDir(path), true);
}
