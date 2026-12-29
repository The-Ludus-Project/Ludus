// The Compare World tab: two saved environments previewed over the same viewpoint without changing the World, and a
// chosen starting state that Play loads. Properties stays hidden.
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/render_preview.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_document.h"
#include "internal/world_environment_comparison.h"
#include "internal/world_environment_comparison_panel.h"
#include "internal/world_environment_panel.h"
#include "internal/world_environment_session.h"
#include "internal/world_weather_start.h"
#include "internal/world_workspace.h"
#include "world_climate_fixture.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/rain.hpp>
#include <ludus/graphics/renderer/world_grid.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace weather = gameplay::weather;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

constexpr uint32 STORM = 4;
constexpr uint32 VALLEY = 7;
constexpr int STORM_TICK = 90;

template <typename WidgetType>
WidgetType& Find(const QWidget& parent, const QString& name)
{
    WidgetType* widgetOrNull = parent.findChild<WidgetType*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// A saved World with the golden climate, an Atmosphere and an Earth Sun whose day-night cycle runs.
struct ComparisonWorld final
{
    QTemporaryDir Directory;
    QString Root;
    QString Relative = u"valley.world.json"_s;
    QString Path;

    ComparisonWorld()
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        Path = QDir(Root).filePath(Relative);
        REQUIRE(
            QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        Path) == true);
        WorldDocument world;
        QString error;
        REQUIRE(LoadSavedProjectWorld(Root, Relative, world, error) == true);
        tests::SequentialEntropy sequence;
        const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
        QString atmosphere;
        QString sun;
        REQUIRE(CreateWorldObject(world, entropy, u"Atmosphere"_s, atmosphere, error) == true);
        REQUIRE(CreateWorldObject(world, entropy, u"Directional Light"_s, sun, error) == true);
        QJsonObject components = world.Entity(sun).value("components"_L1).toObject();
        QJsonObject light = components.value("light"_L1).toObject();
        light.insert(WORLD_CELESTIAL_ROLE, WORLD_CELESTIAL_DYNAMIC);
        light.insert(WORLD_CELESTIAL_DRIVER, WORLD_CELESTIAL_EARTH_SUN);
        light.insert(WORLD_CELESTIAL_LATITUDE, 45.0);
        light.insert(WORLD_DAY_NIGHT_CYCLE, true);
        components.insert("light"_L1, light);
        REQUIRE(world.Edit(sun, components, u"Earth Sun"_s, error) == true);
        QJsonObject skyComponents = world.Entity(atmosphere).value("components"_L1).toObject();
        QJsonObject sky = skyComponents.value("atmosphere"_L1).toObject();
        sky.insert("sun"_L1, sun);
        sky.insert("climateFog"_L1, true);
        sky.insert("localFog"_L1, 0.2);
        sky.insert("fogVolume"_L1, atmosphere);
        sky.insert("fogShelter"_L1, sun);
        skyComponents.insert("atmosphere"_L1, sky);
        REQUIRE(world.Edit(atmosphere, skyComponents, u"Bind Sun"_s, error) == true);
        REQUIRE(world.SetClimate(tests::MakeGoldenWorldClimate(), error) == true);
        QFile file(Path);
        const QByteArray bytes = world.Encode();
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    }
};

WorldEnvironmentState MakeState(const QJsonObject& world, uint32 preset, uint64 tick)
{
    weather::WeatherSimulation simulation;
    QString error;
    REQUIRE(TryMountWorldWeather(world, {}, simulation, error) == true);
    WorldEnvironmentState state;
    state.Name = u"Test"_s;
    state.UtcDays = 100.25;
    state.Weather = { .Tick = tick, .HeldPresetId = preset };
    state.Camera = { .EyeWorld = {0, 2, 6}, .TargetWorld = {0, 1, 0} };
    state.ClimateFingerprint = MakeClimateFingerprintText(simulation.GetClimate());
    return state;
}

const EnvironmentChannel& FindChannel(const QList<EnvironmentChannel>& channels, const QString& name)
{
    for (const EnvironmentChannel& channel : channels)
    {
        if (channel.Name == name)
        {
            return channel;
        }
    }
    FAIL("Missing channel " << name.toStdString());
    return channels.first();
}

/// Answer the starting-weather confirmation once it is shown.
void AnswerStartRemoval(bool shouldRemove)
{
    QTimer::singleShot(0, [shouldRemove]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            AnswerStartRemoval(shouldRemove);
            return;
        }
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            const bool isCancel = boxOrNull->standardButton(button) == QMessageBox::Cancel;
            if (isCancel != shouldRemove)
            {
                button->click();
                return;
            }
        }
    });
}
} // namespace

