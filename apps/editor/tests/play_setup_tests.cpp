// Project Play start: the saved `ludus.start.json` choice, Set Up Play, and the main Play action routing.

#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_setup_dialog.h"
#include "internal/play_start.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/platform/entropy.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;

constexpr QLatin1StringView ROOM_WORLD = "assets/room.world.json"_L1;
/// How much of a rejected Play start file a failure message shows.
constexpr qsizetype MAX_SHOWN_BYTES = 120;

/// Write a default World with spawnCount First Person Players at root/relative; return the spawn keys.
QStringList WriteWorld(const QString& root, const QString& relative, int spawnCount)
{
    QByteArray schema;
    QString error;
    WorldDocument world;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QStringList keys;
    for (int i = 0; i < spawnCount; ++i)
    {
        QString id;
        REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), id, error) == true);
        keys.append(id);
    }
    const QString path = QDir(root).filePath(relative);
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    return keys;
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

PlayStartSettings MakeSettings(const QString& world, const QString& spawn)
{
    return
    {
        .World = world,
        .Controller = PlayController::FirstPerson,
        .Spawn = spawn,
        .Renderer = PlayRenderer::Raster,
    };
}

QString GetStartPath(const QString& root)
{
    return QDir(root).filePath(QString::fromLatin1(PLAY_START_FILE_NAME));
}

/// The editor state Set Up Play opens with: the project root, the open World (if any), its selection and whether
/// it has unsaved changes.
PlaySetupContext MakeContext(const QString& root,
                             const QString& openWorld = {},
                             const QString& selectedEntity = {},
                             bool isOpenWorldDirty = false)
{
    return
    {
        .Root = root,
        .OpenWorld = openWorld,
        .SelectedEntity = selectedEntity,
        .IsOpenWorldDirty = isOpenWorldDirty,
    };
}

/// Run check on the modal dialog the next exec() opens, then close it. A missing dialog fails the case instead of
/// leaving a later modal loop waiting for input that never comes.
template <typename Check>
void OnNextModal(bool& outIsSeen, Check check)
{
    QTimer::singleShot(0, qApp, [&outIsSeen, check]() mutable {
        PlaySetupDialog* dialogOrNull = qobject_cast<PlaySetupDialog*>(QApplication::activeModalWidget());
        outIsSeen = dialogOrNull != nullptr;
        if (dialogOrNull != nullptr)
        {
            check(*dialogOrNull);
            if (dialogOrNull->isVisible() == true)
            {
                dialogOrNull->reject();
            }
        }
    });
}

#if defined(Q_OS_MACOS)
/// The bound only decides when a hung project open, save or Play job fails.
constexpr int SESSION_WAIT_MILLISECONDS = 30'000;
/// The standing eye of a player whose 1.75 m box rests on the floor at y = 0.
constexpr foundation::float64 STANDING_EYE_METRES = 1.6;
/// The Static Collider floor scales the 1 m Plane to this width and depth.
constexpr foundation::float64 FLOOR_SIZE_METRES = 10;
/// The two spawns and the place the first one moves to, all on the floor.
constexpr foundation::math::Vector3d FIRST_EYE_WORLD{-2, STANDING_EYE_METRES, 0};
constexpr foundation::math::Vector3d SECOND_EYE_WORLD{2, STANDING_EYE_METRES, 0};
constexpr foundation::math::Vector3d MOVED_FIRST_EYE_WORLD{0, STANDING_EYE_METRES, -3};
/// The Aperture Slit stands beside the floor, away from both spawns.
constexpr foundation::math::Vector3d SLIT_POSITION_WORLD{0, 1, -4};
/// The exit code the fixture player reports when it fails.
constexpr int FAILED_PLAYER_EXIT_CODE = 7;
/// How long a cancelled wait is given to act anyway: three of Play's 100 ms World polls.
constexpr int CANCELLED_WAIT_MILLISECONDS = 300;

void WriteProjectDescriptor(const QString& path)
{
    WriteFile(path,
              "{\n  \"version\": 1,\n  \"name\": \"demo\",\n  \"provider\": \"cmake\",\n  \"source_dir\": \".\",\n"
              "  \"preset\": \"linux-clang-debug\",\n  \"target\": \"app\",\n"
              "  \"run\": {\n    \"cwd\": \".\",\n    \"args\": []\n  }\n}\n");
}

/// Set an entity's Transform position and its horizontal (X and Z) scale, keeping its vertical scale, other
/// components and name. The fixture's floor is a flat Plane, so only its width and depth need scaling.
void PlaceEntity(WorldDocument& inoutWorld,
                 const QString& entity,
                 const foundation::math::Vector3d& positionWorld,
                 foundation::float64 horizontalScale)
{
    const QJsonObject record = inoutWorld.Entity(entity);
    QJsonObject components = record.value(QStringLiteral("components")).toObject();
    QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    transform.insert(QStringLiteral("x"), positionWorld.X);
    transform.insert(QStringLiteral("y"), positionWorld.Y);
    transform.insert(QStringLiteral("z"), positionWorld.Z);
    transform.insert(QStringLiteral("sx"), horizontalScale);
    transform.insert(QStringLiteral("sz"), horizontalScale);
    components.insert(QStringLiteral("transform"), transform);
    QString error;
    REQUIRE(inoutWorld.Edit(entity, components, record.value(QStringLiteral("name")).toString(), error) == true);
}

/// The entity keys of a playable room: a Static Collider floor and two First Person Players standing on it.
struct PlayableRoom
{
    QString Floor;
    QString FirstSpawn;
    QString SecondSpawn;
};

PlayableRoom WritePlayableRoom(const QString& root, const QString& relative)
{
    QByteArray schema;
    QString error;
    WorldDocument world;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    PlayableRoom room;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Plane"), room.Floor, error) == true);
    PlaceEntity(world, room.Floor, {}, FLOOR_SIZE_METRES);
    REQUIRE(world.Attach(room.Floor, error, GetStaticColliderComponentId()) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), room.FirstSpawn, error) == true);
    PlaceEntity(world, room.FirstSpawn, FIRST_EYE_WORLD, 1);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), room.SecondSpawn, error) == true);
    PlaceEntity(world, room.SecondSpawn, SECOND_EYE_WORLD, 1);
    // A component the built-in Raster player leaves out, so Play has something to report.
    QString slit;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Aperture Slit"), slit, error) == true);
    PlaceEntity(world, slit, SLIT_POSITION_WORLD, 1);
    const QString path = QDir(root).filePath(relative);
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    WriteFile(path, world.Encode());
    return room;
}

