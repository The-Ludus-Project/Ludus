// The World demo's atlas-backed sprites in the World viewport, compared with the game itself.
// See docs/architecture/renderer-systems.md#atlas-backed-sprites.
#include "internal/preview_gpu_generation.h"
#include "internal/preview_shader_set.h"
#include "internal/preview_shading.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_device_description.h"
#include "internal/world_workspace.h"

#include <ludus/content/sprite_format/limits.h>
#include <ludus/content/sprite_format/luspr.h>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/hosted_window.h>

#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
void Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray ReadMarkerAtlas()
{
    QFile file(QStringLiteral(LUDUS_WORLD_SPRITE_FIXTURES "/marker.luspr"));
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

QByteArray MakeActor(const char* id,
                     const char* role,
                     const char* target,
                     float64 x,
                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a position, then its sheet slot.
                     float64 y,
                     int32 frame,
                     bool isMirrored,
                     bool isWalking = false)
{
    // A micrometre per second keeps the actors on the pixels where the World puts them, so Play shows the Editor's
    // first frame. Speed zero is not a valid actor. A walking actor plays its clip at a millimetre per second.
    const QByteArray pose = QByteArrayLiteral(",\"sprite_pose\":{\"frame\":") + QByteArray::number(frame) +
                            ",\"mirrored\":" + (isMirrored == true ? "true" : "false") + "}";
    return QByteArrayLiteral("{\"id\":\"") + id + "\",\"name\":\"" + id +
           "\",\"components\":{\"transform\":{\"x\":" + QByteArray::number(x) + ",\"y\":" + QByteArray::number(y) +
           ",\"rotation\":0,\"scale_x\":1,\"scale_y\":1},\"" + role +
           "\":{\"speed\":" + (isWalking == true ? "0.001" : "0.000001") + ",\"health\":3,\"sprite\":\"" +
           (target[0] == '\0' ? "player" : "guard") + "\"" + target + "}" + (isWalking == true ? QByteArray() : pose) +
           "}}";
}

QByteArray MakeSettings(const QByteArray& atlas)
{
    return QByteArrayLiteral("{\"id\":\"level-settings\",\"name\":\"Level settings\",\"components\":{\"settings\":"
                             "{\"id\":\"sprites\",\"seed\":\"42\",\"min_x\":-4,\"min_y\":-20,\"max_x\":4,"
                             "\"max_y\":20,\"camera_x\":0,\"camera_y\":0,\"vertical_extent\":6}") +
           (atlas.isEmpty() == true ? QByteArray() : ",\"sprite_atlas\":{\"file\":\"" + atlas + "\"}") + "}}";
}

/// Slots 2 and 3 end one row of the sheet and start the next. The player's layer covers the guard behind it.
QByteArray MakeWorld(int32 firstFrame, const QByteArray& atlas)
{
    const char* target = ",\"target\":\"player-start\"";
    return QByteArrayLiteral("{\"version\":1,\"schema\":\"ludus.world-demo.v1\",\"entities\":[") +
           MakeActor("player-start", "player", "", 0.13, 0.21, firstFrame, false) + "," +
           MakeActor("guard-a", "enemy", target, 0.52, 0.47, 3, false) + "," +
           MakeActor("guard-b", "enemy", target, -2.37, -1.11, 3, true) + "," +
           MakeActor("guard-c", "enemy", target, 2.71, -1.43, 5, true) + "," + MakeSettings(atlas) + "]}";
}

/// A project directory holding one World and its atlas.
struct Project final
{
    QTemporaryDir Directory;
    QString Root;
    QString World;
};

void MakeProject(Project& outProject, const QByteArray& world)
{
    REQUIRE(outProject.Directory.isValid());
    outProject.Root = QFileInfo(outProject.Directory.path()).canonicalFilePath();
    outProject.World = QDir(outProject.Root).filePath(QStringLiteral("room.world.json"));
    REQUIRE(QDir(outProject.Root).mkpath(QStringLiteral("art")));
    Write(QDir(outProject.Root).filePath(QStringLiteral("art/marker.luspr")), ReadMarkerAtlas());
    Write(outProject.World, world);
}

bool LoadScene(const Project& project, const QByteArray& world, RenderScene& outScene, QString& outError)
{
    Write(project.World, world);
    WorldWorkspace workspace;
    workspace.SetProject(project.Root, 1);
    INFO(world.toStdString());
    REQUIRE(workspace.Open(project.World));
    const bool isLoaded = RenderScene::Load(project.Root, workspace.Document(), outScene, outError);
    UNSCOPED_INFO("Load message: " << outError.toStdString());
    return isLoaded;
}

#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
constexpr int32 TIMEOUT_MILLISECONDS = 20000;
constexpr int32 POLL_MILLISECONDS = 10;
/// Frames that must follow a change before a capture shows it.
constexpr uint64 PRESENTED_FRAMES = 4;
/// Largest difference, in eight-bit codes per channel, between the Editor's and the game's pixel.
constexpr int32 CHANNEL_TOLERANCE = 2;
/// Side in pixels of the viewport's top-right corner, where the Editor draws its axis gizmo over the image.
constexpr int32 GIZMO_EXTENT = 110;
/// Directory for PNG captures of both images; captures are skipped when unset.
constexpr const char* SHOT_DIRECTORY_VARIABLE = "LUDUS_VIEWPORT_DEBUG_SHOTS";
/// Player executable to compare instead of the one of this build, such as a relocated installed package's.
constexpr const char* PLAYER_VARIABLE = "LUDUS_TEST_WORLD_DEMO_PLAYER";

template <typename Condition>
bool AwaitCondition(Condition condition)
{
    QElapsedTimer wait;
    wait.start();
    while (condition() == false && wait.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    return condition();
}

QImage GrabViewport()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport"))
        {
            return static_cast<QQuickWindow*>(window)->grabWindow().convertToFormat(QImage::Format_RGB32);
        }
    }
    return {};
}