TEST_CASE("Switching off a fog light keeps the saved medium and dry shelter", "[editor][world][fog]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString relative = u"fog-window.world.json"_s;
    const QString path = project.filePath(relative);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/fog-window.world.json"),
                        path) == true);
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(root, relative, world, error) == true);
    QJsonObject components = world.Entity(u"light"_s).value("components"_L1).toObject();
    QJsonObject light = components.value("light"_L1).toObject();
    light.insert("enabled"_L1, false);
    components.insert("light"_L1, light);
    REQUIRE(world.Edit(u"light"_s, components, u"Switch off the shaft"_s, error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, world, scene, error) == true);
    const auto checkMedium = [](const graphics::renderer::FogDescription& fog) {
        CHECK(fog.LightRangeMetres == 0);
        CHECK(fog.HeightExtinctionPerMetre == 0.01F);
        CHECK(fog.LocalExtinctionPerMetre == 0.15F);
        CHECK(fog.Volume.HalfSizeWorld.Z > 0);
        CHECK(fog.Shelter.HalfSizeWorld.Z > 0);
    };
    checkMedium(scene.Atmosphere.Fog);
    QFile file(path);
    const QByteArray saved = world.Encode();
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(saved) == saved.size());
    file.close();
    const QString output = project.filePath(u"disabled.luplay"_s);
    REQUIRE(PrepareSavedPlayableWorld(root, relative, u"raster"_s, output, error) == true);
    QFile prepared(output);
    REQUIRE(prepared.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = prepared.readAll();
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                snapshot) == true);
    checkMedium(snapshot.Atmosphere.Fog);
}

TEST_CASE("Save the two-region rain trial project", "[.rain-project]")
{
    const QString path = qEnvironmentVariable("LUDUS_RAIN_PROJECT");
    REQUIRE(path.isEmpty() == false);
    const ComparisonWorld project;
    REQUIRE(QFile::copy(project.Path, path) == true);
}

TEST_CASE("Rain settings reject a reversed eave in place and undo as one edit", "[editor][world][rain]")
{
    const ComparisonWorld source;
    WorldWorkspace workspace;
    workspace.SetProject(source.Root, 1);
    REQUIRE(workspace.Open(source.Path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    const QJsonObject before = workspace.Document().Draft();
    bool hasRefused = false;
    QTimer::singleShot(0, &workspace, [&hasRefused]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QGroupBox& roof = Find<QGroupBox>(*dialogOrNull, u"rainRoof"_s);
        roof.setChecked(true);
        QDoubleSpinBox& east = Find<QDoubleSpinBox>(*dialogOrNull, u"rainEast"_s);
        QPushButton& apply = Find<QPushButton>(*dialogOrNull, u"rainApply"_s);
        Find<QSpinBox>(*dialogOrNull, u"rainParticles"_s).setValue(0);
        east.setValue(-3);
        apply.click();
        hasRefused = dialogOrNull->isVisible() == true &&
                     Find<QLabel>(*dialogOrNull, u"rainStatus"_s).text().contains(u"west"_s) == true;
        east.setValue(0);
        apply.click();
        if (dialogOrNull->isVisible() == true)
        {
            dialogOrNull->reject();
        }
    });
    Find<QPushButton>(workspace, u"worldRain"_s).click();
    REQUIRE(hasRefused == true);
    const QJsonObject accepted = workspace.Document().Draft();
    REQUIRE(accepted.contains(WORLD_RAIN) == true);
    const QJsonObject settings = accepted.value(WORLD_RAIN).toObject();
    CHECK(settings.value("particles"_L1).toInt(-1) == 0);
    QLabel& inspection = Find<QLabel>(workspace, u"worldEnvironmentInspection"_s);
    Find<QDoubleSpinBox>(workspace, u"worldEnvironmentInspectX"_s).setValue(-1);
    CHECK(inspection.text().contains(u"under roof"_s) == true);
    Find<QDoubleSpinBox>(workspace, u"worldEnvironmentInspectX"_s).setValue(0);
    CHECK(inspection.text().contains(u"Outdoor rain exposure"_s) == true);
    CHECK(settings.value("roof"_L1).toObject().value("east"_L1).toDouble(-1) == 0);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == before);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    WorldDocument reopened;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, reopened, error) == true);
    CHECK(reopened.Draft() == accepted);
}

