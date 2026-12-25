// Ambience zones in the Editor: generated from a terrain's biomes and river, edited, generated again, walked forward
// and back, saved, prepared for Play and heard the same way from a prepared World whose project is gone.
#include "../../../modules/audio/tests/wav_fixture.h"
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/world_ambience.h"
#include "internal/world_ambience_generation.h"
#include "internal/world_ambience_route_panel.h"
#include "internal/world_ambience_zones.h"
#include "internal/world_ambience_zones_dialog.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_weather_start.h"
#include "internal/world_workspace.h"
#include "world_climate_fixture.h"
#if defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
#    include "ambience_trace.h"
#    include "ambience_zone_playback.h"
#    include "internal/world_ambience_audition.h"
#    include "player_ambience.h"
#endif

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using namespace foundation;
namespace zones_format = content::ambience;
using zones_format::AmbienceZone;
using zones_format::AmbienceZoneProperty;

constexpr int32 PAGE_CELLS = 24;
constexpr int32 COLUMNS = 2 * PAGE_CELLS + 1;
constexpr int32 ROWS = PAGE_CELLS + 1;
constexpr uint32 LOOP_FRAMES = 1024;
constexpr QLatin1StringView RECIPE{"biomes/valley.biomerecipe.json"};
constexpr QLatin1StringView WORLD_PATH{"valley.world.json"};
constexpr QLatin1StringView FOREST_CUE{"music/forest"};
constexpr QLatin1StringView RIVER_CUE{"music/river"};
constexpr QLatin1StringView ROOM_CUE{"music/room"};

