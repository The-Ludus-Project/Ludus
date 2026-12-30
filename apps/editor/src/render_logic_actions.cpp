#include "internal/render_logic_actions.h"

#include "internal/render_logic_dialogs.h"
#include "internal/render_result_dialogs.h"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QWidget>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString ACTION = QStringLiteral("action");
const QString SUBJECT = QStringLiteral("subject");

/// Ask with an explicit action button; Cancel is the default.
[[nodiscard]] bool
Confirm(QWidget& inoutSurface, const QString& name, const QString& title, const QString& text, const QString& action)
{
    QMessageBox box(QMessageBox::Question, title, text, {}, inoutSurface.window());
    box.setObjectName(name);
    QPushButton* accept = box.addButton(action, QMessageBox::DestructiveRole);
    accept->setObjectName(name + QStringLiteral("Accept"));
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    static_cast<void>(box.exec());
    return box.clickedButton() == accept;
}
} // namespace

RenderLogicActions::RenderLogicActions(RenderScriptActions& inoutScripts, QObject* parentOrNull)
    : QObject(parentOrNull), mScripts(inoutScripts)
{
    connect(&inoutScripts, &RenderScriptActions::EventEditRequested, this, [this](QWidget* surface, const QString& id) {
        EditEvent(*surface, id);
    });
}

bool RenderLogicActions::ReadDraft(QVector<RenderVariable>& outVariables,
                                   QVector<RenderEvent>& outEvents,
                                   QString& outError) const
{
    if (ParseRenderVariables(mScripts.GetDocument().GetScripts(), outVariables, outEvents, outError) == false)
    {
        return false;
    }
    const QString& root = GetController().GetContext().Root;
    for (qsizetype index = outEvents.size() - 1; index >= 0; --index)
    {
        if (outEvents.at(index).Attachment.Root != root)
        {
            outEvents.removeAt(index);
        }
    }
    return true;
}

bool RenderLogicActions::findVariable(const QString& id, RenderVariable& outVariable)
{
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    if (ReadDraft(variables, events, error) == true)
    {
        for (const RenderVariable& variable : variables)
        {
            if (variable.Id == id)
            {
                outVariable = variable;
                return true;
            }
        }
        error = QStringLiteral("The variable %1 is no longer in the project. Undo restores a removed one.").arg(id);
    }
    Q_EMIT Failed(error);
    return false;
}

bool RenderLogicActions::findEvent(const QString& id, RenderEvent& outEvent)
{
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    if (ReadDraft(variables, events, error) == true)
    {
        for (const RenderEvent& event : events)
        {
            if (event.Attachment.Id == id)
            {
                outEvent = event;
                return true;
            }
        }
        error = QStringLiteral("The event %1 is no longer in the project. Undo restores a removed one.").arg(id);
    }
    Q_EMIT Failed(error);
    return false;
}

bool RenderLogicActions::Commit(const RenderGraphSnapshot& candidate,
                                const char* name,
                                const QString& id,
                                QString& outError)
{
    return mScripts.Commit(candidate, name, id, outError);
}

template <typename Edit>
void RenderLogicActions::editFiles(const char* name, const QString& id, const Edit& edit)
{
    RenderGraphSnapshot candidate = mScripts.GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    QString error;
    if (edit(candidate, error) == false || Commit(candidate, name, id, error) == false)
    {
        Q_EMIT Failed(error);
    }
}

void RenderLogicActions::AddVariable(QWidget& inoutSurface, const RenderVariable& preset)
{
    if (GetController().GetContext().Root.isEmpty() == true)
    {
        Q_EMIT Failed(mScripts.DescribeAddProblem());
        return;
    }
    RenderLogicVariableDialog dialog(*this, preset, false, inoutSurface.window());
    if (dialog.exec() == QDialog::Accepted)
    {
        Q_EMIT SelectionRequested(dialog.GetVariable(), false);
    }
}