TEST_CASE("Rain settings survive World validation and packaging", "[world][climate][rain]")
{
    const ComparisonWorld project;
    QFile file(project.Path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QJsonObject draft = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const QJsonObject roof{{"west"_L1, -5}, {"east"_L1, 0}, {"north"_L1, -4}, {"south"_L1, 3}, {"height"_L1, 3}};
    QJsonObject rain{{"groundY"_L1, 0}, {"particles"_L1, 0}, {"heightMap"_L1, false}, {"roof"_L1, roof}};
    draft.insert(WORLD_RAIN, rain);
    draft.insert(WORLD_WEATHER_START, MakeWorldWeatherStart({ .Tick = STORM_TICK, .HeldPresetId = STORM }));
    const QByteArray bytes = QJsonDocument(draft).toJson();
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    WorldDocument world;
    QString error;
    const bool isLoaded = LoadSavedProjectWorld(project.Root, project.Relative, world, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(project.Root, world, scene, error) == true);
    CHECK(scene.Rain.Wetness == 1);
    CHECK(scene.Rain.Intensity == 1);
    CHECK(scene.Rain.ParticleBudget == 0);
    const QString path = QDir(project.Root).filePath(u"rain.luplay"_s);
    const bool isPrepared = PrepareSavedPlayableWorld(project.Root, project.Relative, u"raster"_s, path, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    QFile package(path);
    REQUIRE(package.open(QIODevice::ReadOnly) == true);
    const QByteArray cooked = package.readAll();
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(cooked.constData()), static_cast<usize>(cooked.size())},
                snapshot) == true);
    weather::WeatherSimulation simulation;
    REQUIRE(first_person::TryMountPlayableWeather(snapshot, simulation) == weather::WeatherSimulationStatus::Success);
    CHECK(first_person::MakePlayableRain(snapshot.Rain, simulation) == scene.Rain);
    CHECK(weather::IsRainSheltered(snapshot.Rain.Shelter, {-1, 1, 0}) == true);
    CHECK(weather::IsRainSheltered(snapshot.Rain.Shelter, {0, 1, 0}) == false);
    rain.insert("groundY"_L1, 3);
    first_person::PlayableRain settings;
    REQUIRE(TryReadWorldRain(rain, settings, error) == false);
    CHECK(error.contains(u"height"_s) == true);
    rain.insert("groundY"_L1, 0);
    rain.insert("particles"_L1, 1025);
    CHECK(TryReadWorldRain(rain, settings, error) == false);
    rain.insert("particles"_L1, 1);
    rain.insert("porosity"_L1, 1.1);
    CHECK(TryReadWorldRain(rain, settings, error) == false);
}

TEST_CASE("An environment session reaches a tick the same way by playing, stepping and jumping",
          "[world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, world, error) == true);
    const WorldEnvironmentState state = MakeState(world.Draft(), 0, 10);
    WorldEnvironmentSession played;
    WorldEnvironmentSession jumped;
    REQUIRE(played.TryOpen(world.Draft(), state, error) == true);
    REQUIRE(jumped.TryOpen(world.Draft(), state, error) == true);
    CHECK(played.GetClimateProblem().isEmpty() == true);
    const PreviewEnvironment opened = played.MakeEnvironment();
    CHECK(opened.UtcDays == state.UtcDays);
    CHECK(foundation::math::Length(opened.CloudDisplacementWorld) > 0);
    played.Advance(300);
    REQUIRE(jumped.TryJumpTo(310, error) == true);
    CHECK(played.GetTick() == 310);
    CHECK(played.MakeEnvironment() == jumped.MakeEnvironment());
    // The day-night cycle moves the date with the ticks, as Play does.
    CHECK(
        played.GetUtcDays() ==
        Catch::Approx(state.UtcDays + 300.0 / 60 / content::scene_format::DEFAULT_PLAYABLE_DAY_SECONDS).epsilon(1e-12));
    REQUIRE(jumped.TryJumpTo(0, error) == true);
    CHECK(jumped.MakeEnvironment().CloudDisplacementWorld == foundation::math::Vector3d{});
    CHECK(jumped.TryJumpTo(weather::MAX_WEATHER_START_TICK + 1, error) == false);
    CHECK(jumped.GetTick() == 0);
    REQUIRE(played.TryReset(error) == true);
    CHECK(played.MakeEnvironment() == opened);
}

