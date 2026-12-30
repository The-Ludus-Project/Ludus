#include "internal/assembly_preview.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

using namespace ludus::editor;

namespace
{
template <typename Widget>
Widget* Find(const QWidget& parent, const QString& name)
{
    Widget* widgetOrNull = parent.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}

void MaybeGrab(QWidget& inoutWidget, const QString& fileName)
{
    const char* outputDirOrNull = std::getenv("LUDUS_CAPTURE_P3_DIR");
    if (outputDirOrNull == nullptr || outputDirOrNull[0] == '\0')
    {
        return;
    }
    QApplication::processEvents();
    const QPixmap pixmap = inoutWidget.grab();
    REQUIRE(pixmap.isNull() == false);
    const QString path = QString::fromUtf8(outputDirOrNull) + QStringLiteral("/") + fileName;
    REQUIRE(pixmap.save(path) == true);
}
} // namespace

TEST_CASE(
    "Assembly preview inspects wardrobe inheritance, repairs broken bindings, checks aquatic variants and chassis",
    "[editor][world][world-demo][scatter]")
{
    QWidget owner;
    QDialog* preview = CreateAssemblyPreview(owner);
    preview->resize(1080, 660);
    preview->show();
    QApplication::processEvents();

    QTabWidget* tabs = Find<QTabWidget>(*preview, QStringLiteral("assemblyTabs"));
    QComboBox* outfit = Find<QComboBox>(*preview, QStringLiteral("assemblyOutfit"));
    QTableWidget* table = Find<QTableWidget>(*preview, QStringLiteral("assemblySlotTable"));
    QLabel* status = Find<QLabel>(*preview, QStringLiteral("assemblyWardrobeStatus"));
    QLabel* cost = Find<QLabel>(*preview, QStringLiteral("assemblyCostSummary"));
    QWidget* repairRow = Find<QWidget>(*preview, QStringLiteral("assemblyRepairRow"));
    QPushButton* breakBinding = Find<QPushButton>(*preview, QStringLiteral("assemblyBreakBinding"));
    QPushButton* repairApply = Find<QPushButton>(*preview, QStringLiteral("assemblyRepairApply"));
    QPushButton* reorder = Find<QPushButton>(*preview, QStringLiteral("assemblyReorder"));
    QPushButton* undoButton = Find<QPushButton>(*preview, QStringLiteral("assemblyUndo"));
    QPushButton* redoButton = Find<QPushButton>(*preview, QStringLiteral("assemblyRedo"));
    QPushButton* saveButton = Find<QPushButton>(*preview, QStringLiteral("assemblySave"));
    QPushButton* reopenButton = Find<QPushButton>(*preview, QStringLiteral("assemblyReopen"));
    QPushButton* missingFallback = Find<QPushButton>(*preview, QStringLiteral("assemblyMissingFallback"));
    QPushButton* missingError = Find<QPushButton>(*preview, QStringLiteral("assemblyMissingError"));

    REQUIRE(table->rowCount() == 2);
    CHECK(cost->text().contains(QStringLiteral("Worst-case outfit ID: 2")) == true);

    // Switch to Deep-Sea Guard (3 slots, shared harness part).
    outfit->setCurrentIndex(1);
    REQUIRE(table->rowCount() == 3);
    CHECK(table->item(1, 6)->text() == QStringLiteral("Shared"));
    CHECK(table->item(1, 5)->text() == QStringLiteral("Override"));
    CHECK(table->item(0, 5)->text() == QStringLiteral("Inherited (shared)"));

    // Reorder source parts: identical bindings and geometry cache hit.
    reorder->click();
    CHECK(status->text().contains(QStringLiteral("bindings identical=yes")) == true);
    CHECK(status->text().contains(QStringLiteral("geometry cache hit=yes")) == true);

    // Break binding: keep accepted view, identify slot, part, missing material and show compatible repair.
    breakBinding->click();
    REQUIRE(repairRow->isVisible() == true);
    CHECK(status->text().contains(QStringLiteral("slot 2")) == true);
    CHECK(status->text().contains(QStringLiteral("part 2001")) == true);
    CHECK(status->text().contains(QStringLiteral("material 999")) == true);
    REQUIRE(table->rowCount() == 3);
    MaybeGrab(*preview, QStringLiteral("assembly-wardrobe-repair.png"));

    // Repair, undo, redo, save and reopen.
    repairApply->click();
    REQUIRE(repairRow->isVisible() == false);
    CHECK(status->text().contains(QStringLiteral("geometry reused: yes")) == true);
    undoButton->click();
    CHECK(status->text().contains(QStringLiteral("Undid")) == true);
    redoButton->click();
    CHECK(status->text().contains(QStringLiteral("Redid")) == true);
    saveButton->click();
    CHECK(status->text().contains(QStringLiteral("Saved outfit")) == true);
    reopenButton->click();
    CHECK(status->text().contains(QStringLiteral("Reopened saved snapshot")) == true);

    missingFallback->click();
    CHECK(status->text().contains(QStringLiteral("fallback choice 1")) == true);
    missingError->click();
    CHECK(status->text().contains(QStringLiteral("rejected explicitly")) == true);

    // Aquatic tab: accepted Deep Keel, then rejected Oversized Depth preserving Deep Keel.
    tabs->setCurrentIndex(1);
    QComboBox* aquaticPreset = Find<QComboBox>(*preview, QStringLiteral("assemblyAquaticPreset"));
    QLabel* aquaticStatus = Find<QLabel>(*preview, QStringLiteral("assemblyAquaticStatus"));
    QSlider* swimSlider = Find<QSlider>(*preview, QStringLiteral("assemblySwimSlider"));
    aquaticPreset->setCurrentIndex(1);
    swimSlider->setValue(6);
    CHECK(aquaticStatus->text().contains(QStringLiteral("deep-keel")) == true);
    aquaticPreset->setCurrentIndex(2);
    CHECK(aquaticStatus->text().contains(QStringLiteral("Rejected candidate")) == true);
    CHECK(aquaticStatus->text().contains(QStringLiteral("deep-keel")) == true);
    MaybeGrab(*preview, QStringLiteral("assembly-aquatic-rig.png"));

    // Chassis tab: decorative edit keeps physics digest, low clearance is rejected.
    tabs->setCurrentIndex(2);
    QLabel* chassisStatus = Find<QLabel>(*preview, QStringLiteral("assemblyChassisStatus"));
    const QString baseDigestLine = chassisStatus->text().section(QLatin1Char('\n'), 0, 0);
    Find<QPushButton>(*preview, QStringLiteral("assemblyChassisDecorative"))->click();
    CHECK(chassisStatus->text().section(QLatin1Char('\n'), 0, 0) == baseDigestLine);
    Find<QPushButton>(*preview, QStringLiteral("assemblyChassisReject"))->click();
    CHECK(chassisStatus->text().contains(QStringLiteral("Rejected candidate")) == true);
    CHECK(chassisStatus->text().section(QLatin1Char('\n'), 0, 0) == baseDigestLine);
    MaybeGrab(*preview, QStringLiteral("assembly-chassis.png"));
}

