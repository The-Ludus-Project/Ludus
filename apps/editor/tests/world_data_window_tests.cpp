#include "internal/world_data_document.h"
#include "internal/world_data_editor.h"
#include "internal/world_data_live_set.h"
#include "internal/world_data_pages.h"
#include "world_data_fixture.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <catch2/catch_test_macros.hpp>

// The World Data window with keyboard and pointer (issue 4207).

namespace
{
using namespace ludus::editor;
using namespace ludus::editor::tests;
using ludus::foundation::int32;
using ludus::runtime::render_script_staging::ValueType;
using ludus::runtime::world_data::WorldElementSpace;
using ludus::runtime::world_data::tests::FenceWorld;

constexpr int32 WAIT_MILLISECONDS = 5000;
constexpr int32 SMALL_CAPACITY = 4;

/// Project, World, host and window.
struct WindowFixture final
{
    QTemporaryDir Directory;
    WorldDataTestWorld World;
    FenceWorld Fences;
    WorldDataTestHost Host{World};
    WorldDataDocument Document;
    WorldDataLiveSet Live{Document, Host};
    WorldDataEditor Window{Document, Host, Live};

    WindowFixture()
    {
        REQUIRE(Directory.isValid() == true);
        Document.SetProject(QDir(Directory.path()).canonicalPath());
        static_cast<void>(Fences.Add(World.Left.toStdString(), 2));
        static_cast<void>(Fences.Add(World.Right.toStdString(), 1));
        Host.SetProviders({MakeFenceProvider(Fences)});
        Window.show();
        REQUIRE(QTest::qWaitForWindowExposed(&Window) == true);
    }

    template <typename WidgetType>
    [[nodiscard]] WidgetType& Get(const char* name)
    {
        WidgetType* widgetOrNull = Window.findChild<WidgetType*>(QString::fromLatin1(name));
        INFO(name);
        REQUIRE(widgetOrNull != nullptr);
        return *widgetOrNull;
    }
    void ShowTab(const QString& title)
    {
        QTabWidget& tabs = Get<QTabWidget>("worldDataTabs");
        for (int32 index = 0; index < tabs.count(); ++index)
        {
            if (tabs.tabText(index) == title)
            {
                tabs.setCurrentIndex(index);
                Settle();
                return;
            }
        }
        FAIL("Unknown World Data tab");
    }
    /// Let the scheduled preview run.
    void Settle()
    {
        QApplication::processEvents();
        QApplication::processEvents();
    }
    void Choose(const char* name, const QString& text)
    {
        QComboBox& box = Get<QComboBox>(name);
        for (int32 index = 0; index < box.count(); ++index)
        {
            if (box.itemText(index).contains(text) == true)
            {
                box.setCurrentIndex(index);
                Q_EMIT box.activated(index);
                Settle();
                return;
            }
        }
        INFO(name << " has no choice " << text.toStdString());
        FAIL("Missing choice");
    }
    void Click(const char* name)
    {
        QPushButton& button = Get<QPushButton>(name);
        INFO(name);
        REQUIRE(button.isEnabled() == true);
        REQUIRE(button.isVisible() == true);
        QTest::mouseClick(&button, Qt::LeftButton);
        Settle();
    }
    void Select(const char* tree, const QString& value)
    {
        QTreeWidget& rows = Get<QTreeWidget>(tree);
        for (int32 row = 0; row < rows.topLevelItemCount(); ++row)
        {
            if (rows.topLevelItem(row)->data(0, Qt::UserRole).toString() == value)
            {
                rows.setCurrentItem(rows.topLevelItem(row));
                return;
            }
        }
        INFO(tree << " has no row " << value.toStdString());
        FAIL("Missing row");
    }
    /// Return acts on the list that has the keyboard focus.
    void PressReturn(QTreeWidget& inoutList)
    {
        Window.activateWindow();
        inoutList.setFocus();
        REQUIRE(QTest::qWaitFor([&inoutList]() { return inoutList.hasFocus(); }, WAIT_MILLISECONDS) == true);
        QTest::keyClick(&inoutList, Qt::Key_Return);
        Settle();
    }
    [[nodiscard]] QString GetText(const char* label)
    {
        return Get<QLabel>(label).text();
    }
    /// Save the window for the documentation when its variable names a directory.
    void Capture(const QString& name)
    {
        const QString directory = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
        if (directory.isEmpty() == false)
        {
            Settle();
            REQUIRE(Window.grab().save(QDir(directory).filePath(name)) == true);
        }
    }
};

/// Answer the next modal dialog from its own event loop.
/// @param accept Object name of the button to press, or empty for Escape.
void AnswerDialog(const QString& dialog, const QString& accept, bool& outWasShown, const QString& capture = {})
{
    outWasShown = false;
    bool* wasShown = &outWasShown;
    QTimer::singleShot(0, qApp, [dialog, accept, wasShown, capture]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        if (modalOrNull == nullptr || modalOrNull->objectName() != dialog)
        {
            return;
        }
        *wasShown = true;
        const QString directory = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
        if (directory.isEmpty() == false && capture.isEmpty() == false)
        {
            static_cast<void>(modalOrNull->grab().save(QDir(directory).filePath(capture)));
        }
        QPushButton* buttonOrNull = accept.isEmpty() == true ? nullptr : modalOrNull->findChild<QPushButton*>(accept);
        if (buttonOrNull != nullptr)
        {
            buttonOrNull->click();
            return;
        }
        QTest::keyClick(modalOrNull, Qt::Key_Escape);
    });
}
} // namespace