void Write(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

[[nodiscard]] QByteArray Read(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

template <typename WidgetType>
[[nodiscard]] WidgetType& Find(const QWidget& parent, const QString& name)
{
    WidgetType* widgetOrNull = parent.findChild<WidgetType*>(name);
    INFO(name.toStdString());
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// A biome that is complete on one side of a ground height.
[[nodiscard]] QByteArray MakeBiome(const QString& id, const QString& name, const QByteArray& points)
{
    return QStringLiteral(R"({"schema":2,"id":"%1","revision":1,"name":"%2","weight":1.0,
        "transition_width_metres":2.0,"suitability":[{"field":"terrain.elevation","units":"metres","points":)")
               .arg(id, name)
               .toUtf8() +
           points + R"(}],"slots":[{"id":"ground","kind":"material"}]})";
}

/// A project with a valley World, two biomes and three cues.
struct Project final
{
    QTemporaryDir Directory;
    WorldDocument World;
    QString Terrain;
    QString Error;

    Project()
    {
        REQUIRE(Directory.isValid() == true);
        Write(GetPath(RECIPE), R"({"schema":1,"id":"recipe.valley","revision":1,
            "biomes":["biome.forest","biome.heath"],"fallback":"biome.heath"})");
        Write(GetPath("biomes/forest.biome.json"_L1),
              MakeBiome(u"biome.forest"_s, u"Forest"_s, "[[0.0,1.0],[19.5,1.0],[20.5,0.0]]"));
        Write(GetPath("biomes/heath.biome.json"_L1),
              MakeBiome(u"biome.heath"_s, u"Heath"_s, "[[19.5,0.0],[20.5,1.0],[100.0,1.0]]"));
        QJsonArray resources;
        const Array<uint8> wav = audio::test::MakeLrWav(48000, LOOP_FRAMES, 8192, -4096);
        for (const QLatin1StringView cue : {FOREST_CUE, RIVER_CUE, ROOM_CUE})
        {
            const QString name = QString(cue).section(QLatin1Char('/'), 1);
            resources.append(
                QJsonObject{{"id"_L1, QString(cue)}, {"kind"_L1, "music"_L1}, {"path"_L1, name + ".json"_L1}});
            resources.append(QJsonObject{{"id"_L1, "source/"_L1 + name},
                                         {"kind"_L1, "audio-source"_L1},
                                         {"path"_L1, name + ".wav"_L1}});
            Write(GetPath("content/"_L1 + name + ".json"_L1),
                  QStringLiteral(R"({"version":1,"id":"%1","bus":"music","source":"source/%2","priority":6,"gain":0.5,
                      "loop":{"enabled":true,"begin_frame":0,"end_frame":%3}})")
                      .arg(QString(cue), name)
                      .arg(LOOP_FRAMES)
                      .toUtf8());
            Write(GetPath("content/"_L1 + name + ".wav"_L1),
                  QByteArray(reinterpret_cast<const char*>(wav.GetData()), static_cast<qsizetype>(wav.GetSize())));
        }
        Write(GetPath("content/catalog.json"_L1),
              QJsonDocument(QJsonObject{{"version"_L1, 1}, {"resources"_L1, resources}}).toJson());
        MakeWorld();
    }

    [[nodiscard]] QString GetPath(const QString& relative) const
    {
        return Directory.filePath(relative);
    }

    void MakeWorld()
    {
        // A small room with a player, for Play.
        QFile fixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"));
        REQUIRE(fixture.open(QIODevice::ReadOnly) == true);
        Write(GetPath(WORLD_PATH), fixture.readAll());
        REQUIRE(LoadSavedProjectWorld(Directory.path(), WORLD_PATH, World, Error) == true);
        // A valley that falls towards +X, with a river along its middle.
        constexpr int32 MIDDLE_ROW = PAGE_CELLS / 2;
        QJsonArray rows;
        for (int32 z = 0; z < ROWS; ++z)
        {
            QJsonArray row;
            for (int32 x = 0; x < COLUMNS; ++x)
            {
                const float64 height = 20 - (0.05 * x) + (0.2 * math::Abs(static_cast<float64>(z - MIDDLE_ROW)));
                // Terrain sources hold exact binary32 heights.
                row.append(static_cast<float64>(static_cast<float32>(height)));
            }
            rows.append(row);
        }
        QJsonObject recipe;
        for (const QJsonValue value : World.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
        {
            recipe.insert(value.toObject().value("id"_L1).toString(), value.toObject().value("default"_L1));
        }
        recipe.insert("rivers"_L1, true);
        recipe.insert("riverSource"_L1, 0.08);
        SetSampledTerrainSource({{"rows"_L1, rows},
                                 {"spacingMetres"_L1, 1},
                                 {"cellsPerPage"_L1, PAGE_CELLS},
                                 {"quantumMetres"_L1, 1.0 / 1024}},
                                recipe);
        const bool isEdited = EditWorldTerrain(World, tests::MakeFixedEntropySource(), {}, recipe, Terrain, Error);
        INFO(Error.toStdString());
        REQUIRE(isEdited == true);
    }

    [[nodiscard]] WorldAmbienceRequest MakeRequest() const
    {
        return { .Terrain = Terrain, .Recipe = RECIPE, .WaterReachMetres = 6 };
    }

    void Generate(const WorldAmbienceRequest& request, zones_format::AmbienceZones& inoutZones)
    {
        zones_format::AmbienceZones generated;
        QStringList summary;
        const bool isGenerated =
            TryGenerateWorldAmbienceZones(World, Directory.path(), request, inoutZones, generated, summary, Error);
        INFO(Error.toStdString());
        REQUIRE(isGenerated == true);
        inoutZones = Move(generated);
    }

    void Commit(const zones_format::AmbienceZones& zones)
    {
        QJsonObject member;
        REQUIRE(TryWriteWorldAmbienceZones(zones, zones_format::AmbienceDocumentKind::Authored, member, Error) == true);
        const bool isSet = World.SetAmbienceZones(member, Error);
        INFO(Error.toStdString());
        REQUIRE(isSet == true);
    }

    [[nodiscard]] bool Prepare(const QString& destination, QStringList& outWarnings)
    {
        Write(GetPath(WORLD_PATH), World.Encode());
        outWarnings.clear();
        return PrepareSavedPlayableWorld(Directory.path(), WORLD_PATH, u"raster"_s, destination, Error, &outWarnings);
    }
};

[[nodiscard]] AmbienceZone& FindZone(zones_format::AmbienceZones& inoutZones, std::string_view zoneId)
{
    for (AmbienceZone& zone : inoutZones.Zones)
    {
        if (zone.Id.GetView() == zoneId)
        {
            return zone;
        }
    }
    FAIL("zone is missing");
    return inoutZones.Zones.GetFirst();
}

/// Forest and river with cues, and a silent shelter on the heath.
void MakeBoundZones(Project& inoutProject, zones_format::AmbienceZones& outZones)
{
    outZones = {};
    inoutProject.Generate(inoutProject.MakeRequest(), outZones);
    REQUIRE(FindZone(outZones, "biome.biome.forest").Cue.Set("music/forest") == true);
    FindZone(outZones, "biome.biome.forest").SetOverridden(AmbienceZoneProperty::Cue, true);
    REQUIRE(FindZone(outZones, "water").Cue.Set("music/river") == true);
    FindZone(outZones, "water").SetOverridden(AmbienceZoneProperty::Cue, true);
}
} // namespace

TEST_CASE("Ambience zones follow a terrain's biomes and river and keep the author's changes",
          "[world][ambience][ambience-zones]")
{
    Project project;
    zones_format::AmbienceZones zones;
    project.Generate(project.MakeRequest(), zones);
    REQUIRE(zones.Zones.GetSize() == 3);
    CHECK(zones.Zones[0].Id.GetView() == "biome.biome.forest");
    CHECK(zones.Zones[0].Name.GetView() == "Forest");
    CHECK(zones.Zones[1].Id.GetView() == "biome.biome.heath");
    CHECK(zones.Zones[2].Id.GetView() == "water");
    // The river runs along the middle row, the heath covers the upper valley side.
    CHECK(zones_format::SampleAmbienceCoverage(zones.Zones[2], {20, 0, 0}) > 0.9);
    CHECK(zones_format::SampleAmbienceCoverage(zones.Zones[2], {-20, 0, 12}) == 0);
    CHECK(zones_format::SampleAmbienceCoverage(zones.Zones[0], {20, 0, 0}) > 0.9);
    CHECK(zones_format::SampleAmbienceCoverage(zones.Zones[1], {-20, 0, 12}) > 0.9);

    AmbienceZone& water = FindZone(zones, "water");
    REQUIRE(water.Cue.Set("music/river") == true);
    water.Gain = 0.25;
    water.SetOverridden(AmbienceZoneProperty::Cue, true);
    water.SetOverridden(AmbienceZoneProperty::Gain, true);
    WorldAmbienceRequest wider = project.MakeRequest();
    wider.WaterReachMetres = 12;
    const float64 before = zones_format::SampleAmbienceCoverage(water, {20, 0, 7});
    project.Generate(wider, zones);
    const AmbienceZone& regenerated = FindZone(zones, "water");
    CHECK(regenerated.Cue.View() == "music/river");
    CHECK(regenerated.Gain == 0.25);
    CHECK(zones_format::SampleAmbienceCoverage(regenerated, {20, 0, 7}) > before);
    CHECK(zones.Generation.Terrain.GetView() == project.Terrain.toStdString());

    // The whole edit is one undoable step and survives a save.
    project.Commit(zones);
    WorldDocument reopened;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(u"world.schema.json"_s, schema, project.Error) == true);
    REQUIRE(reopened.LoadSchema(schema, project.Error) == true);
    REQUIRE(reopened.Load(project.World.Encode(), project.Error) == true);
    CHECK(reopened.Draft().value(WORLD_AMBIENCE_ZONES) == project.World.Draft().value(WORLD_AMBIENCE_ZONES));
    REQUIRE(project.World.Undo() == true);
    CHECK(project.World.Draft().contains(WORLD_AMBIENCE_ZONES) == false);
}

TEST_CASE("Ambience zone generation names what to repair", "[world][ambience][ambience-zones]")
{
    Project project;
    zones_format::AmbienceZones previous;
    zones_format::AmbienceZones zones;
    QStringList summary;
    WorldAmbienceRequest request = project.MakeRequest();
    const auto fails = [&]() {
        return TryGenerateWorldAmbienceZones(project.World,
                                             project.Directory.path(),
                                             request,
                                             previous,
                                             zones,
                                             summary,
                                             project.Error) == false;
    };
    SECTION("a terrain that is gone")
    {
        request.Terrain = u"gone"_s;
        CHECK(fails() == true);
        CHECK(project.Error.contains("Choose another terrain"_L1) == true);
    }
    SECTION("a recipe that is gone")
    {
        request.Recipe = u"biomes/lost.biomerecipe.json"_s;
        CHECK(fails() == true);
        CHECK(project.Error.contains(request.Recipe) == true);
    }
    SECTION("a biome with a mistake")
    {
        Write(project.GetPath("biomes/heath.biome.json"_L1), "{");
        CHECK(fails() == true);
        CHECK(project.Error.contains("biomes/heath.biome.json"_L1) == true);
    }
    SECTION("nothing to generate from")
    {
        request.Recipe.clear();
        request.ShouldIncludeWater = false;
        CHECK(fails() == true);
        CHECK(project.Error.contains("Choose a biome recipe"_L1) == true);
    }
    CHECK(zones.Zones.IsEmpty() == true);
}

TEST_CASE("A World refuses a zone that would play the World loop twice", "[world][ambience][ambience-zones]")
{
    Project project;
    zones_format::AmbienceZones zones;
    MakeBoundZones(project, zones);
    project.Commit(zones);
    QJsonObject draft = project.World.Draft();
    draft.insert("ambience"_L1,
                 QJsonObject{{"cue"_L1, QString(RIVER_CUE)}, {"gain"_L1, 1}, {"fadeMilliseconds"_L1, 0}});
    const QByteArray before = project.World.Encode();
    CHECK(project.World.Restore(draft, project.Error, "Edit Ambience") == false);
    CHECK(project.Error.contains(RIVER_CUE) == true);
    CHECK(project.Error.contains("sound twice"_L1) == true);
    CHECK(project.World.Encode() == before);
    draft.insert("ambience"_L1, QJsonObject{{"cue"_L1, QString(ROOM_CUE)}, {"gain"_L1, 1}, {"fadeMilliseconds"_L1, 0}});
    CHECK(project.World.Restore(draft, project.Error, "Edit Ambience") == true);
    draft.insert(WORLD_AMBIENCE_ZONES, QJsonObject{{"schema"_L1, 1}, {"zones"_L1, 3}});
    CHECK(project.World.Restore(draft, project.Error, "Edit Ambience Zones") == false);
}

TEST_CASE("Preparing a World stages every zone cue and names the zone to repair", "[world][ambience][ambience-zones]")
{
    Project project;
    zones_format::AmbienceZones zones;
    MakeBoundZones(project, zones);
    project.Commit(zones);
    const QString output = project.GetPath("valley.luplay"_L1);
    QStringList warnings;
    const bool isPrepared = project.Prepare(output, warnings);
    INFO(project.Error.toStdString());
    REQUIRE(isPrepared == true);
    // The heath has no cue yet: Play works and says so.
    CHECK(warnings.join(QLatin1Char('\n')).contains(u"“Heath”"_s) == true);
    const QByteArray bytes = Read(output);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                snapshot) == true);
    CHECK(snapshot.Ambience.Cue.empty() == true);
    REQUIRE(snapshot.AmbienceZones.Zones.Zones.GetSize() == 2);
    CHECK(snapshot.AmbienceZones.Zones.Zones[0].Cue.View() == "music/forest");
    CHECK(snapshot.AmbienceZones.Zones.Zones[1].Cue.View() == "music/river");
    const QString revision = QString::fromUtf8(snapshot.AmbienceZones.Revision.data(),
                                               static_cast<qsizetype>(snapshot.AmbienceZones.Revision.size()));
    CHECK(ListWorldAmbienceMusicIds(project.Directory.path()).size() == 3);
    CHECK(QDir(project.GetPath("ambience-"_L1 + revision)).entryList(QDir::Files).size() == 5);
    // Unchanged input gives the same snapshot and reuses the staged cues.
    REQUIRE(project.Prepare(output, warnings) == true);
    CHECK(Read(output) == bytes);

    // The World loop and the zones are staged side by side.
    QJsonObject draft = project.World.Draft();
    draft.insert("ambience"_L1, QJsonObject{{"cue"_L1, QString(ROOM_CUE)}, {"gain"_L1, 1}, {"fadeMilliseconds"_L1, 0}});
    REQUIRE(project.World.Restore(draft, project.Error, "Edit Ambience") == true);
    REQUIRE(project.Prepare(output, warnings) == true);
    const QByteArray both = Read(output);
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(both.constData()), static_cast<usize>(both.size())},
                snapshot) == true);
    CHECK(snapshot.Ambience.Cue == "music/room");
    CHECK(snapshot.AmbienceZones.Zones.Zones.GetSize() == 2);
    CHECK(snapshot.WeatherStart.IsEmpty() == true);

    // A starting weather is kept beside the zones, with and without the World loop.
    constexpr uint64 START_TICK = 90;
    REQUIRE(project.World.SetClimate(tests::MakeGoldenWorldClimate(), project.Error) == true);
    draft = project.World.Draft();
    draft.insert(WORLD_WEATHER_START, MakeWorldWeatherStart({ .Tick = START_TICK }));
    for (const bool hasLoop : {true, false})
    {
        if (hasLoop == false)
        {
            draft.remove("ambience"_L1);
        }
        REQUIRE(project.World.Restore(draft, project.Error, "Edit Weather Start") == true);
        const QString weatherOutput = project.GetPath("weather.luplay"_L1);
        const bool isWeatherPrepared = project.Prepare(weatherOutput, warnings);
        INFO(project.Error.toStdString());
        REQUIRE(isWeatherPrepared == true);
        const QByteArray weatherBytes = Read(weatherOutput);
        REQUIRE(first_person::DecodePlayableSnapshot(
                    {reinterpret_cast<const uint8*>(weatherBytes.constData()), static_cast<usize>(weatherBytes.size())},
                    snapshot) == true);
        CHECK(snapshot.Ambience.Cue.empty() == (hasLoop == false));
        CHECK(snapshot.AmbienceZones.Zones.Zones.GetSize() == 2);
        gameplay::weather::WeatherSimulation simulation;
        REQUIRE(first_person::TryMountPlayableWeather(snapshot, simulation) ==
                gameplay::weather::WeatherSimulationStatus::Success);
        CHECK(simulation.GetTick() == START_TICK);
    }

    REQUIRE(QFile::remove(project.GetPath("content/river.wav"_L1)) == true);
    CHECK(project.Prepare(output, warnings) == false);
    CHECK(project.Error.contains("Water"_L1) == true);
    CHECK(project.Error.contains(RIVER_CUE) == true);
    CHECK(project.Error.contains("source/river"_L1) == true);
    CHECK(Read(output) == both);
}

