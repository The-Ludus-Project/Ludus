// Seasonal climate generation in the Environment World tool: contrasting starts on one terrain, author overrides that
// survive regeneration, undo and save/reopen, refused profiles, and the confirmation before an author's climate gains
// generated seasons. Properties stays hidden throughout.
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/world_climate.h"
#include "internal/world_climate_generation.h"
#include "internal/world_climate_generator.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_document.h"
#include "internal/world_environment_panel.h"
#include "internal/world_terrain.h"
#include "internal/world_workspace.h"
#include "world_climate_fixture.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;

constexpr QLatin1StringView PRESETS{"presets"};
constexpr QLatin1StringView SCHEDULES{"schedules"};
constexpr QLatin1StringView REGIONS{"regions"};
constexpr double TERRAIN_EXTENT_METRES = 256;
constexpr double TERRAIN_HEIGHT_METRES = 128;
constexpr double EDITED_TEMPERATURE = 31.5;
constexpr int PLAY_SEASON_TICKS = 600;
constexpr int PLAY_BLEND_TICKS = 60;

template <typename WidgetType>
WidgetType& Find(const QWidget& parent, const QString& name)
{
    WidgetType* widgetOrNull = parent.findChild<WidgetType*>(name);
    INFO(name.toStdString());
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// Answer the next message box: the named button, or Cancel for an empty name. outText receives its question.
void AnswerNextDialog(const QString& buttonName, QString& outText)
{
    QTimer::singleShot(0, [buttonName, &outText]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            AnswerNextDialog(buttonName, outText);
            return;
        }
        outText = boxOrNull->text();
        CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
        QPushButton* buttonOrNull =
            buttonName.isEmpty() == true ? nullptr : boxOrNull->findChild<QPushButton*>(buttonName);
        if (buttonOrNull != nullptr)
        {
            buttonOrNull->click();
        }
        else
        {
            boxOrNull->reject();
        }
    });
}

/// Add one hilly terrain to the World and write the World to path.
void WriteTerrainWorld(WorldDocument& inoutWorld, const QString& path)
{
    QString error;
    QJsonObject recipe;
    for (const QJsonValue value : inoutWorld.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
    {
        recipe.insert(value.toObject().value("id"_L1).toString(), value.toObject().value("default"_L1));
    }
    recipe.insert("width"_L1, TERRAIN_EXTENT_METRES);
    recipe.insert("depth"_L1, TERRAIN_EXTENT_METRES);
    recipe.insert("maximumElevation"_L1, TERRAIN_HEIGHT_METRES);
    recipe.insert("featureSize"_L1, TERRAIN_HEIGHT_METRES);
    recipe.insert("shape"_L1, u"Ridges"_s);
    QString key;
    const bool isEdited = EditWorldTerrain(inoutWorld, tests::MakeFixedEntropySource(), {}, recipe, key, error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = inoutWorld.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
}

/// An empty World with the built-in schema.
void MakeBuiltInWorld(WorldDocument& outWorld)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(u"world.schema.json"_s, schema, error) == true);
    REQUIRE(outWorld.LoadSchema(schema, error) == true);
    REQUIRE(outWorld.New(error) == true);
}

/// A default World with one hilly terrain, written to path.
void WriteTerrainWorld(const QString& path)
{
    WorldDocument world;
    MakeBuiltInWorld(world);
    WriteTerrainWorld(world, path);
}

QJsonObject GetCommitted(const WorldWorkspace& workspace)
{
    return workspace.Document().Draft().value(WORLD_CLIMATE).toObject();
}

QJsonObject GetRecord(const QJsonObject& climate, QLatin1StringView list, qsizetype index)
{
    return climate.value(list).toArray()[index].toObject();
}

qint64 GetRecordId(const QJsonObject& record)
{
    return record.value("id"_L1).toInteger();
}

QByteArray CookClimate(const QJsonObject& climate)
{
    foundation::Array<foundation::uint8> bytes;
    QString error;
    const bool isCooked = TryCookWorldClimate(climate, bytes, error);
    INFO(error.toStdString());
    REQUIRE(isCooked == true);
    return QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
}

