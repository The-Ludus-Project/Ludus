#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/workspace_style.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;

constexpr int32 TIMEOUT_MILLISECONDS = 30000;
/// Longer than the watch needs to settle, for changes that must not be applied.
constexpr int32 QUIET_MILLISECONDS = 800;

const QString OUTSIDE_NAME = QStringLiteral("Renamed outside");
const QString DRAFT_NAME = QStringLiteral("Renamed here");
const QString PENDING_NAME = QStringLiteral("Typed but not applied");

/// Replace a file the way editors and Git do, so the watched path names a new file afterwards.
void ReplaceFile(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    REQUIRE(file.commit() == true);
}

[[nodiscard]] QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

/// A project with one saved World of two cubes and a light, open and settled in a workspace.
struct OpenWorld final
{
    OpenWorld()
    {
        REQUIRE(Temporary.isValid() == true);
        Project = QDir(QFileInfo(Temporary.path()).canonicalFilePath());
        Path = Project.filePath(QStringLiteral("room.world.json"));
        QByteArray schema;
        QString error;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
        REQUIRE(Outside.LoadSchema(schema, error) == true);
        REQUIRE(Outside.New(error) == true);
        const identity::EntropySource source = MakeSequentialEntropySource(Entropy);
        REQUIRE(CreateWorldObject(Outside, source, QStringLiteral("Cube"), Kept, error) == true);
        REQUIRE(CreateWorldObject(Outside, source, QStringLiteral("Cube"), Removed, error) == true);
        QString light;
        REQUIRE(CreateWorldObject(Outside, source, QStringLiteral("Directional Light"), light, error) == true);
        ReplaceFile(Path, Outside.Encode());
        Workspace.SetProject(Project.path(), 1);
        REQUIRE(Workspace.Open(Path) == true);
        WaitForPreview();
    }

    void WaitForPreview()
    {
        REQUIRE(QTest::qWaitFor([this]() { return Workspace.GetRenderPreview().Scene().Identity.isEmpty() == false; },
                                TIMEOUT_MILLISECONDS) == true);
        QTest::qWait(QUIET_MILLISECONDS);
    }
    /// Rename the kept cube in the file, as another program would.
    void RenameOutside(const QString& name)
    {
        QString error;
        REQUIRE(Outside.RenameEntity(Kept, error, name) == true);
        ReplaceFile(Path, Outside.Encode());
    }
    void TypeName(const QString& name)
    {
        REQUIRE(Workspace.SelectEntity(Kept) == true);
        QLineEdit* fieldOrNull = Workspace.findChild<QLineEdit*>(QStringLiteral("worldEntityName"));
        REQUIRE(fieldOrNull != nullptr);
        fieldOrNull->selectAll();
        QTest::keyClicks(fieldOrNull, name);
    }
    void RenameHere(const QString& name)
    {
        TypeName(name);
        REQUIRE(Workspace.Apply() == true);
    }
    [[nodiscard]] QString GetName() const
    {
        return Workspace.Document().Entity(Kept).value(QStringLiteral("name")).toString();
    }
    [[nodiscard]] bool WaitForName(const QString& name) const
    {
        return QTest::qWaitFor([this, &name]() { return GetName() == name; }, TIMEOUT_MILLISECONDS);
    }
    [[nodiscard]] bool IsNoticeShown() const
    {
        const QWidget* noticeOrNull = Workspace.findChild<QWidget*>(QStringLiteral("worldExternalChange"));
        REQUIRE(noticeOrNull != nullptr);
        return noticeOrNull->isHidden() == false;
    }
    [[nodiscard]] bool WaitForNotice(const QString& words) const
    {
        return QTest::qWaitFor(
            [this, &words]() { return IsNoticeShown() == true && GetNotice().contains(words) == true; },
            TIMEOUT_MILLISECONDS);
    }
    [[nodiscard]] bool WaitForNoNotice() const
    {
        return QTest::qWaitFor([this]() { return IsNoticeShown() == false; }, TIMEOUT_MILLISECONDS);
    }
    [[nodiscard]] QString GetNotice() const
    {
        const QLabel* labelOrNull = Workspace.findChild<QLabel*>(QStringLiteral("worldExternalChangeText"));
        REQUIRE(labelOrNull != nullptr);
        return labelOrNull->text();
    }
    [[nodiscard]] QPushButton& GetButton(const QString& name) const
    {
        QPushButton* buttonOrNull = Workspace.findChild<QPushButton*>(name);
        REQUIRE(buttonOrNull != nullptr);
        return *buttonOrNull;
    }
    [[nodiscard]] QPushButton& GetKeep() const
    {
        return GetButton(QStringLiteral("worldExternalKeep"));
    }
    [[nodiscard]] QPushButton& GetReload() const
    {
        return GetButton(QStringLiteral("worldExternalReload"));
    }
    /// Press Reload from Disk and answer its question with `choice`. Returns the question's explanation.
    [[nodiscard]] QString Reload(const QString& choice)
    {
        QString explanation;
        QTimer::singleShot(0, &Workspace, [&explanation, &choice]() {
            QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(boxOrNull != nullptr);
            CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
            explanation = boxOrNull->informativeText();
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if (button->text().remove(QLatin1Char('&')) == choice)
                {
                    button->click();
                    return;
                }
            }
            boxOrNull->reject();
            FAIL("The question has no button " << choice.toStdString());
        });
        GetReload().click();
        return explanation;
    }

    QTemporaryDir Temporary;
    QDir Project;
    QString Path;
    SequentialEntropy Entropy;
    /// The World as another program edits it.
    WorldDocument Outside;
    QString Kept;
    QString Removed;
    WorldWorkspace Workspace;
};
} // namespace

