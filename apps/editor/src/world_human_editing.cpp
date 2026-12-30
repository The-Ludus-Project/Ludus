// World workspace side of the Generated Human panel: it commits the panel's choices to the document.

#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/world_human_panel.h"
#include "internal/world_workspace.h"

#include <QApplication>

namespace ludus::editor
{
void WorldWorkspace::bindHumanPanel(WorldHumanPanel& inoutPanel)
{
    mHumanPanelOrNull = &inoutPanel;
    connect(&inoutPanel, &WorldHumanPanel::HumanRequested, this, [this, key = Selected_](const QJsonObject& human) {
        commitHuman(key, human);
    });
    showHumanCookError(Render_->GetLoadError());
}

void WorldWorkspace::showHumanCookError(const QString& error)
{
    if (mHumanPanelOrNull == nullptr)
    {
        return;
    }
    // A World loads as one scene, so the failure may be about another object, which its message names.
    const QString prefix = Document_.Entity(Selected_).value(QStringLiteral("name")).toString() + QStringLiteral(": ");
    mHumanPanelOrNull->ShowCookError(error.startsWith(prefix) == true ? error.mid(prefix.size()) : QString());
}

void WorldWorkspace::commitHuman(const QString& id, const QJsonObject& human)
{
    if (mHumanPanelOrNull == nullptr || id != Selected_ || mSelectedEntities.size() != 1)
    {
        return;
    }
    if (Pending_ == true || SceneBusy() == true || IsPlayingInViewport() == true)
    {
        mHumanPanelOrNull->ShowError(tr("Apply or reset pending Properties, stop Play and wait for scene preparation, "
                                        "then choose again."));
        return;
    }
    const QString component = GetGeneratedHumanComponentId();
    const QJsonObject entity = Document_.Entity(id);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    if (components.value(component).toObject() == human)
    {
        return;
    }
    components.insert(component, human);
    QString error;
    if (Document_.Edit(id,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       nullptr,
                       "Edit Generated Human") == false)
    {
        mHumanPanelOrNull->ShowError(error);
        Changed(error);
        return;
    }
    // Rebuilding the inspector replaces the list that was used; keep the keyboard in it.
    const QWidget* focusedOrNull = QApplication::focusWidget();
    const QString focused = focusedOrNull != nullptr && mHumanPanelOrNull->isAncestorOf(focusedOrNull) == true
                                ? focusedOrNull->objectName()
                                : QString();
    RenderInspector();
    QWidget* restoredOrNull = focused.isEmpty() == true || mHumanPanelOrNull == nullptr
                                  ? nullptr
                                  : mHumanPanelOrNull->findChild<QWidget*>(focused);
    if (restoredOrNull != nullptr)
    {
        restoredOrNull->setFocus();
    }
    Snapshot();
    Changed(tr("Human updated. Undo restores the previous choices."));
}
} // namespace ludus::editor
