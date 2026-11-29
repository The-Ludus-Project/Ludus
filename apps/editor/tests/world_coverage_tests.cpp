#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_coverage.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTest>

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
/// Deadline for an opened World to finish loading.
constexpr foundation::int32 SETTLE_TIMEOUT_MILLISECONDS = 15000;

/// Create a cube renderable whose renderable component adds the given coverage JSON (none when empty).
QString CreateCube(WorldDocument& inoutWorld, const QString& name, const char* coverageJson)
{
    QJsonObject renderable = GetDefaults(inoutWorld, QStringLiteral("renderable"));
    renderable.insert(QStringLiteral("mesh"), QStringLiteral("mesh.cube"));
    if (QByteArray(coverageJson).isEmpty() == false)
    {
        renderable.insert(GetWorldCoverageKey(), ParseJson(coverageJson));
    }
    const QJsonObject components{{QStringLiteral("transform"), GetDefaults(inoutWorld, QStringLiteral("transform"))},
                                 {QStringLiteral("renderable"), renderable}};
    // Each cube needs its own entity UUID.
    static tests::SequentialEntropy entropy;
    QString id;
    QString error;
    const bool isCreated =
        inoutWorld.CreateEntity(tests::MakeSequentialEntropySource(entropy), error, name, id, components);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    return id;
}

/// Coverage stored in an entity's renderable, or an empty value.
QJsonValue GetStoredCoverage(const WorldDocument& world, const QString& id)
{
    return world.Entity(id)
        .value(QStringLiteral("components"))
        .toObject()
        .value(QStringLiteral("renderable"))
        .toObject()
        .value(GetWorldCoverageKey());
}

