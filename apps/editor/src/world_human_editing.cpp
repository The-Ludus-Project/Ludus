// World workspace side of the Generated Human panel: it commits the panel's choices to the document.

#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/world_human_panel.h"
#include "internal/world_human_picker.h"
#include "internal/world_human_repair.h"
#include "internal/world_human_roster.h"
#include "internal/world_human_worker.h"
#include "internal/world_workspace.h"

#include <QApplication>

namespace ludus::editor
{
void WorldWorkspace::bindHumanPanel(WorldHumanPanel& inoutPanel)
{
    mHumanPanelOrNull = &inoutPanel;
    // Queued: the edit rebuilds the inspector, and a field that loses focus to another selection is already gone.
    connect(
        &inoutPanel,
        &WorldHumanPanel::HumanRequested,
        this,
        [this, key = Selected_](const QJsonObject& human) { commitHuman(key, human); },
        Qt::QueuedConnection);
    connect(&inoutPanel,
            &WorldHumanPanel::MemberRequested,
            this,
            [this, key = Selected_](const HumanRosterMember& member) { chooseHumanMember(key, member); });
    connect(&inoutPanel, &WorldHumanPanel::MemberCancelled, this, [this]() {
        cancelHumanMember(tr("Cancelled. The human is unchanged."));
    });
    if (mHumanRosterOrNull != nullptr && mHumanRosterOrNull->IsBusy() == true &&
        mHumanMemberRequestOrNull->Entity == Selected_)
    {
        inoutPanel.ShowMemberPending(mHumanMemberRequestOrNull->Member.Name);
    }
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
    if (error.startsWith(prefix) == true)
    {
        findHumanRepairs(error.mid(prefix.size()));
        return;
    }
    mHumanPanelOrNull->ShowCookError({}, false);
    if (mHumanRepairsOrNull != nullptr)
    {
        mHumanRepairsOrNull->Cancel();
    }
}

void WorldWorkspace::findHumanRepairs(const QString& problem)
{
    if (mHumanPanelOrNull->HasStoredProblem() == true)
    {
        mHumanPanelOrNull->ShowCookError(problem, false);
        return;
    }
    if (mHumanRepairsOrNull == nullptr)
    {
        mHumanRepairsOrNull = new HumanWorker(*this);
    }
    mHumanPanelOrNull->ShowCookError(problem, true);
    // The report goes to the panel that asked. A rebuilt panel asks again.
    mHumanRepairsOrNull->Request(
        [panel = mHumanPanelOrNull, root = Root_, recipe = ReadHumanRecipe(mHumanPanelOrNull->GetHuman()), problem](
            const HumanWorker::IsWanted& isWanted) -> HumanWorker::Report {
            const HumanProposal found = FindHumanRepairs(root, recipe, isWanted);
            return [panel, problem, found]() {
                if (panel != nullptr)
                {
                    panel->ShowCookError(problem, false);
                    panel->ShowCookRepairs(found);
                }
            };
        });
}

void WorldWorkspace::showHumanError(const QString& error)
{
    // Both may show the choice that was refused.
    if (mHumanPanelOrNull != nullptr)
    {
        mHumanPanelOrNull->ShowError(error);
    }
    if (mHumanPickerOrNull != nullptr)
    {
        mHumanPickerOrNull->ShowError(error);
    }
}

void WorldWorkspace::chooseHumanMember(const QString& id, const HumanRosterMember& member)
{
    if (mHumanRosterOrNull == nullptr)
    {
        mHumanRosterOrNull = new HumanWorker(*this);
    }
    mHumanPanelOrNull->ShowMemberPending(member.Name);
    const QJsonObject human = mHumanPanelOrNull->GetHuman();
    mHumanMemberRequestOrNull = QSharedPointer<HumanMemberRequest>::create(HumanMemberRequest{id, human, member});
    mHumanRosterOrNull->Request([this, root = Root_, folder = ReadHumanRecipe(human).Folder, roster = member.Roster](
                                    const HumanWorker::IsWanted&) -> HumanWorker::Report {
        const HumanRosterResult result = CookHumanRoster(root, folder, roster);
        return [this, result]() { finishHumanMember(result); };
    });
}

void WorldWorkspace::cancelHumanMember(const QString& reason)
{
    if (mHumanRosterOrNull == nullptr || mHumanRosterOrNull->IsBusy() == false)
    {
        return;
    }
    mHumanRosterOrNull->Cancel();
    if (mHumanPanelOrNull != nullptr)
    {
        mHumanPanelOrNull->ShowMemberPending({});
    }
    Changed(reason);
}

void WorldWorkspace::finishHumanMember(const HumanRosterResult& result)
{
    const HumanMemberRequest request = *mHumanMemberRequestOrNull;
    const QJsonObject stored = Document_.Entity(request.Entity)
                                   .value(QStringLiteral("components"))
                                   .toObject()
                                   .value(GetGeneratedHumanComponentId())
                                   .toObject();
    if (mHumanPanelOrNull != nullptr)
    {
        mHumanPanelOrNull->ShowMemberPending({});
    }
    if (mHumanPanelOrNull == nullptr || mSelectedEntities.size() != 1 || Selected_ != request.Entity ||
        MakeHumanComponent(ReadHumanRecipe(stored)) != request.Human)
    {
        Changed(tr("%1 was not applied, because the human changed or is no longer selected. Choose %1 again.")
                    .arg(request.Member.Name));
        return;
    }
    if (result.Problem.isEmpty() == false)
    {
        showHumanError(result.Problem);
        return;
    }
    for (const HumanRosterChoice& choice : result.People)
    {
        if (choice.Member.Person != request.Member.Person)
        {
            continue;
        }
        const HumanProposal proposal = ProposeHumanMember(ReadHumanRecipe(stored), choice);
        if (proposal.Problem.isEmpty() == true)
        {
            commitHuman(request.Entity, MakeHumanComponent(proposal.Recipe));
            return;
        }
        static_cast<void>(AskHumanConflict(*mHumanPanelOrNull, proposal, [this, request](const HumanRecipe& recipe) {
            commitHuman(request.Entity, MakeHumanComponent(recipe));
        }));
        return;
    }
    showHumanError(tr("%1 is no longer in %2. Choose another person.").arg(request.Member.Name, request.Member.Roster));
}

void WorldWorkspace::commitHuman(const QString& id, const QJsonObject& human)
{
    const QString component = GetGeneratedHumanComponentId();
    const QJsonObject entity = Document_.Entity(id);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    if (components.contains(component) == false || components.value(component).toObject() == human)
    {
        return;
    }
    if (Pending_ == true || SceneBusy() == true || IsPlayingInViewport() == true)
    {
        const QString error = tr("Apply or reset pending Properties, stop Play and wait for scene preparation, then "
                                 "choose again.");
        showHumanError(error);
        Changed(error);
        return;
    }
    if (mHumanRosterOrNull != nullptr && mHumanMemberRequestOrNull->Entity == id)
    {
        cancelHumanMember(tr("The human changed, so %1 was not applied.").arg(mHumanMemberRequestOrNull->Member.Name));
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
    const QString focused = focusedOrNull != nullptr && mHumanPanelOrNull != nullptr &&
                                    mHumanPanelOrNull->isAncestorOf(focusedOrNull) == true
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
