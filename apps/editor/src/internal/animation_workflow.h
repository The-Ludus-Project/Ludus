#pragma once

class QWidget;
class QString;

namespace ludus::editor
{
/// The modal session holds one project identity until its accepted draft is saved or discarded.
void OpenAnimationWorkflow(QWidget& inoutParent, const QString& descriptor, const QString& toolingRoot);
} // namespace ludus::editor