TEST_CASE("A new declaration maps by drag, menu, constant and keyboard, then applies as one step",
          "[editor][world-data]")
{
    WindowFixture fixture;
    fixture.Window.BeginNew(QStringLiteral("Main/edges"));
    fixture.Settle();
    CHECK(fixture.GetText("worldDataDraftState").contains(QStringLiteral("not applied")) == true);
    CHECK(fixture.Document.GetDraft().Entries.isEmpty() == true);

    fixture.ShowTab(QStringLiteral("Selection"));
    fixture.Choose("worldDataComponent", QStringLiteral("Analytic Surface"));
    CHECK(fixture.Get<QTreeWidget>("worldDataMembers").topLevelItemCount() == 2);

    fixture.ShowTab(QStringLiteral("Output Layout"));
    QTreeWidget& layout = fixture.Get<QTreeWidget>("worldDataLayoutFields");
    REQUIRE(layout.topLevelItemCount() >= 3);
    CHECK(layout.topLevelItem(0)->text(1).contains(QStringLiteral("OriginWorld")) == true);

    fixture.ShowTab(QStringLiteral("Mapping"));
    WorldDataFieldTree& fields = fixture.Get<WorldDataFieldTree>("worldDataFields");
    REQUIRE(fields.topLevelItemCount() == 3);
    DropSource(fields, QStringLiteral("OriginWorld"), QStringLiteral("pose.position"));
    fixture.Settle();
    REQUIRE(fixture.Window.GetCandidate().Entry.Mappings.size() == 1);
    CHECK(fixture.Window.GetCandidate().Entry.Mappings[0].Source == QStringLiteral("pose.position"));

    // The same operation from the field's menu.
    fixture.Select("worldDataFields", QStringLiteral("DirectionWorld"));
    Q_EMIT fields.customContextMenuRequested(fields.visualItemRect(fields.currentItem()).center());
    QMenu* menuOrNull = fixture.Window.findChild<QMenu*>(QStringLiteral("worldDataFieldMenu"));
    REQUIRE(menuOrNull != nullptr);
    QAction* axisOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("worldDataMapFrom:pose.axis-x"));
    REQUIRE(axisOrNull != nullptr);
    axisOrNull->trigger();
    menuOrNull->close();
    fixture.Settle();
    CHECK(fixture.Window.GetCandidate().Entry.Mappings.size() == 2);

    // Return maps the selected source from the keyboard; an incompatible one is reported beside the field.
    fixture.Select("worldDataFields", QStringLiteral("Side"));
    fixture.Select("worldDataSources", QStringLiteral("pose.position"));
    fixture.PressReturn(fixture.Get<QTreeWidget>("worldDataSources"));
    fixture.Settle();
    CHECK(fixture.Window.GetCandidate().Entry.Mappings.size() == 3);
    CHECK(fixture.GetText("worldDataMappingProblem").contains(QStringLiteral("Side")) == true);
    CHECK(fixture.Window.Apply() == false);
    CHECK(fixture.Document.GetDraft().Entries.isEmpty() == true);

    fixture.Select("worldDataFields", QStringLiteral("Side"));
    bool wasShown = false;
    QTimer::singleShot(0, qApp, [&wasShown]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        QLineEdit* laneOrNull = modalOrNull == nullptr
                                    ? nullptr
                                    : modalOrNull->findChild<QLineEdit*>(QStringLiteral("worldDataConstantLane0"));
        if (laneOrNull != nullptr)
        {
            wasShown = true;
            laneOrNull->setText(QStringLiteral("1"));
            QTest::keyClick(laneOrNull, Qt::Key_Return);
        }
    });
    fixture.Click("worldDataConstant");
    REQUIRE(wasShown == true);
    CHECK(fixture.GetText("worldDataPreviewState").contains(QStringLiteral("2 of 8")) == true);
    CHECK(fixture.Get<QTreeWidget>("worldDataRecords").topLevelItemCount() == 2);
    fixture.Capture(QStringLiteral("world-data-mapping.png"));

    // Undo steps back through the candidate, not through the project.
    fixture.Click("worldDataUndo");
    CHECK(fixture.Window.GetCandidate().Entry.Mappings.last().Constant.isEmpty() == true);
    fixture.Click("worldDataRedo");
    fixture.Window.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&fixture.Window) == true);
    QTest::keyClick(&fixture.Window, Qt::Key_Return, Qt::ControlModifier);
    // A button's shortcut shows the press before it clicks.
    REQUIRE(QTest::qWaitFor([&fixture]() { return fixture.Document.GetDraft().Entries.size() == 1; },
                            WAIT_MILLISECONDS) == true);
    fixture.Settle();
    CHECK(fixture.GetText("worldDataDraftState").contains(QStringLiteral("not saved")) == true);
    REQUIRE(fixture.Live.GetPublications().size() == 1);
    fixture.Live.Flush();
    CHECK(fixture.Live.GetPublications()[0].Preview->GetSnapshot().ActiveCount == 2);
    fixture.Click("worldDataSave");
    CHECK(fixture.Document.IsDirty() == false);

    WorldDataDocument reopened;
    reopened.SetProject(fixture.Document.GetProjectRoot());
    CHECK((reopened.GetDraft() == fixture.Document.GetDraft()) == true);
    fixture.Click("worldDataUndo");
    CHECK(fixture.Document.GetDraft().Entries.isEmpty() == true);
}

