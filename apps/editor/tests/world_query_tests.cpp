#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/world_document.h"
#include "internal/world_query.h"
#include "internal/world_workspace.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::content::identity_records;

const QString TAG = QStringLiteral("Stage.Marker");

void TriggerAction(WorldWorkspace& inoutWorkspace, const QString& action)
{
    QAction* actionOrNull = inoutWorkspace.findChild<QAction*>(action);
    REQUIRE(actionOrNull != nullptr);
    REQUIRE(actionOrNull->isEnabled() == true);
    actionOrNull->trigger();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("Project tags extend the active World without replacing its history or built-in schema",
          "[editor][world-query]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString relative = QStringLiteral("stage.world.json");
    const QString path = QDir(QDir(directory.path()).canonicalPath()).filePath(relative);
    WorldWorkspace workspace;
    workspace.SetProject(directory.path(), 1);
    tests::SequentialEntropy sequence;
    workspace.SetEntropySource(tests::MakeSequentialEntropySource(sequence));
    REQUIRE(workspace.Create(path) == true);
    TriggerAction(workspace, QStringLiteral("worldAdd"));
    const QString original = workspace.GetSelectedEntity();
    REQUIRE(original.isEmpty() == false);
    workspace.ShowNewProjectTag();
    QDialog* createOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    REQUIRE(createOrNull != nullptr);
    QLineEdit* nameOrNull = createOrNull->findChild<QLineEdit*>();
    REQUIRE(nameOrNull != nullptr);
    nameOrNull->setText(TAG);
    QDialogButtonBox* buttonsOrNull = createOrNull->findChild<QDialogButtonBox*>();
    REQUIRE(buttonsOrNull != nullptr);
    for (QAbstractButton* button : buttonsOrNull->buttons())
    {
        if (buttonsOrNull->buttonRole(button) == QDialogButtonBox::AcceptRole)
        {
            button->click();
        }
    }
    const WorldDocument& document = workspace.Document();
    REQUIRE(document.GetProjectTags() == QStringList{TAG});
    CHECK(document.HasBuiltInSchema() == true);
    CHECK(document.Component(QStringLiteral("analyticSurface")).isEmpty() == false);
    CHECK(document.Component(TAG).value(QStringLiteral("properties")).toArray().isEmpty() == true);
    CHECK(workspace.CanUndo() == true);
    CHECK(QFile::exists(directory.filePath(QStringLiteral("authoring/world.schema.json"))) == false);
    QString error;
    CHECK(workspace.CreateProjectTag(TAG, error) == false);
    CHECK(workspace.CreateProjectTag(QStringLiteral("light"), error) == false);
    CHECK(workspace.CreateProjectTag(QStringLiteral("Bad..Tag"), error) == false);

    TriggerAction(workspace, QStringLiteral("worldAttach:transform"));
    TriggerAction(workspace, QStringLiteral("worldAttach:") + TAG);
    WorldQuery query;
    REQUIRE(query.Component.Set("Stage.Marker") == true);
    query.Capacity = 2;
    WorldQueryResult result;
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 1);
    CHECK(QString::fromUtf8(result.Members[0].Key.Data) == original);
    workspace.Undo();
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 0);
    workspace.Redo();
    REQUIRE(workspace.SelectEntity(original) == true);
    TriggerAction(workspace, QStringLiteral("worldDuplicate"));
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 2);
    CHECK(result.Members[0].Key.View() < result.Members[1].Key.View());
    CHECK(result.Members[0].FieldRevision == result.Members[1].FieldRevision);
    const ludus::content::Digest membership = result.MembershipRevision;
    workspace.ShowWorldQuery();
    QDialog* dialogOrNull = workspace.findChild<QDialog*>(QStringLiteral("worldQuery"));
    REQUIRE(dialogOrNull != nullptr);
    QTreeWidget* rowsOrNull = dialogOrNull->findChild<QTreeWidget*>();
    REQUIRE(rowsOrNull != nullptr);
    REQUIRE(rowsOrNull->topLevelItemCount() == 2);
    QComboBox* componentOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("worldQueryComponent"));
    QComboBox* tagOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("worldQueryTag"));
    REQUIRE(componentOrNull != nullptr);
    REQUIRE(tagOrNull != nullptr);
    componentOrNull->setCurrentIndex(componentOrNull->findData(QStringLiteral("transform")));
    tagOrNull->setCurrentIndex(tagOrNull->findData(TAG));
    REQUIRE(rowsOrNull->topLevelItemCount() == 2);
    const QString evidence = qEnvironmentVariable("LUDUS_WORLD_QUERY_SCREENSHOT");
    if (evidence.isEmpty() == false)
    {
        QApplication::processEvents();
        REQUIRE(dialogOrNull->grab().save(evidence) == true);
    }
    REQUIRE(workspace.SelectEntity(original) == true);
    QLineEdit* collectionOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("worldCollectionName"));
    QPushButton* captureOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("worldCaptureSelection"));
    QComboBox* sourceOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("worldQuerySource"));
    REQUIRE(collectionOrNull != nullptr);
    REQUIRE(captureOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    collectionOrNull->setText(QStringLiteral("Original"));
    captureOrNull->click();
    REQUIRE(rowsOrNull->topLevelItemCount() == 1);
    CHECK(rowsOrNull->topLevelItem(0)->text(0).contains(original) == true);
    sourceOrNull->setCurrentIndex(0);
    TriggerAction(workspace, QStringLiteral("worldDetach:") + TAG);
    CHECK(rowsOrNull->topLevelItemCount() == 1);
    workspace.Undo();
    CHECK(rowsOrNull->topLevelItemCount() == 2);
    REQUIRE(workspace.Save() == true);
    WorldDocument saved;
    REQUIRE(LoadSavedProjectWorld(directory.path(), relative, saved, error) == true);
    CHECK(saved.Draft() == document.Draft());
    WorldWorkspace reopened;
    reopened.SetProject(directory.path(), 1);
    REQUIRE(reopened.Open(path) == true);
    REQUIRE(ResolveEditorWorldQuery(reopened.Document(), query, result, error) == true);
    CHECK(result.MembershipRevision == membership);
    CHECK(reopened.Document().Draft() == saved.Draft());
    WriteFile(directory.filePath(QStringLiteral("authoring/world.tags.json")),
              QByteArrayLiteral(R"({"version":1,"tags":["bad","bad"]})"));
    CHECK(LoadSavedProjectWorld(directory.path(), relative, saved, error) == false);
    CHECK(saved.Draft() == document.Draft());
}