/// A tool adapter that answers every job at once except play_world. For play_world it records the request and the
/// saved World the player would start, reports the player running and its first frame, and waits for Stop. With a
/// `fail` file beside it, the player fails instead with the exit code the file holds, as a crashed or refused player
/// does. A `hold` file naming `configuring`, `launching` or `first-frame` makes the job wait for Stop at that stage
/// instead, as a slow preparation, launch or first frame does.
ToolingPaths WritePlayAdapter(const QString& directory)
{
    const QString adapter = QDir(directory).filePath(QStringLiteral("play_adapter.py"));
    WriteFile(adapter, QByteArrayLiteral(R"py(import json, os, sys
from pathlib import Path
here = Path(__file__).resolve().parent
request = {}
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
def finish(outcome, stage, code, message, exit_code):
    send('result', outcome=outcome, stage=stage, code=code, message=message, cleanup_confirmed=True,
         exit_code=exit_code, signal=None)
send('ready')
request = json.loads(sys.stdin.readline())
if request['operation'] != 'play_world':
    finish('success', 'configuring', 'Ok', 'fixture ready', None)
    sys.exit(0)
project = Path(request['project']).parent
saved = (project / request['world']).read_text()
draft = Path(request['world_draft']).read_text() if request.get('world_draft') else saved
snapshot_output = request.get('snapshot_output', '')
reuse_snapshot = bool(request.get('reuse_snapshot', False))
prepare_only = bool(request.get('prepare_only', False))
with (here / 'launches.jsonl').open('a') as log:
    log.write(json.dumps(dict(world=request['world'], spawn=request['spawn'], saved=saved, draft=draft,
                              snapshot_output=snapshot_output, reuse_snapshot=reuse_snapshot,
                              prepare_only=prepare_only)) + '\n')
hold = (here / 'hold').read_text() if (here / 'hold').exists() else ''
def await_cancel(stage, message, exit_code):
    for line in sys.stdin:
        if json.loads(line).get('type') == 'cancel': break
    finish('cancelled', stage, 'Cancelled', message, exit_code)
    sys.exit(0)
if prepare_only:
    send('phase', stage='configuring')
    if (here / 'fail-prepare').exists():
        finish('failed', 'configuring', 'RuntimeFailed', 'Could not prepare replacement snapshot.', 1)
        sys.exit(0)
    if snapshot_output:
        Path(snapshot_output).write_text(draft)
    finish('success', 'configuring', 'Ok', 'World snapshot prepared.', None)
    sys.exit(0)
if not reuse_snapshot and snapshot_output:
    Path(snapshot_output).write_text(draft)
for stage in ('configuring', 'launching'):
    send('phase', stage=stage)
    if hold == stage: await_cancel(stage, 'cancelled', None)
send('phase', stage='running')
send('runtime_started', pid=os.getpid(), executable='/fixture/ludus_first_person_player', cwd=str(project),
     args=['world.luplay', request['spawn']])
if (here / 'fail').exists():
    finish('failed', 'running', 'RuntimeFailed', 'The first-person player could not continue.',
           int((here / 'fail').read_text()))
    sys.exit(0)
if hold != 'first-frame': send('runtime_ready')
await_cancel('stopping', 'runtime stopped', 0)
)py"));
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = directory;
    // The fixture adapter starts no player, but Play checks that one is installed before it asks for the job.
    tooling.BuiltInPlayerPath = QDir(directory).filePath(QStringLiteral("ludus_first_person_player"));
    WriteFile(tooling.BuiltInPlayerPath, QByteArrayLiteral("#!/bin/sh\nexit 1\n"));
    REQUIRE(QFile::setPermissions(tooling.BuiltInPlayerPath,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) == true);
    return tooling;
}

/// One play_world request the fixture adapter received, with the spawn positions of the saved and draft Worlds.
struct RecordedLaunch
{
    QString World;
    QString Spawn;
    foundation::math::Vector3d SpawnEyeWorld;
    foundation::math::Vector3d DraftEyeWorld;
    QString SnapshotOutput;
    bool ShouldReuseSnapshot = false;
    bool IsPrepareOnly = false;
};

QList<RecordedLaunch> ReadLaunches(const QString& directory)
{
    QList<RecordedLaunch> launches;
    QFile file(QDir(directory).filePath(QStringLiteral("launches.jsonl")));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return launches;
    }
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    for (const QByteArray& line : file.readAll().split('\n'))
    {
        if (line.isEmpty() == true)
        {
            continue;
        }
        const QJsonObject record = QJsonDocument::fromJson(line).object();
        WorldDocument saved;
        REQUIRE(saved.LoadSchema(schema, error) == true);
        REQUIRE(saved.Load(record.value(QStringLiteral("saved")).toString().toUtf8(), error) == true);
        WorldDocument draft;
        REQUIRE(draft.LoadSchema(schema, error) == true);
        const QByteArray draftBytes = record.contains(QStringLiteral("draft")) == true
                                          ? record.value(QStringLiteral("draft")).toString().toUtf8()
                                          : record.value(QStringLiteral("saved")).toString().toUtf8();
        REQUIRE(draft.Load(draftBytes, error) == true);
        const QString spawn = record.value(QStringLiteral("spawn")).toString();
        const QJsonObject transform = saved.Entity(spawn)
                                          .value(QStringLiteral("components"))
                                          .toObject()
                                          .value(QStringLiteral("transform"))
                                          .toObject();
        const QJsonObject draftTransform = draft.Entity(spawn)
                                               .value(QStringLiteral("components"))
                                               .toObject()
                                               .value(QStringLiteral("transform"))
                                               .toObject();
        launches.append(
        {
            .World = record.value(QStringLiteral("world")).toString(),
            .Spawn = spawn,
            .SpawnEyeWorld = {transform.value(QStringLiteral("x")).toDouble(),
                              transform.value(QStringLiteral("y")).toDouble(),
                              transform.value(QStringLiteral("z")).toDouble()},
            .DraftEyeWorld = {draftTransform.value(QStringLiteral("x")).toDouble(),
                              draftTransform.value(QStringLiteral("y")).toDouble(),
                              draftTransform.value(QStringLiteral("z")).toDouble()},
            .SnapshotOutput = record.value(QStringLiteral("snapshot_output")).toString(),
            .ShouldReuseSnapshot = record.value(QStringLiteral("reuse_snapshot")).toBool(),
            .IsPrepareOnly = record.value(QStringLiteral("prepare_only")).toBool(),
        });
    }
    return launches;
}

/// Wait until the opened project's setup check has answered and Play is available.
bool AwaitProjectReady(const EditorController& controller, const QAction& play)
{
    return QTest::qWaitFor(
        [&controller, &play] {
            return play.isEnabled() == true && controller.State().OperationPhase == Phase::Idle &&
                   controller.State().Result.Kind != Outcome::None;
        },
        SESSION_WAIT_MILLISECONDS);
}

QAction* FindStopAction(const MainWindow& window)
{
    for (QAction* action : window.findChildren<QAction*>())
    {
        if (action->text() == QStringLiteral("&Stop"))
        {
            return action;
        }
    }
    return nullptr;
}

/// Click the button named text on the next message box named objectName; outIsSeen says whether it appeared.
void ClickOnNextMessageBox(bool& outIsSeen, const QString& objectName, const QString& text)
{
    QTimer::singleShot(0, qApp, [&outIsSeen, objectName, text]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        outIsSeen = boxOrNull != nullptr && boxOrNull->objectName() == objectName;
        if (boxOrNull == nullptr)
        {
            return;
        }
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            if (button->text() == text)
            {
                button->click();
                return;
            }
        }
        boxOrNull->reject();
    });
}
#endif
} // namespace

TEST_CASE("The Play start file round-trips in its documented form", "[editor][play][play-start]")
{
    const PlayStartSettings settings = MakeSettings(ROOM_WORLD, QStringLiteral("2911fff3-b0ce-4bc9-8198-7ad63787bb9a"));
    const QByteArray expected = "{\n"
                                "  \"version\": 1,\n"
                                "  \"world\": \"assets/room.world.json\",\n"
                                "  \"controller\": \"firstPerson\",\n"
                                "  \"spawn\": \"2911fff3-b0ce-4bc9-8198-7ad63787bb9a\",\n"
                                "  \"renderer\": \"raster\"\n"
                                "}\n";
    CHECK(EncodePlayStartSettings(settings) == expected);
    PlayStartSettings parsed;
    QString error;
    REQUIRE(ParsePlayStartSettings(expected, parsed, error) == true);
    CHECK(parsed == settings);
    CHECK(error.isEmpty() == true);

    // A quote or non-ASCII name in the path survives the round trip.
    const PlayStartSettings quoted = MakeSettings(QStringLiteral("Wörlds/\"hall\".world.json"), QStringLiteral("p1"));
    REQUIRE(ParsePlayStartSettings(EncodePlayStartSettings(quoted), parsed, error) == true);
    CHECK(parsed == quoted);
}

TEST_CASE("The Play start file rejects what Play cannot start and keeps the previous value",
          "[editor][play][play-start]")
{
    const PlayStartSettings sentinel = MakeSettings(QStringLiteral("kept.world.json"), QStringLiteral("kept"));
    const QByteArray valid = R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"s",)"
                             R"("renderer":"raster"})";
    PlayStartSettings parsed = sentinel;
    QString error;
    REQUIRE(ParsePlayStartSettings(valid, parsed, error) == true);
    struct Rejection final
    {
        QByteArray Bytes;
        QString Reason;
    };
    const QList<Rejection> rejected{
        {R"([])", QStringLiteral("JSON object")},
        {R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster",)"
         R"("extra":1})",
         QStringLiteral("unknown field 'extra'")},
        {R"({"version":2,"world":"a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("version 2")},
        {R"({"version":"1","world":"a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("numeric 'version'")},
        {R"({"version":1,"world":"../a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"/a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"C:/a.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"a\\b.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"a/./b.world.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"a.json","controller":"firstPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'world'")},
        {R"({"version":1,"world":"a.world.json","controller":"thirdPerson","spawn":"s","renderer":"raster"})",
         QStringLiteral("'controller'")},
        {R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"","renderer":"raster"})",
         QStringLiteral("'spawn'")},
        {R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"a b","renderer":"raster"})",
         QStringLiteral("'spawn'")},
        {R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"s","renderer":"pathTracer"})",
         QStringLiteral("engine Raster")},
        {QByteArray(MAX_PLAY_START_BYTES + 1, ' '), QStringLiteral("larger than")},
    };
    for (const Rejection& rejection : rejected)
    {
        INFO(rejection.Bytes.left(MAX_SHOWN_BYTES).toStdString());
        parsed = sentinel;
        CHECK(ParsePlayStartSettings(rejection.Bytes, parsed, error) == false);
        CHECK(error.contains(rejection.Reason) == true);
        CHECK(parsed == sentinel);
    }
}