/// A workspace on a World with terrain, with Properties hidden and the Environment tab shown.
struct ClimateWorkspace final
{
    ClimateWorkspace()
        : Root(QFileInfo(Directory.path()).canonicalFilePath()), Path(QDir(Root).filePath(u"ridge.world.json"_s))
    {
        WriteTerrainWorld(Path);
        Open(Workspace);
        Workspace.TakePropertiesPanel(&Properties)->hide();
        Workspace.show();
        Find<QTabWidget>(Workspace, u"worldSidebarLists"_s).setCurrentWidget(&GetPanel());
    }

    [[nodiscard]] WorldEnvironmentPanel& GetPanel() const
    {
        return Find<WorldEnvironmentPanel>(Workspace, u"worldEnvironmentPanel"_s);
    }

    void Open(WorldWorkspace& inoutWorkspace) const
    {
        inoutWorkspace.SetEntropySource(tests::MakeFixedEntropySource());
        inoutWorkspace.SetProject(Root, 1);
        REQUIRE(inoutWorkspace.Open(Path) == true);
    }

    void Click(const QString& name) const
    {
        Find<QPushButton>(GetPanel(), name).click();
    }

    [[nodiscard]] QString GetStatus() const
    {
        return Find<QLabel>(GetPanel(), u"worldEnvironmentStatus"_s).text();
    }

    void ChooseSeason(const QString& season) const
    {
        QComboBox& seasons = Find<QComboBox>(GetPanel(), u"worldClimateSeason"_s);
        REQUIRE(seasons.findText(season) >= 0);
        seasons.setCurrentIndex(seasons.findText(season));
    }

    QTemporaryDir Directory;
    QString Root;
    QString Path;
    QWidget Properties;
    WorldWorkspace Workspace;
};
} // namespace

TEST_CASE("Two seasonal starts on one terrain differ in weather and share regions and evidence",
          "[editor][world][climate][climate-generation]")
{
    const ClimateWorkspace fixture;
    const WorldWorkspace& workspace = fixture.Workspace;
    const foundation::usize history = workspace.Document().GetHistory().GetCount();
    // The World's terrain is offered first; the visible inputs need no other setup.
    REQUIRE(Find<QComboBox>(fixture.GetPanel(), u"worldClimateTerrain"_s).currentIndex() == 1);
    Find<QDoubleSpinBox>(fixture.GetPanel(), u"worldClimateContrast"_s).setValue(0.1);

    fixture.ChooseSeason(u"Winter"_s);
    fixture.Click(u"worldClimateGenerate"_s);
    INFO(fixture.GetStatus().toStdString());
    REQUIRE(fixture.GetPanel().HasPendingEdits() == true);
    CHECK(fixture.GetStatus().contains(u"starting in Winter"_s) == true);
    // Generation edits the draft; the World changes only on Apply, in one step.
    CHECK(workspace.Document().GetHistory().GetCount() == history);
    const QJsonObject winter = fixture.GetPanel().GetDraft().toObject();
    const QString winterWeather = fixture.GetPanel().GetInspection();
    CHECK(winterWeather.contains(u"Season: Winter, 0% complete"_s) == true);

    fixture.ChooseSeason(u"Summer"_s);
    fixture.Click(u"worldClimateGenerate"_s);
    const QJsonObject summer = fixture.GetPanel().GetDraft().toObject();
    const QString summerWeather = fixture.GetPanel().GetInspection();
    CHECK(summerWeather.contains(u"Season: Summer, 0% complete"_s) == true);
    CHECK(summerWeather != winterWeather);

    // The start season reorders the year. Regions, their feather and every preset come from the same terrain.
    CHECK(summer.value(REGIONS).toArray().isEmpty() == false);
    CHECK(summer.value(REGIONS) == winter.value(REGIONS));
    CHECK(summer.value("domain"_L1) == winter.value("domain"_L1));
    CHECK(summer.value(PRESETS) == winter.value(PRESETS));
    CHECK(summer.value(SCHEDULES) != winter.value(SCHEDULES));
    CHECK(GetRecord(summer, REGIONS, 0).value("feather"_L1).toDouble() > 0);

    // The panel names units, terrain evidence and the assumptions that stand in for local data.
    const QString provenance = Find<QLabel>(fixture.GetPanel(), u"worldClimateProvenance"_s).text();
    INFO(provenance.toStdString());
    CHECK(provenance.contains(u"none stated, assumed"_s) == true);
    CHECK(provenance.contains(u"Units: °C, m/s"_s) == true);
    CHECK(provenance.contains(u"mean height"_s) == true);
    CHECK(provenance.contains(QRegularExpression(u"exposure [+−]0\\.\\d{3} from flat ground"_s)) == true);
    CHECK(provenance.contains(u"Assumptions:"_s) == true);
    const QString origin = Find<QLabel>(fixture.GetPanel(), u"worldClimatePresetOrigin"_s).text();
    INFO(origin.toStdString());
    CHECK(origin.startsWith(u"Generated from"_s) == true);
    CHECK(origin.contains(u"seasonal"_s) == true);
    CHECK(origin.contains(u"height"_s) == true);
    CHECK(origin.contains(u"exposure"_s) == true);

    fixture.Click(u"worldEnvironmentApply"_s);
    INFO(fixture.GetStatus().toStdString());
    CHECK(workspace.Document().GetHistory().GetCount() == history + 1);
    CHECK(GetCommitted(workspace).value("version"_L1).toInt() == WORLD_CLIMATE_EXTENDED_VERSION);
}