void RenderLogicActions::EditVariable(QWidget& inoutSurface, const QString& id, bool shouldRename)
{
    RenderVariable variable;
    if (findVariable(id, variable) == false)
    {
        return;
    }
    if (variable.Owner.isEmpty() == false)
    {
        Q_EMIT Failed(QStringLiteral("%1 declares %2. Edit its ludus-variable-v1 line there, then choose Build & Apply "
                                     "in View > Logic.")
                          .arg(variable.Owner, variable.Name));
        return;
    }
    RenderLogicVariableDialog dialog(*this, variable, true, inoutSurface.window());
    if (shouldRename == true)
    {
        dialog.FocusName();
    }
    static_cast<void>(dialog.exec());
}

void RenderLogicActions::RemoveVariable(QWidget& inoutSurface, const QString& id)
{
    if (Confirm(inoutSurface,
                QStringLiteral("renderVariableRemoval"),
                QStringLiteral("Remove Variable"),
                DescribeRenderVariableRemoval(mScripts.GetDocument().GetScripts(), id),
                QStringLiteral("Remove Variable")) == true)
    {
        editFiles("Remove Variable", id, [&id](RenderGraphSnapshot& inoutCandidate, QString& outError) {
            return RemoveRenderVariable(inoutCandidate.Scripts, id, outError);
        });
    }
}

void RenderLogicActions::AddEvent(QWidget& inoutSurface, const RenderEventPreset& preset)
{
    if (mScripts.DescribeAddProblem().isEmpty() == false)
    {
        // The same message box offers to bind the graph.
        mScripts.Add(inoutSurface);
        return;
    }
    GetController().RequestCandidates();
    RenderEventDialog dialog(*this, preset, inoutSurface.window());
    if (dialog.exec() == QDialog::Accepted)
    {
        Q_EMIT SelectionRequested(dialog.GetEvent(), true);
    }
}

void RenderLogicActions::EditEvent(QWidget& inoutSurface, const QString& id)
{
    RenderEvent event;
    if (findEvent(id, event) == false)
    {
        return;
    }
    if (event.Attachment.Ports.isEmpty() == false)
    {
        // Its graph endpoints carry the trigger, which the script form edits.
        mScripts.Edit(inoutSurface, id);
        return;
    }
    RenderTriggerDialog dialog(*this, event, inoutSurface.window());
    static_cast<void>(dialog.exec());
}

void RenderLogicActions::RemoveEvent(QWidget& inoutSurface, const QString& id)
{
    RenderEvent event;
    if (findEvent(id, event) == false)
    {
        return;
    }
    const QStringList written = event.GetVariables(RenderVariableAccess::Write);
    const QString text =
        QStringLiteral("This removes the event %1%2 The file %3 stays in the project. Undo restores the event.")
            .arg(id,
                 written.isEmpty() == true ? QStringLiteral(".")
                                           : QStringLiteral(". %1 keeps a default until something writes it again.")
                                                 .arg(written.join(QStringLiteral(", "))),
                 event.Attachment.Source);
    if (Confirm(inoutSurface,
                QStringLiteral("renderEventRemoval"),
                QStringLiteral("Remove Event"),
                text,
                QStringLiteral("Remove Event")) == true)
    {
        const QString root = mScripts.GetDocument().GetRootGraph();
        editFiles("Remove Event", id, [&id, &root](RenderGraphSnapshot& inoutCandidate, QString& outError) {
            return RemoveRenderEvent(inoutCandidate, root, id, outError);
        });
    }
}

QByteArray RenderLogicActions::getSource(const QString& path) const
{
    const ScriptCodeDocument* hostOrNull = mScripts.GetController().GetSources().FindOrNull(path);
    if (hostOrNull != nullptr)
    {
        return hostOrNull->GetDraft();
    }
    QFile file(QDir(GetController().GetContext().ProjectRoot).filePath(path));
    return file.open(QIODevice::ReadOnly) == true ? file.readAll()
                                                  : mScripts.GetDocument().GetScripts().NewSources.value(path);
}

