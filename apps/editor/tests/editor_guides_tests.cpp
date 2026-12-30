#include "internal/editor_guides.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTest>
#include <QUrl>
#include <QWidget>

using namespace ludus::editor;

namespace
{
void CheckBrowserFailure(const QWidget& parent, const QString& address)
{
    QMessageBox* noticeOrNull = parent.findChild<QMessageBox*>();
    REQUIRE(noticeOrNull != nullptr);
    CHECK(noticeOrNull->isVisible() == true);
    CHECK(noticeOrNull->text().contains(QStringLiteral("Could not open the browser")) == true);
    CHECK(noticeOrNull->informativeText() == address);
    CHECK(noticeOrNull->textInteractionFlags().testFlag(Qt::TextSelectableByMouse) == true);
    CHECK(noticeOrNull->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard) == true);
    QPushButton* copyOrNull = noticeOrNull->findChild<QPushButton*>(QStringLiteral("copyGuideAddress"));
    REQUIRE(copyOrNull != nullptr);
    copyOrNull->click();
    CHECK(QApplication::clipboard()->text() == address);
}
} // namespace

TEST_CASE("Guide commands open only on request and keep rejected addresses copyable", "[editor][guides]")
{
    QWidget window;
    QMenu help(&window);
    AddGuidesAction(help, window, [](const QUrl& address) {
        CHECK(address.toString() == QStringLiteral("https://the-ludus-project.github.io/Ludus/"));
        return false;
    });
    QLabel* link = CreateFirstProjectLink(&window, [](const QUrl& address) {
        CHECK(address.toString() ==
              QStringLiteral("https://the-ludus-project.github.io/Ludus/getting-started/first-project/"));
        return false;
    });
    window.show();
    QApplication::processEvents();
    REQUIRE(window.findChild<QMessageBox*>() == nullptr);

    SECTION("Help opens the wiki home")
    {
        REQUIRE(help.actions().size() == 1);
        help.actions().first()->trigger();
        CheckBrowserFailure(window, QStringLiteral("https://the-ludus-project.github.io/Ludus/"));
    }

    SECTION("Welcome opens the walkthrough")
    {
        CHECK(link->openExternalLinks() == false);
        CHECK(link->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard) == true);
        QTest::mouseClick(link, Qt::LeftButton);
        CheckBrowserFailure(*link,
                            QStringLiteral("https://the-ludus-project.github.io/Ludus/getting-started/first-project/"));
    }
}
