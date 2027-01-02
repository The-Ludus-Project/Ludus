#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/world_document.h"
#include "internal/world_grid_save.h"
#include "internal/world_tag_changes.h"
#include "internal/world_workspace.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <catch2/catch_test_macros.hpp>

// Renaming and deleting project tags across saved Worlds. See docs/development/editor-workspace.md,
// "Rename, delete or restore a project tag".

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

const QString TAG = QStringLiteral("Stage.Marker");
const QString OTHER_TAG = QStringLiteral("Stage.Exit");
const QString RENAMED = QStringLiteral("Stage.Spot");
const QString OPEN_WORLD = QStringLiteral("stage.world.json");
const QString CLOSED_WORLD = QStringLiteral("levels/hall.world.json");
const QString PENDING_RECORD = QStringLiteral(".ludus-trash/world-tags.pending");

[[nodiscard]] QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QFileInfo(path).dir().mkpath(QStringLiteral(".")) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A project with two tags and two saved Worlds: one tagged entity in the first, two in the second.
class TaggedProject final
{
public:
    TaggedProject()
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        WriteBytes(GetPath(PROJECT_TAG_FILE), EncodeProjectTags({TAG, OTHER_TAG}));
        WriteWorld(OPEN_WORLD, 1);
        WriteWorld(CLOSED_WORLD, 2);
    }

    [[nodiscard]] QString GetPath(const QString& relative) const
    {
        return QDir(Root).filePath(relative);
    }

    void WriteWorld(const QString& relative, int32 taggedCount, bool isIndented = false)
    {
        WorldDocument document;
        QByteArray schema;
        QString error;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
        REQUIRE(document.LoadSchema(schema, error, Root) == true);
        REQUIRE(document.New(error) == true);
        const ludus::foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(Sequence);
        for (int32 index = 0; index <= taggedCount; ++index)
        {
            QString id;
            REQUIRE(document.CreateEntity(entropy, error, QStringLiteral("Entity %1").arg(index), id) == true);
            if (index < taggedCount)
            {
                REQUIRE(document.Attach(id, error, TAG) == true);
            }
        }
        const QJsonDocument::JsonFormat format = isIndented == true ? QJsonDocument::Indented : QJsonDocument::Compact;
        WriteBytes(GetPath(relative),
                   QJsonDocument::fromJson(document.Encode()).toJson(format) + (isIndented == true ? "" : "\n"));
    }

    [[nodiscard]] QHash<QString, QByteArray> ReadFiles() const
    {
        QHash<QString, QByteArray> files;
        for (const QString& path : {QString(PROJECT_TAG_FILE), OPEN_WORLD, CLOSED_WORLD})
        {
            files.insert(path, ReadBytes(GetPath(path)));
        }
        return files;
    }

    [[nodiscard]] int32 CountTagged(const QString& world, const QString& tag) const
    {
        int32 count = 0;
        const QJsonObject document = QJsonDocument::fromJson(ReadBytes(GetPath(world))).object();
        for (const QJsonValue entity : document.value(QStringLiteral("entities")).toArray())
        {
            count += entity.toObject().value(QStringLiteral("components")).toObject().contains(tag) == true ? 1 : 0;
        }
        return count;
    }

    void Open(WorldWorkspace& inoutWorkspace, const QString& world = OPEN_WORLD) const
    {
        inoutWorkspace.SetProject(Root, 1);
        REQUIRE(inoutWorkspace.Open(GetPath(world)) == true);
    }

    QTemporaryDir Directory;
    QString Root;
    tests::SequentialEntropy Sequence;
};

/// Fails writes to one file, optionally after the bytes landed, and every later write when asked.
class FailingWriter final : public SaveFileWriter
{
public:
    [[nodiscard]] bool Write(const QString& path, const QByteArray& bytes, QString& outError) override
    {
        if (mHasFailed == true && IsFailingAfterwards == true)
        {
            outError = QStringLiteral("injected failure");
            return false;
        }
        if (mHasFailed == false && path.endsWith(FailedFile) == true)
        {
            mHasFailed = true;
            if (HasLanded == true)
            {
                REQUIRE(SaveFileWriter::Write(path, bytes, outError) == true);
            }
            outError = QStringLiteral("injected failure");
            return false;
        }
        return SaveFileWriter::Write(path, bytes, outError);
    }

