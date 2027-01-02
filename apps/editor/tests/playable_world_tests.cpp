#include "../../../modules/audio/tests/wav_fixture.h"
#include "hosted_route.h"
#include "internal/builtin_world.h"
#include "internal/cooked_world_lighting.h"
#include "internal/play_sky_controls.h"
#include "internal/playable_world.h"
#include "internal/qt_numeric_stream.h"
#include "internal/render_graph_preview.h"
#include "internal/render_scene.h"
#include "internal/world_ambience_dialog.h"
#include "internal/world_celestial_light.h"
#include "internal/world_document.h"
#include "internal/world_play_behavior.h"
#include "internal/world_renderable.h"
#include "internal/world_switch_inspector.h"
#include "scene_fixture.h"
#include "voxel_edit_fixture.h"
#include "world_climate_fixture.h"
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/sequence_content/camera_take.h>
#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/gameplay/weather/cloud_deck.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

#include <QComboBox>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSpinBox>
#include <QStringList>
#include <QTemporaryDir>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;
QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}
bool Decode(const QByteArray& bytes, first_person::PlayableSnapshot& outSnapshot)
{
    return first_person::DecodePlayableSnapshot(
        {reinterpret_cast<const foundation::uint8*>(bytes.constData()), static_cast<foundation::usize>(bytes.size())},
        outSnapshot);
}
first_person::PlayableSnapshotDiagnostic DecodeDiagnostic(const QByteArray& bytes,
                                                          first_person::PlayableSnapshot& outSnapshot)
{
    first_person::PlayableSnapshotDiagnostic diagnostic;
    first_person::DecodePlayableSnapshot(
        {reinterpret_cast<const foundation::uint8*>(bytes.constData()), static_cast<foundation::usize>(bytes.size())},
        outSnapshot,
        diagnostic);
    return diagnostic;
}
} // namespace
TEST_CASE("Play collides with the cells of a saved voxel grid and not with its drawn mesh", "[editor][play][voxel]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString asset = project.filePath("grid.luvox"_L1);
    voxel_fixture::WriteSeamLuvox(asset);
    QString key;
    const QString path = voxel_fixture::WriteVoxelWorld(project, QStringLiteral("grid.luvox"), key);
    QString error;
    WorldDocument world;
    REQUIRE(world.LoadSchema(voxel_fixture::ReadSchema(), error) == true);
    REQUIRE(world.Load(ReadBytes(path), error) == true);
    REQUIRE(CanAttachWorldStaticCollider(world.Entity(key)) == true);
    REQUIRE(world.Attach(key, error, GetStaticColliderComponentId()) == true);
    QString spawn;
    REQUIRE(CreateWorldObject(world,
                              platform::GetSystemEntropySource(),
                              QStringLiteral("First Person Player"),
                              spawn,
                              error) == true);
    voxel_fixture::WriteBytes(path, world.Encode());
    const QString output = project.filePath("grid.luplay"_L1);
    const bool isPrepared = PreparePlayableWorld(project.path(),
                                                 QFileInfo(path).fileName(),
                                                 world,
                                                 QStringLiteral("raster"),
                                                 output,
                                                 nullptr,
                                                 error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(ReadBytes(output), snapshot) == true);
    // A second collider from the drawn mesh would keep blocking after an edit removes the cells.
    CHECK(snapshot.ColliderObjects.IsEmpty() == true);
    REQUIRE(snapshot.VoxelGrids.GetSize() == 1);
    // Every solid cell arrives, on both sides of the chunk seams at 16.
    const content::voxel::VoxelGrid& grid = snapshot.VoxelGrids[0].Grid;
    CHECK(content::voxel::GetVoxelCell(grid, 12, 12, 4) == 1);
    CHECK(content::voxel::GetVoxelCell(grid, 15, 16, 5) == 1);
    CHECK(content::voxel::GetVoxelCell(grid, 16, 15, 5) == 1);
    CHECK(content::voxel::GetVoxelCell(grid, 19, 19, 9) == 1);
    CHECK(content::voxel::GetVoxelCell(grid, 20, 19, 9) == 0);
}

TEST_CASE("Hosted Play confirms only a visible frame in its own control directory", "[world][ambience]")
{
    PlaySkyControls controls(nullptr);
    const QString first = controls.Begin(false);
    REQUIRE(first.isEmpty() == false);
    const QString receipt = QDir(first).filePath(QString::fromLatin1(first_person::sky_control::VISIBLE_FILE));
    controls.SetControllable(false);
    CHECK(QFile::exists(receipt) == false);
    controls.SetControllable(true);
    CHECK(QFile::exists(receipt) == true);
    controls.End();
    CHECK(QFile::exists(receipt) == false);
    const QString second = controls.Begin(false);
    REQUIRE(second.isEmpty() == false);
    CHECK(QFile::exists(QDir(second).filePath(QString::fromLatin1(first_person::sky_control::VISIBLE_FILE))) == false);
}

namespace
{
void PrepareAmbienceRoom(const QTemporaryDir& temporary, bool isSessionScoped, int fadeMilliseconds = 120)
{
    REQUIRE(temporary.isValid() == true);
    const QString root = temporary.path();
    const QString relative = QStringLiteral("room.world.json");
    const QString output = temporary.filePath("room.luplay"_L1);
    const auto save = [&](const QString& path, const QByteArray& bytes) {
        QFile file(temporary.filePath(path));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    save(relative,
         ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json")));
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(root, relative, world, error) == true);
    QJsonObject draft = world.Draft();
    QJsonObject binding{{"cue"_L1, "music/room"_L1}, {"gain"_L1, 0.5}, {"fadeMilliseconds"_L1, fadeMilliseconds}};
    if (isSessionScoped == true)
    {
        QJsonObject initial = binding;
        initial.insert("fadeMilliseconds"_L1, 0);
        WorldAmbienceDialog dialog(initial, {}, nullptr);
        QComboBox* scopeOrNull = dialog.findChild<QComboBox*>("worldAmbienceScope"_L1);
        QSpinBox* fadeOrNull = dialog.findChild<QSpinBox*>("worldAmbienceFade"_L1);
        REQUIRE(scopeOrNull != nullptr);
        REQUIRE(fadeOrNull != nullptr);
        REQUIRE(scopeOrNull->currentIndex() == 0);
        scopeOrNull->setCurrentIndex(1);
        fadeOrNull->setValue(fadeMilliseconds);
        binding.insert("scope"_L1, "session"_L1);
        draft = dialog.ApplyTo(draft);
        REQUIRE(draft.value("ambience"_L1) == binding);
    }
    else
    {
        draft.insert("ambience"_L1, binding);
    }
    REQUIRE(world.Restore(draft, error, "Edit Ambience") == true);
    REQUIRE(world.Undo() == true);
    CHECK(world.Draft().contains("ambience"_L1) == false);
    REQUIRE(world.Redo() == true);
    save(relative, world.Encode());
    WorldDocument reopened;
    REQUIRE(LoadSavedProjectWorld(root, relative, reopened, error) == true);
    CHECK(reopened.Draft().value("ambience"_L1) == binding);
    WorldAmbienceDialog dialog(reopened.Draft().value("ambience"_L1).toObject(), {}, nullptr);
    REQUIRE(dialog.ApplyTo(reopened.Draft()) == reopened.Draft());
    if (isSessionScoped == true)
    {
        QComboBox* scopeOrNull = dialog.findChild<QComboBox*>("worldAmbienceScope"_L1);
        REQUIRE(scopeOrNull != nullptr);
        scopeOrNull->setCurrentIndex(0);
        QJsonObject local = binding;
        local.remove("scope"_L1);
        CHECK(dialog.ApplyTo(reopened.Draft()).value("ambience"_L1) == local);
    }
    QJsonObject invalid = binding;
    invalid.insert("scope"_L1, "unknown"_L1);
    draft.insert("ambience"_L1, invalid);
    CHECK(reopened.Restore(draft, error, "Edit Ambience") == false);
    CHECK(error.contains("scope"_L1) == true);
    binding.insert("gain"_L1, 2);
    draft.insert("ambience"_L1, binding);
    CHECK(reopened.Restore(draft, error, "Edit Ambience") == false);
    CHECK(reopened.Encode() == world.Encode());

    const auto prepare = [&]() { return PrepareSavedPlayableWorld(root, relative, "raster"_L1, output, error); };
    CHECK(prepare() == false);
    CHECK(error.contains("music/room"_L1) == true);
    REQUIRE(QDir(root).mkdir("content"_L1) == true);
    save("content/catalog.json"_L1, R"({"version":1,"resources":[
        {"id":"music/room","kind":"music","path":"bed.json"},
        {"id":"source/bed","kind":"audio-source","path":"bed.wav"}]})");
    save("content/bed.json"_L1, R"({"version":1,"id":"music/room","bus":"music","source":"source/bed",
        "priority":6,"gain":0.5,"loop":{"enabled":true,"begin_frame":0,"end_frame":1024}})");
    const foundation::Array<foundation::uint8> wav = audio::test::MakeSineWav(48000, 2, 1024, 375, 0.25);
    const QByteArray encoded(reinterpret_cast<const char*>(wav.GetData()), static_cast<qsizetype>(wav.GetSize()));
    save("content/bed.wav"_L1, encoded);
    const bool isPrepared = prepare();
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray accepted = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(accepted, snapshot) == true);
    CHECK(snapshot.Ambience.Cue == "music/room");
    CHECK(snapshot.Ambience.Gain == 0.5F);
    CHECK(snapshot.Ambience.FadeMilliseconds == static_cast<foundation::uint32>(fadeMilliseconds));
    CHECK(snapshot.Ambience.IsSessionScoped == isSessionScoped);
    if (isSessionScoped == true)
    {
        QByteArray invalidScope = accepted;
        invalidScope.replace("\"scope\":\"session\"", "\"scope\":\"bad\"");
        CHECK(Decode(invalidScope, snapshot) == false);
        CHECK(snapshot.Ambience.IsSessionScoped == true);
    }
    REQUIRE(prepare() == true);
    CHECK(ReadBytes(output) == accepted);
    REQUIRE(QFile::remove(temporary.filePath("content/bed.wav"_L1)) == true);
    CHECK(prepare() == false);
    CHECK(error.contains("source/bed"_L1) == true);
    CHECK(ReadBytes(output) == accepted);
    const QString staged =
        temporary.filePath(QStringLiteral("ambience-%1/loop.wav")
                               .arg(QString::fromLatin1(snapshot.Ambience.Revision.data(),
                                                        static_cast<qsizetype>(snapshot.Ambience.Revision.size()))));
    CHECK(ReadBytes(staged) == encoded);
    QByteArray corrupt = accepted;
    corrupt.replace("\"fadeMilliseconds\":" + QByteArray::number(fadeMilliseconds), "\"fadeMilliseconds\":-1");
    CHECK(Decode(corrupt, snapshot) == false);
    CHECK(snapshot.Ambience.Cue == "music/room");
}

} // namespace

TEST_CASE("Saved World preserves ambience through preparation and refuses a missing source",
          "[world][playable-world][ambience]")
{
    QTemporaryDir temporary;
    SECTION("existing World loop")
    {
        PrepareAmbienceRoom(temporary, false);
    }
    SECTION("session loop chosen in the editor")
    {
        PrepareAmbienceRoom(temporary, true);
    }
}

