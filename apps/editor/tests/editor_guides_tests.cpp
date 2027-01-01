#include "internal/editor_guides.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTest>
#include <QUrl>
#include <QVBoxLayout>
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
    QPushButton before(&window);
    QPushButton* link = CreateFirstProjectLink(&window, [](const QUrl& address) {
        CHECK(address.toString() ==
              QStringLiteral("https://the-ludus-project.github.io/Ludus/getting-started/first-project/"));
        return false;
    });
    QPushButton after(&window);
    QVBoxLayout layout(&window);
    layout.addWidget(&before);
    layout.addWidget(link);
    layout.addWidget(&after);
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
        QTest::mouseClick(link, Qt::LeftButton);
        CheckBrowserFailure(*link,
                            QStringLiteral("https://the-ludus-project.github.io/Ludus/getting-started/first-project/"));
    }

    SECTION("The walkthrough is a single Tab stop and opens with Space")
    {
        window.activateWindow();
        REQUIRE(QTest::qWaitForWindowActive(&window) == true);
        before.setFocus();
        QTest::keyClick(&before, Qt::Key_Tab);
        REQUIRE(window.focusWidget() == link);
        QTest::keyClick(link, Qt::Key_Tab);
        REQUIRE(window.focusWidget() == &after);
        QTest::keyClick(&after, Qt::Key_Backtab, Qt::ShiftModifier);
        REQUIRE(window.focusWidget() == link);
        QTest::keyClick(link, Qt::Key_Space);
        CheckBrowserFailure(*link,
                            QStringLiteral("https://the-ludus-project.github.io/Ludus/getting-started/first-project/"));
    }
}