    QString FailedFile;
    bool HasLanded = false;
    bool IsFailingAfterwards = false;

private:
    bool mHasFailed = false;
};

[[nodiscard]] bool ChangeTag(WorldWorkspace& inoutWorkspace, const QString& replacement, QString& outError)
{
    WorldTagChange change;
    return inoutWorkspace.PlanProjectTagChange(TAG, replacement, change, outError) == true &&
           inoutWorkspace.ApplyProjectTagChange(change, outError) == true;
}

/// Opening in a new workspace proves the saved files, not the open document.
void CheckReopens(const TaggedProject& project, const QStringList& tags)
{
    for (const QString& world : {OPEN_WORLD, CLOSED_WORLD})
    {
        WorldWorkspace reopened;
        project.Open(reopened, world);
        CHECK(reopened.Document().GetProjectTags() == tags);
    }
}

template <typename Widget>
[[nodiscard]] Widget& FindWidget(const QWidget& parent, const QString& name)
{
    Widget* widgetOrNull = parent.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// The Project Tags dialog with TAG selected.
[[nodiscard]] QDialog& ShowTags(WorldWorkspace& inoutWorkspace)
{
    inoutWorkspace.ShowProjectTags();
    QDialog& dialog = FindWidget<QDialog>(inoutWorkspace, QStringLiteral("projectTags"));
    QTreeWidget& list = FindWidget<QTreeWidget>(dialog, QStringLiteral("projectTagList"));
    const QList<QTreeWidgetItem*> rows = list.findItems(TAG, Qt::MatchExactly);
    REQUIRE(rows.size() == 1);
    list.setCurrentItem(rows.first());
    return dialog;
}

void SaveEvidence(QWidget& inoutWidget, const char* variable)
{
    const QString path = qEnvironmentVariable(variable);
    if (path.isEmpty() == false)
    {
        QApplication::processEvents();
        REQUIRE(inoutWidget.grab().save(path) == true);
    }
}
} // namespace

TEST_CASE("Renaming a project tag updates the definition and every saved World, open or closed",
          "[editor][world-tag-changes]")
{
    TaggedProject project;
    WorldWorkspace workspace;
    project.Open(workspace);
    workspace.ShowWorldQuery();
    const QDialog& query = FindWidget<QDialog>(workspace, QStringLiteral("worldQuery"));
    QComboBox& queryTag = FindWidget<QComboBox>(query, QStringLiteral("worldQueryTag"));
    queryTag.setCurrentIndex(queryTag.findData(TAG));
    REQUIRE(queryTag.currentIndex() > 0);

    QString error;
    REQUIRE(ChangeTag(workspace, RENAMED, error) == true);

    CHECK(project.CountTagged(OPEN_WORLD, TAG) == 0);
    CHECK(project.CountTagged(OPEN_WORLD, RENAMED) == 1);
    CHECK(project.CountTagged(CLOSED_WORLD, TAG) == 0);
    CHECK(project.CountTagged(CLOSED_WORLD, RENAMED) == 2);
    CheckReopens(project, {RENAMED, OTHER_TAG});

    // The open World, World Query, tag search and Add Component follow without a restart.
    CHECK(workspace.Dirty() == false);
    CHECK(workspace.Document().GetProjectTags() == QStringList{RENAMED, OTHER_TAG});
    CHECK(queryTag.findData(TAG) == -1);
    CHECK(queryTag.findData(RENAMED) > 0);
    CHECK(queryTag.currentIndex() == 0);
    QLineEdit& search = FindWidget<QLineEdit>(workspace, QStringLiteral("worldEntitySearch"));
    QTreeWidget& entities = FindWidget<QTreeWidget>(workspace, QStringLiteral("worldEntities"));
    search.setText(RENAMED);
    int32 shownCount = 0;
    QString untagged;
    for (QTreeWidgetItemIterator item(&entities); *item != nullptr; ++item)
    {
        shownCount += (*item)->isHidden() == false ? 1 : 0;
        untagged = (*item)->isHidden() == true ? (*item)->data(0, Qt::UserRole).toString() : untagged;
    }
    CHECK(shownCount == 1);
    search.clear();
    REQUIRE(workspace.SelectEntity(untagged) == true);
    CHECK(workspace.findChild<QAction*>(QStringLiteral("worldAttach:") + RENAMED) != nullptr);
    CHECK(workspace.findChild<QAction*>(QStringLiteral("worldAttach:") + TAG) == nullptr);
}

