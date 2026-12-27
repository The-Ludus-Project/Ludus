#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/edit_history.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_document.h"
#include "internal/world_property_editor.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/identity/uuid.hpp>

#include <QAccessible>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <bit>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
const QString FIRST = QStringLiteral("left.sample");
const QString SECOND = QStringLiteral("right.sample");
const QString CONTROL = QStringLiteral("control");
const QString COMPONENT = QStringLiteral("sensor");
const QString DISTANCE = QStringLiteral("distance");
const QString OFFSETS = QStringLiteral("offsets");
const QString SERIAL = QStringLiteral("serial");
const QString MODE = QStringLiteral("mode");
const QByteArray SCHEMA = QByteArrayLiteral(R"({
    "version":1,"id":"test.sensors","label":"Sensors","assets":[],"components":[{
      "id":"sensor","label":"Sensor","help":"","required":true,"properties":[
        {"id":"distance","label":"Distance","type":"number","unit":"m","help":"",
         "when":{"mode":["tracking"]},"min":0,"max":5,"default":1},
        {"id":"mode","label":"Mode","type":"enum","unit":"","help":"","choices":["tracking","parked"],
         "default":"tracking"},
        {"id":"serial","label":"Serial","type":"string","unit":"","help":"","default":""},
        {"id":"offsets","label":"Offsets","type":"number_list","unit":"m","help":"","min":0,"max":5,"default":[]}
      ]
    }]})");
const QByteArray WORLD = QByteArrayLiteral(R"({
    "version":1,"schema":"test.sensors","entities":[
      {"id":"left.sample","name":"Sample","components":{"sensor":{"distance":1,"mode":"tracking","serial":"L",
           "offsets":[{"key":"near","value":2},{"key":"far","value":3}]}}},
      {"id":"right.sample","name":"Sample","components":{"sensor":{"distance":1.0000001192092896,"mode":"tracking",
           "serial":"R","offsets":[]}}},
      {"id":"control","name":"Unselected","components":{"sensor":{"distance":4,"mode":"tracking","serial":"C","offsets":[]}}}
    ]})");
constexpr uint32 FIRST_DISTANCE_BITS = 0x3f800000;
constexpr uint32 SECOND_DISTANCE_BITS = 0x3f800001;
constexpr uint32 CONTROL_DISTANCE_BITS = 0x40800000;
constexpr uint32 REPLACEMENT_DISTANCE_BITS = 0x40400000;

QJsonObject ReadSensor(const WorldDocument& document, const QString& entity)
{
    return document.Entity(entity).value(QStringLiteral("components")).toObject().value(COMPONENT).toObject();
}

uint32 ReadDistanceBits(const WorldDocument& document, const QString& entity)
{
    return std::bit_cast<uint32>(static_cast<float32>(ReadSensor(document, entity).value(DISTANCE).toDouble()));
}

void CheckDistances(const WorldDocument& document, uint32 first, uint32 second)
{
    CHECK(ReadDistanceBits(document, FIRST) == first);
    CHECK(ReadDistanceBits(document, SECOND) == second);
    CHECK(ReadDistanceBits(document, CONTROL) == CONTROL_DISTANCE_BITS);
}

void CheckSerials(const WorldDocument& document, const QString& first = QStringLiteral("L"))
{
    CHECK(ReadSensor(document, FIRST).value(SERIAL) == QJsonValue(first));
    CHECK(ReadSensor(document, SECOND).value(SERIAL) == QJsonValue(QStringLiteral("R")));
    CHECK(ReadSensor(document, CONTROL).value(SERIAL) == QJsonValue(QStringLiteral("C")));
}

void WriteSensorProperty(WorldDocument& inoutDocument,
                         const QString& key,
                         const QString& property,
                         const QJsonValue& value)
{
    const QJsonObject entity = inoutDocument.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject sensor = components.value(COMPONENT).toObject();
    sensor.insert(property, value);
    components.insert(COMPONENT, sensor);
    QString error;
    INFO(error.toStdString());
    REQUIRE(inoutDocument.Edit(key, components, entity.value(QStringLiteral("name")).toString(), error));
}

