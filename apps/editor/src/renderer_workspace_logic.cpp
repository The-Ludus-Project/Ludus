// Render variables and events in the Rendering workspace (RV3): the Variables view, World and Graph-setting sources,
// and variables dropped on the canvas.
#include "internal/renderer_workspace.h"

#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/render_logic_sources.h"
#include "internal/render_script_controller.h"

#include <ludus/foundation/base/core.h>

#include <QDragEnterEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QPushButton>
#include <QTabWidget>

namespace ludus::editor
{
using namespace foundation;

/// Accepts a variable on a canvas node. Dragging over the Canvas button shows the canvas first.
class RendererWorkspace::VariableDrop final : public QObject
{
public:
    explicit VariableDrop(RendererWorkspace& inoutWorkspace) : QObject(&inoutWorkspace), mWorkspace(inoutWorkspace)
    {
        mWorkspace.mCanvas->viewport()->setAcceptDrops(true);
        mWorkspace.mCanvas->viewport()->installEventFilter(this);
    }

    void AddCanvasButton(QWidget& inoutButton)
    {
        inoutButton.setAcceptDrops(true);
        inoutButton.installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::DragEnter && event->type() != QEvent::DragMove && event->type() != QEvent::Drop)
        {
            return QObject::eventFilter(watched, event);
        }
        QDropEvent* drop = static_cast<QDropEvent*>(event);
        const QString variable = ReadRenderVariableDrag(*drop->mimeData());
        if (variable.isEmpty() == true)
        {
            return QObject::eventFilter(watched, event);
        }
        if (watched != mWorkspace.mCanvas->viewport())
        {
            mWorkspace.mViews->setCurrentWidget(mWorkspace.mCanvas);
            drop->ignore();
            return true;
        }
        const QString node = mWorkspace.mCanvas->FindNodeAt(drop->position().toPoint());
        const bool canDrop = node.isEmpty() == false || event->type() == QEvent::DragEnter;
        canDrop == true ? drop->acceptProposedAction() : drop->ignore();
        if (event->type() == QEvent::Drop && canDrop == true)
        {
            // A form must not open inside the platform's drag loop.
            QMetaObject::invokeMethod(
                &mWorkspace,
                [this, variable, node]() { mWorkspace.UseVariableOnNode(variable, node); },
                Qt::QueuedConnection);
        }
        return true;
    }

private:
    RendererWorkspace& mWorkspace;
};

void RendererWorkspace::setupLogic()
{
    mLogicActionsOrNull = new RenderLogicActions(*mScriptActionsOrNull, this);
    mLogicPanelOrNull = new RenderLogicPanel(*mLogicActionsOrNull, this);
    mViews->addTab(mLogicPanelOrNull, QStringLiteral("Variables"));
    connect(mLogicActionsOrNull, &RenderLogicActions::Failed, this, &RendererWorkspace::showScriptProblem);
    connect(mLogicActionsOrNull, &RenderLogicActions::SelectionRequested, this, &RendererWorkspace::ShowVariablesView);
    VariableDrop* drop = new VariableDrop(*this);
    // The mode buttons are made after the views they show.
    QMetaObject::invokeMethod(
        this,
        [this, drop]() {
            if (QPushButton* canvasOrNull = findChild<QPushButton*>(QStringLiteral("renderGraphModeCanvas"));
                canvasOrNull != nullptr)
            {
                drop->AddCanvasButton(*canvasOrNull);
            }
        },
        Qt::QueuedConnection);
}

void RendererWorkspace::SetScriptWorld(const QJsonObject& world)
{
    mScriptWorld = world;
    refreshLogicSources();
}

void RendererWorkspace::refreshLogicSources()
{
    QMap<QString, QByteArray> settings;
    const QJsonArray rows = QJsonDocument::fromJson(mDocument.GetDraft(manifestFile()))
                                .object()
                                .value(QStringLiteral("settings"))
                                .toArray();
    for (const QJsonValueConstRef value : rows)
    {
        const QJsonObject setting = value.toObject();
        settings.insert(
            setting.value(QStringLiteral("id")).toString(),
            QJsonDocument(QJsonArray{setting.value(QStringLiteral("value"))}).toJson(QJsonDocument::Compact));
    }
    mScriptsOrNull->SetSources(mScriptWorld, settings);
}

void RendererWorkspace::ShowVariablesView(const QString& id, bool isEvent)
{
    mViews->setCurrentWidget(mLogicPanelOrNull);
    if (id.isEmpty() == false)
    {
        mLogicPanelOrNull->Show(id, isEvent);
    }
}

QString RendererWorkspace::CreateVariableFromField(QWidget& inoutSurface,
                                                   const QString& entity,
                                                   const QString& component,
                                                   const QString& field)
{
    if (GetProjectRootGraphPath().isEmpty() == true)
    {
        return QStringLiteral(
            "Variables belong to a project graph. In Rendering, open a project graph package or choose "
            "Customize for the built-in one, then create the variable.");
    }
    if (mScriptsOrNull->GetContext().Root.isEmpty() == true)
    {
        // The caller shows this where the author asked, which is not Rendering.
        return mScriptActionsOrNull->DescribeAddProblem();
    }
    RenderVariable preset;
    preset.Field.Entity = entity;
    preset.Field.Component = component;
    preset.Field.Field = field;
    mLogicActionsOrNull->AddVariable(inoutSurface, preset);
    return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): what was dropped, then where.
void RendererWorkspace::UseVariableOnNode(const QString& variable, const QString& node)
{
    const QString producer = getScriptProducer(node);
    for (const RenderScriptCandidate& candidate : mScriptsOrNull->GetCandidates())
    {
        if (producer.isEmpty() == false && candidate.Producer == producer &&
            candidate.UnsupportedReason.isEmpty() == true)
        {
            RenderEventPreset preset;
            preset.Producer = producer;
            preset.Port = candidate.Port;
            preset.Operation = candidate.IsWrite == true ? QStringLiteral("Supply") : QStringLiteral("Sum");
            preset.Reads = candidate.IsWrite == true ? QStringList{variable} : QStringList();
            preset.Output = candidate.IsWrite == true ? QString() : variable;
            mLogicActionsOrNull->AddEvent(*this, preset);
            return;
        }
    }
    showScriptProblem(
        mScriptsOrNull->HasCandidates() == true
            ? QStringLiteral(
                  "%1 has no value a variable can supply or receive. Drop it on a ToneMap or Accumulate node, "
                  "or on a persistent Buffer or exported image.")
                  .arg(node)
            : QStringLiteral("The graph's values are still being checked. Try the drop again in a moment."));
    mScriptsOrNull->RequestCandidates();
}
} // namespace ludus::editor
