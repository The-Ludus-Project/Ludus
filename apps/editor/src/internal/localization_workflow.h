#pragma once

class QString;
class QWidget;

namespace ludus::editor
{
void OpenLocalizationWorkflow(QWidget& inoutParent, const QString& projectRoot, const QString& pythonPath);
}