TEST_CASE("A Play start that asks for another renderer keeps its World and spawn and offers Use Raster for Play",
          "[editor][play][play-start]")
{
    const QByteArray pathTracer = R"({"version":1,"world":"a.world.json","controller":"firstPerson","spawn":"s",)"
                                  R"("renderer":"pathTracer"})";
    const PlayStartSettings sentinel = MakeSettings(QStringLiteral("kept.world.json"), QStringLiteral("kept"));
    PlayStartSettings parsed = sentinel;
    QString error;
    QString requested = QStringLiteral("unchanged");
    REQUIRE(ParsePlayStartSettings(pathTracer, parsed, error, &requested) == true);
    CHECK(parsed == MakeSettings(QStringLiteral("a.world.json"), QStringLiteral("s")));
    CHECK(requested == QStringLiteral("pathTracer"));
    // A Raster start clears the name; a renderer that is not a usable name is still rejected and changes nothing.
    QByteArray raster = pathTracer;
    raster.replace("pathTracer", "raster");
    REQUIRE(ParsePlayStartSettings(raster, parsed, error, &requested) == true);
    CHECK(requested.isEmpty() == true);
    const QByteArray oversized(static_cast<qsizetype>(MAX_PLAY_START_RENDERER_BYTES) + 1, 'r');
    for (const QByteArray& renderer : {QByteArray("\"\""), QByteArray("3"), QByteArray("\"") + oversized + "\""})
    {
        QByteArray bytes = pathTracer;
        bytes.replace("\"pathTracer\"", renderer);
        INFO(bytes.left(MAX_SHOWN_BYTES).toStdString());
        parsed = sentinel;
        requested = QStringLiteral("unchanged");
        CHECK(ParsePlayStartSettings(bytes, parsed, error, &requested) == false);
        CHECK(parsed == sentinel);
        CHECK(requested == QStringLiteral("unchanged"));
    }

    // Reading the file reports the requested renderer and keeps the other choices for Set Up Play.
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    const QStringList keys = WriteWorld(dir.path(), ROOM_WORLD, 2);
    WriteFile(GetStartPath(dir.path()),
              EncodePlayStartSettings(MakeSettings(ROOM_WORLD, keys[1]))
                  .replace(QByteArrayLiteral("\"raster\""), QByteArrayLiteral("\"pathTracer\"")));
    PlayStartSettings saved;
    REQUIRE(ReadPlayStartSettings(dir.path(), saved, error, &requested) == PlayStartReadStatus::UnsupportedRenderer);
    CHECK(saved == MakeSettings(ROOM_WORLD, keys[1]));
    CHECK(requested == QStringLiteral("pathTracer"));
    CHECK(error.contains(QStringLiteral("\"pathTracer\"")) == true);
    CHECK(error.contains(QStringLiteral("Use Raster for Play")) == true);

    PlaySetupDialog dialog(MakeContext(dir.path()), saved, PlaySetupDialog::Purpose::SetUpAndPlay);
    dialog.RequireRendererRepair(requested, error);
    QPushButton* useRaster = dialog.findChild<QPushButton*>(QStringLiteral("playSetupUseRaster"));
    QPushButton* accept = dialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"));
    QLabel* renderer = dialog.findChild<QLabel*>(QStringLiteral("playSetupRenderer"));
    REQUIRE(useRaster != nullptr);
    REQUIRE(accept != nullptr);
    REQUIRE(renderer != nullptr);
    CHECK(dialog.GetSettings().Spawn == keys[1]);
    CHECK(useRaster->isHidden() == false);
    CHECK(renderer->text().contains(QStringLiteral("pathTracer")) == true);
    CHECK(dialog.CanAccept() == false);
    CHECK(accept->isEnabled() == false);
    CHECK(dialog.GetProblemText() == error);

    useRaster->click();
    CHECK(useRaster->isHidden() == true);
    CHECK(renderer->text() == QStringLiteral("Engine Raster"));
    CHECK(dialog.CanAccept() == true);
    CHECK(dialog.GetProblemText().isEmpty() == true);
    accept->click();
    CHECK(dialog.GetOutcome() == PlaySetupOutcome::Saved);
    REQUIRE(ReadPlayStartSettings(dir.path(), saved, error, &requested) == PlayStartReadStatus::Ok);
    CHECK(saved == MakeSettings(ROOM_WORLD, keys[1]));
    CHECK(requested.isEmpty() == true);
}