TEST_CASE("The Ambience Zones dialog generates, overrides, regenerates and walks a route",
          "[world][ambience][ambience-zones]")
{
    Project project;
    WorldAmbienceZonesDialog dialog(project.World, project.Directory.path(), nullptr);
    dialog.SetShelterCentre({-20, 20, 12});
    dialog.show();
    REQUIRE(Find<QComboBox>(dialog, u"worldAmbienceRecipe"_s).currentText() == RECIPE);
    Find<QDoubleSpinBox>(dialog, u"worldAmbienceWaterReach"_s).setValue(6);
    Find<QPushButton>(dialog, u"worldAmbienceGenerate"_s).click();
    QTreeWidget& list = Find<QTreeWidget>(dialog, u"worldAmbienceZoneList"_s);
    INFO(Find<QLabel>(dialog, u"worldAmbienceZonesStatus"_s).text().toStdString());
    REQUIRE(list.topLevelItemCount() == 3);
    QListWidget& problems = Find<QListWidget>(dialog, u"worldAmbienceProblems"_s);
    REQUIRE(problems.count() == 3);

    // A problem leads to its zone, and choosing a cue there resolves it.
    QComboBox& cue = Find<QComboBox>(dialog, u"worldAmbienceZoneCue"_s);
    Q_EMIT problems.itemClicked(problems.item(2));
    CHECK(list.indexOfTopLevelItem(list.currentItem()) == 2);
    cue.setCurrentText(RIVER_CUE);
    CHECK(problems.count() == 2);
    list.setCurrentItem(list.topLevelItem(0));
    cue.setCurrentText(u"music/lost"_s);
    CHECK(problems.item(0)->text().contains("music/lost"_L1) == true);
    CHECK(problems.item(0)->text().contains("not in Audio content"_L1) == true);
    cue.setCurrentText(FOREST_CUE);
    Find<QPushButton>(dialog, u"worldAmbienceAddShelter"_s).click();
    REQUIRE(list.topLevelItemCount() == 4);
    CHECK(problems.count() == 1);

    // An override stays through another generation, until the author gives it back.
    list.setCurrentItem(list.topLevelItem(2));
    QSpinBox& priority = Find<QSpinBox>(dialog, u"worldAmbienceZonePriority"_s);
    const int32 generatedPriority = priority.value();
    priority.setValue(generatedPriority + 5);
    Find<QPushButton>(dialog, u"worldAmbienceGenerate"_s).click();
    REQUIRE(list.topLevelItemCount() == 4);
    REQUIRE(list.indexOfTopLevelItem(list.currentItem()) == 2);
    CHECK(priority.value() == generatedPriority + 5);
    CHECK(cue.currentText() == RIVER_CUE);
    Find<QPushButton>(dialog, u"worldAmbienceUseGenerated"_s).click();
    QCoreApplication::processEvents();
    CHECK(priority.value() == generatedPriority);
    CHECK(cue.currentText().isEmpty() == true);
    cue.setCurrentText(RIVER_CUE);

    // Forest, water and the shelter, forward and back.
    dialog.SetRoute(u"20, 18, 10\n20, 18, 0\n-20, 20, 12"_s);
    const WorldAmbienceRoutePanel& panel = Find<WorldAmbienceRoutePanel>(dialog, u"worldAmbienceRoutePanel"_s);
    const gameplay::ambience::AmbienceRouteTrace& trace = panel.GetTrace();
    INFO(Find<QLabel>(dialog, u"worldAmbienceRouteStatus"_s).text().toStdString());
    REQUIRE(trace.Forward.Samples.IsEmpty() == false);
    CHECK(trace.MaximumVoices == 2);
    CHECK(trace.Forward.Transitions.IsEmpty() == false);
    CHECK(trace.Forward.Transitions.GetSize() == trace.Reverse.Transitions.GetSize());
    CHECK(trace.Forward.Samples.GetLast().DominantCue == gameplay::ambience::AMBIENCE_NO_CUE);
    CHECK(Find<QTreeWidget>(dialog, u"worldAmbienceTransitions"_s).topLevelItemCount() ==
          static_cast<int32>(trace.Forward.Transitions.GetSize() + trace.Reverse.Transitions.GetSize()));
    QTreeWidget& contributions = Find<QTreeWidget>(dialog, u"worldAmbienceContributions"_s);
    QSlider& listener = Find<QSlider>(dialog, u"worldAmbienceListener"_s);
    listener.setValue(listener.maximum());
    bool hasShelter = false;
    for (int32 i = 0; i < contributions.topLevelItemCount(); ++i)
    {
        hasShelter = hasShelter == true || contributions.topLevelItem(i)->text(0) == "Shelter"_L1;
    }
    CHECK(hasShelter == true);
    dialog.SetRoute(u"20, 18"_s);
    CHECK(Find<QLabel>(dialog, u"worldAmbienceRouteStatus"_s).text().contains("Route line 1"_L1) == true);

    // Removing a generated zone lasts through generation; the World changes only when its owner applies the member.
    list.setCurrentItem(list.topLevelItem(1));
    Find<QPushButton>(dialog, u"worldAmbienceRemoveZone"_s).click();
    Find<QPushButton>(dialog, u"worldAmbienceGenerate"_s).click();
    CHECK(list.topLevelItemCount() == 3);
    CHECK(problems.count() == 0);
    CHECK(project.World.Draft().contains(WORLD_AMBIENCE_ZONES) == false);
    QJsonObject member;
    REQUIRE(dialog.TryGetMember(member, project.Error) == true);
    CHECK(project.World.SetAmbienceZones(member, project.Error) == true);
    WorldAmbienceZonesDialog reopened(project.World, project.Directory.path(), nullptr);
    QJsonObject again;
    REQUIRE(reopened.TryGetMember(again, project.Error) == true);
    CHECK(again == member);
}