TEST_CASE("Deleting a project tag removes it from every saved World and Restore Previous Tags returns it",
          "[editor][world-tag-changes]")
{
    TaggedProject project;
    const QHash<QString, QByteArray> original = project.ReadFiles();
    WorldWorkspace workspace;
    project.Open(workspace);
    QString error;
    REQUIRE(ChangeTag(workspace, {}, error) == true);
    CHECK(project.CountTagged(OPEN_WORLD, TAG) == 0);
    CHECK(project.CountTagged(CLOSED_WORLD, TAG) == 0);
    CheckReopens(project, {OTHER_TAG});
    CHECK(workspace.Document().GetProjectTags() == QStringList{OTHER_TAG});
    CHECK(QFile::exists(project.GetPath(PENDING_RECORD)) == false);

    REQUIRE(workspace.RestorePreviousProjectTags(error) == true);
    CHECK(project.ReadFiles() == original);
    CHECK(workspace.Document().GetProjectTags() == QStringList{TAG, OTHER_TAG});
    CHECK(workspace.Dirty() == false);
    CheckReopens(project, {TAG, OTHER_TAG});
    CHECK(workspace.RestorePreviousProjectTags(error) == false);

    // A World edited after the change keeps its edits, and nothing is restored in part.
    REQUIRE(ChangeTag(workspace, {}, error) == true);
    project.WriteWorld(CLOSED_WORLD, 0);
    const QHash<QString, QByteArray> edited = project.ReadFiles();
    CHECK(workspace.RestorePreviousProjectTags(error) == false);
    CHECK(error.contains(CLOSED_WORLD) == true);
    CHECK(project.ReadFiles() == edited);
}

TEST_CASE("A tag change covers Worlds saved with a plain JSON name and skips other JSON", "[editor][world-tag-changes]")
{
    TaggedProject project;
    const QString plainWorld = QStringLiteral("levels/attic.json");
    project.WriteWorld(plainWorld, 1);
    const QString dataFile = QStringLiteral("data/quests.json");
    const QByteArray data("{\"entities\":[{\"components\":{\"Stage.Marker\":{}}}]}");
    WriteBytes(project.GetPath(dataFile), data);
    WriteBytes(project.GetPath(QStringLiteral("data/broken.json")), QByteArrayLiteral("{"));

    WorldWorkspace workspace;
    SECTION("the plain World is open")
    {
        project.Open(workspace, plainWorld);
    }
    SECTION("the plain World is closed")
    {
        project.Open(workspace);
    }
    WorldTagChange change;
    QString error;
    REQUIRE(workspace.PlanProjectTagChange(TAG, RENAMED, change, error) == true);
    CHECK(change.CountWorlds() == 3);
    REQUIRE(workspace.ApplyProjectTagChange(change, error) == true);
    CHECK(project.CountTagged(plainWorld, TAG) == 0);
    CHECK(project.CountTagged(plainWorld, RENAMED) == 1);
    CHECK(workspace.Document().GetProjectTags() == QStringList{RENAMED, OTHER_TAG});
    WorldWorkspace reopened;
    project.Open(reopened, plainWorld);

    // Data that only resembles a World stays as it was and is listed for the author.
    CHECK(ReadBytes(project.GetPath(dataFile)) == data);
    WriteBytes(project.GetPath(plainWorld),
               ReadBytes(project.GetPath(plainWorld)).replace(RENAMED.toUtf8(), "Stage.Marker"));
    CHECK(FindWorldTagReferences(project.Root, TAG, {plainWorld}).Places ==
          QStringList{QStringLiteral("data/quests.json:1")});
}

