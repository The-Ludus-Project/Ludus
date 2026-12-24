// The Environment World tool: authoring and inspecting a climate with two regions through one World transaction,
// with Properties hidden, including refused edits in the panel, the region overlay, undo, save and reopen, and
// removal behind a confirmation.
#include "entropy_fixture.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/world_climate.h"
#include "internal/world_environment_panel.h"
#include "internal/world_workspace.h"
#include "world_climate_fixture.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QRectF>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;

template <typename WidgetType>
WidgetType& Find(const QWidget& parent, const QString& name)
{
    WidgetType* widgetOrNull = parent.findChild<WidgetType*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

/// Click the named button of the next modal message box once it is shown.
void ClickNextDialogButton(const QString& buttonName, QMessageBox::StandardButton fallback)
{
    QTimer::singleShot(0, [buttonName, fallback]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            ClickNextDialogButton(buttonName, fallback);
            return;
        }
        QAbstractButton* buttonOrNull = buttonName.isEmpty() == true
                                            ? boxOrNull->button(fallback)
                                            : boxOrNull->findChild<QAbstractButton*>(buttonName);
        if (buttonOrNull != nullptr)
        {
            buttonOrNull->click();
        }
        else
        {
            boxOrNull->reject();
        }
    });
}

QJsonArray GetRegions(const WorldWorkspace& workspace)
{
    return workspace.Document().Draft().value(WORLD_CLIMATE).toObject().value("regions"_L1).toArray();
}
} // namespace