TEST_CASE("Extraction lists a provider's operations before mapping and finds the owner of a compacted row",
          "[editor][world-data]")
{
    WindowFixture fixture;
    fixture.Window.BeginNew(QStringLiteral("Main/edges"));
    fixture.ShowTab(QStringLiteral("Selection"));
    fixture.Choose("worldDataComponent", QStringLiteral("Analytic Surface"));
    fixture.ShowTab(QStringLiteral("Extraction"));
    CHECK(fixture.Get<QComboBox>("worldDataOperation").currentText().startsWith(QStringLiteral("Read Component")) ==
          true);
    fixture.Get<QComboBox>("worldDataOperation").setCurrentIndex(2);
    Q_EMIT fixture.Get<QComboBox>("worldDataOperation").activated(2);
    fixture.Settle();
    CHECK(fixture.Window.GetCandidate().Entry.Extraction.Operation == QStringLiteral("edges"));
    CHECK(fixture.GetText("worldDataCapability").contains(QStringLiteral("Edge.PointLocal")) == true);
    CHECK(fixture.GetText("worldDataCapability").contains(QStringLiteral("complete coverage")) == true);
    fixture.Choose("worldDataSpace", QStringLiteral("Local"));
    CHECK(fixture.Window.GetCandidate().Entry.Extraction.Space == WorldElementSpace::Local);
    fixture.Choose("worldDataSpace", QStringLiteral("World"));
    fixture.Choose("worldDataPredicateField", QStringLiteral("Edge.Side"));
    QLineEdit& value = fixture.Get<QLineEdit>("worldDataPredicateValue");
    // A value that is not a number is refused beside the field.
    value.setText(QStringLiteral("left"));
    QTest::keyClick(&value, Qt::Key_Return);
    CHECK(fixture.Window.GetCandidate().Entry.Extraction.Predicates.isEmpty() == true);
    CHECK(fixture.GetText("worldDataCounts").contains(QStringLiteral("number")) == true);
    value.setText(QStringLiteral("1"));
    QTest::keyClick(&value, Qt::Key_Return);
    fixture.Settle();
    REQUIRE(fixture.Window.GetCandidate().Entry.Extraction.Predicates.size() == 1);

    fixture.ShowTab(QStringLiteral("Mapping"));
    WorldDataFieldTree& fields = fixture.Get<WorldDataFieldTree>("worldDataFields");
    DropSource(fields, QStringLiteral("OriginWorld"), QStringLiteral("element.Edge.PointLocal"));
    DropSource(fields, QStringLiteral("DirectionWorld"), QStringLiteral("element.Edge.NormalLocal"));
    DropSource(fields, QStringLiteral("Side"), QStringLiteral("element.Edge.Side"));
    fixture.Settle();
    fixture.ShowTab(QStringLiteral("Extraction"));
    INFO(fixture.GetText("worldDataProblem").toStdString());
    // Two sources give six edges, of which the condition keeps three.
    const QString counts = fixture.GetText("worldDataRecordCounts");
    INFO(counts.toStdString());
    CHECK(counts.contains(QStringLiteral("Matched sources 2")) == true);
    CHECK(counts.contains(QStringLiteral("Extracted elements 6")) == true);
    CHECK(counts.contains(QStringLiteral("Active records 3")) == true);
    CHECK(counts.contains(QStringLiteral("Capacity 8")) == true);
    fixture.Capture(QStringLiteral("world-data-extraction.png"));

    QTreeWidget& records = fixture.Get<QTreeWidget>("worldDataRecords");
    REQUIRE(records.topLevelItemCount() == 3);
    records.setCurrentItem(records.topLevelItem(2));
    fixture.PressReturn(records);
    CHECK(fixture.Host.Selection == QStringList{fixture.World.Right});
    CHECK(fixture.GetText("worldDataProblem").contains(QStringLiteral("element")) == true);

    // A disconnected provider keeps the declaration and says what to connect.
    fixture.Host.SetProviders({});
    fixture.Settle();
    CHECK(fixture.GetText("worldDataProblem").contains(QStringLiteral("fence-fixture")) == true);
    CHECK(records.topLevelItemCount() == 3);
}

