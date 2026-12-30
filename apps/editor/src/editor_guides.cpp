#include "internal/editor_guides.h"

#include <QAction>
#include <QClipboard>
#include <QGuiApplication>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QString>
#include <QUrl>

namespace ludus::editor
{
namespace
{
// Thanks to Meganne Ohata, “Introduction to 10 UX Heuristics”, Pencil & Paper, “Help and Documentation”:
// put the first walkthrough beside the task and keep general help reachable from anywhere.
// https://www.pencilandpaper.io/articles/introduction-to-10-ux-heuristics
constexpr char GUIDES_HOME[] = "https://the-ludus-project.github.io/Ludus/";
constexpr char FIRST_PROJECT[] = "getting-started/first-project/";

void OpenGuide(QWidget& inoutParent, const QUrl& address, GuideOpener openUrl)
{
    if (openUrl(address) == true)
    {
        return;
    }

    QMessageBox* notice =
        new QMessageBox(QMessageBox::Warning,
                        QStringLiteral("Ludus Guides"),
                        QStringLiteral("Could not open the browser. Copy the address and open it manually."),
                        QMessageBox::Ok,
                        &inoutParent);
    notice->setAttribute(Qt::WA_DeleteOnClose);
    notice->setTextFormat(Qt::PlainText);
    notice->setInformativeText(address.toString());
    notice->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    QPushButton* copy = notice->addButton(QStringLiteral("Copy Address"), QMessageBox::ActionRole);
    copy->setObjectName(QStringLiteral("copyGuideAddress"));
    QObject::connect(copy, &QPushButton::clicked, notice, [address]() {
        QGuiApplication::clipboard()->setText(address.toString());
    });
    notice->open();
}
} // namespace

void AddGuidesAction(QMenu& inoutMenu, QWidget& inoutWindow, GuideOpener openUrl)
{
    QAction* guides = inoutMenu.addAction(QStringLiteral("Ludus &Guides"));
    guides->setObjectName(QStringLiteral("help.ludusGuides"));
    guides->setStatusTip(QStringLiteral("Open the Ludus guides in your browser."));
    QObject::connect(guides, &QAction::triggered, &inoutWindow, [&inoutWindow, openUrl]() {
        OpenGuide(inoutWindow, QUrl(QString::fromLatin1(GUIDES_HOME)), openUrl);
    });
}

QLabel* CreateFirstProjectLink(QWidget* parent, GuideOpener openUrl)
{
    const QUrl address(QString::fromLatin1(GUIDES_HOME) + QString::fromLatin1(FIRST_PROJECT));
    QLabel* link =
        new QLabel(QStringLiteral("<a href=\"%1\">Create your first project</a>").arg(address.toString()), parent);
    link->setObjectName(QStringLiteral("welcomeFirstProjectGuide"));
    link->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    link->setToolTip(QStringLiteral("Open the first-project guide in your browser."));
    QObject::connect(link, &QLabel::linkActivated, link, [link, address, openUrl]() {
        OpenGuide(*link, address, openUrl);
    });
    return link;
}
} // namespace ludus::editor