void RenderLogicActions::Connect(QWidget& inoutSurface,
                                 const QString& variable,
                                 const QString& event,
                                 RenderVariableAccess access)
{
    RenderVariable target;
    RenderEvent user;
    if (findVariable(variable, target) == false || findEvent(event, user) == false)
    {
        return;
    }
    if (user.IsNative() == true)
    {
        Q_EMIT Failed(QStringLiteral("%1 is a C++ callback. Change its ludus-callback-v1 line in %2, then choose Build "
                                     "& Apply in View > Logic.")
                          .arg(event, user.Attachment.Source));
        return;
    }
    bool isConnected = false;
    for (const RenderEventBinding& binding : user.Bindings)
    {
        isConnected = isConnected == true || binding.Variable == variable;
    }
    const QString refusal = isConnected == true && access != RenderVariableAccess::Write
                                ? QString()
                                : DescribeRenderLogicConnection(getSource(user.Attachment.Source), user, access);
    if (refusal.isEmpty() == false)
    {
        Q_EMIT Failed(refusal);
        return;
    }
    const bool isTakingOver =
        access == RenderVariableAccess::Write && target.Writer.isEmpty() == false && target.Writer != event;
    if (isTakingOver == true &&
        Confirm(inoutSurface,
                QStringLiteral("renderVariableWriter"),
                QStringLiteral("Replace the Writer"),
                QStringLiteral("%1 writes %2 now, and a variable has one writer. %3 becomes the writer, and the script "
                               "of %1 needs an edit afterwards. Undo restores both.")
                    .arg(target.Writer, target.Name, event),
                QStringLiteral("Replace Writer")) == false)
    {
        return;
    }
    editFiles(access == RenderVariableAccess::None ? "Disconnect Variable" : "Connect Variable",
              event,
              [&variable, &event, access](RenderGraphSnapshot& inoutCandidate, QString& outError) {
                  return SetRenderVariableAccess(inoutCandidate.Scripts, variable, event, access, true, outError);
              });
}

void RenderLogicActions::ConnectForReading(QWidget& inoutSurface, const QString& variable, const QString& event)
{
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    RenderVariable target;
    RenderEvent user;
    if (findVariable(variable, target) == true && findEvent(event, user) == true &&
        ReadDraft(variables, events, error) == true)
    {
        Connect(inoutSurface, variable, event, GetRenderLogicAccess(target, user.GetTrigger(), events));
    }
}

QString RenderLogicActions::DescribeRepair(const QJsonObject& problem) const
{
    const QString action = problem.value(ACTION).toString();
    if (action == QStringLiteral("GoToCode"))
    {
        return QStringLiteral("Go to Problem");
    }
    if (action == QStringLiteral("ChooseSource"))
    {
        return QStringLiteral("Choose Another Source...");
    }
    if (action == QStringLiteral("Rebind"))
    {
        return QStringLiteral("Rebind...");
    }
    return DescribeRenderLogicRepair(mScripts.GetDocument().GetScripts(), problem);
}

void RenderLogicActions::Repair(QWidget& inoutSurface, const QJsonObject& problem)
{
    const QString action = problem.value(ACTION).toString();
    const QString subject = problem.value(SUBJECT).toString();
    if (action == QStringLiteral("GoToCode") || action == QStringLiteral("ChooseSource") ||
        action == QStringLiteral("Rebind"))
    {
        mScripts.Repair(inoutSurface, subject);
        return;
    }
    editFiles("Repair Variable", subject, [&problem](RenderGraphSnapshot& inoutCandidate, QString& outError) {
        return RepairRenderLogic(inoutCandidate.Scripts, problem, outError);
    });
}