void SaveShot(const QImage& image, const QString& name)
{
    const QString directory = qEnvironmentVariable(SHOT_DIRECTORY_VARIABLE);
    if (directory.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(directory) == true);
        REQUIRE(image.save(QDir(directory).filePath(name + QStringLiteral(".png"))) == true);
    }
}

/// Slots of the marker sheet: three columns by two rows.
constexpr int32 SHEET_SLOTS = 6;

/// One guard walks in place beside six guards held on slots 0 to 5.
QByteArray MakeWalkingWorld()
{
    constexpr float64 SPACING = 1.1;
    const char* target = ",\"target\":\"player-start\"";
    // The player stands to the right, so the walking guard faces right like the held ones.
    QByteArray entities = MakeActor("player-start", "player", "", 3.3, 2, 0, false) + "," +
                          MakeActor("walker", "enemy", target, -3 * SPACING, -1, 0, false, true);
    for (int32 slot = 0; slot < SHEET_SLOTS; ++slot)
    {
        const QByteArray id = "held-" + QByteArray::number(slot);
        entities += "," + MakeActor(id.constData(), "enemy", target, (slot - 2) * SPACING, -1, slot, false);
    }
    return "{\"version\":1,\"schema\":\"ludus.world-demo.v1\",\"entities\":[" + entities + "," +
           MakeSettings("art/marker.luspr") + "]}";
}

/// Start the World-demo player in the workspace's viewport.
void StartPlayer(WorldWorkspace& inoutWorkspace, const QString& world, QProcess& inoutGame)
{
    QString address;
    REQUIRE(inoutWorkspace.PreparePlay(PlayMode::InViewport, address) == PlayWindow::InViewport);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), address);
    inoutGame.setProcessEnvironment(environment);
    const QString player = qEnvironmentVariable(PLAYER_VARIABLE, QStringLiteral(LUDUS_WORLD_DEMO_PLAYER));
    INFO("Player: " << player.toStdString());
    inoutGame.start(player, {QStringLiteral("--level"), world});
    REQUIRE(inoutGame.waitForStarted() == true);
}