TEST_CASE("A failed tag write leaves the definition and both Worlds as they were", "[editor][world-tag-changes]")
{
    TaggedProject project;
    const QHash<QString, QByteArray> original = project.ReadFiles();
    WorldWorkspace workspace;
    FailingWriter writer;
    // Worlds are written in path order, so the second World is the open one.
    writer.FailedFile = OPEN_WORLD;
    workspace.SetSaveWriter(writer);
    project.Open(workspace);
    QString error;

    SECTION("before the bytes land")
    {
        writer.HasLanded = false;
    }
    SECTION("after the bytes land")
    {
        writer.HasLanded = true;
    }
    CHECK(ChangeTag(workspace, RENAMED, error) == false);
    CHECK(error.contains(OPEN_WORLD) == true);
    CHECK(project.ReadFiles() == original);
    CHECK(workspace.Document().GetProjectTags() == QStringList{TAG, OTHER_TAG});
    CHECK(QFile::exists(project.GetPath(PENDING_RECORD)) == false);
    // The same command succeeds once the cause is gone.
    REQUIRE(ChangeTag(workspace, RENAMED, error) == true);
    CheckReopens(project, {RENAMED, OTHER_TAG});
}

TEST_CASE("A tag change that stopped partway is put back when a World opens", "[editor][world-tag-changes]")
{
    TaggedProject project;
    const QHash<QString, QByteArray> original = project.ReadFiles();
    {
        WorldWorkspace workspace;
        FailingWriter writer;
        writer.FailedFile = OPEN_WORLD;
        writer.IsFailingAfterwards = true;
        project.Open(workspace);
        workspace.SetSaveWriter(writer);
        QString error;
        CHECK(ChangeTag(workspace, RENAMED, error) == false);
        workspace.SetSaveWriter(GetDefaultSaveWriter());
    }
    REQUIRE(QFile::exists(project.GetPath(PENDING_RECORD)) == true);
    REQUIRE(project.ReadFiles() != original);
    WorldWorkspace reopened;
    project.Open(reopened);
    CHECK(project.ReadFiles() == original);
    CHECK(reopened.Document().GetProjectTags() == QStringList{TAG, OTHER_TAG});
    CHECK(QFile::exists(project.GetPath(PENDING_RECORD)) == false);
}

TEST_CASE("Delete names the Worlds and entity counts, and Cancel changes nothing", "[editor][world-tag-changes]")
{
    TaggedProject project;
    WriteBytes(project.GetPath(QStringLiteral("scripts/stage.luau")),
               QByteArrayLiteral("-- first line\nlocal tag = \"Stage.Marker\"\n"));
    const QHash<QString, QByteArray> original = project.ReadFiles();
    WorldWorkspace workspace;
    project.Open(workspace);
    QDialog& dialog = ShowTags(workspace);
    QTreeWidget& list = FindWidget<QTreeWidget>(dialog, QStringLiteral("projectTagList"));
    REQUIRE(list.topLevelItemCount() == 2);
    CHECK(list.topLevelItem(0)->text(1) == QStringLiteral("2"));
    CHECK(list.topLevelItem(0)->text(2) == QStringLiteral("3"));
    CHECK(list.topLevelItem(1)->text(1) == QStringLiteral("0"));
    SaveEvidence(dialog, "LUDUS_PROJECT_TAGS_SCREENSHOT");

    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagDelete")).click();
    QMessageBox& confirmation = FindWidget<QMessageBox>(dialog, QStringLiteral("projectTagConfirmation"));
    CHECK(confirmation.informativeText().contains(QStringLiteral("stage.world.json (1 entity)")) == true);
    CHECK(confirmation.informativeText().contains(QStringLiteral("levels/hall.world.json (2 entities)")) == true);
    CHECK(confirmation.informativeText().contains(QStringLiteral("scripts/stage.luau:2")) == true);
    CHECK(confirmation.defaultButton() == confirmation.button(QMessageBox::Cancel));
    CHECK(FindWidget<QPushButton>(confirmation, QStringLiteral("projectTagDeleteConfirm")).text() ==
          QStringLiteral("Delete and remove from 3 entities"));
    SaveEvidence(confirmation, "LUDUS_PROJECT_TAG_DELETE_SCREENSHOT");
    confirmation.button(QMessageBox::Cancel)->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(project.ReadFiles() == original);
    CHECK(workspace.Document().GetProjectTags() == QStringList{TAG, OTHER_TAG});

    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagDelete")).click();
    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagDeleteConfirm")).click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(list.topLevelItemCount() == 1);
    CHECK(project.CountTagged(CLOSED_WORLD, TAG) == 0);
    CHECK(FindWidget<QLabel>(dialog, QStringLiteral("projectTagMessage"))
              .text()
              .contains(QStringLiteral("scripts/stage.luau:2")) == true);

    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagRestore")).click();
    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagRestoreConfirm")).click();
    CHECK(project.ReadFiles() == original);
    CHECK(list.topLevelItemCount() == 2);

    // An unused tag needs no list of changes.
    list.setCurrentItem(list.topLevelItem(1));
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagDelete")).click();
    CHECK(FindWidget<QPushButton>(dialog, QStringLiteral("projectTagDeleteConfirm")).text() ==
          QStringLiteral("Delete"));
}