#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(Q_OS_MACOS)
TEST_CASE("Session ambience follows a saved doorway route through Editor Play and standalone",
          "[.session-ambience-route]")
{
    QTemporaryDir temporary;
    // At 120 Hz the first doorway can arrive in 125 ms. Leave room for a complete post-fade meter window.
    constexpr int ROUTE_FADE_MILLISECONDS = 40;
    PrepareAmbienceRoom(temporary, true, ROUTE_FADE_MILLISECONDS);
    const QString second = QStringLiteral("hall.world.json");
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        temporary.filePath(second)) == true);
    QString error;
    const QString hall = temporary.filePath("hall.luplay"_L1);
    REQUIRE(PrepareSavedPlayableWorld(temporary.path(), second, "raster"_L1, hall, error) == true);
    QFile route(temporary.filePath("route.json"_L1));
    REQUIRE(route.open(QIODevice::WriteOnly) == true);
    // The verification walk advances twelve ticks at six metres per second before pressing E.
    const QByteArray manifest = R"({
      "version":1, "start":{"world":"room.world.json","spawn":"entrance"},
      "worlds":[{"id":"room.world.json","snapshot":"room.luplay"},{"id":"hall.world.json","snapshot":"hall.luplay"}],
      "doorways":[
        {"from":"room.world.json","to":"hall.world.json","spawn":"entrance","position":[0,1.6,-1.2],"reach":0.6},
        {"from":"hall.world.json","to":"room.world.json","spawn":"entrance","position":[0,1.6,0],"reach":0.6}
      ]})";
    REQUIRE(route.write(manifest) == manifest.size());
    route.close();
    const QString player = QStringLiteral(LUDUS_FIRST_PERSON_PLAYER);
    const QStringList arguments{QStringLiteral("--world-route"), route.fileName(), QStringLiteral("--verify-fixture")};
    for (const bool isRejected : {false, true})
    {
        if (isRejected == true)
        {
            REQUIRE(QFile::remove(hall) == true);
        }
        for (const bool isHosted : {true, false})
        {
            const QString log = temporary.filePath("play.log"_L1);
            if (isHosted == true)
            {
                PlayHostedRoute(player, arguments, log);
            }
            else
            {
                QProcess game;
                game.setProcessChannelMode(QProcess::MergedChannels);
                game.setStandardOutputFile(log);
                game.start(player, arguments);
                REQUIRE(game.waitForFinished(120000) == true);
                REQUIRE(game.exitStatus() == QProcess::NormalExit);
                REQUIRE(game.exitCode() == 0);
            }
            const QString output = QString::fromUtf8(ReadBytes(log));
            INFO(output.toStdString());
            REQUIRE(output.count("Started stereo ambience music/room."_L1) == 1);
            if (isRejected == true)
            {
                CHECK(output.count("Cannot read the cooked World"_L1) == 2);
                CHECK(output.contains("Entered World"_L1) == false);
            }
            else
            {
                CHECK(output.count("Entered World hall.world.json"_L1) == 1);
                CHECK(output.count("Entered World room.world.json"_L1) == 1);
            }
            CHECK(output.contains("Route frame 30 world room.world.json "_L1) == true);
            const QRegularExpression audio(QStringLiteral(
                R"(Route audio (\d+) cursor (\d+) start (\d+) streams 1 commands 2 starvations 0 stereo (\S+) (\S+))"));
            foundation::uint64 previous = 0;
            QString start;
            for (const int frame : {16, 19, 30})
            {
                const QRegularExpressionMatch match =
                    audio.match(output, output.indexOf(QStringLiteral("Route audio %1 ").arg(frame)));
                REQUIRE(match.captured(1).toInt() == frame);
                const foundation::uint64 cursor = match.captured(2).toULongLong();
                CHECK(cursor > previous);
                previous = cursor;
                if (start.isEmpty() == true)
                {
                    start = match.captured(3);
                }
                CHECK(match.captured(3) == start);
                CHECK(match.captured(4).toDouble() > 0.06);
                CHECK(match.captured(5).toDouble() > 0.06);
            }
        }
    }
}
#endif

TEST_CASE("World saves cliff projection and prepares the reopened pages for Play", "[world][playable-world][cliff]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString trial = qEnvironmentVariable("LUDUS_CLIFF_TRIAL");
    const bool isTrial = trial.isEmpty() == false;
    const QDir directory(isTrial == true ? trial : temporary.path());
    const QString root = directory.filePath("project"_L1);
    const QString source = directory.filePath("source"_L1);
    const QString relative = QStringLiteral("-lagazuoi.world.json");
    const QString levelPath = QStringLiteral("scenes/import.lulevel");
    const auto writeFile = [](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    if (isTrial == false)
    {
        // Reuse the tiny asymmetric normal fixture with a repeating colour map instead of emission.
        REQUIRE(QDir().mkpath(source) == true);
        const QJsonObject original =
            QJsonDocument::fromJson(
                ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT
                                         "/modules/content/scene_cook/tests/fixtures/gltf/maps/scene.gltf")))
                .object();
        QJsonObject gltf = original;
        QJsonObject material = gltf.value("materials"_L1).toArray().first().toObject();
        QJsonObject pbr = material.value("pbrMetallicRoughness"_L1).toObject();
        pbr.insert("baseColorTexture"_L1, material.take("emissiveTexture"_L1));
        material.remove("emissiveFactor"_L1);
        material.insert("pbrMetallicRoughness"_L1, pbr);
        gltf.insert("materials"_L1, QJsonArray{material});
        writeFile(QDir(source).filePath("scene.gltf"_L1), QJsonDocument(gltf).toJson());
    }
    QString error;
    const bool isPrepared = PrepareImportedLevel(root, levelPath, source, error, "scene.gltf");
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QJsonObject level = QJsonDocument::fromJson(ReadBytes(QDir(root).filePath(levelPath))).object();
    const QJsonArray objects = level.value("objects"_L1).toArray();
    REQUIRE(objects.isEmpty() == false);
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    REQUIRE(world.ImportScene(level, error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString sun;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), spawn, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    const QJsonObject daylight = world.Entity(sun);
    QJsonObject sunComponents = daylight.value("components"_L1).toObject();
    QJsonObject light = sunComponents.value("light"_L1).toObject();
    light.insert("intensity"_L1, 4);
    sunComponents.insert("light"_L1, light);
    REQUIRE(world.Edit(sun, sunComponents, daylight.value("name"_L1).toString(), error) == true);
    const QJsonObject player = world.Entity(spawn);
    QJsonObject components = player.value("components"_L1).toObject();
    QJsonObject transform = components.value("transform"_L1).toObject();
    transform.insert("x"_L1, 0);
    transform.insert("y"_L1, 2);
    transform.insert("z"_L1, 0);
    if (isTrial == true)
    {
        const QJsonObject view = QJsonDocument::fromJson(ReadBytes(directory.filePath("view.json"_L1))).object();
        transform.insert("ry"_L1, view.value("yaw"_L1));
    }
    components.insert("transform"_L1, transform);
    REQUIRE(world.Edit(spawn, components, player.value("name"_L1).toString(), error) == true);
    QString floor;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Cube"), floor, error) == true);
    REQUIRE(world.Attach(floor, error, GetStaticColliderComponentId()) == true);
    const QJsonObject base = world.Entity(floor);
    QJsonObject baseComponents = base.value("components"_L1).toObject();
    QJsonObject baseTransform = baseComponents.value("transform"_L1).toObject();
    baseTransform.insert("y"_L1, -0.5);
    baseComponents.insert("transform"_L1, baseTransform);
    REQUIRE(world.Edit(floor, baseComponents, base.value("name"_L1).toString(), error) == true);
    writeFile(directory.filePath("spawn.txt"_L1), spawn.toUtf8());
    const auto save = [&](const QString& name, first_person::PlayableSnapshot& outSnapshot) {
        const QString fileName = name + relative;
        const QString path = QDir(root).filePath(fileName);
        writeFile(path, world.Encode());
        WorldDocument reopened;
        REQUIRE(reopened.LoadSchema(schema, error) == true);
        REQUIRE(reopened.Load(ReadBytes(path), error) == true);
        for (const QJsonValue object : objects)
        {
            const QString id = object.toObject().value("id"_L1).toString();
            CHECK(reopened.ScenePlacement(reopened.Entity(id)) == world.ScenePlacement(world.Entity(id)));
        }
        const QString output = directory.filePath(name + ".luplay"_L1);
        const bool isSaved = PrepareSavedPlayableWorld(root, fileName, QStringLiteral("raster"), output, error);
        INFO(error.toStdString());
        REQUIRE(isSaved == true);
        REQUIRE(Decode(ReadBytes(output), outSnapshot) == true);
        REQUIRE(outSnapshot.Scene.Objects.GetSize() == static_cast<foundation::usize>(objects.size()) + 1);
    };
    first_person::PlayableSnapshot planar;
    save(QStringLiteral("planar"), planar);
    constexpr foundation::int32 REPEAT_METRES = 8;
    for (const QJsonValue object : objects)
    {
        const QString id = object.toObject().value("id"_L1).toString();
        const QJsonObject entity = world.Entity(id);
        QJsonObject placement = world.ScenePlacement(entity);
        const auto edit = [&](foundation::int32 repeat) {
            placement.insert("cliff_repeat_metres"_L1, repeat);
            return world.Edit(id,
                              entity.value("components"_L1).toObject(),
                              entity.value("name"_L1).toString(),
                              error,
                              &placement);
        };
        CHECK(edit(-1) == false);
        REQUIRE(edit(REPEAT_METRES) == true);
    }
    first_person::PlayableSnapshot projected;
    save(QStringLiteral("projected"), projected);
    for (foundation::usize i = 0; i < projected.Scene.Objects.GetSize(); ++i)
    {
        const resources::SceneObject& before = planar.Scene.Objects[i];
        const resources::SceneObject& after = projected.Scene.Objects[i];
        CHECK(before.SourceId == after.SourceId);
        CHECK(before.Mesh == after.Mesh);
        CHECK(before.Transform.Translation == after.Transform.Translation);
        CHECK(planar.Scene.Materials[before.Material].CliffRepeatMetres == 0);
        const bool isFloor = after.SourceId == ComputeRenderSceneSourceId(floor);
        CHECK(projected.Scene.Materials[after.Material].CliffRepeatMetres == (isFloor == true ? 0 : REPEAT_METRES));
    }
}