/// Slot shown by the leftmost sprite in the lower half of the image, found by comparing it with the six held
/// sprites to its right; -1 while a sprite is missing or it equals none of them.
int32 FindWalkingSlot(const QImage& image)
{
    if (image.isNull() == true)
    {
        return -1;
    }
    // Every marker cell is opaque to its edges, so floor columns separate the cells.
    const QRgb floor = image.pixel(0, image.height() - 1);
    const int32 top = image.height() / 2;
    const auto isFloorColumn = [&](int32 x) {
        for (int32 y = top; y < image.height(); ++y)
        {
            if (image.pixel(x, y) != floor)
            {
                return false;
            }
        }
        return true;
    };
    QImage cells[SHEET_SLOTS + 1];
    int32 count = 0;
    for (int32 x = 0; x < image.width() && count <= SHEET_SLOTS; ++x)
    {
        const int32 left = x;
        while (x < image.width() && isFloorColumn(x) == false)
        {
            ++x;
        }
        if (x > left)
        {
            cells[count++] = image.copy(left, top, x - left, image.height() - top);
        }
    }
    for (int32 slot = 0; slot < SHEET_SLOTS && count == SHEET_SLOTS + 1; ++slot)
    {
        if (cells[0] == cells[slot + 1])
        {
            return slot;
        }
    }
    return -1;
}

/// Pixels outside the gizmo's corner whose channels differ by more than CHANNEL_TOLERANCE. The room's floor fills the
/// view, so the Editor's grid and backdrop are hidden behind it.
int32 CountDifferences(const QImage& first, const QImage& second)
{
    int32 count = 0;
    for (int32 y = 0; y < first.height(); ++y)
    {
        for (int32 x = 0; x < first.width(); ++x)
        {
            if (x >= first.width() - GIZMO_EXTENT && y < GIZMO_EXTENT)
            {
                continue;
            }
            const QRgb a = first.pixel(x, y);
            const QRgb b = second.pixel(x, y);
            count += std::abs(qRed(a) - qRed(b)) > CHANNEL_TOLERANCE ||
                             std::abs(qGreen(a) - qGreen(b)) > CHANNEL_TOLERANCE ||
                             std::abs(qBlue(a) - qBlue(b)) > CHANNEL_TOLERANCE
                         ? 1
                         : 0;
        }
    }
    return count;
}
#endif
} // namespace