TEST_CASE("An outside World save refreshes a clean World as one undoable revision", "[editor][world][external-change]")
{
    OpenWorld world;
    REQUIRE(world.Workspace.SelectEntities({world.Kept, world.Removed}) == true);
    RenderPreview& preview = world.Workspace.GetRenderPreview();
    QJsonObject camera = preview.Navigation();
    camera.insert(QStringLiteral("eyeX"), 2.5);
    preview.RestoreNavigation(camera);
    camera = preview.Navigation();
    const QByteArray drawn = preview.Scene().Identity;
    const usize cursor = world.Workspace.Document().GetHistory().GetCursor();
    const QString before = world.GetName();

    QString error;
    REQUIRE(world.Outside.RemoveEntity(world.Removed, error) == true);
    world.RenameOutside(OUTSIDE_NAME);
    REQUIRE(world.WaitForName(OUTSIDE_NAME) == true);

    // The refresh is accepted before its extraction finishes, and the previous view stays until then.
    CHECK(preview.Scene().Identity == drawn);
    CHECK(world.IsNoticeShown() == false);
    CHECK(world.Workspace.Dirty() == false);
    CHECK(world.Workspace.Document().Draft() == world.Outside.Draft());
    CHECK(world.Workspace.Document().GetHistory().GetCursor() == cursor + 1);
    CHECK(world.Workspace.GetSelectedEntity() == world.Kept);
    REQUIRE(QTest::qWaitFor([&preview, &drawn]() { return preview.Scene().Identity != drawn; }, TIMEOUT_MILLISECONDS) ==
            true);
    CHECK(preview.Navigation() == camera);

    world.Workspace.Undo();
    CHECK(world.GetName() == before);
    CHECK(world.Workspace.Document().Entity(world.Removed).isEmpty() == false);
    CHECK(world.Workspace.Dirty() == true);
    CHECK(ReadFile(world.Path) == world.Outside.Encode());
    world.Workspace.Redo();
    CHECK(world.Workspace.Dirty() == false);
    CHECK(world.GetName() == OUTSIDE_NAME);
}

TEST_CASE("Several quick World writes settle into one refresh", "[editor][world][external-change]")
{
    constexpr int32 WRITES = 6;
    constexpr int32 WRITE_INTERVAL_MILLISECONDS = 40;
    OpenWorld world;
    const usize cursor = world.Workspace.Document().GetHistory().GetCursor();
    for (int32 i = 0; i < WRITES; ++i)
    {
        world.RenameOutside(QStringLiteral("Write %1").arg(i));
        QTest::qWait(WRITE_INTERVAL_MILLISECONDS);
        // Git also removes files before it writes them again.
        REQUIRE(QFile::remove(world.Path) == true);
    }
    world.RenameOutside(OUTSIDE_NAME);
    REQUIRE(world.WaitForName(OUTSIDE_NAME) == true);
    QTest::qWait(QUIET_MILLISECONDS);
    CHECK(world.Workspace.Document().GetHistory().GetCursor() == cursor + 1);
    CHECK(world.IsNoticeShown() == false);
}

