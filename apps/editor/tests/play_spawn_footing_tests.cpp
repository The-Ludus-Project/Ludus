// Set Up Play's spawn check: whether the built-in player can stand at a First Person Player, the repairs it finds,
// and the World edits that apply them.

#include "internal/builtin_world.h"
#include "internal/play_spawn_footing.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/platform/entropy.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QTemporaryDir>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;
using StartStatus = gameplay::traversal::WalkingController::StartStatus;

/// A standing eye height in metres: the player's 1.75 m box rests on a floor at y = 0.
constexpr float64 STANDING_EYE_METRES = 1.6;
/// Half the width of the Static Collider floor, which spans x and z in [-FLOOR_HALF, FLOOR_HALF].
constexpr float32 FLOOR_HALF_METRES = 5;
/// The x position of the Static Collider wall plane, inside the floor.
constexpr float32 WALL_X_METRES = 3;
constexpr float32 WALL_HEIGHT_METRES = 4;
/// The visible deck without Static Collider, beyond the floor's +x edge.
constexpr float32 DECK_NEAR_X_METRES = 6;
constexpr float32 DECK_FAR_X_METRES = 10;
/// A spawn above the deck, 2 m past the floor edge.
constexpr float64 DECK_SPAWN_X_METRES = 7;
/// An eye this low puts the player's box through the floor.
constexpr float64 SUNK_EYE_METRES = 0.5;
/// How far a standing eye may sit above the floor after a repair drops it: the walk's contact skin.
constexpr float64 STANDING_MARGIN_METRES = 0.01;

void AddQuad(PreviewMesh& inoutMesh,
             math::Vector3 firstWorld,
             math::Vector3 secondWorld,
             math::Vector3 thirdWorld,
             math::Vector3 fourthWorld)
{
    const uint32 first = static_cast<uint32>(inoutMesh.Positions.size());
    inoutMesh.Positions.append({firstWorld, secondWorld, thirdWorld, fourthWorld});
    inoutMesh.Indices.append({first, first + 1, first + 2, first + 2, first + 1, first + 3});
}

void AddObject(RenderScene& inoutScene, const QString& id, const PreviewMesh& mesh, bool isCollider)
{
    PreviewObject object;
    object.Id = id;
    object.Mesh = static_cast<int32>(inoutScene.Meshes.size());
    object.Transform = math::ToAffine3(math::TransformTRS{});
    inoutScene.Meshes.push_back(mesh);
    inoutScene.Objects.push_back(object);
    if (isCollider == true)
    {
        inoutScene.StaticColliderEntityIds.insert(id);
    }
}

/// A Static Collider floor and wall, and a visible deck without Static Collider beyond the floor's edge.
RenderScene MakeRoomScene()
{
    RenderScene scene;
    PreviewMesh floor;
    AddQuad(floor,
            {-FLOOR_HALF_METRES, 0, -FLOOR_HALF_METRES},
            {-FLOOR_HALF_METRES, 0, FLOOR_HALF_METRES},
            {FLOOR_HALF_METRES, 0, -FLOOR_HALF_METRES},
            {FLOOR_HALF_METRES, 0, FLOOR_HALF_METRES});
    AddObject(scene, QStringLiteral("floor"), floor, true);
    PreviewMesh wall;
    AddQuad(wall,
            {WALL_X_METRES, 0, -FLOOR_HALF_METRES},
            {WALL_X_METRES, 0, FLOOR_HALF_METRES},
            {WALL_X_METRES, WALL_HEIGHT_METRES, -FLOOR_HALF_METRES},
            {WALL_X_METRES, WALL_HEIGHT_METRES, FLOOR_HALF_METRES});
    AddObject(scene, QStringLiteral("wall"), wall, true);
    PreviewMesh deck;
    AddQuad(deck,
            {DECK_NEAR_X_METRES, 0, -FLOOR_HALF_METRES},
            {DECK_NEAR_X_METRES, 0, FLOOR_HALF_METRES},
            {DECK_FAR_X_METRES, 0, -FLOOR_HALF_METRES},
            {DECK_FAR_X_METRES, 0, FLOOR_HALF_METRES});
    AddObject(scene, QStringLiteral("deck"), deck, false);
    return scene;
}