TEST_CASE("The World viewport's scene carries the World demo's sprites and explains a rejected atlas",
          "[editor][world][world-demo][sprites]")
{
    Project project;
    MakeProject(project, MakeWorld(2, "art/marker.luspr"));
    RenderScene scene;
    QString error;
    REQUIRE(LoadScene(project, MakeWorld(2, "art/marker.luspr"), scene, error));
    REQUIRE(scene.Sprites.IsPresent() == true);
    CHECK(scene.Sprites.Atlas == ReadMarkerAtlas());
    REQUIRE(scene.Sprites.Sprites.size() == 4);
    int32 spriteObjects = 0;
    for (const PreviewObject& object : scene.Objects)
    {
        // The objects stay pickable under their entity; only their drawing changes.
        spriteObjects += object.IsSprite == true && object.Id.isEmpty() == false ? 1 : 0;
    }
    CHECK(spriteObjects == 4);
    bool hasPlayer = false;
    for (const ludus::graphics::sprites::WorldSprite& sprite : scene.Sprites.Sprites)
    {
        hasPlayer = hasPlayer || (sprite.Layer == 1 && sprite.Frame == 2 && sprite.IsMirrored == false);
    }
    CHECK(hasPlayer == true);
    const QByteArray identity = scene.Identity;

    // Without its own atlas a World shows the built-in one.
    REQUIRE(LoadScene(project, MakeWorld(2, {}), scene, error));
    CHECK(scene.Sprites.IsPresent() == true);
    CHECK(scene.Sprites.Atlas != ReadMarkerAtlas());
    CHECK(scene.Identity != identity);

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the World, the named subject, then its repair.
    const auto expectRejected = [&](const QByteArray& world, const char* subject, const char* repair) {
        RenderScene kept = scene;
        QString reason;
        REQUIRE_FALSE(LoadScene(project, world, kept, reason));
        INFO(reason.toStdString());
        CHECK(reason.contains(QLatin1String(subject)) == true);
        CHECK(reason.contains(QLatin1String(repair)) == true);
        CHECK(kept.Identity == scene.Identity);
    };
    expectRejected(MakeWorld(2, "art/absent.luspr"), "art/absent.luspr", "ludus-cook sprites");
    // Zero-based slot 6 of six: a repeating sampler would wrap it to slot 0.
    expectRejected(MakeWorld(6, "art/marker.luspr"), "player-start / Sprite pose / Frame", "0 to 5");
    QByteArray oversized = ReadMarkerAtlas();
    qToLittleEndian(static_cast<uint32>(ludus::content::sprite_format::MAX_PAGE_EXTENT + 1),
                    oversized.data() + ludus::content::sprite_format::HEADER_BYTES +
                        ludus::content::sprite_format::PAGE_WIDTH_FIELD);
    Write(QDir(project.Root).filePath(QStringLiteral("art/oversized.luspr")), oversized);
    expectRejected(MakeWorld(2, "art/oversized.luspr"), "art/oversized.luspr", "smaller page extent");
#if !defined(Q_OS_WIN)
    // A link out of the World's directory would not exist in an installed game.
    QTemporaryDir elsewhere;
    const QString outside = elsewhere.filePath(QStringLiteral("marker.luspr"));
    Write(outside, ReadMarkerAtlas());
    REQUIRE(QFile::link(outside, QDir(project.Root).filePath(QStringLiteral("art/link.luspr"))));
    expectRejected(MakeWorld(2, "art/link.luspr"), "art/link.luspr", "ludus-cook sprites");
#endif
}

TEST_CASE("A sprite view that is still uploading is kept until it is drawable", "[editor][world-demo][sprites][gpu]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    namespace rhi = ludus::graphics::rhi;
    namespace renderer = ludus::graphics::renderer;
    constexpr uint32 EXTENT_PIXELS = 64;
    constexpr int32 WAIT_MILLISECONDS = 30000;
    Project project;
    MakeProject(project, MakeWorld(2, "art/marker.luspr"));
    RenderScene scene;
    QString error;
    REQUIRE(LoadScene(project, MakeWorld(2, "art/marker.luspr"), scene, error));

    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    const rhi::DeviceStatus started = rhi::CreateDevice({ .Name = "Ludus sprite view test", .Version = 1 },
                                                        { .Width = 1, .Height = 1 },
                                                        MakeViewportDeviceDescription(),
                                                        device,
                                                        surface);
    if (started != rhi::DeviceStatus::Ready)
    {
        SKIP("[capability-unavailable:portable-raster] No headless device; install lavapipe to run this test");
    }
    {
        PreviewGpuGeneration generation(device, scene, PreviewShading::Albedo, PreviewShaderSet{});
        const bool isPrepared = QTest::qWaitFor(
            [&]() {
                return rhi::PollLifetime(device) == rhi::RasterStatus::Ready &&
                       generation.Prepare(surface, error) != PreviewPreparationStatus::Pending;
            },
            WAIT_MILLISECONDS);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        REQUIRE(generation.IsPrepared() == true);
        REQUIRE(generation.ShouldDrawSprites() == true);
        const rhi::RasterStatus created = generation.Viewport.Initialize(generation.Renderer,
                                                                         device,
                                                                         EXTENT_PIXELS,
                                                                         EXTENT_PIXELS,
                                                                         1,
                                                                         renderer::ViewportColorMode::Linear8);
        REQUIRE((created == rhi::RasterStatus::Ready || created == rhi::RasterStatus::Pending));
        const auto poll = [&]() {
            return rhi::PollLifetime(device) == rhi::RasterStatus::Ready &&
                   generation.Viewport.Poll() == rhi::RasterStatus::Ready;
        };
        REQUIRE(QTest::qWaitFor(poll, WAIT_MILLISECONDS) == true);

        renderer::ViewDescription view;
        view.ScheduledUpload = true;
        renderer::ViewReport report;
        // A software GPU can finish a small upload before the call returns, and that view is drawable at once. Ask
        // until one is still uploading.
        rhi::RasterStatus requested = rhi::RasterStatus::Ready;
        static_cast<void>(QTest::qWaitFor(
            [&]() {
                requested = generation.UpdateView(view, EXTENT_PIXELS, EXTENT_PIXELS, report);
                return requested != rhi::RasterStatus::Ready;
            },
            WAIT_MILLISECONDS));
        REQUIRE(requested == rhi::RasterStatus::Pending);
        REQUIRE(generation.Viewport.HasPendingView() == true);
        // A camera that moves on every tick asks again before the upload is done.
        CHECK(generation.UpdateView(view, EXTENT_PIXELS, EXTENT_PIXELS, report) == rhi::RasterStatus::NotReady);
        CHECK(generation.Viewport.HasPendingView() == true);
        REQUIRE(QTest::qWaitFor([&]() { return poll() == true && generation.Viewport.HasPendingView() == false; },
                                WAIT_MILLISECONDS) == true);
        // The next request is accepted, so the latest camera follows.
        const rhi::RasterStatus latest = generation.UpdateView(view, EXTENT_PIXELS, EXTENT_PIXELS, report);
        CHECK((latest == rhi::RasterStatus::Ready || latest == rhi::RasterStatus::Pending));
    }
    rhi::Shutdown();
#else
    SKIP("Needs the native GPU preview's headless device");
#endif
}