TEST_CASE("Rename rejects an existing or invalid ID beside the field and keeps the typed text",
          "[editor][world-tag-changes]")
{
    TaggedProject project;
    const QHash<QString, QByteArray> original = project.ReadFiles();
    WorldWorkspace workspace;
    project.Open(workspace);
    QDialog& dialog = ShowTags(workspace);
    FindWidget<QPushButton>(dialog, QStringLiteral("projectTagRename")).click();
    QDialog& rename = FindWidget<QDialog>(dialog, QStringLiteral("projectTagRenameDialog"));
    QLineEdit& name = FindWidget<QLineEdit>(rename, QStringLiteral("projectTagNewId"));
    QLabel& problem = FindWidget<QLabel>(rename, QStringLiteral("projectTagRenameProblem"));
    QPushButton& confirm = FindWidget<QPushButton>(rename, QStringLiteral("projectTagRenameConfirm"));
    CHECK(problem.isHidden() == true);
    for (const QString& refused : {OTHER_TAG, QStringLiteral("light"), QStringLiteral("Bad..Tag"), TAG, QString()})
    {
        name.setText(refused);
        confirm.click();
        CHECK(problem.isHidden() == false);
        CHECK(problem.text().isEmpty() == false);
        CHECK(name.text() == refused);
        CHECK(project.ReadFiles() == original);
    }
    name.setText(OTHER_TAG);
    confirm.click();
    // The wrapped error must not push the World list out of the dialog.
    QApplication::processEvents();
    for (const QLabel* label : rename.findChildren<QLabel*>())
    {
        CHECK(label->height() >= label->heightForWidth(label->width()));
    }
    SaveEvidence(rename, "LUDUS_PROJECT_TAG_RENAME_SCREENSHOT");
    name.setText(RENAMED);
    confirm.click();
    CHECK(project.CountTagged(CLOSED_WORLD, RENAMED) == 2);
    CheckReopens(project, {RENAMED, OTHER_TAG});
}