QJsonObject GetTransform(const WorldDocument& world, const QString& entity)
{
    return world.Entity(entity)
        .value(QStringLiteral("components"))
        .toObject()
        .value(QStringLiteral("transform"))
        .toObject();
}

/// The repaired eye stands clear on a floor: checking it again finds no problem, and it is within the search.
void CheckRepairStands(const RenderScene& scene, const SpawnFooting& footing)
{
    REQUIRE(footing.HasClearEye == true);
    CHECK(CheckSpawnFooting(scene, footing.ClearEyeWorld).Problem == SpawnFootingProblem::None);
    CHECK(footing.ClearEyeWorld.Y == Catch::Approx(STANDING_EYE_METRES).margin(STANDING_MARGIN_METRES));
    CHECK(footing.ClearEyeDistanceMetres > 0);
}
} // namespace

TEST_CASE("Spawn footing accepts a clear spawn standing on a Static Collider floor", "[editor][play][play-start]")
{
    const RenderScene scene = MakeRoomScene();
    const SpawnFooting footing = CheckSpawnFooting(scene, {0, STANDING_EYE_METRES, 0});
    CHECK(footing.Problem == SpawnFootingProblem::None);
    CHECK(footing.Collision == StartStatus::Ready);
    CHECK(footing.HasClearEye == false);
    // A spawn well above the floor is fine too: the player drops onto it.
    CHECK(CheckSpawnFooting(scene, {0, STANDING_EYE_METRES + static_cast<float64>(WALL_HEIGHT_METRES), 0}).Problem ==
          SpawnFootingProblem::None);
}

TEST_CASE("Spawn footing finds the nearest clear place for a spawn in a wall or through the floor",
          "[editor][play][play-start]")
{
    const RenderScene scene = MakeRoomScene();
    const SpawnFooting wall = CheckSpawnFooting(scene, {static_cast<float64>(WALL_X_METRES), STANDING_EYE_METRES, 0});
    CHECK(wall.Problem == SpawnFootingProblem::Obstructed);
    CHECK(wall.Collision == StartStatus::SpawnObstructed);
    CheckRepairStands(scene, wall);
    // The nearest clear place is one search step beside the wall, not across the room.
    CHECK(wall.ClearEyeDistanceMetres < 1);

    const SpawnFooting sunk = CheckSpawnFooting(scene, {0, SUNK_EYE_METRES, 0});
    CHECK(sunk.Problem == SpawnFootingProblem::Obstructed);
    CheckRepairStands(scene, sunk);
    // Lifting it out of the floor keeps it where it was horizontally.
    CHECK(sunk.ClearEyeWorld.X == Catch::Approx(0));
    CHECK(sunk.ClearEyeWorld.Z == Catch::Approx(0));
}

TEST_CASE("Spawn footing offers the visible surface below a spawn with no floor", "[editor][play][play-start]")
{
    const RenderScene scene = MakeRoomScene();
    const SpawnFooting deck = CheckSpawnFooting(scene, {DECK_SPAWN_X_METRES, STANDING_EYE_METRES, 0});
    CHECK(deck.Problem == SpawnFootingProblem::NoFloor);
    CHECK(deck.Collision == StartStatus::Ready);
    CHECK(deck.FloorObjectId == QStringLiteral("deck"));
    // The Static Collider floor between the wall and the edge is within reach.
    CheckRepairStands(scene, deck);
    CHECK(deck.ClearEyeWorld.X > static_cast<float64>(WALL_X_METRES));
    // The box is wider than the edge it overhangs, so the repaired spawn may stand on the floor past its edge.
    CHECK(deck.ClearEyeWorld.X < static_cast<float64>(DECK_NEAR_X_METRES));

    // Past the deck there is nothing visible below and no floor within reach.
    constexpr float64 BEYOND_X_METRES =
        static_cast<float64>(DECK_FAR_X_METRES) + SPAWN_FOOTING_SEARCH_RADIUS_METRES + 1;
    const SpawnFooting beyond = CheckSpawnFooting(scene, {BEYOND_X_METRES, STANDING_EYE_METRES, 0});
    CHECK(beyond.Problem == SpawnFootingProblem::NoFloor);
    CHECK(beyond.FloorObjectId.isEmpty() == true);
    CHECK(beyond.HasClearEye == false);
}

