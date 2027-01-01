// Metallic and Roughness of the built-in Renderable: World storage, composition, render-graph materials and projects
// that keep an older schema or descriptor. Also the shading normals those materials are judged on.

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using foundation::float32;
using foundation::usize;

namespace math = foundation::math;

constexpr float32 GLOSSY = 0.1F;
constexpr float32 MATTE = 0.9F;
constexpr float32 DEFAULT_ROUGHNESS = 0.5F;
/// Radius of the built-in Sphere, in metres.
constexpr float32 SPHERE_RADIUS = 0.5F;
/// Largest distance between a unit normal and the direction it is checked against.
constexpr float32 NORMAL_TOLERANCE = 1e-6F;
const QString RENDERABLE = QStringLiteral("renderable");
const QString METALLIC = QStringLiteral("metallic");
const QString ROUGHNESS = QStringLiteral("roughness");

QByteArray ReadBuiltIn(const QString& name)
{
    QByteArray bytes;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(name, bytes, error) == true);
    return bytes;
}

WorldDocument MakeWorld(const QByteArray& schema)
{
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    return world;
}

QString AddPreset(WorldDocument& inoutWorld, const QString& preset)
{
    QString key;
    QString error;
    tests::SequentialEntropy entropy;
    entropy.NextByte =
        static_cast<foundation::uint8>(inoutWorld.Draft().value(QStringLiteral("entities")).toArray().size() + 1);
    const bool isCreated =
        CreateWorldObject(inoutWorld, tests::MakeSequentialEntropySource(entropy), preset, key, error);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    return key;
}

/// Store a Renderable field; an undefined value removes it.
bool SetField(WorldDocument& inoutWorld,
              // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): entity key, then property id
              const QString& key,
              const QString& property,
              const QJsonValue& value,
              QString& outError)
{
    const QJsonObject entity = inoutWorld.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject values = components.value(RENDERABLE).toObject();
    values.insert(property, value);
    components.insert(RENDERABLE, values);
    return inoutWorld.Edit(key, components, entity.value(QStringLiteral("name")).toString(), outError);
}

void RequireField(WorldDocument& inoutWorld,
                  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): entity key, then property id
                  const QString& key,
                  const QString& property,
                  const QJsonValue& value)
{
    QString error;
    const bool isStored = SetField(inoutWorld, key, property, value, error);
    INFO(error.toStdString());
    REQUIRE(isStored == true);
}

RenderScene RequireScene(const QString& root, const WorldDocument& world, bool shouldComposeLighting)
{
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(root, world, scene, error, shouldComposeLighting);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}

const PreviewObject& FindObject(const RenderScene& scene, const QString& key)
{
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == key)
        {
            return object;
        }
    }
    FAIL("the scene has no object for the entity");
    return scene.Objects.front();
}

/// The composed material that the lit viewport, render graphs, captures and packaged Worlds read.
const PreviewSurface& FindComposedSurface(const RenderScene& scene, const QString& key)
{
    const PreviewObject& object = FindObject(scene, key);
    REQUIRE(object.Surface >= 0);
    return scene.Surfaces.at(object.Surface);
}