TEST_CASE("Opening a World with a missing tag offers Restore tag and then opens it", "[editor][world-tag-changes]")
{
    TaggedProject project;
    WriteBytes(project.GetPath(PROJECT_TAG_FILE), EncodeProjectTags({OTHER_TAG}));
    const QByteArray world = ReadBytes(project.GetPath(OPEN_WORLD));
    WorldWorkspace workspace;
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(project.GetPath(OPEN_WORLD)) == false);
    QPushButton& restore = FindWidget<QPushButton>(workspace, QStringLiteral("worldRestoreTag"));
    CHECK(restore.isHidden() == false);
    CHECK(FindWidget<QLabel>(workspace, QStringLiteral("worldOpenProblemText")).text().contains(TAG) == true);
    SaveEvidence(FindWidget<QWidget>(workspace, QStringLiteral("worldOpenProblem")), "LUDUS_RESTORE_TAG_SCREENSHOT");
    restore.click();
    CHECK(workspace.Path() == project.GetPath(OPEN_WORLD));
    CHECK(workspace.Document().GetProjectTags() == QStringList{OTHER_TAG, TAG});
    CHECK(ReadBytes(project.GetPath(OPEN_WORLD)) == world);
    CHECK(FindWidget<QWidget>(workspace, QStringLiteral("worldOpenProblem")).isHidden() == true);

    // A component with values is not a tag, so its loss is not described as one.
    QByteArray unknown = world;
    unknown.replace(QByteArrayLiteral("\"Stage.Marker\":{}"), QByteArrayLiteral("\"Stage.Unknown\":{\"power\":1}"));
    REQUIRE(unknown != world);
    WriteBytes(project.GetPath(CLOSED_WORLD), unknown);
    REQUIRE(workspace.Open(project.GetPath(CLOSED_WORLD)) == false);
    CHECK(restore.isHidden() == true);
}

TEST_CASE("Restore tag returns to the open World's tag order so that World can still be saved",
          "[editor][world-tag-changes]")
{
    TaggedProject project;
    WorldWorkspace workspace;
    project.Open(workspace);
    WriteBytes(project.GetPath(PROJECT_TAG_FILE), EncodeProjectTags({OTHER_TAG}));
    REQUIRE(workspace.Open(project.GetPath(CLOSED_WORLD)) == false);
    FindWidget<QPushButton>(workspace, QStringLiteral("worldRestoreTag")).click();
    CHECK(workspace.Path() == project.GetPath(CLOSED_WORLD));
    CHECK(workspace.Document().GetProjectTags() == QStringList{TAG, OTHER_TAG});
}

TEST_CASE("A tag change stops before writing and names the World it cannot change", "[editor][world-tag-changes]")
{
    TaggedProject project;
    WorldWorkspace workspace;
    project.Open(workspace);
    QString blocked = CLOSED_WORLD;
    SECTION("unsaved edits in the open World")
    {
        QAction* addOrNull = workspace.findChild<QAction*>(QStringLiteral("worldAdd"));
        REQUIRE(addOrNull != nullptr);
        addOrNull->trigger();
        REQUIRE(workspace.Dirty() == true);
        blocked = OPEN_WORLD;
    }
    SECTION("the open World changed outside the Editor")
    {
        project.WriteWorld(OPEN_WORLD, 2);
        blocked = OPEN_WORLD;
    }
    SECTION("a World that is not valid JSON")
    {
        WriteBytes(project.GetPath(CLOSED_WORLD), QByteArrayLiteral("{"));
    }
    SECTION("a tagged World with another unknown component")
    {
        QByteArray bytes = ReadBytes(project.GetPath(CLOSED_WORLD));
        bytes.replace(QByteArrayLiteral("\"Stage.Marker\":{}"),
                      QByteArrayLiteral("\"Stage.Marker\":{},\"Stage.Unknown\":{\"power\":1}"));
        WriteBytes(project.GetPath(CLOSED_WORLD), bytes);
    }
    SECTION("unsaved text edits in a code tab")
    {
        workspace.setProperty("unsavedText", project.GetPath(CLOSED_WORLD));
        workspace.SetUnsavedTextSource(workspace, [](const QObject& context) {
            return QStringList{context.property("unsavedText").toString()};
        });
    }
    SECTION("unsaved edits from an earlier session")
    {
        WorldWorkspace other;
        project.Open(other, CLOSED_WORLD);
        QAction* addOrNull = other.findChild<QAction*>(QStringLiteral("worldAdd"));
        REQUIRE(addOrNull != nullptr);
        addOrNull->trigger();
        REQUIRE(QFile::exists(project.GetPath(CLOSED_WORLD) + QStringLiteral(".ludus-recovery")) == true);
    }
    SECTION("an unfinished World and grid save")
    {
        WriteBytes(GetWorldSaveRecordPath(project.GetPath(CLOSED_WORLD)), QByteArrayLiteral("record"));
    }
    const QHash<QString, QByteArray> before = project.ReadFiles();
    QString error;
    CHECK(ChangeTag(workspace, RENAMED, error) == false);
    CHECK(error.contains(blocked) == true);
    CHECK(project.ReadFiles() == before);
}