TEST_CASE("An edited preset survives regeneration, undo, and save and reopen",
          "[editor][world][climate][climate-generation]")
{
    ClimateWorkspace fixture;
    WorldWorkspace& workspace = fixture.Workspace;
    fixture.Click(u"worldClimateGenerate"_s);
    fixture.Click(u"worldEnvironmentApply"_s);
    const QJsonObject generated = GetCommitted(workspace);
    REQUIRE(generated.isEmpty() == false);
    const qint64 editedId = GetRecordId(GetRecord(generated, PRESETS, 0));
    const qint64 followingId = GetRecordId(GetRecord(generated, PRESETS, 1));
    CHECK(GetWorldClimateOwnership(generated, PRESETS, editedId) == WorldClimateOwnership::Generated);

    // Edit one preset and regenerate from another profile.
    Find<QDoubleSpinBox>(fixture.GetPanel(), u"worldEnvironmentPreset:temperature:-1"_s).setValue(EDITED_TEMPERATURE);
    CHECK(Find<QPushButton>(fixture.GetPanel(), u"worldClimatePresetUseGenerated"_s).isVisibleTo(&fixture.GetPanel()) ==
          true);
    QComboBox& profiles = Find<QComboBox>(fixture.GetPanel(), u"worldClimateProfile"_s);
    REQUIRE(profiles.count() == 3);
    profiles.setCurrentIndex(2);
    fixture.Click(u"worldClimateGenerate"_s);
    INFO(fixture.GetStatus().toStdString());
    CHECK(fixture.GetStatus().contains(u"Kept your changes: 1 edited record"_s) == true);
    fixture.Click(u"worldEnvironmentApply"_s);
    const QJsonObject regenerated = GetCommitted(workspace);
    CHECK(GetRecord(regenerated, PRESETS, 0).value("temperature"_L1).toDouble() == EDITED_TEMPERATURE);
    CHECK(GetWorldClimateOwnership(regenerated, PRESETS, editedId) == WorldClimateOwnership::Override);
    CHECK(GetWorldClimateOwnership(regenerated, PRESETS, followingId) == WorldClimateOwnership::Generated);
    CHECK(GetRecord(regenerated, PRESETS, 1).value("temperature"_L1) !=
          GetRecord(generated, PRESETS, 1).value("temperature"_L1));
    CHECK(regenerated.value("revision"_L1).toInteger() == generated.value("revision"_L1).toInteger() + 1);

    // One undo step returns the earlier generation; redo returns the override.
    workspace.Undo();
    CHECK(GetCommitted(workspace) == generated);
    workspace.Redo();
    CHECK(GetCommitted(workspace) == regenerated);

    // Save and reopen keep the records, the override and the inputs.
    REQUIRE(workspace.Save() == true);
    {
        WorldWorkspace reopened;
        fixture.Open(reopened);
        const QJsonObject saved = GetCommitted(reopened);
        CHECK(saved == regenerated);
        CHECK(CookClimate(saved) == CookClimate(regenerated));
        CHECK(GetWorldClimateOwnership(saved, PRESETS, editedId) == WorldClimateOwnership::Override);
        CHECK(GetWorldClimateOwnership(saved, PRESETS, followingId) == WorldClimateOwnership::Generated);
        const WorldEnvironmentPanel& panel = Find<WorldEnvironmentPanel>(reopened, u"worldEnvironmentPanel"_s);
        CHECK(Find<QComboBox>(panel, u"worldClimateProfile"_s).currentIndex() == 2);
        // Regenerating the reopened World from its stored inputs changes nothing.
        Find<QPushButton>(panel, u"worldClimateGenerate"_s).click();
        CHECK(panel.GetDraft().toObject() == saved);
        CHECK(panel.HasPendingEdits() == false);
    }

    // Use Generated discards the override, and the record follows generation again.
    fixture.Click(u"worldClimatePresetUseGenerated"_s);
    const QJsonObject restored = fixture.GetPanel().GetDraft().toObject();
    CHECK(GetWorldClimateOwnership(restored, PRESETS, editedId) == WorldClimateOwnership::Generated);
    CHECK(GetRecord(restored, PRESETS, 0).value("temperature"_L1).toDouble() != EDITED_TEMPERATURE);
}

