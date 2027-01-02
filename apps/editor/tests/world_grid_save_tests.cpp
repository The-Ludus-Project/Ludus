#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/voxel_asset_usage.h"
#include "internal/voxel_edit_session.h"
#include "internal/world_document.h"
#include "internal/world_grid_save.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"
#include "voxel_edit_fixture.h"

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QApplication>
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
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <functional>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;
namespace voxel = content::voxel;
using namespace voxel_fixture;

const QString GRID_NAME = QStringLiteral("grid.luvox");
const QString EDITED_NAME = QStringLiteral("Edited grid");

constexpr int32 SCENE_TIMEOUT_MILLISECONDS = 30000;

/// The operations of a save that succeeds, in order.
enum SaveOperation : int32
{
    WRITE_RECORD,
    WRITE_WORLD,
    WRITE_GRID,
    REMOVE_RECORD,
};

/// Fails chosen operations by index. A landed failure writes the bytes and still reports an error, as a browser
/// folder does when its session copy changes but the disk write is refused.
class ScriptedWriter final : public SaveFileWriter
{
public:
    [[nodiscard]] bool Write(const QString& path, const QByteArray& bytes, QString& outError) override
    {
        const int32 operation = beginOperation();
        if (IsFailingAll == true || Failures.contains(operation) == true)
        {
            if (Failures.value(operation) == true)
            {
                REQUIRE(SaveFileWriter::Write(path, bytes, outError) == true);
            }
            outError = QStringLiteral("injected failure");
            return false;
        }
        return SaveFileWriter::Write(path, bytes, outError);
    }
    [[nodiscard]] bool Remove(const QString& path) override
    {
        const int32 operation = beginOperation();
        return IsFailingAll == false && Failures.contains(operation) == false && SaveFileWriter::Remove(path) == true;
    }
    void Reset()
    {
        Failures.clear();
        IsFailingAll = false;
        Observe = {};
        OperationCount = 0;
    }

    /// Operation index to whether its bytes land before it reports failure.
    QHash<int32, bool> Failures;
    bool IsFailingAll = false;
    /// Called before each operation.
    std::function<void(int32)> Observe;
    int32 OperationCount = 0;

private:
    [[nodiscard]] int32 beginOperation()
    {
        const int32 operation = OperationCount;
        ++OperationCount;
        if (Observe)
        {
            Observe(operation);
        }
        return operation;
    }
};

/// Copy a flat project as a stopped process would leave it, without the locks this live process still holds.
void CopyProject(const QDir& source, const QString& destination)
{
    REQUIRE(QDir().mkpath(destination) == true);
    for (const QFileInfo& file : source.entryInfoList(QDir::Files | QDir::Hidden))
    {
        if (file.fileName().endsWith(QStringLiteral(".ludus-editor-lock")) == false)
        {
            REQUIRE(QFile::copy(file.filePath(), QDir(destination).filePath(file.fileName())) == true);
        }
    }
}

[[nodiscard]] QString GetStatus(const WorldWorkspace& workspace)
{
    const QLabel* labelOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldStatus"));
    REQUIRE(labelOrNull != nullptr);
    return labelOrNull->text();
}

void RenameEntity(WorldWorkspace& inoutWorkspace, const QString& key, const QString& name)
{
    REQUIRE(inoutWorkspace.SelectEntity(key) == true);
    QLineEdit* fieldOrNull = inoutWorkspace.findChild<QLineEdit*>(QStringLiteral("worldEntityName"));
    REQUIRE(fieldOrNull != nullptr);
    fieldOrNull->selectAll();
    QTest::keyClicks(fieldOrNull, name);
    REQUIRE(inoutWorkspace.Apply() == true);
    REQUIRE(inoutWorkspace.Document().Entity(key).value(QStringLiteral("name")).toString() == name);
}

/// Answer the next dialog with the button named `choice`. outText receives its message and explanation.
void AnswerDialog(WorldWorkspace& inoutWorkspace,
                  const QString& choice,
                  QString& outText,
                  const std::function<void()>& beforeAnswer = {})
{
    outText.clear();
    QTimer::singleShot(0, &inoutWorkspace, [choice, &outText, beforeAnswer]() {
        if (beforeAnswer)
        {
            beforeAnswer();
        }
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(boxOrNull != nullptr);
        CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
        outText = boxOrNull->text() + QLatin1Char('\n') + boxOrNull->informativeText();
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            if (button->text().remove(QLatin1Char('&')) == choice)
            {
                button->click();
                return;
            }
        }
        boxOrNull->reject();
        FAIL("The dialog has no button " << choice.toStdString());
    });
}

[[nodiscard]] QString GetVoxelAsset(const QJsonObject& entity)
{
    return entity.value(QStringLiteral("components"))
        .toObject()
        .value(GetVoxelComponentId())
        .toObject()
        .value(QStringLiteral("asset"))
        .toString();
}

/// The first entity of a World file that has a Voxel Grid.
[[nodiscard]] QJsonObject ReadVoxelEntity(const QString& worldPath)
{
    const QJsonObject world = QJsonDocument::fromJson(ReadAsset(worldPath)).object();
    for (const QJsonValue entity : world.value(QStringLiteral("entities")).toArray())
    {
        if (GetVoxelAsset(entity.toObject()).isEmpty() == false)
        {
            return entity.toObject();
        }
    }
    FAIL("The World has no Voxel Grid");
    return {};
}

/// Write a one-rectangle scene that the editor imports and cooks.
[[nodiscard]] QString WriteSceneSource(const QDir& project)
{
    REQUIRE(project.mkpath(QStringLiteral("source")) == true);
    WriteBytes(project.filePath(QStringLiteral("source/LICENSE.txt")), QByteArrayLiteral("CC0 synthetic fixture\n"));
    const QString source = project.filePath(QStringLiteral("source/scene.pbrt"));
    WriteBytes(source,
               QByteArrayLiteral("LookAt 0 2 5  0 0 0  0 1 0\n"
                                 "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                                 "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                                 "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                                 "\"integer indices\" [0 1 2  0 2 3]\n"));
    return source;
}

