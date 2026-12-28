#include "internal/preview_gpu_generation.h"
#include "internal/preview_shading.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"

#include <ludus/graphics/renderer/viewport.hpp>

#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/rhi.h>

#include <QByteArray>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTest>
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

TEST_CASE("Built-in preview keeps in-flight frame identity separate from a replacement scene",
          "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    rhi::Shutdown();
    RenderPreview preview;
    bool isAdmitted = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    QVector<PreviewFrameIdentity> completedIdentities;
    QObject::connect(&preview, &RenderPreview::FrameReady, &preview, [&preview, &completedIdentities]() {
        completedIdentities.append(preview.GetCompletedFrameIdentity());
    });
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    const RenderScene sceneA = MakeScene(QByteArrayLiteral("scene-a"));
    REQUIRE(preview.SetScene(sceneA) == true);
    const uint64 worldRevisionA = preview.GetWorldRevision();
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("No headless Vulkan device; install lavapipe to exercise built-in frame identity");
    }
    REQUIRE(hasStarted == true);
    const uint64 deviceSerial = preview.GetDeviceSerial();
    REQUIRE(deviceSerial != 0);

    // Wait for A's first frame and hold its lease so A stays visible while B replaces it.
    REQUIRE(AwaitFrame(preview) == true);
    REQUIRE(completedIdentities.isEmpty() == false);
    const PreviewFrameIdentity firstA = completedIdentities.last();
    CHECK(firstA.SceneIdentity == sceneA.Identity);
    CHECK(firstA.WorldRevision == worldRevisionA);
    CHECK(firstA.DeviceSerial == deviceSerial);
    CHECK(firstA.ValidationRequest == 0);
    renderer::ViewportFrame leaseA;
    renderer::ViewportImage imageA;
    REQUIRE(preview.TakeFrame(leaseA, imageA) == true);
    REQUIRE(rhi::GetStatus(preview.GetDevice(), imageA.Texture) == rhi::RasterStatus::Ready);

    // Request distinct B with a validation request token while A's lease is held; also test
    // cancel + reopen of the same B asset so attempt 1's token cannot match attempt 2.
    completedIdentities.clear();
    const RenderScene sceneB = MakeScene(QByteArrayLiteral("scene-b"));
    REQUIRE(preview.SetScene(sceneB) == true);
    const uint64 worldRevisionB = preview.GetWorldRevision();
    REQUIRE(worldRevisionB != worldRevisionA);
    const uint64 firstAttempt = preview.BeginValidationFrame();
    preview.EndValidationFrame(firstAttempt);
    const uint64 secondAttempt = preview.BeginValidationFrame();
    CHECK(secondAttempt != firstAttempt);
    CHECK(preview.GetActiveValidationRequest() == secondAttempt);
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return completedIdentities.isEmpty() == false &&
                           completedIdentities.last().ValidationRequest == secondAttempt;
                },
                PREVIEW_TIMEOUT_MILLISECONDS) == true);
    const PreviewFrameIdentity completedB = completedIdentities.last();
    CHECK(completedB.SceneIdentity == sceneB.Identity);
    CHECK(completedB.WorldRevision == worldRevisionB);
    CHECK(completedB.DeviceSerial == deviceSerial);
    CHECK(completedB.ValidationRequest == secondAttempt);
    for (const PreviewFrameIdentity& identity : completedIdentities)
    {
        CHECK(identity.ValidationRequest != firstAttempt);
        if (identity.SceneIdentity == sceneA.Identity)
        {
            CHECK(identity.WorldRevision == worldRevisionA);
            CHECK(identity.ValidationRequest != secondAttempt);
        }
    }

    renderer::ViewportFrame leaseB;
    renderer::ViewportImage imageB;
    REQUIRE(preview.TakeFrame(leaseB, imageB) == true);
    CHECK(rhi::GetStatus(preview.GetDevice(), imageA.Texture) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(preview.GetDevice(), imageB.Texture) == rhi::RasterStatus::Ready);
    preview.EndValidationFrame(secondAttempt);
    CHECK(preview.GetActiveValidationRequest() == 0);
    preview.ReleaseFrame(leaseA);
    CHECK(rhi::GetStatus(preview.GetDevice(), imageA.Texture) == rhi::RasterStatus::InvalidHandle);
    CHECK(rhi::GetStatus(preview.GetDevice(), imageB.Texture) == rhi::RasterStatus::Ready);
    preview.ReleaseFrame(leaseB);
    preview.Stop();
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}