TEST_CASE("The World viewport shows the World-demo game's sprite pixels at two sizes and keeps them after a rejection",
          "[editor][play][viewport][gpu][sprites][.play-native]")
{
#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    if (qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT") == QStringLiteral("offscreen") ||
        QGuiApplication::platformName() == QStringLiteral("offscreen"))
    {
        SKIP("Needs a native display plugin that shares the viewport's GPU device with Qt");
    }
    Project project;
    MakeProject(project, MakeWorld(2, "art/marker.luspr"));
    WorldWorkspace workspace;
    // Windows limits a window with a frame to the size of the screen, and a hosted runner's screen is 1024x768.
    workspace.setWindowFlag(Qt::FramelessWindowHint);
    workspace.resize(1200, 850);
    workspace.show();
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(project.World));
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(AwaitCondition([&preview]() { return preview.Running() == true && preview.Frames() >= 2; }));
    PreviewViewport* viewport =
        static_cast<PreviewViewport*>(workspace.findChild<QWidget*>(QStringLiteral("worldViewport")));
    REQUIRE(viewport != nullptr);
    const auto awaitFrames = [viewport]() {
        const uint64 shown = viewport->PresentedFrames();
        REQUIRE(AwaitCondition([&]() { return viewport->PresentedFrames() >= shown + PRESENTED_FRAMES; }));
    };
    struct WindowSize final
    {
        int32 Width = 0;
        int32 Height = 0;
    };
    const WindowSize sizes[]{{1200, 850}, {1000, 520}};
    const auto showSize = [&workspace, &awaitFrames](const WindowSize& size) {
        workspace.resize(size.Width, size.Height);
        awaitFrames();
        // Both captures of one size must come from windows of that size.
        REQUIRE(workspace.windowHandle() != nullptr);
        CAPTURE(workspace.windowHandle()->width(), workspace.windowHandle()->height());
        REQUIRE(workspace.windowHandle()->size() == QSize(size.Width, size.Height));
    };
    QImage edited[2];
    for (usize i = 0; i < 2; ++i)
    {
        showSize(sizes[i]);
        edited[i] = GrabViewport();
        REQUIRE(edited[i].isNull() == false);
        SaveShot(edited[i], QStringLiteral("sprites-editor-%1").arg(i));
    }
    // The marker's cell is 16 texels; its height on screen is the actor's 0.8 m over the room's 8 m width.
    const auto getScale = [](const QImage& image) { return image.width() / 10 / 16; };
    REQUIRE(getScale(edited[0]) == getScale(edited[1]) + 1);

    QProcess game;
    StartPlayer(workspace, project.World, game);
    REQUIRE(AwaitCondition([&]() { return &viewport->GetFrameSource() != &preview; }));
    for (usize i = 2; i-- > 0;)
    {
        showSize(sizes[i]);
        const QImage played = GrabViewport();
        CAPTURE(i, played.width(), played.height(), edited[i].width(), edited[i].height());
        REQUIRE(played.size() == edited[i].size());
        SaveShot(played, QStringLiteral("sprites-play-%1").arg(i));
        INFO("size " << played.width() << "x" << played.height());
        CHECK(CountDifferences(played, edited[i]) == 0);
    }
    workspace.RequestPlayClose();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitCode() == 0);
    REQUIRE(AwaitCondition([&]() { return workspace.IsPlayingInViewport() == false; }));
    awaitFrames();

    // Removing the atlas on disk fails the reload where the user acted, and the last view stays.
    const QImage before = GrabViewport();
    CHECK(CountDifferences(before, edited[0]) == 0);
    REQUIRE(QFile::remove(QDir(project.Root).filePath(QStringLiteral("art/marker.luspr"))));
    RenderPanel* panel = workspace.findChild<RenderPanel*>(QStringLiteral("worldRenderPanel"));
    REQUIRE(panel != nullptr);
    REQUIRE(panel->Refresh(true));
    REQUIRE(AwaitCondition([panel]() { return panel->GetLoadError().isEmpty() == false; }));
    CHECK(panel->GetLoadError().contains(QStringLiteral("art/marker.luspr")) == true);
    CHECK(preview.Running() == true);
    QTest::qWait(TIMEOUT_MILLISECONDS / 100);
    CHECK(CountDifferences(GrabViewport(), before) == 0);
    // Restoring the file repairs it.
    Write(QDir(project.Root).filePath(QStringLiteral("art/marker.luspr")), ReadMarkerAtlas());
    REQUIRE(panel->Refresh(true));
    REQUIRE(AwaitCondition([panel]() { return panel->GetLoadError().isEmpty() == true; }));
    workspace.StopPreview();
