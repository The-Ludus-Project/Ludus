// Add World Preset > Kit Assembly: the shipped village added to an open World as ordinary, undoable entities.
#include "internal/builtin_world.h"
#include "internal/environment_pack_workflow.h"
#include "internal/kit_assembly.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QMenu>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
constexpr int SCENE_TIMEOUT_MILLISECONDS = 60'000;

/// A saved default World without entities.
QString WriteEmptyWorld(const QString& root)
{
    QByteArray schema;
    QString error;
    WorldDocument world;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const QString path = QDir(root).filePath(QStringLiteral("village.world.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    return path;
}

QJsonArray GetEntities(const WorldWorkspace& view)
{
    return view.Document().Draft().value(QStringLiteral("entities")).toArray();
}

/// Wait until the World's meshes and materials were cooked and validated.
void WaitUntilReady(WorldWorkspace& inoutView)
{
    REQUIRE(QTest::qWaitFor([&inoutView]() { return inoutView.CanSave(); }, SCENE_TIMEOUT_MILLISECONDS) == true);
}

/// Open the presets' Kit Assembly menu as a click would and return it.
QMenu& OpenKitMenu(WorldWorkspace& inoutView)
{
    QMenu* menuOrNull = inoutView.findChild<QMenu*>(QStringLiteral("worldKitAssemblies"));
    REQUIRE(menuOrNull != nullptr);
    Q_EMIT menuOrNull->aboutToShow();
    return *menuOrNull;
}
} // namespace

TEST_CASE("An installed kit assembly is added to a World as one undoable edit", "[editor][world][kit-assembly]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    // The workspace opens Worlds by canonical path; macOS temporary folders sit behind the /var link.
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = WriteEmptyWorld(root);
    WorldWorkspace view;
    view.SetProject(root, 1);
    REQUIRE(view.Open(path) == true);

    // Without a kit the menu says where to get one, and nothing can be added.
    const QMenu& empty = OpenKitMenu(view);
    REQUIRE(empty.actions().size() == 1);
    CHECK(empty.actions().front()->isEnabled() == false);
    CHECK(empty.actions().front()->text().contains(QStringLiteral("Environment Packs")) == true);
    CHECK(view.AddKitAssembly(QStringLiteral("valley")) == false);
    CHECK(GetEntities(view).isEmpty() == true);

    EnvironmentPackWorkflow workflow(nullptr, root, QStringLiteral(LUDUS_ENVIRONMENT_PACKS_DIR));
    REQUIRE(workflow.SetPackSelected(QStringLiteral("ludus.village"), true) == true);
    REQUIRE(workflow.InstallSelection() == true);
    QList<KitAssemblyChoice> choices;
    QString error;
    REQUIRE(TryListKitAssemblies(root, choices, error) == true);
    REQUIRE(choices.size() == 2);
    const QMenu& menu = OpenKitMenu(view);
    REQUIRE(menu.actions().size() == choices.size());
    CHECK(menu.actions().front()->text() == choices.front().Name);
    menu.actions().front()->trigger();
    const qsizetype added = GetEntities(view).size();
    CHECK(added > choices.size());
    CHECK(view.Dirty() == true);
    WaitUntilReady(view);

    // A second copy has its own identities, so both stay in one World.
    REQUIRE(view.AddKitAssembly(choices.front().Id) == true);
    CHECK(GetEntities(view).size() == 2 * added);
    WaitUntilReady(view);
    // Saving publishes the scene, so every mesh and material of the pieces must resolve in the project.
    REQUIRE(view.Save() == true);
    REQUIRE(QTest::qWaitFor([&view]() { return view.Dirty() == false; }, SCENE_TIMEOUT_MILLISECONDS) == true);
    WaitUntilReady(view);

    view.Undo();
    CHECK(GetEntities(view).size() == added);
    WaitUntilReady(view);
    view.Undo();
    CHECK(GetEntities(view).isEmpty() == true);
    view.StopPreview();
}
} // namespace ludus::editor::tests