TEST_CASE("Set Up Play and the Play notice say what Engine Raster leaves out of a World", "[editor][play][play-start]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    const QStringList keys = WriteWorld(dir.path(), ROOM_WORLD, 1);
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(dir.path(), ROOM_WORLD, world, error) == true);
    CHECK(CollectRasterPlayOmissions(world).isEmpty() == true);
    CHECK(DescribeRasterPlayOmissions(QStringLiteral("room"), {}).isEmpty() == true);
    PlaySetupDialog plain(MakeContext(dir.path(), ROOM_WORLD), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    CHECK(plain.findChild<QLabel*>(QStringLiteral("playSetupRendererNote"))->isHidden() == true);

    // A GI Probe Volume and an Absorbing Medium are outside the player's profile; the World keeps both.
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString volume;
    QString medium;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("GI Probe Volume"), volume, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Absorbing Medium"), medium, error) == true);
    WriteFile(QDir(dir.path()).filePath(ROOM_WORLD), world.Encode());
    const QList<RasterPlayOmission> omissions = CollectRasterPlayOmissions(world);
    REQUIRE(omissions.size() == 2);
    CHECK(omissions[0].Entity == volume);
    CHECK(omissions[0].ComponentLabel == QStringLiteral("GI Probe Volume"));
    CHECK(omissions[1].Entity == medium);
    CHECK(omissions[1].ComponentLabel == QStringLiteral("Absorbing Medium"));
    const QString note = DescribeRasterPlayOmissions(QStringLiteral("room"), omissions);
    CHECK(note.startsWith(QStringLiteral("Engine Raster plays room without GI Probe Volume on GI Probe Volume, "
                                         "Absorbing Medium on Absorbing Medium.")) == true);
    CHECK(note.contains(QStringLiteral("the World keeps them")) == true);
    // Past a few names the rest are counted.
    QList<RasterPlayOmission> many;
    constexpr int MANY_OMISSIONS = 5;
    for (int i = 0; i < MANY_OMISSIONS; ++i)
    {
        many.append(omissions[0]);
    }
    CHECK(DescribeRasterPlayOmissions(QStringLiteral("room"), many).contains(QStringLiteral(" and 2 more.")) == true);

    PlaySetupDialog dialog(MakeContext(dir.path(), ROOM_WORLD), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    QLabel* rendererNote = dialog.findChild<QLabel*>(QStringLiteral("playSetupRendererNote"));
    REQUIRE(rendererNote != nullptr);
    CHECK(rendererNote->isHidden() == false);
    CHECK(rendererNote->text() == note);
    // The note informs; the start can still be saved.
    CHECK(dialog.GetSettings().Spawn == keys.front());
    CHECK(dialog.CanAccept() == true);

    PlayProgressNotice notice(nullptr);
    QLabel* noticeNote = notice.findChild<QLabel*>(QStringLiteral("playProgressNote"));
    REQUIRE(noticeNote != nullptr);
    notice.SetNote(note);
    CHECK(noticeNote->isHidden() == false);
    CHECK(notice.GetNote() == note);
    notice.SetNote({});
    CHECK(noticeNote->isHidden() == true);
}

TEST_CASE("The Play start file is read and written beside the project file", "[editor][play][play-start]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    PlayStartSettings read = MakeSettings(QStringLiteral("kept.world.json"), QStringLiteral("kept"));
    const PlayStartSettings sentinel = read;
    QString error;
    CHECK(ReadPlayStartSettings(dir.path(), read, error) == PlayStartReadStatus::Missing);
    CHECK(read == sentinel);
    CHECK(error.isEmpty() == true);

    // Invalid choices are refused before anything is written.
    CHECK(WritePlayStartSettings(dir.path(),
                                 MakeSettings(QStringLiteral("../x.world.json"), QStringLiteral("s")),
                                 error) == false);
    CHECK(QFileInfo::exists(GetStartPath(dir.path())) == false);

    const PlayStartSettings settings = MakeSettings(ROOM_WORLD, QStringLiteral("spawn-key"));
    REQUIRE(WritePlayStartSettings(dir.path(), settings, error) == true);
    CHECK(ReadPlayStartSettings(dir.path(), read, error) == PlayStartReadStatus::Ok);
    CHECK(read == settings);

    // A damaged file names itself and the repair, and leaves the caller's value alone.
    WriteFile(GetStartPath(dir.path()), "{\"version\":1");
    read = sentinel;
    CHECK(ReadPlayStartSettings(dir.path(), read, error) == PlayStartReadStatus::Invalid);
    CHECK(read == sentinel);
    CHECK(error.contains(QString::fromLatin1(PLAY_START_FILE_NAME)) == true);
    CHECK(error.contains(QStringLiteral("Play Settings...")) == true);
}

TEST_CASE("Set Up Play prefers the saved spawn, then the selection, then a sole spawn", "[editor][play][play-start]")
{
    const QList<PlaySpawn> one{{ .Key = QStringLiteral("a"), .Name = QStringLiteral("A") }};
    const QList<PlaySpawn> two{{ .Key = QStringLiteral("a"), .Name = QStringLiteral("A") },
                               { .Key = QStringLiteral("b"), .Name = QStringLiteral("B") }};
    CHECK(ChoosePlaySpawn({}, QStringLiteral("a"), QStringLiteral("a")).isEmpty() == true);
    CHECK(ChoosePlaySpawn(one, {}, {}) == QStringLiteral("a"));
    CHECK(ChoosePlaySpawn(one, QStringLiteral("gone"), QStringLiteral("other")) == QStringLiteral("a"));
    CHECK(ChoosePlaySpawn(two, {}, {}).isEmpty() == true);
    CHECK(ChoosePlaySpawn(two, {}, QStringLiteral("b")) == QStringLiteral("b"));
    CHECK(ChoosePlaySpawn(two, QStringLiteral("a"), QStringLiteral("b")) == QStringLiteral("a"));
    CHECK(ChoosePlaySpawn(two, QStringLiteral("gone"), QStringLiteral("b")) == QStringLiteral("b"));
}

TEST_CASE("Set Up Play prefills a sole spawn and saves the choice", "[editor][play][play-start]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    const QStringList keys = WriteWorld(dir.path(), ROOM_WORLD, 1);
    PlaySetupDialog dialog(MakeContext(dir.path(), ROOM_WORLD), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    QComboBox* spawn = dialog.findChild<QComboBox*>(QStringLiteral("playSetupSpawn"));
    QPushButton* accept = dialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"));
    QPushButton* place = dialog.findChild<QPushButton*>(QStringLiteral("playSetupPlaceSpawn"));
    REQUIRE(spawn != nullptr);
    REQUIRE(accept != nullptr);
    REQUIRE(place != nullptr);
    CHECK(dialog.windowTitle() == QStringLiteral("Set Up Play"));
    CHECK(accept->text() == QStringLiteral("Set Up && Play"));
    CHECK(spawn->currentData().toString() == keys.front());
    CHECK(dialog.CanAccept() == true);
    CHECK(dialog.GetProblemText().isEmpty() == true);
    CHECK(place->isHidden() == true);
    CHECK(accept->isEnabled() == true);

    accept->click();
    CHECK(dialog.GetOutcome() == PlaySetupOutcome::Saved);
    PlayStartSettings saved;
    QString error;
    REQUIRE(ReadPlayStartSettings(dir.path(), saved, error) == PlayStartReadStatus::Ok);
    CHECK(saved == MakeSettings(ROOM_WORLD, keys.front()));

    // Play Settings offers the same choices with Save, starting from the saved start.
    PlaySetupDialog settings(MakeContext(dir.path()), saved, PlaySetupDialog::Purpose::Settings);
    CHECK(settings.windowTitle() == QStringLiteral("Play Settings"));
    CHECK(settings.findChild<QPushButton*>(QStringLiteral("playSetupAccept"))->text() == QStringLiteral("Save"));
    CHECK(settings.GetSettings() == saved);
}

TEST_CASE("Set Up Play asks which of several spawns starts the game", "[editor][play][play-start]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    const QStringList keys = WriteWorld(dir.path(), ROOM_WORLD, 2);
    PlaySetupDialog dialog(MakeContext(dir.path(), ROOM_WORLD), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    QComboBox* spawn = dialog.findChild<QComboBox*>(QStringLiteral("playSetupSpawn"));
    QPushButton* accept = dialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"));
    QPushButton* show = dialog.findChild<QPushButton*>(QStringLiteral("playSetupShowSpawn"));
    REQUIRE(spawn != nullptr);
    REQUIRE(accept != nullptr);
    REQUIRE(show != nullptr);
    REQUIRE(spawn->count() == 2);
    // Both presets share a name, so each row adds the entity's label, which is its ID in this version-1 World.
    CHECK(spawn->itemText(0) == QStringLiteral("First Person Player (%1)").arg(keys[0]));
    CHECK(spawn->itemText(1) == QStringLiteral("First Person Player (%1)").arg(keys[1]));
    CHECK(spawn->itemData(0, Qt::ToolTipRole).toString() == keys[0]);
    CHECK(spawn->currentIndex() == -1);
    CHECK(dialog.CanAccept() == false);
    CHECK(accept->isEnabled() == false);
    CHECK(show->isEnabled() == false);
    CHECK(dialog.GetProblemText().contains(QStringLiteral("2 First Person Players")) == true);

    spawn->setCurrentIndex(1);
    CHECK(dialog.CanAccept() == true);
    CHECK(dialog.GetProblemText().isEmpty() == true);
    QSignalSpy shown(&dialog, &PlaySetupDialog::ShowSpawnRequested);
    show->click();
    REQUIRE(shown.size() == 1);
    CHECK(shown.front().at(0).toString() == ROOM_WORLD);
    CHECK(shown.front().at(1).toString() == keys[1]);
    CHECK(dialog.GetOutcome() == PlaySetupOutcome::Cancelled);

    // The open World's selection and the saved spawn preselect a row; a vanished saved spawn says so.
    PlaySetupDialog selected(MakeContext(dir.path(), ROOM_WORLD, keys[1]), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    CHECK(selected.GetSettings().Spawn == keys[1]);
    PlaySetupDialog saved(MakeContext(dir.path(), {}, keys[1]),
                          MakeSettings(ROOM_WORLD, keys[0]),
                          PlaySetupDialog::Purpose::Settings);
    CHECK(saved.GetSettings().Spawn == keys[0]);
    PlaySetupDialog vanished(MakeContext(dir.path()),
                             MakeSettings(ROOM_WORLD, QStringLiteral("gone")),
                             PlaySetupDialog::Purpose::SetUpAndPlay);
    CHECK(vanished.CanAccept() == false);
    CHECK(vanished.GetProblemText().contains(QStringLiteral("saved spawn gone is no longer in room")) == true);
}

TEST_CASE("First Play previews Doorway without saving and commits Entrance only on explicit acceptance",
          "[editor][play][play-start][first-play-study]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    constexpr QLatin1StringView WORLD = "first-play.world.json"_L1;
    const QString path = project.filePath(WORLD);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        path) == true);
    const auto readWorld = [&]() {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    };
    const QByteArray original = readWorld();
    const PlaySetupContext context = MakeContext(project.path(), WORLD);
    PlaySetupDialog setup(context, {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    QComboBox* choicesOrNull = setup.findChild<QComboBox*>("playSetupSpawn"_L1);
    QPushButton* showOrNull = setup.findChild<QPushButton*>("playSetupShowSpawn"_L1);
    QPushButton* acceptOrNull = setup.findChild<QPushButton*>("playSetupAccept"_L1);
    REQUIRE(choicesOrNull != nullptr);
    REQUIRE(showOrNull != nullptr);
    REQUIRE(acceptOrNull != nullptr);
    QSignalSpy previews(&setup, &PlaySetupDialog::ShowSpawnRequested);
    setup.show();
    REQUIRE(choicesOrNull->currentIndex() == -1);
    choicesOrNull->setCurrentIndex(choicesOrNull->findText("Doorway"_L1));
    REQUIRE(choicesOrNull->currentData().toString() == "doorway"_L1);
    QTest::mouseClick(showOrNull, Qt::LeftButton);
    REQUIRE(previews.size() == 1);
    CHECK(previews.front().at(1).toString() == "doorway"_L1);
    CHECK(setup.isVisible() == true);
    CHECK(QFileInfo::exists(GetStartPath(project.path())) == false);
    CHECK(readWorld() == original);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (captures.isEmpty() == false)
    {
        REQUIRE(setup.grab().save(captures + "-first-play-doorway.png"_L1) == true);
    }
    choicesOrNull->setCurrentIndex(choicesOrNull->findText("Entrance"_L1));
    REQUIRE(choicesOrNull->currentData().toString() == "entrance"_L1);
    CHECK(QFileInfo::exists(GetStartPath(project.path())) == false);
    QTest::mouseClick(acceptOrNull, Qt::LeftButton);
    REQUIRE(setup.GetOutcome() == PlaySetupOutcome::Saved);
    PlayStartSettings saved;
    QString error;
    REQUIRE(ReadPlayStartSettings(project.path(), saved, error) == PlayStartReadStatus::Ok);
    CHECK(saved == MakeSettings(WORLD, "entrance"_L1));
    CHECK(readWorld() == original);
}

TEST_CASE("Set Up Play explains each World it cannot start and offers Place Player Spawn", "[editor][play][play-start]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    static_cast<void>(WriteWorld(dir.path(), ROOM_WORLD, 0));
    PlaySetupDialog dialog(MakeContext(dir.path(), ROOM_WORLD, {}, true), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    QPushButton* place = dialog.findChild<QPushButton*>(QStringLiteral("playSetupPlaceSpawn"));
    REQUIRE(place != nullptr);
    CHECK(dialog.CanAccept() == false);
    CHECK(dialog.GetProblemText().contains(QStringLiteral("room has no First Person Player")) == true);
    CHECK(place->isHidden() == false);

    dialog.SetWorld(QStringLiteral("../outside.world.json"));
    CHECK(dialog.CanAccept() == false);
    CHECK(dialog.GetProblemText().contains(QStringLiteral("inside this project")) == true);
    CHECK(place->isHidden() == true);
    dialog.SetWorld(QStringLiteral("missing.world.json"));
    CHECK(dialog.GetProblemText().contains(QStringLiteral("Cannot read the saved missing")) == true);
    dialog.SetWorld({});
    CHECK(dialog.GetProblemText().contains(QStringLiteral("Choose World...")) == true);

    dialog.SetWorld(ROOM_WORLD);
    place->click();
    CHECK(dialog.GetOutcome() == PlaySetupOutcome::PlaceSpawn);
    CHECK(QFileInfo::exists(GetStartPath(dir.path())) == false);

    // An unsaved open World is not a blocker; the dialog says Play will offer to save it.
    static_cast<void>(WriteWorld(dir.path(), ROOM_WORLD, 1));
    PlaySetupDialog dirty(MakeContext(dir.path(), ROOM_WORLD, {}, true), {}, PlaySetupDialog::Purpose::SetUpAndPlay);
    CHECK(dirty.CanAccept() == true);
    CHECK(dirty.GetProblemText().contains(QStringLiteral("unsaved changes")) == true);
    dirty.SetNotice(QStringLiteral("The saved start was damaged."));
    CHECK(dirty.findChild<QLabel*>(QStringLiteral("playSetupNotice"))->isHidden() == false);
}

TEST_CASE("World Play checks the saved spawn and places a new one as an undoable edit", "[editor][world][play]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    // The workspace opens Worlds by canonical path; macOS temporary folders sit behind the /var link.
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    const QStringList keys = WriteWorld(root, ROOM_WORLD, 1);
    WorldWorkspace view;
    view.SetProject(root, 1);
    REQUIRE(view.Open(QDir(root).filePath(ROOM_WORLD)) == true);
    QString world;
    QString error;
    CHECK(view.CheckBuiltInPlaySpawn(keys.front(), world, error) == true);
    CHECK(world == ROOM_WORLD);
    world.clear();
    CHECK(view.CheckBuiltInPlaySpawn(QStringLiteral("gone"), world, error) == false);
    CHECK(world.isEmpty() == true);
    CHECK(error.contains(QStringLiteral("Play Settings...")) == true);

    REQUIRE(view.PlacePlayerSpawn() == true);
    const QString placed = view.GetSelectedEntity();
    CHECK(placed != keys.front());
    CHECK(HasWorldFirstPersonPlayer(view.Document(), placed) == true);
    CHECK(view.Dirty() == true);
    CHECK(view.HasUnsavedAppliedEdits() == true);
    CHECK(view.NeedsSavePath() == false);
    // Applied unsaved edits are allowed in Play snapshots.
    CHECK(view.CheckBuiltInPlaySpawn(placed, world, error) == true);
    CHECK(world == ROOM_WORLD);
    view.Undo();
    CHECK(HasWorldFirstPersonPlayer(view.Document(), placed) == false);
    // A never-saved World still requires choosing a save path before Play.
    REQUIRE(view.Create(QDir(root).filePath(QStringLiteral("unsaved.world.json"))) == true);
    CHECK(view.NeedsSavePath() == true);
    REQUIRE(view.PlacePlayerSpawn() == true);
    CHECK(view.CheckBuiltInPlaySpawn(view.GetSelectedEntity(), world, error) == false);
    CHECK(error.contains(QStringLiteral("Save")) == true);
    view.StopPreview();
}

TEST_CASE("The Play notice names each stage, offers Cancel, then says how to control and stop the game",
          "[editor][play][play-progress]")
{
    const QString world = QStringLiteral("Sponza");
    const QString spawn = QStringLiteral("Courtyard");
    CHECK(DescribePlayProgress(PlayProgressStage::Hidden, world, spawn, false).isEmpty() == true);
    for (const PlayProgressStage stage : {PlayProgressStage::SavingWorld,
                                          PlayProgressStage::WaitingForViewport,
                                          PlayProgressStage::CheckingSpawn,
                                          PlayProgressStage::PreparingWorld,
                                          PlayProgressStage::StartingPlayer,
                                          PlayProgressStage::WaitingForFirstFrame})
    {
        INFO(static_cast<int>(stage));
        const QString text = DescribePlayProgress(stage, world, spawn, false);
        CHECK(text.startsWith(QStringLiteral("Play: ")) == true);
        CHECK(IsPlayWaitStage(stage) ==
              (stage == PlayProgressStage::SavingWorld || stage == PlayProgressStage::WaitingForViewport ||
               stage == PlayProgressStage::CheckingSpawn));
    }
    CHECK(IsPlayWaitStage(PlayProgressStage::Controllable) == false);
    // Each stage names what it works on.
    for (const PlayProgressStage stage :
         {PlayProgressStage::SavingWorld, PlayProgressStage::WaitingForViewport, PlayProgressStage::PreparingWorld})
    {
        CHECK(DescribePlayProgress(stage, world, spawn, false).contains(world) == true);
    }
    const QString checking = DescribePlayProgress(PlayProgressStage::CheckingSpawn, world, spawn, false);
    CHECK((checking.contains(world) == true && checking.contains(spawn) == true));
    CHECK(DescribePlayProgress(PlayProgressStage::StartingPlayer, world, spawn, false)
              .contains(QStringLiteral("player")) == true);
    CHECK(DescribePlayProgress(PlayProgressStage::WaitingForFirstFrame, world, spawn, true)
              .contains(QStringLiteral("viewport")) == true);
    CHECK(DescribePlayProgress(PlayProgressStage::WaitingForFirstFrame, world, spawn, false)
              .contains(QStringLiteral("window")) == true);
    // The handoff names the movement keys, how to get the pointer back and how to stop, for each place the game
    // plays.
    const QString inViewport = DescribePlayProgress(PlayProgressStage::Controllable, world, spawn, true);
    const QString inWindow = DescribePlayProgress(PlayProgressStage::Controllable, world, spawn, false);
    for (const QString& text : {inViewport, inWindow})
    {
        CHECK(text.contains(world) == true);
        CHECK(text.contains(QStringLiteral("WASD")) == true);
        CHECK(text.contains(QStringLiteral("Space")) == true);
        CHECK(text.contains(QStringLiteral("Shift+F6")) == true);
        CHECK(text.contains(QStringLiteral("Stop")) == true);
    }
    CHECK(inViewport.contains(QStringLiteral("Shift+F1")) == true);
    CHECK((inWindow.contains(QStringLiteral("Enter")) == true && inWindow.contains(QStringLiteral("Escape")) == true));

    QWidget host;
    PlayProgressNotice notice(&host);
    QLabel* text = notice.findChild<QLabel*>(QStringLiteral("playProgressText"));
    QPushButton* button = notice.findChild<QPushButton*>(QStringLiteral("playProgressStop"));
    QProgressBar* busy = notice.findChild<QProgressBar*>(QStringLiteral("playProgressBusy"));
    REQUIRE(text != nullptr);
    REQUIRE(button != nullptr);
    REQUIRE(busy != nullptr);
    CHECK(notice.isHidden() == true);
    QSignalSpy stops(&notice, &PlayProgressNotice::StopRequested);
    notice.ShowStage(PlayProgressStage::PreparingWorld, world, spawn, false);
    CHECK(notice.isHidden() == false);
    CHECK(text->text() == DescribePlayProgress(PlayProgressStage::PreparingWorld, world, spawn, false));
    CHECK(button->text() == QStringLiteral("Cancel"));
    CHECK(busy->isHidden() == false);
    button->click();
    CHECK(stops.size() == 1);
    notice.ShowStage(PlayProgressStage::Controllable, world, spawn, false);
    CHECK(button->text() == QStringLiteral("Stop"));
    CHECK(busy->isHidden() == true);
    CHECK(notice.GetStage() == PlayProgressStage::Controllable);
    notice.ShowStage(PlayProgressStage::Hidden, world, spawn, false);
    CHECK(notice.isHidden() == true);
    CHECK(notice.GetStage() == PlayProgressStage::Hidden);
    // A restored layout cannot show a notice that has nothing to say.
    notice.show();
    notice.RestoreVisibility();
    CHECK(notice.isHidden() == true);
}

TEST_CASE("Play without a custom game sets up the saved start, and Play opens its World", "[editor][play][play-start]")
{
#if !defined(Q_OS_MACOS)
    SKIP("The built-in first-person player runs on macOS.");
#else
    // The bound only decides when a hung project open fails.
    constexpr int PROJECT_WAIT_MILLISECONDS = 30'000;
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    const QString descriptor = dir.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor,
              "{\n  \"version\": 1,\n  \"name\": \"demo\",\n  \"provider\": \"cmake\",\n  \"source_dir\": \".\",\n"
              "  \"preset\": \"linux-clang-debug\",\n  \"target\": \"app\",\n"
              "  \"run\": {\n    \"cwd\": \".\",\n    \"args\": []\n  }\n}\n");
    const QStringList keys = WriteWorld(dir.path(), ROOM_WORLD, 1);
    // No Python or adapter: a launch that got as far as the PlayWorld job fails without starting a game.
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral("/nonexistent/python");
    tooling.AdapterPath = QStringLiteral("/nonexistent/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral("/nonexistent");
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(descriptor);
    QAction* play = window.findChild<QAction*>(QStringLiteral("play.start"));
    QAction* settings = window.findChild<QAction*>(QStringLiteral("play.settings"));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(play != nullptr);
    REQUIRE(settings != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(QTest::qWaitFor([&] { return play->isEnabled(); }, PROJECT_WAIT_MILLISECONDS) == true);
    CHECK(play->iconText() == QStringLiteral("Play"));
    CHECK(settings->isEnabled() == true);

    // A damaged start opens Set Up Play with the reason instead of launching.
    WriteFile(GetStartPath(dir.path()), "not json");
    bool isSeen = false;
    QString notice;
    OnNextModal(isSeen, [&notice](PlaySetupDialog& inoutDialog) {
        notice = inoutDialog.findChild<QLabel*>(QStringLiteral("playSetupNotice"))->text();
    });
    play->trigger();
    CHECK(isSeen == true);
    CHECK(notice.contains(QString::fromLatin1(PLAY_START_FILE_NAME)) == true);

    // Play Settings saves the choice without starting the game.
    isSeen = false;
    OnNextModal(isSeen, [](PlaySetupDialog& inoutDialog) {
        inoutDialog.SetWorld(ROOM_WORLD);
        inoutDialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"))->click();
    });
    settings->trigger();
    CHECK(isSeen == true);
    PlayStartSettings saved;
    QString error;
    REQUIRE(ReadPlayStartSettings(dir.path(), saved, error) == PlayStartReadStatus::Ok);
    CHECK(saved == MakeSettings(ROOM_WORLD, keys.front()));

    // Play now opens the Starting World itself, with no dialog, and starts from the saved spawn.
    isSeen = false;
    OnNextModal(isSeen, [](PlaySetupDialog& /*inoutDialog*/) {});
    play->trigger();
    QCoreApplication::processEvents();
    CHECK(isSeen == false);
    CHECK(QFileInfo(world->Path()).canonicalFilePath() ==
          QFileInfo(QDir(dir.path()).filePath(ROOM_WORLD)).canonicalFilePath());

    // Play starts from applied unsaved edits without prompting to save, leaving the saved file untouched and dirty.
    constexpr foundation::math::Vector3d MOVED_EYE_WORLD{1.5, 1.6, -2.0};
    REQUIRE(world->MovePlayerSpawn(keys.front(), MOVED_EYE_WORLD) == true);
    REQUIRE(world->Dirty() == true);
    bool isSaveOffered = false;
    QTimer::singleShot(0, qApp, [&isSaveOffered]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        isSaveOffered = boxOrNull != nullptr && boxOrNull->objectName() == QStringLiteral("playSaveWorld");
        if (boxOrNull != nullptr)
        {
            boxOrNull->reject();
        }
    });
    play->trigger();
    QCoreApplication::processEvents();
    CHECK(isSaveOffered == false);
    CHECK(world->HasUnsavedAppliedEdits() == true);
    CHECK(world->Dirty() == true);
    WorldDocument savedWorld;
    REQUIRE(LoadSavedProjectWorld(dir.path(), ROOM_WORLD, savedWorld, error) == true);
    const QJsonObject transform = savedWorld.Entity(keys.front())
                                      .value(QStringLiteral("components"))
                                      .toObject()
                                      .value(QStringLiteral("transform"))
                                      .toObject();
    CHECK(transform.value(QStringLiteral("x")).toDouble() != MOVED_EYE_WORLD.X);
    world->StopPreview();
#endif
}

TEST_CASE("Play saved World asks for a spawn before saving and launches the chosen spawn", "[editor][world][play]")
{
#if !defined(Q_OS_MACOS)
    SKIP("The World workspace uses the built-in player on macOS.");
#else
    QTemporaryDir directory;
    QTemporaryDir tools;
    REQUIRE(directory.isValid() == true);
    REQUIRE(tools.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    const QString worldPath = QDir(root).filePath(ROOM_WORLD);
    WriteProjectDescriptor(descriptor);
    const PlayableRoom room = WritePlayableRoom(root, ROOM_WORLD);
    EditorController controller(WritePlayAdapter(tools.path()), nullptr, tools.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, tools.filePath(QStringLiteral("workspace.json")));
    controller.OpenProject(descriptor);
    QAction* projectPlayOrNull = window.findChild<QAction*>(QStringLiteral("play.start"));
    QPushButton* worldPlayOrNull = window.findChild<QPushButton*>(QStringLiteral("worldPlay"));
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    QAction* stopOrNull = FindStopAction(window);
    REQUIRE(projectPlayOrNull != nullptr);
    REQUIRE(worldPlayOrNull != nullptr);
    REQUIRE(worldOrNull != nullptr);
    REQUIRE(stopOrNull != nullptr);
    REQUIRE(AwaitProjectReady(controller, *projectPlayOrNull) == true);
    const PlayMode previousMode = worldOrNull->GetPlayMode();
    worldOrNull->SetPlayMode(PlayMode::SeparateWindow);
    const QScopeGuard restoreMode([worldOrNull, previousMode]() { worldOrNull->SetPlayMode(previousMode); });
    REQUIRE(worldOrNull->Open(worldPath) == true);

    REQUIRE(worldOrNull->MovePlayerSpawn(room.FirstSpawn, MOVED_FIRST_EYE_WORLD) == true);
    REQUIRE(worldOrNull->SelectEntity(room.Floor) == true);
    bool hasChoice = false;
    const auto clickPlay = [&](bool shouldChooseSpawn) {
        hasChoice = false;
        QTimer::singleShot(0, &window, [&hasChoice, &room, shouldChooseSpawn]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (dialogOrNull == nullptr)
            {
                return;
            }
            QComboBox* choicesOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("worldPlaySpawn"));
            QPushButton* playOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("worldPlayConfirmSpawn"));
            hasChoice = choicesOrNull != nullptr && playOrNull != nullptr;
            if (hasChoice == true)
            {
                CHECK(dialogOrNull->objectName() == QStringLiteral("worldPlayChooseSpawn"));
                CHECK(choicesOrNull->count() == 2);
                CHECK(choicesOrNull->currentIndex() == -1);
                CHECK(playOrNull->isEnabled() == false);
                if (shouldChooseSpawn == true)
                {
                    choicesOrNull->setCurrentIndex(choicesOrNull->findData(room.SecondSpawn));
                    CHECK(playOrNull->isEnabled() == true);
                    playOrNull->click();
                }
            }
            if (dialogOrNull->isVisible() == true)
            {
                dialogOrNull->reject();
            }
        });
        worldPlayOrNull->click();
        CHECK(hasChoice == true);
    };

    clickPlay(false);
    CHECK(worldOrNull->Dirty() == true);
    CHECK(worldOrNull->GetSelectedEntity() == room.Floor);
    CHECK(ReadLaunches(tools.path()).isEmpty() == true);
    worldOrNull->Undo();
    REQUIRE(worldOrNull->Dirty() == false);
    REQUIRE(worldOrNull->SelectEntity(room.Floor) == true);

    clickPlay(true);
    REQUIRE(QTest::qWaitFor([&controller] { return controller.State().OperationPhase == Phase::Running; },
                            SESSION_WAIT_MILLISECONDS) == true);
    const QList<RecordedLaunch> launches = ReadLaunches(tools.path());
    REQUIRE(launches.size() == 1);
    CHECK(launches.front().Spawn == room.SecondSpawn);
    CHECK(QFileInfo::exists(GetStartPath(root)) == false);
    stopOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&controller] { return controller.State().OperationPhase == Phase::Idle; },
                            SESSION_WAIT_MILLISECONDS) == true);
#endif
}