#else
    SKIP("Needs Windows, macOS or Linux, the native GPU preview and the World-demo player");
#endif
}

TEST_CASE("A sequence sample shows the World demo's actors as posed meshes and their sprites return after it",
          "[editor][viewport][gpu][sprites][sequencer][.play-native]")
{
#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    if (qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT") == QStringLiteral("offscreen") ||
        QGuiApplication::platformName() == QStringLiteral("offscreen"))
    {
        SKIP("Needs a native display plugin that shares the viewport's GPU device with Qt");
    }
    const QByteArray world = MakeWorld(2, "art/marker.luspr");
    Project project;
    MakeProject(project, world);
    RenderScene scene;
    QString error;
    REQUIRE(LoadScene(project, world, scene, error));
    // The rightmost sprite object is guard-c, in the image's lower right.
    const PreviewObject* guardOrNull = nullptr;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.IsSprite == true &&
            (guardOrNull == nullptr || object.Transform.Translation.X > guardOrNull->Transform.Translation.X))
        {
            guardOrNull = &object;
        }
    }
    REQUIRE(guardOrNull != nullptr);

    WorldWorkspace workspace;
    workspace.resize(1200, 850);
    workspace.show();
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(project.World));
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(AwaitCondition([&preview]() { return preview.Running() == true && preview.Frames() >= 2; }));
    PreviewViewport* viewport =
        static_cast<PreviewViewport*>(workspace.findChild<QWidget*>(QStringLiteral("worldViewport")));
    REQUIRE(viewport != nullptr);
    const auto showSample = [&](const SequencePreviewSample& sample) {
        preview.SetSequencePreview(sample);
        const uint64 shown = viewport->PresentedFrames();
        REQUIRE(AwaitCondition([&]() { return viewport->PresentedFrames() >= shown + PRESENTED_FRAMES; }));
        return GrabViewport();
    };
    const QImage sprites = showSample({});
    REQUIRE(sprites.isNull() == false);

    SequencePreviewSample sample;
    sample.Transforms.insert(guardOrNull->Id, guardOrNull->Transform);
    const QImage meshes = showSample(sample);
    CHECK(CountDifferences(meshes, sprites) > 0);
    sample.HiddenObjects.insert(guardOrNull->Id);
    const QImage hidden = showSample(sample);
    // Only the hidden guard changes, so items still match the objects they draw.
    CHECK(CountDifferences(hidden, meshes) > 0);
    const QRect rest(0, 0, meshes.width() * 2 / 3, meshes.height());
    CHECK(CountDifferences(hidden.copy(rest), meshes.copy(rest)) == 0);
    SaveShot(hidden, QStringLiteral("sprites-sequence"));

    CHECK(CountDifferences(showSample({}), sprites) == 0);
    workspace.StopPreview();