/// Open a World whose pair a test expects and check both of its files through the editor.
void CheckReopenedPair(const QDir& project, const QString& worldPath, bool isEdited)
{
    WorldWorkspace reopened;
    reopened.SetProject(project.path(), 1);
    REQUIRE(reopened.Open(worldPath) == true);
    const QJsonObject entity = ReadVoxelEntity(worldPath);
    CHECK((entity.value(QStringLiteral("name")).toString() == EDITED_NAME) == isEdited);
    QString error;
    REQUIRE(reopened.OpenVoxelEditor(entity.value(QStringLiteral("id")).toString(), error) == true);
    const voxel::VoxelGrid& grid = reopened.GetVoxelPanelOrNull()->GetSession().GetPublishedGrid();
    CHECK(voxel::GetVoxelCell(grid, 15, 2, 5) == (isEdited == true ? 1 : 0));
}

/// Add a Voxel Grid entity that uses GRID_NAME through the World's own controls.
[[nodiscard]] QString AddGrid(WorldWorkspace& inoutWorkspace)
{
    QToolButton* addOrNull = inoutWorkspace.findChild<QToolButton*>(QStringLiteral("worldAddObject"));
    REQUIRE(addOrNull != nullptr);
    QAction* actionOrNull = addOrNull->menu()->findChild<QAction*>(QStringLiteral("worldCreateVoxelGrid"));
    REQUIRE(actionOrNull != nullptr);
    actionOrNull->trigger();
    const QString key = inoutWorkspace.GetSelectedEntity();
    REQUIRE(key.isEmpty() == false);
    // An imported scene validates the new entity before the next edit.
    REQUIRE(QTest::qWaitFor([&inoutWorkspace]() { return inoutWorkspace.CanSave() == true; },
                            SCENE_TIMEOUT_MILLISECONDS) == true);
    QLineEdit* assetOrNull = inoutWorkspace.findChild<QLineEdit*>(QStringLiteral("worldField:voxel/asset"));
    REQUIRE(assetOrNull != nullptr);
    assetOrNull->selectAll();
    QTest::keyClicks(assetOrNull, GRID_NAME);
    REQUIRE(inoutWorkspace.Apply() == true);
    return key;
}

/// A project with one World and one grid, both edited and unsaved in an open workspace.
struct EditedPair final
{
    explicit EditedPair(bool isNewWorld)
    {
        REQUIRE(Temporary.isValid() == true);
        Project = QDir(QFileInfo(Temporary.path()).canonicalFilePath());
        GridPath = Project.filePath(GRID_NAME);
        WriteSeamLuvox(GridPath);
        PreviousGrid = ReadAsset(GridPath);
        Workspace.SetSaveWriter(Writer);
        Workspace.SetProject(Project.path(), 1);
        if (isNewWorld == true)
        {
            WorldPath = Project.filePath(QStringLiteral("voxel-edit.world.json"));
            REQUIRE(Workspace.Create(WorldPath) == true);
            Key = AddGrid(Workspace);
        }
        else
        {
            WorldPath = WriteVoxelWorld(Project, GRID_NAME, Key);
            PreviousWorld = ReadAsset(WorldPath);
            REQUIRE(Workspace.Open(WorldPath) == true);
        }
        RenameEntity(Workspace, Key, EDITED_NAME);
        QString error;
        REQUIRE(Workspace.OpenVoxelEditor(Key, error) == true);
        EditSeam(GetPanel());
        Writer.Reset();
    }