TEST_CASE("The Environment tab opens Ambience Zones and saves one undoable edit", "[world][ambience][ambience-zones]")
{
    Project project;
    Write(project.GetPath(WORLD_PATH), project.World.Encode());
    // The workspace refuses paths through a link, and macOS reaches its temporary folder through one.
    const QString root = QFileInfo(project.Directory.path()).canonicalFilePath();
    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(QDir(root).filePath(WORLD_PATH)) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    const QJsonObject before = workspace.Document().Draft();
    int32 zoneCount = 0;
    QTimer::singleShot(0, [&zoneCount]() {
        WorldAmbienceZonesDialog* dialogOrNull =
            qobject_cast<WorldAmbienceZonesDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull == nullptr)
        {
            // Never leave the modal loop waiting for a click.
            if (QApplication::activeModalWidget() != nullptr)
            {
                QApplication::activeModalWidget()->close();
            }
            return;
        }
        Find<QPushButton>(*dialogOrNull, u"worldAmbienceGenerate"_s).click();
        zoneCount = static_cast<int32>(dialogOrNull->GetZones().Zones.GetSize());
        Find<QDialogButtonBox>(*dialogOrNull, u"worldAmbienceZonesButtons"_s).button(QDialogButtonBox::Ok)->click();
        dialogOrNull->reject();
    });
    Find<QPushButton>(workspace, u"worldAmbienceZones"_s).click();
    CHECK(zoneCount == 3);
    CHECK(workspace.Document().Draft().value(WORLD_AMBIENCE_ZONES).toObject().value("zones"_L1).toArray().size() == 3);
    REQUIRE(workspace.Save() == true);
    WorldDocument reopened;
    REQUIRE(LoadSavedProjectWorld(root, WORLD_PATH, reopened, project.Error) == true);
    CHECK(reopened.Draft() == workspace.Document().Draft());
    workspace.Undo();
    CHECK(workspace.Document().Draft() == before);
}