TEST_CASE("Regeneration keeps edited and removed regions as the author left them",
          "[editor][world][climate][climate-generation]")
{
    const ClimateWorkspace fixture;
    Find<QDoubleSpinBox>(fixture.GetPanel(), u"worldClimateContrast"_s).setValue(0.1);
    fixture.Click(u"worldClimateGenerate"_s);
    const QJsonObject generated = fixture.GetPanel().GetDraft().toObject();
    REQUIRE(generated.value(REGIONS).toArray().isEmpty() == false);
    const qint64 regionId = GetRecordId(GetRecord(generated, REGIONS, 0));

    QDoubleSpinBox& feather = Find<QDoubleSpinBox>(fixture.GetPanel(), u"worldEnvironmentRegionFeather"_s);
    const double editedFeather = feather.value() / 2;
    feather.setValue(editedFeather);
    const double storedFeather = feather.value();
    fixture.Click(u"worldClimateGenerate"_s);
    const QJsonObject regenerated = fixture.GetPanel().GetDraft().toObject();
    CHECK(GetRecord(regenerated, REGIONS, 0).value("feather"_L1).toDouble() == storedFeather);
    CHECK(GetWorldClimateOwnership(regenerated, REGIONS, regionId) == WorldClimateOwnership::Override);
    // The generated region stays available.
    CHECK(GetRecord(RestoreGeneratedRecord(regenerated, REGIONS, regionId), REGIONS, 0) ==
          GetRecord(generated, REGIONS, 0));

    // A removed region returns only on request.
    fixture.Click(u"worldEnvironmentRemoveRegion"_s);
    const qsizetype remaining = fixture.GetPanel().GetDraft().toObject().value(REGIONS).toArray().size();
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(fixture.GetPanel().GetDraft().toObject().value(REGIONS).toArray().size() == remaining);
    Find<QAbstractButton>(fixture.GetPanel(), u"worldClimateRestoreRemoved"_s).setChecked(true);
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(fixture.GetPanel().GetDraft().toObject().value(REGIONS).toArray().size() == remaining + 1);
}