TEST_CASE("Delegated project graph notifications require matching device, revision and validation request",
          "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    rhi::Shutdown();
    RenderPreview preview;
    preview.UseProjectGraph();
    bool isAdmitted = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    QSignalSpy framesReady(&preview, &RenderPreview::FrameReady);
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    const RenderScene sceneA = MakeScene(QByteArrayLiteral("delegated-a"));
    REQUIRE(preview.SetScene(sceneA) == true);
    const uint64 worldRevisionA = preview.GetWorldRevision();
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("No headless Vulkan device; install lavapipe to exercise delegated frame identity");
    }
    REQUIRE(hasStarted == true);
    const uint64 deviceSerial = preview.GetDeviceSerial();
    const PreviewFrameIdentity frameA
    {
        .ValidationRequest = 0,
        .WorldRevision = worldRevisionA,
        .DeviceSerial = deviceSerial,
        .SceneIdentity = sceneA.Identity,
    };
    preview.NotifyProjectFrame(frameA);
    REQUIRE(framesReady.count() == 1);
    CHECK(preview.GetCompletedFrameIdentity().SceneIdentity == sceneA.Identity);
    CHECK(preview.GetCompletedFrameIdentity().WorldRevision == worldRevisionA);

    // Replace A with B, begin attempt 1, cancel it, then begin attempt 2 for the same B asset.
    const RenderScene sceneB = MakeScene(QByteArrayLiteral("delegated-b"));
    REQUIRE(preview.SetScene(sceneB) == true);
    const uint64 worldRevisionB = preview.GetWorldRevision();
    const uint64 attempt1 = preview.BeginValidationFrame();
    preview.EndValidationFrame(attempt1);
    const uint64 attempt2 = preview.BeginValidationFrame();
    REQUIRE(attempt2 != attempt1);

    // Stale A, wrong device serial, wrong world revision, and attempt 1's delayed B must all be ignored.
    preview.NotifyProjectFrame(frameA);
    preview.NotifyProjectFrame(
    {
        .ValidationRequest = attempt2,
        .WorldRevision = worldRevisionB,
        .DeviceSerial = deviceSerial + 1,
        .SceneIdentity = sceneB.Identity,
    });
    preview.NotifyProjectFrame(
    {
        .ValidationRequest = attempt2,
        .WorldRevision = worldRevisionA,
        .DeviceSerial = deviceSerial,
        .SceneIdentity = sceneB.Identity,
    });
    preview.NotifyProjectFrame(
    {
        .ValidationRequest = attempt1,
        .WorldRevision = worldRevisionB,
        .DeviceSerial = deviceSerial,
        .SceneIdentity = sceneB.Identity,
    });
    CHECK(framesReady.count() == 1);
    CHECK(preview.GetCompletedFrameIdentity().SceneIdentity == sceneA.Identity);

    const PreviewFrameIdentity frameB2
    {
        .ValidationRequest = attempt2,
        .WorldRevision = worldRevisionB,
        .DeviceSerial = deviceSerial,
        .SceneIdentity = sceneB.Identity,
    };
    preview.NotifyProjectFrame(frameB2);
    REQUIRE(framesReady.count() == 2);
    CHECK(preview.GetCompletedFrameIdentity().SceneIdentity == sceneB.Identity);
    CHECK(preview.GetCompletedFrameIdentity().WorldRevision == worldRevisionB);
    CHECK(preview.GetCompletedFrameIdentity().ValidationRequest == attempt2);
    preview.EndValidationFrame(attempt2);
    preview.Stop();
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}
