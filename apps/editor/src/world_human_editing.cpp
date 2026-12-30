// World workspace side of the Generated Human panel: it commits the panel's choices to the document.

#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/world_human_panel.h"
#include "internal/world_human_picker.h"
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
    connect(&inoutPanel, &WorldHumanPanel::PicturesRequested, this, &WorldWorkspace::openHumanPicker);
    if (mHumanPickerOrNull != nullptr)
    {
        mHumanPickerOrNull->SetHuman(inoutPanel.GetHuman());
    }
    showHumanCookError(Render_->GetLoadError());
}

void WorldWorkspace::openHumanPicker()
{
    if (mHumanPanelOrNull == nullptr)
    {
        return;
    }
    if (mHumanPickerOrNull == nullptr)
    {
        WorldHumanPicker* picker = new WorldHumanPicker(*this, Root_, Selected_);
        mHumanPickerOrNull = picker;
        const QString name = Document_.Entity(Selected_).value(QStringLiteral("name")).toString();
        picker->setWindowTitle(tr("Hair of %1").arg(name));
        connect(picker, &WorldHumanPicker::HumanRequested, this, [this, key = Selected_](const QJsonObject& human) {
            commitHuman(key, human);
        });
        connect(picker, &WorldHumanPicker::UndoRequested, this, &WorldWorkspace::Undo);
        connect(picker, &WorldHumanPicker::RedoRequested, this, &WorldWorkspace::Redo);
        picker->SetHuman(mHumanPanelOrNull->GetHuman());
    }
    mHumanPickerOrNull->show();
    mHumanPickerOrNull->raise();
    mHumanPickerOrNull->activateWindow();
}

void WorldWorkspace::closeStaleHumanPicker()
{
    if (mHumanPickerOrNull == nullptr)
    {
        return;
    }
    const QJsonObject components =
        Document_.Entity(mHumanPickerOrNull->GetPerson()).value(QStringLiteral("components")).toObject();
    if (mSelectedEntities.size() != 1 || mHumanPickerOrNull->GetPerson() != Selected_ ||
        components.contains(GetGeneratedHumanComponentId()) == false)
    {
        mHumanPickerOrNull->close();
        mHumanPickerOrNull.clear();
    }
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

void WorldWorkspace::showHumanError(const QString& error)
{
    // Both may show the choice that was refused.
    mHumanPanelOrNull->ShowError(error);
    if (mHumanPickerOrNull != nullptr)
    {
        mHumanPickerOrNull->ShowError(error);
    }
}

void WorldWorkspace::commitHuman(const QString& id, const QJsonObject& human)
{
    if (mHumanPanelOrNull == nullptr || id != Selected_ || mSelectedEntities.size() != 1)
    {
        return;
    }
    if (Pending_ == true || SceneBusy() == true || IsPlayingInViewport() == true)
    {
        showHumanError(tr("Apply or reset pending Properties, stop Play and wait for scene preparation, then choose "
                          "again."));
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
        showHumanError(error);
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