QString RenderLogicActions::SaveBaseline(QWidget& inoutSurface, const QString& id)
{
    RenderResultOffer offer;
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    // Freeze first: a render that completes while the form is open belongs to the next baseline.
    const QSharedPointer<RenderResultCapture> capture(new RenderResultCapture);
    if (ReadDraft(variables, events, error) == false || GetController().CaptureResult(*capture, error) == false)
    {
        Q_EMIT Failed(error);
        return {};
    }
    offer.Selected = id;
    for (const RenderLogicValue& value : GetController().GetLogic().GetVariables())
    {
        for (const RenderVariable& variable : variables)
        {
            if (variable.Id == value.Id)
            {
                offer.Variables.append(variable);
                offer.Texts.append(value.Text);
            }
        }
    }
    for (const RenderEvent& event : events)
    {
        if (event.IsCompletion() == true)
        {
            offer.Sampled.append(event.GetVariables(RenderVariableAccess::Write));
        }
    }
    for (const RenderVariable& variable : offer.Variables)
    {
        if (variable.Writer.isEmpty() == true && variable.CarryFrom.isEmpty() == true)
        {
            offer.Inputs.append({ .Id = variable.Id, .Label = variable.GetTitle(), .IsSetting = false });
        }
    }
    const RenderGraphDocument& document = mScripts.GetDocument();
    QString manifest = document.GetRootGraph();
    manifest.chop(static_cast<qsizetype>(QStringLiteral(".lurender.json").size()));
    const QJsonArray settings = QJsonDocument::fromJson(document.GetDraft(manifest + QStringLiteral(".lushader.json")))
                                    .object()
                                    .value(QStringLiteral("settings"))
                                    .toArray();
    for (const QJsonValueConstRef value : settings)
    {
        const QJsonObject setting = value.toObject();
        offer.Inputs.append(
        {
            .Id = setting.value(QStringLiteral("id")).toString(),
            .Label = QStringLiteral("Graph setting · %1").arg(setting.value(QStringLiteral("label")).toString()),
            .IsSetting = true,
        });
    }
    RenderResultSaveDialog dialog(GetController().GetTooling(), capture, offer, inoutSurface.window());
    static_cast<void>(dialog.exec());
    return dialog.GetPath();
}

void RenderLogicActions::CompareBaseline(QWidget& inoutSurface, const QString& id)
{
    QString error;
    const QSharedPointer<RenderResultCapture> capture(new RenderResultCapture);
    if (GetController().CaptureResult(*capture, error) == false)
    {
        Q_EMIT Failed(error);
        return;
    }
    RenderResultCompareDialog dialog(GetController().GetTooling(), capture, id, inoutSurface.window());
    static_cast<void>(dialog.exec());
}