/// The two uniform fields a masked graph with a tint reads.
QVector<RenderGraphUniformField> MakeMaskFields()
{
    return {{ .Schema = QStringLiteral("Mask"), .Id = QStringLiteral("Threshold"), .ValueOffset = 0, .Components = 1 },
            { .Schema = QStringLiteral("Material"), .Id = QStringLiteral("tint"), .ValueOffset = 1, .Components = 3 }};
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

TEST_CASE("Add values completes per-draw values in one World edit and keeps authored ones", "[editor][world][coverage]")
{
    WorldCoverage coverage;
    coverage.Values = {{ .Name = QStringLiteral("Threshold"), .Components = {.25F} },
                       { .Name = QStringLiteral("Material.tint"), .Components = {1} }};
    const RenderGraphUniformCompletion completion = CompleteRenderGraphUniforms(MakeMaskFields(), coverage);
    // The bare Threshold already names its field; the one-component tint is replaced by three zeros.
    CHECK(completion.Added == 1);
    CHECK(completion.Replaced == 1);
    REQUIRE(coverage.Values.size() == 2);
    CHECK(coverage.Values[0] == WorldCoverageValue{ .Name = QStringLiteral("Threshold"), .Components = {.25F} });
    CHECK(coverage.Values[1] == WorldCoverageValue{ .Name = QStringLiteral("Material.tint"), .Components = {0, 0, 0} });
    CHECK(CompleteRenderGraphUniforms(MakeMaskFields(), coverage).Added == 0);

    QByteArray schema;
    QString error;
    INFO(error.toStdString());
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const QString masked = CreateCube(world,
                                      QStringLiteral("Cutout"),
                                      R"({"coverage": {"mode": "masked", "values": {"Threshold": 0.25}}})");
    const QString plain = CreateCube(world, QStringLiteral("Plain"), "");
    RenderGraphUniformRepair repair;
    repair.EntityIds = {masked, plain};
    repair.EntityNames = {QStringLiteral("Cutout"), QStringLiteral("Plain")};
    repair.Fields = MakeMaskFields();
    const RenderGraphUniformCompletion plan = PlanWorldUniformRepair(world, repair);
    CHECK(plan.Added == 3);
    CHECK(plan.Replaced == 0);
    const QJsonObject before = world.Draft();
    RenderGraphUniformCompletion totals;
    REQUIRE(ApplyWorldUniformRepair(world, repair, totals, error) == true);
    CHECK(totals.Added == plan.Added);
    WorldCoverage completed;
    REQUIRE(ParseWorldCoverage(GetStoredCoverage(world, masked), completed, error) == true);
    CHECK(completed.Mode == WorldCoverageMode::Masked);
    REQUIRE(completed.Values.size() == 2);
    CHECK(completed.Values[1].Name == QStringLiteral("Threshold"));
    CHECK(completed.Values[1].Components == QVector<foundation::float32>{.25F});
    // A renderable without coverage gains an opaque one with every field.
    REQUIRE(ParseWorldCoverage(GetStoredCoverage(world, plain), completed, error) == true);
    CHECK(completed.Mode == WorldCoverageMode::Opaque);
    CHECK(completed.Values.size() == 2);
    // One undo step restores both objects, and a repair with nothing left to add changes nothing.
    REQUIRE(world.Undo() == true);
    CHECK(world.Draft() == before);
    REQUIRE(world.Redo() == true);
    const QJsonObject repaired = world.Draft();
    CHECK(ApplyWorldUniformRepair(world, repair, totals, error) == false);
    CHECK(error.contains(QStringLiteral("already have")) == true);
    CHECK(world.Draft() == repaired);
}

TEST_CASE("The inspector edits a renderable's coverage mode and per-draw values", "[editor][world][coverage]")
{
    QByteArray schema;
    QString error;
    INFO(error.toStdString());
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument authored;
    REQUIRE(authored.LoadSchema(schema, error) == true);
    REQUIRE(authored.New(error) == true);
    const QString masked = CreateCube(authored,
                                      QStringLiteral("Cutout"),
                                      R"({"coverage": {"mode": "masked", "values": {"Mask.Threshold": 0.25}}})");
    const QString plain = CreateCube(authored, QStringLiteral("Plain"), "");
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("coverage.world.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(authored.Encode()) > 0);
    file.close();

    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, SETTLE_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(workspace.SelectEntity(masked) == true);
    QComboBox* modeOrNull = workspace.findChild<QComboBox*>(QStringLiteral("worldField:renderable/coverage"));
    REQUIRE(modeOrNull != nullptr);
    CHECK(modeOrNull->currentData().toString() == QStringLiteral("masked"));
    QLineEdit* thresholdOrNull =
        workspace.findChild<QLineEdit*>(QStringLiteral("worldField:renderable/coverage/Mask.Threshold/0"));
    REQUIRE(thresholdOrNull != nullptr);
    CHECK(thresholdOrNull->text() == QStringLiteral("0.25"));

    QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(statusOrNull != nullptr);
    // A rejected number keeps the World and names the value.
    thresholdOrNull->selectAll();
    QTest::keyClicks(thresholdOrNull, QStringLiteral("half"));
    const QJsonObject before = workspace.Document().Draft();
    CHECK(workspace.Apply() == false);
    CHECK(statusOrNull->text().contains(QStringLiteral("Mask.Threshold")) == true);
    CHECK(workspace.Document().Draft() == before);
    thresholdOrNull->selectAll();
    QTest::keyClicks(thresholdOrNull, QStringLiteral("0.5"));
    modeOrNull->setCurrentIndex(modeOrNull->findData(QStringLiteral("opaque")));
    INFO(statusOrNull->text().toStdString());
    REQUIRE(workspace.Apply() == true);
    WorldCoverage coverage;
    REQUIRE(ParseWorldCoverage(GetStoredCoverage(workspace.Document(), masked), coverage, error) == true);
    CHECK(coverage.Mode == WorldCoverageMode::Opaque);
    REQUIRE(coverage.Values.size() == 1);
    CHECK(coverage.Values[0] == WorldCoverageValue{ .Name = QStringLiteral("Mask.Threshold"), .Components = {.5F} });

    // A renderable without coverage shows Opaque, and an unrelated edit leaves it without coverage.
    REQUIRE(workspace.SelectEntity(plain) == true);
    modeOrNull = workspace.findChild<QComboBox*>(QStringLiteral("worldField:renderable/coverage"));
    REQUIRE(modeOrNull != nullptr);
    CHECK(modeOrNull->currentData().toString() == QStringLiteral("opaque"));
    QLineEdit* redOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:renderable/r"));
    REQUIRE(redOrNull != nullptr);
    redOrNull->selectAll();
    QTest::keyClicks(redOrNull, QStringLiteral("0.5"));
    REQUIRE(workspace.Apply() == true);
    CHECK(GetStoredCoverage(workspace.Document(), plain).isUndefined() == true);
    // Choosing Masked authors it.
    modeOrNull = workspace.findChild<QComboBox*>(QStringLiteral("worldField:renderable/coverage"));
    REQUIRE(modeOrNull != nullptr);
    modeOrNull->setCurrentIndex(modeOrNull->findData(QStringLiteral("masked")));
    REQUIRE(workspace.Apply() == true);
    REQUIRE(ParseWorldCoverage(GetStoredCoverage(workspace.Document(), plain), coverage, error) == true);
    CHECK(coverage.Mode == WorldCoverageMode::Masked);
}
} // namespace ludus::editor