TEST_CASE("Compare separates mixed precipitation from retained snow with particles off", "[world][climate][snow]")
{
    const ComparisonWorld source;
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, world, error) == true);
    QJsonObject climate = world.Draft().value(WORLD_CLIMATE).toObject();
    QJsonArray presets = climate.value("presets"_L1).toArray();
    QJsonObject storm = presets[3].toObject();
    storm.insert("temperature"_L1, 0);
    presets[3] = storm;
    climate.insert("presets"_L1, presets);
    REQUIRE(world.SetClimate(climate, error) == true);
    REQUIRE(
        world.SetRain({{"groundY"_L1, 0}, {"particles"_L1, 0}, {"heightMap"_L1, false}, {"roof"_L1, QJsonValue::Null}},
                      error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(source.Root, world, scene, error) == true);
    WorldEnvironmentSession session;
    REQUIRE(session.TryOpen(world.Draft(), MakeState(world.Draft(), STORM, 0), error) == true);
    constexpr uint32 CHECKPOINT = 540;
    session.Advance(CHECKPOINT);
    const QList<EnvironmentChannel> channels = session.DescribeChannels(scene);
    CHECK(FindChannel(channels, u"Rain"_s).Value == u"20.00 mm/h"_s);
    CHECK(FindChannel(channels, u"Snowfall"_s).Value == u"20.00 mm/h"_s);
    CHECK(FindChannel(channels, u"Snowfall"_s).Support == EnvironmentChannelSupport::SimulatedOnly);
    CHECK(FindChannel(channels, u"Snow cover"_s).Value == u"5.00 %"_s);
    CHECK(FindChannel(channels, u"Snow cover"_s).Support == EnvironmentChannelSupport::Shown);
    const PreviewEnvironment played = session.MakeEnvironment();
    CHECK(played.Rain.SnowFraction == 0.5F);
    CHECK(played.Rain.SnowCover == Catch::Approx(0.05F));
    REQUIRE(session.TryReset(error) == true);
    CHECK(session.MakeEnvironment().Rain.SnowCover == 0);
    REQUIRE(session.TryJumpTo(CHECKPOINT, error) == true);
    CHECK(session.MakeEnvironment() == played);

    // Compare the entire save against a replay that has no views, including the fractional accumulation.
    namespace renderer = graphics::renderer;
    using Status = weather::WeatherSimulationStatus;
    weather::WeatherSimulation visible;
    weather::WeatherSimulation headless;
    REQUIRE(TryMountWorldWeather(world.Draft(), { .HeldPresetId = STORM }, visible, error) == true);
    REQUIRE(TryMountWorldWeather(world.Draft(),
                                 {
                                     .Tick = CHECKPOINT,
                                     .HeldPresetId = STORM,
                                 },
                                 headless,
                                 error) == true);
    foundation::StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events;
    foundation::StaticArray<renderer::WorldGridLine, renderer::MAX_RAIN_PARTICLES> lines;
    first_person::PlayableRain settings;
    settings.Shelter = {true, -2, -2, 0, 2, 3};
    usize written = 0;
    for (uint32 tick = 0; tick < CHECKPOINT; ++tick)
    {
        for (uint32 view = 0; view < tick % 3; ++view)
        {
            settings.ParticleBudget = view == 0 ? 64 : renderer::MAX_RAIN_PARTICLES;
            settings.ShouldSampleHeightMap = view == 0;
            const renderer::RainDescription rain = first_person::MakePlayableRain(settings, visible);
            const foundation::math::Vector3 eyeWorld{view == 0 ? -1.0F : 1.0F,
                                                     1,
                                                     static_cast<foundation::float32>(tick) / 60};
            written += renderer::BuildRainRibbons(rain, eyeWorld, {lines.GetData(), lines.GetSize()});
        }
        usize count = 0;
        REQUIRE(visible.TryAdvance(1, {events.GetData(), events.GetSize()}, count) == Status::Success);
    }
    CHECK(written > 0);
    foundation::Array<uint8> actual;
    foundation::Array<uint8> expected;
    REQUIRE(visible.TrySaveState(actual) == Status::Success);
    REQUIRE(headless.TrySaveState(expected) == Status::Success);
    CHECK(actual == expected);
}

TEST_CASE("A changed climate makes accumulated weather unavailable and names the repair",
          "[world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, world, error) == true);
    const WorldEnvironmentState state = MakeState(world.Draft(), STORM, STORM_TICK);
    RenderScene scene;
    REQUIRE(RenderScene::Load(source.Root, world, scene, error) == true);
    WorldEnvironmentSession session;
    REQUIRE(session.TryOpen(world.Draft(), state, error) == true);
    QList<EnvironmentChannel> channels = session.DescribeChannels(scene);
    CHECK(FindChannel(channels, u"Sun, Moon and sky"_s).Support == EnvironmentChannelSupport::Shown);
    CHECK(FindChannel(channels, u"Clouds"_s).Support == EnvironmentChannelSupport::Shown);
    CHECK(FindChannel(channels, u"Cloud movement"_s).Support == EnvironmentChannelSupport::Shown);
    CHECK(FindChannel(channels, u"Rain"_s).Support == EnvironmentChannelSupport::Shown);
    CHECK(FindChannel(channels, u"Rain"_s).Value == u"40.00 mm/h"_s);
    CHECK(FindChannel(channels, u"Wet surfaces"_s).Support == EnvironmentChannelSupport::Shown);

    // The ridge participates in the cloud map but excludes the point driving visual rain.
    constexpr uint32 RIDGE = 3;
    WorldEnvironmentState ridge = state;
    ridge.Weather.RegionId = RIDGE;
    REQUIRE(session.TryOpen(world.Draft(), ridge, error) == true);
    channels = session.DescribeChannels(scene);
    CHECK(FindChannel(channels, u"Clouds"_s).Support == EnvironmentChannelSupport::Shown);
    CHECK(FindChannel(channels, u"Rain"_s).Support == EnvironmentChannelSupport::SimulatedOnly);

    QJsonObject climate = world.Draft().value(WORLD_CLIMATE).toObject();
    QJsonArray presets = climate.value("presets"_L1).toArray();
    QJsonObject storm = presets[3].toObject();
    storm.insert("precipitation"_L1, 20.0);
    presets[3] = storm;
    climate.insert("presets"_L1, presets);
    REQUIRE(world.SetClimate(climate, error) == true);
    REQUIRE(session.TryOpen(world.Draft(), state, error) == true);
    CHECK(session.GetClimateProblem().contains(u"Update the state"_s) == true);
    CHECK(session.MakeEnvironment().HasWeather == true);
    CHECK(session.MakeEnvironment().CloudDisplacementWorld == foundation::math::Vector3d{});
    channels = session.DescribeChannels(scene);
    CHECK(FindChannel(channels, u"Rain"_s).Value == u"20.00 mm/h"_s);
    CHECK(FindChannel(channels, u"Cloud movement"_s).Support == EnvironmentChannelSupport::Unavailable);
    CHECK(FindChannel(channels, u"Cloud movement"_s).Value.isEmpty() == true);
}