/// The geometry that the lit viewport, render graphs, captures and packaged Worlds draw for an entity.
const resources::SceneMesh& FindComposedMesh(const RenderScene& scene, const QString& key)
{
    REQUIRE(scene.Definition != nullptr);
    const PreviewObject& object = FindObject(scene, key);
    REQUIRE(object.Mesh >= 0);
    REQUIRE(static_cast<usize>(object.Mesh) < scene.Definition->Meshes.GetSize());
    return scene.Definition->Meshes[static_cast<usize>(object.Mesh)];
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).path()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("Metallic and Roughness of a placed mesh reach its lit and render-graph material",
          "[editor][world][render-authoring]")
{
    const QTemporaryDir root;
    WorldDocument world = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    const QString plane = AddPreset(world, QStringLiteral("Plane"));
    const QString sphere = AddPreset(world, QStringLiteral("Sphere"));
    AddPreset(world, QStringLiteral("Directional Light"));

    // Add World Preset writes both fields with the response primitives always had.
    const QJsonObject added =
        world.Entity(cube).value(QStringLiteral("components")).toObject().value(RENDERABLE).toObject();
    CHECK(added.value(METALLIC).toDouble(-1) == 0);
    CHECK(added.value(ROUGHNESS).toDouble() == Catch::Approx(DEFAULT_ROUGHNESS));

    RequireField(world, sphere, METALLIC, 1);
    RequireField(world, sphere, ROUGHNESS, static_cast<double>(GLOSSY));
    RequireField(world, plane, ROUGHNESS, static_cast<double>(MATTE));
    const RenderScene scene = RequireScene(root.path(), world, true);
    REQUIRE(scene.Lit == true);
    CHECK(FindComposedSurface(scene, cube).Metallic == 0);
    CHECK(FindComposedSurface(scene, cube).Roughness == DEFAULT_ROUGHNESS);
    CHECK(FindComposedSurface(scene, plane).Metallic == 0);
    CHECK(FindComposedSurface(scene, plane).Roughness == MATTE);
    CHECK(FindComposedSurface(scene, sphere).Metallic == 1);
    CHECK(FindComposedSurface(scene, sphere).Roughness == GLOSSY);

    RenderGraphExtraction extraction;
    QString error;
    const bool isExtracted = MakeRenderGraphExtraction(scene, {}, 1, extraction, error);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    const PreviewObject& object = FindObject(scene, sphere);
    CHECK(extraction.Materials.at(object.Surface).Metallic == 1);
    CHECK(extraction.Materials.at(object.Surface).Roughness == GLOSSY);
}

TEST_CASE("A graph that shades its own inputs reads a placed mesh's response in an unlit World",
          "[editor][world][render-graph][render-authoring]")
{
    const QTemporaryDir root;
    WorldDocument world = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString sphere = AddPreset(world, QStringLiteral("Sphere"));
    RequireField(world, sphere, METALLIC, 1);
    RequireField(world, sphere, ROUGHNESS, static_cast<double>(GLOSSY));
    const auto extract = [&]() {
        const RenderScene scene = RequireScene(root.path(), world, true);
        REQUIRE(scene.Lit == false);
        RenderGraphExtraction extraction;
        QString error;
        const bool isExtracted =
            MakeRenderGraphExtraction(scene, {}, 1, extraction, error, {}, RenderGraphMaterialSource::World);
        INFO(error.toStdString());
        REQUIRE(isExtracted == true);
        return extraction;
    };
    const RenderGraphExtraction authored = extract();
    REQUIRE(authored.Materials.size() == 2);
    CHECK(authored.Materials.back().Metallic == 1);
    CHECK(authored.Materials.back().Roughness == GLOSSY);

    // Without stored fields the object keeps the shared neutral material that older Worlds were drawn with.
    RequireField(world, sphere, METALLIC, QJsonValue(QJsonValue::Undefined));
    RequireField(world, sphere, ROUGHNESS, QJsonValue(QJsonValue::Undefined));
    CHECK(extract().Materials.size() == 1);
}