    [[nodiscard]] WorldVoxelPanel& GetPanel()
    {
        return *Workspace.GetVoxelPanelOrNull();
    }
    [[nodiscard]] QString GetRecordPath() const
    {
        return GetWorldSaveRecordPath(WorldPath);
    }
    void CheckPreviousFiles() const
    {
        CHECK(ReadAsset(GridPath) == PreviousGrid);
        if (PreviousWorld.isEmpty() == true)
        {
            CHECK(QFileInfo::exists(WorldPath) == false);
        }
        else
        {
            CHECK(ReadAsset(WorldPath) == PreviousWorld);
        }
        CHECK(QFileInfo::exists(GetRecordPath()) == false);
    }
    void CheckOpenDraft()
    {
        CHECK(Workspace.Dirty() == true);
        CHECK(Workspace.Document().Dirty() == true);
        CHECK(GetPanel().IsDirty() == true);
        CHECK(voxel::GetVoxelCell(GetPanel().GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
    }
    void SaveAndCheck()
    {
        Writer.Reset();
        const bool hasSaved = Workspace.Save();
        INFO(GetStatus(Workspace).toStdString());
        REQUIRE(hasSaved == true);
        CHECK(Workspace.Dirty() == false);
        CHECK(QFileInfo::exists(GetRecordPath()) == false);
        CHECK(QFileInfo::exists(WorldPath + QStringLiteral(".ludus-recovery")) == false);
        CheckReopenedPair(Project, WorldPath, true);
    }

    QTemporaryDir Temporary;
    QDir Project;
    QString GridPath;
    QString WorldPath;
    QString Key;
    QByteArray PreviousGrid;
    QByteArray PreviousWorld;
    ScriptedWriter Writer;
    WorldWorkspace Workspace;
};
} // namespace

TEST_CASE("Each failed write of a World and grid save restores both files and retries",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    const bool isNewWorld = GENERATE(false, true);
    const int32 failed = GENERATE(WRITE_RECORD, WRITE_WORLD, WRITE_GRID);
    const bool hasLanded = GENERATE(false, true);
    CAPTURE(isNewWorld, failed, hasLanded);
    EditedPair pair(isNewWorld);
    const QString recovery = pair.WorldPath + QStringLiteral(".ludus-recovery");
    CHECK(QFileInfo::exists(recovery) == (isNewWorld == false));
    pair.Writer.Failures.insert(failed, hasLanded);

    REQUIRE(pair.Workspace.Save() == false);
    const QString status = GetStatus(pair.Workspace);
    INFO(status.toStdString());
    CHECK(status.contains(QFileInfo(failed == WRITE_RECORD  ? pair.GetRecordPath()
                                    : failed == WRITE_WORLD ? pair.WorldPath
                                                            : pair.GridPath)
                              .fileName()) == true);
    CHECK(status.contains(QStringLiteral("Nothing was saved")) == true);
    CHECK(pair.GetPanel().GetStatusText().contains(QStringLiteral("Nothing was saved")) == true);
    pair.CheckPreviousFiles();
    pair.CheckOpenDraft();

    if (isNewWorld == false)
    {
        // Restarting instead of retrying opens the previous pair and still offers the World draft.
        const QString restarted = pair.Project.filePath(QStringLiteral("out/restarted"));
        CopyProject(pair.Project, restarted);
        const QString world = QDir(restarted).filePath(QFileInfo(pair.WorldPath).fileName());
        CheckReopenedPair(QDir(restarted), world, false);
        WorldWorkspace reopened;
        reopened.SetProject(restarted, 1);
        REQUIRE(reopened.Open(world) == true);
        REQUIRE(reopened.Recover() == true);
        CHECK(reopened.Document().Entity(pair.Key).value(QStringLiteral("name")).toString() == EDITED_NAME);
    }
    pair.SaveAndCheck();
}

TEST_CASE("A save that cannot be undone keeps its record and is not mistaken for another writer",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    const bool isNewWorld = GENERATE(false, true);
    const bool hasLanded = GENERATE(false, true);
    CAPTURE(isNewWorld, hasLanded);
    EditedPair pair(isNewWorld);
    // The grid write fails, then the first step of putting the pair back fails as well.
    pair.Writer.Failures.insert(WRITE_GRID, hasLanded);
    pair.Writer.Failures.insert(WRITE_GRID + 1, false);

    REQUIRE(pair.Workspace.Save() == false);
    INFO(GetStatus(pair.Workspace).toStdString());
    CHECK(GetStatus(pair.Workspace).contains(QStringLiteral("can be different versions")) == true);
    CHECK(QFileInfo::exists(pair.GetRecordPath()) == true);
    CHECK((ReadAsset(pair.GridPath) == pair.PreviousGrid) == (hasLanded == false));
    CHECK(ReadAsset(pair.WorldPath) == pair.Workspace.Document().Encode());
    pair.CheckOpenDraft();

    SECTION("a retry that still cannot write says so, and a later one saves")
    {
        pair.Writer.IsFailingAll = true;
        REQUIRE(pair.Workspace.Save() == false);
        INFO(GetStatus(pair.Workspace).toStdString());
        CHECK(GetStatus(pair.Workspace).contains(QStringLiteral("previous save")) == true);
        CHECK(QFileInfo::exists(pair.GetRecordPath()) == true);
        pair.CheckOpenDraft();
        pair.SaveAndCheck();
    }
    SECTION("later edits save over the editor's own files")
    {
        pair.Writer.Reset();
        QString error;
        const voxel::VoxelEditRequest edit
        {
            .Operation = voxel::VoxelEditOperation::Add,
            .Box = voxel::VoxelCellBox::Single(22, 4, 4),
            .Material = 2,
        };
        REQUIRE(pair.GetPanel().ApplyEdit(edit, error, true) == true);
        pair.SaveAndCheck();
    }
    SECTION("Discard puts the previous pair back")
    {
        pair.Writer.Reset();
        QString text;
        AnswerDialog(pair.Workspace, QStringLiteral("Discard"), text);
        REQUIRE(pair.Workspace.ConfirmDiscard() == true);
        CHECK(QFileInfo::exists(pair.GetRecordPath()) == false);
        if (hasLanded == false)
        {
            pair.CheckPreviousFiles();
        }
        else
        {
            CheckReopenedPair(pair.Project, pair.WorldPath, true);
        }
    }
}

TEST_CASE("Reopening after a stopped save finishes or restores the pair",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    const bool isNewWorld = GENERATE(false, true);
    const int32 stopped = GENERATE(WRITE_RECORD, WRITE_WORLD, WRITE_GRID, REMOVE_RECORD);
    CAPTURE(isNewWorld, stopped);
    EditedPair pair(isNewWorld);
    const QString copy = pair.Project.filePath(QStringLiteral("out/stopped"));
    pair.Writer.Observe = [&pair, &copy, stopped](int32 operation) {
        if (operation == stopped)
        {
            CopyProject(pair.Project, copy);
        }
    };
    REQUIRE(pair.Workspace.Save() == true);
    CHECK(pair.Writer.OperationCount == REMOVE_RECORD + 1);

    const QDir project(copy);
    const QString worldPath = project.filePath(QFileInfo(pair.WorldPath).fileName());
    const QString gridPath = project.filePath(GRID_NAME);
    const QString record = GetWorldSaveRecordPath(worldPath);
    WorldWorkspace workspace;
    workspace.SetProject(copy, 1);
    // A World that was never written cannot be opened, but creating it finds the unfinished save.
    const bool shouldCreate = QFileInfo::exists(worldPath) == false;
    const auto open = [&]() { return shouldCreate == true ? workspace.Create(worldPath) : workspace.Open(worldPath); };

    if (stopped == WRITE_RECORD)
    {
        REQUIRE(open() == true);
        CHECK(ReadAsset(gridPath) == pair.PreviousGrid);
        return;
    }
    if (stopped == REMOVE_RECORD)
    {
        REQUIRE(open() == true);
        CHECK(QFileInfo::exists(record) == false);
        CheckReopenedPair(project, worldPath, true);
        return;
    }
    QString text;
    SECTION("Finish Save")
    {
        AnswerDialog(workspace, QStringLiteral("Finish Save"), text);
        REQUIRE(open() == true);
        CHECK(text.contains(GRID_NAME) == true);
        CHECK(QFileInfo::exists(record) == false);
        CHECK(ReadAsset(worldPath) == ReadAsset(pair.WorldPath));
        CHECK(ReadAsset(gridPath) == ReadAsset(pair.GridPath));
        CheckReopenedPair(project, worldPath, true);
    }
    SECTION("Finish Save can be repeated after another failure")
    {
        ScriptedWriter writer;
        workspace.SetSaveWriter(writer);
        writer.Failures.insert(stopped == WRITE_WORLD ? 1 : 0, false);
        AnswerDialog(workspace, QStringLiteral("Finish Save"), text);
        REQUIRE(open() == false);
        CHECK(QFileInfo::exists(record) == true);
        CHECK(ReadAsset(gridPath) == pair.PreviousGrid);
        writer.Reset();
        AnswerDialog(workspace, QStringLiteral("Finish Save"), text);
        REQUIRE(workspace.Open(worldPath) == (QFileInfo::exists(worldPath) == true));
        CheckReopenedPair(project, worldPath, true);
    }
    SECTION("Restore Previous")
    {
        AnswerDialog(workspace, QStringLiteral("Restore Previous"), text);
        // A new World goes back to not existing: Open has nothing to show and New World starts empty.
        CHECK(open() == (isNewWorld == false || shouldCreate == true));
        CHECK(QFileInfo::exists(record) == false);
        CHECK(ReadAsset(gridPath) == pair.PreviousGrid);
        CHECK(QFileInfo::exists(worldPath) == (isNewWorld == false));
        if (isNewWorld == false)
        {
            CHECK(ReadAsset(worldPath) == pair.PreviousWorld);
        }
    }
    SECTION("Cancel writes nothing")
    {
        const QByteArray bytes = ReadAsset(record);
        AnswerDialog(workspace, QStringLiteral("Cancel"), text);
        CHECK(open() == false);
        CHECK(ReadAsset(record) == bytes);
        CHECK(ReadAsset(gridPath) == pair.PreviousGrid);
        CHECK(workspace.Path().isEmpty() == true);
    }
    SECTION("A grid that changed since is kept beside the unfinished save")
    {
        const QByteArray external = QByteArrayLiteral("another writer's grid");
        WriteBytes(gridPath, external);
        AnswerDialog(workspace, QStringLiteral("Keep Both Versions"), text);
        CHECK(open() == true);
        CHECK(QFileInfo::exists(record) == false);
        CHECK(ReadAsset(gridPath) == external);
        const QString keptGrid = project.filePath(QStringLiteral("grid-unfinished.luvox"));
        const QString keptWorld = project.filePath(QStringLiteral("voxel-edit-unfinished.world.json"));
        CHECK(ReadAsset(keptGrid) == ReadAsset(pair.GridPath));
        CHECK(GetVoxelAsset(ReadVoxelEntity(keptWorld)) == QStringLiteral("grid-unfinished.luvox"));
        CheckReopenedPair(project, keptWorld, true);
    }
}

TEST_CASE("An answer applies only to the unfinished save it was given for",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    EditedPair pair(false);
    pair.Writer.Failures.insert(WRITE_GRID, false);
    pair.Writer.Failures.insert(WRITE_GRID + 1, false);
    REQUIRE(pair.Workspace.Save() == false);
    const QString choice = GENERATE(QStringLiteral("Finish Save"),
                                    QStringLiteral("Restore Previous"),
                                    QStringLiteral("Keep Both Versions"));
    CAPTURE(choice.toStdString());
    if (choice == QStringLiteral("Keep Both Versions"))
    {
        WriteBytes(pair.GridPath, QByteArrayLiteral("another writer's grid"));
    }
    const QByteArray world = ReadAsset(pair.WorldPath);
    const QByteArray grid = ReadAsset(pair.GridPath);
    InterruptedWorldSave save;
    REQUIRE(InspectInterruptedWorldSave(pair.Project.path(), pair.WorldPath, save) != InterruptedWorldSaveState::None);

    // Another Editor leaves a different unfinished save while the question is open.
    const QByteArray laterGrid = QByteArrayLiteral("a later save's grid");
    const auto replaceRecord = [&]() {
        ScriptedWriter writer;
        writer.Failures.insert(WRITE_GRID, false);
        writer.Failures.insert(WRITE_GRID + 1, false);
        REQUIRE(SaveWorldAndGrid(
                    {
                        .WorldPath = pair.WorldPath,
                        .PreviousWorld = save.PreviousWorld,
                        .World = save.World,
                        .GridPath = pair.GridPath,
                        .GridRelativePath = GRID_NAME,
                        .PreviousGridDigest = ComputeSaveDigest(grid),
                        .Grid = laterGrid,
                    },
                    writer)
                    .Status == WorldGridSaveStatus::Interrupted);
    };
    WorldWorkspace workspace;
    workspace.SetProject(pair.Project.path(), 1);
    QString text;
    AnswerDialog(workspace, choice, text, replaceRecord);
    CHECK(workspace.Open(pair.WorldPath) == false);
    CHECK(ReadAsset(pair.WorldPath) == world);
    CHECK(ReadAsset(pair.GridPath) == grid);
    InterruptedWorldSave kept;
    REQUIRE(InspectInterruptedWorldSave(pair.Project.path(), pair.WorldPath, kept) != InterruptedWorldSaveState::None);
    CHECK(kept.Grid == laterGrid);
    CHECK(QFileInfo::exists(pair.Project.filePath(QStringLiteral("grid-unfinished.luvox"))) == false);
}

TEST_CASE("A damaged save record blocks opening without changing any file",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    EditedPair pair(false);
    QByteArray record;
    pair.Writer.Observe = [&pair, &record](int32 operation) {
        if (operation == WRITE_WORLD)
        {
            record = ReadAsset(pair.GetRecordPath());
        }
    };
    REQUIRE(pair.Workspace.Save() == true);
    const QByteArray world = ReadAsset(pair.WorldPath);
    const QByteArray grid = ReadAsset(pair.GridPath);
    SECTION("truncated")
    {
        record.chop(1);
    }
    SECTION("changed byte")
    {
        record[record.size() - 1] = static_cast<char>(record.back() + 1);
    }
    SECTION("empty")
    {
        record.clear();
    }
    WriteBytes(pair.GetRecordPath(), record);
    WorldWorkspace workspace;
    workspace.SetProject(pair.Project.path(), 1);
    CHECK(workspace.Open(pair.WorldPath) == false);
    const QLabel* problemOrNull = workspace.findChild<QLabel*>(QStringLiteral("worldOpenProblemText"));
    REQUIRE(problemOrNull != nullptr);
    CHECK(problemOrNull->text().contains(QStringLiteral("voxel-edit.world.json.ludus-save")) == true);
    CHECK(ReadAsset(pair.GetRecordPath()) == record);
    CHECK(ReadAsset(pair.WorldPath) == world);
    CHECK(ReadAsset(pair.GridPath) == grid);
}

TEST_CASE("A record that names a file outside the project is refused", "[editor][voxel][voxel-edit][world-grid-save]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir folder(QFileInfo(temporary.path()).canonicalFilePath());
    REQUIRE(folder.mkdir(QStringLiteral("project")) == true);
    const QString root = folder.filePath(QStringLiteral("project"));
    const QString worldPath = QDir(root).filePath(QStringLiteral("a.world.json"));
    const QString gridPath = folder.filePath(QStringLiteral("outside.luvox"));
    const QByteArray previousGrid = QByteArrayLiteral("previous grid");
    WriteBytes(worldPath, QByteArrayLiteral("previous world"));
    WriteBytes(gridPath, previousGrid);
    ScriptedWriter writer;
    writer.Failures.insert(WRITE_GRID, false);
    writer.Failures.insert(WRITE_GRID + 1, false);
    REQUIRE(SaveWorldAndGrid(
                {
                    .WorldPath = worldPath,
                    .PreviousWorld = QByteArrayLiteral("previous world"),
                    .World = QByteArrayLiteral("new world"),
                    .GridPath = gridPath,
                    .GridRelativePath = QStringLiteral("../outside.luvox"),
                    .PreviousGridDigest = ComputeSaveDigest(previousGrid),
                    .Grid = QByteArrayLiteral("new grid"),
                },
                writer)
                .Status == WorldGridSaveStatus::Interrupted);
    InterruptedWorldSave save;
    CHECK(InspectInterruptedWorldSave(root, worldPath, save) == InterruptedWorldSaveState::Damaged);
    writer.Reset();
    CHECK(FinishInterruptedWorldSave(root, worldPath, writer).Status == WorldGridSaveStatus::Interrupted);
    CHECK(writer.OperationCount == 0);
    CHECK(ReadAsset(gridPath) == previousGrid);
}

TEST_CASE("A grid saved from another World is kept and the draft can become a private copy",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString gridPath = project.filePath(GRID_NAME);
    WriteSeamLuvox(gridPath);
    QString firstKey;
    QString secondKey;
    const QString firstPath =
        WriteVoxelWorld(project, GRID_NAME, firstKey, nullptr, 1, QStringLiteral("first.world.json"));
    const QString secondPath =
        WriteVoxelWorld(project, GRID_NAME, secondKey, nullptr, 1, QStringLiteral("second.world.json"));
    const QByteArray firstWorld = ReadAsset(firstPath);
    const QByteArray secondWorld = ReadAsset(secondPath);

    WorldWorkspace first;
    first.SetProject(project.path(), 1);
    REQUIRE(first.Open(firstPath) == true);
    QString error;
    REQUIRE(first.OpenVoxelEditor(firstKey, error) == true);
    WorldVoxelPanel& panel = *first.GetVoxelPanelOrNull();
    const QLabel* sharingOrNull = panel.findChild<QLabel*>(QStringLiteral("worldVoxelSharing"));
    REQUIRE(sharingOrNull != nullptr);
    CHECK(sharingOrNull->isHidden() == false);
    CHECK(sharingOrNull->text().contains(QStringLiteral("second.world.json")) == true);
    CHECK(sharingOrNull->text().contains(QStringLiteral("first.world.json")) == false);
    EditSeam(panel);

    {
        WorldWorkspace second;
        second.SetProject(project.path(), 1);
        REQUIRE(second.Open(secondPath) == true);
        REQUIRE(second.OpenVoxelEditor(secondKey, error) == true);
        const voxel::VoxelEditRequest edit
        {
            .Operation = voxel::VoxelEditOperation::Add,
            .Box = voxel::VoxelCellBox::Single(22, 4, 4),
            .Material = 2,
        };
        REQUIRE(second.GetVoxelPanelOrNull()->ApplyEdit(edit, error, true) == true);
        REQUIRE(second.Save() == true);
        // Saving a shared grid from its own World is not a conflict, also when repeated.
        second.Undo();
        REQUIRE(second.Save() == true);
        second.Redo();
        REQUIRE(second.Save() == true);
    }
    const QByteArray external = ReadAsset(gridPath);
    QString text;
    const auto checkBothVersions = [&]() {
        CHECK(ReadAsset(gridPath) == external);
        CHECK(ReadAsset(firstPath) == firstWorld);
        CHECK(first.Dirty() == true);
        CHECK(panel.IsDirty() == true);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
        CHECK(QFileInfo::exists(project.filePath(QStringLiteral("grid-copy.luvox"))) == false);
    };

    AnswerDialog(first, QStringLiteral("Cancel"), text);
    REQUIRE(first.Save() == false);
    CHECK(text.contains(QStringLiteral("grid-copy.luvox")) == true);
    CHECK(panel.GetStatusText().contains(QStringLiteral("changed on disk")) == true);
    checkBothVersions();

    SECTION("Save Private Copy")
    {
        AnswerDialog(first, QStringLiteral("Save Private Copy"), text);
        const bool hasSaved = first.Save();
        INFO(GetStatus(first).toStdString());
        REQUIRE(hasSaved == true);
        CHECK(first.Dirty() == false);
        CHECK(ReadAsset(gridPath) == external);
        CHECK(ReadAsset(secondPath) == secondWorld);
        CHECK(GetVoxelAsset(ReadVoxelEntity(firstPath)) == QStringLiteral("grid-copy.luvox"));
        CHECK(panel.GetSession().GetProjectRelativePath() == QStringLiteral("grid-copy.luvox"));
        CHECK(sharingOrNull->isHidden() == true);

        // The binding is one undoable edit, and the copy keeps receiving edits.
        first.Undo();
        CHECK(GetVoxelAsset(first.Document().Entity(firstKey)) == GRID_NAME);
        CHECK(panel.GetSession().GetProjectRelativePath() == GRID_NAME);
        CHECK(sharingOrNull->isHidden() == false);
        first.Redo();
        CHECK(GetVoxelAsset(first.Document().Entity(firstKey)) == QStringLiteral("grid-copy.luvox"));
        CHECK(panel.GetSession().GetProjectRelativePath() == QStringLiteral("grid-copy.luvox"));
        CHECK(panel.IsDirty() == false);
        const voxel::VoxelEditRequest edit
        {
            .Operation = voxel::VoxelEditOperation::Add,
            .Box = voxel::VoxelCellBox::Single(23, 4, 4),
            .Material = 2,
        };
        REQUIRE(panel.ApplyEdit(edit, error, true) == true);
        REQUIRE(first.Save() == true);
        CHECK(ReadAsset(gridPath) == external);

        WorldWorkspace reopened;
        reopened.SetProject(project.path(), 1);
        REQUIRE(reopened.Open(firstPath) == true);
        REQUIRE(reopened.OpenVoxelEditor(firstKey, error) == true);
        const voxel::VoxelGrid& grid = reopened.GetVoxelPanelOrNull()->GetSession().GetPublishedGrid();
        CHECK(voxel::GetVoxelCell(grid, 15, 2, 5) == 1);
        CHECK(voxel::GetVoxelCell(grid, 22, 4, 4) == 0);
        CHECK(voxel::GetVoxelCell(grid, 23, 4, 4) == 2);
    }
    SECTION("A copy that cannot be written changes nothing")
    {
        ScriptedWriter writer;
        first.SetSaveWriter(writer);
        writer.Failures.insert(0, true);
        AnswerDialog(first, QStringLiteral("Save Private Copy"), text);
        REQUIRE(first.Save() == false);
        checkBothVersions();
        CHECK(GetVoxelAsset(first.Document().Entity(firstKey)) == GRID_NAME);
        first.SetSaveWriter(GetDefaultSaveWriter());
    }
    SECTION("Close and Save reports the conflict")
    {
        AnswerDialog(first, QStringLiteral("Save"), text);
        ClickButton(panel, QStringLiteral("worldVoxelClose"));
        CHECK(panel.IsOpen() == true);
        CHECK(panel.GetStatusText().contains(QStringLiteral("changed on disk")) == true);
        checkBothVersions();
    }
    SECTION("A removed grid is not recreated under its old name")
    {
        REQUIRE(QFile::remove(gridPath) == true);
        AnswerDialog(first, QStringLiteral("Save Private Copy"), text);
        REQUIRE(first.Save() == true);
        CHECK(QFileInfo::exists(gridPath) == false);
        CHECK(QFileInfo::exists(project.filePath(QStringLiteral("grid-copy.luvox"))) == true);
        CHECK(GetVoxelAsset(ReadVoxelEntity(firstPath)) == QStringLiteral("grid-copy.luvox"));
    }
}

TEST_CASE("Undoing a private copy returns the open cells to the shared grid",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    EditedPair pair(false);
    WorldVoxelPanel& panel = pair.GetPanel();
    ClickButton(panel, QStringLiteral("worldVoxelPrivateCopy"));
    REQUIRE(panel.GetSession().GetProjectRelativePath() == QStringLiteral("grid-copy.luvox"));
    CHECK(panel.IsDirty() == false);
    const QString copyPath = pair.Project.filePath(QStringLiteral("grid-copy.luvox"));
    const QByteArray copy = ReadAsset(copyPath);

    // The cells are unsaved again, because the shared grid never received them.
    pair.Workspace.Undo();
    CHECK(panel.GetSession().GetProjectRelativePath() == GRID_NAME);
    CHECK(panel.IsDirty() == true);
    SECTION("save the cells to the shared grid")
    {
        pair.SaveAndCheck();
        CHECK(ReadAsset(pair.GridPath) == copy);
    }
    SECTION("undo the cells as well, then redo everything")
    {
        pair.Workspace.Undo();
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 0);
        CHECK(panel.IsDirty() == false);
        REQUIRE(pair.Workspace.Save() == true);
        CHECK(ReadAsset(pair.GridPath) == pair.PreviousGrid);
        pair.Workspace.Redo();
        pair.Workspace.Redo();
        CHECK(panel.GetSession().GetProjectRelativePath() == QStringLiteral("grid-copy.luvox"));
        CHECK(panel.IsDirty() == false);
        pair.SaveAndCheck();
        CHECK(ReadAsset(pair.GridPath) == pair.PreviousGrid);
    }
    CHECK(ReadAsset(copyPath) == copy);
}

