#include "filesystem_fixture.h"

#include "internal/path_text.h"
#include "internal/project_explorer.h"
#include "internal/project_files.h"
#include "internal/project_restore.h"

#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QSignalSpy>
#include <QSize>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

using namespace ludus::editor;
namespace
{
void WriteExplorerFile(const QString& path, const QByteArray& bytes = "saved bytes")
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}
QByteArray ReadExplorerFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}
QTreeWidgetItem* FindExplorerItem(QTreeWidgetItem* parent, const QString& label)
{
    for (ludus::foundation::int32 i = 0; i < parent->childCount(); ++i)
    {
        QTreeWidgetItem* item = parent->child(i);
        if (item->text(0) == label)
        {
            return item;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("Project files preserve destinations and reject escape and child symlinks", "[editor][project-explorer]")
{
    QTemporaryDir project;
    QTemporaryDir outside;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString source = QDir(root).filePath(QStringLiteral("first.slang"));
    WriteExplorerFile(source);
    QString error;
    ProjectFileResult result{ .Path = QStringLiteral("unchanged"), .Error = {} };
    CHECK(ProjectFiles::Create(root, QStringLiteral("first.slang"), "replacement", error) == false);
    CHECK(ReadExplorerFile(source) == "saved bytes");
    CHECK(ProjectFiles::Create(root, QStringLiteral("../escape.slang"), "bad", error) == false);
    CHECK(ProjectFiles::Create(root, QDir(outside.path()).filePath(QStringLiteral("escape.slang")), "bad", error) ==
          false);
    REQUIRE(CreateTestSymbolicLink(outside.path(), QDir(root).filePath(QStringLiteral("linked"))) == true);
    CHECK(ProjectFiles::Create(root, QStringLiteral("linked/escape.slang"), "bad", error) == false);
    const QString external = QDir(outside.path()).filePath(QStringLiteral("external.slang"));
    WriteExplorerFile(external, "external shader");
    CHECK(ProjectFiles::Add(root,
                            QDir(root).filePath(QStringLiteral("linked/external.slang")),
                            QStringLiteral("escaped.slang"),
                            error) == false);
    REQUIRE(ProjectFiles::Add(root, external, QStringLiteral("imported.slang"), error) == true);
    CHECK(ReadExplorerFile(QDir(root).filePath(QStringLiteral("imported.slang"))) == "external shader");
    CHECK(ProjectFiles::Duplicate(root, source, QStringLiteral("../escape"), false, result) == false);
    CHECK(result.Path == QStringLiteral("unchanged"));
    REQUIRE(ProjectFiles::Duplicate(root, source, QStringLiteral("second.slang"), false, result) == true);
    CHECK(ReadExplorerFile(result.Path) == ReadExplorerFile(source));
    CHECK(ProjectFiles::Duplicate(root, source, QStringLiteral("second.slang"), false, result) == false);
    REQUIRE(CreateTestSymbolicLink(source, QDir(root).filePath(QStringLiteral("alias.slang"))) == true);
    CHECK(ProjectFiles::Remove(root, QDir(root).filePath(QStringLiteral("alias.slang")), result) == false);
    REQUIRE(ProjectFiles::Remove(root, source, result) == true);
    CHECK(QFileInfo(source).exists() == false);
    CHECK(ReadExplorerFile(result.Path) == "saved bytes");
    CHECK(result.Path.contains(QStringLiteral("/.ludus-trash/")) == true);
}

TEST_CASE("Render graph duplicates stage a complete package and roll back refused copies", "[editor][project-explorer]")
{
    QTemporaryDir project;
    QTemporaryDir outside;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString graph = QDir(root).filePath(QStringLiteral("graphs/main/main.lurender.json"));
    WriteExplorerFile(graph, "{\"configurations\":{}}");
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("graphs/main/shaders/color.slang")), "shader");
    ProjectFileResult result;
    REQUIRE(ProjectFiles::Duplicate(root, graph, QStringLiteral("main_copy"), true, result) == true);
    CHECK(result.Path == QDir(root).filePath(QStringLiteral("graphs/main_copy/main.lurender.json")));
    CHECK(ReadExplorerFile(result.Path) == ReadExplorerFile(graph));
    CHECK(ReadExplorerFile(QDir(root).filePath(QStringLiteral("graphs/main_copy/shaders/color.slang"))) == "shader");
    REQUIRE(CreateTestSymbolicLink(outside.path(), QDir(root).filePath(QStringLiteral("graphs/main/external"))) ==
            true);
    const QString previous = result.Path;
    CHECK(ProjectFiles::Duplicate(root, graph, QStringLiteral("refused"), true, result) == false);
    CHECK(result.Path == previous);
    CHECK(QFileInfo(QDir(root).filePath(QStringLiteral("graphs/refused"))).exists() == false);
    CHECK(QDir(root)
              .entryList({QStringLiteral(".ludus-copy-*")}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)
              .isEmpty() == true);
    QFile oversized(QDir(root).filePath(QStringLiteral("oversized.slang")));
    REQUIRE(oversized.open(QIODevice::WriteOnly) == true);
    REQUIRE(oversized.resize(ProjectFiles::MAX_COPY_BYTES + 1) == true);
    oversized.close();
    CHECK(ProjectFiles::Duplicate(root, oversized.fileName(), QStringLiteral("oversized_copy.slang"), false, result) ==
          false);
    CHECK(QFileInfo(QDir(root).filePath(QStringLiteral("oversized_copy.slang"))).exists() == false);
    // A recovery folder redirected outside the project cannot receive a removed file.
    REQUIRE(CreateTestSymbolicLink(outside.path(), QDir(root).filePath(QStringLiteral(".ludus-trash"))) == true);
    CHECK(ProjectFiles::Remove(root, graph, result) == false);
    CHECK(QFileInfo(graph).isFile() == true);
}

TEST_CASE("Removing a render graph folder keeps the complete directory together in recovery",
          "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString graph = directory.filePath(QStringLiteral("graphs/Lighting/library.lurender.json"));
    const QString sibling = directory.filePath(QStringLiteral("graphs/LightingCopy/main.lurender.json"));
    WriteExplorerFile(sibling, "sibling");
    WriteExplorerFile(graph, "library");
    WriteExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/main.lurender.json")), "main");
    WriteExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/shaders/light.lusl")), "light");
    WriteExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/.notes")), "hidden");
    REQUIRE(directory.mkpath(QStringLiteral("graphs/Lighting/empty")) == true);
    ProjectFileResult result;
    REQUIRE(ProjectFiles::RemoveRenderGraphFolder(root, graph, result) == true);
    CHECK(directory.exists(QStringLiteral("graphs/Lighting")) == false);
    CHECK(ReadExplorerFile(sibling) == "sibling");
    CHECK(result.Path.startsWith(directory.filePath(QStringLiteral(".ludus-trash/removal-"))) == true);
    CHECK(result.Path.endsWith(QStringLiteral("/graphs/Lighting")) == true);
    const QDir recovery(result.Path);
    CHECK(ReadExplorerFile(recovery.filePath(QStringLiteral("library.lurender.json"))) == "library");
    CHECK(ReadExplorerFile(recovery.filePath(QStringLiteral("main.lurender.json"))) == "main");
    CHECK(ReadExplorerFile(recovery.filePath(QStringLiteral("shaders/light.lusl"))) == "light");
    CHECK(ReadExplorerFile(recovery.filePath(QStringLiteral(".notes"))) == "hidden");
    CHECK(recovery.exists(QStringLiteral("empty")) == true);
    const QString previous = result.Path;
    CHECK(ProjectFiles::RemoveRenderGraphFolder(root, graph, result) == false);
    CHECK(result.Path == previous);

    QString error;
    const QFileInfoList history = ProjectFiles::GetRemovals(root, error);
    REQUIRE(history.size() == 1);
    const ProjectRemoval removal = ProjectFiles::InspectRemoval(root, history.first().fileName());
    REQUIRE(removal.WholeFolder == QStringLiteral("graphs/Lighting"));
    CHECK(removal.Files.contains(QStringLiteral("graphs/Lighting/.notes")) == true);
    REQUIRE(directory.mkdir(removal.WholeFolder) == true);
    CHECK(ProjectFiles::Restore(root, removal, error) == false);
    CHECK(error.contains(removal.WholeFolder) == true);
    CHECK(ReadExplorerFile(recovery.filePath(QStringLiteral("library.lurender.json"))) == "library");
    REQUIRE(directory.rmdir(removal.WholeFolder) == true);
    REQUIRE(ProjectFiles::Restore(root, removal, error) == true);
    CHECK(ReadExplorerFile(graph) == "library");
    CHECK(ReadExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/main.lurender.json"))) == "main");
    CHECK(ReadExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/shaders/light.lusl"))) == "light");
    CHECK(ReadExplorerFile(directory.filePath(QStringLiteral("graphs/Lighting/.notes"))) == "hidden");
    CHECK(directory.exists(QStringLiteral("graphs/Lighting/empty")) == true);
    CHECK(ProjectFiles::GetRemovals(root, error).isEmpty() == true);
}

TEST_CASE("Restore previews each removal separately and never moves part of a conflicting selection",
          "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString first = directory.filePath(QStringLiteral("a/main.lurender.json"));
    const QString second = directory.filePath(QStringLiteral("b/main.lurender.json"));
    const QString shader = directory.filePath(QStringLiteral("light.slang"));
    const QByteArray bytes("a\0b", 3);
    WriteExplorerFile(first, "first");
    WriteExplorerFile(second, "second");
    WriteExplorerFile(shader, bytes);
    ProjectFileResult result;
    REQUIRE(ProjectFiles::Remove(root, QStringList{first, second}, result) == true);
    const QDir graphs(result.Path);
    REQUIRE(ProjectFiles::Remove(root, shader, result) == true);
    ProjectRestoreDialog dialog(root, nullptr);
    QComboBox* historyOrNull = dialog.findChild<QComboBox*>(QStringLiteral("projectRemovalHistory"));
    QListWidget* filesOrNull = dialog.findChild<QListWidget*>(QStringLiteral("projectRemovalFiles"));
    REQUIRE(historyOrNull != nullptr);
    REQUIRE(filesOrNull != nullptr);
    REQUIRE(historyOrNull->count() == 2);
    const int index = historyOrNull->findData(graphs.dirName());
    REQUIRE(index >= 0);
    historyOrNull->setCurrentIndex(index);
    CHECK(QDateTime::fromString(historyOrNull->currentText(), QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")).isValid() ==
          true);
    REQUIRE(filesOrNull->count() == 2);
    CHECK(filesOrNull->item(0)->text() == QStringLiteral("a/main.lurender.json"));
    CHECK(filesOrNull->item(1)->text() == QStringLiteral("b/main.lurender.json"));
    QString error;
    WriteExplorerFile(second, "keep me");
    REQUIRE(ProjectFiles::Restore(root, dialog.GetRemoval(), error) == false);
    CHECK(error.contains(QStringLiteral("b/main.lurender.json")) == true);
    CHECK(error.contains(QStringLiteral("Rename")) == true);
    CHECK(QFileInfo::exists(first) == false);
    CHECK(ReadExplorerFile(second) == "keep me");
    CHECK(ReadExplorerFile(graphs.filePath(QStringLiteral("a/main.lurender.json"))) == "first");
    CHECK(ReadExplorerFile(graphs.filePath(QStringLiteral("b/main.lurender.json"))) == "second");
    REQUIRE(QFile::remove(second) == true);
    REQUIRE(directory.rmdir(QStringLiteral("a")) == true);
    REQUIRE(ProjectFiles::Restore(root, dialog.GetRemoval(), error) == true);
    CHECK(ReadExplorerFile(first) == "first");
    CHECK(ReadExplorerFile(second) == "second");
    CHECK(QFileInfo::exists(shader) == false);
    historyOrNull->setCurrentIndex(1 - index);
    REQUIRE(filesOrNull->count() == 1);
    REQUIRE(ProjectFiles::Restore(root, dialog.GetRemoval(), error) == true);
    CHECK(ReadExplorerFile(shader) == bytes);
    CHECK(ProjectFiles::GetRemovals(root, error).isEmpty() == true);
}

TEST_CASE("Restore rejects changed history and links on either side of the move", "[editor][project-explorer]")
{
    QTemporaryDir project;
    QTemporaryDir outside;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString path = directory.filePath(QStringLiteral("shaders/light.slang"));
    WriteExplorerFile(path);
    ProjectFileResult result;
    REQUIRE(ProjectFiles::Remove(root, path, result) == true);
    QString error;
    const QFileInfoList history = ProjectFiles::GetRemovals(root, error);
    REQUIRE(history.size() == 1);
    const ProjectRemoval removal = ProjectFiles::InspectRemoval(root, history.first().fileName());
    REQUIRE(directory.rmdir(QStringLiteral("shaders")) == true);
    REQUIRE(CreateTestSymbolicLink(outside.path(), directory.filePath(QStringLiteral("shaders"))) == true);
    CHECK(ProjectFiles::Restore(root, removal, error) == false);
    CHECK(QDir(outside.path()).exists(QStringLiteral("light.slang")) == false);
    CHECK(ReadExplorerFile(result.Path) == "saved bytes");
    CHECK(error.contains(QStringLiteral("shaders")) == true);
    const QDir recovery(history.first().filePath());
    WriteExplorerFile(recovery.filePath(QStringLiteral("extra.slang")));
    CHECK(ProjectFiles::Restore(root, removal, error) == false);
    CHECK(error.contains(QStringLiteral("changed")) == true);
    CHECK(directory.exists(QStringLiteral("extra.slang")) == false);
    REQUIRE(CreateTestSymbolicLink(outside.path(), recovery.filePath(QStringLiteral("linked"))) == true);
    CHECK(ProjectFiles::InspectRemoval(root, removal.Name).Error.isEmpty() == false);
    CHECK(ProjectFiles::InspectRemoval(root, QStringLiteral("removal-foo/../..")).Error.isEmpty() == false);
    CHECK(ReadExplorerFile(result.Path) == "saved bytes");
}

TEST_CASE("Restore reads legacy removals and refuses a redirected history", "[editor][project-explorer]")
{
    QTemporaryDir project;
    QTemporaryDir redirected;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString history = directory.filePath(QStringLiteral(".ludus-trash"));
    WriteExplorerFile(QDir(history).filePath(QStringLiteral("removal-legacy/old/main.lurender.json")), "legacy");
    QString error;
    const ProjectRemoval legacy = ProjectFiles::InspectRemoval(root, QStringLiteral("removal-legacy"));
    REQUIRE(ProjectFiles::Restore(root, legacy, error) == true);
    CHECK(ReadExplorerFile(directory.filePath(QStringLiteral("old/main.lurender.json"))) == "legacy");
    REQUIRE(CreateTestSymbolicLink(history, redirected.filePath(QStringLiteral(".ludus-trash"))) == true);
    CHECK(ProjectFiles::GetRemovals(redirected.path(), error).isEmpty() == true);
    CHECK(error.isEmpty() == false);
}

TEST_CASE("Graph folder removal rejects root, stale, non-graph and redirected targets", "[editor][project-explorer]")
{
    QTemporaryDir project;
    QTemporaryDir outside;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString top = directory.filePath(QStringLiteral("main.lurender.json"));
    const QString shader = directory.filePath(QStringLiteral("graphs/Test/shader.slang"));
    const QString graph = directory.filePath(QStringLiteral("graphs/Test/main.lurender.json"));
    const QString external = QDir(outside.path()).filePath(QStringLiteral("main.lurender.json"));
    WriteExplorerFile(top);
    WriteExplorerFile(shader);
    WriteExplorerFile(external);
    REQUIRE(CreateTestSymbolicLink(outside.path(), directory.filePath(QStringLiteral("linked"))) == true);
    ProjectFileResult result;
    for (const QString& path :
         {top, shader, graph, external, directory.filePath(QStringLiteral("linked/main.lurender.json"))})
    {
        CHECK(ProjectFiles::RemoveRenderGraphFolder(root, path, result) == false);
    }
    WriteExplorerFile(graph);
    REQUIRE(CreateTestSymbolicLink(outside.path(), directory.filePath(QStringLiteral(".ludus-trash"))) == true);
    CHECK(ProjectFiles::RemoveRenderGraphFolder(root, graph, result) == false);
    CHECK(QFileInfo::exists(top) == true);
    CHECK(QFileInfo::exists(shader) == true);
    CHECK(QFileInfo::exists(graph) == true);
    CHECK(QFileInfo::exists(external) == true);
}

TEST_CASE("Bulk removal rejects a stale selection before moving any project file", "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir directory(root);
    const QString first = directory.filePath(QStringLiteral("first.lurender.json"));
    const QString second = directory.filePath(QStringLiteral("second.lurender.json"));
    const QString missing = directory.filePath(QStringLiteral("missing.lurender.json"));
    WriteExplorerFile(first);
    WriteExplorerFile(second);
    ProjectFileResult result;
    CHECK(ProjectFiles::Remove(root, QStringList{first, second, missing}, result) == false);
    CHECK(ReadExplorerFile(first) == "saved bytes");
    CHECK(ReadExplorerFile(second) == "saved bytes");
    CHECK(QFileInfo::exists(directory.filePath(QStringLiteral(".ludus-trash"))) == false);
}

TEST_CASE("A single graph row offers folder removal separately from file removal", "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString graph = QDir(root).filePath(QStringLiteral("graphs/Lighting/main.lurender.json"));
    WriteExplorerFile(graph);
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("graphs/Lighting/library.lurender.json")));
    ProjectExplorer explorer;
    explorer.SetProject(root, QStringLiteral("Test"));
    explorer.resize(600, 600);
    explorer.show();
    QApplication::processEvents();
    QTreeWidget* treeOrNull = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(treeOrNull != nullptr);
    QTreeWidgetItem* graphsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Render Graphs"));
    REQUIRE(graphsOrNull != nullptr);
    QTreeWidgetItem* packageOrNull = FindExplorerItem(graphsOrNull, QStringLiteral("Lighting"));
    REQUIRE(packageOrNull != nullptr);
    packageOrNull->setExpanded(true);
    QTreeWidgetItem* mainOrNull = FindExplorerItem(packageOrNull, QStringLiteral("main"));
    REQUIRE(mainOrNull != nullptr);
    const QPoint position = treeOrNull->visualItemRect(mainOrNull).center();
    QContextMenuEvent contextMenu(QContextMenuEvent::Mouse, position, treeOrNull->viewport()->mapToGlobal(position));
    QApplication::sendEvent(treeOrNull->viewport(), &contextMenu);
    QMenu* menuOrNull = explorer.findChild<QMenu*>(QStringLiteral("projectExplorerContextMenu"));
    REQUIRE(menuOrNull != nullptr);
    QAction* folderOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemoveGraphFolder"));
    QAction* fileOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemove"));
    REQUIRE(folderOrNull != nullptr);
    REQUIRE(fileOrNull != nullptr);
    QSignalSpy requests(&explorer, &ProjectExplorer::RemoveRequested);
    folderOrNull->trigger();
    fileOrNull->trigger();
    REQUIRE(requests.size() == 2);
    CHECK(requests.first().at(1).toStringList() == QStringList{graph});
    CHECK(requests.first().at(2).toBool() == true);
    CHECK(requests.last().at(2).toBool() == false);
    menuOrNull->close();
}

TEST_CASE("A collapsed render graph directory offers only whole-folder removal and refresh",
          "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString graph = QDir(root).filePath(QStringLiteral("graphs/Lighting/main.lurender.json"));
    const QString library = QDir(root).filePath(QStringLiteral("graphs/Lighting/library.lurender.json"));
    WriteExplorerFile(graph);
    WriteExplorerFile(library);
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("other/Lighting/main.lurender.json")));
    ProjectExplorer explorer;
    explorer.SetProject(root, QStringLiteral("Test"));
    explorer.resize(600, 600);
    explorer.show();
    QApplication::processEvents();
    QTreeWidget* treeOrNull = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(treeOrNull != nullptr);
    QTreeWidgetItem* graphsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Render Graphs"));
    REQUIRE(graphsOrNull != nullptr);
    REQUIRE(graphsOrNull->childCount() == 2);
    QTreeWidgetItem* folder = graphsOrNull->child(0);
    CHECK(folder->text(0) == QStringLiteral("Lighting"));
    CHECK(folder->data(0, DOCUMENT_QUALIFIER_ROLE).toString() == QStringLiteral("graphs"));
    CHECK(graphsOrNull->child(1)->data(0, DOCUMENT_QUALIFIER_ROLE).toString() == QStringLiteral("other"));
    CHECK(folder->isExpanded() == false);
    REQUIRE(folder->childCount() == 2);
    CHECK(folder->child(0)->text(0) == QStringLiteral("library"));
    CHECK(folder->child(1)->text(0) == QStringLiteral("main"));
    treeOrNull->setCurrentItem(graphsOrNull->child(1));
    const QPoint position = treeOrNull->visualItemRect(folder).center();
    QContextMenuEvent contextMenu(QContextMenuEvent::Mouse, position, treeOrNull->viewport()->mapToGlobal(position));
    QApplication::sendEvent(treeOrNull->viewport(), &contextMenu);
    QMenu* menuOrNull = explorer.findChild<QMenu*>(QStringLiteral("projectExplorerContextMenu"));
    REQUIRE(menuOrNull != nullptr);
    CHECK(menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerOpen")) == nullptr);
    CHECK(menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerDuplicate")) == nullptr);
    CHECK(menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemove")) == nullptr);
    QAction* removeOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemoveGraphFolder"));
    REQUIRE(removeOrNull != nullptr);
    QSignalSpy requests(&explorer, &ProjectExplorer::RemoveRequested);
    removeOrNull->trigger();
    REQUIRE(requests.size() == 1);
    CHECK(requests.first().at(0).value<ProjectItemKind>() == ProjectItemKind::RenderGraph);
    CHECK(requests.first().at(1).toStringList() == QStringList{library});
    CHECK(requests.first().at(2).toBool() == true);
    explorer.SetProject({}, {});
    removeOrNull->trigger();
    CHECK(requests.size() == 1);
    menuOrNull->close();
}

TEST_CASE("Graph folder search and refresh retain selection and expansion by path", "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString local = QDir(root).filePath(QStringLiteral("local.lurender.json"));
    const QString first = QDir(root).filePath(QStringLiteral("a/Shared/main.lurender.json"));
    const QString second = QDir(root).filePath(QStringLiteral("b/Shared/main.lurender.json"));
    const QString library = QDir(root).filePath(QStringLiteral("b/Shared/library.lurender.json"));
    for (const QString& path : {local, first, second, library})
    {
        WriteExplorerFile(path);
    }
    ProjectExplorer explorer;
    explorer.SetProject(root, QStringLiteral("Test"));
    QTreeWidget* treeOrNull = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    QLineEdit* filterOrNull = explorer.findChild<QLineEdit*>(QStringLiteral("projectExplorerFilter"));
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(filterOrNull != nullptr);
    QTreeWidgetItem* graphsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Render Graphs"));
    REQUIRE(graphsOrNull != nullptr);
    REQUIRE(graphsOrNull->childCount() == 3);
    CHECK(graphsOrNull->child(0)->text(0) == QStringLiteral("local"));
    CHECK(explorer.GetFiles(ProjectItemKind::RenderGraph) == QStringList{local, first, library, second});
    graphsOrNull->child(1)->setExpanded(true);
    treeOrNull->setCurrentItem(graphsOrNull->child(2));
    filterOrNull->setText(QStringLiteral("library.lurender.json"));
    CHECK(graphsOrNull->child(0)->isHidden() == true);
    CHECK(graphsOrNull->child(1)->isHidden() == true);
    CHECK(graphsOrNull->child(2)->isHidden() == false);
    CHECK(graphsOrNull->child(2)->isExpanded() == true);
    CHECK(graphsOrNull->child(2)->child(1)->isHidden() == true);
    explorer.Refresh();
    graphsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Render Graphs"));
    REQUIRE(graphsOrNull != nullptr);
    REQUIRE(graphsOrNull->childCount() == 3);
    CHECK(graphsOrNull->child(2)->isSelected() == true);
    CHECK(graphsOrNull->child(2)->isExpanded() == true);
    filterOrNull->setText(QStringLiteral("b/Shared/"));
    CHECK(graphsOrNull->child(1)->isHidden() == true);
    CHECK(graphsOrNull->child(2)->child(1)->isHidden() == false);
    filterOrNull->clear();
    CHECK(graphsOrNull->child(1)->isHidden() == false);
    CHECK(graphsOrNull->child(1)->isExpanded() == true);
    CHECK(graphsOrNull->child(2)->isExpanded() == false);
    QSignalSpy opens(&explorer, &ProjectExplorer::OpenRequested);
    REQUIRE(explorer.ActivateItem(ProjectItemKind::RenderGraph, second) == true);
    REQUIRE(opens.size() == 1);
    CHECK(opens.first().at(1).toString() == second);
}

TEST_CASE("Refresh keeps the scrolled place and the keyboard's row", "[editor][project-explorer]")
{
    constexpr ludus::foundation::int32 WORLD_COUNT = 60;
    constexpr ludus::foundation::int32 TOP_WORLD = 30;
    constexpr ludus::foundation::int32 CURRENT_WORLD = 32;
    constexpr ludus::foundation::int32 NAME_DIGITS = 2;
    constexpr ludus::foundation::int32 DECIMAL_BASE = 10;
    constexpr QSize EXPLORER_SIZE(300, 320);
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const auto getWorldName = [](ludus::foundation::int32 index) {
        return QStringLiteral("world-%1").arg(index, NAME_DIGITS, DECIMAL_BASE, QLatin1Char('0'));
    };
    const auto getWorldPath = [&root](const QString& name) {
        return QDir(root).filePath(name + QStringLiteral(".world.json"));
    };
    for (ludus::foundation::int32 index = 0; index < WORLD_COUNT; ++index)
    {
        WriteExplorerFile(getWorldPath(getWorldName(index)));
    }
    ProjectExplorer explorer;
    explorer.resize(EXPLORER_SIZE);
    explorer.SetProject(root, QStringLiteral("Test"));
    explorer.show();
    QTreeWidget* treeOrNull = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(treeOrNull != nullptr);
    const auto findWorld = [treeOrNull](const QString& name) {
        QTreeWidgetItem* worldsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Worlds"));
        REQUIRE(worldsOrNull != nullptr);
        return FindExplorerItem(worldsOrNull, name);
    };
    const auto getTopName = [treeOrNull]() {
        const QTreeWidgetItem* topOrNull = treeOrNull->itemAt(QPoint(1, 1));
        return topOrNull == nullptr ? QString() : topOrNull->text(0);
    };
    treeOrNull->setCurrentItem(findWorld(getWorldName(CURRENT_WORLD)));
    treeOrNull->scrollToItem(findWorld(getWorldName(TOP_WORLD)), QAbstractItemView::PositionAtTop);
    REQUIRE(getTopName() == getWorldName(TOP_WORLD));

    SECTION("nothing changed on disk")
    {
        explorer.Refresh();
        CHECK(getTopName() == getWorldName(TOP_WORLD));
        REQUIRE(treeOrNull->currentItem() != nullptr);
        CHECK(treeOrNull->currentItem()->text(0) == getWorldName(CURRENT_WORLD));
        CHECK(treeOrNull->selectedItems().size() == 1);
        // The arrow keys go on from that row instead of starting again at the top of the tree.
        QTest::keyClick(treeOrNull, Qt::Key_Down);
        REQUIRE(treeOrNull->currentItem() != nullptr);
        CHECK(treeOrNull->currentItem()->text(0) == getWorldName(CURRENT_WORLD + 1));
        CHECK(getTopName() == getWorldName(TOP_WORLD));
    }
    SECTION("a file appears above the visible rows")
    {
        WriteExplorerFile(getWorldPath(QStringLiteral("added")));
        explorer.Refresh();
        REQUIRE(findWorld(QStringLiteral("added")) != nullptr);
        CHECK(getTopName() == getWorldName(TOP_WORLD));
    }
    SECTION("the top row's file is gone")
    {
        REQUIRE(QFile::remove(getWorldPath(getWorldName(TOP_WORLD))) == true);
        explorer.Refresh();
        CHECK(getTopName() == getWorldName(TOP_WORLD + 1));
        REQUIRE(treeOrNull->currentItem() != nullptr);
        CHECK(treeOrNull->currentItem()->text(0) == getWorldName(CURRENT_WORLD));
    }
    SECTION("the current row's file is gone")
    {
        REQUIRE(QFile::remove(getWorldPath(getWorldName(CURRENT_WORLD))) == true);
        explorer.Refresh();
        CHECK(getTopName() == getWorldName(TOP_WORLD));
        CHECK(treeOrNull->selectedItems().isEmpty() == true);
    }
    SECTION("the current row is hidden in a collapsed category")
    {
        QTreeWidgetItem* worldsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Worlds"));
        REQUIRE(worldsOrNull != nullptr);
        worldsOrNull->setExpanded(false);
        explorer.Refresh();
        worldsOrNull = FindExplorerItem(treeOrNull->topLevelItem(0), QStringLiteral("Worlds"));
        REQUIRE(worldsOrNull != nullptr);
        CHECK(worldsOrNull->isExpanded() == false);
        CHECK(getTopName() == QStringLiteral("Test"));
    }
    SECTION("the project shares its name with the current category")
    {
        ProjectExplorer namesake;
        namesake.SetProject(root, QStringLiteral("Worlds"));
        QTreeWidget* namesakeTreeOrNull = namesake.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
        REQUIRE(namesakeTreeOrNull != nullptr);
        QTreeWidgetItem* categoryOrNull =
            FindExplorerItem(namesakeTreeOrNull->topLevelItem(0), QStringLiteral("Worlds"));
        REQUIRE(categoryOrNull != nullptr);
        REQUIRE(categoryOrNull->parent() != nullptr);
        namesakeTreeOrNull->setCurrentItem(categoryOrNull);
        namesake.Refresh();
        REQUIRE(namesakeTreeOrNull->currentItem() != nullptr);
        CHECK(namesakeTreeOrNull->currentItem()->parent() == namesakeTreeOrNull->topLevelItem(0));
    }
    SECTION("another project starts at its top")
    {
        QTemporaryDir other;
        const QString otherRoot = QFileInfo(other.path()).canonicalFilePath();
        for (ludus::foundation::int32 index = 0; index < WORLD_COUNT; ++index)
        {
            WriteExplorerFile(QDir(otherRoot).filePath(getWorldName(index) + QStringLiteral(".world.json")));
        }
        explorer.SetProject(otherRoot, QStringLiteral("Other"));
        CHECK(getTopName() == QStringLiteral("Other"));
    }
}

TEST_CASE("Explorer menus target the clicked file and expose each authoring category", "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("first.world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("second.world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("scripts/test.luau")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral(".ludus-trash/old.world.json")));
    ProjectExplorer explorer;
    explorer.SetProject(root, QStringLiteral("Test"));
    explorer.resize(600, 600);
    explorer.show();
    QApplication::processEvents();
    QTreeWidget* tree = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    CHECK(explorer.GetFiles(ProjectItemKind::World).size() == 2);
    CHECK(explorer.GetFiles(ProjectItemKind::Scripts).size() == 1);
    QTreeWidgetItem* worlds = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Worlds"));
    REQUIRE(worlds != nullptr);
    REQUIRE(worlds->childCount() == 2);
    tree->setCurrentItem(worlds->child(0));
    QSignalSpy requests(&explorer, &ProjectExplorer::ActionRequested);
    const QPoint position = tree->visualItemRect(worlds->child(1)).center();
    QContextMenuEvent contextMenu(QContextMenuEvent::Mouse, position, tree->viewport()->mapToGlobal(position));
    QApplication::sendEvent(tree->viewport(), &contextMenu);
    QMenu* menu = explorer.findChild<QMenu*>(QStringLiteral("projectExplorerContextMenu"));
    REQUIRE(menu != nullptr);
    QAction* duplicate = menu->findChild<QAction*>(QStringLiteral("projectExplorerDuplicate"));
    REQUIRE(duplicate != nullptr);
    REQUIRE(duplicate->isEnabled() == true);
    duplicate->trigger();
    REQUIRE(requests.size() == 1);
    CHECK(requests.first().at(2).toString() == QDir(root).filePath(QStringLiteral("second.world.json")));
    QAction* restoreOrNull = menu->findChild<QAction*>(QStringLiteral("projectExplorerRestore"));
    REQUIRE(restoreOrNull != nullptr);
    restoreOrNull->trigger();
    REQUIRE(requests.size() == 2);
    CHECK(requests.last().first().value<ProjectItemAction>() == ProjectItemAction::Restore);
    menu->close();
    QToolButton* add = explorer.findChild<QToolButton*>(QStringLiteral("projectExplorerAdd"));
    REQUIRE(add != nullptr);
    Q_EMIT add->menu()->aboutToShow();
    for (const QString& name : {QStringLiteral("projectExplorerNewWorld"),
                                QStringLiteral("projectExplorerNewRenderGraph"),
                                QStringLiteral("projectExplorerNewShader"),
                                QStringLiteral("projectExplorerNewScript"),
                                QStringLiteral("projectExplorerImportAudio"),
                                QStringLiteral("projectExplorerImportContent"),
                                QStringLiteral("projectExplorerNewSound"),
                                QStringLiteral("projectExplorerNewMusic")})
    {
        REQUIRE(add->menu()->findChild<QAction*>(name) != nullptr);
    }
    QAction* newWorld = add->menu()->findChild<QAction*>(QStringLiteral("projectExplorerNewWorld"));
    explorer.SetProject({}, {});
    requests.clear();
    newWorld->trigger();
    CHECK(requests.isEmpty() == true);
}

TEST_CASE("Without a project the explorer lists only its hint, not the Configuration item",
          "[editor][project-explorer]")
{
    ProjectExplorer explorer;
    explorer.SetProject({}, {});
    QTreeWidget* tree = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    CHECK(tree->topLevelItemCount() == 0);

    QTemporaryDir project;
    explorer.SetProject(QFileInfo(project.path()).canonicalFilePath(), QStringLiteral("Test"));
    bool hasConfiguration = false;
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        hasConfiguration = hasConfiguration == true || (*iterator)->text(0) == QStringLiteral("Configuration");
    }
    CHECK(hasConfiguration == true);
}

TEST_CASE("Explorer rows show document names, tell shared names apart by folder and search whole file names",
          "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("sponza.world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("assets/sponza.world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("assets/cornell-box.world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("graphs/deferred/main.lurender.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("graphs/forward/main.lurender.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("shaders/sky.lushader.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("shaders/sky.slang")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("shaders/water.slang")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("scripts/door.luau")));
    const QString introPath = QDir(root).filePath(QStringLiteral("authoring/intro.luseq.json"));
    WriteExplorerFile(introPath);
    ProjectExplorer explorer;
    explorer.SetProject(root, QStringLiteral("Test"));
    QTreeWidget* tree = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* worlds = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Worlds"));
    QTreeWidgetItem* graphs = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Render Graphs"));
    QTreeWidgetItem* shaders = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Shaders"));
    QTreeWidgetItem* scripts = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Scripts"));
    REQUIRE(scripts != nullptr);
    REQUIRE(worlds != nullptr);
    REQUIRE(graphs != nullptr);
    REQUIRE(shaders != nullptr);

    // The group already says ".world.json"; a name no other row shares needs no folder.
    QTreeWidgetItem* cornell = FindExplorerItem(worlds, QStringLiteral("cornell-box"));
    REQUIRE(cornell != nullptr);
    CHECK(cornell->data(0, DOCUMENT_QUALIFIER_ROLE).isValid() == true);
    CHECK(cornell->data(0, DOCUMENT_QUALIFIER_ROLE).toString().isEmpty() == true);
    CHECK(cornell->toolTip(0) == QDir::toNativeSeparators(QStringLiteral("assets/cornell-box.world.json")));
    // Two worlds named sponza: the folder tells them apart.
    QStringList sponzaQualifiers;
    for (ludus::foundation::int32 index = 0; index < worlds->childCount(); ++index)
    {
        if (worlds->child(index)->text(0) == QStringLiteral("sponza"))
        {
            sponzaQualifiers.append(worlds->child(index)->data(0, DOCUMENT_QUALIFIER_ROLE).toString());
        }
    }
    CHECK(sponzaQualifiers.size() == 2);
    // Rows are ordered by the shown name, so the two sponza rows sit together.
    REQUIRE(worlds->childCount() == 3);
    CHECK(worlds->child(0)->text(0) == QStringLiteral("cornell-box"));
    CHECK(worlds->child(1)->text(0) == QStringLiteral("sponza"));
    CHECK(worlds->child(2)->text(0) == QStringLiteral("sponza"));
    CHECK(sponzaQualifiers.contains(QStringLiteral("assets")) == true);
    CHECK(sponzaQualifiers.contains(QStringLiteral("project folder")) == true);
    REQUIRE(graphs->childCount() == 2);
    CHECK(graphs->child(0)->text(0) == QStringLiteral("deferred"));
    CHECK(graphs->child(1)->text(0) == QStringLiteral("forward"));
    for (ludus::foundation::int32 index = 0; index < graphs->childCount(); ++index)
    {
        REQUIRE(graphs->child(index)->childCount() == 1);
        const QTreeWidgetItem* main = graphs->child(index)->child(0);
        CHECK(main->text(0) == QStringLiteral("main"));
        CHECK(main->data(0, DOCUMENT_QUALIFIER_ROLE).toString().isEmpty() == true);
    }
    // No row shows its extension, whatever its kind: the group and icon say what it is and the tooltip has the
    // whole file name. A manifest and a Slang source that share a name and a folder are told apart by type.
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        INFO((*iterator)->text(0).toStdString());
        CHECK((*iterator)->text(0).contains(QLatin1Char('.')) == false);
    }
    QStringList skyQualifiers;
    for (ludus::foundation::int32 index = 0; index < shaders->childCount(); ++index)
    {
        if (shaders->child(index)->text(0) == QStringLiteral("sky"))
        {
            skyQualifiers.append(shaders->child(index)->data(0, DOCUMENT_QUALIFIER_ROLE).toString());
        }
    }
    skyQualifiers.sort();
    CHECK(skyQualifiers == QStringList{QStringLiteral("Slang"), QStringLiteral("manifest")});
    QTreeWidgetItem* water = FindExplorerItem(shaders, QStringLiteral("water"));
    REQUIRE(water != nullptr);
    CHECK(water->data(0, DOCUMENT_QUALIFIER_ROLE).toString().isEmpty() == true);
    CHECK(water->toolTip(0) == QDir::toNativeSeparators(QStringLiteral("shaders/water.slang")));
    CHECK(FindExplorerItem(scripts, QStringLiteral("door")) != nullptr);
    CHECK(FindExplorerItem(scripts, QStringLiteral("intro")) == nullptr);
    QTreeWidgetItem* sequencesOrNull = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Sequences"));
    REQUIRE(sequencesOrNull != nullptr);
    REQUIRE(sequencesOrNull->childCount() == 1);
    CHECK(sequencesOrNull->child(0)->text(0) == QStringLiteral("intro"));
    CHECK(explorer.GetFiles(ProjectItemKind::Sequence) == QStringList{introPath});

    // Every row, groups and the project included, is a name that elides at its end ("main · Hybrid…") rather than
    // a path that elides in its middle, and has its whole text in a tooltip.
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        const QTreeWidgetItem* row = *iterator;
        CHECK(row->data(0, DOCUMENT_QUALIFIER_ROLE).isValid() == true);
        CHECK(row->toolTip(0).isEmpty() == false);
    }

    // The search still matches the whole file name and its folder.
    QLineEdit* filter = explorer.findChild<QLineEdit*>(QStringLiteral("projectExplorerFilter"));
    REQUIRE(filter != nullptr);
    CHECK(filter->placeholderText() == QStringLiteral("Search"));
    filter->setText(QStringLiteral(".world.json"));
    CHECK(cornell->isHidden() == false);
    CHECK(FindExplorerItem(shaders, QStringLiteral("sky"))->isHidden() == true);
    filter->setText(QStringLiteral("assets/"));
    for (ludus::foundation::int32 index = 0; index < worlds->childCount(); ++index)
    {
        QTreeWidgetItem* world = worlds->child(index);
        CHECK(world->isHidden() ==
              (world->data(0, DOCUMENT_QUALIFIER_ROLE).toString() == QStringLiteral("project folder")));
    }
    filter->clear();
    // Opening still uses the real file.
    QSignalSpy opens(&explorer, &ProjectExplorer::OpenRequested);
    REQUIRE(explorer.ActivateItem(ProjectItemKind::World,
                                  QDir(root).filePath(QStringLiteral("assets/cornell-box.world.json"))) == true);
    REQUIRE(opens.size() == 1);
    CHECK(opens.first().at(1).toString() == QDir(root).filePath(QStringLiteral("assets/cornell-box.world.json")));
    filter->setText(QStringLiteral("cornell"));
    CHECK(sequencesOrNull->child(0)->isHidden() == true);
    explorer.RevealCategory(ProjectItemKind::Sequence);
    CHECK(sequencesOrNull->isExpanded() == true);
    CHECK(sequencesOrNull->child(0)->isHidden() == false);
    REQUIRE(explorer.ActivateItem(ProjectItemKind::Sequence, introPath) == true);
    REQUIRE(opens.size() == 2);
    CHECK(opens.last().at(0).value<ProjectItemKind>() == ProjectItemKind::Sequence);
    CHECK(opens.last().at(1).toString() == introPath);
}

TEST_CASE("An explorer search that matches nothing says so and how to recover", "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("assets/courtyard.world.json")));
    ProjectExplorer explorer;
    QLabel* statusOrNull = explorer.findChild<QLabel*>(QStringLiteral("projectExplorerStatus"));
    QLineEdit* filterOrNull = explorer.findChild<QLineEdit*>(QStringLiteral("projectExplorerFilter"));
    REQUIRE(statusOrNull != nullptr);
    REQUIRE(filterOrNull != nullptr);
    const QString noProject = statusOrNull->text();
    CHECK(statusOrNull->isHidden() == false);
    // Without a project the hint explains the empty tree; a search adds nothing to it.
    filterOrNull->setText(QStringLiteral("court"));
    CHECK(statusOrNull->text() == noProject);

    explorer.SetProject(root, QStringLiteral("Test"));
    CHECK(statusOrNull->isHidden() == true);
    // The search text is quoted as typed, not read as markup.
    filterOrNull->setText(QStringLiteral("<b>cellar</b>"));
    CHECK(statusOrNull->isHidden() == false);
    CHECK(statusOrNull->text().contains(QStringLiteral("“<b>cellar</b>”")) == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Clear the search")) == true);
    CHECK(statusOrNull->textFormat() == Qt::PlainText);
    // A rescan keeps the search and its explanation until a document matches.
    explorer.Refresh();
    CHECK(statusOrNull->isHidden() == false);
    filterOrNull->setText(QStringLiteral("cellar"));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("assets/cellar.world.json")));
    explorer.Refresh();
    CHECK(statusOrNull->isHidden() == true);
    filterOrNull->setText(QStringLiteral("attic"));
    CHECK(statusOrNull->isHidden() == false);
    filterOrNull->clear();
    CHECK(statusOrNull->isHidden() == true);
}

TEST_CASE("Explorer Add and Refresh are named icon buttons beside the search field", "[editor][project-explorer]")
{
    ProjectExplorer explorer;
    for (const QString& name : {QStringLiteral("projectExplorerAdd"), QStringLiteral("projectExplorerRefresh")})
    {
        INFO(name.toStdString());
        QToolButton* button = explorer.findChild<QToolButton*>(name);
        REQUIRE(button != nullptr);
        CHECK(button->toolButtonStyle() == Qt::ToolButtonIconOnly);
        CHECK(button->icon().isNull() == false);
        CHECK(button->accessibleName().isEmpty() == false);
        CHECK(button->toolTip().isEmpty() == false);
    }
}

TEST_CASE("A cut explorer name starts its tooltip with the whole name; a whole name keeps its path alone",
          "[editor][project-explorer]")
{
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString longName = QStringLiteral("many_emitter_random_walk_with_a_very_long_descriptive_name");
    WriteExplorerFile(QDir(root).filePath(longName + QStringLiteral(".world.json")));
    WriteExplorerFile(QDir(root).filePath(QStringLiteral("short.world.json")));
    ProjectExplorer explorer;
    explorer.resize(260, 400);
    explorer.SetProject(root, QStringLiteral("Test"));
    explorer.show();
    QTreeWidget* tree = explorer.findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* worlds = FindExplorerItem(tree->topLevelItem(0), QStringLiteral("Worlds"));
    REQUIRE(worlds != nullptr);
    QTreeWidgetItem* longItem = FindExplorerItem(worlds, longName);
    QTreeWidgetItem* shortItem = FindExplorerItem(worlds, QStringLiteral("short"));
    REQUIRE(longItem != nullptr);
    REQUIRE(shortItem != nullptr);
    const auto showToolTip = [tree](const QTreeWidgetItem* item) {
        QToolTip::hideText();
        const QPoint local = tree->visualItemRect(item).center();
        QHelpEvent event(QEvent::ToolTip, local, tree->viewport()->mapToGlobal(local));
        QApplication::sendEvent(tree->viewport(), &event);
        return QToolTip::text();
    };
    const QString relativeLong = QDir::toNativeSeparators(longName + QStringLiteral(".world.json"));
    // The name is cut in the row, so the tooltip leads with all of it and then says where the file is.
    CHECK(showToolTip(longItem) == longName + QLatin1Char('\n') + relativeLong);
    // A name that fits needs nothing but its path.
    CHECK(showToolTip(shortItem) == QDir::toNativeSeparators(QStringLiteral("short.world.json")));
    QToolTip::hideText();
}