TEST_CASE("The Environment tool authors both regions in one World transaction with Properties hidden",
          "[editor][world][climate][environment]")
{
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("valley.world.json"));
    WorldWorkspace workspace;
    workspace.SetEntropySource(tests::MakeFixedEntropySource());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();

    WorldEnvironmentPanel& panel = Find<WorldEnvironmentPanel>(workspace, u"worldEnvironmentPanel"_s);
    QTabWidget& tabs = Find<QTabWidget>(workspace, u"worldSidebarLists"_s);
    tabs.setCurrentWidget(&panel);
    const QLabel& status = Find<QLabel>(panel, u"worldEnvironmentStatus"_s);
    ViewportObjectInteraction& overlay = Find<RenderPanel>(workspace, QString{}).GetViewport().GetObjectInteraction();
    REQUIRE(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    REQUIRE(Find<QPushButton>(panel, u"worldEnvironmentAddClimate"_s).isVisible() == true);
    // The empty state says what no climate means for the frame: clear sky, and no reason by itself for a dark one.
    const QLabel& emptyText = Find<QLabel>(panel, u"worldEnvironmentEmptyText"_s);
    CHECK(emptyText.isVisible() == true);
    CHECK(emptyText.text().contains(u"no climate"_s) == true);
    CHECK(emptyText.text().contains(u"does not by itself darken"_s) == true);
    CHECK(emptyText.text().contains(u"Lights"_s) == true);
    const foundation::usize history = workspace.Document().GetHistory().GetCount();

    // A new climate and two regions stay a draft until Apply; the overlay follows the draft.
    Find<QPushButton>(panel, u"worldEnvironmentAddClimate"_s).click();
    Find<QPushButton>(panel, u"worldEnvironmentAddRegion"_s).click();
    Find<QPushButton>(panel, u"worldEnvironmentAddRegion"_s).click();
    CHECK(panel.HasPendingEdits() == true);
    CHECK(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    CHECK(panel.GetDraft().toObject().value("regions"_L1).toArray().size() == 2);
    // The domain, and each region's edge and feather depth.
    CHECK(overlay.GetClimateOutlineCount() == 5);
    // With nothing selected, the viewport draws those outlines as dashed ground-plane segments.
    constexpr qreal FRAME_WIDTH = 640;
    constexpr qreal FRAME_HEIGHT = 480;
    // The offscreen test viewport presents no frames, so activate its interaction as a shown viewport does.
    overlay.SetActive(true);
    ViewportObjectOverlay drawn;
    overlay.BuildOverlay(QRectF(0, 0, FRAME_WIDTH, FRAME_HEIGHT), drawn);
    CHECK(drawn.OutlineLinesPixel.IsEmpty() == false);

    // The second region is raised above the first and moved east; the inspector sees it win at its centre.
    QComboBox& regions = Find<QComboBox>(panel, u"worldEnvironmentRegionChooser"_s);
    REQUIRE(regions.count() == 2);
    regions.setCurrentIndex(1);
    Find<QLineEdit>(panel, u"worldEnvironmentRegionName"_s).setText(u"Ridge"_s);
    Q_EMIT Find<QLineEdit>(panel, u"worldEnvironmentRegionName"_s).editingFinished();
    Find<QSpinBox>(panel, u"worldEnvironmentRegionPriority"_s).setValue(5);
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentRegionBounds:maximumX"_s).setValue(400.0);
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentInspectX"_s).setValue(50.0);
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentInspectZ"_s).setValue(0.0);
    CHECK(panel.GetInspection().contains(u"Ridge"_s) == true);
    CHECK(panel.GetInspection().contains(u"°C"_s) == true);

    // A region outside the domain is refused in the panel with its repair, and nothing is committed.
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentRegionBounds:maximumX"_s).setValue(5000.0);
    CHECK(status.text().contains(u"Region “Ridge”"_s) == true);
    CHECK(status.text().contains(u"enlarge the domain"_s) == true);
    CHECK(panel.GetInspection().contains(u"Fix the climate"_s) == true);
    Find<QPushButton>(panel, u"worldEnvironmentApply"_s).click();
    CHECK(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    CHECK(workspace.Document().GetHistory().GetCount() == history);
    CHECK(status.text().contains(u"enlarge the domain"_s) == true);

    // After the repair, Apply commits both regions in one undoable World edit.
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentRegionBounds:maximumX"_s).setValue(400.0);
    CHECK(status.text().isEmpty() == true);
    Find<QPushButton>(panel, u"worldEnvironmentApply"_s).click();
    REQUIRE(GetRegions(workspace).size() == 2);
    CHECK(workspace.Document().GetHistory().GetCount() == history + 1);
    CHECK(panel.HasPendingEdits() == false);
    CHECK(status.text().contains(u"Climate applied"_s) == true);
    const QJsonValue applied = workspace.Document().Draft().value(WORLD_CLIMATE);
    CHECK(applied.toObject().value("revision"_L1).toInteger() == 1);

    // Undo and Redo move the whole climate; the panel follows the World.
    workspace.Undo();
    CHECK(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    CHECK(Find<QPushButton>(panel, u"worldEnvironmentAddClimate"_s).isVisible() == true);
    CHECK(overlay.GetClimateOutlineCount() == 0);
    workspace.Redo();
    CHECK(workspace.Document().Draft().value(WORLD_CLIMATE) == applied);
    CHECK(regions.count() == 2);

    // Another tab hides the overlay; returning shows it again.
    tabs.setCurrentIndex(0);
    CHECK(overlay.GetClimateOutlineCount() == 0);
    tabs.setCurrentWidget(&panel);
    CHECK(overlay.GetClimateOutlineCount() == 5);

    // Save and reopen keep the climate exactly.
    REQUIRE(workspace.Save() == true);
    {
        WorldWorkspace reopened;
        reopened.SetEntropySource(tests::MakeFixedEntropySource());
        reopened.SetProject(root, 1);
        REQUIRE(reopened.Open(path) == true);
        CHECK(reopened.Document().Draft().value(WORLD_CLIMATE) == applied);
        WorldEnvironmentPanel& reopenedPanel = Find<WorldEnvironmentPanel>(reopened, u"worldEnvironmentPanel"_s);
        CHECK(Find<QComboBox>(reopenedPanel, u"worldEnvironmentRegionChooser"_s).count() == 2);
        CHECK(reopenedPanel.HasPendingEdits() == false);
    }

    // Removal asks first: Cancel keeps the climate, the explicit button removes it in one undoable edit.
    ClickNextDialogButton(QString{}, QMessageBox::Cancel);
    Find<QPushButton>(panel, u"worldEnvironmentRemoveClimate"_s).click();
    CHECK(workspace.Document().Draft().value(WORLD_CLIMATE) == applied);
    ClickNextDialogButton(u"worldEnvironmentConfirmRemove"_s, QMessageBox::Cancel);
    Find<QPushButton>(panel, u"worldEnvironmentRemoveClimate"_s).click();
    CHECK(workspace.Document().Draft().contains(WORLD_CLIMATE) == false);
    CHECK(status.text().contains(u"Climate removed"_s) == true);
    workspace.Undo();
    CHECK(workspace.Document().Draft().value(WORLD_CLIMATE) == applied);
}

TEST_CASE("The saved Environment preview and standalone Play distinguish the rain override",
          "[world][climate][weather-play]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    // The workspace refuses paths through a link, and macOS reaches its temporary folder through one.
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString relative = u"valley.world.json"_s;
    const QString path = QDir(root).filePath(relative);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        path) == true);
    WorldDocument world;
    QString error;
    REQUIRE(LoadSavedProjectWorld(root, relative, world, error) == true);
    const foundation::usize history = world.GetHistory().GetCount();
    REQUIRE(world.SetClimate(tests::MakeGoldenWorldClimate(), error) == true);
    REQUIRE(world.GetHistory().GetCount() == history + 1);
    const QByteArray saved = world.Encode();
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(saved) == saved.size());
    file.close();

    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    WorldEnvironmentPanel& panel = Find<WorldEnvironmentPanel>(workspace, u"worldEnvironmentPanel"_s);
    Find<QTabWidget>(workspace, u"worldSidebarLists"_s).setCurrentWidget(&panel);
    Find<QSpinBox>(panel, u"worldEnvironmentPreviewTick"_s).setValue(40);
    QDoubleSpinBox& position = Find<QDoubleSpinBox>(panel, u"worldEnvironmentInspectX"_s);
    Find<QDoubleSpinBox>(panel, u"worldEnvironmentInspectZ"_s).setValue(0);
    position.setValue(400);
    CHECK(panel.GetInspection().contains(u"Ridge"_s) == true);
    position.setValue(-700);
    const QString inspection = panel.GetInspection();
    INFO(inspection.toStdString());
    REQUIRE(inspection.contains(
                u"Authored preview · climate 1, revision 1 · tick 40 · World X -700.00 m, Z 0.00 m"_s) == true);
    CHECK(inspection.contains(u"Valley"_s) == true);
    CHECK(inspection.contains(u"Default"_s) == true);
    CHECK(inspection.contains(u"precipitation 3.000 mm/h"_s) == true);

    const QString snapshot = QDir(root).filePath(u"valley.luplay"_s);
    const bool isPrepared = PrepareSavedPlayableWorld(root, relative, u"raster"_s, snapshot, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    QProcess player;
    const QString executable = qEnvironmentVariable("LUDUS_SDK_WEATHER_PLAYER", QStringLiteral(LUDUS_WEATHER_PLAYER));
    player.start(executable, {snapshot});
    REQUIRE(player.waitForFinished() == true);
    INFO(player.readAllStandardError().toStdString());
    REQUIRE(player.exitStatus() == QProcess::NormalExit);
    REQUIRE(player.exitCode() == 0);
    const QByteArray receipt = player.readAllStandardOutput();
    INFO(receipt.toStdString());
    const QJsonObject report = QJsonDocument::fromJson(receipt).object();
    CHECK(report.value("climate"_L1).toInt() == 1);
    CHECK(report.value("revision"_L1).toInt() == 1);
    CHECK(report.value("tick"_L1).toInt() == 40);
    CHECK(report.value("xWorld"_L1).toInt() == -700);
    CHECK(report.value("zWorld"_L1).toInt(1) == 0);
    const QJsonObject control = report.value("control"_L1).toObject();
    CHECK(control.value("override"_L1).isNull() == true);
    CHECK(control.value("projectedUmPerHour"_L1).toInt() == 3000);
    CHECK(control.value("observedUmPerHour"_L1).toInt() == 3000);
    const QJsonObject rain = report.value("rain"_L1).toObject();
    CHECK(rain.value("projectedUmPerHour"_L1).toInt() == 6000);
    CHECK(rain.value("observedUmPerHour"_L1).toInt() == 6000);
    const QJsonObject active = rain.value("override"_L1).toObject();
    CHECK(active.value("id"_L1).toInt() == 5);
    CHECK(active.value("applyTick"_L1).toInt() == 32);
    CHECK(active.value("ordinal"_L1).toInt() == 4);
    CHECK(active.value("preset"_L1).toInt() == 3);
    CHECK(active.value("holdTicks"_L1).toInt() == 10);
    // Re-evaluate the same probe after Play. The live command must never change the authored result.
    position.setValue(-600);
    position.setValue(-700);
    CHECK(panel.GetInspection() == inspection);
    CHECK(panel.HasPendingEdits() == false);
    CHECK(workspace.Document().Encode() == saved);
}

TEST_CASE("The Environment tool keeps unapplied edits when the World refreshes",
          "[editor][world][climate][environment]")
{
    WorldEnvironmentPanel panel;
    QJsonObject climate;
    {
        QTemporaryDir directory;
        WorldWorkspace workspace;
        workspace.SetEntropySource(tests::MakeFixedEntropySource());
        const QString root = QFileInfo(directory.path()).canonicalFilePath();
        workspace.SetProject(root, 1);
        REQUIRE(workspace.Create(QDir(root).filePath(u"seed.world.json"_s)) == true);
        WorldEnvironmentPanel& seeded = Find<WorldEnvironmentPanel>(workspace, u"worldEnvironmentPanel"_s);
        Find<QPushButton>(seeded, u"worldEnvironmentAddClimate"_s).click();
        climate = seeded.GetDraft().toObject();
    }
    panel.SetCommittedClimate(climate, true, true);
    CHECK(panel.HasPendingEdits() == false);
    Find<QPushButton>(panel, u"worldEnvironmentAddRegion"_s).click();
    REQUIRE(panel.HasPendingEdits() == true);
    // A refresh with the same committed climate, or a changed one, keeps the draft and says what Apply does.
    panel.SetCommittedClimate(climate, true, false);
    CHECK(panel.GetDraft().toObject().value("regions"_L1).toArray().size() == 1);
    panel.SetCommittedClimate(QJsonValue::Undefined, true, false);
    CHECK(panel.GetDraft().toObject().value("regions"_L1).toArray().size() == 1);
    CHECK(Find<QLabel>(panel, u"worldEnvironmentStatus"_s).text().contains(u"Apply replaces it"_s) == true);
    // Revert shows the World's climate again.
    Find<QPushButton>(panel, u"worldEnvironmentRevert"_s).click();
    CHECK(panel.GetDraft().isUndefined() == true);
    CHECK(panel.HasPendingEdits() == false);
}
} // namespace ludus::editor