TEST_CASE("World queries distinguish missing references and empty typed predicates across delete and Undo",
          "[editor][world-query]")
{
    WorldDocument document;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    REQUIRE(document.AddProjectTag(TAG, error) == true);
    tests::SequentialEntropy sequence;
    const ludus::foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    QString first;
    QString second;
    const QString name = QStringLiteral("Duplicate");
    const QString light = QStringLiteral("light");
    REQUIRE(document.CreateEntity(entropy, error, name, first) == true);
    REQUIRE(document.CreateEntity(entropy, error, name, second) == true);
    REQUIRE(document.AttachToEntities({first, second}, error, QStringLiteral("transform")) == true);
    REQUIRE(document.AttachToEntities({first, second}, error, light) == true);
    REQUIRE(document.Attach(first, error, TAG) == true);
    WorldQuery query;
    REQUIRE(query.Component.Set("light") == true);
    REQUIRE(query.Tag.Set("Stage.Marker") == true);
    REQUIRE(query.Kind.Set("point") == true);
    query.Enabled = WorldQueryEnabled::Enabled;
    WorldQueryResult result;
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 1);
    const ludus::content::Digest initial = result.MembershipRevision;
    const ludus::content::Digest fields = result.Members[0].FieldRevision;
    QJsonObject components = document.Entity(first).value(QStringLiteral("components")).toObject();
    QJsonObject values = components.value(light).toObject();
    values.insert(QStringLiteral("enabled"), false);
    components.insert(light, values);
    REQUIRE(document.Edit(first, components, name, error) == true);
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    CHECK(result.Members.GetSize() == 0);
    query.Enabled = WorldQueryEnabled::Any;
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 1);
    CHECK(result.MembershipRevision == initial);
    CHECK(result.Members[0].FieldRevision != fields);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.RemoveEntity(first, error) == true);
    QString replacement;
    REQUIRE(document.CreateEntity(entropy, error, name, replacement) == true);
    CHECK(replacement != first);
    ludus::foundation::parsing::JsonDocument keys;
    ludus::foundation::parsing::ParseError diagnostic;
    const QByteArray bytes = QJsonDocument(QJsonArray{first, first}).toJson();
    REQUIRE(keys.Read({bytes.constData(), static_cast<ludus::foundation::usize>(bytes.size())}, diagnostic) ==
            ludus::foundation::parsing::ParseStatus::Ok);
    query.Source = WorldQuerySource::Entities;
    query.Bindings = keys.Root();
    CHECK(ResolveEditorWorldQuery(document, query, result, error) == false);
    CHECK(error.contains(first) == true);
    CHECK(result.MembershipRevision == initial);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Undo() == true);
    REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
    REQUIRE(result.Members.GetSize() == 1);
    CHECK(result.MembershipRevision == initial);
    CHECK(result.Members[0].FieldRevision == fields);
}
