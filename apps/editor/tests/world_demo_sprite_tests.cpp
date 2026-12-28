// The World demo's atlas-backed sprites in the World viewport, compared with the game itself.
// See docs/architecture/renderer-systems.md#atlas-backed-sprites.
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_workspace.h"

#include <ludus/content/sprite_format/limits.h>
#include <ludus/content/sprite_format/luspr.h>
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

QByteArray
MakeActor(const char* id, const char* role, const char* target, float64 x, float64 y, int32 frame, bool isMirrored)
{
    // A micrometre per second keeps the actors on the pixels where the World puts them, so Play shows the Editor's
    // first frame. Speed zero is not a valid actor.
    return QByteArrayLiteral("{\"id\":\"") + id + "\",\"name\":\"" + id +
           "\",\"components\":{\"transform\":{\"x\":" + QByteArray::number(x) + ",\"y\":" + QByteArray::number(y) +
           ",\"rotation\":0,\"scale_x\":1,\"scale_y\":1},\"" + role +
           "\":{\"speed\":0.000001,\"health\":3,\"sprite\":\"" + (target[0] == '\0' ? "player" : "guard") + "\"" +
           target + "},\"sprite_pose\":{\"frame\":" + QByteArray::number(frame) +
           ",\"mirrored\":" + (isMirrored == true ? "true" : "false") + "}}}";
}

/// Slots 2 and 3 end one row of the sheet and start the next. The player's layer covers the guard behind it.
QByteArray MakeWorld(int32 firstFrame, const QByteArray& atlas)
{
    const char* target = ",\"target\":\"player-start\"";
    return QByteArrayLiteral("{\"version\":1,\"schema\":\"ludus.world-demo.v1\",\"entities\":[") +
           MakeActor("player-start", "player", "", 0.13, 0.21, firstFrame, false) + "," +
           MakeActor("guard-a", "enemy", target, 0.52, 0.47, 3, false) + "," +
           MakeActor("guard-b", "enemy", target, -2.37, -1.11, 3, true) + "," +
           MakeActor("guard-c", "enemy", target, 2.71, -1.43, 5, true) +
           ",{\"id\":\"level-settings\",\"name\":\"Level settings\",\"components\":{\"settings\":{\"id\":\"sprites\","
           "\"seed\":\"42\",\"min_x\":-4,\"min_y\":-20,\"max_x\":4,\"max_y\":20,\"camera_x\":0,\"camera_y\":0,"
           "\"vertical_extent\":6}" +
           (atlas.isEmpty() == true ? QByteArray() : ",\"sprite_atlas\":{\"file\":\"" + atlas + "\"}") + "}}]}";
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
    QImage edited[2];
    for (usize i = 0; i < 2; ++i)
    {
        workspace.resize(sizes[i].Width, sizes[i].Height);
        awaitFrames();
        edited[i] = GrabViewport();
        REQUIRE(edited[i].isNull() == false);
        SaveShot(edited[i], QStringLiteral("sprites-editor-%1").arg(i));
    }
    // The marker's cell is 16 texels; its height on screen is the actor's 0.8 m over the room's 8 m width.
    const auto getScale = [](const QImage& image) { return image.width() / 10 / 16; };
    REQUIRE(getScale(edited[0]) == getScale(edited[1]) + 1);

    QString address;
    REQUIRE(workspace.PreparePlay(PlayMode::InViewport, address) == PlayWindow::InViewport);
    QProcess game;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(ludus::platform::HOSTED_WINDOW_ENVIRONMENT_VARIABLE), address);
    game.setProcessEnvironment(environment);
    const QString player = qEnvironmentVariable(PLAYER_VARIABLE, QStringLiteral(LUDUS_WORLD_DEMO_PLAYER));
    INFO("Player: " << player.toStdString());
    game.start(player, {QStringLiteral("--level"), project.World});
    REQUIRE(game.waitForStarted() == true);
    REQUIRE(AwaitCondition([&]() { return &viewport->GetFrameSource() != &preview; }));
    for (usize i = 2; i-- > 0;)
    {
        workspace.resize(sizes[i].Width, sizes[i].Height);
        awaitFrames();
        const QImage played = GrabViewport();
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
