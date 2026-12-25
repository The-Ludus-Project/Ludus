#include "internal/ui_workflow.h"

#include <ludus/foundation/base/types.h>

#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace
{
using ludus::foundation::int32;
constexpr int32 LOCAL_FIRST = 2;
constexpr int32 FOCUSED = 1;
constexpr int32 PROBE_X = 24;
constexpr int32 PROBE_Y = 88;
constexpr int32 GREEN_CHANNEL = 110;

QByteArray ReadSource(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void Choose(QPushButton& inoutButton, const QColor& color, bool shouldAccept)
{
    bool hasOpened = false;
    QTimer::singleShot(0, &inoutButton, [&]() {
        QColorDialog* pickerOrNull = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
        if (pickerOrNull != nullptr)
        {
            hasOpened = true;
            if (color.isValid() == true)
            {
                pickerOrNull->setCurrentColor(color);
            }
            if (shouldAccept == true)
            {
                pickerOrNull->accept();
            }
            else
            {
                pickerOrNull->reject();
            }
        }
    });
    inoutButton.click();
    REQUIRE(hasOpened == true);
}
} // namespace

TEST_CASE("Settings preview isolates pending swatches and saves a single undoable repair", "[editor][ui]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString path = directory.filePath(QStringLiteral("test.ui.json"));
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_SETTINGS_FIXTURE), path) == true);
    QWidget owner;
    QDialog* dialogOrNull = ludus::editor::OpenUiSourceOrNull(owner, path);
    REQUIRE(dialogOrNull != nullptr);
    QPlainTextEdit* sourceOrNull = dialogOrNull->findChild<QPlainTextEdit*>(QStringLiteral("uiSource"));
    QComboBox* scopeOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("uiScope"));
    QComboBox* variantOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("uiVariant"));
    QPushButton* pickOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("uiPick"));
    QPushButton* repairOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("uiRepair"));
    QPushButton* saveOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("uiSave"));
    QLabel* messageOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("uiMessage"));
    QWidget* panelOrNull = dialogOrNull->findChild<QWidget*>(QStringLiteral("uiPreview"));
    REQUIRE(sourceOrNull != nullptr);
    REQUIRE(scopeOrNull != nullptr);
    REQUIRE(variantOrNull != nullptr);
    REQUIRE(pickOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(saveOrNull != nullptr);
    REQUIRE(messageOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    const QByteArray original = ReadSource(path);
    variantOrNull->setCurrentIndex(1);
    variantOrNull->setCurrentIndex(0);
    scopeOrNull->setCurrentIndex(LOCAL_FIRST);
    Choose(*pickOrNull, Qt::white, false);
    CHECK(sourceOrNull->toPlainText().toUtf8() == original);
    CHECK(ReadSource(path) == original);
    scopeOrNull->setCurrentIndex(FOCUSED);
    Choose(*pickOrNull, Qt::white, true);
    CHECK(messageOrNull->text().contains(QStringLiteral("#101 theme.focused")) == true);
    CHECK(messageOrNull->text().contains(QStringLiteral("#102")) == false);
    const QString failing = sourceOrNull->toPlainText();
    Choose(*repairOrNull, {}, false);
    CHECK(sourceOrNull->toPlainText() == failing);
    Choose(*repairOrNull, {}, true);
    CHECK(messageOrNull->text().contains(QStringLiteral("#101 theme.focused")) == false);
    sourceOrNull->undo();
    CHECK(sourceOrNull->toPlainText() == failing);
    sourceOrNull->undo();
    CHECK(sourceOrNull->toPlainText().toUtf8() == original);
    scopeOrNull->setCurrentIndex(0);
    const QColor green(0, GREEN_CHANNEL, 0);
    Choose(*pickOrNull, green, true);
    QImage image(panelOrNull->size(), QImage::Format_RGBA8888);
    panelOrNull->render(&image);
    CHECK(image.pixelColor(PROBE_X, PROBE_Y) != green);
    CHECK(image.pixelColor(panelOrNull->width() - PROBE_X, PROBE_Y) == green);
    saveOrNull->click();
    CHECK(ReadSource(path) == sourceOrNull->toPlainText().toUtf8());
    const QByteArray saved = ReadSource(path);
    sourceOrNull->setPlainText(QStringLiteral("{"));
    saveOrNull->click();
    CHECK(messageOrNull->text().contains(QStringLiteral("rejected")) == true);
    CHECK(ReadSource(path) == saved);
    sourceOrNull->setPlainText(QString::fromUtf8(saved));
    CHECK(messageOrNull->text().contains(QStringLiteral("rejected")) == false);
}
