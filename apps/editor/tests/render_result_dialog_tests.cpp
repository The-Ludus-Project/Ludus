// Save as Baseline and Compare with Baseline (RV5, issue 3921) over the real project tools: an accepted value is kept
// only on request, replaced only after a confirmation, and compared without a render or a write.
#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/render_result_dialogs.h"
#include "render_dialog_fixture.h"
#include "render_logic_fixture.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTreeWidget>

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString NAME = QStringLiteral("Slit power");
const QString RECORD = QStringLiteral("render-baselines/slit-power.json");
constexpr int32 VERDICT_COLUMN = 7;
constexpr int32 SIGNED_COLUMN = 3;

/// A graph that sums a sensor into Power, in watts, with the Variables view over it.
struct ResultProject final
{
    LogicProject Logic;
    RenderScriptActions Scripts{Logic.Document, Logic.Controller};
    RenderLogicActions Actions{Scripts};
    RenderLogicPanel Panel{Actions};
    QSignalSpy Failures{&Actions, &RenderLogicActions::Failed};

    ResultProject()
    {
        QJsonArray matrix;
        constexpr int32 MATRIX_ELEMENTS = 16;
        constexpr int32 DIAGONAL_STRIDE = 5;
        for (int32 index = 0; index < MATRIX_ELEMENTS; ++index)
        {
            matrix.append(index % DIAGONAL_STRIDE == 0 ? 1 : 0);
        }
        Logic.Preview.Drawn.View = {{QStringLiteral("width"), 64},
                                    {QStringLiteral("height"), 48},
                                    {QStringLiteral("world_to_clip"), matrix}};
        RenderVariable power = Logic.MakeVariable(POWER);
        power.Unit = QStringLiteral("W");
        Logic.AddVariable(power);
        Logic.AddEvent(METER,
                       QStringLiteral("Sum"),
                       {{POWER, RenderVariableAccess::Write}},
                       QStringLiteral("EveryRender"),
                       QStringLiteral("color"));
        REQUIRE(QTest::qWaitFor([this]() { return Logic.GetLogic().HasPlan() && IsSettled(); },
                                CHECK_TIMEOUT_MILLISECONDS) == true);
        Panel.show();
        Measure({1, 2, 4}, QStringLiteral("7"));
        Panel.Show(POWER, false);
    }
    [[nodiscard]] bool IsSettled()
    {
        return Logic.Controller.IsChecking() == false && Logic.GetLogic().IsPreparingDraft() == false;
    }
    /// Complete one render whose sensor holds these values.
    void Measure(const QVector<float64>& values, const QString& sum)
    {
        Logic.Render(QStringLiteral("Camera moved"), true);
        Logic.Complete(Logic.Preview.Revision, values);
        REQUIRE(QTest::qWaitFor(
                    [this, &sum]() {
                        const RenderLogicValue value = Logic.GetLogic().GetVariable(POWER);
                        return value.Text == sum && value.State == RenderLogicState::Current;
                    },
                    CHECK_TIMEOUT_MILLISECONDS) == true);
    }
    [[nodiscard]] QString GetRecordPath() const
    {
        return Logic.Folder.filePath(RECORD);
    }
};

void WaitForTool(RenderResultSaveDialog& inoutDialog)
{
    const QPushButton& accept = Find<QPushButton>(inoutDialog, "renderBaselineAccept");
    REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
}

/// Name the baseline and give its value a small standard deviation.
void Fill(RenderResultSaveDialog& inoutDialog)
{
    WaitForTool(inoutDialog);
    Find<QLineEdit>(inoutDialog, "renderBaselineName").setText(NAME);
    QComboBox& uncertainty = Find<QComboBox>(inoutDialog, "renderBaselineUncertainty");
    uncertainty.setCurrentIndex(uncertainty.findData(QStringLiteral("Entered")));
    Q_EMIT uncertainty.activated(uncertainty.currentIndex());
    QLineEdit& entered = Find<QLineEdit>(inoutDialog, "renderBaselineEntered");
    entered.clear();
    QTest::keyClicks(&entered, QStringLiteral("0.001"));
}