TEST_CASE("A broken shader field is repaired in the window after a confirmation", "[editor][world-data]")
{
    WindowFixture fixture;
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry()};
    QString error;
    REQUIRE(fixture.Document.Edit(project, "Add World Data", error) == true);
    REQUIRE(fixture.Window.Open(QStringLiteral("edges")) == true);
    fixture.Settle();
    fixture.Live.Flush();
    REQUIRE(fixture.GetText("worldDataPreviewState").contains(QStringLiteral("version 1")) == true);

    WorldDataLayout renamed = MakeEdgeLayout(SMALL_CAPACITY);
    renamed.Fields[0].Name = QStringLiteral("PointWorld");
    fixture.Host.SetLayout(renamed);
    fixture.Settle();
    // The last complete version stays in the preview and in the published set.
    CHECK(fixture.GetText("worldDataPreviewState").contains(QStringLiteral("kept until")) == true);
    CHECK(fixture.Live.GetPublications()[0].Preview->GetSnapshot().HasRecords == true);
    fixture.Click("worldDataShowProblem");
    CHECK(fixture.Get<QTabWidget>("worldDataTabs").tabText(fixture.Get<QTabWidget>("worldDataTabs").currentIndex()) ==
          QStringLiteral("Mapping"));
    fixture.Select("worldDataFields", QStringLiteral("OriginWorld"));
    REQUIRE(fixture.Get<QPushButton>("worldDataRepair").isVisible() == true);
    fixture.Capture(QStringLiteral("world-data-repair.png"));

    // Escape keeps the mapping. The named action applies the repair as one undoable step.
    const QList<WorldDataMapping> before = fixture.Window.GetCandidate().Entry.Mappings;
    bool wasShown = false;
    AnswerDialog(QStringLiteral("worldDataConfirmation"), {}, wasShown);
    fixture.Click("worldDataRepair");
    REQUIRE(wasShown == true);
    CHECK((fixture.Window.GetCandidate().Entry.Mappings == before) == true);
    fixture.Select("worldDataFields", QStringLiteral("OriginWorld"));
    AnswerDialog(QStringLiteral("worldDataConfirmation"),
                 QStringLiteral("worldDataConfirmationApply"),
                 wasShown,
                 QStringLiteral("world-data-repair-confirmation.png"));
    fixture.Click("worldDataRepair");
    REQUIRE(wasShown == true);
    CHECK((fixture.Window.GetCandidate().Entry.Mappings == before) == false);
    fixture.Click("worldDataUndo");
    CHECK((fixture.Window.GetCandidate().Entry.Mappings == before) == true);
    fixture.Click("worldDataRedo");
    if (fixture.Window.GetCandidate().Entry.Mappings.size() < before.size())
    {
        WorldDataFieldTree& fields = fixture.Get<WorldDataFieldTree>("worldDataFields");
        DropSource(fields, QStringLiteral("PointWorld"), QStringLiteral("pose.position"));
        fixture.Settle();
    }
    CHECK(fixture.GetText("worldDataProblem").isEmpty() == true);
    CHECK(fixture.Window.Apply() == true);
    // The applied declaration changed only now.
    CHECK((fixture.Document.GetDraft().Entries[0].Mappings == before) == false);
}

