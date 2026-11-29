#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_coverage.h"
#include "internal/world_document.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
QJsonValue ParseJson(const char* text)
{
    return QJsonDocument::fromJson(QByteArray(text)).object().value(QStringLiteral("coverage"));
}

/// One coverage field ParseWorldCoverage rejects and a phrase its error must contain.
struct Rejection final
{
    const char* Json = "";
    const char* Problem = "";
};
constexpr foundation::usize REJECTION_COUNT = 12;

/// Schema defaults of one component, as the inspector's Add Component creates it.
QJsonObject GetDefaults(const WorldDocument& world, const QString& component)
{
    QJsonObject values;
    for (const QJsonValue value : world.Component(component).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        values.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    return values;
}
} // namespace

TEST_CASE("World coverage reads a mode and per-draw values by uniform field name", "[editor][world][coverage]")
{
    WorldCoverage coverage;
    QString error;
    REQUIRE(ParseWorldCoverage(ParseJson(R"({"coverage": {"mode": "masked", "values": {"Threshold": 0.25,
                                             "Material.tint": [1, 0.5, 0]}}})"),
                               coverage,
                               error) == true);
    CHECK(coverage.Mode == WorldCoverageMode::Masked);
    REQUIRE(coverage.Values.size() == 2);
    // Qt orders object members by key.
    CHECK(coverage.Values[0].Name == QStringLiteral("Material.tint"));
    CHECK(coverage.Values[0].Components == QVector<foundation::float32>{1, .5F, 0});
    CHECK(coverage.Values[1].Name == QStringLiteral("Threshold"));
    CHECK(coverage.Values[1].Components == QVector<foundation::float32>{.25F});
    WorldCoverage decoded;
    REQUIRE(ParseWorldCoverage(EncodeWorldCoverage(coverage), decoded, error) == true);
    CHECK(decoded == coverage);

    WorldCoverage opaque;
    REQUIRE(ParseWorldCoverage(ParseJson(R"({"coverage": {"mode": "opaque"}})"), opaque, error) == true);
    CHECK(opaque.Mode == WorldCoverageMode::Opaque);
    CHECK(opaque.Values.isEmpty() == true);

    // Each rejection names the member and its repair, and leaves the output unchanged.
    const foundation::StaticArray<Rejection, REJECTION_COUNT> rejected{{
        {R"({"coverage": "masked"})", "must be an object"},
        {R"({"coverage": {"mode": "cutout"}})", "“opaque” or “masked”"},
        {R"({"coverage": {"values": {}}})", "“opaque” or “masked”"},
        {R"({"coverage": {"mode": "masked", "threshold": 0}})", "unknown member “threshold”"},
        {R"({"coverage": {"mode": "masked", "values": [0]}})", "values must be an object"},
        {R"({"coverage": {"mode": "masked", "values": {"Threshold": "0"}}})", "finite number"},
        {R"({"coverage": {"mode": "masked", "values": {"Threshold": [1, 2, 3, 4, 5]}}})", "one to 4 numbers"},
        {R"({"coverage": {"mode": "masked", "values": {"Threshold": []}}})", "one to 4 numbers"},
        {R"({"coverage": {"mode": "masked", "values": {"Mask.Threshold.x": 0}}})", "not a uniform field name"},
        {R"({"coverage": {"mode": "masked", "values": {"2Threshold": 0}}})", "not a uniform field name"},
        {R"({"coverage": {"mode": "masked", "values": {"Thresh old": 0}}})", "not a uniform field name"},
        {R"({"coverage": {"mode": "masked", "values": {"Threshold": 1e39}}})", "finite number"},
    }};
    for (const Rejection& entry : rejected)
    {
        INFO(entry.Json);
        WorldCoverage unchanged = coverage;
        error.clear();
        CHECK(ParseWorldCoverage(ParseJson(entry.Json), unchanged, error) == false);
        CHECK(error.contains(QString::fromUtf8(entry.Problem)) == true);
        CHECK(unchanged == coverage);
    }
}

TEST_CASE("World renderables keep authored coverage through validation and preview extraction",
          "[editor][world][coverage]")
{
    QByteArray schema;
    QString error;
    INFO(error.toStdString());
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    QJsonObject renderable = GetDefaults(world, QStringLiteral("renderable"));
    renderable.insert(QStringLiteral("mesh"), QStringLiteral("mesh.cube"));
    QJsonObject components{{QStringLiteral("transform"), GetDefaults(world, QStringLiteral("transform"))},
                           {QStringLiteral("renderable"), renderable}};
    const QString name = QStringLiteral("Cutout");
    QString id;
    REQUIRE(world.CreateEntity(tests::MakeFixedEntropySource(), error, name, id, components) == true);

    renderable.insert(GetWorldCoverageKey(), ParseJson(R"({"coverage": {"mode": "cutout"}})"));
    components.insert(QStringLiteral("renderable"), renderable);
    const QJsonObject before = world.Draft();
    CHECK(world.Edit(id, components, name, error) == false);
    CHECK(error.contains(QStringLiteral("Coverage mode")) == true);
    CHECK(world.Draft() == before);

    renderable.insert(QStringLiteral("cutout"), true);
    renderable.remove(GetWorldCoverageKey());
    components.insert(QStringLiteral("renderable"), renderable);
    CHECK(world.Edit(id, components, name, error) == false);
    CHECK(error.contains(QStringLiteral("does not recognize")) == true);

    renderable.remove(QStringLiteral("cutout"));
    renderable.insert(GetWorldCoverageKey(),
                      ParseJson(R"({"coverage": {"mode": "masked", "values": {"Threshold": 0.5}}})"));
    components.insert(QStringLiteral("renderable"), renderable);
    REQUIRE(world.Edit(id, components, name, error) == true);

    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root.path(), world, scene, error, false) == true);
    const PreviewObject* objectOrNull = nullptr;
    for (const PreviewObject& object : scene.Objects)
    {
        objectOrNull = object.Id == id ? &object : objectOrNull;
    }
    REQUIRE(objectOrNull != nullptr);
    CHECK(objectOrNull->Coverage.Mode == WorldCoverageMode::Masked);
    REQUIRE(objectOrNull->Coverage.Values.size() == 1);
    CHECK(objectOrNull->Coverage.Values[0].Name == QStringLiteral("Threshold"));
    CHECK(objectOrNull->Coverage.Values[0].Components == QVector<foundation::float32>{.5F});
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id != id)
        {
            CHECK(object.Coverage == WorldCoverage{});
        }
    }

    // An edited value is a new scene, so the viewport prepares it again.
    renderable.insert(GetWorldCoverageKey(),
                      ParseJson(R"({"coverage": {"mode": "masked", "values": {"Threshold": 0.75}}})"));
    components.insert(QStringLiteral("renderable"), renderable);
    REQUIRE(world.Edit(id, components, name, error) == true);
    RenderScene edited;
    REQUIRE(RenderScene::Load(root.path(), world, edited, error, false) == true);
    CHECK(edited.Identity != scene.Identity);
}
} // namespace ludus::editor