TEST_CASE("A World locked or changed after planning refuses the whole tag change", "[editor][world-tag-changes]")
{
    TaggedProject project;
    WorldWorkspace workspace;
    project.Open(workspace);
    WorldTagChange change;
    QString error;
    REQUIRE(workspace.PlanProjectTagChange(TAG, RENAMED, change, error) == true);
    CHECK(change.CountWorlds() == 2);
    CHECK(change.CountEntities() == 3);
    {
        QLockFile lock(project.GetPath(CLOSED_WORLD) + QStringLiteral(".ludus-editor-lock"));
        REQUIRE(lock.tryLock(0) == true);
        const QHash<QString, QByteArray> before = project.ReadFiles();
        CHECK(workspace.ApplyProjectTagChange(change, error) == false);
        CHECK(error.contains(CLOSED_WORLD) == true);
        CHECK(project.ReadFiles() == before);
    }
    project.WriteWorld(CLOSED_WORLD, 1);
    const QHash<QString, QByteArray> before = project.ReadFiles();
    CHECK(workspace.ApplyProjectTagChange(change, error) == false);
    CHECK(error.contains(CLOSED_WORLD) == true);
    CHECK(project.ReadFiles() == before);
}

TEST_CASE("A full schema still accepts a renamed tag and indented Worlds stay indented", "[editor][world-tag-changes]")
{
    TaggedProject project;
    project.WriteWorld(CLOSED_WORLD, 2, true);
    WorldWorkspace workspace;
    project.Open(workspace);
    QString error;
    while (workspace.Document().Schema().value(QStringLiteral("components")).toArray().size() <
           WorldDocument::MAX_SCHEMA_COMPONENTS)
    {
        const qsizetype next = workspace.Document().GetProjectTags().size();
        REQUIRE(workspace.CreateProjectTag(QStringLiteral("Extra.Tag%1").arg(next), error) == true);
    }
    REQUIRE(ChangeTag(workspace, RENAMED, error) == true);
    CHECK(workspace.Document().GetProjectTags().first() == RENAMED);
    const QByteArray bytes = ReadBytes(project.GetPath(CLOSED_WORLD));
    CHECK(bytes == QJsonDocument::fromJson(bytes).toJson(QJsonDocument::Indented));
    CHECK(project.CountTagged(CLOSED_WORLD, RENAMED) == 2);
}

TEST_CASE("Tag references list scripts, shaders and World Data that name the whole tag", "[editor][world-tag-changes]")
{
    TaggedProject project;
    WriteBytes(project.GetPath(QStringLiteral("graphs/room/pass.lusl")),
               QByteArrayLiteral("// Stage.MarkerWide\n// Stage.Marker\n"));
    WriteBytes(project.GetPath(QStringLiteral("graphs/room/ludus.world-data.json")),
               QByteArrayLiteral("{\"tag\":\"Stage.Marker\"}"));
    WriteBytes(project.GetPath(QStringLiteral("scripts/a.luau")), QByteArrayLiteral("x = Stage.Marker\n"));
    WriteBytes(project.GetPath(QStringLiteral("out/generated.json")), QByteArrayLiteral("\"Stage.Marker\""));
    const WorldTagReferences references = FindWorldTagReferences(project.Root, TAG, {});
    CHECK(references.IsComplete == true);
    CHECK(references.Places == QStringList{QStringLiteral("graphs/room/ludus.world-data.json:1"),
                                           QStringLiteral("graphs/room/pass.lusl:2")});
}