TEST_CASE("An outside World save never replaces unsaved edits by itself", "[editor][world][external-change]")
{
    OpenWorld world;
    world.RenameHere(DRAFT_NAME);
    const QJsonObject draft = world.Workspace.Document().Draft();
    const uint64 revision = world.Workspace.Document().GetHistory().Revision();
    world.RenameOutside(OUTSIDE_NAME);
    REQUIRE(world.WaitForNotice(QStringLiteral("Your unsaved edits are kept.")) == true);
    CHECK(world.Workspace.Document().Draft() == draft);
    CHECK(world.Workspace.Document().GetHistory().Revision() == revision);
    CHECK(world.Workspace.CanUndo() == true);
    CHECK(world.GetKeep().isHidden() == false);
    CHECK(world.GetReload().isHidden() == false);

    SECTION("Save still refuses until the author chooses")
    {
        CHECK(world.Workspace.Save() == false);
        CHECK(world.IsNoticeShown() == true);
        CHECK(world.Workspace.Document().Draft() == draft);
        CHECK(ReadFile(world.Path) == world.Outside.Encode());
    }
    SECTION("Keep Mine saves over the revision the author saw")
    {
        world.GetKeep().click();
        CHECK(world.IsNoticeShown() == false);
        CHECK(world.Workspace.Document().Draft() == draft);
        CHECK(world.Workspace.Dirty() == true);
        // The saved state is now the outside revision, so undoing the draft does not look saved.
        world.Workspace.Undo();
        CHECK(world.Workspace.Dirty() == true);
        world.Workspace.Redo();
        REQUIRE(world.Workspace.Save() == true);
        CHECK(world.Workspace.Dirty() == false);
        CHECK(ReadFile(world.Path) == world.Workspace.Document().Encode());
        CHECK(world.GetName() == DRAFT_NAME);
    }
    SECTION("Keep Mine does not cover a later outside save")
    {
        world.GetKeep().click();
        world.RenameOutside(QStringLiteral("Renamed again"));
        CHECK(world.Workspace.Save() == false);
        REQUIRE(world.WaitForNotice(QStringLiteral("changed on disk")) == true);
        CHECK(world.Workspace.Document().Draft() == draft);
        CHECK(ReadFile(world.Path) == world.Outside.Encode());
    }
    SECTION("Reload names what it replaces and Cancel keeps it")
    {
        world.TypeName(PENDING_NAME);
        REQUIRE(world.Workspace.HasPendingInspectorEdits() == true);
        QTest::qWait(QUIET_MILLISECONDS);
        const QString explanation = world.Reload(QStringLiteral("Cancel"));
        CHECK(explanation.contains(QStringLiteral("applied World edits are replaced")) == true);
        CHECK(explanation.contains(QStringLiteral("fields in Properties")) == true);
        CHECK(world.Workspace.Document().Draft() == draft);
        CHECK(world.Workspace.HasPendingInspectorEdits() == true);
        REQUIRE(world.WaitForNotice(QStringLiteral("changed on disk")) == true);

        QTest::qWait(QUIET_MILLISECONDS);
        static_cast<void>(world.Reload(QStringLiteral("Reload and Replace")));
        CHECK(world.GetName() == OUTSIDE_NAME);
        CHECK(world.Workspace.Dirty() == false);
        CHECK(world.IsNoticeShown() == false);
        CHECK(QFileInfo::exists(world.Path + QStringLiteral(".ludus-recovery")) == false);
        world.Workspace.Undo();
        CHECK(world.Workspace.Document().Draft() == draft);
    }
}

TEST_CASE("An unusable World file keeps the accepted World and a later valid write recovers",
          "[editor][world][external-change]")
{
    const bool hasDraft = GENERATE(false, true);
    CAPTURE(hasDraft);
    OpenWorld world;
    if (hasDraft == true)
    {
        world.RenameHere(DRAFT_NAME);
    }
    const QJsonObject accepted = world.Workspace.Document().Draft();
    const QByteArray encoded = world.Outside.Encode();

    SECTION("Partial")
    {
        ReplaceFile(world.Path, encoded.first(encoded.size() / 2));
        REQUIRE(world.WaitForNotice(QStringLiteral("is not a usable World")) == true);
    }
    SECTION("Empty")
    {
        ReplaceFile(world.Path, {});
        REQUIRE(world.WaitForNotice(QStringLiteral("is not a usable World")) == true);
    }
    SECTION("Against the schema")
    {
        QByteArray invalid = encoded;
        ReplaceFile(world.Path, invalid.replace("\"components\"", "\"parts\""));
        REQUIRE(world.WaitForNotice(QStringLiteral("is not a usable World")) == true);
    }
    SECTION("Missing")
    {
        REQUIRE(QFile::remove(world.Path) == true);
        REQUIRE(world.WaitForNotice(QStringLiteral("was moved or deleted")) == true);
    }
    CHECK(world.Workspace.Document().Draft() == accepted);
    CHECK(world.Workspace.Dirty() == hasDraft);
    CHECK(world.GetReload().isHidden() == true);
    CHECK(world.GetKeep().isHidden() == false);

    world.RenameOutside(OUTSIDE_NAME);
    if (hasDraft == true)
    {
        REQUIRE(world.WaitForNotice(QStringLiteral("Reload from Disk takes the file instead")) == true);
        CHECK(world.Workspace.Document().Draft() == accepted);
        CHECK(world.GetReload().isHidden() == false);
    }
    else
    {
        REQUIRE(world.WaitForName(OUTSIDE_NAME) == true);
        CHECK(world.IsNoticeShown() == false);
        CHECK(world.Workspace.Dirty() == false);
    }
}

