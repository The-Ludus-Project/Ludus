// A Generated Human in World: hair chosen per region, conflicts explained before they apply, locks kept, and the
// choices surviving undo, redo, save and reopen. Fitting the hair itself is covered by human_hair_tests.cpp.

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/world_document.h"
#include "internal/world_human.h"
#include "internal/world_human_cook.h"
#include "internal/world_human_panel.h"
#include "internal/world_workspace.h"
#include "render_dialog_fixture.h"
#include "viewport_fixture.h"

#include <ludus/foundation/base/core.h>

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QQuickWindow>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QWindow>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using content::procedural::HumanHairRegion;
using foundation::int32;
using foundation::uint32;
using foundation::usize;
using render_script_tests::OnNextModal;

/// The human's folder inside the project of these tests.
constexpr QLatin1StringView HUMAN_FOLDER("humans/neutral");
constexpr int32 CAPTURE_WIDTH_PIXELS = 1500;
constexpr int32 CAPTURE_HEIGHT_PIXELS = 950;

/// A project that holds a copy of the committed neutral adult.
struct HumanProject final
{
    HumanProject()
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/characters/neutral-human"));
        QDirIterator files(source.path(), QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext() == true)
        {
            const QString file = files.next();
            const QString copy = GetPath(source.relativeFilePath(file));
            REQUIRE(QDir().mkpath(QFileInfo(copy).path()) == true);
            REQUIRE(QFile::copy(file, copy) == true);
        }
    }
    [[nodiscard]] QString GetPath(const QString& file) const
    {
        return QDir(Root).filePath(HUMAN_FOLDER + u'/' + file);
    }
    QTemporaryDir Directory;
    QString Root;
};