TEST_CASE("Saves that wait for scene validation keep the pair and resolve a grid conflict",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString gridPath = project.filePath(GRID_NAME);
    const QString worldPath = project.filePath(QStringLiteral("scene.world.json"));
    WriteSeamLuvox(gridPath);
    const QByteArray original = ReadAsset(gridPath);
    const QString source = WriteSceneSource(project);

    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    ScriptedWriter writer;
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetSaveWriter(writer);
    workspace.SetProject(project.path(), 1);
    const auto settle = [&workspace]() {
        REQUIRE(QTest::qWaitFor(
                    [&workspace]() { return workspace.CanSave() == true && workspace.IsSavePending() == false; },
                    SCENE_TIMEOUT_MILLISECONDS) == true);
    };
    REQUIRE(workspace.Create(worldPath) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    settle();
    const QString key = AddGrid(workspace);
    settle();
    QString error;
    REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
    WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
    EditSeam(panel);

    writer.Reset();
    writer.Failures.insert(WRITE_GRID, false);
    REQUIRE(workspace.Save() == true);
    CHECK(workspace.IsSavePending() == true);
    settle();
    INFO(GetStatus(workspace).toStdString());
    CHECK(writer.OperationCount > WRITE_GRID);
    CHECK(workspace.Dirty() == true);
    CHECK(QFileInfo::exists(worldPath) == false);
    CHECK(ReadAsset(gridPath) == original);

    writer.Reset();
    REQUIRE(workspace.Save() == true);
    settle();
    CHECK(workspace.Dirty() == false);
    CHECK(ReadAsset(gridPath) != original);

    const voxel::VoxelEditRequest edit
    {
        .Operation = voxel::VoxelEditOperation::Add,
        .Box = voxel::VoxelCellBox::Single(22, 4, 4),
        .Material = 2,
    };
    REQUIRE(panel.ApplyEdit(edit, error, true) == true);
    WriteBytes(gridPath, original);
    QString text;
    AnswerDialog(workspace, QStringLiteral("Save Private Copy"), text);
    REQUIRE(workspace.Save() == true);
    settle();
    CHECK(text.contains(QStringLiteral("changed on disk")) == true);
    CHECK(workspace.Dirty() == false);
    CHECK(ReadAsset(gridPath) == original);
    CHECK(GetVoxelAsset(ReadVoxelEntity(worldPath)) == QStringLiteral("grid-copy.luvox"));
    CHECK(ReadAsset(worldPath) == workspace.Document().Encode());
    CHECK(CheckGridRevision(project.filePath(QStringLiteral("grid-copy.luvox")), panel.GetSession().GetSavedDigest()) ==
          WorldGridSaveStatus::Saved);
    workspace.StopPreview();
}

namespace
{
/// The World file with its Voxel Grid entity renamed, as another program would write it.
[[nodiscard]] QByteArray RenameInFile(const QString& worldPath, const QString& key, const QString& name)
{
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(world.Load(ReadAsset(worldPath), error) == true);
    REQUIRE(world.RenameEntity(key, error, name) == true);
    return world.Encode();
}

/// Cook the grid at `path` with one more cell, without touching the file.
[[nodiscard]] QByteArray CookWithCell(const QString& path, const voxel::VoxelEditRequest& edit)
{
    VoxelEditSession session;
    QString error;
    REQUIRE(session.LoadFromAsset(QStringLiteral("outside"), {}, GRID_NAME, path, 1, error) == true);
    REQUIRE(session.RequestEdit(edit, error) == true);
    QByteArray bytes;
    REQUIRE(session.CookWorkingGrid(bytes, error) == true);
    return bytes;
}

const voxel::VoxelEditRequest OUTSIDE_EDIT
{
    .Operation = voxel::VoxelEditOperation::Add,
    .Box = voxel::VoxelCellBox::Single(22, 4, 4),
    .Material = 2,
};

[[nodiscard]] bool IsShowingGrid(WorldWorkspace& inoutWorkspace, const QByteArray& grid)
{
    const QVector<PreviewVoxel>& voxels = inoutWorkspace.GetRenderPreview().Scene().Voxels;
    return voxels.size() == 1 && voxels.first().AssetSha256.toHex() == ComputeSaveDigest(grid);
}

[[nodiscard]] bool WaitForNotice(const WorldWorkspace& workspace)
{
    const QWidget* noticeOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldExternalChange"));
    REQUIRE(noticeOrNull != nullptr);
    return QTest::qWaitFor([noticeOrNull]() { return noticeOrNull->isHidden() == false; }, SCENE_TIMEOUT_MILLISECONDS);
}
} // namespace

TEST_CASE("An outside World and grid save refreshes both revisions together",
          "[editor][voxel][voxel-edit][world-grid-save][external-change]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString gridPath = project.filePath(GRID_NAME);
    WriteSeamLuvox(gridPath);
    const QByteArray original = ReadAsset(gridPath);
    QString key;
    const QString worldPath = WriteVoxelWorld(project, GRID_NAME, key);
    WorldWorkspace workspace;
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);
    REQUIRE(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, original) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
            true);
    const QByteArray world = RenameInFile(worldPath, key, EDITED_NAME);
    const QByteArray grid = CookWithCell(gridPath, OUTSIDE_EDIT);
    const auto hasOutsideWorld = [&]() {
        return workspace.Document().Entity(key).value(QStringLiteral("name")).toString() == EDITED_NAME;
    };

    SECTION("Closed voxel editor")
    {
        WriteBytes(gridPath, grid);
        WriteBytes(worldPath, world);
        REQUIRE(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, grid) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
                true);
        CHECK(hasOutsideWorld() == true);
    }
    SECTION("Open voxel editor without edits")
    {
        QString error;
        REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
        WriteBytes(gridPath, grid);
        WriteBytes(worldPath, world);
        REQUIRE(QTest::qWaitFor(hasOutsideWorld, SCENE_TIMEOUT_MILLISECONDS) == true);
        const VoxelEditSession& session = workspace.GetVoxelPanelOrNull()->GetSession();
        CHECK(session.IsOpen() == true);
        CHECK(voxel::GetVoxelCell(session.GetPublishedGrid(), 22, 4, 4) == 2);
        CHECK(session.GetSavedDigest() == ComputeSaveDigest(grid));
        CHECK(workspace.Dirty() == false);
    }
    SECTION("Unsaved cells")
    {
        QString error;
        REQUIRE(workspace.OpenVoxelEditor(key, error) == true);
        WorldVoxelPanel& panel = *workspace.GetVoxelPanelOrNull();
        EditSeam(panel);
        WriteBytes(gridPath, grid);
        WriteBytes(worldPath, world);
        REQUIRE(WaitForNotice(workspace) == true);
        CHECK(hasOutsideWorld() == false);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
        QPushButton* reloadOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldExternalReload"));
        REQUIRE(reloadOrNull != nullptr);
        QString text;
        AnswerDialog(workspace, QStringLiteral("Reload and Replace"), text);
        reloadOrNull->click();
        CHECK(text.contains(QStringLiteral("unsaved cells in grid.luvox")) == true);
        CHECK(hasOutsideWorld() == true);
        CHECK(panel.IsDirty() == false);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 15, 2, 5) == 0);
        CHECK(voxel::GetVoxelCell(panel.GetSession().GetPublishedGrid(), 22, 4, 4) == 2);
        CHECK(workspace.Dirty() == false);
        // Undo returns to the earlier World; the discarded cells have no step left to replay.
        workspace.Undo();
        CHECK(hasOutsideWorld() == false);
        CHECK(panel.IsDirty() == false);
    }
    SECTION("A grid that arrives after its World")
    {
        WriteBytes(worldPath, world);
        REQUIRE(QTest::qWaitFor(hasOutsideWorld, SCENE_TIMEOUT_MILLISECONDS) == true);
        WriteBytes(gridPath, grid);
        CHECK(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, grid) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
              true);
    }
    SECTION("A pair another Editor is still writing")
    {
        ScriptedWriter writer;
        writer.Failures = {{WRITE_GRID, false}, {WRITE_GRID + 1, false}, {WRITE_GRID + 2, false}};
        QLockFile lock(worldPath + QStringLiteral(".ludus-editor-lock"));
        REQUIRE(lock.tryLock(0) == true);
        const WorldGridSaveResult result = SaveWorldAndGrid(
            {
                .WorldPath = worldPath,
                .PreviousWorld = ReadAsset(worldPath),
                .World = world,
                .GridPath = gridPath,
                .GridRelativePath = GRID_NAME,
                .PreviousGridDigest = ComputeSaveDigest(original),
                .Grid = grid,
            },
            writer);
        REQUIRE(result.Status == WorldGridSaveStatus::Interrupted);
        REQUIRE(ReadAsset(worldPath) == world);
        constexpr int32 QUIET_MILLISECONDS = 1000;
        QTest::qWait(QUIET_MILLISECONDS);
        CHECK(hasOutsideWorld() == false);
        CHECK(IsShowingGrid(workspace, original) == true);

        // The other Editor stopped: the notice leads to the question that settles the pair.
        lock.unlock();
        REQUIRE(WaitForNotice(workspace) == true);
        CHECK(hasOutsideWorld() == false);
        QPushButton* reloadOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldExternalReload"));
        REQUIRE(reloadOrNull != nullptr);
        QString text;
        AnswerDialog(workspace, QStringLiteral("Finish Save"), text);
        reloadOrNull->click();
        CHECK(hasOutsideWorld() == true);
        CHECK(ReadAsset(gridPath) == grid);
        CHECK(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, grid) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
              true);
    }
}