TEST_CASE("Keep Mine writes an unusable or missing World file again", "[editor][world][external-change]")
{
    const bool isMissing = GENERATE(false, true);
    CAPTURE(isMissing);
    OpenWorld world;
    const QJsonObject accepted = world.Workspace.Document().Draft();
    if (isMissing == true)
    {
        REQUIRE(QFile::remove(world.Path) == true);
    }
    else
    {
        ReplaceFile(world.Path, QByteArrayLiteral("{"));
    }
    REQUIRE(world.WaitForNotice(QStringLiteral("The open World is unchanged.")) == true);
    world.GetKeep().click();
    CHECK(world.IsNoticeShown() == false);
    CHECK(world.Workspace.Dirty() == true);
    CHECK(world.Workspace.Document().Draft() == accepted);

    SECTION("Save")
    {
        REQUIRE(world.Workspace.Save() == true);
        CHECK(ReadFile(world.Path) == world.Workspace.Document().Encode());
        CHECK(world.Workspace.Dirty() == false);
        QTest::qWait(QUIET_MILLISECONDS);
        CHECK(world.IsNoticeShown() == false);
    }
    SECTION("A file that comes back is not overwritten")
    {
        world.RenameOutside(OUTSIDE_NAME);
        CHECK(world.Workspace.Save() == false);
        REQUIRE(world.WaitForNotice(QStringLiteral("changed on disk")) == true);
        CHECK(ReadFile(world.Path) == world.Outside.Encode());
        CHECK(world.Workspace.Document().Draft() == accepted);
    }
}

TEST_CASE("The Editor's own World save causes no notice or refresh", "[editor][world][external-change]")
{
    OpenWorld world;
    world.RenameHere(DRAFT_NAME);
    REQUIRE(world.Workspace.Save() == true);
    const uint64 revision = world.Workspace.Document().GetHistory().Revision();
    QTest::qWait(QUIET_MILLISECONDS);
    CHECK(world.IsNoticeShown() == false);
    CHECK(world.Workspace.Document().GetHistory().Revision() == revision);
    CHECK(world.GetName() == DRAFT_NAME);

    // Formatting alone is no edit, and the next Save compares with the reformatted file.
    ReplaceFile(world.Path, world.Workspace.Document().Encode() + '\n');
    QTest::qWait(QUIET_MILLISECONDS);
    CHECK(world.IsNoticeShown() == false);
    CHECK(world.Workspace.Document().GetHistory().Revision() == revision);
    world.RenameHere(OUTSIDE_NAME);
    CHECK(world.Workspace.Save() == true);
}

TEST_CASE("An outside World save waits for Play to end", "[editor][world][external-change]")
{
    OpenWorld world;
    const QJsonObject played = world.Workspace.Document().Draft();
    world.Workspace.SetPlayingElsewhere(true);
    world.RenameOutside(OUTSIDE_NAME);
    QTest::qWait(QUIET_MILLISECONDS);
    CHECK(world.Workspace.Document().Draft() == played);
    CHECK(world.IsNoticeShown() == false);
    world.Workspace.SetPlayingElsewhere(false);
    CHECK(world.WaitForName(OUTSIDE_NAME) == true);
}

TEST_CASE("The outside-change notice shows its whole message and choices at each width",
          "[editor][world][external-change][layout]")
{
    constexpr int32 WINDOW_HEIGHT = 700;
    const int32 width = GENERATE(640, 1280);
    CAPTURE(width);
    OpenWorld world;
    ApplyWorkspaceStyle(&world.Workspace);
    world.Workspace.resize(width, WINDOW_HEIGHT);
    world.Workspace.show();
    world.RenameHere(DRAFT_NAME);
    world.RenameOutside(OUTSIDE_NAME);
    REQUIRE(world.WaitForNotice(QStringLiteral("Your unsaved edits are kept.")) == true);
    QTest::qWait(QUIET_MILLISECONDS);
    const QWidget* noticeOrNull = world.Workspace.findChild<QWidget*>(QStringLiteral("worldExternalChange"));
    const QLabel* messageOrNull = world.Workspace.findChild<QLabel*>(QStringLiteral("worldExternalChangeText"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(messageOrNull != nullptr);
    CHECK(messageOrNull->height() >= messageOrNull->heightForWidth(messageOrNull->width()));
    for (const QPushButton* button : {&world.GetKeep(), &world.GetReload()})
    {
        CHECK(button->width() >= button->sizeHint().width());
        CHECK(noticeOrNull->rect().contains(button->geometry()) == true);
    }
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (captures.isEmpty() == false)
    {
        REQUIRE(world.Workspace.grab().save(captures + QStringLiteral("world-external-change-%1.png").arg(width)) ==
                true);
    }
}
} // namespace ludus::editor::tests
