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

#include <ludus/content/environment_pack/construction_kit.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
namespace environment_pack = content::environment_pack;
namespace math = foundation::math;

constexpr int SCENE_TIMEOUT_MILLISECONDS = 60'000;

/// One piece that can rise along its -Z axis.
constexpr std::string_view RAMP_KIT = R"({
  "schema": 1, "id": "ramp",
  "connectors": [{"id": "road", "width_metres": 6, "clear_height_metres": 4.5}],
  "surfaces": [{"id": "stone", "material": "material/00000000-0000-4000-8000-000000000001"}],
  "pieces": [{
    "id": "road", "name": "Road", "role": "street",
    "bounds": {"minimum": [-3, -1, -4], "maximum": [3, 0, 4]},
    "grade_percent": {"minimum": -10, "maximum": 10},
    "access": [0, 0, 0],
    "sockets": [{"id": "end", "connector": "road", "position": [0, 0, -4], "facing_degrees": 180}],
    "parts": [{"mesh": "mesh/00000000-0000-4000-8000-000000000003", "surface": "stone", "collision": "solid"}]
  }]
})";
/// Rising pieces at several yaws, named like the entities a World adds beside them.
constexpr std::string_view RAMP_ASSEMBLY = R"({
  "schema": 1, "id": "ramps", "name": "Ramps",
  "placements": [
    {"id": "scene", "piece": "road", "position": [0, 0, 0], "grade_percent": 10},
    {"id": "sun", "piece": "road", "position": [20, 1, 0], "yaw_degrees": 90, "grade_percent": 10},
    {"id": "player", "piece": "road", "position": [0, 2, 20], "yaw_degrees": 215, "grade_percent": -7}
  ],
  "route": ["scene"]
})";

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

TEST_CASE("A World places turned, rising kit pieces where the kit solved them", "[editor][world][kit-assembly]")
{
    environment_pack::ConstructionKit kit{};
    environment_pack::KitAssembly assembly{};
    environment_pack::KitLayout layout{};
    environment_pack::PackFindings findings{};
    REQUIRE(TryReadConstructionKit(RAMP_KIT, kit, findings) == environment_pack::PackStatus::Success);
    REQUIRE(TryReadKitAssembly(RAMP_ASSEMBLY, assembly, findings) == environment_pack::PackStatus::Success);
    REQUIRE(PlaceKitAssembly(kit, assembly, layout, findings) == environment_pack::PackStatus::Success);
    foundation::Array<foundation::uint8> bytes;
    REQUIRE(TryWriteKitWorld(kit, assembly, layout, { .IdentitySeed = {}, .HasSun = true, .HasPlayer = true }, bytes) ==
            environment_pack::PackStatus::Success);

    // The document rejects duplicate IDs, so the Sun and the player need others than the placements of their names.
    QByteArray schema;
    QString error;
    WorldDocument world;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    const QByteArray encoded(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
    const bool isLoaded = world.Load(encoded, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);

    constexpr double TOLERANCE_METRES = 1.0e-5;
    const math::Vector3d cornersPiece[] = {{3, 0, -4}, {-3, -1, -4}, {3, -1, 4}};
    foundation::usize checked = 0;
    for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject renderable = value[QStringLiteral("components")][QStringLiteral("renderable")].toObject();
        if (renderable.isEmpty() == true)
        {
            continue;
        }
        REQUIRE(checked < layout.Pieces.GetSize());
        const environment_pack::KitPlacedPiece& placed = layout.Pieces[checked];
        const math::Affine3 pieceToWorld = WorldDocument::MakeSceneMeshToParent(renderable);
        for (const math::Vector3d& cornerPiece : cornersPiece)
        {
            const math::Vector3 actual = math::TransformPoint(pieceToWorld,
                                                              {static_cast<foundation::float32>(cornerPiece.X),
                                                               static_cast<foundation::float32>(cornerPiece.Y),
                                                               static_cast<foundation::float32>(cornerPiece.Z)});
            const math::Vector3d expected = TransformKitPoint(placed, cornerPiece);
            INFO("piece " << checked << " corner " << cornerPiece.X << ", " << cornerPiece.Y << ", " << cornerPiece.Z);
            CHECK(actual.X == Catch::Approx(expected.X).margin(TOLERANCE_METRES));
            CHECK(actual.Y == Catch::Approx(expected.Y).margin(TOLERANCE_METRES));
            CHECK(actual.Z == Catch::Approx(expected.Z).margin(TOLERANCE_METRES));
        }
        ++checked;
    }
    CHECK(checked == layout.Pieces.GetSize());
}
} // namespace ludus::editor::tests