TEST_CASE("Native Play keeps one stable draw and collider per mesh in a mixed World",
          "[world][playable-world][shared-renderable]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = temporary.filePath("project"_L1);
    const QString source = temporary.filePath("source"_L1);
    const QString relative = QStringLiteral("room.world.json");
    const QString output = temporary.filePath("room.luplay"_L1);
    QString error;
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    const QString levelPath = QStringLiteral("scenes/import.lulevel");
    REQUIRE(PrepareImportedLevel(root, levelPath, source, error, "scene.gltf") == true);
    const QJsonObject level = QJsonDocument::fromJson(ReadBytes(QDir(root).filePath(levelPath))).object();
    const QString prop = level.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();

    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    REQUIRE(world.ImportScene(level, error) == true);
    REQUIRE(world.Attach(prop, error, GetStaticColliderComponentId()) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), spawn, error) == true);

    const QString path = QDir(root).filePath(relative);
    const auto prepare = [&](first_person::PlayableSnapshot& outSnapshot) {
        const QByteArray bytes = world.Encode();
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        const bool isPrepared = PrepareSavedPlayableWorld(root, relative, QStringLiteral("raster"), output, error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        REQUIRE(Decode(ReadBytes(output), outSnapshot) == true);
        CHECK(ReadBytes(path) == bytes);
    };
    first_person::PlayableSnapshot importedOnly;
    prepare(importedOnly);
    REQUIRE(importedOnly.Scene.Objects.GetSize() == 1);
    REQUIRE(importedOnly.ColliderObjects.GetSize() == 1);
    const resources::SceneObject& original = importedOnly.Scene.Objects[importedOnly.ColliderObjects[0]];

    QString cube;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Cube"), cube, error) == true);
    REQUIRE(world.Attach(cube, error, GetStaticColliderComponentId()) == true);
    first_person::PlayableSnapshot mixed;
    prepare(mixed);
    REQUIRE(mixed.Scene.Objects.GetSize() == 2);
    REQUIRE(mixed.ColliderObjects.GetSize() == 2);
    const resources::SceneObject& imported = mixed.Scene.Objects[mixed.ColliderObjects[0]];
    const resources::SceneObject& authored = mixed.Scene.Objects[mixed.ColliderObjects[1]];
    CHECK(imported.SourceId == original.SourceId);
    CHECK(imported.Transform.Translation == original.Transform.Translation);
    CHECK(imported.Material == original.Material);
    CHECK(authored.SourceId == ComputeRenderSceneSourceId(cube));
    CHECK(authored.Transform.Translation == foundation::math::Vector3{});

    SECTION("Duplicating a solid cube survives saved Play preparation, Undo and Redo")
    {
        // Thanks to Dan Sumaili and Sander van der Steen, Creating a Tools Pipeline for Horizon Zero Dawn,
        // GDC 2017, slides 83-95. Replay the structural edit from the authored World on each preparation.
        // https://gdcvault.com/play/1024685/Creating-a-Tools-Pipeline-for
        const QByteArray originalWorld = ReadBytes(path);
        const QByteArray originalSnapshot = ReadBytes(output);
        QStringList copies;
        REQUIRE(world.DuplicateEntities(entropy, {cube}, copies, error) == true);
        REQUIRE(copies.size() == 1);
        const foundation::uint64 copyId = ComputeRenderSceneSourceId(copies.first());
        const QSet<foundation::uint64> expected{imported.SourceId, authored.SourceId, copyId};
        constexpr foundation::usize OBJECT_COUNT = 3;
        REQUIRE(static_cast<foundation::usize>(expected.size()) == OBJECT_COUNT);

        first_person::PlayableSnapshot candidate;
        prepare(candidate);
        REQUIRE(candidate.Scene.Objects.GetSize() == OBJECT_COUNT);
        REQUIRE(candidate.ColliderObjects.GetSize() == OBJECT_COUNT);
        QSet<foundation::uint64> colliderIds;
        for (const foundation::usize index : candidate.ColliderObjects)
        {
            REQUIRE(index < candidate.Scene.Objects.GetSize());
            colliderIds.insert(candidate.Scene.Objects[index].SourceId);
        }
        CHECK(colliderIds == expected);
        const QByteArray duplicatedWorld = ReadBytes(path);
        const QByteArray duplicatedSnapshot = ReadBytes(output);

        REQUIRE(world.Undo() == true);
        prepare(candidate);
        CHECK(ReadBytes(path) == originalWorld);
        CHECK(ReadBytes(output) == originalSnapshot);

        REQUIRE(world.Redo() == true);
        prepare(candidate);
        CHECK(ReadBytes(path) == duplicatedWorld);
        CHECK(ReadBytes(output) == duplicatedSnapshot);
    }

    SECTION("A legacy scene member publishes the same draws and colliders")
    {
        REQUIRE(GetWorldSceneSlotRecord(world.Entity(prop)) == WorldSceneSlotRecord::Renderable);
        QJsonObject candidate = world.Draft();
        QJsonArray entities = candidate.value("entities"_L1).toArray();
        for (qsizetype index = 0; index < entities.size(); ++index)
        {
            if (entities[index].toObject().value("id"_L1) == QJsonValue(prop))
            {
                entities[index] = MakeLegacySceneEntity(entities[index].toObject());
            }
        }
        candidate.insert("entities"_L1, entities);
        REQUIRE(world.Restore(candidate, error, "Make Legacy Slot") == true);
        REQUIRE(GetWorldSceneSlotRecord(world.Entity(prop)) == WorldSceneSlotRecord::SceneMember);
        first_person::PlayableSnapshot legacy;
        prepare(legacy);
        REQUIRE(legacy.Scene.Objects.GetSize() == 2);
        REQUIRE(legacy.ColliderObjects.GetSize() == 2);
        const resources::SceneObject& legacyImported = legacy.Scene.Objects[legacy.ColliderObjects[0]];
        const resources::SceneObject& legacyAuthored = legacy.Scene.Objects[legacy.ColliderObjects[1]];
        CHECK(legacyImported.SourceId == original.SourceId);
        CHECK(legacyImported.Transform.Translation == original.Transform.Translation);
        CHECK(legacyImported.Material == original.Material);
        CHECK(legacyAuthored.SourceId == authored.SourceId);
    }
}