void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

QJsonObject MakePlacement(const QString& parent)
{
    return {
        {QStringLiteral("mesh"), QStringLiteral("mesh/00000000-0000-4000-8000-000000000001")},
        {QStringLiteral("material"), QStringLiteral("material/00000000-0000-4000-8000-000000000002")},
        {QStringLiteral("parent"), parent},
        {QStringLiteral("basis"), QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1}},
        {QStringLiteral("position"), QJsonArray{0, 0, 0}},
        {QStringLiteral("rotation"), QJsonArray{0, 0, 0}},
        {QStringLiteral("scale"), QJsonArray{1, 1, 1}},
    };
}

QByteArray MakeQualifiedWorld()
{
    QJsonObject world = QJsonDocument::fromJson(WORLD).object();
    QJsonArray entities = world.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < 2; ++index)
    {
        QJsonObject entity = entities.at(index).toObject();
        const QString key = index == 0 ? QStringLiteral("left") : QStringLiteral("right");
        entity.insert(QStringLiteral("scene"), MakePlacement(key));
        entities.replace(index, entity);
        const QJsonObject parent{
            {QStringLiteral("id"), key},
            {QStringLiteral("name"), index == 0 ? QStringLiteral("West") : QStringLiteral("East")},
            {QStringLiteral("components"), entity.value(QStringLiteral("components"))},
            {QStringLiteral("scene"), MakePlacement({})},
        };
        entities.append(parent);
    }
    const QJsonObject scene = QJsonDocument::fromJson(QByteArrayLiteral(R"({
      "version":1,"id":"a8517f65-8127-4bf4-99c2-e53b1a6d9700","name":"Room",
      "profile":"resident-reference-v1","imports":[],"camera":{"eye":[0,0,3],"target":[0,0,0],"up":[0,1,0],"fov":1}
    })"))
                                  .object();
    world.insert(QStringLiteral("scene"), scene);
    world.insert(QStringLiteral("entities"), entities);
    return QJsonDocument(world).toJson(QJsonDocument::Compact);
}

void SelectPair(WorldWorkspace& inoutWorkspace, const QString& first, const QString& second)
{
    REQUIRE(inoutWorkspace.SelectEntity(first));
    QTreeWidget* treeOrNull = inoutWorkspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(treeOrNull != nullptr);
    for (QTreeWidgetItemIterator item(treeOrNull); *item != nullptr; ++item)
    {
        if ((*item)->data(0, Qt::UserRole).toString() == second)
        {
            treeOrNull->setCurrentItem(*item, 0, QItemSelectionModel::Select);
            REQUIRE(treeOrNull->selectedItems().size() == 2);
            return;
        }
    }
    FAIL("Second object missing from World hierarchy");
}

void EnterText(QLineEdit& inoutField, const QString& text)
{
    inoutField.setFocus();
    inoutField.selectAll();
    QTest::keyClicks(&inoutField, text);
}

void CheckOffsets(const WorldDocument& document, const QString& firstKey, const QString& secondKey, int32 nearValue)
{
    const QJsonArray offsets = ReadSensor(document, FIRST).value(OFFSETS).toArray();
    REQUIRE(offsets.size() == 2);
    CHECK(offsets.at(0).toObject().value(WORLD_NUMBER_LIST_KEY) == QJsonValue(firstKey));
    CHECK(offsets.at(1).toObject().value(WORLD_NUMBER_LIST_KEY) == QJsonValue(secondKey));
    CHECK(offsets.at(firstKey == QStringLiteral("near") ? 0 : 1).toObject().value(WORLD_NUMBER_LIST_VALUE) ==
          QJsonValue(nearValue));
    CHECK(offsets.at(firstKey == QStringLiteral("far") ? 0 : 1).toObject().value(WORLD_NUMBER_LIST_VALUE) ==
          QJsonValue(3));
}
} // namespace