TEST_CASE("Automatic suggestions change nothing until the author accepts them", "[editor][world-data]")
{
    WindowFixture fixture;
    WorldDataLayout layout = MakeEdgeLayout(SMALL_CAPACITY);
    layout.Fields[2].Name = QStringLiteral("Roughness");
    layout.Fields[2].Type = ValueType::Float32;
    fixture.Host.SetLayout(layout);
    fixture.Window.BeginNew(QStringLiteral("Main/edges"));
    fixture.Choose("worldDataComponent", QStringLiteral("Analytic Surface"));
    fixture.ShowTab(QStringLiteral("Mapping"));
    bool wasShown = false;
    AnswerDialog(QStringLiteral("worldDataAutoMap"), {}, wasShown);
    fixture.Click("worldDataAutoMapButton");
    REQUIRE(wasShown == true);
    CHECK(fixture.Window.GetCandidate().Entry.Mappings.isEmpty() == true);
    AnswerDialog(QStringLiteral("worldDataAutoMap"),
                 QStringLiteral("worldDataAcceptSuggestions"),
                 wasShown,
                 QStringLiteral("world-data-auto-map.png"));
    fixture.Click("worldDataAutoMapButton");
    REQUIRE(wasShown == true);
    bool isMapped = false;
    for (const WorldDataMapping& mapping : fixture.Window.GetCandidate().Entry.Mappings)
    {
        isMapped = isMapped == true || (mapping.Destination == QStringLiteral("Roughness") &&
                                        mapping.Source == QStringLiteral("analyticSurface.roughness"));
    }
    CHECK(isMapped == true);
}

TEST_CASE("Cancel drops unapplied World Data and a refused graph edit changes nothing", "[editor][world-data]")
{
    WindowFixture fixture;
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry()};
    QString error;
    REQUIRE(fixture.Document.Edit(project, "Add World Data", error) == true);
    REQUIRE(fixture.Window.Open(QStringLiteral("edges")) == true);
    fixture.ShowTab(QStringLiteral("Output Layout"));
    fixture.Get<QSpinBox>("worldDataCapacity").setValue(SMALL_CAPACITY);
    fixture.Settle();
    REQUIRE(fixture.Window.HasUnappliedEdits() == true);
    CHECK(fixture.Host.Inputs[0].Capacity != SMALL_CAPACITY);
    fixture.Host.Refusal = QStringLiteral("The graph's files changed on disk.");
    CHECK(fixture.Window.Apply() == false);
    CHECK(fixture.GetText("worldDataProblem") == fixture.Host.Refusal);
    CHECK(fixture.Window.HasUnappliedEdits() == true);

    // Escape asks first and keeps the window when the author does.
    bool wasShown = false;
    AnswerDialog(QStringLiteral("worldDataConfirmation"), {}, wasShown);
    QTest::keyClick(&fixture.Window, Qt::Key_Escape);
    REQUIRE(wasShown == true);
    CHECK(fixture.Window.isVisible() == true);
    CHECK(fixture.Window.HasUnappliedEdits() == true);
    fixture.Click("worldDataCancel");
    CHECK(fixture.Window.isVisible() == false);
    CHECK(fixture.Window.HasUnappliedEdits() == false);
    CHECK((fixture.Document.GetDraft() == project) == true);

    fixture.Host.Refusal.clear();
    fixture.Window.show();
    fixture.Get<QSpinBox>("worldDataCapacity").setValue(SMALL_CAPACITY);
    fixture.Settle();
    REQUIRE(fixture.Window.Apply() == true);
    CHECK(fixture.Host.Inputs[0].Capacity == SMALL_CAPACITY);
}