TEST_CASE("A refused profile keeps the draft and names the limit and the repair",
          "[editor][world][climate][climate-generation]")
{
    const ClimateWorkspace fixture;
    WorldClimateGenerator& generator = Find<WorldClimateGenerator>(fixture.GetPanel(), u"worldClimateGenerator"_s);
    const QJsonObject profile = ListWorldClimateProfiles().first().Source;
    const auto writeProfile = [&fixture](const QJsonObject& source) {
        const QString path = QDir(fixture.Root).filePath(u"local.climateprofile.json"_s);
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(QJsonDocument(source).toJson()) > 0);
        return path;
    };

    // Too many states for the weather format once each region has its own presets.
    QJsonArray seasons = profile.value("seasons"_L1).toArray();
    for (qsizetype i = 0; i < seasons.size(); ++i)
    {
        QJsonObject season = seasons[i].toObject();
        const QJsonObject state = season.value("states"_L1).toArray()[0].toObject();
        QJsonArray states;
        for (int copy = 0; copy < 8; ++copy)
        {
            QJsonObject variant = state;
            variant.insert("name"_L1, QStringLiteral("State %1").arg(copy));
            variant.insert("share"_L1, 1);
            states.append(variant);
        }
        season.insert("states"_L1, states);
        seasons[i] = season;
    }
    QJsonObject crowded = profile;
    crowded.insert("name"_L1, u"Crowded"_s);
    crowded.insert("seasons"_L1, seasons);
    REQUIRE(generator.LoadProfile(writeProfile(crowded)) == true);
    Find<QDoubleSpinBox>(fixture.GetPanel(), u"worldClimateContrast"_s).setValue(0.1);
    fixture.Click(u"worldClimateGenerate"_s);
    INFO(fixture.GetStatus().toStdString());
    CHECK(fixture.GetPanel().GetDraft().isUndefined() == true);
    CHECK(fixture.GetStatus().contains(u"96"_s) == true);
    CHECK(fixture.GetStatus().contains(u"32"_s) == true);

    // The named repair works: without regions the same profile fits.
    Find<QSpinBox>(fixture.GetPanel(), u"worldClimateMaximumRegions"_s).setValue(0);
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(fixture.GetPanel().GetDraft().toObject().value(PRESETS).toArray().size() == 32);

    // A value outside the weather format's range is refused with its preset, range and stated value.
    const QJsonValue draft = fixture.GetPanel().GetDraft();
    const auto editFirstState = [&profile](QLatin1StringView key, double value) {
        QJsonArray edited = profile.value("seasons"_L1).toArray();
        QJsonObject season = edited[0].toObject();
        QJsonArray states = season.value("states"_L1).toArray();
        QJsonObject state = states[0].toObject();
        state.insert(key, value);
        states[0] = state;
        season.insert("states"_L1, states);
        edited[0] = season;
        QJsonObject source = profile;
        source.insert("seasons"_L1, edited);
        return source;
    };
    REQUIRE(generator.LoadProfile(writeProfile(editFirstState("temperature"_L1, 140))) == true);
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(fixture.GetStatus().contains(u"-100 to 100 °C"_s) == true);
    CHECK(fixture.GetStatus().contains(u"The profile states 140 °C"_s) == true);
    CHECK(fixture.GetPanel().GetDraft() == draft);

    // A value with no meaning is refused at load, with its property, and the choices stay.
    const int choices = Find<QComboBox>(fixture.GetPanel(), u"worldClimateProfile"_s).count();
    CHECK(generator.LoadProfile(writeProfile(editFirstState("share"_L1, 0))) == false);
    CHECK(fixture.GetStatus().contains(u"seasons[0].states[0].share"_s) == true);
    CHECK(Find<QComboBox>(fixture.GetPanel(), u"worldClimateProfile"_s).count() == choices);
    CHECK(fixture.GetPanel().GetDraft() == draft);
}