TEST_CASE("Built-in Play keeps the editor view, starts each saved spawn, reports a failed player and survives a reopen",
          "[editor][play][play-session]")
{
#if !defined(Q_OS_MACOS)
    SKIP("The built-in first-person player runs on macOS.");
#else
    QTemporaryDir dir;
    QTemporaryDir tools;
    REQUIRE(dir.isValid() == true);
    REQUIRE(tools.isValid() == true);
    // The workspace opens Worlds by canonical path; macOS temporary folders sit behind the /var link.
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    const QString worldPath = QDir(root).filePath(ROOM_WORLD);
    WriteProjectDescriptor(descriptor);
    const PlayableRoom room = WritePlayableRoom(root, ROOM_WORLD);
    QString error;
    REQUIRE(WritePlayStartSettings(root, MakeSettings(ROOM_WORLD, room.FirstSpawn), error) == true);
    const ToolingPaths tooling = WritePlayAdapter(tools.path());
    const QString recent = tools.filePath(QStringLiteral("recent.json"));
    const QString layout = tools.filePath(QStringLiteral("workspace.json"));

    {
        EditorController controller(tooling, nullptr, recent);
        MainWindow window(&controller, nullptr, layout);
        controller.OpenProject(descriptor);
        QAction* play = window.findChild<QAction*>(QStringLiteral("play.start"));
        QAction* settings = window.findChild<QAction*>(QStringLiteral("play.settings"));
        QAction* stop = FindStopAction(window);
        WorldWorkspace* world = window.findChild<WorldWorkspace*>();
        QLabel* status = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
        REQUIRE(play != nullptr);
        REQUIRE(settings != nullptr);
        REQUIRE(stop != nullptr);
        REQUIRE(world != nullptr);
        REQUIRE(status != nullptr);
        REQUIRE(AwaitProjectReady(controller, *play) == true);
        // A game in its own window takes no viewport device, so the case needs no GPU display.
        const PlayMode previousMode = world->GetPlayMode();
        world->SetPlayMode(PlayMode::SeparateWindow);
        const QScopeGuard restoreMode([world, previousMode]() { world->SetPlayMode(previousMode); });
        REQUIRE(world->Open(worldPath) == true);

        // A session that never reaches the phase reports what the window said instead. An ended session also
        // waits for Play: the job stays active until its adapter process exits, just after its result arrives.
        const auto awaitPhase = [&controller, status, play](Phase phase) {
            const bool isReached = QTest::qWaitFor(
                [&controller, phase, play] {
                    return controller.State().OperationPhase == phase &&
                           (phase != Phase::Idle || play->isEnabled() == true);
                },
                SESSION_WAIT_MILLISECONDS);
            UNSCOPED_INFO("Status: " << status->text().toStdString()
                                     << "\nLast result: " << controller.State().Result.Message.toStdString());
            return isReached;
        };
        // Select something other than the spawn and move the editor camera off its default, as an author would.
        REQUIRE(world->SelectEntity(room.Floor) == true);
        RenderPreview& preview = world->GetRenderPreview();
        constexpr foundation::float32 FRAMED_HALF_METRES = 1;
        REQUIRE(preview.FrameBounds(
        {
            .Min = {-FRAMED_HALF_METRES, 0, -FRAMED_HALF_METRES},
            .Max = {FRAMED_HALF_METRES, FRAMED_HALF_METRES, FRAMED_HALF_METRES},
        }) == true);
        const gameplay::camera::CameraPose editorPose = preview.GetVisibleCameraSample().Pose;
        // Play pauses a running World viewport for a game in its own window; Stop resumes it.
        REQUIRE(QTest::qWaitFor([world] { return world->PreviewRunning(); }, SESSION_WAIT_MILLISECONDS) == true);
        const QByteArray savedBytes = [&worldPath]() {
            QFile file(worldPath);
            REQUIRE(file.open(QIODevice::ReadOnly) == true);
            return file.readAll();
        }();
        // After a session ends, the World viewport shows the editor's view again and Play is available.
        const auto checkEditorViewRestored = [&](const char* step) {
            INFO(step);
            CHECK(QTest::qWaitFor([world] { return world->PreviewRunning(); }, SESSION_WAIT_MILLISECONDS) == true);
            CHECK(world->GetRenderPreview().GetVisibleCameraSample().Pose == editorPose);
            CHECK(play->isEnabled() == true);
        };

        // The Play notice names each stage in the window, with Cancel until the game takes input.
        PlayProgressNotice* notice = window.findChild<PlayProgressNotice*>();
        REQUIRE(notice != nullptr);
        QLabel* noticeText = notice->findChild<QLabel*>(QStringLiteral("playProgressText"));
        QPushButton* noticeButton = notice->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
        REQUIRE(noticeText != nullptr);
        REQUIRE(noticeButton != nullptr);
        CHECK(notice->isHidden() == true);
        const QString worldName = QStringLiteral("room");
        const QString spawnName = world->Document().Entity(room.FirstSpawn).value(QStringLiteral("name")).toString();
        REQUIRE(spawnName.isEmpty() == false);
        const auto checkStage = [&](PlayProgressStage stage, bool isInViewport) {
            CHECK(notice->GetStage() == stage);
            CHECK(notice->isHidden() == false);
            CHECK(noticeText->text() == DescribePlayProgress(stage, worldName, spawnName, isInViewport));
            CHECK(noticeButton->text() ==
                  (stage == PlayProgressStage::Controllable ? QStringLiteral("Stop") : QStringLiteral("Cancel")));
            // Stop in the Play menu and toolbar cancels a starting Play too.
            CHECK(stop->isEnabled() == true);
        };
        const auto awaitStage = [notice, &controller](PlayProgressStage stage, Phase phase) {
            return QTest::qWaitFor(
                [notice, &controller, stage, phase] {
                    return notice->GetStage() == stage && controller.State().OperationPhase == phase;
                },
                SESSION_WAIT_MILLISECONDS);
        };
        // A cancelled Play leaves the saved World, the selection and the editor view as they were.
        const auto checkCancelled = [&](const char* step) {
            INFO(step);
            CHECK(notice->GetStage() == PlayProgressStage::Hidden);
            CHECK(notice->isHidden() == true);
            CHECK(world->GetSelectedEntity() == room.Floor);
            checkEditorViewRestored(step);
            QFile file(worldPath);
            REQUIRE(file.open(QIODevice::ReadOnly) == true);
            CHECK(file.readAll() == savedBytes);
        };

        // Cancel while Play checks the spawn: the check's later result starts nothing. The check reads the colliders
        // the on-screen viewport shows, so an offscreen run skips straight to preparation and covers only the text.
        if (PreviewViewport::CanPresent() == true)
        {
            REQUIRE(QTest::qWaitFor(
                        [world, &room] {
                            RenderScene scene;
                            foundation::math::Vector3d eyeWorld;
                            return world->GetPlaySpawnCheck(room.FirstSpawn, scene, eyeWorld);
                        },
                        SESSION_WAIT_MILLISECONDS) == true);
            play->trigger();
            // The check runs on a worker thread; its result cannot arrive before trigger returns.
            checkStage(PlayProgressStage::CheckingSpawn, false);
            noticeButton->click();
            CHECK(controller.State().OperationPhase == Phase::Idle);
            CHECK(status->text().startsWith(QStringLiteral("Play cancelled")) == true);
            checkCancelled("after Cancel during the spawn check");
        }
        else
        {
            WARN("The spawn-check stage needs an on-screen World viewport; its Cancel is not exercised offscreen.");
        }

        // Cancel at each stage of the Play job: preparing the World, starting the player, its first frame.
        struct HeldStage
        {
            const char* Hold;
            PlayProgressStage Stage;
            Phase JobPhase;
        };
        for (const HeldStage& held : {
                 HeldStage{"configuring", PlayProgressStage::PreparingWorld, Phase::Configuring},
                 HeldStage{"launching", PlayProgressStage::StartingPlayer, Phase::Launching},
                 HeldStage{"first-frame", PlayProgressStage::WaitingForFirstFrame, Phase::Running},
             })
        {
            INFO("Cancel while the job holds at " << held.Hold);
            WriteFile(tools.filePath(QStringLiteral("hold")), QByteArray(held.Hold));
            play->trigger();
            REQUIRE(awaitStage(held.Stage, held.JobPhase) == true);
            checkStage(held.Stage, false);
            noticeButton->click();
            REQUIRE(awaitPhase(Phase::Idle) == true);
            CHECK(controller.State().Result.Kind == Outcome::Cancelled);
            checkCancelled(held.Hold);
        }
        REQUIRE(QFile::remove(tools.filePath(QStringLiteral("hold"))) == true);
        // Each cancelled job had asked for the game; the sessions below count their own launches.
        CHECK(ReadLaunches(tools.path()).size() == 3);
        REQUIRE(QFile::remove(tools.filePath(QStringLiteral("launches.jsonl"))) == true);

        // Play starts the saved spawn, not the selection. At the first frame the notice says how to control the
        // game; its Stop returns the editor camera and selection.
        play->trigger();
        REQUIRE(awaitStage(PlayProgressStage::Controllable, Phase::Running) == true);
        checkStage(PlayProgressStage::Controllable, false);
        CHECK(world->GetSelectedEntity() == room.Floor);
        noticeButton->click();
        REQUIRE(awaitPhase(Phase::Idle) == true);
        CHECK(controller.State().Result.Kind == Outcome::Cancelled);
        CHECK(notice->isHidden() == true);
        CHECK(world->GetSelectedEntity() == room.Floor);
        checkEditorViewRestored("after the first Stop");
        QList<RecordedLaunch> launches = ReadLaunches(tools.path());
        REQUIRE(launches.size() == 1);
        CHECK(launches.back().World == ROOM_WORLD);
        CHECK(launches.back().Spawn == room.FirstSpawn);
        CHECK(launches.back().SpawnEyeWorld == FIRST_EYE_WORLD);

        // An incomplete inspector edit must be applied or corrected before Play starts.
        REQUIRE(world->SelectEntity(room.FirstSpawn) == true);
        QLineEdit* positionXOrNull = world->findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
        if (positionXOrNull != nullptr)
        {
            positionXOrNull->setText(QStringLiteral("not-a-number"));
            Q_EMIT positionXOrNull->textEdited(positionXOrNull->text());
            REQUIRE(world->HasPendingInspectorEdits() == true);
            const qsizetype beforeIncomplete = ReadLaunches(tools.path()).size();
            QString pendingWorld;
            QString pendingError;
            CHECK(world->CheckBuiltInPlaySpawn(room.FirstSpawn, pendingWorld, pendingError) == false);
            CHECK(pendingError.contains(QStringLiteral("Apply or correct")) == true);
            play->trigger();
            QCoreApplication::processEvents();
            CHECK(ReadLaunches(tools.path()).size() == beforeIncomplete);
            CHECK(controller.State().OperationPhase == Phase::Idle);
            QPushButton* resetOrNull = world->findChild<QPushButton*>(QStringLiteral("worldReset"));
            if (resetOrNull != nullptr)
            {
                resetOrNull->click();
            }
            CHECK(world->HasPendingInspectorEdits() == false);
            REQUIRE(world->SelectEntity(room.Floor) == true);
        }

        // Moving the spawn and playing again launches the applied unsaved snapshot directly with no save prompt,
        // shows "Playing unsaved edits", leaves the saved file unchanged and dirty, and lets Restart reuse the
        // accepted snapshot while Play With Latest Edits prepares a replacement.
        QLabel* unsavedBadge = notice->findChild<QLabel*>(QStringLiteral("playProgressUnsaved"));
        QPushButton* restartButton = notice->findChild<QPushButton*>(QStringLiteral("playProgressRestart"));
        QPushButton* playLatestButton = notice->findChild<QPushButton*>(QStringLiteral("playProgressPlayLatest"));
        QLabel* noticeNote = notice->findChild<QLabel*>(QStringLiteral("playProgressNote"));
        REQUIRE(unsavedBadge != nullptr);
        REQUIRE(restartButton != nullptr);
        REQUIRE(playLatestButton != nullptr);
        REQUIRE(noticeNote != nullptr);
        REQUIRE(world->MovePlayerSpawn(room.FirstSpawn, MOVED_FIRST_EYE_WORLD) == true);
        REQUIRE(world->SelectEntity(room.Floor) == true);
        bool isSaveOffered = false;
        ClickOnNextMessageBox(isSaveOffered, QStringLiteral("playSaveWorld"), QStringLiteral("Save and Play"));
        play->trigger();
        CHECK(isSaveOffered == false);
        REQUIRE(awaitPhase(Phase::Running) == true);
        REQUIRE(awaitStage(PlayProgressStage::Controllable, Phase::Running) == true);
        CHECK(unsavedBadge->isHidden() == false);
        CHECK(unsavedBadge->text() == QStringLiteral("Playing unsaved edits"));
        CHECK(notice->IsShowingUnsavedEdits() == true);
        CHECK(world->Dirty() == true);
        launches = ReadLaunches(tools.path());
        REQUIRE(launches.size() == 2);
        CHECK(launches.back().Spawn == room.FirstSpawn);
        CHECK(launches.back().SpawnEyeWorld == FIRST_EYE_WORLD);
        CHECK(launches.back().DraftEyeWorld == MOVED_FIRST_EYE_WORLD);
        CHECK(launches.back().ShouldReuseSnapshot == false);
        const QString acceptedSnapshot = launches.back().SnapshotOutput;
        CHECK(acceptedSnapshot.isEmpty() == false);

        // A further applied edit does not change what Restart launches; Restart reuses the accepted snapshot.
        constexpr foundation::math::Vector3d LATEST_EYE_WORLD{2.2, 1.6, -2.5};
        REQUIRE(world->MovePlayerSpawn(room.FirstSpawn, LATEST_EYE_WORLD) == true);
        restartButton->click();
        REQUIRE(QTest::qWaitFor([&] { return ReadLaunches(tools.path()).size() == 3; }, SESSION_WAIT_MILLISECONDS) ==
                true);
        REQUIRE(awaitStage(PlayProgressStage::Controllable, Phase::Running) == true);
        launches = ReadLaunches(tools.path());
        CHECK(launches.back().ShouldReuseSnapshot == true);
        CHECK(launches.back().SnapshotOutput == acceptedSnapshot);
        CHECK(notice->IsShowingUnsavedEdits() == true);

        // If Play With Latest Edits preparation fails, the running session stays live with its accepted snapshot.
        WriteFile(QDir(tools.path()).filePath(QStringLiteral("fail-prepare")), QByteArrayLiteral("1"));
        playLatestButton->click();
        REQUIRE(QTest::qWaitFor([&] { return ReadLaunches(tools.path()).size() == 4; }, SESSION_WAIT_MILLISECONDS) ==
                true);
        launches = ReadLaunches(tools.path());
        CHECK(launches.back().IsPrepareOnly == true);
        REQUIRE(QTest::qWaitFor(
                    [noticeNote] {
                        return noticeNote->text().contains(QStringLiteral("The current session keeps running"));
                    },
                    SESSION_WAIT_MILLISECONDS) == true);
        CHECK(notice->GetStage() == PlayProgressStage::Controllable);
        CHECK(controller.State().OperationPhase == Phase::Running);
        CHECK(QFile::remove(QDir(tools.path()).filePath(QStringLiteral("fail-prepare"))) == true);

        // Once preparation succeeds, the replacement snapshot is prepared and relaunched with reuse_snapshot.
        playLatestButton->click();
        REQUIRE(QTest::qWaitFor([&] { return ReadLaunches(tools.path()).size() == 6; }, SESSION_WAIT_MILLISECONDS) ==
                true);
        REQUIRE(awaitStage(PlayProgressStage::Controllable, Phase::Running) == true);
        launches = ReadLaunches(tools.path());
        const RecordedLaunch prepared = launches[4];
        const RecordedLaunch relaunched = launches[5];
        CHECK(prepared.IsPrepareOnly == true);
        CHECK(prepared.DraftEyeWorld == LATEST_EYE_WORLD);
        CHECK(prepared.SnapshotOutput != acceptedSnapshot);
        CHECK(relaunched.ShouldReuseSnapshot == true);
        CHECK(relaunched.SnapshotOutput == prepared.SnapshotOutput);
        CHECK(world->Dirty() == true);
        stop->trigger();
        REQUIRE(awaitPhase(Phase::Idle) == true);
        CHECK(unsavedBadge->isHidden() == true);
        checkEditorViewRestored("after unsaved Play, Restart and Play With Latest Edits");
        // Restore the saved spawn and prior selection before the next Play Settings check.
        world->Undo();
        world->Undo();
        CHECK(world->Dirty() == false);
        REQUIRE(world->SelectEntity(room.Floor) == true);

        // Play Settings chooses the second spawn; the next Play starts there.
        bool isSeen = false;
        OnNextModal(isSeen, [&room](PlaySetupDialog& inoutDialog) {
            QComboBox* spawn = inoutDialog.findChild<QComboBox*>(QStringLiteral("playSetupSpawn"));
            spawn->setCurrentIndex(spawn->findData(room.SecondSpawn));
            inoutDialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"))->click();
        });
        settings->trigger();
        REQUIRE(isSeen == true);
        play->trigger();
        REQUIRE(awaitPhase(Phase::Running) == true);
        stop->trigger();
        REQUIRE(awaitPhase(Phase::Idle) == true);
        launches = ReadLaunches(tools.path());
        REQUIRE(launches.size() == 7);
        CHECK(launches.back().Spawn == room.SecondSpawn);
        CHECK(launches.back().SpawnEyeWorld == SECOND_EYE_WORLD);

        // A player that fails ends the session with its reason, leaves the World as saved and can play again.
        // Play starts again at once, while the viewport is still resuming from the last session; the viewport
        // still resumes once this session ends.
        QFile savedWorld(worldPath);
        REQUIRE(savedWorld.open(QIODevice::ReadOnly) == true);
        const QByteArray beforeFailure = savedWorld.readAll();
        savedWorld.close();
        CHECK(beforeFailure == savedBytes);
        WriteFile(tools.filePath(QStringLiteral("fail")), QByteArray::number(FAILED_PLAYER_EXIT_CODE));
        play->trigger();
        REQUIRE(QTest::qWaitFor([&] { return ReadLaunches(tools.path()).size() == 8; }, SESSION_WAIT_MILLISECONDS) ==
                true);
        REQUIRE(awaitPhase(Phase::Idle) == true);
        CHECK(controller.State().Result.Kind == Outcome::Failed);
        CHECK(controller.State().Result.Code == ResultCode::RuntimeFailed);
        CHECK(controller.State().Result.ExitCode == FAILED_PLAYER_EXIT_CODE);
        CHECK(status->toolTip().contains(QStringLiteral("The first-person player could not continue.")) == true);
        CHECK(world->Dirty() == false);
        CHECK(world->GetSelectedEntity() == room.Floor);
        checkEditorViewRestored("after the player failed");
        REQUIRE(savedWorld.open(QIODevice::ReadOnly) == true);
        CHECK(savedWorld.readAll() == beforeFailure);
        savedWorld.close();
        REQUIRE(QFile::remove(tools.filePath(QStringLiteral("fail"))) == true);

        // Play that opens the Starting World to play in its viewport waits for that viewport; Cancel ends the wait
        // and starts nothing.
        const QString otherWorld = QDir(root).filePath(QStringLiteral("assets/other.world.json"));
        static_cast<void>(WriteWorld(root, QStringLiteral("assets/other.world.json"), 0));
        REQUIRE(world->Open(otherWorld) == true);
        world->SetPlayMode(PlayMode::InViewport);
        play->trigger();
        CHECK(world->Path() == worldPath);
        CHECK(notice->GetStage() == PlayProgressStage::WaitingForViewport);
        CHECK(noticeText->text() ==
              DescribePlayProgress(PlayProgressStage::WaitingForViewport, worldName, spawnName, true));
        noticeButton->click();
        CHECK(notice->isHidden() == true);
        QTest::qWait(CANCELLED_WAIT_MILLISECONDS);
        CHECK(notice->isHidden() == true);
        CHECK(controller.State().OperationPhase == Phase::Idle);
        CHECK(ReadLaunches(tools.path()).size() == 8);
        CHECK(play->isEnabled() == true);
        world->SetPlayMode(PlayMode::SeparateWindow);

        // A Play start that asks for a renderer the player cannot draw opens Set Up Play with its World and spawn
        // kept and Use Raster for Play beside the Renderer. Choosing it saves Raster and plays; the notice says what
        // Engine Raster leaves out of the World.
        WriteFile(GetStartPath(root),
                  EncodePlayStartSettings(MakeSettings(ROOM_WORLD, room.SecondSpawn))
                      .replace(QByteArrayLiteral("\"raster\""), QByteArrayLiteral("\"pathTracer\"")));
        bool isRepairOffered = false;
        bool isSetupSeen = false;
        OnNextModal(isSetupSeen, [&isRepairOffered, &room](PlaySetupDialog& inoutDialog) {
            QPushButton* useRasterOrNull = inoutDialog.findChild<QPushButton*>(QStringLiteral("playSetupUseRaster"));
            isRepairOffered = useRasterOrNull != nullptr && useRasterOrNull->isVisibleTo(&inoutDialog) == true &&
                              inoutDialog.CanAccept() == false && inoutDialog.GetSettings().Spawn == room.SecondSpawn;
            if (useRasterOrNull != nullptr)
            {
                useRasterOrNull->click();
            }
            inoutDialog.findChild<QPushButton*>(QStringLiteral("playSetupAccept"))->click();
        });
        play->trigger();
        CHECK(isSetupSeen == true);
        CHECK(isRepairOffered == true);
        REQUIRE(awaitStage(PlayProgressStage::Controllable, Phase::Running) == true);
        CHECK(notice->GetNote().contains(QStringLiteral("Aperture on Aperture Slit")) == true);
        noticeButton->click();
        REQUIRE(awaitPhase(Phase::Idle) == true);
        CHECK(notice->GetNote().isEmpty() == true);
        launches = ReadLaunches(tools.path());
        REQUIRE(launches.size() == 9);
        CHECK(launches.back().Spawn == room.SecondSpawn);
        PlayStartSettings repaired;
        REQUIRE(ReadPlayStartSettings(root, repaired, error) == PlayStartReadStatus::Ok);
        CHECK(repaired == MakeSettings(ROOM_WORLD, room.SecondSpawn));
        world->StopPreview();
    }

    // Reopening the project keeps the Play choice: Play opens the Starting World and starts the second spawn.
    EditorController controller(tooling, nullptr, recent);
    MainWindow window(&controller, nullptr, layout);
    controller.OpenProject(descriptor);
    QAction* play = window.findChild<QAction*>(QStringLiteral("play.start"));
    QAction* stop = FindStopAction(window);
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(play != nullptr);
    REQUIRE(stop != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(AwaitProjectReady(controller, *play) == true);
    const PlayMode previousMode = world->GetPlayMode();
    world->SetPlayMode(PlayMode::SeparateWindow);
    const QScopeGuard restoreMode([world, previousMode]() { world->SetPlayMode(previousMode); });
    bool isSeen = false;
    OnNextModal(isSeen, [](PlaySetupDialog& /*inoutDialog*/) {});
    play->trigger();
    CHECK(isSeen == false);
    REQUIRE(QTest::qWaitFor([&controller] { return controller.State().OperationPhase == Phase::Running; },
                            SESSION_WAIT_MILLISECONDS) == true);
    CHECK(world->Path() == worldPath);
    stop->trigger();
    REQUIRE(QTest::qWaitFor([&controller] { return controller.State().OperationPhase == Phase::Idle; },
                            SESSION_WAIT_MILLISECONDS) == true);
    const QList<RecordedLaunch> launches = ReadLaunches(tools.path());
    REQUIRE(launches.size() == 10);
    CHECK(launches.back().Spawn == room.SecondSpawn);
    CHECK(launches.back().SpawnEyeWorld == SECOND_EYE_WORLD);
    world->StopPreview();
#endif
}
} // namespace ludus::editor::tests