#if defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
TEST_CASE("Listen plays the project's cues and names one it cannot play", "[world][ambience][ambience-zones]")
{
    constexpr int32 MAXIMUM_STEPS = 2000;
    Project project;
    zones_format::AmbienceZones zones;
    MakeBoundZones(project, zones);
    REQUIRE(QFile::remove(project.GetPath("content/river.wav"_L1)) == true);
    WorldAmbienceAudition audition;
    REQUIRE(audition.Start(zones, project.GetPath("content"_L1), audio::Mode::Offline, project.Error) == true);
    // Over the river both cues are needed.
    for (int32 i = 0; i < MAXIMUM_STEPS && audition.GetFailedCue().isEmpty() == true; ++i)
    {
        audition.Service({ .PositionWorld = {20, 18, 0} }, 1);
        QThread::msleep(1);
    }
    CHECK(audition.GetFailedCue() == RIVER_CUE);
    CHECK(audition.IsPlaying() == true);
    audition.Stop();
    CHECK(audition.IsPlaying() == false);
}

namespace
{
constexpr uint64 ROUTE_TICKS = 1200;
constexpr uint32 FRAMES_PER_TICK = audio::DEFAULT_SAMPLE_RATE / content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;

/// Walk a prepared World's valley from the forest over the river to the shelter and back, as the player does.
/// @return The recorded decisions, without the audio device's part.
[[nodiscard]] QByteArray WalkPreparedWorld(const QString& path)
{
    const QByteArray bytes = Read(path);
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                snapshot) == true);
    first_person::PlayerAmbience player;
    first_person::AmbienceTrace trace;
    player.SetSnapshotPath(path.toStdString());
    const math::Vector3d forestWorld{20, 18, 10};
    const math::Vector3d shelterWorld{-20, 20, 12};
    Array<float32> frames;
    REQUIRE(frames.TryResize(usize{2} * FRAMES_PER_TICK, 0) == true);
    for (uint64 tick = 0; tick <= 2 * ROUTE_TICKS; ++tick)
    {
        const uint64 distance = tick <= ROUTE_TICKS ? tick : (2 * ROUTE_TICKS) - tick;
        const float64 share = static_cast<float64>(distance) / static_cast<float64>(ROUTE_TICKS);
        const math::Vector3d positionWorld = forestWorld + ((shelterWorld - forestWorld) * share);
        player.Service(
        {
            .Binding = snapshot.Ambience,
            .ZonesOrNull = &snapshot.AmbienceZones,
            .Listener = { .PositionWorld = positionWorld },
            .Tick = tick,
            .IsVisible = true,
            .ShouldWaitForCues = true,
            .Mode = audio::Mode::Offline,
        });
        REQUIRE(player.GetZonesOrNull() != nullptr);
        REQUIRE(trace.Record(*player.GetZonesOrNull(), positionWorld) == true);
        REQUIRE(player.GetSystemOrNull()->RenderOffline({frames.GetData(), frames.GetSize()},
                                                        audio::ChannelLayout::Stereo,
                                                        audio::BufferLayout::Interleaved,
                                                        FRAMES_PER_TICK) == audio::Status::Ok);
    }
    CHECK(trace.GetMaximumVoiceCount() >= 1);
    Array<uint8> record;
    REQUIRE(trace.TryWrite(*player.GetZonesOrNull(), *player.GetSystemOrNull(), record) == true);
    const QByteArray text(reinterpret_cast<const char*>(record.GetData()), static_cast<qsizetype>(record.GetSize()));
    return text.left(text.indexOf(",\"audio\":"));
}
} // namespace

TEST_CASE("Play and a packaged copy of a World accept the same ambience cues, gains and voices",
          "[world][ambience][ambience-zones]")
{
    Project project;
    zones_format::AmbienceZones zones;
    MakeBoundZones(project, zones);
    project.Commit(zones);
    QStringList warnings;
    const QString play = project.GetPath("valley.luplay"_L1);
    REQUIRE(project.Prepare(play, warnings) == true);
    // A release prepares the saved World into its payload, away from the project.
    QTemporaryDir payload;
    const QString exported = payload.filePath("world.luplay"_L1);
    REQUIRE(project.Prepare(exported, warnings) == true);
    const QByteArray expected = WalkPreparedWorld(play);
    REQUIRE(project.Directory.remove() == true);
    const QByteArray actual = WalkPreparedWorld(exported);
    CHECK(expected.contains("music/forest") == true);
    CHECK(expected.contains("music/river") == true);
    CHECK(expected.contains("Unavailable") == false);
    CHECK(actual == expected);
}
#endif
} // namespace ludus::editor