TEST_CASE("World storm collar replays the same reach across level changes",
          "[editor][world][world-demo][scatter][collar]")
{
    QWidget owner;
    QDialog* preview = CreateAssemblyPreview(owner);
    preview->resize(1080, 660);
    preview->show();
    Find<QTabWidget>(*preview, QStringLiteral("assemblyTabs"))->setCurrentIndex(3);
    QLabel* status = Find<QLabel>(*preview, QStringLiteral("collarStatus"));
    QSlider* tick = Find<QSlider>(*preview, QStringLiteral("collarTick"));
    QCheckBox* bound = Find<QCheckBox>(*preview, QStringLiteral("collarBound"));
    const QString bent = status->text();
    REQUIRE(bent.contains(QStringLiteral("Tick 60 / 120")) == true);
    REQUIRE(bent.contains(QStringLiteral("Hem gap   3.00 mm")) == true);
    MaybeGrab(*preview, QStringLiteral("assembly-collar.png"));
    QCheckBox* pull = Find<QCheckBox>(*preview, QStringLiteral("collarPull"));
    pull->click();
    REQUIRE(status->text().contains(QStringLiteral("Over 4%")) == true);
    MaybeGrab(*preview, QStringLiteral("assembly-collar-load.png"));
    pull->click();
    bound->click();
    CHECK(status->text().contains(QStringLiteral("Hem gap   20.00 mm")) == true);
    bound->click();
    CHECK(status->text() == bent);
    tick->setValue(tick->maximum());
    CHECK(status->text().contains(QStringLiteral("Tick 120 / 120")) == true);
    Find<QPushButton>(*preview, QStringLiteral("collarReset"))->click();
    CHECK(tick->value() == 0);
    tick->setValue(60);
    CHECK(status->text() == bent);
}