TEST_CASE("Playable World freezes an applied glTF placement and admits only a complete replacement",
          "[world][playable-world]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = temporary.filePath("project"_L1);
    const QString source = temporary.filePath("source"_L1);
    const QString relative = QStringLiteral("room.world.json");
    const QString output = temporary.filePath("room.luplay"_L1);
    QString error;
    WorldDocument world;
    const auto prepare = [&] {
        const bool isPrepared =
            PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error);
        if (isPrepared == false)
        {
            WARN(error.toStdString());
        }
        return isPrepared;
    };
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    REQUIRE(PrepareImportedLevel(root, QStringLiteral("scenes/import.lulevel"), source, error, "scene.gltf") == true);
    const QJsonObject level =
        QJsonDocument::fromJson(ReadBytes(QDir(root).filePath("scenes/import.lulevel"_L1))).object();
    const QString objectId = level.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    REQUIRE(world.ImportScene(level, error) == true);
    REQUIRE(world.Attach(objectId, error, GetStaticColliderComponentId()) == true);
    const QJsonObject entity = world.Entity(objectId);
    QJsonObject placement = world.ScenePlacement(entity);
    placement.insert("position"_L1, QJsonArray{2, 0, 1});
    REQUIRE(world.Edit(objectId,
                       entity.value("components"_L1).toObject(),
                       entity.value("name"_L1).toString(),
                       error,
                       &placement) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString sun;
    QString sky;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), spawn, error) == true);
    const QJsonObject player = world.Entity(spawn);
    QJsonObject playerComponents = player.value("components"_L1).toObject();
    QJsonObject spawnTransform = playerComponents.value("transform"_L1).toObject();
    spawnTransform.insert("y"_L1, 2);
    spawnTransform.insert("ry"_L1, 90);
    playerComponents.insert("transform"_L1, spawnTransform);
    REQUIRE(world.Edit(spawn, playerComponents, player.value("name"_L1).toString(), error) == true);
    gameplay::camera::CameraSample expectedCamera;
    foundation::float32 expectedSpeed = 0;
    REQUIRE(ReadWorldFirstPersonPlayer(world, spawn, expectedCamera, expectedSpeed, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    const QJsonObject sunEntity = world.Entity(sun);
    QJsonObject sunComponents = sunEntity.value("components"_L1).toObject();
    QJsonObject sunLight = sunComponents.value("light"_L1).toObject();
    sunLight.insert(WORLD_RASTER_SHADOWS, false);
    sunComponents.insert("light"_L1, sunLight);
    REQUIRE(world.Edit(sun, sunComponents, sunEntity.value("name"_L1).toString(), error) == true);
    QString moon;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), moon, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Atmosphere"), sky, error) == true);
    const QJsonObject skyEntity = world.Entity(sky);
    QJsonObject components = skyEntity.value("components"_L1).toObject();
    QJsonObject atmosphere = components.value("atmosphere"_L1).toObject();
    atmosphere.insert("sun"_L1, sun);
    atmosphere.insert("moon"_L1, moon);
    // The cloud layer travels with the Atmosphere into the player.
    constexpr foundation::float64 CLOUD_BASE_METRES = 2500;
    atmosphere.insert("clouds"_L1, true);
    atmosphere.insert("cloudBase"_L1, CLOUD_BASE_METRES);
    constexpr foundation::float64 AURORA_TIME_SECONDS = 19.5;
    atmosphere.insert("aurora"_L1, true);
    atmosphere.insert("auroraTime"_L1, AURORA_TIME_SECONDS);
    components.insert("atmosphere"_L1, atmosphere);
    REQUIRE(world.Edit(sky, components, skyEntity.value("name"_L1).toString(), error) == true);
    const QByteArray catalog = ReadBytes(QDir(root).filePath("assets/catalog.json"_L1));
    REQUIRE(prepare() == true);
    const QByteArray acceptedBytes = ReadBytes(output);
    first_person::PlayableSnapshot accepted;
    REQUIRE(Decode(acceptedBytes, accepted) == true);
    REQUIRE(accepted.Spawns.GetSize() == 1);
    const QByteArray spawnKey = spawn.toUtf8();
    CHECK(accepted.Spawns[0].Entity == std::string_view(spawnKey.constData()));
    CHECK(accepted.Spawns[0].Pose.Position == expectedCamera.Pose.Position);
    CHECK(accepted.Spawns[0].Pose.Orientation.Y == Catch::Approx(expectedCamera.Pose.Orientation.Y));
    CHECK(accepted.Spawns[0].Pose.Orientation.W == Catch::Approx(expectedCamera.Pose.Orientation.W));
    CHECK(accepted.Spawns[0].Speed == expectedSpeed);
    std::string_view worldDigest;
    REQUIRE(accepted.Manifest.Root().Get("worldSha256").String(worldDigest) == true);
    CHECK(worldDigest == QCryptographicHash::hash(world.Encode(), QCryptographicHash::Sha256).toHex().toStdString());
    REQUIRE(accepted.ColliderObjects.GetSize() == 1);
    const resources::SceneObject& object = accepted.Scene.Objects[accepted.ColliderObjects[0]];
    CHECK(object.Transform.Translation == foundation::math::Vector3{2, 0, 1});
    REQUIRE(accepted.Scene.Lights.GetSize() >= 1);
    const resources::SceneMaterial& material = accepted.Scene.Materials[object.Material];
    CHECK(material.SurfaceTexture < accepted.Scene.Textures.GetSize());
    CHECK(material.EmissionTexture < accepted.Scene.Textures.GetSize());
    CHECK(accepted.Atmosphere.IsEnabled == true);
    CHECK(accepted.Atmosphere.SunSourceId == ComputeEntitySourceId(sun));
    // The Moon's light travels too, so the player lights surfaces with it through the air and the cloud layer.
    CHECK(accepted.Atmosphere.MoonSourceId == ComputeEntitySourceId(moon));
    CHECK(accepted.Atmosphere.LunarIlluminance.X > 0);
    REQUIRE(accepted.RasterUnshadowedLightIds.GetSize() == 1);
    CHECK(accepted.RasterUnshadowedLightIds[0] == accepted.Atmosphere.SunSourceId);
    CHECK(accepted.Atmosphere.Clouds.IsEnabled == true);
    CHECK(static_cast<foundation::float64>(accepted.Atmosphere.Clouds.BaseHeightMetres) == CLOUD_BASE_METRES);
    CHECK(accepted.Atmosphere.Clouds.ExtinctionPerMetre ==
          graphics::renderer::CloudLayerDescription::DEFAULT_EXTINCTION_PER_METRE);
    CHECK(accepted.Atmosphere.Aurora.IsEnabled == true);
    CHECK(static_cast<foundation::float64>(accepted.Atmosphere.Aurora.TimeSeconds) == AURORA_TIME_SECONDS);
    CHECK(accepted.Atmosphere.Aurora.EmissionPerMetre ==
          graphics::renderer::AuroraLayerDescription::DEFAULT_EMISSION_PER_METRE);
    REQUIRE(prepare() == true);
    CHECK(ReadBytes(output) == acceptedBytes);
    CHECK(ReadBytes(QDir(root).filePath("assets/catalog.json"_L1)) == catalog);
    CHECK(accepted.Manifest.Root().Get("climate").Null() == true);
    CHECK(accepted.Climate.IsEmpty() == true);
    CHECK(accepted.LightFlickers.IsEmpty() == true);
    SECTION("Flicker travels with the authored light identity and respects the enabled state")
    {
        const QString flickerOutput = temporary.filePath("flicker.luplay"_L1);
        QJsonObject flicker{{"enabled"_L1, true},
                            {"minimumPercent"_L1, 20},
                            {"dipsPerMinute"_L1, 9},
                            {"fadeDownMilliseconds"_L1, 80},
                            {"holdMilliseconds"_L1, 110},
                            {"recoveryMilliseconds"_L1, 180},
                            {"irregularityPercent"_L1, 70},
                            {"seed"_L1, 4}};
        sunLight.insert("flicker"_L1, flicker);
        sunComponents.insert("light"_L1, sunLight);
        REQUIRE(world.Edit(sun, sunComponents, sunEntity.value("name"_L1).toString(), error) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), flickerOutput, nullptr, error) ==
                true);
        first_person::PlayableSnapshot played;
        REQUIRE(Decode(ReadBytes(flickerOutput), played) == true);
        REQUIRE(played.LightFlickers.GetSize() == 1);
        CHECK(played.LightFlickers[0].SourceId == ComputeEntitySourceId(sun));
        CHECK(played.LightFlickers[0].Settings.Seed == 4);
        CHECK(played.LightFlickers[0].Settings.HoldMilliseconds == 110);
        CHECK(played.LightFlickers[0].Settings.HasWeightedDips == false);
        CHECK(played.Scene.Lights[0].IntensityRgb == accepted.Scene.Lights[0].IntensityRgb);

        const QJsonObject cutout{{"weight"_L1, 5},
                                 {"minimumPercent"_L1, 0},
                                 {"fadeDownMilliseconds"_L1, 80},
                                 {"holdMilliseconds"_L1, 110},
                                 {"recoveryMilliseconds"_L1, 180}};
        QJsonObject steady = cutout;
        steady.insert("weight"_L1, 70);
        steady.insert("minimumPercent"_L1, 100);
        QJsonObject deep = cutout;
        deep.insert("weight"_L1, 25);
        deep.insert("minimumPercent"_L1, 30);
        flicker.insert("variants"_L1, QJsonArray{steady, deep, cutout});
        sunLight.insert("flicker"_L1, flicker);
        sunComponents.insert("light"_L1, sunLight);
        REQUIRE(world.Edit(sun, sunComponents, sunEntity.value("name"_L1).toString(), error) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), flickerOutput, nullptr, error) ==
                true);
        const QByteArray weightedBytes = ReadBytes(flickerOutput);
        REQUIRE(Decode(weightedBytes, played) == true);
        REQUIRE(played.LightFlickers.GetSize() == 1);
        CHECK(played.LightFlickers[0].Settings.HasWeightedDips == true);
        CHECK(played.LightFlickers[0].Settings.Variants[1].MinimumPercent == 30);
        CHECK(played.LightFlickers[0].Settings.Variants[2].Weight == 5);
        const qsizetype headerEnd = weightedBytes.indexOf('\n');
        REQUIRE(headerEnd > 0);
        QJsonObject legacyHeader = QJsonDocument::fromJson(weightedBytes.left(headerEnd)).object();
        legacyHeader.insert(
            "version"_L1,
            static_cast<foundation::int32>(content::scene_format::PLAYABLE_WORLD_LIGHT_FLICKER_VERSION));
        CHECK(Decode(QJsonDocument(legacyHeader).toJson(QJsonDocument::Compact) + weightedBytes.mid(headerEnd),
                     played) == false);

        const QJsonObject off{{"intensityPercent"_L1, 0}, {"chancePercent"_L1, 5}};
        const QJsonObject dim{{"intensityPercent"_L1, 50}, {"chancePercent"_L1, 20}};
        const QJsonObject unused{{"intensityPercent"_L1, 75}, {"chancePercent"_L1, 0}};
        const QJsonObject randomFlicker{{"enabled"_L1, true},
                                        {"seed"_L1, 4},
                                        {"intensityDistribution"_L1, QJsonArray{off, dim, unused}}};
        sunLight.insert("flicker"_L1, randomFlicker);
        sunComponents.insert("light"_L1, sunLight);
        REQUIRE(world.Edit(sun, sunComponents, sunEntity.value("name"_L1).toString(), error) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), flickerOutput, nullptr, error) ==
                true);
        const QByteArray distributionBytes = ReadBytes(flickerOutput);
        REQUIRE(Decode(distributionBytes, played) == true);
        REQUIRE(played.LightFlickers.GetSize() == 1);
        CHECK(played.LightFlickers[0].Settings.HasIntensityDistribution == true);
        CHECK(played.LightFlickers[0].Settings.IntensityOutcomes[0].ChancePercent == 5);
        CHECK(played.LightFlickers[0].Settings.IntensityOutcomes[1].IntensityPercent == 50);
        const qsizetype distributionHeaderEnd = distributionBytes.indexOf('\n');
        REQUIRE(distributionHeaderEnd > 0);
        QJsonObject olderHeader = QJsonDocument::fromJson(distributionBytes.left(distributionHeaderEnd)).object();
        olderHeader.insert(
            "version"_L1,
            static_cast<foundation::int32>(content::scene_format::PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION));
        CHECK(Decode(QJsonDocument(olderHeader).toJson(QJsonDocument::Compact) +
                         distributionBytes.mid(distributionHeaderEnd),
                     played) == false);

        sunLight.insert("enabled"_L1, false);
        sunComponents.insert("light"_L1, sunLight);
        REQUIRE(world.Edit(sun, sunComponents, sunEntity.value("name"_L1).toString(), error) == true);
        // The disabled light also stops being the Atmosphere's linked source.
        REQUIRE(world.Detach(sky, error, QStringLiteral("atmosphere")) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), flickerOutput, nullptr, error) ==
                true);
        REQUIRE(Decode(ReadBytes(flickerOutput), played) == true);
        CHECK(played.LightFlickers.IsEmpty() == true);
    }
    SECTION("the World climate reaches Play as its cooked bytes")
    {
        REQUIRE(world.SetClimate(MakeGoldenWorldClimate(), error) == true);
        foundation::Array<foundation::uint8> cooked;
        REQUIRE(TryCookWorldClimate(world.Draft().value(WORLD_CLIMATE), cooked, error) == true);
        gameplay::weather::Climate expected;
        REQUIRE(gameplay::weather::TryLoadClimate({cooked.GetData(), cooked.GetSize()}, expected) ==
                content::weather_format::WeatherFormatStatus::Success);
        REQUIRE(prepare() == true);
        const QByteArray withClimate = ReadBytes(output);
        first_person::PlayableSnapshot played;
        REQUIRE(Decode(withClimate, played) == true);
        REQUIRE(played.Climate.IsEmpty() == false);
        CHECK(played.Climate.GetFingerprint() == expected.GetFingerprint());
        // The climate drives the cloud layer in place of the Atmosphere's manual fields: the Valley region's
        // Overcast preset (16 C, 70 %, coverage 0.85, type 0.15, density 1.35) at the World origin on Play's
        // first tick, with its base at the lifting condensation level above the origin.
        const graphics::renderer::CloudLayerDescription& weatherClouds = played.Atmosphere.Clouds;
        CHECK(weatherClouds.IsEnabled == true);
        CHECK(weatherClouds.Weather.IsEnabled == true);
        constexpr foundation::float64 CHANNEL_TOLERANCE = 1e-3;
        CHECK(weatherClouds.Weather.Coverage == Catch::Approx(0.85).margin(CHANNEL_TOLERANCE));
        CHECK(weatherClouds.Weather.Type == Catch::Approx(0.15).margin(CHANNEL_TOLERANCE));
        CHECK(weatherClouds.Density == Catch::Approx(1.35).margin(CHANNEL_TOLERANCE));
        gameplay::weather::WeatherConditions overcast;
        overcast.TemperatureCelsius = 16;
        overcast.RelativeHumidity = 0.7;
        overcast.CloudType = 0.15;
        const gameplay::weather::CloudDeck deck = gameplay::weather::ResolveCloudDeck(overcast);
        constexpr foundation::float64 BASE_TOLERANCE_METRES = 1;
        CHECK(weatherClouds.BaseHeightMetres ==
              Catch::Approx(gameplay::weather::ComputeCloudBaseAboveAnchorMetres(played.Atmosphere.SurfaceAnchorWorld,
                                                                                 played.Atmosphere.SurfaceUpWorld,
                                                                                 deck))
                  .margin(BASE_TOLERANCE_METRES));
        CHECK(weatherClouds.ThicknessMetres == Catch::Approx(deck.ThicknessMetres).margin(BASE_TOLERANCE_METRES));
        // The deck's water-cloud extinction, not the manual layer's default, so thick cloud hides the Sun's disk. It
        // follows the quantized type channel, within the channel tolerance.
        CHECK(weatherClouds.ExtinctionPerMetre == Catch::Approx(deck.ExtinctionPerMetre).epsilon(CHANNEL_TOLERANCE));
        CHECK(weatherClouds.ExtinctionPerMetre !=
              Catch::Approx(graphics::renderer::CloudLayerDescription::DEFAULT_EXTINCTION_PER_METRE));
        // A tampered climate byte fails the digest and preserves the accepted generation.
        const QByteArray bytesKey = QByteArrayLiteral("\"bytes\":\"");
        const qsizetype climateAt = withClimate.indexOf(bytesKey);
        REQUIRE(climateAt > 0);
        QByteArray tampered = withClimate;
        const qsizetype digit = climateAt + bytesKey.size();
        tampered[digit] = tampered[digit] == '0' ? '1' : '0';
        CHECK(Decode(tampered, played) == false);
        CHECK(played.Climate.GetFingerprint() == expected.GetFingerprint());
        // An invalid climate never reaches Play: preparation names the record to repair.
        QJsonObject invalid = MakeGoldenWorldClimate();
        QJsonArray regions = invalid.value("regions"_L1).toArray();
        QJsonObject ridge = regions[1].toObject();
        ridge.insert("feather"_L1, -1.0);
        regions[1] = ridge;
        invalid.insert("regions"_L1, regions);
        CHECK(world.SetClimate(invalid, error) == false);
        CHECK(error.contains(u"Region “Ridge”"_s) == true);
        // Removing the climate prepares the original package again, byte for byte.
        REQUIRE(world.SetClimate(QJsonValue::Undefined, error) == true);
        REQUIRE(prepare() == true);
    }
    SECTION("failed runtime decode preserves the accepted generation")
    {
        const QByteArray oversizedManifest(static_cast<qsizetype>(content::scene_format::MAX_PLAYABLE_MANIFEST_BYTES) +
                                               1,
                                           ' ');
        REQUIRE(Decode(oversizedManifest + '\n', accepted) == false);
        REQUIRE(Decode(acceptedBytes.chopped(1), accepted) == false);
        CHECK(accepted.Spawns[0].Entity == std::string_view(spawnKey.constData()));
        QJsonObject header = QJsonDocument::fromJson(acceptedBytes.first(acceptedBytes.indexOf('\n'))).object();
        QJsonArray objects = header.value("objects"_L1).toArray();
        QJsonObject binding = objects.first().toObject();
        binding.insert("entity"_L1, QStringLiteral("missing-entity"));
        objects[0] = binding;
        header.insert("objects"_L1, objects);
        REQUIRE(Decode(QJsonDocument(header).toJson(QJsonDocument::Compact) +
                           acceptedBytes.sliced(acceptedBytes.indexOf('\n')),
                       accepted) == false);
        REQUIRE(Decode(QByteArrayLiteral("{\"version\":2}\n"), accepted) == false);
    }
    SECTION("late cancellation preserves the accepted file")
    {
        struct Polls final
        {
            foundation::usize Count = 0;
            foundation::usize CancelAt = 0;
        } polls;
        const content::scene_cook::Cancellation cancellation
        {
            .Requested =
                [](void* context) noexcept {
                    Polls& progress = *static_cast<Polls*>(context);
                    ++progress.Count;
                    return progress.Count == progress.CancelAt;
                },
            .ContextOrNull = &polls,
        };
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, &cancellation, error) ==
                true);
        polls.CancelAt = polls.Count;
        polls.Count = 0;
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, &cancellation, error) ==
                false);
        CHECK(error.contains("cancelled"_L1) == true);
    }
    SECTION("stale raw input names the repair and preserves the accepted file")
    {
        QFile file(QDir(source).filePath("scene.gltf"_L1));
        REQUIRE(file.open(QIODevice::Append) == true);
        REQUIRE(file.write(" ") == 1);
        file.close();
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
        CHECK(error.contains("scene.gltf"_L1) == true);
    }
    SECTION("deleted imported input retains the accepted file")
    {
        REQUIRE(QFile::remove(QDir(source).filePath("scene.gltf"_L1)) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
        CHECK(error.contains("scene.gltf"_L1) == true);
    }
    SECTION("missing cooked dependency retains the accepted file")
    {
        const QJsonObject records = QJsonDocument::fromJson(catalog).object().value("resources"_L1).toObject();
        const QString mesh = level.value("objects"_L1).toArray().first().toObject().value("mesh"_L1).toString();
        REQUIRE(QFile::remove(QDir(root).filePath(records.value(mesh).toObject().value("path"_L1).toString())) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
    }
    SECTION("unassigned Sun identifies the Atmosphere and preserves the accepted file")
    {
        atmosphere.insert("sun"_L1, QString{});
        components.insert("atmosphere"_L1, atmosphere);
        REQUIRE(world.Edit(sky, components, skyEntity.value("name"_L1).toString(), error) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
        CHECK(error.contains(sky) == true);
    }
    SECTION("unsupported renderer keeps the accepted file")
    {
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("reference"), output, nullptr, error) ==
                false);
    }
    SECTION("the player names an unsupported renderer and still launches the raster snapshot")
    {
        // Change only the renderer in the otherwise valid accepted manifest; everything else is byte for byte.
        const qsizetype newline = acceptedBytes.indexOf('\n');
        QJsonObject header = QJsonDocument::fromJson(acceptedBytes.first(newline)).object();
        REQUIRE(header.value("renderer"_L1).toString() == QStringLiteral("raster"));
        header.insert("renderer"_L1, QStringLiteral("reference"));
        const QByteArray reskinned =
            QJsonDocument(header).toJson(QJsonDocument::Compact) + acceptedBytes.sliced(newline);
        first_person::PlayableSnapshot rejected;
        const first_person::PlayableSnapshotDiagnostic diagnostic = DecodeDiagnostic(reskinned, rejected);
        // An unsupported renderer is a distinct, named outcome, not the generic unreadable-file rejection.
        CHECK(diagnostic.Status == first_person::PlayableSnapshotStatus::UnsupportedRenderer);
        CHECK(diagnostic.Renderer.GetView() == std::string_view("reference"));
        // The original raster snapshot still decodes, so a supported World launches unchanged.
        first_person::PlayableSnapshot launched;
        const first_person::PlayableSnapshotDiagnostic rasterDiagnostic = DecodeDiagnostic(acceptedBytes, launched);
        CHECK(rasterDiagnostic.Status == first_person::PlayableSnapshotStatus::Ok);
        CHECK(rasterDiagnostic.Renderer.IsEmpty() == true);
        REQUIRE(launched.Spawns.GetSize() == 1);
    }
    CHECK(ReadBytes(output) == acceptedBytes);
}
TEST_CASE("Saved World prepares an Editor-authored Fluid Surface from a portable project",
          "[world][playable-world][fluid-surface][shared-renderable]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = temporary.path();
    const QString source = temporary.filePath("assets/source/maps"_L1);
    const QString levelPath = QStringLiteral("scenes/import.lulevel");
    const QString relative = QStringLiteral("pool.world.json");
    const QString output = temporary.filePath("pool.luplay"_L1);
    QString error;
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    REQUIRE(PrepareImportedLevel(root, levelPath, source, error, "scene.gltf", "assets/source/maps/scene.gltf") ==
            true);
    const QJsonObject level = QJsonDocument::fromJson(ReadBytes(QDir(root).filePath(levelPath))).object();
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    REQUIRE(world.ImportScene(level, error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString pool;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), spawn, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Plane"), pool, error) == true);
    const QString component = QString::fromLatin1(content::scene_format::PLAYABLE_FLUID_SURFACE.data());
    REQUIRE(world.Attach(pool, error, component) == true);
    const QJsonObject poolEntity = world.Entity(pool);
    QJsonObject originalComponents = poolEntity.value("components"_L1).toObject();
    QJsonObject originalSettings = originalComponents.value(component).toObject();
    originalSettings.remove("proceduralWater"_L1);
    originalComponents.insert(component, originalSettings);
    REQUIRE(world.Edit(pool, originalComponents, poolEntity.value("name"_L1).toString(), error) == true);
    REQUIRE(world.Load(world.Encode(), error) == true);
    REQUIRE(CollectRasterPlayOmissions(world).isEmpty() == true);
    REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == true);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(ReadBytes(output), snapshot) == true);
    REQUIRE(snapshot.FluidSurfaces.GetSize() == 1);
    const first_person::PlayerFluidSurface& fluid = snapshot.FluidSurfaces[0];
    CHECK(snapshot.Scene.Objects[fluid.ObjectIndex].SourceId == ComputeRenderSceneSourceId(pool));
    CHECK(fluid.RestingDepth == content::scene_format::DEFAULT_PLAYABLE_FLUID_DEPTH);
    CHECK(fluid.InitialRipple == content::scene_format::DEFAULT_PLAYABLE_FLUID_RIPPLE_METRES);
    CHECK(fluid.Damping == content::scene_format::DEFAULT_PLAYABLE_FLUID_DAMPING);
    CHECK(fluid.ShouldUseProceduralWater == false);

    SECTION("Use the assigned procedural material in Edit and Play")
    {
        const QJsonObject entity = world.Entity(pool);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject settings = components.value(component).toObject();
        settings.insert("proceduralWater"_L1, true);
        components.insert(component, settings);
        REQUIRE(world.Edit(pool, components, entity.value("name"_L1).toString(), error) == true);
        REQUIRE(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == true);
        first_person::PlayableSnapshot water;
        REQUIRE(Decode(ReadBytes(output), water) == true);
        REQUIRE(water.FluidSurfaces.GetSize() == 1);
        CHECK(water.FluidSurfaces[0].ShouldUseProceduralWater == true);

        RenderScene authored;
        REQUIRE(RenderScene::Load(root, world, authored, error, false) == true);
        CHECK(authored.ProceduralWaterEntityIds.contains(pool) == true);
        QJsonObject previewLevel = level;
        previewLevel.insert("objects"_L1, QJsonArray{});
        RenderScene scene;
        REQUIRE(RenderScene::Merge(authored, {}, previewLevel, scene, error, {}) == true);
        RenderGraphExtraction extraction;
        REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
        CHECK(extraction.HasProceduralWater == true);
        REQUIRE(extraction.Items.size() == 1);
        const foundation::uint32 material = extraction.Items[0].MaterialOverrides[0];
        REQUIRE(material < extraction.ShaderInputs.Materials.GetSize());
        CHECK(extraction.ShaderInputs.Materials[material].IsRasterWater == true);
        CHECK(extraction.ShaderInputs.Materials[scene.Objects[0].Surface].IsRasterWater == false);

        SECTION("A linked Atmosphere conflicts with water optics but still admits the simulated surface")
        {
            const QByteArray accepted = ReadBytes(output);
            QString sun;
            QString sky;
            REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
            REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Atmosphere"), sky, error) == true);
            const QJsonObject skyEntity = world.Entity(sky);
            QJsonObject skyComponents = skyEntity.value("components"_L1).toObject();
            QJsonObject atmosphere = skyComponents.value("atmosphere"_L1).toObject();
            atmosphere.insert("sun"_L1, sun);
            skyComponents.insert("atmosphere"_L1, atmosphere);
            REQUIRE(world.Edit(sky, skyComponents, skyEntity.value("name"_L1).toString(), error) == true);

            const QString path = temporary.filePath(relative);
            const auto saveWorld = [&]() {
                const QByteArray bytes = world.Encode();
                QFile file(path);
                REQUIRE(file.open(QIODevice::WriteOnly) == true);
                REQUIRE(file.write(bytes) == bytes.size());
            };
            saveWorld();
            CHECK(PrepareSavedPlayableWorld(root, relative, "raster"_L1, output, error) == false);
            CHECK(error.contains(pool) == true);
            CHECK(error.contains("Atmosphere"_L1) == true);
            CHECK(error.contains("Turn off Procedural Water"_L1) == true);
            CHECK(ReadBytes(output) == accepted);
            CHECK(ReadBytes(path) == world.Encode());

            settings.insert("proceduralWater"_L1, false);
            components.insert(component, settings);
            REQUIRE(world.Edit(pool, components, entity.value("name"_L1).toString(), error) == true);
            saveWorld();
            REQUIRE(PrepareSavedPlayableWorld(root, relative, "raster"_L1, output, error) == true);
            first_person::PlayableSnapshot repaired;
            REQUIRE(Decode(ReadBytes(output), repaired) == true);
            CHECK(repaired.Atmosphere.IsEnabled == true);
            REQUIRE(repaired.FluidSurfaces.GetSize() == 1);
            CHECK(repaired.FluidSurfaces[0].ShouldUseProceduralWater == false);
        }
    }
    SECTION("Reject a stale portable import and preserve the previous snapshot")
    {
        const QByteArray prepared = ReadBytes(output);
        QFile sourceEntry(QDir(source).filePath(QStringLiteral("scene.gltf")));
        REQUIRE(sourceEntry.open(QIODevice::WriteOnly | QIODevice::Append) == true);
        REQUIRE(sourceEntry.write(" ") == 1);
        sourceEntry.close();
        CHECK(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
        CHECK(error.contains(QStringLiteral("missing or changed source")) == true);
        CHECK(ReadBytes(output) == prepared);
    }
    SECTION("Reject a solid collider on the fluid surface")
    {
        REQUIRE(world.Attach(pool, error, GetStaticColliderComponentId()) == true);
        CHECK(PreparePlayableWorld(root, relative, world, QStringLiteral("raster"), output, nullptr, error) == false);
        CHECK(error.contains(QStringLiteral("remove Static Collider")) == true);
    }
}
TEST_CASE("Flashlight saves camera mount, pickup, named action and spotlight and locates a broken field",
          "[world][playable-world][flashlight][world-switch]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString prop;
    QString lamp;
    REQUIRE(CreateWorldObject(world, entropy, "First Person Player"_L1, spawn, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Cube"_L1, prop, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Spot Light"_L1, lamp, error) == true);
    REQUIRE(world.Attach(spawn, error, "flashlight"_L1) == true);
    QJsonObject parts = world.Entity(spawn).value("components"_L1).toObject();
    QJsonObject rule = parts.value("flashlight"_L1).toObject();
    rule.insert("player"_L1, spawn);
    rule.insert("pickup"_L1, prop);
    rule.insert("light"_L1, lamp);
    rule.insert("attachment"_L1, "Right shoulder"_L1);
    rule.insert("offsetX"_L1, 0.1);
    rule.insert("offsetY"_L1, -0.1);
    rule.insert("offsetZ"_L1, -0.4);
    rule.insert("action"_L1, "Lantern (L)"_L1);
    rule.insert("startsOn"_L1, true);
    parts.insert("flashlight"_L1, rule);
    REQUIRE(world.Edit(spawn, parts, "Explorer"_L1, error) == true);
    QJsonObject lampParts = world.Entity(lamp).value("components"_L1).toObject();
    QJsonObject light = lampParts.value("light"_L1).toObject();
    light.insert("intensity"_L1, 42);
    light.insert("range"_L1, 7);
    light.insert("innerAngle"_L1, 30);
    light.insert("outerAngle"_L1, 60);
    lampParts.insert("light"_L1, light);
    REQUIRE(world.Edit(lamp, lampParts, "Beam"_L1, error) == true);
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(schema, error) == true);
    REQUIRE(reopened.Load(world.Encode(), error) == true);
    const QString output = temporary.filePath("hall.luplay"_L1);
    const auto prepare = [&] {
        return PreparePlayableWorld(temporary.path(),
                                    "hall.world.json"_L1,
                                    reopened,
                                    "raster"_L1,
                                    output,
                                    nullptr,
                                    error,
                                    nullptr,
                                    QByteArrayLiteral("behavior package"));
    };
    const bool isPrepared = prepare();
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray accepted = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(accepted, snapshot) == true);
    REQUIRE(snapshot.Behaviors.GetSize() == 1);
    const first_person::PlayerBehaviorBinding& binding = snapshot.Behaviors[0];
    CHECK(binding.Player == spawn.toStdString());
    CHECK(binding.Pickup == prop.toStdString());
    CHECK(binding.OffsetView == foundation::math::Vector3{0.3F, -0.3F, -0.4F});
    CHECK(binding.Action == "Lantern (L)");
    CHECK(binding.ShouldStartOn == true);
    REQUIRE(snapshot.Scene.Lights.GetSize() == 1);
    CHECK(snapshot.Scene.Lights[0].SourceId == binding.LightSourceId);
    CHECK(snapshot.Scene.Lights[0].IntensityRgb.X == Catch::Approx(42));
    CHECK(snapshot.Scene.Lights[0].Range == 7);
    CHECK(snapshot.Scene.Lights[0].InnerCos == Catch::Approx(0.8660254));
    CHECK(snapshot.Scene.Lights[0].OuterCos == Catch::Approx(0.5));
    QByteArray unknownAction = accepted;
    unknownAction.replace("Lantern (L)", "Unknown (X)");
    first_person::PlayableSnapshot rejected;
    CHECK(Decode(unknownAction, rejected) == false);
    rule.insert("light"_L1, "missing-spot"_L1);
    parts.insert("flashlight"_L1, rule);
    REQUIRE(reopened.Edit(spawn, parts, "Explorer"_L1, error) == true);
    QString field;
    CHECK(FindFlashlightProblem(reopened, field, error) == spawn);
    CHECK(field == "light"_L1);
    CHECK(prepare() == false);
    CHECK(error.contains("Spot Light"_L1) == true);
    CHECK(ReadBytes(output) == accepted);
}