TEST_CASE("Generation beside an author's climate asks before it changes the default schedule",
          "[editor][world][climate][climate-generation]")
{
    const ClimateWorkspace fixture;
    const QJsonObject authored = tests::MakeGoldenWorldClimate();
    fixture.GetPanel().SetCommittedClimate(authored, true, true);
    QString question;
    AnswerNextDialog(QString{}, question);
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(question.contains(u"“Lowlands”"_s) == true);
    CHECK(question.contains(u"presets 4, schedules 3, regions 2"_s) == true);
    CHECK(fixture.GetPanel().GetDraft().toObject() == authored);

    AnswerNextDialog(u"worldClimateConfirmGenerate"_s, question);
    fixture.Click(u"worldClimateGenerate"_s);
    INFO(fixture.GetStatus().toStdString());
    const QJsonObject merged = fixture.GetPanel().GetDraft().toObject();
    CHECK(merged.value("defaultSchedule"_L1) != authored.value("defaultSchedule"_L1));
    CHECK(merged.value("domain"_L1) == authored.value("domain"_L1));
    for (const QLatin1StringView list : {PRESETS, SCHEDULES, REGIONS})
    {
        const QJsonArray before = authored.value(list).toArray();
        const QJsonArray after = merged.value(list).toArray();
        REQUIRE(after.size() >= before.size());
        for (qsizetype i = 0; i < before.size(); ++i)
        {
            CHECK(after[i] == before[i]);
            CHECK(GetWorldClimateOwnership(merged, list, GetRecordId(before[i].toObject())) ==
                  WorldClimateOwnership::Author);
        }
    }
    // A new record of the author's stays outside the generated ID range.
    fixture.Click(u"worldEnvironmentAddPreset"_s);
    CHECK(GetRecordId(fixture.GetPanel().GetDraft().toObject().value(PRESETS).toArray().last().toObject()) == 5);

    // The author's default schedule survives the next generation without another question.
    QComboBox& schedules = Find<QComboBox>(fixture.GetPanel(), u"worldEnvironmentDefaultSchedule"_s);
    schedules.setCurrentIndex(0);
    fixture.Click(u"worldClimateGenerate"_s);
    CHECK(fixture.GetStatus().contains(u"the default schedule"_s) == true);
    CHECK(fixture.GetPanel().GetDraft().toObject().value("defaultSchedule"_L1) == authored.value("defaultSchedule"_L1));
}