TEST_CASE("The window separates the draft, the packed preview and the admitted render", "[editor][world-data]")
{
    WindowFixture fixture;
    WorldDataProject project;
    project.Entries = {MakeSurfaceEntry()};
    QString error;
    REQUIRE(fixture.Document.Edit(project, "Add World Data", error) == true);
    REQUIRE(fixture.Document.Save() == true);
    REQUIRE(fixture.Window.Open(QStringLiteral("edges")) == true);
    fixture.Settle();
    CHECK(fixture.GetText("worldDataDraftState").contains(QStringLiteral("applied and saved")) == true);
    CHECK(fixture.GetText("worldDataRenderState").contains(QStringLiteral("none")) == true);
    WorldDataRenderState drawn;
    drawn.IsAdmitted = true;
    drawn.Version = 1;
    drawn.ActiveCount = 2;
    drawn.UploadBytes = 64;
    fixture.Host.SetRenderState(drawn);
    fixture.Settle();
    CHECK(fixture.GetText("worldDataRenderState").contains(QStringLiteral("version 1")) == true);
    CHECK(fixture.GetText("worldDataRenderState").contains(QStringLiteral("64")) == true);

    // Locate and highlight act on the World's own selection.
    fixture.ShowTab(QStringLiteral("Selection"));
    QTreeWidget& members = fixture.Get<QTreeWidget>("worldDataMembers");
    REQUIRE(members.topLevelItemCount() == 2);
    members.setCurrentItem(members.topLevelItem(1));
    fixture.Click("worldDataLocateMember");
    CHECK(fixture.Host.Selection == QStringList{fixture.World.Right});
    fixture.Click("worldDataHighlight");
    CHECK(fixture.Host.Selection == QStringList{fixture.World.Left, fixture.World.Right});

    // Removing the last member packs an empty version while the render still shows the old one.
    REQUIRE(fixture.World.Document.RemoveEntities({fixture.World.Left, fixture.World.Right}, error) == true);
    fixture.Host.NotifyWorld();
    REQUIRE(QTest::qWaitFor(
                [&fixture]() { return fixture.GetText("worldDataPreviewState").contains(QStringLiteral("0 of 8")); },
                WAIT_MILLISECONDS) == true);
    CHECK(fixture.GetText("worldDataRenderState").contains(QStringLiteral("2 active")) == true);

    // A file that cannot be read keeps the declaration, and the window offers to replace the file.
    QFile file(QDir(fixture.Document.GetProjectRoot()).filePath(GetWorldDataFileName()));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write("{") == 1);
    file.close();
    CHECK(fixture.Document.Reload() == false);
    fixture.Settle();
    CHECK(fixture.Get<QPushButton>("worldDataReplaceFile").isVisible() == true);
    CHECK(fixture.Document.GetDraft().Entries.size() == 1);
    bool wasShown = false;
    AnswerDialog(QStringLiteral("worldDataConfirmation"), QStringLiteral("worldDataConfirmationApply"), wasShown);
    fixture.Click("worldDataReplaceFile");
    REQUIRE(wasShown == true);
    CHECK(fixture.Document.IsFileInvalid() == false);
    CHECK(fixture.Get<QPushButton>("worldDataReplaceFile").isVisible() == false);
}