TEST_CASE("A World saved before Metallic and Roughness loads unmodified and composes the same scene",
          "[editor][world][render-authoring]")
{
    const QTemporaryDir root;
    WorldDocument world = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    AddPreset(world, QStringLiteral("Directional Light"));
    const RenderScene current = RequireScene(root.path(), world, true);
    RequireField(world, cube, METALLIC, QJsonValue(QJsonValue::Undefined));
    RequireField(world, cube, ROUGHNESS, QJsonValue(QJsonValue::Undefined));

    WorldDocument older = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    QString error;
    const bool isLoaded = older.Load(QJsonDocument(world.Draft()).toJson(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    CHECK(older.Dirty() == false);
    const QJsonObject values =
        older.Entity(cube).value(QStringLiteral("components")).toObject().value(RENDERABLE).toObject();
    CHECK(values.contains(METALLIC) == false);
    CHECK(values.contains(ROUGHNESS) == false);
    const RenderScene scene = RequireScene(root.path(), older, true);
    CHECK(FindComposedSurface(scene, cube).Metallic == FindComposedSurface(current, cube).Metallic);
    CHECK(FindComposedSurface(scene, cube).Roughness == FindComposedSurface(current, cube).Roughness);
    CHECK(FindComposedSurface(scene, cube).Roughness == DEFAULT_ROUGHNESS);
}

TEST_CASE("Metallic and Roughness outside their ranges are refused with the field and range",
          "[editor][world][render-authoring]")
{
    WorldDocument world = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    QString error;
    CHECK(SetField(world, cube, METALLIC, 2, error) == false);
    INFO(error.toStdString());
    CHECK(error.endsWith(QStringLiteral("Metallic: enter a number from 0 to 1.")) == true);
    error.clear();
    CHECK(SetField(world, cube, ROUGHNESS, 0, error) == false);
    CHECK(error.endsWith(QStringLiteral("Roughness: enter a number from 0.045 to 1.")) == true);
}

TEST_CASE("A project with an older schema copy or descriptor still draws its placed meshes",
          "[editor][world][render-authoring]")
{
    const QTemporaryDir root;
    const QByteArray schema = ReadBuiltIn(QStringLiteral("world.schema.json"));
    QJsonObject olderSchema = QJsonDocument::fromJson(schema).object();
    QJsonArray components = olderSchema.value(QStringLiteral("components")).toArray();
    for (qsizetype i = 0; i < components.size(); ++i)
    {
        QJsonObject component = components.at(i).toObject();
        if (component.value(QStringLiteral("id")).toString() != RENDERABLE)
        {
            continue;
        }
        QJsonArray kept;
        for (const QJsonValue property : component.value(QStringLiteral("properties")).toArray())
        {
            const QString id = property.toObject().value(QStringLiteral("id")).toString();
            if (id != METALLIC && id != ROUGHNESS)
            {
                kept.append(property);
            }
        }
        component.insert(QStringLiteral("properties"), kept);
        components.replace(i, component);
    }
    olderSchema.insert(QStringLiteral("components"), components);

    SECTION("an older schema copy with the bundled descriptor")
    {
        WorldDocument world = MakeWorld(QJsonDocument(olderSchema).toJson());
        const QString cube = AddPreset(world, QStringLiteral("Cube"));
        const RenderScene scene = RequireScene(root.path(), world, false);
        CHECK(FindObject(scene, cube).Roughness == DEFAULT_ROUGHNESS);
    }
    SECTION("a project descriptor that maps neither field")
    {
        QJsonObject descriptor = QJsonDocument::fromJson(ReadBuiltIn(QStringLiteral("render.preview.json"))).object();
        QJsonObject binding = descriptor.value(RENDERABLE).toObject();
        QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
        properties.remove(METALLIC);
        properties.remove(ROUGHNESS);
        binding.insert(QStringLiteral("properties"), properties);
        descriptor.insert(RENDERABLE, binding);
        const QDir authoring(root.filePath(QStringLiteral("authoring")));
        WriteFile(authoring.filePath(QStringLiteral("render.preview.json")), QJsonDocument(descriptor).toJson());
        for (const QJsonValue mesh : descriptor.value(QStringLiteral("meshes")).toArray())
        {
            const QString path = mesh.toObject().value(QStringLiteral("path")).toString();
            WriteFile(root.filePath(path), ReadBuiltIn(path));
        }
        WorldDocument world = MakeWorld(schema);
        const QString cube = AddPreset(world, QStringLiteral("Cube"));
        const RenderScene scene = RequireScene(root.path(), world, false);
        CHECK(FindObject(scene, cube).Roughness == DEFAULT_ROUGHNESS);
    }
}

TEST_CASE("The built-in Sphere composes smooth normals and flat-faced primitives keep face normals",
          "[editor][world][render-authoring]")
{
    const QTemporaryDir root;
    WorldDocument world = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString sphere = AddPreset(world, QStringLiteral("Sphere"));
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    const QString plane = AddPreset(world, QStringLiteral("Plane"));
    AddPreset(world, QStringLiteral("Directional Light"));
    const RenderScene scene = RequireScene(root.path(), world, true);

    // Every vertex, including the duplicated ones on the UV seam and at the poles, points away from the centre.
    const resources::SceneMesh& composed = FindComposedMesh(scene, sphere);
    REQUIRE(composed.Normals.GetSize() == composed.Positions.GetSize());
    usize poleCount = 0;
    usize seamCount = 0;
    for (usize i = 0; i < composed.Positions.GetSize(); ++i)
    {
        INFO("vertex " << i);
        const math::Vector3 expectedMesh = composed.Positions[i] / SPHERE_RADIUS;
        REQUIRE(math::Length(composed.Normals[i] - expectedMesh) <= NORMAL_TOLERANCE);
        REQUIRE(math::Length(composed.Normals[i]) == Catch::Approx(1.0F).margin(NORMAL_TOLERANCE));
        poleCount += composed.Positions[i].Y == SPHERE_RADIUS || composed.Positions[i].Y == -SPHERE_RADIUS ? 1 : 0;
        seamCount += composed.Texcoords[i].X == 0 || composed.Texcoords[i].X == 1 ? 1 : 0;
    }
    CHECK(poleCount > 2);
    CHECK(seamCount > 2);
    // Neighbouring triangles share their vertices, so shading continues across each edge.
    CHECK(composed.Positions.GetSize() < composed.Indices.GetSize());

    RenderGraphExtraction extraction;
    QString error;
    const bool isExtracted = MakeRenderGraphExtraction(scene, {}, 1, extraction, error);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    CHECK(extraction.Meshes.at(FindObject(scene, sphere).Mesh).Geometry.Normals == composed.Normals.GetData());

    for (const QString& key : {cube, plane})
    {
        const resources::SceneMesh& flat = FindComposedMesh(scene, key);
        REQUIRE(flat.Positions.GetSize() == flat.Indices.GetSize());
        for (usize corner = 0; corner < flat.Indices.GetSize(); ++corner)
        {
            REQUIRE(flat.Indices[corner] == corner);
            const usize first = corner - corner % 3;
            math::Vector3 faceMesh;
            REQUIRE(math::TryNormalize(math::Cross(flat.Positions[first + 1] - flat.Positions[first],
                                                   flat.Positions[first + 2] - flat.Positions[first]),
                                       faceMesh) == math::MathStatus::Success);
            CHECK(flat.Normals[corner] == faceMesh);
        }
    }

    // Views of an unlit World read the same normals from the authored mesh.
    WorldDocument unlit = MakeWorld(ReadBuiltIn(QStringLiteral("world.schema.json")));
    const QString unlitSphere = AddPreset(unlit, QStringLiteral("Sphere"));
    const RenderScene unlitScene = RequireScene(root.path(), unlit, true);
    REQUIRE(unlitScene.Lit == false);
    const PreviewMesh& authored = unlitScene.Meshes.at(FindObject(unlitScene, unlitSphere).Mesh);
    REQUIRE(authored.Normals.size() == authored.Positions.size());
    for (qsizetype i = 0; i < authored.Normals.size(); ++i)
    {
        REQUIRE(math::Length(authored.Normals[i] - authored.Positions[i] / SPHERE_RADIUS) <= NORMAL_TOLERANCE);
    }
}
} // namespace ludus::editor
