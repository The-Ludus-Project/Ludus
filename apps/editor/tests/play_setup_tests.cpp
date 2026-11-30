// Project Play start: the saved `ludus.start.json` choice, Set Up Play, and the main Play action routing.

#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/play_setup_dialog.h"
#include "internal/play_start.h"
#include "internal/playable_world.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/platform/entropy.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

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
    // Both presets share a name, so each row also names its entity key.
    CHECK(spawn->itemText(0).contains(keys[0]) == true);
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
    // Play starts saved Worlds only, so the new spawn is refused until the World is saved.
    CHECK(view.CheckBuiltInPlaySpawn(placed, world, error) == false);
    CHECK(error.contains(QStringLiteral("Save")) == true);
    view.Undo();
    CHECK(HasWorldFirstPersonPlayer(view.Document(), placed) == false);
    view.StopPreview();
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

    // Save and Play saves an edited Starting World before it starts, even when the World is busy after the edit.
    constexpr foundation::math::Vector3d MOVED_EYE_WORLD{1.5, 1.6, -2.0};
    REQUIRE(world->MovePlayerSpawn(keys.front(), MOVED_EYE_WORLD) == true);
    REQUIRE(world->Dirty() == true);
    bool isSaveOffered = false;
    QTimer::singleShot(0, qApp, [&isSaveOffered]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        isSaveOffered = boxOrNull != nullptr && boxOrNull->objectName() == QStringLiteral("playSaveWorld");
        if (boxOrNull == nullptr)
        {
            return;
        }
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            if (button->text() == QStringLiteral("Save and Play"))
            {
                button->click();
            }
        }
    });
    play->trigger();
    CHECK(isSaveOffered == true);
    QLabel* status = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(status != nullptr);
    REQUIRE(QTest::qWaitFor(
                [&] {
                    return world->Dirty() == false &&
                           status->text() != QStringLiteral("Saving the World, then starting Play...");
                },
                PROJECT_WAIT_MILLISECONDS) == true);
    WorldDocument savedWorld;
    REQUIRE(LoadSavedProjectWorld(dir.path(), ROOM_WORLD, savedWorld, error) == true);
    const QJsonObject transform = savedWorld.Entity(keys.front())
                                      .value(QStringLiteral("components"))
                                      .toObject()
                                      .value(QStringLiteral("transform"))
                                      .toObject();
    CHECK(transform.value(QStringLiteral("x")).toDouble() == MOVED_EYE_WORLD.X);
    CHECK(transform.value(QStringLiteral("z")).toDouble() == MOVED_EYE_WORLD.Z);
    world->StopPreview();
#endif
}
} // namespace ludus::editor::tests