void Save(ResultProject& inoutProject)
{
    OnNextModal<RenderResultSaveDialog>(inoutProject.Panel, [](RenderResultSaveDialog& inoutDialog) {
        Fill(inoutDialog);
        Find<QPushButton>(inoutDialog, "renderBaselineAccept").click();
        const bool isClosed =
            QTest::qWaitFor([&inoutDialog]() { return inoutDialog.isVisible() == false; }, CHECK_TIMEOUT_MILLISECONDS);
        INFO(Find<QLabel>(inoutDialog, "renderBaselineError").text().toStdString());
        CHECK(isClosed == true);
        inoutDialog.reject();
    });
    Find<QPushButton>(inoutProject.Panel, "renderLogicSave").click();
    REQUIRE(QFileInfo::exists(inoutProject.GetRecordPath()) == true);
}

/// Open the comparison, wait for its verdict and look at it.
template <typename Look>
void Compare(ResultProject& inoutProject, Look look)
{
    bool hasLooked = false;
    OnNextModal<RenderResultCompareDialog>(
        inoutProject.Panel,
        [&look, &hasLooked](RenderResultCompareDialog& inoutDialog) {
            // Allowing a method change waits for the list, so an early click cannot cancel it.
            QCheckBox& method = Find<QCheckBox>(inoutDialog, "renderBaselineMethod");
            CHECK(method.isEnabled() == Find<QComboBox>(inoutDialog, "renderBaselineChoice").isEnabled());
            if (method.isEnabled() == false)
            {
                method.click();
            }
            CHECK(QTest::qWaitFor([&inoutDialog]() { return inoutDialog.GetReport().isEmpty() == false; },
                                  CHECK_TIMEOUT_MILLISECONDS) == true);
            INFO(Find<QLabel>(inoutDialog, "renderBaselineMessage").text().toStdString());
            look(inoutDialog);
            hasLooked = true;
            inoutDialog.reject();
        });
    Find<QPushButton>(inoutProject.Panel, "renderLogicCompare").click();
    REQUIRE(hasLooked == true);
}

[[nodiscard]] QString GetVerdict(RenderResultCompareDialog& inoutDialog)
{
    return Find<QLabel>(inoutDialog, "renderBaselineVerdict").text();
}
} // namespace

TEST_CASE("A saved value passes a matching render and fails a deliberate energy bias", "[editor][render-logic]")
{
    ResultProject project;
    Save(project);
    CHECK(project.Failures.isEmpty() == true);
    CHECK(Find<QLabel>(project.Panel, "renderLogicFacts").text().contains(RECORD) == true);
    const QByteArray saved = ReadFixture(project.GetRecordPath());
    const qsizetype renders = project.Logic.Preview.Values.size();
    const uint64 version = project.Logic.GetLogic().GetVariable(POWER).Version;

    Compare(project, [](RenderResultCompareDialog& inoutDialog) {
        CHECK(GetVerdict(inoutDialog) == QStringLiteral("Passed"));
        QTreeWidget& values = Find<QTreeWidget>(inoutDialog, "renderBaselineReport");
        REQUIRE(values.topLevelItemCount() == 1);
        CHECK(values.topLevelItem(0)->text(0).contains(QStringLiteral("(W)")) == true);
        Find<QPushButton>(inoutDialog, "renderBaselineCopy").click();
        CHECK(QGuiApplication::clipboard()->text().contains(NAME) == true);
    });
    // A comparison renders nothing, publishes nothing and leaves the baseline alone.
    CHECK(project.Logic.Preview.Values.size() == renders);
    CHECK(project.Logic.GetLogic().GetVariable(POWER).Version == version);
    CHECK(ReadFixture(project.GetRecordPath()) == saved);

    // Five percent too much light with the same World, view and method.
    project.Measure({1, 2, 4.35}, QStringLiteral("7.35"));
    Compare(project, [](RenderResultCompareDialog& inoutDialog) {
        CHECK(GetVerdict(inoutDialog) == QStringLiteral("Failed"));
        const QTreeWidgetItem& row = *Find<QTreeWidget>(inoutDialog, "renderBaselineReport").topLevelItem(0);
        CHECK(row.text(VERDICT_COLUMN) == QStringLiteral("Failed"));
        CHECK(row.text(SIGNED_COLUMN).contains(QStringLiteral("(5 %)")) == true);
    });
}