TEST_CASE("A terrain that cannot be read names its repair and leaves the draft unchanged",
          "[editor][world][climate][climate-generation]")
{
    QTemporaryDir directory;
    const QString path = directory.filePath(u"rotated.world.json"_s);
    WriteTerrainWorld(path);
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QJsonObject source = QJsonDocument::fromJson(file.readAll()).object();
    QJsonArray entities = source.value("entities"_L1).toArray();
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        QJsonObject entity = entities[i].toObject();
        QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(GetTerrainComponentId()) == true)
        {
            QJsonObject transform = components.value("transform"_L1).toObject();
            transform.insert("ry"_L1, 30);
            components.insert("transform"_L1, transform);
            entity.insert("components"_L1, components);
            entities[i] = entity;
        }
    }
    source.insert("entities"_L1, entities);
    WorldDocument world;
    MakeBuiltInWorld(world);
    QString error;
    const bool isLoaded = world.Load(QJsonDocument(source).toJson(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    const QList<WorldClimateTerrain> terrains = ListClimateTerrains(world);
    REQUIRE(terrains.size() == 1);
    content::procedural::EnvironmentFieldSet fields;
    CHECK(TryBuildClimateTerrainFields(world, terrains[0].Key, false, fields, error) == false);
    CHECK(error.contains(u"Set its rotation to 0°"_s) == true);
    CHECK(TryBuildClimateTerrainFields(world, u"gone"_s, false, fields, error) == false);
    CHECK(error.contains(u"Choose another terrain"_s) == true);
    CHECK(TryBuildClimateTerrainFields(world, {}, false, fields, error) == true);
    CHECK(fields.HasTerrain() == false);

    // Habitat planning reads the same terrain with its drainage.
    WorldDocument level;
    MakeBuiltInWorld(level);
    QTemporaryDir scratch;
    WriteTerrainWorld(level, scratch.filePath(u"level.world.json"_s));
    const QString terrain = ListClimateTerrains(level)[0].Key;
    REQUIRE(TryBuildClimateTerrainFields(level, terrain, false, fields, error) == true);
    CHECK(fields.HasDrainage() == false);
    REQUIRE(TryBuildClimateTerrainFields(level, terrain, true, fields, error) == true);
    CHECK(fields.HasDrainage() == true);
}

TEST_CASE("Terrains that share a name read as different choices", "[world][climate][climate-generation]")
{
    WorldDocument world;
    MakeBuiltInWorld(world);
    QTemporaryDir scratch;
    WriteTerrainWorld(world, scratch.filePath(u"level.world.json"_s));
    REQUIRE(ListClimateTerrains(world).size() == 1);
    CHECK(ListClimateTerrains(world)[0].ChoiceName == u"Terrain"_s);

    const QJsonObject recipe = world.Entity(ListClimateTerrains(world)[0].Key)
                                   .value("components"_L1)
                                   .toObject()
                                   .value(GetTerrainComponentId())
                                   .toObject();
    QString key;
    QString error;
    const bool isEdited = EditWorldTerrain(world, platform::GetSystemEntropySource(), {}, recipe, key, error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
    const QList<WorldClimateTerrain> terrains = ListClimateTerrains(world);
    REQUIRE(terrains.size() == 2);
    CHECK(terrains[0].ChoiceName == u"Terrain (%1)"_s.arg(terrains[0].Key));
    CHECK(terrains[1].ChoiceName == u"Terrain (%1)"_s.arg(terrains[1].Key));
    // A generation records the entity's own name.
    CHECK(terrains[1].Name == u"Terrain"_s);

    WorldClimateGenerator generator;
    generator.SetTerrains(terrains);
    const QComboBox& choices = Find<QComboBox>(generator, u"worldClimateTerrain"_s);
    CHECK(choices.findText(terrains[0].ChoiceName) >= 0);
    CHECK(choices.findText(terrains[1].ChoiceName) >= 0);
}

TEST_CASE("Two saved seasonal starts replay in standalone Play with the same placed objects",
          "[world][climate][weather-play][climate-generation]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    // The workspace refuses paths through a link, and macOS reaches its temporary folder through one.
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString relative = u"seasons.world.json"_s;
    const QString path = QDir(root).filePath(relative);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        path) == true);
    QString error;
    {
        WorldDocument world;
        REQUIRE(LoadSavedProjectWorld(root, relative, world, error) == true);
        WriteTerrainWorld(world, path);
    }
    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    const WorldEnvironmentPanel& panel = Find<WorldEnvironmentPanel>(workspace, u"worldEnvironmentPanel"_s);
    Find<QDoubleSpinBox>(panel, u"worldClimateContrast"_s).setValue(0.1);
    Find<QSpinBox>(panel, u"worldClimateSeasonTicks"_s).setValue(PLAY_SEASON_TICKS);
    Find<QSpinBox>(panel, u"worldClimateBlendTicks"_s).setValue(PLAY_BLEND_TICKS);
    QStringList arguments;
    for (const QString& season : {u"Winter"_s, u"Summer"_s})
    {
        QComboBox& seasons = Find<QComboBox>(panel, u"worldClimateSeason"_s);
        seasons.setCurrentIndex(seasons.findText(season));
        Find<QPushButton>(panel, u"worldClimateGenerate"_s).click();
        Find<QPushButton>(panel, u"worldEnvironmentApply"_s).click();
        INFO(Find<QLabel>(panel, u"worldEnvironmentStatus"_s).text().toStdString());
        REQUIRE(panel.HasPendingEdits() == false);
        REQUIRE(workspace.Save() == true);
        const QString snapshot = QDir(root).filePath(season + u".luplay"_s);
        const bool isPrepared = PrepareSavedPlayableWorld(root, relative, u"raster"_s, snapshot, error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        arguments.append(snapshot);
    }
    arguments.append(QString::number(PLAY_SEASON_TICKS));
    QProcess player;
    player.start(qEnvironmentVariable("LUDUS_SDK_CLIMATE_PLAYER", QStringLiteral(LUDUS_CLIMATE_PLAYER)), arguments);
    REQUIRE(player.waitForFinished() == true);
    INFO(player.readAllStandardError().toStdString());
    REQUIRE(player.exitStatus() == QProcess::NormalExit);
    REQUIRE(player.exitCode() == 0);
    const QByteArray receipt = player.readAllStandardOutput();
    INFO(receipt.toStdString());
    const QJsonObject report = QJsonDocument::fromJson(receipt).object();
    CHECK(report.value("placements"_L1).toInt() > 0);
    const QJsonArray starts = report.value("starts"_L1).toArray();
    REQUIRE(starts.size() == 2);
    const QJsonObject winter = starts[0].toObject();
    const QJsonObject summer = starts[1].toObject();
    CHECK(winter.value("region"_L1) == summer.value("region"_L1));
    CHECK(summer.value("revision"_L1).toInt() == winter.value("revision"_L1).toInt() + 1);
    CHECK(summer.value("startCelsius"_L1).toDouble() > winter.value("startCelsius"_L1).toDouble() + 5);
    CHECK(winter.value("largestStepCelsius"_L1).toDouble() < 1);
}

TEST_CASE("Generation inputs do not change what Play loads, and a damaged record is refused",
          "[editor][world][climate][climate-generation]")
{
    QJsonObject climate;
    QString summary;
    QString error;
    WorldClimateRequest request;
    request.Profile = ListWorldClimateProfiles().first().Source;
    REQUIRE(TryGenerateWorldClimate(QJsonValue::Undefined, request, {}, climate, summary, error) == true);
    QJsonObject plain = climate;
    plain.remove(CLIMATE_GENERATION);
    CHECK(CookClimate(climate) != QByteArray{});
    plain.insert("version"_L1, WORLD_CLIMATE_VERSION);
    CHECK(CookClimate(plain) == CookClimate(climate));

    // A version 1 climate with generation inputs, and the reverse, are refused with the repair.
    foundation::Array<foundation::uint8> bytes;
    QJsonObject mismatched = climate;
    mismatched.insert("version"_L1, WORLD_CLIMATE_VERSION);
    CHECK(TryCookWorldClimate(mismatched, bytes, error) == false);
    QJsonObject damaged = climate;
    QJsonObject generation = climate.value(CLIMATE_GENERATION).toObject();
    generation.insert("startSeason"_L1, 99);
    damaged.insert(CLIMATE_GENERATION, generation);
    CHECK(TryCookWorldClimate(damaged, bytes, error) == false);
    CHECK(error.contains(u"Generate the climate again"_s) == true);
}

TEST_CASE("Generation keeps the authored wind, and Reset Wind keeps the generated records",
          "[editor][world][climate][climate-generation][wind]")
{
    QString summary;
    QString error;
    WorldClimateRequest request;
    request.Profile = ListWorldClimateProfiles().first().Source;
    const QJsonObject authored = tests::MakeGoldenWorldClimate();
    const QJsonValue wind = authored.value(WORLD_CLIMATE_WIND);
    REQUIRE(wind.isObject() == true);
    QJsonObject climate;
    REQUIRE(TryGenerateWorldClimate(authored, request, {}, climate, summary, error) == true);
    CHECK(climate.value(WORLD_CLIMATE_WIND) == wind);
    CHECK(climate.contains(CLIMATE_GENERATION) == true);
    CHECK(climate.value("version"_L1).toInt() == WORLD_CLIMATE_EXTENDED_VERSION);

    // Regenerating keeps it too, and either member can go without the other.
    QJsonObject regenerated;
    REQUIRE(TryGenerateWorldClimate(climate, request, {}, regenerated, summary, error) == true);
    CHECK(regenerated.value(WORLD_CLIMATE_WIND) == wind);
    const QJsonObject calm = WithWorldClimateWind(climate, {});
    CHECK(calm.value(CLIMATE_GENERATION) == climate.value(CLIMATE_GENERATION));
    CHECK(calm.value("version"_L1).toInt() == WORLD_CLIMATE_EXTENDED_VERSION);
    CHECK(CookClimate(calm) != CookClimate(climate));
    QJsonObject owned = climate;
    owned.remove(CLIMATE_GENERATION);
    CHECK(CookClimate(owned) == CookClimate(climate));

    // Version 2 needs one of the two members.
    QJsonObject empty = calm;
    empty.remove(CLIMATE_GENERATION);
    foundation::Array<foundation::uint8> bytes;
    CHECK(TryCookWorldClimate(empty, bytes, error) == false);
    CHECK(error.contains(u"“wind” or “generation”"_s) == true);
}
} // namespace ludus::editor