TEST_CASE("An outside World save waits for scene preparation and keeps the drawn scene until the new one is ready",
          "[editor][voxel][voxel-edit][world-grid-save][external-change]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    const QString gridPath = project.filePath(GRID_NAME);
    const QString worldPath = project.filePath(QStringLiteral("scene.world.json"));
    WriteSeamLuvox(gridPath);
    const QByteArray original = ReadAsset(gridPath);
    const QString source = WriteSceneSource(project);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const auto settle = [](WorldWorkspace& inoutWorkspace) {
        REQUIRE(QTest::qWaitFor(
                    [&inoutWorkspace]() {
                        return inoutWorkspace.CanSave() == true && inoutWorkspace.IsSavePending() == false;
                    },
                    SCENE_TIMEOUT_MILLISECONDS) == true);
    };
    QString key;
    {
        WorldWorkspace author(tools, nullptr);
        author.SetProject(project.path(), 1);
        REQUIRE(author.Create(worldPath) == true);
        REQUIRE(author.ImportScene(source) == true);
        settle(author);
        key = AddGrid(author);
        settle(author);
        REQUIRE(author.Save() == true);
        settle(author);
        REQUIRE(author.Dirty() == false);
        author.StopPreview();
    }
    const QByteArray world = RenameInFile(worldPath, key, EDITED_NAME);
    const QByteArray grid = CookWithCell(gridPath, OUTSIDE_EDIT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.Open(worldPath) == true);
    REQUIRE(workspace.IsSceneBusy() == true);
    const QJsonObject opened = workspace.Document().Draft();
    const auto hasOutsideWorld = [&]() {
        return workspace.Document().Entity(key).value(QStringLiteral("name")).toString() == EDITED_NAME;
    };

    WriteBytes(worldPath, world);
    workspace.CheckForExternalChange();
    CHECK(workspace.Document().Draft() == opened);
    REQUIRE(QTest::qWaitFor(hasOutsideWorld, SCENE_TIMEOUT_MILLISECONDS) == true);
    settle(workspace);
    REQUIRE(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, original) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
            true);

    // A rename changes no cooked asset, so only the grid's own revision can ask for a new extraction.
    WriteBytes(gridPath, grid);
    WriteBytes(worldPath, RenameInFile(worldPath, key, QStringLiteral("Third name")));
    REQUIRE(QTest::qWaitFor([&]() { return hasOutsideWorld() == false; }, SCENE_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.GetRenderPreview().Scene().Voxels.size() == 1);
    REQUIRE(QTest::qWaitFor([&]() { return IsShowingGrid(workspace, grid) == true; }, SCENE_TIMEOUT_MILLISECONDS) ==
            true);
    settle(workspace);
    CHECK(workspace.Dirty() == false);
    workspace.StopPreview();
}

