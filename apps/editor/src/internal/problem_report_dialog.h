#pragma once

#include <QUrl>

QT_BEGIN_NAMESPACE
class QDialog;
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Open an Editor problem report using the build's approved destinations.
void ShowProblemReport(QWidget& inoutParent);

/// Create a parent-owned dialog with an explicitly supplied intake. A local
/// test receiver may use loopback HTTP. Production only passes verified HTTPS.
[[nodiscard]] QDialog& MakeProblemReportDialog(QWidget& inoutParent, const QUrl& intake, int timeoutMilliseconds);
} // namespace ludus::editor