void RenderLogicActions::AddMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& producer)
{
    if (GetController().GetContext().Root.isEmpty() == true)
    {
        return;
    }
    QWidget* surfaceAddress = &inoutSurface;
    QMenu* menu = inoutMenu.addMenu(QStringLiteral("Variables"));
    menu->setObjectName(QStringLiteral("renderLogicMenu"));
    menu->setToolTipsVisible(true);
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    static_cast<void>(ReadDraft(variables, events, error));
    if (producer.isEmpty() == true)
    {
        QAction* add = menu->addAction(QStringLiteral("New Variable..."));
        add->setObjectName(QStringLiteral("renderLogicAddVariable"));
        connect(add, &QAction::triggered, this, [this, surfaceAddress]() { AddVariable(*surfaceAddress); });
        QAction* event = menu->addAction(QStringLiteral("New Event..."));
        event->setObjectName(QStringLiteral("renderLogicAddEvent"));
        connect(event, &QAction::triggered, this, [this, surfaceAddress]() { AddEvent(*surfaceAddress); });
        if (variables.isEmpty() == false)
        {
            menu->addSeparator();
            QAction* save = menu->addAction(QStringLiteral("Save as Baseline..."));
            save->setObjectName(QStringLiteral("renderLogicSaveBaseline"));
            connect(save, &QAction::triggered, this, [this, surfaceAddress]() {
                static_cast<void>(SaveBaseline(*surfaceAddress, {}));
            });
            QAction* compare = menu->addAction(QStringLiteral("Compare with Baseline..."));
            compare->setObjectName(QStringLiteral("renderLogicCompareBaseline"));
            connect(compare, &QAction::triggered, this, [this, surfaceAddress]() {
                CompareBaseline(*surfaceAddress, {});
            });
        }
    }
    else
    {
        bool hasCandidate = false;
        for (const RenderScriptCandidate& candidate : GetController().GetCandidates())
        {
            if (candidate.Producer != producer || candidate.UnsupportedReason.isEmpty() == false)
            {
                continue;
            }
            hasCandidate = true;
            QAction* add = menu->addAction(
                candidate.IsWrite == true ? QStringLiteral("Supply %1 from a Variable...").arg(candidate.Port)
                                          : QStringLiteral("Save a Result of %1 to a Variable...").arg(candidate.Port));
            add->setObjectName(QStringLiteral("renderLogicBind:") + candidate.Port);
            RenderEventPreset preset;
            preset.Operation = candidate.IsWrite == true ? QStringLiteral("Supply") : QStringLiteral("Sum");
            preset.Producer = producer;
            preset.Port = candidate.Port;
            connect(add, &QAction::triggered, this, [this, surfaceAddress, preset]() {
                AddEvent(*surfaceAddress, preset);
            });
        }
        if (hasCandidate == false)
        {
            QAction* none = menu->addAction(GetController().HasCandidates() == true
                                                ? QStringLiteral("Nothing Here Can Use a Variable")
                                                : QStringLiteral("Check This Node's Values..."));
            none->setObjectName(QStringLiteral("renderLogicNoCandidate"));
            none->setEnabled(GetController().HasCandidates() == false);
            none->setToolTip(QStringLiteral("A variable supplies a ToneMap exposure or an Accumulate sample limit, and "
                                            "receives values from a persistent Buffer or exported image."));
            RenderEventPreset preset;
            preset.Producer = producer;
            connect(none, &QAction::triggered, this, [this, surfaceAddress, preset]() {
                AddEvent(*surfaceAddress, preset);
            });
        }
    }
    QMenu* shown =
        events.isEmpty() == true && variables.isEmpty() == true ? nullptr : menu->addMenu(QStringLiteral("Show"));
    if (shown == nullptr)
    {
        return;
    }
    shown->setObjectName(QStringLiteral("renderLogicShow"));
    for (const RenderEvent& event : events)
    {
        bool isShown = producer.isEmpty();
        for (const QJsonValueConstRef port : event.Attachment.Ports)
        {
            isShown = isShown == true || port.toObject().value(QStringLiteral("producer")).toString() == producer;
        }
        if (isShown == true)
        {
            const QString id = event.Attachment.Id;
            connect(shown->addAction(QStringLiteral("Event %1").arg(id)), &QAction::triggered, this, [this, id]() {
                Q_EMIT SelectionRequested(id, true);
            });
        }
    }
    for (const RenderVariable& variable : variables)
    {
        const QString id = variable.Id;
        if (producer.isEmpty() == true)
        {
            connect(shown->addAction(QStringLiteral("Variable %1").arg(variable.GetTitle())),
                    &QAction::triggered,
                    this,
                    [this, id]() { Q_EMIT SelectionRequested(id, false); });
        }
    }
    shown->setEnabled(shown->isEmpty() == false);
}

void RenderLogicActions::AddConnectionMenu(QMenu& inoutMenu, QWidget& inoutSurface, const QString& id, bool isEvent)
{
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    if (ReadDraft(variables, events, error) == false)
    {
        return;
    }
    QWidget* surfaceAddress = &inoutSurface;
    const auto addChoices = [this, &inoutMenu, surfaceAddress](const QString& title,
                                                               const RenderVariable& variable,
                                                               const RenderEvent& event) {
        QMenu* menu = inoutMenu.addMenu(title);
        const QString variableId = variable.Id;
        const QString eventId = event.Attachment.Id;
        menu->setObjectName(QStringLiteral("renderLogicConnect:%1:%2").arg(eventId, variableId));
        menu->setEnabled(event.IsNative() == false && variable.Owner.isEmpty() == true);
        for (const RenderVariableAccess access : {RenderVariableAccess::Read,
                                                  RenderVariableAccess::Previous,
                                                  RenderVariableAccess::Write,
                                                  RenderVariableAccess::None})
        {
            bool isCurrent = access == RenderVariableAccess::None;
            for (const RenderEventBinding& binding : event.Bindings)
            {
                const bool isSame = binding.Variable == variableId;
                isCurrent = access == RenderVariableAccess::None
                                ? isCurrent == true && isSame == false
                                : isCurrent == true || (isSame == true && binding.Access == access);
            }
            QAction* choice = menu->addAction(DescribeRenderVariableAccess(access));
            choice->setCheckable(true);
            choice->setChecked(isCurrent);
            connect(choice, &QAction::triggered, this, [this, surfaceAddress, variableId, eventId, access]() {
                Connect(*surfaceAddress, variableId, eventId, access);
            });
        }
    };
    for (const RenderVariable& variable : variables)
    {
        for (const RenderEvent& event : events)
        {
            if (isEvent == true ? event.Attachment.Id == id : variable.Id == id)
            {
                addChoices(isEvent == true ? variable.GetTitle() : event.Attachment.Id, variable, event);
            }
        }
    }
    if (inoutMenu.isEmpty() == true)
    {
        inoutMenu
            .addAction(isEvent == true ? QStringLiteral("Add a variable first") : QStringLiteral("Add an event first"))
            ->setEnabled(false);
    }
}