TEST_CASE("Private Copy separates one entity from a shared grid before any conflict",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    EditedPair pair(false);
    ClickButton(pair.GetPanel(), QStringLiteral("worldVoxelPrivateCopy"));
    INFO(GetStatus(pair.Workspace).toStdString());
    CHECK(pair.GetPanel().GetSession().GetProjectRelativePath() == QStringLiteral("grid-copy.luvox"));
    CHECK(ReadAsset(pair.GridPath) == pair.PreviousGrid);
    CHECK(ReadAsset(pair.WorldPath) == pair.PreviousWorld);
    CHECK(pair.Workspace.Dirty() == true);
    pair.SaveAndCheck();
    CHECK(ReadAsset(pair.GridPath) == pair.PreviousGrid);
}

TEST_CASE("Grid saves check the revision, take turns and report their own landed write",
          "[editor][voxel][voxel-edit][world-grid-save]")
{
    EditedPair pair(false);
    VoxelEditSession& session = pair.GetPanel().GetSession();
    QString error;
    SECTION("another editor holds the grid")
    {
        QLockFile lock(pair.GridPath + QStringLiteral(".ludus-editor-lock"));
        REQUIRE(lock.tryLock(0) == true);
        CHECK(session.Save(error, pair.Writer) == false);
        CHECK(error.contains(QStringLiteral("another editor")) == true);
        CHECK(pair.Workspace.Save() == false);
        pair.CheckPreviousFiles();
        pair.CheckOpenDraft();
    }
    SECTION("a landed write that cannot be undone")
    {
        pair.Writer.Failures.insert(0, true);
        pair.Writer.Failures.insert(1, false);
        REQUIRE(session.Save(error, pair.Writer) == false);
        CHECK(session.IsDirty() == true);
        pair.SaveAndCheck();
    }
}