TEST_CASE("World property plans own narrow values and history exposes qualified object changes",
          "[editor][world][property-transactions]")
{
    WorldDocument document;
    QString error;
    INFO(error.toStdString());
    REQUIRE(document.LoadSchema(SCHEMA, error));
    REQUIRE(document.Load(MakeQualifiedWorld(), error));

    PreparedWorldProperties plan;
    QVector<WorldPropertyEdit> edits{
        {{FIRST, COMPONENT, DISTANCE, {}}, 3},
        {{SECOND, COMPONENT, DISTANCE, {}}, 3},
    };
    WriteSensorProperty(document, SECOND, MODE, QStringLiteral("parked"));
    const QJsonObject rejectedBefore = document.Draft();
    const usize rejectedCursor = document.GetHistory().GetCursor();
    CHECK_FALSE(document.PrepareProperties(edits, plan, error));
    CHECK(error.contains(QStringLiteral("East / Sample (right.sample)")));
    CHECK(error.contains(QStringLiteral("Distance")));
    CHECK_FALSE(plan.IsPrepared());
    CHECK(document.Draft() == rejectedBefore);
    CHECK(document.GetHistory().GetCount() == rejectedCursor);
    CHECK(document.GetHistory().GetChangeOrNull(rejectedCursor - 1) == nullptr);
    REQUIRE(document.Undo());

    const QJsonObject original = document.Draft();
    const uint64 revision = document.GetHistory().Revision();
    REQUIRE(document.PrepareProperties(edits, plan, error));
    CHECK(document.Draft() == original);
    CHECK(document.GetHistory().Revision() == revision);
    edits.clear();
    REQUIRE(document.CommitProperties(plan, error));
    CHECK_FALSE(plan.IsPrepared());
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
    CheckSerials(document);
    CHECK(document.GetHistory().GetCount() == 1);
    CHECK(document.GetHistory().Revision() == revision + 1);
    const WorldDocument::Change* recordedOrNull = document.GetHistory().GetChangeOrNull(0);
    REQUIRE(recordedOrNull != nullptr);
    REQUIRE(recordedOrNull->Properties.size() == 2);
    CHECK(recordedOrNull->Properties.at(0).Address == (WorldPropertyAddress{FIRST, COMPONENT, DISTANCE, {}}));
    CHECK(recordedOrNull->Properties.at(1).Address == (WorldPropertyAddress{SECOND, COMPONENT, DISTANCE, {}}));

    // An unrelated document edit is another history step. History will not jump past it selectively.
    WriteSensorProperty(document, FIRST, SERIAL, QStringLiteral("updated"));
    CheckSerials(document, QStringLiteral("updated"));
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);

    EditHistoryState state = MakeEditHistoryState(QStringLiteral("World"), document.GetHistory());
    AddWorldPropertyHistory(document, state);
    CHECK(state.Names.first() == QStringLiteral("Edit Sensor / Distance on 2 objects"));
    EditHistoryPanel historyPanel;
    historyPanel.SetState(state);
    historyPanel.show();
    QSignalSpy jumps(&historyPanel, &EditHistoryPanel::JumpRequested);
    QPushButton* inspectOrNull = historyPanel.findChild<QPushButton*>(QStringLiteral("historyInspectChange"));
    REQUIRE(inspectOrNull != nullptr);
    CHECK_FALSE(inspectOrNull->isEnabled());
    QListView& historyList = historyPanel.GetList();
    historyList.setFocus();
    QTest::keyClick(&historyList, Qt::Key_Up);
    REQUIRE(historyList.currentIndex().row() == 1);
    historyPanel.SetState(state);
    CHECK(historyList.currentIndex().row() == 1);
    REQUIRE(inspectOrNull->isEnabled());
    QTest::keyClick(&historyList, Qt::Key_Tab);
    QTest::keyClick(inspectOrNull, Qt::Key_Space);
    QDialog* detailsOrNull = historyPanel.findChild<QDialog*>(QStringLiteral("historyChangeDetails"));
    REQUIRE(detailsOrNull != nullptr);
    QListWidget* valuesOrNull = detailsOrNull->findChild<QListWidget*>(QStringLiteral("historyChangeValues"));
    REQUIRE(valuesOrNull != nullptr);
    REQUIRE(valuesOrNull->count() == 2);
    CHECK(valuesOrNull->item(0)->text().contains(QStringLiteral("West / Sample (left.sample)")));
    CHECK(valuesOrNull->item(0)->text().contains(QStringLiteral("Before: 1 m. After: 3 m.")));
    CHECK(valuesOrNull->item(1)->text().contains(QStringLiteral("East / Sample (right.sample)")));
    CHECK(valuesOrNull->item(1)->text().contains(QStringLiteral("Before: 1.0000001 m. After: 3 m.")));
    QAccessibleInterface* accessibleOrNull = QAccessible::queryAccessibleInterface(valuesOrNull);
    REQUIRE(accessibleOrNull != nullptr);
    CHECK(accessibleOrNull->text(QAccessible::Name) == state.Names.first());
    QAccessibleTableInterface* tableOrNull = accessibleOrNull->tableInterface();
    REQUIRE(tableOrNull != nullptr);
    QAccessibleInterface* secondRowOrNull = tableOrNull->cellAt(1, 0);
    REQUIRE(secondRowOrNull != nullptr);
    CHECK(secondRowOrNull->text(QAccessible::Name) == valuesOrNull->item(1)->text());
    QTest::keyClick(valuesOrNull, Qt::Key_Down);
    CHECK(valuesOrNull->currentRow() == 1);
    QTest::keyClick(detailsOrNull, Qt::Key_Escape);
    CHECK(jumps.isEmpty());
    CHECK(document.GetHistory().GetCursor() == 2);
    REQUIRE(document.Undo());
    CheckSerials(document);
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
    REQUIRE(document.Undo());
    CheckDistances(document, FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
    CHECK(document.Draft() == original);
    REQUIRE(document.JumpToHistory(2));
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
    CheckSerials(document, QStringLiteral("updated"));
}