[[nodiscard]] HumanHairLibrary LoadLibrary(const HumanProject& project)
{
    HumanHairLibrary library;
    QString error;
    const bool isLoaded = HumanHairLibrary::Load(project.Root, HUMAN_FOLDER, library, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return library;
}

[[nodiscard]] HumanRecipe MakeRecipe(const HumanProject& project)
{
    HumanRecipe recipe;
    QString error;
    const bool isMade = MakeInitialHumanRecipe(project.Root, HUMAN_FOLDER, recipe, error);
    INFO(error.toStdString());
    REQUIRE(isMade == true);
    return recipe;
}

[[nodiscard]] HumanHairPick& GetPick(HumanRecipe& inoutRecipe, HumanHairRegion region)
{
    return inoutRecipe.Hair[static_cast<usize>(region)];
}

/// The bob with every other region as a new human has it.
[[nodiscard]] HumanRecipe MakeBobRecipe(const HumanProject& project, bool isLocked)
{
    HumanRecipe recipe = LoadLibrary(project).WithStyle(MakeRecipe(project), HumanHairRegion::Scalp, u"bob"_s);
    GetPick(recipe, HumanHairRegion::Scalp).IsLocked = isLocked;
    return recipe;
}

[[nodiscard]] QStringList GetActions(const HumanHairProposal& proposal)
{
    QStringList actions;
    for (const HumanHairRepair& repair : proposal.Repairs)
    {
        actions.append(repair.Action);
    }
    return actions;
}

[[nodiscard]] WorldDocument MakeHumanWorld(const HumanRecipe& recipe, QString& outId)
{
    WorldDocument world;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    const bool hasSchema = world.LoadSchema(schema, error);
    INFO(error.toStdString());
    REQUIRE(hasSchema == true);
    REQUIRE(world.New(error) == true);
    const bool isCreated =
        CreateWorldObject(world, tests::MakeFixedEntropySource(), QStringLiteral("Generated Human"), outId, error);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    QJsonObject components = world.Entity(outId).value(u"components"_s).toObject();
    components.insert(GetGeneratedHumanComponentId(), MakeHumanComponent(recipe));
    const bool isEdited = world.Edit(outId, components, QStringLiteral("Mina"), error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
    return world;
}

[[nodiscard]] HumanRecipe ReadStored(const WorldDocument& world, const QString& id)
{
    return ReadHumanRecipe(
        world.Entity(id).value(u"components"_s).toObject().value(GetGeneratedHumanComponentId()).toObject());
}

void SetRecipe(WorldDocument& inoutWorld, const QString& id, const HumanRecipe& recipe)
{
    const QJsonObject entity = inoutWorld.Entity(id);
    QJsonObject components = entity.value(u"components"_s).toObject();
    components.insert(GetGeneratedHumanComponentId(), MakeHumanComponent(recipe));
    QString error;
    REQUIRE(inoutWorld.Edit(id, components, entity.value(u"name"_s).toString(), error) == true);
}

[[nodiscard]] RenderScene
LoadScene(const HumanProject& project, const WorldDocument& world, const WorldHumanCache& previous = {})
{
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(project.Root, world, scene, error, false, {}, {}, previous);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}

/// The human's drawn hair part of one mesh name, such as `Hair`.
[[nodiscard]] const PreviewObject* FindPartOrNull(const RenderScene& scene, const QString& slot)
{
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.IsHumanPart == true && scene.Meshes[object.Mesh].Id.endsWith(u':' + slot) == true)
        {
            return &object;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("A blocked hair style names the part in its way and never replaces a locked one", "[editor][world][human]")
{
    const HumanProject project;
    const HumanHairLibrary library = LoadLibrary(project);
    CHECK(library.GetStyles(HumanHairRegion::Scalp) == QStringList({u"cropped"_s, u"bob"_s}));
    CHECK(library.GetStyles(HumanHairRegion::FacialHair) == QStringList({u"short-beard"_s, u"full-beard"_s}));

    HumanRecipe locked = MakeBobRecipe(project, true);
    const HumanHairProposal beard = ProposeHumanStyle(library, locked, HumanHairRegion::FacialHair, u"full-beard"_s);
    CHECK(beard.Problem.contains(u"Bob"_s) == true);
    CHECK(beard.Problem.contains(u"locked"_s) == true);
    CHECK(beard.Note == u"blocked by Bob"_s);
    // The cook's own repair is the only offer: the other way on would replace the locked bob.
    REQUIRE(GetActions(beard) == QStringList({u"Use Short beard"_s}));
    HumanRecipe repaired = beard.Repairs.first().Recipe;
    CHECK(GetPick(repaired, HumanHairRegion::Scalp) == GetPick(locked, HumanHairRegion::Scalp));
    CHECK(GetPick(repaired, HumanHairRegion::FacialHair).Style == u"short-beard"_s);

    // An unlocked bob may give way, but only when that repair is chosen.
    const HumanRecipe unlocked = MakeBobRecipe(project, false);
    const HumanHairProposal either = ProposeHumanStyle(library, unlocked, HumanHairRegion::FacialHair, u"full-beard"_s);
    REQUIRE(GetActions(either) == QStringList({u"Use Short beard"_s, u"Change Hair to Cropped"_s}));
    HumanRecipe cropped = either.Repairs.last().Recipe;
    CHECK(GetPick(cropped, HumanHairRegion::Scalp).Style == u"cropped"_s);
    CHECK(GetPick(cropped, HumanHairRegion::FacialHair).Style == u"full-beard"_s);

    // Leaving a region bare is always possible.
    CHECK(ProposeHumanStyle(library, locked, HumanHairRegion::Brows, {}).Problem.isEmpty() == true);
}

TEST_CASE("A hairline that leaves a style without skin is explained first", "[editor][world][human]")
{
    const HumanProject project;
    const HumanHairLibrary library = LoadLibrary(project);
    const HumanHairProposal unlocked = ProposeHumanHairline(library, MakeBobRecipe(project, false), u"receding"_s);
    CHECK(unlocked.Problem.contains(u"temples"_s) == true);
    CHECK(GetActions(unlocked) == QStringList({u"Change Hair to Cropped"_s}));
    const HumanHairProposal locked = ProposeHumanHairline(library, MakeBobRecipe(project, true), u"receding"_s);
    CHECK(locked.Problem.isEmpty() == false);
    CHECK(locked.Repairs.isEmpty() == true);
}

TEST_CASE("Hair choices survive undo, redo, save and reopen", "[editor][world][human]")
{
    const HumanProject project;
    const HumanHairLibrary library = LoadLibrary(project);
    const HumanRecipe first = MakeRecipe(project);
    QString id;
    WorldDocument world = MakeHumanWorld(first, id);
    HumanRecipe second = MakeBobRecipe(project, true);
    GetPick(second, HumanHairRegion::Scalp).Dye = u"auburn"_s;
    SetRecipe(world, id, second);
    CHECK(MakeHumanComponent(ReadStored(world, id)) == MakeHumanComponent(second));

    REQUIRE(world.Undo() == true);
    CHECK(MakeHumanComponent(ReadStored(world, id)) == MakeHumanComponent(first));
    REQUIRE(world.Redo() == true);
    CHECK(MakeHumanComponent(ReadStored(world, id)) == MakeHumanComponent(second));

    const QByteArray bytes = world.Encode();
    WorldDocument reopened;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(reopened.LoadSchema(schema, error) == true);
    REQUIRE(reopened.Load(bytes, error) == true);
    HumanRecipe stored = ReadStored(reopened, id);
    CHECK(GetPick(stored, HumanHairRegion::Scalp).Style == u"bob"_s);
    CHECK(GetPick(stored, HumanHairRegion::Scalp).Dye == u"auburn"_s);
    CHECK(GetPick(stored, HumanHairRegion::Scalp).IsLocked == true);
}

TEST_CASE("A dye change reuses the cooked hair geometry", "[editor][world][human]")
{
    const HumanProject project;
    HumanRecipe recipe = MakeBobRecipe(project, false);
    QString id;
    WorldDocument world = MakeHumanWorld(recipe, id);
    const RenderScene before = LoadScene(project, world);
    REQUIRE(before.Humans.contains(id) == true);
    const PreviewObject* hairOrNull = FindPartOrNull(before, u"Hair"_s);
    REQUIRE(hairOrNull != nullptr);
    CHECK(hairOrNull->Id == id);
    CHECK(FindPartOrNull(before, u"Facial hair"_s) == nullptr);

    GetPick(recipe, HumanHairRegion::Scalp).Dye = u"grey"_s;
    SetRecipe(world, id, recipe);
    const RenderScene after = LoadScene(project, world, before.Humans);
    CHECK(GetExecutedHumanStages(*after.Humans.value(id)) == 1);
    const PreviewObject* dyedOrNull = FindPartOrNull(after, u"Hair"_s);
    REQUIRE(dyedOrNull != nullptr);
    CHECK(after.Meshes[dyedOrNull->Mesh].Positions == before.Meshes[hairOrNull->Mesh].Positions);
    CHECK(after.Identity != before.Identity);

    // Every drawn part has its own mesh identity, which render graphs use as the object's source.
    QSet<QString> meshes;
    qsizetype parts = 0;
    for (const PreviewObject& object : after.Objects)
    {
        if (object.IsHumanPart == true)
        {
            meshes.insert(after.Meshes[object.Mesh].Id);
            ++parts;
            // A drag or a Sequencer pose replaces the transform of every object with this Id at once.
            CHECK(object.Transform == dyedOrNull->Transform);
        }
    }
    CHECK(meshes.size() == parts);
    constexpr foundation::float32 SHOULDER_HEIGHT = 1.2F;
    for (const foundation::math::Vector3& position : after.Meshes[dyedOrNull->Mesh].Positions)
    {
        REQUIRE(position.Y > SHOULDER_HEIGHT);
    }
}

TEST_CASE("A hair library with a revision World cannot store is refused by name", "[editor][world][human]")
{
    const HumanProject project;
    QFile file(project.GetPath(u"hair.json"_s));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray authored = file.readAll();
    file.close();
    const QByteArray current = "\"file\": \"hair/bob.json\", \"region\": \"scalp\", \"revision\": 1";
    REQUIRE(authored.count(current) == 1);
    const auto load = [&](const QByteArray& revision, HumanHairLibrary& outLibrary, QString& outError) {
        QByteArray changed = authored;
        changed.replace(current, QByteArray(current).chopped(1) + revision);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(file.write(changed) == changed.size());
        file.close();
        return HumanHairLibrary::Load(project.Root, HUMAN_FOLDER, outLibrary, outError);
    };
    HumanHairLibrary library;
    QString error;
    REQUIRE(load("2147483647", library, error) == true);
    CHECK(library.WithStyle({}, HumanHairRegion::Scalp, u"bob"_s).Hair[0].FitRevision == INT32_MAX);
    CHECK(load("2147483648", library, error) == false);
    CAPTURE(error.toStdString());
    CHECK(error.contains(u"Bob"_s) == true);
    CHECK(error.contains(u"2147483648"_s) == true);
}

TEST_CASE("A human that cannot be cooked names the file to restore", "[editor][world][human]")
{
    const HumanProject project;
    QString id;
    const WorldDocument world = MakeHumanWorld(MakeBobRecipe(project, false), id);
    REQUIRE(QFile::remove(project.GetPath(u"hair/bob.json"_s)) == true);
    RenderScene scene;
    scene.Identity = "kept";
    QString error;
    CHECK(RenderScene::Load(project.Root, world, scene, error, false) == false);
    CAPTURE(error.toStdString());
    CHECK(error.contains(u"Mina"_s) == true);
    CHECK(error.contains(u"bob.json"_s) == true);
    CHECK(scene.Identity == "kept");
}

TEST_CASE("Play leaves a Generated Human out and says so", "[editor][world][human]")
{
    const HumanProject project;
    QString id;
    QString cubeId;
    QString error;
    WorldDocument world = MakeHumanWorld(MakeBobRecipe(project, false), id);
    tests::SequentialEntropy entropy;
    REQUIRE(
        CreateWorldObject(world, tests::MakeSequentialEntropySource(entropy), QStringLiteral("Cube"), cubeId, error) ==
        true);
    QString playerId;
    REQUIRE(CreateWorldObject(world,
                              tests::MakeSequentialEntropySource(entropy),
                              QStringLiteral("First Person Player"),
                              playerId,
                              error) == true);
    const QList<RasterPlayOmission> omissions = CollectRasterPlayOmissions(world);
    REQUIRE(omissions.size() == 1);
    CHECK(omissions.first().Entity == id);
    CHECK(omissions.first().ComponentLabel == u"Generated Human"_s);

    // The game does not read the human, so a missing file cannot stop it either.
    REQUIRE(QFile::remove(project.GetPath(u"hair.json"_s)) == true);
    const QString output = QDir(project.Root).filePath(u"mina.luplay"_s);
    const bool isPrepared = PreparePlayableWorld(project.Root,
                                                 u"mina.world.json"_s,
                                                 world,
                                                 QStringLiteral("raster"),
                                                 output,
                                                 nullptr,
                                                 error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    QFile file(output);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray bytes = file.readAll();
    CHECK(bytes.contains(QStringLiteral("human:").toUtf8()) == false);
    CHECK(bytes.contains(QByteArray("{\"entity\":\"") + cubeId.toUtf8()) == true);
    CHECK(bytes.contains(QByteArray("{\"entity\":\"") + id.toUtf8()) == false);
}

TEST_CASE("Properties asks before a hair conflict changes anything", "[editor][world][human]")
{
    const HumanProject project;
    QString id;
    const WorldDocument world = MakeHumanWorld(MakeRecipe(project), id);
    const QString path = QDir(project.Root).filePath(u"mina.world.json"_s);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();

    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(path) == true);
    REQUIRE(workspace.SelectEntity(id) == true);
    workspace.resize(CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS);
    workspace.show();

    const auto getPanel = [&workspace]() -> WorldHumanPanel& {
        WorldHumanPanel* panelOrNull = workspace.findChild<WorldHumanPanel*>();
        REQUIRE(panelOrNull != nullptr);
        return *panelOrNull;
    };
    const auto getStored = [&getPanel](HumanHairRegion region) {
        HumanRecipe recipe = ReadHumanRecipe(getPanel().GetHuman());
        return GetPick(recipe, region);
    };
    // Choose a list entry as a click or the Return key does.
    const auto choose = [&getPanel](const QString& name, const QString& entry) {
        QComboBox* choiceOrNull = getPanel().findChild<QComboBox*>(name);
        REQUIRE(choiceOrNull != nullptr);
        const int32 index = choiceOrNull->findData(entry);
        REQUIRE(index >= 0);
        choiceOrNull->setCurrentIndex(index);
        Q_EMIT choiceOrNull->activated(index);
    };
    const auto waitIdle = [&workspace]() {
        REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave(); }) == true);
    };
    waitIdle();

    choose(u"humanStyleHair"_s, u"bob"_s);
    REQUIRE(QTest::qWaitFor([&]() { return getStored(HumanHairRegion::Scalp).Style == u"bob"_s; }) == true);
    waitIdle();
    QToolButton* lockOrNull = getPanel().findChild<QToolButton*>(u"humanLockHair"_s);
    REQUIRE(lockOrNull != nullptr);
    lockOrNull->click();
    REQUIRE(QTest::qWaitFor([&]() { return getStored(HumanHairRegion::Scalp).IsLocked == true; }) == true);
    waitIdle();

    // Cancel is the default and leaves the World and the list as they were.
    bool isAsked = false;
    choose(u"humanStyleBeard"_s, u"full-beard"_s);
    OnNextModal<QMessageBox>(workspace, [&isAsked](QMessageBox& inoutBox) {
        isAsked = true;
        CHECK(inoutBox.text().contains(u"Bob"_s) == true);
        CHECK(inoutBox.defaultButton() == inoutBox.button(QMessageBox::Cancel));
        inoutBox.reject();
    });
    REQUIRE(QTest::qWaitFor([&isAsked]() { return isAsked; }) == true);
    CHECK(getStored(HumanHairRegion::FacialHair).Style.isEmpty() == true);
    CHECK(getPanel().findChild<QComboBox*>(u"humanStyleBeard"_s)->currentData().toString().isEmpty() == true);

    const QString captures = qEnvironmentVariable("LUDUS_HUMAN_CAPTURE");
    isAsked = false;
    choose(u"humanStyleBeard"_s, u"full-beard"_s);
    OnNextModal<QMessageBox>(workspace, [&isAsked, &captures](QMessageBox& inoutBox) {
        isAsked = true;
        if (captures.isEmpty() == false)
        {
            CHECK(inoutBox.grab().save(QDir(captures).filePath(u"conflict.png"_s)) == true);
        }
        QAbstractButton* repairOrNull = inoutBox.findChild<QAbstractButton*>(u"humanRepair0"_s);
        REQUIRE(repairOrNull != nullptr);
        CHECK(repairOrNull->text() == u"Use Short beard"_s);
        repairOrNull->click();
    });
    REQUIRE(QTest::qWaitFor([&]() { return getStored(HumanHairRegion::FacialHair).Style == u"short-beard"_s; }) ==
            true);
    CHECK(isAsked == true);
    CHECK(getStored(HumanHairRegion::Scalp).Style == u"bob"_s);
    CHECK(getStored(HumanHairRegion::Scalp).IsLocked == true);
    waitIdle();
    if (captures.isEmpty() == false)
    {
        CHECK(getPanel().grab().save(QDir(captures).filePath(u"panel.png"_s)) == true);
        CHECK(workspace.grab().save(QDir(captures).filePath(u"workspace.png"_s)) == true);
    }

    // The accepted repair is one undo step.
    workspace.Undo();
    waitIdle();
    CHECK(getStored(HumanHairRegion::FacialHair).Style.isEmpty() == true);
    CHECK(getStored(HumanHairRegion::Scalp).Style == u"bob"_s);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("A generated human draws in the World viewport and follows its dye", "[editor][world][human][world-graph]")
{
#    if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#    endif
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("[capability-unavailable:surface-presentation] Requires a native rendered World viewport.");
    }
    /// The first frame compiles the project graph's shaders.
    constexpr int32 COLD_GRAPH_WAIT_MILLISECONDS = 120000;
    constexpr int32 QUIET_MILLISECONDS = 500;
    constexpr int32 MINIMUM_HAIR_PIXELS = 500;
    constexpr int32 MINIMUM_REDDENING = 10;
    constexpr int32 MAXIMUM_HAIR_RED = 160;
    constexpr foundation::float64 SUN_INTENSITY = 4;
    const HumanProject project;
    QString id;
    HumanRecipe recipe = MakeBobRecipe(project, true);
    WorldDocument world = MakeHumanWorld(recipe, id);
    QString sun;
    QString error;
    tests::SequentialEntropy entropy;
    REQUIRE(CreateWorldObject(world, tests::MakeSequentialEntropySource(entropy), u"Directional Light"_s, sun, error) ==
            true);
    QJsonObject components = world.Entity(sun).value(u"components"_s).toObject();
    QJsonObject light = components.value(u"light"_s).toObject();
    light.insert(u"intensity"_s, SUN_INTENSITY);
    components.insert(u"light"_s, light);
    REQUIRE(world.Edit(sun, components, u"Sun"_s, error) == true);
    const QString path = QDir(project.Root).filePath(u"mina.world.json"_s);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();

    RendererWorkspace renderer({});
    WorldWorkspace workspace({}, nullptr);
    workspace.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&workspace.GetRenderPreview());
    renderer.EnableWorldRendering();
    renderer.SetProject(project.Root, 1);
    workspace.resize(CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS);
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(path) == true);
    REQUIRE(workspace.SelectEntity(id) == true);
    workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    const auto wait = [&renderer](const auto& predicate) {
        return QTest::qWaitFor(
            [&renderer, &predicate]() {
                renderer.ServicePreview();
                return predicate();
            },
            COLD_GRAPH_WAIT_MILLISECONDS);
    };
    const auto readFrame = [&]() -> QImage {
        foundation::uint64 frames = viewport.PresentedFrames();
        QElapsedTimer quiet;
        quiet.start();
        const bool isSettled = wait([&]() {
            const RenderGraphPreview* graphOrNull = renderer.GetPreviewOrNull();
            if (workspace.CanSave() == false || viewport.PresentedFrames() != frames || graphOrNull == nullptr ||
                graphOrNull->GetTargetSize() != viewport.GetDrawableSize() || graphOrNull->HasPendingWork() == true)
            {
                frames = viewport.PresentedFrames();
                quiet.start();
            }
            return quiet.elapsed() >= QUIET_MILLISECONDS;
        });
        REQUIRE(isSettled == true);
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == u"LudusGpuViewport"_s && window->isExposed() == true)
            {
                return static_cast<QQuickWindow*>(window)->grabWindow();
            }
        }
        return {};
    };
    REQUIRE(wait([&]() { return viewport.PresentedFrames() > 0 && workspace.CanSave(); }) == true);
    // Look at the head: the mannequin stands on the origin and faces +Z.
    QJsonObject view = renderOrNull->Preview().Navigation();
    view.remove(u"navigationVersion"_s);
    view.insert(u"x"_s, 0);
    view.insert(u"y"_s, 1.58);
    view.insert(u"z"_s, 0);
    view.insert(u"yaw"_s, 25);
    view.insert(u"pitch"_s, 5);
    view.insert(u"radius"_s, 0.2);
    view.insert(u"zoom"_s, 3);
    renderOrNull->Preview().RestoreNavigation(view);
    const QImage before = readFrame();
    REQUIRE(before.isNull() == false);

    WorldHumanPanel* panelOrNull = workspace.findChild<WorldHumanPanel*>();
    REQUIRE(panelOrNull != nullptr);
    QComboBox* dyeOrNull = panelOrNull->findChild<QComboBox*>(u"humanDyeHair"_s);
    REQUIRE(dyeOrNull != nullptr);
    const QByteArray shownIdentity = renderOrNull->Preview().Scene().Identity;
    const int32 index = dyeOrNull->findData(u"auburn"_s);
    REQUIRE(index >= 0);
    dyeOrNull->setCurrentIndex(index);
    Q_EMIT dyeOrNull->activated(index);
    REQUIRE(wait([&]() {
                HumanRecipe stored = ReadStored(workspace.Document(), id);
                return GetPick(stored, HumanHairRegion::Scalp).Dye == u"auburn"_s;
            }) == true);
    // The human cooks in the background; the previous view stays until then.
    REQUIRE(wait([&]() { return renderOrNull->Preview().Scene().Identity != shownIdentity; }) == true);
    const QImage after = readFrame();
    REQUIRE(after.size() == before.size());
    int32 changed = 0;
    for (int32 y = 0; y < after.height(); ++y)
    {
        for (int32 x = 0; x < after.width(); ++x)
        {
            // Auburn hair is dark red; the bright selection outline does not count.
            const QRgb old = before.pixel(x, y);
            const QRgb dyed = after.pixel(x, y);
            const int32 redder = (qRed(dyed) - qBlue(dyed)) - (qRed(old) - qBlue(old));
            changed += redder >= MINIMUM_REDDENING && qRed(dyed) <= MAXIMUM_HAIR_RED ? 1 : 0;
        }
    }
    CHECK(changed >= MINIMUM_HAIR_PIXELS);
    const QString captures = qEnvironmentVariable("LUDUS_HUMAN_CAPTURE");
    if (captures.isEmpty() == false)
    {
        CHECK(before.save(QDir(captures).filePath(u"viewport-before.png"_s)) == true);
        CHECK(after.save(QDir(captures).filePath(u"viewport-after.png"_s)) == true);
        CHECK(workspace.grab().save(QDir(captures).filePath(u"native-workspace.png"_s)) == true);
    }
}
#endif
} // namespace ludus::editor