TEST_CASE("A changed event needs the author's consent and a changed World is refused", "[editor][render-logic]")
{
    ResultProject project;
    Save(project);
    const QString source = QStringLiteral("scripts/render/%1.luau").arg(METER);
    const uint32 checks = project.Logic.Controller.GetCheckCount();
    project.Logic.Type(METER, project.Logic.Document.GetScripts().NewSources.value(source) + "-- reviewed\n");
    project.Logic.WaitForCheck(checks);
    project.Measure({1, 2, 4}, QStringLiteral("7"));
    Compare(project, [](RenderResultCompareDialog& inoutDialog) {
        CHECK(GetVerdict(inoutDialog) == QStringLiteral("Not comparable"));
        CHECK(Find<QTreeWidget>(inoutDialog, "renderBaselineDifferences").topLevelItemCount() >= 1);
        Find<QCheckBox>(inoutDialog, "renderBaselineMethod").click();
        CHECK(QTest::qWaitFor([&inoutDialog]() { return GetVerdict(inoutDialog) == QStringLiteral("Passed"); },
                              CHECK_TIMEOUT_MILLISECONDS) == true);
    });

    // The Sun is another physical problem, whatever the author allows.
    constexpr float64 BRIGHTER = 6;
    project.Logic.Controller.SetSources(MakeWorld(BRIGHTER), {});
    project.Measure({1, 2, 4}, QStringLiteral("7"));
    Compare(project, [](RenderResultCompareDialog& inoutDialog) {
        Find<QCheckBox>(inoutDialog, "renderBaselineMethod").click();
        CHECK(QTest::qWaitFor([&inoutDialog]() { return inoutDialog.GetReport().isEmpty() == false; },
                              CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(GetVerdict(inoutDialog) == QStringLiteral("Not comparable"));
        CHECK(Find<QLabel>(inoutDialog, "renderBaselineMessage").text().isEmpty() == false);
        // The numbers stay visible, but no value reads as passed.
        const QTreeWidget& values = Find<QTreeWidget>(inoutDialog, "renderBaselineReport");
        REQUIRE(values.topLevelItemCount() == 1);
        const QTreeWidgetItem& value = *values.topLevelItem(0);
        CHECK(value.text(1).isEmpty() == false);
        CHECK(value.text(value.columnCount() - 1) == QStringLiteral("Not comparable"));
    });
}

TEST_CASE("A baseline is replaced only after a confirmation and survives a failed write", "[editor][render-logic]")
{
    ResultProject project;
    Save(project);
    const QByteArray saved = ReadFixture(project.GetRecordPath());
    project.Measure({1, 2, 5}, QStringLiteral("8"));

    // Cancel is the default and keeps the form open with the file untouched.
    OnNextModal<RenderResultSaveDialog>(project.Panel, [&project, &saved](RenderResultSaveDialog& inoutDialog) {
        Fill(inoutDialog);
        bool hasAsked = false;
        OnNextModal<QMessageBox>(inoutDialog, [&hasAsked](QMessageBox& inoutBox) {
            hasAsked = true;
            CHECK(inoutBox.text().contains(NAME) == true);
            CHECK(inoutBox.text().contains(RECORD) == true);
            CHECK(inoutBox.defaultButton() == inoutBox.button(QMessageBox::Cancel));
            inoutBox.button(QMessageBox::Cancel)->click();
        });
        Find<QPushButton>(inoutDialog, "renderBaselineAccept").click();
        const QLabel& error = Find<QLabel>(inoutDialog, "renderBaselineError");
        CHECK(QTest::qWaitFor([&error]() { return error.isVisible(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(hasAsked == true);
        CHECK(ReadFixture(project.GetRecordPath()) == saved);

        OnNextModal<QMessageBox>(inoutDialog, [](QMessageBox& inoutBox) {
            Find<QPushButton>(inoutBox, "renderBaselineReplaceAccept").click();
        });
        Find<QPushButton>(inoutDialog, "renderBaselineAccept").click();
        CHECK(QTest::qWaitFor([&inoutDialog]() { return inoutDialog.isVisible() == false; },
                              CHECK_TIMEOUT_MILLISECONDS) == true);
        inoutDialog.reject();
    });
    Find<QPushButton>(project.Panel, "renderLogicSave").click();
    const QByteArray replaced = ReadFixture(project.GetRecordPath());
    CHECK(replaced != saved);

    // A folder that cannot be written keeps the form, its entries and the old file.
    const QString folder = QFileInfo(project.GetRecordPath()).absolutePath();
    REQUIRE(QFile::setPermissions(folder, QFileDevice::ReadOwner | QFileDevice::ExeOwner) == true);
    OnNextModal<RenderResultSaveDialog>(project.Panel, [](RenderResultSaveDialog& inoutDialog) {
        Fill(inoutDialog);
        Find<QLineEdit>(inoutDialog, "renderBaselineName").setText(QStringLiteral("Another power"));
        Find<QPushButton>(inoutDialog, "renderBaselineAccept").click();
        const QLabel& error = Find<QLabel>(inoutDialog, "renderBaselineError");
        CHECK(QTest::qWaitFor([&error]() { return error.isVisible(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(inoutDialog.isVisible() == true);
        CHECK(inoutDialog.GetPath().isEmpty() == true);
        CHECK(Find<QLineEdit>(inoutDialog, "renderBaselineName").text() == QStringLiteral("Another power"));
        inoutDialog.reject();
    });
    Find<QPushButton>(project.Panel, "renderLogicSave").click();
    REQUIRE(QFile::setPermissions(folder, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) ==
            true);
    CHECK(ReadFixture(project.GetRecordPath()) == replaced);
    CHECK(QDir(folder).entryList(QDir::Files | QDir::Hidden).size() == 1);
}

TEST_CASE("A damaged baseline and values that are not live explain what to do", "[editor][render-logic]")
{
    ResultProject project;
    Save(project);
    WriteFixture(project.GetRecordPath(), ReadFixture(project.GetRecordPath()).replace("Power", "Pover"));
    OnNextModal<RenderResultCompareDialog>(project.Panel, [](RenderResultCompareDialog& inoutDialog) {
        const QComboBox& choice = Find<QComboBox>(inoutDialog, "renderBaselineChoice");
        CHECK(QTest::qWaitFor([&choice]() { return choice.count() == 1; }, CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(GetVerdict(inoutDialog) == QStringLiteral("Cannot be read"));
        CHECK(Find<QLabel>(inoutDialog, "renderBaselineMessage").text().isEmpty() == false);
        CHECK(Find<QPushButton>(inoutDialog, "renderBaselineCopy").isEnabled() == false);
        inoutDialog.reject();
    });
    Find<QPushButton>(project.Panel, "renderLogicCompare").click();

    // The canvas menu works with every panel hidden, and a stale image is refused where the author acted.
    project.Logic.Preview.Drawn.Problem = QStringLiteral("Wait for the new image.");
    QMenu menu;
    project.Actions.AddMenu(menu, project.Panel, {});
    QAction* saveOrNull = menu.findChild<QAction*>(QStringLiteral("renderLogicSaveBaseline"));
    REQUIRE(saveOrNull != nullptr);
    REQUIRE(menu.findChild<QAction*>(QStringLiteral("renderLogicCompareBaseline")) != nullptr);
    saveOrNull->trigger();
    REQUIRE(project.Failures.size() == 1);
    CHECK(project.Failures.first().first().toString() == QStringLiteral("Wait for the new image."));

    // A replay is private, so it cannot become a baseline.
    REQUIRE(project.Logic.GetLogic().Replay(METER) == true);
    REQUIRE(QTest::qWaitFor([&project]() { return project.Logic.GetLogic().GetReplay().IsRunning == false; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(QTest::qWaitFor(
                [&project]() { return Find<QPushButton>(project.Panel, "renderLogicSave").isEnabled() == false; },
                CHECK_TIMEOUT_MILLISECONDS) == true);
    saveOrNull->trigger();
    CHECK(project.Failures.size() == 2);
}
#endif
} // namespace ludus::editor
