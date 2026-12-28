// Render scripts in the Rendering workspace (RS5): context, canvas menu and badges, Details section and Scripts view.
#include "internal/renderer_workspace.h"

#include "internal/code_editor.h"
#include "internal/graph_bindings_document.h"
#include "internal/render_graph_history.h"
#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/render_script_actions.h"
#include "internal/render_script_controller.h"
#include "internal/render_script_panel.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QTabWidget>

namespace ludus::editor
{
using namespace foundation;

void RendererWorkspace::setupScripts()
{
    mScriptsOrNull = new RenderScriptController(mTooling, mDocument, *mScriptPreview, this);
    mScriptActionsOrNull = new RenderScriptActions(mDocument, *mScriptsOrNull, this);
    mScriptPanelOrNull = new RenderScriptPanel(*mScriptActionsOrNull, this);
    connect(mScriptsOrNull, &RenderScriptController::Changed, this, &RendererWorkspace::refreshScriptNotes);
    connect(&mScriptsOrNull->GetSources(), &RenderScriptSources::Changed, this, [this]() {
        // Drafts of callbacks are unsaved project content, so Save and the title follow them.
        Q_EMIT DocumentChanged();
    });
    connect(mScriptActionsOrNull, &RenderScriptActions::Edited, this, [this]() {
        documentEdited(RenderGraphDocumentStatus::Ok);
    });
    connect(mScriptActionsOrNull, &RenderScriptActions::Failed, this, &RendererWorkspace::showScriptProblem);
    connect(mScriptActionsOrNull,
            &RenderScriptActions::CodeRequested,
            this,
            [this](const QString& id, const QString&, int32 line, int32 column) { openScriptCode(id, line, column); });
    connect(mScriptActionsOrNull, &RenderScriptActions::BindingRequested, this, [this]() {
        Q_EMIT BindToTargetsRequested(GetProjectRootGraphPath(), GetConfiguration());
    });
    connect(mConfiguration, &QComboBox::currentTextChanged, this, &RendererWorkspace::refreshScriptContext);
    connect(this, &RendererWorkspace::DocumentChanged, this, &RendererWorkspace::refreshScriptContext);
}

void RendererWorkspace::showScriptProblem(const QString& message)
{
    // The failure shows on whichever surface the author used: canvas, Details, Scripts or Variables.
    mStatus->setText(message);
    mCanvas->ShowNavigationProblem(message);
    mScriptPanelOrNull->ShowProblem(message);
    mLogicPanelOrNull->ShowProblem(message);
    Q_EMIT NodeOperationFailed(message);
}

void RendererWorkspace::EnterScriptTarget(const GraphBindingScope& target)
{
    const bool isSameTarget = target == mScriptTarget;
    mScriptTarget = target;
    if (isSameTarget == true)
    {
        // Reopening one World is a new activation: results of the previous one no longer apply.
        mScriptsOrNull->RestartTarget();
        return;
    }
    refreshScriptContext();
}

void RendererWorkspace::refreshScriptContext()
{
    RenderScriptContext context;
    context.ProjectRoot = mProjectRoot;
    context.Root = GetProjectRootGraphPath();
    context.Configuration = GetConfiguration();
    context.Target = mScriptTarget;
    if (context.Root.isEmpty() == false)
    {
        const bool hasBindings = mGraphBindingsOrNull != nullptr && mGraphBindingsOrNull->GetSaved().IsPresent == true;
        context.Graph = hasBindings == true ? mGraphBindingsOrNull->GetSaved().FindKey(context.Root) : context.Root;
        context.IsDrawing = isDrawingShownGraph();
    }
    mScriptsOrNull->SetContext(context);
    refreshLogicSources();
    refreshWorldDataContext();
    if (mHasUncheckedScripts == true || mScriptRevision != mDocument.GetRevision())
    {
        mHasUncheckedScripts = false;
        mScriptRevision = mDocument.GetRevision();
        mScriptsOrNull->Refresh();
        if (mLogicActionsOrNull != nullptr)
        {
            mLogicActionsOrNull->FollowConnections();
        }
    }
    refreshScriptNotes();
}

QString RendererWorkspace::getScriptProducer(const QString& node) const
{
    const QVector<RenderGraphHistoryLocation> path = mCanvas->GetHistory().GetPath();
    QJsonObject root;
    if (node.isEmpty() == true || path.isEmpty() == true || path.first().File != mDocument.GetRootGraph() ||
        path.first().Configuration != GetConfiguration() || mDocument.GetGraph(mDocument.GetRootGraph(), root) == false)
    {
        return {};
    }
    QStringList names{root.value(QStringLiteral("id")).toString()};
    for (const RenderGraphHistoryLocation& location : path.sliced(1))
    {
        names.append(location.Instance);
    }
    names.append(node);
    return names.join(QLatin1Char('/'));
}

void RendererWorkspace::refreshScriptNotes()
{
    QMap<QString, RenderGraphScriptNote> notes;
    // Empty while no graph is open or this canvas is not reached from the root's active configuration.
    const QString marker = getScriptProducer(QStringLiteral("."));
    const QString prefix = marker.isEmpty() == true ? QString() : marker.chopped(1);
    for (const RenderScriptRow& row : mScriptsOrNull->GetRows())
    {
        if (row.IsInConfiguration == false || prefix.isEmpty() == true)
        {
            continue;
        }
        for (const QJsonValueConstRef port : row.Attachment.Ports)
        {
            const QString producer = port.toObject().value(QStringLiteral("producer")).toString();
            if (producer.startsWith(prefix) == false)
            {
                continue;
            }
            // A script inside a Subgraph marks its caller on this canvas.
            const QString node = producer.mid(prefix.size()).section(QLatin1Char('/'), 0, 0);
            const bool isProblem =
                row.Report.State == RenderScriptState::Problem || row.Report.State == RenderScriptState::Suspended;
            const QString explanation =
                QStringLiteral("%1: %2").arg(row.Attachment.Id, DescribeRenderScriptState(row.Report.State)) +
                (row.Report.Message.isEmpty() == true ? QString() : QStringLiteral(". ") + row.Report.Message);
            RenderGraphScriptNote& note = notes[node];
            const bool isFirst = note.Label.isEmpty();
            note.Label = isFirst == true ? QStringLiteral("Script %1").arg(row.Attachment.Id)
                                         : QStringLiteral("Several scripts");
            note.Explanation = isFirst == true ? explanation : note.Explanation + QLatin1Char('\n') + explanation;
            note.IsProblem = note.IsProblem == true || isProblem == true;
        }
    }
    addWorldDataNotes(prefix, notes);
    mCanvas->SetScriptNotes(notes);
}

void RendererWorkspace::addScriptActions(QMenu& inoutMenu, const QString& node)
{
    const QString producer = getScriptProducer(node);
    if (node.isEmpty() == false && producer.isEmpty() == true)
    {
        QAction* add = inoutMenu.addAction(QStringLiteral("Add Render Script..."));
        add->setObjectName(QStringLiteral("renderScriptAddAction"));
        add->setEnabled(false);
        add->setToolTip(QStringLiteral("Scripts name a node by its path from the root graph. Open this node from the "
                                       "root's active configuration %1.")
                            .arg(GetConfiguration()));
        return;
    }
    mScriptActionsOrNull->AddMenu(inoutMenu, *this, producer);
    mLogicActionsOrNull->AddMenu(inoutMenu, *this, producer);
}

void RendererWorkspace::populateScriptFields(const QString& node, QFormLayout& outFields, QWidget& inoutParent)
{
    const QString producer = getScriptProducer(node);
    if (producer.isEmpty() == true)
    {
        return;
    }
    for (const RenderScriptRow& row : mScriptsOrNull->GetRows())
    {
        bool isAttached = false;
        for (const QJsonValueConstRef port : row.Attachment.Ports)
        {
            isAttached = isAttached == true || port.toObject().value(QStringLiteral("producer")).toString() == producer;
        }
        if (isAttached == false || row.Attachment.Root != mScriptsOrNull->GetContext().Root)
        {
            continue;
        }
        RenderScriptCard* card = new RenderScriptCard(*mScriptActionsOrNull, row.Attachment.Id, &inoutParent);
        connect(card, &RenderScriptCard::CodeOpened, this, [card]() {
            // The modal Details would cover the code it opened.
            if (QDialog* dialogOrNull = qobject_cast<QDialog*>(card->window()); dialogOrNull != nullptr)
            {
                dialogOrNull->accept();
            }
        });
        outFields.addRow(QStringLiteral("Script"), card);
    }
    const QString kind = selectedNode().value(QStringLiteral("kind")).toString();
    bool canBind = kind == QStringLiteral("ToneMap") || kind == QStringLiteral("Accumulate");
    for (const RenderScriptCandidate& candidate : mScriptsOrNull->GetCandidates())
    {
        canBind = canBind == true || candidate.Producer == producer;
    }
    if (canBind == true && mScriptsOrNull->GetContext().Root.isEmpty() == false)
    {
        QPushButton* add = new QPushButton(QStringLiteral("Add Render Script..."), &inoutParent);
        add->setObjectName(QStringLiteral("renderScriptAddForNode"));
        add->setToolTip(QStringLiteral("Drive a value of this node, or read its results, with project code."));
        connect(add, &QPushButton::clicked, this, [this, add, producer]() {
            mScriptActionsOrNull->Add(*add, producer);
        });
        outFields.addRow(add);
        QPushButton* variables = new QPushButton(QStringLiteral("Variables"), &inoutParent);
        variables->setObjectName(QStringLiteral("renderLogicForNode"));
        variables->setToolTip(QStringLiteral("Supply a value of this node from a variable, or save its results."));
        QMenu* menu = new QMenu(variables);
        variables->setMenu(menu);
        connect(menu, &QMenu::aboutToShow, this, [this, menu, variables, producer]() {
            menu->clear();
            mLogicActionsOrNull->AddMenu(*menu, *variables, producer);
        });
        outFields.addRow(variables);
    }
}

void RendererWorkspace::ShowScriptsView(const QString& script, int32 line, int32 column)
{
    mViews->setCurrentWidget(mScriptPanelOrNull);
    if (script.isEmpty() == false)
    {
        mScriptPanelOrNull->ShowScript(script, line, column);
    }
}

void RendererWorkspace::openScriptCode(const QString& id, int32 line, int32 column)
{
    ShowScriptsView(id, line, column);
    mScriptPanelOrNull->GetEditor().setFocus();
}
} // namespace ludus::editor