TEST_CASE("World Properties rejects a stale list plan and retries the original stable key",
          "[editor][world][property-transactions]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QDir project(QFileInfo(directory.path()).canonicalFilePath());
    REQUIRE(project.mkdir(QStringLiteral("authoring")));
    const QString path = project.filePath(QStringLiteral("authoring/sensors.world.json"));
    WriteFixtureFile(project.filePath(QStringLiteral("authoring/world.schema.json")), SCHEMA);
    WriteFixtureFile(path, WORLD);

    WorldWorkspace workspace;
    workspace.SetProject(project.absolutePath(), 1);
    REQUIRE(workspace.Open(path));
    QPushButton* applyOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(applyOrNull != nullptr);
    const WorldDocument& document = workspace.Document();

    // Thanks to Florian Loitsch, Printing Floating-Point Numbers Quickly and Accurately with Integers,
    // PLDI 2010, pp. 233–243. Check the parse/print round trip at the field's float32 width.
    // https://www.cs.tufts.edu/~nr/cs257/archive/florian-loitsch/printf.pdf
    for (const QString& key : {FIRST, SECOND})
    {
        REQUIRE(workspace.SelectEntity(key));
        QLineEdit* fieldOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:sensor/distance"));
        REQUIRE(fieldOrNull != nullptr);
        const QString editable = fieldOrNull->text();
        QJsonValue parsed;
        QString error;
        const QJsonObject property = FindWorldProperty(document.Component(COMPONENT), DISTANCE);
        REQUIRE(WorldDocument::ParseValue(property, editable, parsed, error));
        CHECK(std::bit_cast<uint32>(static_cast<float32>(parsed.toDouble())) ==
              (key == FIRST ? FIRST_DISTANCE_BITS : SECOND_DISTANCE_BITS));
        EnterText(*fieldOrNull, editable);
        applyOrNull->click();
        CheckDistances(document, FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
        CHECK(document.GetHistory().GetCount() == 0);
    }

    SelectPair(workspace, FIRST, SECOND);
    QLabel* scopeOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldPropertyScope"));
    REQUIRE(scopeOrNull != nullptr);
    CHECK(scopeOrNull->text().contains(FIRST));
    CHECK(scopeOrNull->text().contains(SECOND));
    CHECK_FALSE(scopeOrNull->text().contains(CONTROL));
    QLineEdit* sharedOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldSharedField:sensor/distance"));
    REQUIRE(sharedOrNull != nullptr);
    CHECK(sharedOrNull->placeholderText() == QStringLiteral("Mixed values"));
    QLineEdit* elementOrNull =
        workspace.findChild<QLineEdit*>(QStringLiteral("worldListField:left.sample/sensor/offsets/near"));
    REQUIRE(elementOrNull != nullptr);
    EnterText(*sharedOrNull, QStringLiteral("6"));
    applyOrNull->click();
    QLabel* errorOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldPropertyError"));
    REQUIRE(errorOrNull != nullptr);
    CHECK_FALSE(errorOrNull->isHidden());
    CHECK(errorOrNull->text().contains(QStringLiteral("Distance")));
    CHECK(sharedOrNull->text() == QStringLiteral("6"));
    CheckDistances(document, FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
    CheckSerials(document);
    CHECK(document.GetHistory().GetCount() == 0);

    EnterText(*sharedOrNull, QStringLiteral("3"));
    EnterText(*elementOrNull, QStringLiteral("4"));
    QPushButton* reviewOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldReviewProperties"));
    REQUIRE(reviewOrNull != nullptr);
    const QJsonObject initial = document.Draft();
    const uint64 revision = document.GetHistory().Revision();
    reviewOrNull->click();
    CHECK(document.Draft() == initial);
    CHECK(document.GetHistory().Revision() == revision);
    QPushButton* reorderOrNull = nullptr;
    for (QPushButton* button : workspace.findChildren<QPushButton*>())
    {
        if (button->text() == QStringLiteral("Move near down"))
        {
            reorderOrNull = button;
            break;
        }
    }
    REQUIRE(reorderOrNull != nullptr);
    reorderOrNull->click();
    const QJsonObject reordered = document.Draft();
    CHECK(reordered != initial);
    CheckOffsets(document, QStringLiteral("far"), QStringLiteral("near"), 2);
    CheckDistances(document, FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
    CHECK(document.GetHistory().GetCount() == 1);

    applyOrNull->click();
    CHECK(errorOrNull->text().contains(QStringLiteral("list order is stale")));
    CHECK(errorOrNull->text().contains(QStringLiteral("left.sample")));
    CHECK(errorOrNull->text().contains(QStringLiteral("Offsets [near]")));
    CHECK(sharedOrNull->text() == QStringLiteral("3"));
    CHECK(elementOrNull->text() == QStringLiteral("4"));
    CHECK(document.Draft() == reordered);
    CHECK(document.GetHistory().GetCount() == 1);
    CHECK(document.GetHistory().Revision() == revision + 1);

    applyOrNull->click();
    CHECK(document.GetHistory().GetCount() == 2);
    CHECK(document.GetHistory().GetCursor() == 2);
    CheckOffsets(document, QStringLiteral("far"), QStringLiteral("near"), 4);
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
    CheckSerials(document);
    workspace.Undo();
    CheckOffsets(document, QStringLiteral("far"), QStringLiteral("near"), 2);
    CheckDistances(document, FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
    CHECK(document.Draft() == reordered);
    REQUIRE(workspace.Save());
    {
        WorldWorkspace reopened;
        reopened.SetProject(project.absolutePath(), 1);
        REQUIRE(reopened.Open(path));
        CheckDistances(reopened.Document(), FIRST_DISTANCE_BITS, SECOND_DISTANCE_BITS);
        CHECK(reopened.Document().Draft() == reordered);
    }
    workspace.Redo();
    CheckOffsets(document, QStringLiteral("far"), QStringLiteral("near"), 4);
    CheckDistances(document, REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
    CheckSerials(document);
    REQUIRE(workspace.Save());

    WorldWorkspace reopened;
    reopened.SetProject(project.absolutePath(), 1);
    REQUIRE(reopened.Open(path));
    CHECK(reopened.Document().Draft() == document.Draft());
    CheckDistances(reopened.Document(), REPLACEMENT_DISTANCE_BITS, REPLACEMENT_DISTANCE_BITS);
}

TEST_CASE("World Properties keeps both objects unchanged when one owner rejects a shared value",
          "[editor][world][property-transactions]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const QDir project(QFileInfo(directory.path()).canonicalFilePath());
    REQUIRE(project.mkdir(QStringLiteral("authoring")));
    const QString path = project.filePath(QStringLiteral("authoring/medium.world.json"));
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error));
    WorldDocument initial;
    REQUIRE(initial.LoadSchema(schema, error));
    REQUIRE(initial.New(error));

    tests::SequentialEntropy entropy;
    const identity::EntropySource source = tests::MakeSequentialEntropySource(entropy);
    QString medium;
    REQUIRE(CreateWorldObject(initial, source, QStringLiteral("Absorbing Medium"), medium, error));
    const QString componentsKey = QStringLiteral("components");
    const QString transformKey = QStringLiteral("transform");
    const QString scaleKey = QStringLiteral("sx");
    const QJsonObject mediumEntity = initial.Entity(medium);
    QJsonObject mediumComponents = mediumEntity.value(componentsKey).toObject();
    QJsonObject mediumValues = mediumComponents.value(GetAbsorbingMediumComponentId()).toObject();
    mediumValues.insert(QStringLiteral("width"), 10000);
    mediumComponents.insert(GetAbsorbingMediumComponentId(), mediumValues);
    REQUIRE(initial.Edit(medium, mediumComponents, mediumEntity.value(QStringLiteral("name")).toString(), error));
    QJsonObject normalTransform = mediumComponents.value(transformKey).toObject();
    normalTransform.insert(scaleKey, 2);
    QString selected;
    REQUIRE(initial.CreateEntity(source, error, QStringLiteral("Marker"), selected, {{transformKey, normalTransform}}));
    QString control;
    REQUIRE(initial.CreateEntity(source, error, QStringLiteral("Control"), control, {{transformKey, normalTransform}}));
    WriteFixtureFile(project.filePath(QStringLiteral("authoring/world.schema.json")), schema);
    WriteFixtureFile(path, initial.Encode());

    WorldWorkspace workspace;
    workspace.SetProject(project.absolutePath(), 1);
    REQUIRE(workspace.Open(path));
    SelectPair(workspace, selected, medium);
    QPushButton* applyOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(applyOrNull != nullptr);
    QLineEdit* scaleOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldSharedField:transform/sx"));
    REQUIRE(scaleOrNull != nullptr);
    REQUIRE(scaleOrNull->placeholderText() == QStringLiteral("Mixed values"));
    EnterText(*scaleOrNull, QStringLiteral("1000"));
    applyOrNull->click();
    QLabel* errorOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldPropertyError"));
    REQUIRE(errorOrNull != nullptr);
    CHECK(errorOrNull->text().contains(medium));
    CHECK(errorOrNull->text().contains(QStringLiteral("Scale X")));
    CHECK(errorOrNull->text().contains(QStringLiteral("Move it toward the origin or make it smaller")));
    CHECK(scaleOrNull->text() == QStringLiteral("1000"));
    CHECK(workspace.Document().Draft() == initial.Draft());
    CHECK(workspace.Document().GetHistory().GetCount() == 0);

    EnterText(*scaleOrNull, QStringLiteral("3"));
    applyOrNull->click();
    CHECK(workspace.Document().GetHistory().GetCount() == 1);
    for (const QString& entity : {selected, medium})
    {
        CHECK(workspace.Document()
                  .Entity(entity)
                  .value(componentsKey)
                  .toObject()
                  .value(transformKey)
                  .toObject()
                  .value(scaleKey) == QJsonValue(3));
    }
    CHECK(workspace.Document().Entity(control) == initial.Entity(control));
    workspace.Undo();
    CHECK(workspace.Document().Draft() == initial.Draft());
}
