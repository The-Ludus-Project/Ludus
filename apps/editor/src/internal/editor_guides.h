#pragma once

#include <QDesktopServices>

class QMenu;
class QPushButton;
class QUrl;
class QWidget;

namespace ludus::editor
{
using GuideOpener = bool (*)(const QUrl&);

void AddGuidesAction(QMenu& inoutMenu, QWidget& inoutWindow, GuideOpener openUrl = QDesktopServices::openUrl);
[[nodiscard]] QPushButton* CreateFirstProjectLink(QWidget* parent, GuideOpener openUrl = QDesktopServices::openUrl);
} // namespace ludus::editor