TEST_CASE("A comparison round-trips and damaged members name their repair", "[world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, world, error) == true);
    WorldEnvironmentComparison comparison;
    CHECK(MakeWorldEnvironmentComparison(comparison).isUndefined() == true);
    comparison.States[1] = MakeState(world.Draft(), STORM, STORM_TICK);
    comparison.HasState[1] = true;
    comparison.Route = {comparison.States[1].Camera, comparison.States[1].Camera};
    comparison.Route[1].EyeWorld = {10, 2, 6};
    comparison.Route[1].TargetWorld = {10, 1, 0};
    const QJsonValue member = MakeWorldEnvironmentComparison(comparison);
    WorldEnvironmentComparison read;
    REQUIRE(TryReadWorldEnvironmentComparison(member, read, error) == true);
    CHECK(MakeWorldEnvironmentComparison(read) == member);
    CHECK(read.HasState[0] == false);
    CHECK(MeasureEnvironmentRoute(read.Route) == Catch::Approx(10));
    CHECK(EvaluateEnvironmentRoute(read.Route, 4).EyeWorld.X == Catch::Approx(4));
    CHECK(EvaluateEnvironmentRoute(read.Route, 40).EyeWorld.X == Catch::Approx(10));

    const usize history = world.GetHistory().GetCount();
    REQUIRE(world.SetEnvironmentComparison(comparison, error, "Save Comparison State") == true);
    CHECK(world.GetHistory().GetCount() == history + 1);
    QJsonObject damaged = member.toObject();
    damaged.insert("states"_L1, QJsonArray{QJsonValue::Null});
    QJsonObject candidate = world.Draft();
    candidate.insert(WORLD_ENVIRONMENT_COMPARISON, damaged);
    CHECK(world.Validate(candidate, error) == false);
    CHECK(error.contains(u"Remove the environment_comparison member"_s) == true);
    candidate = world.Draft();
    candidate.insert(WORLD_WEATHER_START, MakeWorldWeatherStart({ .Tick = 1, .HeldPresetId = 99 }));
    CHECK(world.Validate(candidate, error) == false);
    CHECK(error.contains(u"no longer has weather preset 99"_s) == true);
}

