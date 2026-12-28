#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
QByteArray ReadAsset(const QString& name)
{
    QByteArray bytes;
    QString error;
    const bool isRead = ReadBuiltInWorldAsset(name, bytes, error);
    INFO(error.toStdString());
    REQUIRE(isRead == true);
    return bytes;
}

WorldDocument MakeWorld(const QByteArray& schema)
{
    WorldDocument world;
    QString error;
    const bool isLoaded = world.LoadSchema(schema, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(world.New(error) == true);
    return world;
}

bool HasProperty(const QJsonObject& component, const QString& id)
{
    for (const QJsonValue property : component.value(QStringLiteral("properties")).toArray())
    {
        if (property.toObject().value(QStringLiteral("id")).toString() == id)
        {
            return true;
        }
    }
    return false;
}
} // namespace

TEST_CASE("The shipped preview binds only components and properties that the built-in schema declares",
          "[editor][world-bindings]")
{
    const QJsonObject descriptor = QJsonDocument::fromJson(ReadAsset(QStringLiteral("render.preview.json"))).object();
    const WorldDocument world = MakeWorld(ReadAsset(QStringLiteral("world.schema.json")));
    REQUIRE(world.HasBuiltInSchema() == true);
    CHECK(descriptor.value(QStringLiteral("schema")) == world.Schema().value(QStringLiteral("id")));
    qsizetype boundRoles = 0;
    for (QJsonObject::const_iterator role = descriptor.constBegin(); role != descriptor.constEnd(); ++role)
    {
        const QJsonObject binding = role.value().toObject();
        if (binding.isEmpty() == true)
        {
            continue;
        }
        ++boundRoles;
        const QString componentId = binding.value(QStringLiteral("component")).toString();
        INFO(role.key().toStdString() << " binds " << componentId.toStdString());
        const QJsonObject component = world.Component(componentId);
        CHECK(component.isEmpty() == false);
        const QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
        CHECK(properties.isEmpty() == false);
        for (const QJsonValue property : properties)
        {
            INFO("property " << property.toString().toStdString());
            CHECK(HasProperty(component, property.toString()) == true);
        }
    }
    CHECK(boundRoles > 0);
}

TEST_CASE("A project's own copy of the default schema loads with the shipped preview bindings",
          "[editor][world-bindings]")
{
    // The Editor extends only the exact bundled bytes, so any copy declares just the components in the file.
    const WorldDocument world = MakeWorld(ReadAsset(QStringLiteral("world.schema.json")) + '\n');
    REQUIRE(IsBuiltInWorld(world) == true);
    REQUIRE(world.HasBuiltInSchema() == false);
    const QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(root.path(), world, scene, error, false);
    INFO(error.toStdString());
    CHECK(isLoaded == true);
    CHECK(scene.LuminaireBinding.isEmpty() == false);
    CHECK(scene.AnalyticSurfaceBinding.isEmpty() == true);
}
} // namespace ludus::editor