TEST_CASE("Interact Behavior binds an optional Door and explains one that cannot open",
          "[world][playable-world][world-behavior]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString panel;
    QString door;
    QString lamp;
    REQUIRE(CreateWorldObject(world, entropy, "First Person Player"_L1, spawn, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Cube"_L1, panel, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Cube"_L1, door, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Point Light"_L1, lamp, error) == true);
    REQUIRE(world.Attach(panel, error, "interactBehavior"_L1) == true);
    const auto bind = [&](const QString& target, bool hasDoorField) {
        QJsonObject components = world.Entity(panel).value("components"_L1).toObject();
        QJsonObject behavior = components.value("interactBehavior"_L1).toObject();
        behavior.insert("asset"_L1, "0000000000000001"_L1);
        behavior.insert("revision"_L1, "1"_L1);
        behavior.insert("light"_L1, lamp);
        behavior.insert("door"_L1, target);
        if (hasDoorField == false)
        {
            behavior.remove("door"_L1);
        }
        components.insert("interactBehavior"_L1, behavior);
        const bool isAccepted = world.Edit(panel, components, QStringLiteral("Panel"), error);
        INFO(error.toStdString());
        REQUIRE(isAccepted == true);
    };
    const QString output = temporary.filePath("door.luplay"_L1);
    const QByteArray package = QByteArrayLiteral("cooked behavior");
    const auto prepare = [&] {
        return PreparePlayableWorld(temporary.path(),
                                    "test.world.json"_L1,
                                    world,
                                    "raster"_L1,
                                    output,
                                    nullptr,
                                    error,
                                    nullptr,
                                    package);
    };

    // A World saved before doors existed has no Door field and still prepares.
    bind({}, false);
    REQUIRE(prepare() == true);
    first_person::PlayableSnapshot withoutDoor;
    REQUIRE(Decode(ReadBytes(output), withoutDoor) == true);
    REQUIRE(withoutDoor.Behaviors.GetSize() == 1);
    CHECK(withoutDoor.Behaviors[0].Door.empty() == true);
    CHECK(withoutDoor.Behaviors[0].DoorObjects.IsEmpty() == true);

    // The panel blocks the player but the new cube does not yet, so it cannot be a door.
    bind(door, true);
    CHECK(prepare() == false);
    CHECK(error.contains("add a Static Collider to the Door"_L1) == true);
    REQUIRE(world.Attach(door, error, GetStaticColliderComponentId()) == true);
    REQUIRE(prepare() == true);
    const QByteArray accepted = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(accepted, snapshot) == true);
    REQUIRE(snapshot.Behaviors.GetSize() == 1);
    CHECK(snapshot.Behaviors[0].Door == door.toStdString());
    REQUIRE(snapshot.Behaviors[0].DoorObjects.GetSize() == 1);
    CHECK(snapshot.Behaviors[0].DoorObjects[0] < snapshot.Scene.Objects.GetSize());

    // Losing only the cooked script is named as such; nothing falls back to a World without the behavior.
    const qsizetype headerEnd = accepted.indexOf('\n');
    REQUIRE(headerEnd > 0);
    QJsonObject header = QJsonDocument::fromJson(accepted.first(headerEnd)).object();
    REQUIRE(header.value("behaviorPackage"_L1).isObject() == true);
    header.insert("behaviorPackage"_L1, QJsonValue::Null);
    const QByteArray missing = QJsonDocument(header).toJson(QJsonDocument::Compact) + accepted.sliced(headerEnd);
    first_person::PlayableSnapshot rejected;
    CHECK(DecodeDiagnostic(missing, rejected).Status == first_person::PlayableSnapshotStatus::MissingBehaviorPackage);

    // A failed preparation keeps the last accepted snapshot.
    bind(lamp, true);
    CHECK(prepare() == false);
    CHECK(error.contains("choose a visible entity with geometry"_L1) == true);
    CHECK(ReadBytes(output) == accepted);
}

TEST_CASE("Switch rules cook addressed light bindings and preserve an accepted snapshot on a deleted target",
          "[world][playable-world][world-switch]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString firstSwitch;
    QString secondSwitch;
    QString firstLight;
    QString secondLight;
    QString staticLight;
    REQUIRE(CreateWorldObject(world, entropy, "First Person Player"_L1, spawn, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Cube"_L1, firstSwitch, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Cube"_L1, secondSwitch, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Point Light"_L1, firstLight, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Point Light"_L1, secondLight, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, "Point Light"_L1, staticLight, error) == true);
    const auto bind = [&world, &error](const QString& owner, const QString& target) {
        QJsonObject components = world.Entity(owner).value("components"_L1).toObject();
        QJsonObject rule = components.value("onInteract"_L1).toObject();
        rule.insert("light"_L1, target);
        components.insert("onInteract"_L1, rule);
        REQUIRE(world.Edit(owner, components, QStringLiteral("Switch"), error) == true);
    };
    REQUIRE(world.Attach(firstSwitch, error, "onInteract"_L1) == true);
    REQUIRE(world.Attach(secondSwitch, error, "onInteract"_L1) == true);
    bind(firstSwitch, firstLight);
    bind(secondSwitch, secondLight);
    const QJsonObject firstLightEntity = world.Entity(firstLight);
    QJsonObject firstLightComponents = firstLightEntity.value("components"_L1).toObject();
    QJsonObject light = firstLightComponents.value("light"_L1).toObject();
    light.insert("startsOffInPlay"_L1, true);
    firstLightComponents.insert("light"_L1, light);
    REQUIRE(world.Edit(firstLight, firstLightComponents, QStringLiteral("Entrance Light"), error) == true);
    const QString output = temporary.filePath("test.luplay"_L1);
    const auto prepare = [&] {
        return PreparePlayableWorld(temporary.path(), "test.world.json"_L1, world, "raster"_L1, output, nullptr, error);
    };
    INFO(error.toStdString());
    REQUIRE(prepare() == true);
    const QByteArray accepted = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(accepted, snapshot) == true);
    REQUIRE(snapshot.Switches.GetSize() == 2);
    constexpr foundation::uint32 SWITCH_FORMAT = content::scene_format::PLAYABLE_WORLD_SWITCH_VERSION;
    const qsizetype headerEnd = accepted.indexOf('\n');
    REQUIRE(headerEnd > 0);
    QJsonObject header = QJsonDocument::fromJson(accepted.first(headerEnd)).object();
    CHECK(header.value("version"_L1).toInt() == static_cast<foundation::int32>(SWITCH_FORMAT));
    CHECK(header.contains("sceneBytes"_L1) == false);
    const QByteArray sceneBytes = accepted.sliced(headerEnd + 1);
    header.insert("sceneBytes"_L1, sceneBytes.size());
    header.insert("behaviorPackage"_L1, QJsonValue::Null);
    namespace format = content::scene_format;
    const QByteArray lightingHeader = QJsonDocument(header).toJson(QJsonDocument::Compact);
    const auto cookLightingFixture = [&](foundation::uint64 lightSourceId) {
        QByteArray lighting;
        QDataStream stream(&lighting, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        stream << format::COOKED_WORLD_LIGHTING_MAGIC << format::COOKED_WORLD_LIGHTING_VERSION
               << static_cast<foundation::uint32>(graphics::renderer::LIGHTING_PROFILE_VERSION);
        const QByteArray placeholder(static_cast<qsizetype>(format::COOKED_WORLD_LIGHTING_DIGEST_BYTES), '\0');
        REQUIRE(stream.writeRawData(placeholder.constData(), placeholder.size()) == placeholder.size());
        stream << static_cast<foundation::uint32>(snapshot.Scene.Objects.GetSize()) << foundation::uint32{1};
        WriteLittleEndianUint64(stream, lightSourceId);
        for (const resources::SceneObject& object : snapshot.Scene.Objects)
        {
            // A zero-sized chart marks a probe receiver, so the fixture needs no texture payload.
            WriteLittleEndianUint64(stream, object.SourceId);
            stream << foundation::uint32{0} << foundation::uint32{0} << foundation::float32{0} << foundation::float32{0}
                   << foundation::float32{0};
        }
        stream << foundation::uint32{0} << foundation::uint32{0};
        REQUIRE(stream.status() == QDataStream::Ok);
        SealCookedWorldLighting(lightingHeader, lighting);
        return lightingHeader + '\n' + sceneBytes + lighting;
    };
    first_person::PlayableSnapshot withLighting;
    REQUIRE(Decode(cookLightingFixture(ComputeEntitySourceId(staticLight)), withLighting) == true);
    REQUIRE(withLighting.Switches.GetSize() == 2);
    REQUIRE(withLighting.Lighting.SelectedLightIds.GetSize() == 1);
    CHECK(withLighting.Lighting.SelectedLightIds[0] == ComputeEntitySourceId(staticLight));

    first_person::PlayableSnapshot fallback;
    REQUIRE(Decode(cookLightingFixture(ComputeEntitySourceId(firstLight)), fallback) == true);
    REQUIRE(fallback.Switches.GetSize() == 2);
    CHECK(fallback.Switches[0].LightSourceId == ComputeEntitySourceId(firstLight));
    CHECK(fallback.Lighting.Charts.IsEmpty() == true);
    header.insert("sceneBytes"_L1, sceneBytes.size() - 1);
    CHECK(Decode(QJsonDocument(header).toJson(QJsonDocument::Compact) + '\n' + sceneBytes, fallback) == false);

    CHECK(snapshot.Switches[0].SwitchSourceId == ComputeEntitySourceId(firstSwitch));
    CHECK(snapshot.Switches[0].LightSourceId == ComputeEntitySourceId(firstLight));
    CHECK(snapshot.Switches[0].ShouldStartOff == true);
    CHECK(snapshot.Switches[1].SwitchSourceId == ComputeEntitySourceId(secondSwitch));
    CHECK(snapshot.Switches[1].LightSourceId == ComputeEntitySourceId(secondLight));
    CHECK(snapshot.Switches[1].ShouldStartOff == false);

    WorldSwitchInspector inspector;
    inspector.Begin(output);
    const QString input = QStringLiteral("WorldSwitchInput 1 pressed\n");
    const QString attempt = QStringLiteral("WorldSwitchAttempt 1 %1 %2 on 1 2\n")
                                .arg(ComputeEntitySourceId(firstSwitch))
                                .arg(ComputeEntitySourceId(firstLight));
    inspector.AppendOutput(input + attempt.left(attempt.size() / 2));
    inspector.AppendOutput(attempt.mid(attempt.size() / 2));
    inspector.AppendOutput(QStringLiteral("WorldSwitchInput 2 held\n"));
    CHECK(inspector.DescribeAttempt(world, firstSwitch) ==
          QStringLiteral("E press · tick 1 · Turned on · Target Entrance Light (%1)").arg(firstLight));
    CHECK(inspector.DescribeAttempt(world, secondSwitch).contains(QStringLiteral("No attempt")));
    CHECK(inspector.DescribeInput().contains(QStringLiteral("No new attempt")));
    inspector.End();
    inspector.AppendOutput(attempt);
    CHECK(inspector.DescribeAttempt(world, firstSwitch).contains(QStringLiteral("Previous Play")));
    inspector.Begin(output);
    CHECK(inspector.DescribeAttempt(world, firstSwitch).contains(QStringLiteral("No attempt")));
    CHECK(inspector.DescribeAttempt(world, secondSwitch).contains(QStringLiteral("No attempt")));

    REQUIRE(world.RemoveEntity(secondLight, error) == true);
    REQUIRE(prepare() == false);
    CHECK(error.contains(secondSwitch));
    CHECK(error.contains(secondLight));
    CHECK(ReadBytes(output) == accepted);
    QString replacement;
    REQUIRE(CreateWorldObject(world, entropy, "Point Light"_L1, replacement, error) == true);
    bind(secondSwitch, replacement);
    REQUIRE(prepare() == true);
    REQUIRE(Decode(ReadBytes(output), snapshot) == true);
    CHECK(snapshot.Switches[0].LightSourceId == ComputeEntitySourceId(firstLight));
    CHECK(snapshot.Switches[1].LightSourceId == ComputeEntitySourceId(replacement));

    QString sun;
    REQUIRE(CreateWorldObject(world, entropy, "Directional Light"_L1, sun, error) == true);
    QJsonObject sunComponents = world.Entity(sun).value("components"_L1).toObject();
    QJsonObject sunLight = sunComponents.value("light"_L1).toObject();
    sunLight.insert(WORLD_CELESTIAL_ROLE, WORLD_CELESTIAL_DYNAMIC);
    sunLight.insert(WORLD_CELESTIAL_DRIVER, WORLD_CELESTIAL_EARTH_SUN);
    sunComponents.insert("light"_L1, sunLight);
    REQUIRE(world.Edit(sun, sunComponents, QStringLiteral("Earth Sun"), error) == true);
    QJsonObject withObserver = world.Draft();
    withObserver.insert(
        WORLD_EARTH_OBSERVER,
        QJsonObject{{WORLD_DAY_NIGHT_CYCLE, true}, {WORLD_DAY_LENGTH, format::DEFAULT_PLAYABLE_DAY_SECONDS}});
    REQUIRE(world.Load(QJsonDocument(withObserver).toJson(QJsonDocument::Compact), error) == true);
    REQUIRE(prepare() == true);
    REQUIRE(Decode(ReadBytes(output), snapshot) == true);
    REQUIRE(snapshot.Earth.Lights.GetSize() == 1);
    CHECK(snapshot.Earth.Lights[0].SourceId == ComputeEntitySourceId(sun));
    CHECK(snapshot.Earth.DayLengthSeconds == format::DEFAULT_PLAYABLE_DAY_SECONDS);
    REQUIRE(snapshot.Switches.GetSize() == 2);
    CHECK(snapshot.Switches[1].LightSourceId == ComputeEntitySourceId(replacement));
}

TEST_CASE("Switch inspector explains a missed press without attributing it to a held sample or another switch",
          "[world][playable-world][world-switch]")
{
    const WorldDocument world;
    const QString entrance = QStringLiteral("entrance");
    const QString exitSwitch = QStringLiteral("exit");
    WorldSwitchInspector inspector;
    inspector.Begin(QStringLiteral("room.world.json"));
    inspector.AppendOutput(QStringLiteral("WorldSwitchInput 1 pressed\n"
                                          "WorldSwitchAttempt 1 %1 0 out-of-reach 2.8653097447296685 2\n")
                               .arg(ComputeEntitySourceId(entrance)));
    CHECK(inspector.DescribeInput() == QStringLiteral("Input tick 1 · Fresh E press"));
    inspector.AppendOutput(QStringLiteral("WorldSwitchInput 2 held\n"));
    CHECK(inspector.DescribeInput() == QStringLiteral("Input tick 2 · E held. No new attempt."));
    CHECK(
        inspector.DescribeAttempt(world, entrance) ==
        QStringLiteral("E press · tick 1 · Out of reach (2.87 m away, 2 m allowed). Move closer, then press E again."));
    CHECK(inspector.DescribeAttempt(world, exitSwitch).contains(QStringLiteral("No attempt")));

    inspector.AppendOutput(QStringLiteral("WorldSwitchAttempt 3 %1 0 out-of-reach 2.1 2.0999999046325684\n")
                               .arg(ComputeEntitySourceId(entrance)));
    inspector.AppendOutput(
        QStringLiteral("WorldSwitchAttempt 4 %1 0 blocked 1 2\n").arg(ComputeEntitySourceId(exitSwitch)));
    CHECK(inspector.DescribeAttempt(world, entrance) ==
          QStringLiteral("E press · tick 3 · Out of reach (about 2.1 m away, just beyond the 2.1 m limit). "
                         "Move closer, then press E again."));
    CHECK(inspector.DescribeAttempt(world, exitSwitch) ==
          QStringLiteral("E press · tick 4 · A Static Collider blocks the line of sight. "
                         "Move to a clear position and press E again."));
}

TEST_CASE("Interact Sequence validates moving Static Collider parent scale and preserves prior snapshot",
          "[world][playable-world][sequence]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString root = temporary.filePath("project"_L1);
    const QString source = temporary.filePath("source"_L1);
    QString error;
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    REQUIRE(PrepareImportedLevel(root, QStringLiteral("scenes/frame.lulevel"), source, error, "scene.gltf") == true);
    REQUIRE(PrepareImportedLevel(root, QStringLiteral("scenes/door.lulevel"), source, error, "scene.gltf") == true);
    const QJsonObject frameLevel =
        QJsonDocument::fromJson(ReadBytes(QDir(root).filePath("scenes/frame.lulevel"_L1))).object();
    const QJsonObject doorLevel =
        QJsonDocument::fromJson(ReadBytes(QDir(root).filePath("scenes/door.lulevel"_L1))).object();
    const QString frame = frameLevel.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();
    const QString door = doorLevel.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();
    REQUIRE(frame.isEmpty() == false);
    REQUIRE(door.isEmpty() == false);
    REQUIRE(frame != door);

    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    REQUIRE(world.ImportScene(frameLevel, error) == true);
    REQUIRE(world.ImportScene(doorLevel, error) == true);

    const foundation::identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    REQUIRE(CreateWorldObject(world, entropy, "First Person Player"_L1, spawn, error) == true);
    REQUIRE(world.Attach(frame, error, GetStaticColliderComponentId()) == true);
    REQUIRE(world.Attach(door, error, GetStaticColliderComponentId()) == true);

    const QString sequenceComponent = QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data());
    REQUIRE(world.Attach(door, error, sequenceComponent) == true);
    const QJsonObject authoredDoor = world.Entity(door);
    QJsonObject doorComponents = authoredDoor.value("components"_L1).toObject();
    QJsonObject sequenceSettings = doorComponents.value(sequenceComponent).toObject();
    sequenceSettings.insert("clip"_L1, "door.luseq.json"_L1);
    sequenceSettings.insert("reach"_L1, 3.0);
    doorComponents.insert(sequenceComponent, sequenceSettings);
    QJsonObject doorPlacement = world.ScenePlacement(authoredDoor);
    doorPlacement.insert("parent"_L1, frame);
    doorPlacement.insert("scale"_L1, QJsonArray{0.9, 2.1, 0.1});
    REQUIRE(world.Edit(door, doorComponents, authoredDoor.value("name"_L1).toString(), error, &doorPlacement) == true);

    const auto setFrameScale = [&](const QJsonArray& scale) {
        const QJsonObject authoredFrame = world.Entity(frame);
        QJsonObject framePlacement = world.ScenePlacement(authoredFrame);
        framePlacement.insert("scale"_L1, scale);
        REQUIRE(world.Edit(frame,
                           authoredFrame.value("components"_L1).toObject(),
                           authoredFrame.value("name"_L1).toString(),
                           error,
                           &framePlacement) == true);
    };

    const QString worldPath = QDir(root).filePath("sequence-door.world.json"_L1);
    const auto saveAndWriteClip = [&] {
        const QByteArray worldBytes = QJsonDocument(world.Draft()).toJson(QJsonDocument::Compact);
        QFile worldFile(worldPath);
        REQUIRE(worldFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(worldFile.write(worldBytes) == worldBytes.size());
        worldFile.close();

        content::sequence_content::SequenceDocument clip;
        const QByteArray worldIdBytes = world.Draft().value("document"_L1).toString().toLatin1();
        const QByteArray doorIdBytes = door.toLatin1();
        constexpr std::string_view ASSET = "9f18c72e-0b44-4a91-8b76-2d33110055aa";
        REQUIRE(foundation::identity::TryParseUuid(ASSET.data(),
                                                   ASSET.size(),
                                                   foundation::identity::UuidPolicy::RequireVersion4,
                                                   clip.Sequence.Value) == foundation::identity::UuidStatus::Success);
        if (world.HasUuidRecords() == true)
        {
            REQUIRE(foundation::identity::TryParseUuid(worldIdBytes.constData(),
                                                       static_cast<foundation::usize>(worldIdBytes.size()),
                                                       foundation::identity::UuidPolicy::RequireVersion4,
                                                       clip.World.Document.Value) ==
                    foundation::identity::UuidStatus::Success);
        }
        const QByteArray digest = QCryptographicHash::hash(worldBytes, QCryptographicHash::Sha256);
        for (qsizetype i = 0; i < digest.size(); ++i)
        {
            clip.World.ContentDigest[static_cast<foundation::usize>(i)] = static_cast<foundation::uint8>(digest.at(i));
        }
        clip.World.HasContentDigest = true;
        clip.TicksPerSecond = gameplay::sequencer::FLICKS_PER_SECOND;
        clip.PlaybackEndTick = gameplay::sequencer::FLICKS_PER_SECOND + 1;
        content::sequence_content::SequenceBindingRecord binding;
        binding.BindingId = 1;
        if (world.HasUuidRecords() == true)
        {
            binding.Kind = gameplay::sequencer::SequenceBindingKind::WorldObject;
            REQUIRE(foundation::identity::TryParseUuid(doorIdBytes.constData(),
                                                       static_cast<foundation::usize>(doorIdBytes.size()),
                                                       foundation::identity::UuidPolicy::RequireVersion4,
                                                       binding.Object.Value) ==
                    foundation::identity::UuidStatus::Success);
        }
        else
        {
            binding.Kind = gameplay::sequencer::SequenceBindingKind::LegacyWorldObject;
            REQUIRE(binding.LegacyKey.Set(door.toStdString()) == true);
        }
        REQUIRE(clip.Bindings.TryAdd(binding) == true);
        content::sequence_content::SequenceContentError sequenceError;
        REQUIRE(content::sequence_content::TryAddSequenceObjectRotationTrack(1, 1, {}, clip, sequenceError) ==
                content::sequence_content::SequenceContentStatus::Success);
        foundation::math::Quaternion openRotation;
        REQUIRE(foundation::math::TryFromAxisAngle({0, 1, 0},
                                                   foundation::math::DegreesToRadians(90.0F),
                                                   openRotation) == foundation::math::MathStatus::Success);
        REQUIRE(content::sequence_content::TrySetSequenceObjectRotationKey(
                    1,
                    {gameplay::sequencer::FLICKS_PER_SECOND, openRotation},
                    clip,
                    sequenceError) == content::sequence_content::SequenceContentStatus::Success);
        content::Bytes encoded;
        REQUIRE(content::sequence_content::TryWriteSequenceSource(clip, encoded, sequenceError) ==
                content::sequence_content::SequenceContentStatus::Success);
        QFile clipFile(QDir(root).filePath("door.luseq.json"_L1));
        REQUIRE(clipFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(clipFile.write(reinterpret_cast<const char*>(encoded.Data().data()),
                               static_cast<qint64>(encoded.Data().size())) ==
                static_cast<qint64>(encoded.Data().size()));
        clipFile.close();
    };

    const QString output = QDir(root).filePath("sequence-door.luplay"_L1);
    const auto prepare = [&] {
        return PreparePlayableWorld(root, "sequence-door.world.json"_L1, world, "raster"_L1, output, nullptr, error);
    };

    // A scaled door leaf with Static Collider under a uniformly scaled parent prepares cleanly.
    setFrameScale(QJsonArray{1, 1, 1});
    saveAndWriteClip();
    const bool isPrepared = prepare();
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray accepted = ReadBytes(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(Decode(accepted, snapshot) == true);
    REQUIRE(snapshot.Sequences.GetSize() == 1);
    CHECK(snapshot.ColliderObjects.IsEmpty() == false);

    // Non-uniformly scaling the parent rejects the moving collider with a clear repair and keeps the snapshot.
    setFrameScale(QJsonArray{2, 1, 1});
    saveAndWriteClip();
    CHECK(prepare() == false);
    CHECK(error.contains("non-uniformly scaled or sheared parent"_L1) == true);
    CHECK(error.contains("uniform values"_L1) == true);
    CHECK(ReadBytes(output) == accepted);

    // Removing Static Collider from the leaf allows the visual-only sequence under the same parent.
    REQUIRE(world.Detach(door, error, GetStaticColliderComponentId()) == true);
    saveAndWriteClip();
    const bool isVisualOnlyPrepared = prepare();
    INFO(error.toStdString());
    REQUIRE(isVisualOnlyPrepared == true);

    // A handheld take beside the rotation is refused: one clip moves either this entity or the camera.
    namespace sequence = content::sequence_content;
    sequence::CameraTake take;
    REQUIRE(take.Device.Set("Synthetic") == true);
    REQUIRE(take.Method.Set("Analytic slide") == true);
    take.IsSynthetic = true;
    REQUIRE(take.Calibrations.TryAdd({1, {}}) == true);
    for (const foundation::uint64 time : {0, 50000, 100000})
    {
        sequence::CameraTakeSample pose{ .CaptureUs = time, .Origin = 1 };
        pose.DeviceToTracking.Position.X = static_cast<foundation::float64>(time) / 100000;
        REQUIRE(take.Samples.TryAdd(pose) == true);
    }
    sequence::CameraTakeImport settings;
    settings.Camera.Camera.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
    settings.Camera.Camera.Lens.NearPlane = 0.1F;
    settings.PositionError = 0.001;
    settings.RotationError = 0.001;
    settings.MaxKeys = 100;
    const QString clipPath = QDir(root).filePath("door.luseq.json"_L1);
    const auto editClip = [&clipPath](const auto& edit) {
        const QByteArray bytes = ReadBytes(clipPath);
        sequence::SequenceDocument clip;
        sequence::SequenceContentError problem;
        REQUIRE(sequence::TryReadSequenceSource({bytes.constData(), static_cast<foundation::usize>(bytes.size())},
                                                clip,
                                                problem) == sequence::SequenceContentStatus::Success);
        REQUIRE(edit(clip, problem) == sequence::SequenceContentStatus::Success);
        content::Bytes encoded;
        REQUIRE(sequence::TryWriteSequenceSource(clip, encoded, problem) == sequence::SequenceContentStatus::Success);
        QFile file(clipPath);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(file.write(reinterpret_cast<const char*>(encoded.Data().data()),
                           static_cast<qint64>(encoded.Data().size())) == static_cast<qint64>(encoded.Data().size()));
    };
    const QByteArray rotationOnly = ReadBytes(output);
    editClip([&](sequence::SequenceDocument& inoutClip, sequence::SequenceContentError& outProblem) {
        sequence::CameraTakeReport report;
        return sequence::TryImportCameraTake(take, settings, inoutClip, report, outProblem);
    });
    CHECK(prepare() == false);
    CHECK(error.contains("only perspective sequence cameras"_L1) == true);
    CHECK(ReadBytes(output) == rotationOnly);

    // The camera alone is packaged without any animated object.
    editClip([&](sequence::SequenceDocument& inoutClip, sequence::SequenceContentError& outProblem) {
        sequence::SequenceDocument camera;
        camera.Sequence = inoutClip.Sequence;
        camera.World = inoutClip.World;
        camera.TicksPerSecond = inoutClip.TicksPerSecond;
        camera.PlaybackEndTick = inoutClip.PlaybackEndTick;
        sequence::CameraTakeReport report;
        const sequence::SequenceContentStatus status =
            sequence::TryImportCameraTake(take, settings, camera, report, outProblem);
        inoutClip = foundation::Move(camera);
        return status;
    });
    const bool isCameraPrepared = prepare();
    INFO(error.toStdString());
    REQUIRE(isCameraPrepared == true);
    first_person::PlayableSnapshot shot;
    REQUIRE(Decode(ReadBytes(output), shot) == true);
    REQUIRE(shot.Sequences.GetSize() == 1);
    CHECK(shot.Sequences[0].Objects.IsEmpty() == true);
    sequence::SequenceDocument packaged;
    sequence::SequenceContentError problem;
    REQUIRE(sequence::TryDecodeSequence({shot.Sequences[0].Clip.GetData(), shot.Sequences[0].Clip.GetSize()},
                                        packaged,
                                        problem) == sequence::SequenceContentStatus::Success);
    REQUIRE(packaged.Bindings.GetSize() == 1);
    CHECK(packaged.Bindings[0].Kind == gameplay::sequencer::SequenceBindingKind::SequenceCamera);
}
} // namespace ludus::editor::tests