RenderLogicActions::Numbering RenderLogicActions::getNumbering(const RenderEvent& event)
{
    Numbering order;
    order.Source = event.Attachment.Source;
    order.Inputs = event.GetVariables(RenderVariableAccess::Read) + event.GetVariables(RenderVariableAccess::Previous);
    for (const QJsonValueConstRef value : event.Attachment.Ports)
    {
        const QJsonObject port = value.toObject();
        if (port.value(QStringLiteral("access")).toString() == QStringLiteral("Write"))
        {
            // Unlike a variable, an endpoint has no name of its own here.
            order.Outputs.append(QStringLiteral("endpoint ") + port.value(QStringLiteral("id")).toString());
        }
    }
    order.Outputs += event.GetVariables(RenderVariableAccess::Write);
    return order;
}

void RenderLogicActions::FollowConnections()
{
    const QString project = GetController().GetContext().ProjectRoot;
    if (project != mProject)
    {
        mProject = project;
        mNumbering.clear();
        mBefore.clear();
        mAfter.clear();
    }
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    if (project.isEmpty() == true ||
        ParseRenderVariables(mScripts.GetDocument().GetScripts(), variables, events, error) == false)
    {
        return;
    }
    QMap<QString, Numbering> current;
    QMap<QString, int32> users;
    for (const RenderEvent& event : events)
    {
        if (event.IsNative() == false)
        {
            current.insert(event.Attachment.Id, getNumbering(event));
            ++users[event.Attachment.Source];
        }
    }
    RenderScriptSources& sources = GetController().GetSources();
    // An edited source announces a document change, which comes back here.
    const QMap<QString, Numbering> numbering = mNumbering;
    mNumbering = current;
    for (QMap<QString, Numbering>::const_iterator event = current.constBegin(); event != current.constEnd(); ++event)
    {
        const Numbering previous = numbering.value(event.key(), event.value());
        const Numbering& next = event.value();
        if (previous == next || previous.Source != next.Source || users.value(next.Source) != 1)
        {
            // Events that share one callback must agree on its numbering themselves.
            continue;
        }
        const QByteArray text = getSource(next.Source);
        const Text before = mBefore.value(event.key());
        const Text after = mAfter.value(event.key());
        QByteArray followed;
        if (before.Order == next && after.Order == previous && after.Bytes == text)
        {
            followed = before.Bytes;
        }
        else if (after.Order == next && before.Order == previous && before.Bytes == text)
        {
            followed = after.Bytes;
        }
        else
        {
            followed = RenumberRenderLogicSource(text, previous.Inputs, next.Inputs, previous.Outputs, next.Outputs);
            mBefore.insert(event.key(), { .Order = previous, .Bytes = text });
            mAfter.insert(event.key(), { .Order = next, .Bytes = followed });
        }
        if (followed == text || text.isEmpty() == true)
        {
            continue;
        }
        const bool isOnDisk = QFileInfo::exists(QDir(project).filePath(next.Source));
        ScriptCodeDocument* hostOrNull = sources.OpenOrNull(
            next.Source,
            isOnDisk == true ? QByteArray() : mScripts.GetDocument().GetScripts().NewSources.value(next.Source),
            error);
        if (hostOrNull == nullptr)
        {
            Q_EMIT Failed(error);
            continue;
        }
        hostOrNull->SetDraft(followed);
        sources.NotifyEdited(next.Source);
    }
}
} // namespace ludus::editor
