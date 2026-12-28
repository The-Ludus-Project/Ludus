#include "internal/preview_gpu_generation.h"
#include "internal/preview_shading.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"

#include <ludus/graphics/renderer/viewport.hpp>

#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/rhi.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QVector>
#include <QtGlobal>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;

namespace
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
constexpr int32 PREVIEW_TIMEOUT_MILLISECONDS = 30000;
constexpr int32 PREVIEW_PIXELS = 64;

RenderScene MakeScene(const QByteArray& identity)
{
    RenderScene scene;
    scene.Identity = identity;
    scene.AssetsIdentity = identity;
    PreviewMesh mesh;
    mesh.Positions = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    mesh.Uvs = {{0, 0}, {1, 0}, {.5F, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("triangle");
    scene.Objects.append(object);
    return scene;
}

bool AwaitFrame(RenderPreview& inoutPreview)
{
    return QTest::qWaitFor([&inoutPreview]() { return inoutPreview.HasPendingFrame(); }, PREVIEW_TIMEOUT_MILLISECONDS);
}

/// Tick without returning to the event loop until this preview submits another frame. Completion is
/// observed only by a later Tick, so that frame is in flight when this returns true.
bool SubmitFrame(RenderPreview& inoutPreview)
{
    const uint64 next = inoutPreview.GetNextProfileFrameId();
    QElapsedTimer timer;
    timer.start();
    while (inoutPreview.GetNextProfileFrameId() == next && timer.elapsed() < PREVIEW_TIMEOUT_MILLISECONDS)
    {
        inoutPreview.Tick();
    }
    return inoutPreview.GetNextProfileFrameId() != next;
}
#endif
} // namespace

TEST_CASE("Preview preparation failure is terminal for its resource generation", "[editor][preview-generation]")
{
    const RenderScene scene;
    PreviewGpuGeneration generation({}, scene, PreviewShading::Solid, PreviewShaderSet{});
    QString error;
    CHECK(generation.IsPrepared() == false);
    CHECK(generation.Prepare({}, error) == PreviewPreparationStatus::Failed);
    CHECK(error.contains(QStringLiteral("GPU renderer initialization failed")) == true);
    CHECK(generation.Prepare({}, error) == PreviewPreparationStatus::Failed);
    CHECK(generation.IsPrepared() == false);
}

TEST_CASE("Preview replacement retains leased output through pending failure and publication",
          "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    rhi::Shutdown();
    RenderPreview preview;
    QSignalSpy failures(&preview, &RenderPreview::Failed);
    bool isAdmitted = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    const RenderScene firstScene = MakeScene(QByteArrayLiteral("first"));
    REQUIRE(preview.SetScene(firstScene) == true);
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("No headless Vulkan device; install lavapipe to exercise GPU generation ownership");
    }
    REQUIRE(hasStarted == true);
    // A metadata-only replacement may arrive before the first generation exists.
    RenderScene latestScene = firstScene;
    latestScene.Identity = QByteArrayLiteral("latest-before-preparation");
    REQUIRE(preview.SetScene(latestScene) == true);
    INFO(preview.Status().toStdString());
    REQUIRE(AwaitFrame(preview) == true);
    renderer::ViewportFrame previousFrame;
    renderer::ViewportImage previousImage;
    REQUIRE(preview.TakeFrame(previousFrame, previousImage) == true);
    REQUIRE(rhi::GetStatus(preview.GetDevice(), previousImage.Texture) == rhi::RasterStatus::Ready);

    // This passes snapshot admission but fails GPU mesh creation after staging.
    RenderScene rejected = MakeScene(QByteArrayLiteral("rejected"));
    rejected.Meshes[0].Indices.clear();
    REQUIRE(preview.SetScene(rejected) == true);
    preview.Tick();
    CHECK(preview.FrameAvailable() == true);
    CHECK(rhi::GetStatus(preview.GetDevice(), previousImage.Texture) == rhi::RasterStatus::Ready);
    REQUIRE(QTest::qWaitFor([&failures]() { return failures.count() != 0; }, PREVIEW_TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.Running() == true);
    CHECK(preview.FrameAvailable() == true);
    CHECK(preview.HasPendingFrame() == false);
    CHECK(rhi::GetStatus(preview.GetDevice(), previousImage.Texture) == rhi::RasterStatus::Ready);

    REQUIRE(preview.SetScene(MakeScene(QByteArrayLiteral("replacement"))) == true);
    REQUIRE(AwaitFrame(preview) == true);
    renderer::ViewportFrame replacementFrame;
    renderer::ViewportImage replacementImage;
    REQUIRE(preview.TakeFrame(replacementFrame, replacementImage) == true);
    CHECK(failures.count() == 1);
    CHECK(rhi::GetStatus(preview.GetDevice(), previousImage.Texture) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(preview.GetDevice(), replacementImage.Texture) == rhi::RasterStatus::Ready);
    preview.ReleaseFrame(previousFrame);
    CHECK(rhi::GetStatus(preview.GetDevice(), previousImage.Texture) == rhi::RasterStatus::InvalidHandle);
    CHECK(rhi::GetStatus(preview.GetDevice(), replacementImage.Texture) == rhi::RasterStatus::Ready);
    preview.ReleaseFrame(replacementFrame);
    preview.Stop();
    CHECK(preview.FrameAvailable() == false);
    CHECK(preview.Running() == false);
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}

TEST_CASE("Preview publication permits a receiver to stop the resource owner", "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    rhi::Shutdown();
    RenderPreview preview;
    bool isAdmitted = false;
    bool hasPublished = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    QObject::connect(&preview, &RenderPreview::FrameReady, &preview, [&preview, &hasPublished]() {
        hasPublished = true;
        preview.Stop();
    });
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    REQUIRE(preview.SetScene(MakeScene(QByteArrayLiteral("stop-on-publication"))) == true);
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("No headless Vulkan device; install lavapipe to exercise publication shutdown");
    }
    REQUIRE(hasStarted == true);
    REQUIRE(QTest::qWaitFor([&hasPublished]() { return hasPublished; }, PREVIEW_TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.Running() == false);
    CHECK(preview.HasPendingFrame() == false);
    preview.Tick();
    CHECK(preview.FrameAvailable() == false);
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}

TEST_CASE("A frame in flight completes for the scene it drew, not for its replacement",
          "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    rhi::Shutdown();
    RenderPreview preview;
    bool isAdmitted = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    const RenderScene first = MakeScene(QByteArrayLiteral("first"));
    CHECK(preview.GetSceneSerial() == 0);
    REQUIRE(preview.SetScene(first) == true);
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    REQUIRE(hasStarted == true);
    REQUIRE(AwaitFrame(preview) == true);
    const uint64 firstSerial = preview.GetSceneSerial();
    CHECK(preview.GetCompletedSceneSerial() == firstSerial);
    CHECK(preview.HasCurrentSceneFrame() == true);
    // Lease the shown image for the whole replacement, as Qt does: one slot remains to draw into.
    renderer::ViewportFrame shownFrame;
    renderer::ViewportImage shownImage;
    REQUIRE(preview.TakeFrame(shownFrame, shownImage) == true);
    // The current identity again is the same scene, whose completed frame remains valid.
    REQUIRE(preview.SetScene(first) == true);
    CHECK(preview.GetSceneSerial() == firstSerial);
    CHECK(preview.HasCurrentSceneFrame() == true);

    RenderScene replacement = MakeScene(QByteArrayLiteral("replacement"));
    bool isRestarting = true;
    SECTION("while its replacement waits for new GPU resources") {}
    SECTION("while its replacement reuses the GPU resources")
    {
        // Only the extraction identity differs, as after an object moves or a camera is edited.
        isRestarting = false;
        replacement = first;
        replacement.Identity = QByteArrayLiteral("replacement");
    }
    REQUIRE(SubmitFrame(preview) == true);
    QVector<uint64> completedSerials;
    QObject::connect(&preview, &RenderPreview::FrameReady, &preview, [&preview, &completedSerials]() {
        completedSerials.append(preview.GetCompletedSceneSerial());
        // A receiver may still take an overtaken frame here, to keep drawing it.
        CHECK(preview.HasPendingFrame() == true);
    });
    REQUIRE(preview.SetScene(replacement) == true);
    const uint64 replacementSerial = preview.GetSceneSerial();
    CHECK(replacementSerial != firstSerial);
    CHECK(preview.FrameAvailable() == true);
    CHECK(preview.HasCurrentSceneFrame() == false);
    REQUIRE(QTest::qWaitFor([&]() { return completedSerials.isEmpty() == false; }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(completedSerials.first() == firstSerial);
    // Declined by every receiver, it must return its slot or the replacement could never draw.
    REQUIRE(QTest::qWaitFor([&preview]() { return preview.HasCurrentSceneFrame(); }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    CHECK(completedSerials.last() == replacementSerial);
    // The shown image outlives the replacement's publication and retires only when its consumer returns it.
    CHECK(rhi::GetStatus(preview.GetDevice(), shownImage.Texture) == rhi::RasterStatus::Ready);
    preview.ReleaseFrame(shownFrame);
    CHECK(rhi::GetStatus(preview.GetDevice(), shownImage.Texture) ==
          (isRestarting == true ? rhi::RasterStatus::InvalidHandle : rhi::RasterStatus::Ready));

    // Return to the first scene and back: the frame of the first attempt has an equal identity.
    REQUIRE(SubmitFrame(preview) == true);
    REQUIRE(preview.SetScene(first) == true);
    CHECK(preview.GetSceneSerial() != firstSerial);
    REQUIRE(preview.SetScene(replacement) == true);
    const uint64 reopenedSerial = preview.GetSceneSerial();
    CHECK(reopenedSerial != replacementSerial);
    completedSerials.clear();
    REQUIRE(QTest::qWaitFor([&preview]() { return preview.HasCurrentSceneFrame(); }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(completedSerials.size() >= 2);
    CHECK(completedSerials.first() == replacementSerial);
    CHECK(completedSerials.last() == reopenedSerial);
    preview.Stop();
    CHECK(preview.HasCurrentSceneFrame() == false);
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}