TEST_CASE("Spawn footing reports a World without Static Collider and what could become the floor",
          "[editor][play][play-start]")
{
    RenderScene scene = MakeRoomScene();
    scene.StaticColliderEntityIds.clear();
    const SpawnFooting footing = CheckSpawnFooting(scene, {0, STANDING_EYE_METRES, 0});
    CHECK(footing.Problem == SpawnFootingProblem::NoColliders);
    CHECK(footing.Collision == StartStatus::NoGeometry);
    CHECK(footing.FloorObjectId == QStringLiteral("floor"));
    CHECK(footing.HasClearEye == false);

    constexpr float64 FAR_METRES = 1e9;
    const SpawnFooting far = CheckSpawnFooting(MakeRoomScene(), {FAR_METRES, STANDING_EYE_METRES, 0});
    CHECK(far.Problem == SpawnFootingProblem::CollisionUnavailable);
    CHECK(far.Collision == StartStatus::SpawnOutOfRange);
}

TEST_CASE("Spawn repairs move the player or make a surface solid as undoable World edits", "[editor][world][play]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid() == true);
    QByteArray schema;
    QString error;
    WorldDocument authored;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(authored.LoadSchema(schema, error) == true);
    REQUIRE(authored.New(error) == true);
    const identity::EntropySource entropy = platform::GetSystemEntropySource();
    QString spawn;
    QString floor;
    REQUIRE(CreateWorldObject(authored, entropy, QStringLiteral("First Person Player"), spawn, error) == true);
    REQUIRE(CreateWorldObject(authored, entropy, QStringLiteral("Plane"), floor, error) == true);
    // The workspace opens Worlds by canonical path; macOS temporary folders sit behind the /var link.
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("room.world.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = authored.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    WorldWorkspace view;
    view.SetProject(root, 1);
    REQUIRE(view.Open(path) == true);

    constexpr math::Vector3d MOVED_EYE_WORLD{1.25, STANDING_EYE_METRES, -2.5};
    REQUIRE(view.MovePlayerSpawn(spawn, MOVED_EYE_WORLD) == true);
    CHECK(view.GetSelectedEntity() == spawn);
    CHECK(view.Dirty() == true);
    const QJsonObject transform = GetTransform(view.Document(), spawn);
    CHECK(transform.value(QStringLiteral("x")).toDouble() == Catch::Approx(MOVED_EYE_WORLD.X));
    CHECK(transform.value(QStringLiteral("y")).toDouble() == Catch::Approx(MOVED_EYE_WORLD.Y));
    CHECK(transform.value(QStringLiteral("z")).toDouble() == Catch::Approx(MOVED_EYE_WORLD.Z));
    view.Undo();
    CHECK(GetTransform(view.Document(), spawn) == GetTransform(authored, spawn));
    // Only a First Person Player moves; the saved file is never written by a repair.
    CHECK(view.MovePlayerSpawn(floor, MOVED_EYE_WORLD) == false);

    REQUIRE(GetWorldStaticColliderEntityIds(view.Document()).contains(floor) == false);
    REQUIRE(view.MakeEntitySolid(floor) == true);
    CHECK(GetWorldStaticColliderEntityIds(view.Document()).contains(floor) == true);
    // A surface that already has Static Collider, and the player itself, are refused without an edit.
    CHECK(view.MakeEntitySolid(floor) == false);
    CHECK(view.MakeEntitySolid(spawn) == false);
    view.Undo();
    CHECK(GetWorldStaticColliderEntityIds(view.Document()).contains(floor) == false);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll() == bytes);
    view.StopPreview();
}
} // namespace ludus::editor::tests