TEST_CASE("The Compare tab previews two saved states and leaves the World and view as they were",
          "[editor][world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldWorkspace workspace;
    workspace.SetProject(source.Root, 1);
    REQUIRE(workspace.Open(source.Path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    QTabWidget& tabs = Find<QTabWidget>(workspace, u"worldSidebarLists"_s);
    WorldEnvironmentComparisonPanel& panel =
        Find<WorldEnvironmentComparisonPanel>(workspace, u"worldEnvironmentComparison"_s);
    tabs.setCurrentWidget(&panel);
    RenderPreview& preview = workspace.GetRenderPreview();
    REQUIRE(QTest::qWaitFor([&preview]() { return preview.Scene().EarthLights.size() == 1; }) == true);
    const QByteArray loadedIdentity = preview.Scene().Identity;

    // Save a clear morning, then a storm seen from the same camera.
    Find<QLineEdit>(panel, u"comparisonName"_s).setText(u"Clear morning"_s);
    Find<QComboBox>(panel, u"comparisonPreset"_s).setCurrentText(u"Clear"_s);
    Find<QPushButton>(panel, u"comparisonSave"_s).click();
    Find<QPushButton>(panel, u"comparisonEditB"_s).click();
    Find<QLineEdit>(panel, u"comparisonName"_s).setText(u"Storm"_s);
    Find<QComboBox>(panel, u"comparisonPreset"_s).setCurrentText(u"Storm"_s);
    Find<QSpinBox>(panel, u"comparisonTick"_s).setValue(STORM_TICK);
    Find<QPushButton>(panel, u"comparisonUseOtherCamera"_s).click();
    Find<QPushButton>(panel, u"comparisonSave"_s).click();
    WorldEnvironmentComparison comparison;
    QString error;
    REQUIRE(TryReadWorldEnvironmentComparison(workspace.Document().Draft().value(WORLD_ENVIRONMENT_COMPARISON),
                                              comparison,
                                              error) == true);
    REQUIRE(comparison.HasState[0] == true);
    REQUIRE(comparison.HasState[1] == true);
    CHECK(MakeStartViewJson(comparison.States[0].Camera) == MakeStartViewJson(comparison.States[1].Camera));

    // The two edits reload the scene once the event loop runs. Wait for that reload, move the free camera away, then
    // record everything a preview must keep.
    REQUIRE(QTest::qWaitFor([&preview, &workspace, &loadedIdentity]() {
                return preview.Scene().Identity != loadedIdentity && workspace.CanSave() == true;
            }) == true);
    preview.Orbit(40, 10);
    const QJsonObject navigation = preview.Navigation();
    const foundation::math::Vector3d eyeWorld = preview.GetVisibleCameraSample().Pose.Position;
    const QByteArray saved = workspace.Document().Encode();
    const usize history = workspace.Document().GetHistory().GetCount();
    const QByteArray identity = preview.Scene().Identity;
    const auto collectKeys = [&preview]() {
        QStringList keys;
        for (const PreviewObject& object : preview.Scene().Objects)
        {
            keys.append(object.Id);
        }
        return keys;
    };
    const QStringList placementKeys = collectKeys();

    Find<QPushButton>(panel, u"comparisonShowA"_s).click();
    REQUIRE(preview.HasEnvironmentPreview() == true);
    CHECK(preview.IsViewHeld() == true);
    const foundation::math::Vector3d heldWorld = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(foundation::math::Length(heldWorld - comparison.States[0].Camera.EyeWorld) < 1e-3);
    const RenderScene clear = preview.MakeSequencePreviewScene();
    // Navigation is ignored while the view is held.
    preview.Orbit(25, 5);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == heldWorld);

    Find<QPushButton>(panel, u"comparisonShowB"_s).click();
    const RenderScene storm = preview.MakeSequencePreviewScene();
    CHECK(preview.GetVisibleCameraSample().Pose.Position == heldWorld);
    CHECK(clear.Atmosphere.Clouds.Weather.Coverage == Catch::Approx(0.1F).margin(0.01));
    CHECK(storm.Atmosphere.Clouds.Weather.Coverage == Catch::Approx(1.0F).margin(0.01));
    CHECK(storm.Atmosphere.Clouds.Weather.DisplacementXMetres != clear.Atmosphere.Clouds.Weather.DisplacementXMetres);
    CHECK(storm.Objects.size() == clear.Objects.size());
    // No project graph draws this offscreen viewport, so the table must not claim that the clouds are visible.
    const QTableWidget& table = Find<QTableWidget>(panel, u"comparisonChannels"_s);
    REQUIRE(table.rowCount() > 1);
    CHECK(table.item(0, 1)->text().startsWith(u"Not in this view"_s) == true);
    CHECK(Find<QLabel>(panel, u"comparisonReadout"_s).text().contains(u"project's render graph"_s) == true);

    // Step, jump, play, pause and reset.
    const WorldEnvironmentSession& session = panel.GetSession();
    Find<QSpinBox>(panel, u"comparisonStepTicks"_s).setValue(5);
    Find<QPushButton>(panel, u"comparisonStep"_s).click();
    CHECK(session.GetTick() == STORM_TICK + 5);
    Find<QSpinBox>(panel, u"comparisonJumpTick"_s).setValue(36000);
    Find<QPushButton>(panel, u"comparisonJump"_s).click();
    CHECK(session.GetTick() == 36000);
    CHECK(session.GetUtcDays() > comparison.States[1].UtcDays);
    QPushButton& play = Find<QPushButton>(panel, u"comparisonPlay"_s);
    play.click();
    REQUIRE(QTest::qWaitFor([&session]() { return session.GetTick() > 36000; }) == true);
    play.click();
    const uint64 pausedTick = session.GetTick();
    QTest::qWait(150);
    CHECK(session.GetTick() == pausedTick);
    Find<QPushButton>(panel, u"comparisonReset"_s).click();
    CHECK(session.GetTick() == STORM_TICK);
    CHECK(preview.MakeSequencePreviewScene().Atmosphere.Clouds.Weather.DisplacementXMetres ==
          storm.Atmosphere.Clouds.Weather.DisplacementXMetres);

    // Nothing above edited the World, its placement or the scene the viewport was given.
    CHECK(workspace.Document().Encode() == saved);
    CHECK(workspace.Document().GetHistory().GetCount() == history);
    CHECK(preview.Scene().Identity == identity);
    CHECK(collectKeys() == placementKeys);
    CHECK(preview.Navigation() == navigation);

    Find<QPushButton>(panel, u"comparisonLeave"_s).click();
    CHECK(session.IsOpen() == false);
    CHECK(preview.HasEnvironmentPreview() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == eyeWorld);
    CHECK(preview.Navigation() == navigation);
    CHECK(preview.MakeSequencePreviewScene().Atmosphere.Clouds.Weather.Coverage ==
          preview.Scene().Atmosphere.Clouds.Weather.Coverage);

    // Leaving the tab ends a preview as well.
    Find<QPushButton>(panel, u"comparisonShowB"_s).click();
    REQUIRE(preview.HasEnvironmentPreview() == true);
    tabs.setCurrentIndex(0);
    CHECK(preview.HasEnvironmentPreview() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == eyeWorld);
}

TEST_CASE("The Compare tab walks both states along one saved route", "[editor][world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldWorkspace workspace;
    workspace.SetProject(source.Root, 1);
    REQUIRE(workspace.Open(source.Path) == true);
    workspace.show();
    WorldEnvironmentComparisonPanel& panel =
        Find<WorldEnvironmentComparisonPanel>(workspace, u"worldEnvironmentComparison"_s);
    Find<QTabWidget>(workspace, u"worldSidebarLists"_s).setCurrentWidget(&panel);
    RenderPreview& preview = workspace.GetRenderPreview();
    Find<QPushButton>(panel, u"comparisonSave"_s).click();
    Find<QPushButton>(panel, u"comparisonEditB"_s).click();
    Find<QComboBox>(panel, u"comparisonPreset"_s).setCurrentText(u"Storm"_s);
    Find<QPushButton>(panel, u"comparisonSave"_s).click();
    Find<QPushButton>(panel, u"comparisonAddPoint"_s).click();
    const foundation::math::Vector3d firstWorld = preview.GetVisibleCameraSample().Pose.Position;
    preview.Pan(120, 0);
    const foundation::math::Vector3d secondWorld = preview.GetVisibleCameraSample().Pose.Position;
    REQUIRE(foundation::math::Length(secondWorld - firstWorld) > 0);
    Find<QPushButton>(panel, u"comparisonAddPoint"_s).click();

    Find<QPushButton>(panel, u"comparisonShowA"_s).click();
    Find<QCheckBox>(panel, u"comparisonFollowRoute"_s).setChecked(true);
    QSlider& position = Find<QSlider>(panel, u"comparisonRoutePosition"_s);
    position.setValue(position.maximum() / 2);
    const foundation::math::Vector3d midwayWorld = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(foundation::math::Length(midwayWorld - (firstWorld + secondWorld) * 0.5) < 1e-3);
    Find<QPushButton>(panel, u"comparisonShowB"_s).click();
    CHECK(preview.GetVisibleCameraSample().Pose.Position == midwayWorld);
    Find<QPushButton>(panel, u"comparisonLeave"_s).click();
    CHECK(preview.GetVisibleCameraSample().Pose.Position == secondWorld);
}

TEST_CASE("A chosen starting state is one undoable edit that Play loads", "[world][climate][comparison][weather-play]")
{
    const ComparisonWorld source;
    WorldWorkspace workspace;
    workspace.SetProject(source.Root, 1);
    REQUIRE(workspace.Open(source.Path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    WorldEnvironmentComparisonPanel& panel =
        Find<WorldEnvironmentComparisonPanel>(workspace, u"worldEnvironmentComparison"_s);
    Find<QTabWidget>(workspace, u"worldSidebarLists"_s).setCurrentWidget(&panel);
    Find<QComboBox>(panel, u"comparisonPreset"_s).setCurrentText(u"Storm"_s);
    Find<QSpinBox>(panel, u"comparisonTick"_s).setValue(STORM_TICK);
    Find<QPushButton>(panel, u"comparisonSave"_s).click();
    Find<QPushButton>(panel, u"comparisonShowA"_s).click();
    Find<QSpinBox>(panel, u"comparisonStepTicks"_s).setValue(60);
    Find<QPushButton>(panel, u"comparisonStep"_s).click();
    constexpr int START_TICK = STORM_TICK + 60;
    const float64 utcDays = panel.GetSession().GetUtcDays();
    const PreviewEnvironment previewed = panel.GetSession().MakeEnvironment();

    const QJsonObject before = workspace.Document().Draft();
    const usize history = workspace.Document().GetHistory().GetCount();
    Find<QPushButton>(panel, u"comparisonUseAsStart"_s).click();
    INFO(Find<QLabel>(panel, u"comparisonStatus"_s).text().toStdString());
    CHECK(workspace.Document().GetHistory().GetCount() == history + 1);
    const QJsonObject applied = workspace.Document().Draft();
    weather::WeatherStart start;
    QString error;
    REQUIRE(TryReadWorldWeatherStart(applied.value(WORLD_WEATHER_START), start, error) == true);
    CHECK(start == weather::WeatherStart{ .Tick = START_TICK, .HeldPresetId = STORM });
    CHECK(GetWorldEarthObserver(applied).value(WORLD_CELESTIAL_TIME).toDouble() == utcDays);
    CHECK(GetWorldEarthObserver(applied).value(WORLD_CELESTIAL_LATITUDE).toDouble() == 45.0);
    CHECK(applied.value("entities"_L1) == before.value("entities"_L1));
    workspace.Undo();
    CHECK(workspace.Document().Draft() == before);
    workspace.Redo();
    CHECK(workspace.Document().Draft() == applied);
    Find<QPushButton>(panel, u"comparisonLeave"_s).click();

    // The Edit viewport now opens in the chosen weather.
    RenderScene scene;
    REQUIRE(RenderScene::Load(source.Root, workspace.Document(), scene, error) == true);
    CHECK(scene.Atmosphere.Clouds.Weather.Coverage == Catch::Approx(1.0F).margin(0.01));
    CHECK(scene.Atmosphere.Clouds.Weather.DisplacementXMetres != 0);

    REQUIRE(workspace.Save() == true);
    const QString output = QDir(source.Root).filePath(u"valley.luplay"_s);
    const bool isPrepared = PrepareSavedPlayableWorld(source.Root, source.Relative, u"raster"_s, output, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    QFile file(output);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = file.readAll();
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                snapshot) == true);
    weather::WeatherSimulation simulation;
    REQUIRE(first_person::TryMountPlayableWeather(snapshot, simulation) == weather::WeatherSimulationStatus::Success);
    CHECK(simulation.GetTick() == START_TICK);
    CHECK(simulation.GetCloudDisplacementWorld() == previewed.CloudDisplacementWorld);
    // Reconstruct from the mounted climate, including its saved overrides and accumulated wind.
    first_person::PlayableClouds clouds;
    REQUIRE(first_person::TrySamplePlayableClouds(simulation, clouds) == true);
    REQUIRE(first_person::TryApplyPlayableClouds(clouds, simulation.GetCloudDisplacementWorld(), snapshot.Atmosphere) ==
            true);
    CHECK(snapshot.Atmosphere.Fog.ShouldUseClimate == true);
    CHECK(snapshot.Atmosphere.Fog.HeightExtinctionPerMetre == clouds.FogExtinctionPerMetre);
    CHECK(snapshot.Atmosphere.Fog.HeightExtinctionPerMetre == scene.Atmosphere.Fog.HeightExtinctionPerMetre);
    CHECK(snapshot.Atmosphere.Fog.ScaleHeightMetres == scene.Atmosphere.Fog.ScaleHeightMetres);
    CHECK(snapshot.Atmosphere.Fog.LocalExtinctionPerMetre == 0.2F);
    CHECK(snapshot.Atmosphere.Fog.Volume.HalfSizeWorld.X > 0);
    CHECK(snapshot.Atmosphere.Fog.Shelter.HalfSizeWorld.Y > 0);
    const graphics::renderer::CloudLayerWeather& edited = scene.Atmosphere.Clouds.Weather;
    const graphics::renderer::CloudLayerWeather& played = snapshot.Atmosphere.Clouds.Weather;
    CHECK(played.Map == edited.Map);
    CHECK(played.Erosion == edited.Erosion);
    CHECK(played.Erosion > 0);
    CHECK(played.DisplacementXMetres == edited.DisplacementXMetres);
    CHECK(played.DisplacementZMetres == edited.DisplacementZMetres);
    CHECK(snapshot.Earth.StartingUtcDays == utcDays);
    // A state that does not belong to the climate is refused, so a damaged file never starts in other weather.
    QByteArray damaged = bytes;
    const qsizetype state = damaged.indexOf("\"weatherStart\":{\"bytes\":\"");
    REQUIRE(state > 0);
    damaged[state + 30] = damaged[state + 30] == '0' ? '1' : '0';
    CHECK(first_person::DecodePlayableSnapshot(
              {reinterpret_cast<const uint8*>(damaged.constData()), static_cast<usize>(damaged.size())},
              snapshot) == false);

    QProcess player;
    player.start(qEnvironmentVariable("LUDUS_SDK_WEATHER_PLAYER", QStringLiteral(LUDUS_WEATHER_PLAYER)), {output});
    REQUIRE(player.waitForFinished() == true);
    INFO(player.readAllStandardError().toStdString());
    REQUIRE(player.exitStatus() == QProcess::NormalExit);
    REQUIRE(player.exitCode() == 0);
    const QJsonObject report =
        QJsonDocument::fromJson(player.readAllStandardOutput()).object().value("start"_L1).toObject();
    CHECK(report.value("tick"_L1).toInt() == START_TICK);
    CHECK(report.value("preset"_L1).toInt() == static_cast<int>(STORM));
    CHECK(report.value("precipitationUmPerHour"_L1).toInt() == 40000);
    CHECK(report.value("cloudTracer"_L1).toArray()[0].toDouble() ==
          Catch::Approx(previewed.CloudDisplacementWorld.X).epsilon(1e-9));

    Find<QPushButton>(panel, u"comparisonClearStart"_s).click();
    CHECK(workspace.Document().Draft().contains(WORLD_WEATHER_START) == false);
}

TEST_CASE("A climate that drops the starting preset asks before it removes the starting weather",
          "[editor][world][climate][comparison]")
{
    const ComparisonWorld source;
    WorldDocument prepared;
    QString error;
    REQUIRE(LoadSavedProjectWorld(source.Root, source.Relative, prepared, error) == true);
    WorldEnvironmentState state = MakeState(prepared.Draft(), STORM, STORM_TICK);
    state.Weather.RegionId = VALLEY;
    REQUIRE(prepared.SetEnvironmentStart(state, error) == true);
    CHECK(prepared.SetClimate(QJsonValue::Undefined, error) == false);
    {
        QFile file(source.Path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = prepared.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    WorldWorkspace workspace;
    workspace.SetProject(source.Root, 1);
    REQUIRE(workspace.Open(source.Path) == true);
    workspace.show();
    WorldEnvironmentPanel& environment = Find<WorldEnvironmentPanel>(workspace, u"worldEnvironmentPanel"_s);
    Find<QTabWidget>(workspace, u"worldSidebarLists"_s).setCurrentWidget(&environment);
    const QJsonObject before = workspace.Document().Draft();
    AnswerStartRemoval(false);
    Q_EMIT environment.ApplyRequested(QJsonValue::Undefined);
    CHECK(workspace.Document().Draft() == before);
    AnswerStartRemoval(true);
    Q_EMIT environment.ApplyRequested(QJsonValue::Undefined);
    CHECK(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    CHECK(workspace.Document().Draft().contains(WORLD_WEATHER_START) == false);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == before);
}
} // namespace ludus::editor
