#include "internal/preview_gpu_generation.h"
#include "internal/preview_shading.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"

#include <ludus/graphics/renderer/viewport.hpp>

#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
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
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && (defined(Q_OS_LINUX) || defined(Q_OS_MACOS))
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

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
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

TEST_CASE("Every native preview producer submits offscreen-only frames", "[editor][preview-generation][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && (defined(Q_OS_LINUX) || defined(Q_OS_MACOS))
    rhi::Shutdown();
    RenderPreview preview;
    bool isAdmitted = false;
    QObject::connect(&preview, &RenderPreview::DeviceRequested, &preview, [&preview, &isAdmitted]() {
        isAdmitted = preview.AdmitOffscreenDevice();
    });
    preview.Resize(PREVIEW_PIXELS, PREVIEW_PIXELS);
    REQUIRE(preview.SetScene(MakeScene(QByteArrayLiteral("offscreen"))) == true);
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless GPU device");
    }
    REQUIRE(hasStarted == true);
    // The admitted device refuses surface passes, so no producer on it can wait for a drawable.
    REQUIRE(rhi::BeginFrame(preview.GetDevice(), preview.GetSurface()) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginRasterPass(preview.GetDevice(), rhi::RasterPassDescription{}) == rhi::RasterStatus::InvalidState);
    rhi::SubmissionToken empty;
    REQUIRE(rhi::EndFrame(preview.GetDevice(), empty) == rhi::RasterStatus::Ready);
    // The viewport still draws and publishes its image.
    REQUIRE(AwaitFrame(preview) == true);
    renderer::ViewportFrame frame;
    renderer::ViewportImage image;
    REQUIRE(preview.TakeFrame(frame, image) == true);
    CHECK(image.Width == static_cast<uint32>(PREVIEW_PIXELS));
    preview.ReleaseFrame(frame);
    preview.Stop();
#else
    SKIP("Requires the native preview's headless device");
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
    CHECK(preview.GetWorldRevision() == 0);
    REQUIRE(preview.SetScene(first) == true);
    const bool hasStarted = preview.Start();
    if (isAdmitted == false)
    {
        SKIP("[capability-unavailable:portable-raster] No headless Vulkan device; install lavapipe");
    }
    REQUIRE(hasStarted == true);
    REQUIRE(AwaitFrame(preview) == true);
    const uint64 firstRevision = preview.GetWorldRevision();
    CHECK(preview.GetCompletedFrameIdentity().WorldRevision == firstRevision);
    CHECK(preview.HasCurrentSceneFrame() == true);
    // Lease the shown image for the whole replacement, as Qt does: one slot remains to draw into.
    renderer::ViewportFrame shownFrame;
    renderer::ViewportImage shownImage;
    REQUIRE(preview.TakeFrame(shownFrame, shownImage) == true);
    // The current identity again is the same scene, whose completed frame remains valid.
    REQUIRE(preview.SetScene(first) == true);
    CHECK(preview.GetWorldRevision() == firstRevision);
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
    QVector<uint64> completedRevisions;
    QObject::connect(&preview, &RenderPreview::FrameReady, &preview, [&preview, &completedRevisions]() {
        completedRevisions.append(preview.GetCompletedFrameIdentity().WorldRevision);
        // A receiver may still take an overtaken frame here, to keep drawing it.
        CHECK(preview.HasPendingFrame() == true);
    });
    REQUIRE(preview.SetScene(replacement) == true);
    const uint64 replacementRevision = preview.GetWorldRevision();
    CHECK(replacementRevision != firstRevision);
    CHECK(preview.FrameAvailable() == true);
    CHECK(preview.HasCurrentSceneFrame() == false);
    REQUIRE(QTest::qWaitFor([&]() { return completedRevisions.isEmpty() == false; }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(completedRevisions.first() == firstRevision);
    // Declined by every receiver, it must return its slot or the replacement could never draw.
    REQUIRE(QTest::qWaitFor([&preview]() { return preview.HasCurrentSceneFrame(); }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    CHECK(completedRevisions.last() == replacementRevision);
    // The shown image outlives the replacement's publication and retires only when its consumer returns it.
    CHECK(rhi::GetStatus(preview.GetDevice(), shownImage.Texture) == rhi::RasterStatus::Ready);
    preview.ReleaseFrame(shownFrame);
    CHECK(rhi::GetStatus(preview.GetDevice(), shownImage.Texture) ==
          (isRestarting == true ? rhi::RasterStatus::InvalidHandle : rhi::RasterStatus::Ready));

    // Return to the first scene and back: the frame of the first attempt has an equal identity.
    REQUIRE(SubmitFrame(preview) == true);
    REQUIRE(preview.SetScene(first) == true);
    CHECK(preview.GetWorldRevision() != firstRevision);
    REQUIRE(preview.SetScene(replacement) == true);
    const uint64 reopenedRevision = preview.GetWorldRevision();
    CHECK(reopenedRevision != replacementRevision);
    completedRevisions.clear();
    REQUIRE(QTest::qWaitFor([&preview]() { return preview.HasCurrentSceneFrame(); }, PREVIEW_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(completedRevisions.size() >= 2);
    CHECK(completedRevisions.first() == replacementRevision);
    CHECK(completedRevisions.last() == reopenedRevision);
    preview.Stop();
    CHECK(preview.HasCurrentSceneFrame() == false);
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

    SECTION("Only the drawable revision releases a walk after the last support is removed")
    {
        RenderScene floor = MakeScene(QByteArrayLiteral("walk-floor"));
        floor.Meshes[0].Positions = {{-2, 0, -2}, {0, 0, 2}, {2, 0, -2}};
        floor.StaticColliderEntityIds.insert(floor.Objects[0].Id);
        REQUIRE(preview.SetScene(floor) == true);
        const PreviewFrameIdentity supported
        {
            .WorldRevision = preview.GetWorldRevision(),
            .DeviceSerial = deviceSerial,
            .SceneIdentity = floor.Identity,
        };
        preview.NotifyProjectFrame(supported);
        ludus::gameplay::camera::CameraSample spawn = preview.GetVisibleCameraSample();
        spawn.Pose.Position = {0, 1.6, 0};
        QString error;
        REQUIRE(preview.BeginFirstPerson(spawn, error) == true);
        RenderScene hole = MakeScene(QByteArrayLiteral("walk-hole"));
        REQUIRE(preview.SetScene(hole, true) == true);
        preview.NotifyProjectFrame(supported);
        preview.AdvanceFirstPerson({}, 0.1F, 1, false);
        CHECK(preview.GetVisibleCameraSample().Pose.Position == spawn.Pose.Position);
        preview.NotifyProjectFrame(
        {
            .WorldRevision = preview.GetWorldRevision(),
            .DeviceSerial = deviceSerial,
            .SceneIdentity = hole.Identity,
        });
        preview.AdvanceFirstPerson({}, 0.1F, 1, false);
        CHECK(preview.GetVisibleCameraSample().Pose.Position.Y < spawn.Pose.Position.Y);
    }
    preview.Stop();
#else
    SKIP("Headless preview generation regression requires the native Linux preview");
#endif
}