#else
    SKIP("Needs Windows, macOS or Linux, the native GPU preview and the World-demo player");
#endif
}

TEST_CASE("A walking World-demo guard steps from slot 2 to 3 and wraps from slot 5 to 0 in the viewport",
          "[editor][play][viewport][gpu][sprites][.play-native]")
{
#if defined(LUDUS_WORLD_DEMO_PLAYER) && (defined(Q_OS_MACOS) || defined(Q_OS_LINUX) || defined(Q_OS_WIN))
    if (qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT") == QStringLiteral("offscreen") ||
        QGuiApplication::platformName() == QStringLiteral("offscreen"))
    {
        SKIP("Needs a native display plugin that shares the viewport's GPU device with Qt");
    }
    Project project;
    MakeProject(project, MakeWalkingWorld());
    WorldWorkspace workspace;
    workspace.resize(1200, 850);
    workspace.show();
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(project.World));
    RenderPreview& preview = workspace.GetRenderPreview();
    PreviewViewport* viewport =
        static_cast<PreviewViewport*>(workspace.findChild<QWidget*>(QStringLiteral("worldViewport")));
    REQUIRE(viewport != nullptr);
    // Qt creates the window's GPU device with its first frame; on Metal, a capture before that can leave every
    // later capture empty.
    REQUIRE(
        AwaitCondition([&]() { return preview.Running() == true && viewport->PresentedFrames() >= PRESENTED_FRAMES; }));
    // The Editor has no presentation clock while editing: it holds the clip's first frame.
    REQUIRE(AwaitCondition([]() { return FindWalkingSlot(GrabViewport()) == 0; }));
    SaveShot(GrabViewport(), QStringLiteral("sprites-walk-editor"));
    QProcess game;
    StartPlayer(workspace, project.World, game);
    REQUIRE(AwaitCondition([&]() { return &viewport->GetFrameSource() != &preview; }));
    bool hasChangedRow = false;
    bool hasWrapped = false;
    int32 previous = -1;
    const auto hasShownBoth = [&]() {
        const QImage image = GrabViewport();
        const int32 slot = FindWalkingSlot(image);
        if (slot == 3 && previous == 2 && hasChangedRow == false)
        {
            hasChangedRow = true;
            SaveShot(image, QStringLiteral("sprites-walk-play"));
        }
        hasWrapped = hasWrapped || (slot == 0 && previous == SHEET_SLOTS - 1);
        previous = slot >= 0 ? slot : previous;
        return hasChangedRow == true && hasWrapped == true;
    };
    static_cast<void>(AwaitCondition(hasShownBoth));
    CHECK(hasChangedRow == true);
    CHECK(hasWrapped == true);
    workspace.RequestPlayClose();
    REQUIRE(game.waitForFinished(TIMEOUT_MILLISECONDS) == true);
    CHECK(game.exitCode() == 0);
    workspace.StopPreview();
#else
    SKIP("Needs Windows, macOS or Linux, the native GPU preview and the World-demo player");
#endif
}