TEST_CASE("Voxel asset usage names saved Worlds and other entities", "[editor][voxel][voxel-edit][world-grid-save]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir project(QFileInfo(temporary.path()).canonicalFilePath());
    REQUIRE(project.mkpath(QStringLiteral("worlds")) == true);
    REQUIRE(project.mkpath(QStringLiteral("out")) == true);
    QString key;
    const QString open = WriteVoxelWorld(project, GRID_NAME, key, nullptr, 1, QStringLiteral("open.world.json"));
    static_cast<void>(WriteVoxelWorld(project, GRID_NAME, key, nullptr, 1, QStringLiteral("worlds/b.world.json")));
    static_cast<void>(WriteVoxelWorld(project, GRID_NAME, key, nullptr, 1, QStringLiteral("out/c.world.json")));
    static_cast<void>(
        WriteVoxelWorld(project, QStringLiteral("else.luvox"), key, nullptr, 1, QStringLiteral("d.world.json")));
    WriteBytes(project.filePath(QStringLiteral("damaged.world.json")), QByteArrayLiteral("{"));
    const VoxelAssetUsage usage = FindVoxelAssetUsage(project.path(), GRID_NAME, open);
    CHECK(usage.Worlds == QStringList{QStringLiteral("worlds/b.world.json")});
    CHECK(usage.IsComplete == true);
    CHECK(CountVoxelAssetEntities(QJsonDocument::fromJson(ReadAsset(open)).object(), GRID_NAME) == 1);

    const QString extension = QStringLiteral(".luvox");
    const QString suffix = QStringLiteral("-copy");
    CHECK(FindFreeSiblingPath(project.path(), GRID_NAME, suffix, extension) == QStringLiteral("grid-copy.luvox"));
    WriteBytes(project.filePath(QStringLiteral("grid-copy.luvox")), QByteArrayLiteral("taken"));
    CHECK(FindFreeSiblingPath(project.path(), GRID_NAME, suffix, extension) == QStringLiteral("grid-copy-2.luvox"));
}
} // namespace ludus::editor::tests
