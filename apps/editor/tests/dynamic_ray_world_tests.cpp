#include "dynamic_replay.h"
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/graphics/rhi/device.h>
#include <ludus/runtime/resources/scene.h>

#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
TEST_CASE("Replay a saved mixed World through dynamic native ray publication", "[.][editor][rt3-world]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(project.path());
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    tests::SequentialEntropy sequence;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    for (const int x : {-6, -3, 0, 3})
    {
        QString cube;
        REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Cube"), cube, error) == true);
        QJsonObject components = document.Entity(cube).value(QStringLiteral("components")).toObject();
        QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        transform.insert(QStringLiteral("x"), x);
        transform.insert(QStringLiteral("y"), 0);
        transform.insert(QStringLiteral("z"), 0);
        components.insert(QStringLiteral("transform"), transform);
        REQUIRE(document.Edit(cube, components, QStringLiteral("Cube %1").arg(x), error) == true);
    }
    const QDir output(qEnvironmentVariable("LUDUS_RT3_DIRECTORY", root.path()));
    const auto save = [&](const QString& name, const QByteArray& bytes) {
        QFile file(output.filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    };
    save(QStringLiteral("dynamic.world.json"), document.Encode());
    QFile saved(output.filePath(QStringLiteral("dynamic.world.json")));
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.Load(saved.readAll(), error) == true);
    const QJsonObject camera = MakeStartViewJson({ .EyeWorld = {0, 0, 12} });
    QByteArray packet;
    QJsonObject manifest;
    RenderScene scene;
    const bool isCooked =
        ComposeCookedWorldScene(root.path(), world, &camera, nullptr, packet, manifest, error, &scene);
    INFO(error.toStdString());
    REQUIRE(isCooked == true);
    REQUIRE(scene.Definition != nullptr);
    save(QStringLiteral("scene.luscn"), packet);
    graphics::rhi::Shutdown();
    const foundation::int32 result = testing::RunDynamicReplay(scene.Definition.Get());
    if (result == 77)
    {
        SKIP("[capability-unavailable:inline-ray-queries] RT3 needs a native ray adapter");
    }
    REQUIRE(result == 0);
}
} // namespace ludus::editor
