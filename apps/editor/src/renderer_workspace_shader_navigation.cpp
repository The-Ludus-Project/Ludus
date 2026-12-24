// Rendering workspace RW2: open a pass's shader stage at its entry in its program context, follow
// canvas selection into the code tab, pin a shader and its pass, and return through bounded shader
// locations. Every restore re-resolves the target against the draft first, so a stale location,
// rebound slot, deleted node or closed tab reports its repair here instead of moving the author.
// See docs/development/render-graph-authoring.md#follow-pin-and-return-to-a-shader-stage.
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/render_graph_pass_bindings.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_explorer.h"
#include "internal/render_graph_shader_explorer_window.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_shader_usages.h"

#include <QApplication>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QPointer>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCursor>

namespace ludus::editor
{
namespace
{
const QString SHADER_SESSION_PREFIX = QStringLiteral("shader:");

/// The stage of `stages` in `slot`, or null.
[[nodiscard]] const RenderGraphNodeStage* FindStageOrNull(const QList<RenderGraphNodeStage>& stages,
                                                          const QString& slot)
{
    for (const RenderGraphNodeStage& stage : stages)
    {
        if (stage.Slot == slot)
        {
            return &stage;
        }
    }
    return nullptr;
}

[[nodiscard]] QString DescribePinRepair(RenderGraphShaderTargetState state, const QString& reason)
{
    if (state == RenderGraphShaderTargetState::Rebound)
    {
        return QStringLiteral("The pinned pass changed: %1 Reselect pins what it compiles now; Unpin releases it.")
            .arg(reason);
    }
    return QStringLiteral("The pinned pass is gone: %1 Unpin to follow the canvas again.").arg(reason);
}
} // namespace

RenderGraphShaderTarget RendererWorkspace::getBindingTarget() const
{
    const RenderGraphShaderTarget& target =
        IsShaderPinned() == true && activeGraphCodeTab() == mShaderPinTab.data() ? mShaderPin.Target : mShaderTarget;
    const RenderGraphShaderAssistance* assistanceOrNull = activeShaderAssistance();
    if (target.Source != shaderInterfaceFile() || assistanceOrNull == nullptr ||
        assistanceOrNull->MatchesProgram(target.Program) == false)
    {
        return {};
    }
    return target;
}

void RendererWorkspace::setUpShaderNavigation()
{
    connect(mCanvas,
            &RenderGraphCanvas::ShaderBindingRequested,
            this,
            [this](const QString& endpoint, bool isOutput, const QString& slot) {
                const QString node = endpoint.section(QLatin1Char('.'), 0, 0);
                QString reason;
                if (IsShaderPinned() == true &&
                    (mShaderPin.Target.Node != node || mShaderPin.Target.Slot != slot ||
                     mShaderPin.Target.Graph != mCanvas->GetFile() ||
                     mShaderPin.Target.Configuration != mCanvas->GetConfiguration() ||
                     mShaderPin.Target.Callers != MakeRenderGraphShaderCallers(mCanvas->GetHistory().GetPath())))
                {
                    mCanvas->ShowNavigationProblem(
                        QStringLiteral("Unpin the current shader before revealing another pass binding."));
                    return;
                }
                if (OpenShaderStage(mCanvas->GetFile(), mCanvas->GetConfiguration(), node, slot, reason) == false)
                {
                    mCanvas->ShowNavigationProblem(reason);
                    return;
                }
                mSourceInterfaceToggle->setChecked(true);
                if (mPassBindings->Select(endpoint, isOutput) == false)
                {
                    mCanvas->ShowNavigationProblem(
                        QStringLiteral("No matching draft binding. Check the stage and port in Details."));
                }
            });
    connect(mPassBindings,
            &RenderGraphPassBindings::PortRequested,
            this,
            [this](const RenderGraphShaderTarget& target,
                   foundation::uint64 revision,
                   const QString& endpoint,
                   bool isOutput) {
                QString reason;
                if (mDocument.GetRevision() != revision || target != getBindingTarget() ||
                    ResolveRenderGraphShaderTarget(mDocument, target, reason) != RenderGraphShaderTargetState::Current)
                {
                    mPassBindings->ShowProblem(QStringLiteral("The binding changed. Reveal it again from the pass."));
                    return;
                }
                const QScopedValueRollback<bool> restoring(mIsRestoringShaderLocation, true);
                if (ShowShaderExplorerNode(target, reason) == false ||
                    mCanvas->GetPortType(endpoint, isOutput).isEmpty() == true)
                {
                    mPassBindings->ShowProblem(
                        QStringLiteral("Cannot reveal %1. Reopen the pass. %2").arg(endpoint, reason));
                    return;
                }
                mCanvas->RevealPort(endpoint, isOutput);
            });
    connect(mCanvas, &RenderGraphCanvas::ShaderStageRequested, this, [this](const QString& node, const QString& slot) {
        QString reason;
        if (OpenShaderStage(mCanvas->GetFile(), mCanvas->GetConfiguration(), node, slot, reason) == false)
        {
            mCanvas->ShowNavigationProblem(reason);
        }
    });
    // The selection arrives as the signal's argument: the workspace's own selection may not have
    // been updated yet by its earlier-connected handler.
    connect(mCanvas, &RenderGraphCanvas::NodesSelected, this, [this](const QStringList& nodes) {
        refreshShaderPinLocation();
        followShaderSelection(nodes);
    });
    connect(mCanvas, &RenderGraphCanvas::ConfigurationLeaving, this, &RendererWorkspace::refreshShaderPinLocation);
    // The history's path changes when a visit completes; ConfigurationLeaving still describes the shown one.
    connect(&mCanvas->GetHistory(), &RenderGraphHistory::Changed, this, [this]() {
        mShownCanvasPath = mCanvas->GetHistory().GetPath();
    });
    connect(this, &RendererWorkspace::DocumentChanged, this, &RendererWorkspace::validateShaderNavigation);
}

void RendererWorkspace::installShaderNavigation(QWidget& inoutHeader)
{
    mShaderNavigation = new RenderGraphShaderNavigationBar(&inoutHeader);
    if (QBoxLayout* layoutOrNull = qobject_cast<QBoxLayout*>(inoutHeader.layout()); layoutOrNull != nullptr)
    {
        layoutOrNull->insertWidget(0, mShaderNavigation);
    }
    RenderGraphShaderNavigationBar* bar = mShaderNavigation.data();
    connect(bar, &RenderGraphShaderNavigationBar::BackRequested, this, [this]() {
        static_cast<void>(StepShaderLocation(false));
    });
    connect(bar, &RenderGraphShaderNavigationBar::ForwardRequested, this, [this]() {
        static_cast<void>(StepShaderLocation(true));
    });
    connect(bar, &RenderGraphShaderNavigationBar::PinToggled, this, [this](bool isPinned) {
        static_cast<void>(SetShaderPinned(isPinned));
    });
    connect(bar,
            &RenderGraphShaderNavigationBar::StageRequested,
            this,
            [this](const QString& node, const QString& slot) {
                if (mShaderTarget.Node != node)
                {
                    return;
                }
                RenderGraphShaderTarget target = mShaderTarget;
                const QList<RenderGraphNodeStage> stages =
                    ListRenderGraphNodeStages(mDocument, target.Graph, target.Configuration, target.Node);
                const RenderGraphNodeStage* stageOrNull = FindStageOrNull(stages, slot);
                QString reason = QStringLiteral("The pass no longer has this stage. Select the node again.");
                if (stageOrNull != nullptr && stageOrNull->Problem.isEmpty() == true)
                {
                    target = MakeRenderGraphShaderTarget(mDocument,
                                                         target.Callers,
                                                         target.Graph,
                                                         target.Configuration,
                                                         target.Node,
                                                         *stageOrNull);
                    if (openShaderTarget(target, reason) == true)
                    {
                        return;
                    }
                }
                else if (stageOrNull != nullptr)
                {
                    reason = QStringLiteral("%1 cannot open: %2").arg(stageOrNull->Label, stageOrNull->Problem);
                }
                mShaderNavigation->ShowMessage(reason);
            });
    connect(bar, &RenderGraphShaderNavigationBar::ReselectRequested, this, [this]() {
        static_cast<void>(ReselectShaderPin());
    });
    connect(bar, &RenderGraphShaderNavigationBar::UnpinRequested, this, [this]() {
        static_cast<void>(SetShaderPinned(false));
    });
    refreshShaderNavigation();
}

CodeDocumentTab* RendererWorkspace::findShaderTabOrNull(const QString& file) const
{
    if (mShaderCodeArea.isNull() == true)
    {
        return nullptr;
    }
    for (CodeDocumentTab* tab : mShaderCodeArea->GetTabs())
    {
        if (tab->GetSessionKey() == SHADER_SESSION_PREFIX + file)
        {
            return tab;
        }
    }
    return nullptr;
}

void RendererWorkspace::preferShaderContext(const QString& file, const QString& program)
{
    CodeDocumentTab* tabOrNull = findShaderTabOrNull(file);
    RenderGraphShaderAssistance* assistanceOrNull =
        tabOrNull == nullptr ? nullptr : tabOrNull->findChild<RenderGraphShaderAssistance*>();
    if (assistanceOrNull != nullptr && program.isEmpty() == false)
    {
        assistanceOrNull->PreferContext(program);
    }
}

bool RendererWorkspace::OpenShaderStage(const QString& file,
                                        const QString& configuration,
                                        const QString& node,
                                        const QString& slot,
                                        QString& outReason)
{
    const QList<RenderGraphNodeStage> stages = ListRenderGraphNodeStages(mDocument, file, configuration, node);
    const RenderGraphNodeStage* stageOrNull = FindStageOrNull(stages, slot);
    if (stageOrNull == nullptr)
    {
        outReason =
            QStringLiteral("%1 has no shader stage %2. Select the node again to list its stages.").arg(node, slot);
        return false;
    }
    if (stageOrNull->Problem.isEmpty() == false)
    {
        outReason = QStringLiteral("%1 cannot open: %2").arg(stageOrNull->Label, stageOrNull->Problem);
        return false;
    }
    // The canvas path names the callers of the shown configuration, so transport/trace and
    // transport2/trace stay two passes even though they share a node ID and program.
    const QStringList callers = mCanvas->GetFile() == file && mCanvas->GetConfiguration() == configuration
                                    ? MakeRenderGraphShaderCallers(mCanvas->GetHistory().GetPath())
                                    : QStringList{};
    const RenderGraphShaderTarget target =
        MakeRenderGraphShaderTarget(mDocument, callers, file, configuration, node, *stageOrNull);
    return openShaderTarget(target, outReason);
}

bool RendererWorkspace::openShaderTarget(const RenderGraphShaderTarget& target, QString& outReason)
{
    QString reason;
    const RenderGraphShaderTargetState state = ResolveRenderGraphShaderTarget(mDocument, target, reason);
    if (state != RenderGraphShaderTargetState::Current)
    {
        outReason = foundation::Move(reason);
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        mShaderVisits.Record(captureShaderLocation());
    }
    bool hasEntryLine = false;
    if (OpenShaderEntry(target.Source, target.Function, hasEntryLine) == false)
    {
        outReason = QStringLiteral("%1 is not a shader source of this package.").arg(target.Source);
        return false;
    }
    mShaderTarget = target;
    mShaderTargetFile = target.Source;
    preferShaderContext(target.Source, target.Program);
    mStatus->setText(QStringLiteral("Shader stage: %1%2")
                         .arg(DescribeRenderGraphShaderTarget(target),
                              hasEntryLine == true ? QString() : QStringLiteral(" (entry not found; first line)")));
    if (mShaderNavigation.isNull() == false)
    {
        mShaderNavigation->ShowMessage({});
    }
    refreshShaderNavigation();
    return true;
}

RenderGraphShaderLocation RendererWorkspace::captureShaderLocation() const
{
    RenderGraphShaderLocation location;
    location.Path = mCanvas->GetHistory().GetPath();
    if (location.Path.isEmpty() == false && mSelectedFile == mCanvas->GetFile() &&
        mSelectedConfiguration == mCanvas->GetConfiguration())
    {
        location.Node = mSelectedNode;
    }
    if (location.Path.isEmpty() == false)
    {
        location.View = mCanvas->CaptureViewState();
        location.HasView = true;
    }
    const CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    if (tabOrNull != nullptr && tabOrNull->GetSessionKey().startsWith(SHADER_SESSION_PREFIX) == true)
    {
        location.File = tabOrNull->GetPath();
        const QTextCursor cursor = tabOrNull->GetEditor().textCursor();
        location.Line = cursor.blockNumber() + 1;
        location.Column = cursor.positionInBlock() + 1;
        const RenderGraphShaderAssistance* assistanceOrNull = tabOrNull->findChild<RenderGraphShaderAssistance*>();
        location.Context = assistanceOrNull == nullptr ? QString() : assistanceOrNull->GetSelectedContext();
        if (location.File == mShaderTargetFile)
        {
            location.Target = mShaderTarget;
        }
    }
    return location;
}

bool RendererWorkspace::restoreShaderLocation(const RenderGraphShaderLocation& location, QString& outReason)
{
    // Validate everything before moving anything: a failed restore leaves the canvas, tabs and focus.
    if (location.Target.Node.isEmpty() == false)
    {
        QString reason;
        const RenderGraphShaderTargetState state = ResolveRenderGraphShaderTarget(mDocument, location.Target, reason);
        if (state != RenderGraphShaderTargetState::Current)
        {
            outReason = state == RenderGraphShaderTargetState::Rebound
                            ? QStringLiteral("%1 Open the pass again to show what it compiles now.").arg(reason)
                            : reason;
            return false;
        }
    }
    if (location.File.isEmpty() == false && mDocument.GetFiles().contains(location.File) == false)
    {
        outReason = QStringLiteral("%1 is no longer in the package.").arg(location.File);
        return false;
    }
    const bool hasCanvasLocation = location.Path.isEmpty() == false && location.Node.isEmpty() == false;
    // The restore selects nodes itself: selection must neither follow nor re-record the pin meanwhile.
    const QScopedValueRollback<bool> restoring(mIsRestoringShaderLocation, true);
    if (hasCanvasLocation == true)
    {
        if (mCanvas->GetHistory().VisitNodePath(location.Path, location.Node) == false)
        {
            outReason = QStringLiteral("The pass path to %1 changed or was removed. Open the pass again from the "
                                       "canvas or Shader Explorer.")
                            .arg(location.Node);
            return false;
        }
        if (location.HasView == true)
        {
            RenderGraphViewState view = location.View;
            view.Selection = {location.Node};
            static_cast<void>(mCanvas->RestoreViewState(view));
        }
    }
    if (location.File.isEmpty() == false)
    {
        CodeDocumentTab* tabOrNull = openShaderCodeTab(location.File, false);
        if (tabOrNull == nullptr)
        {
            outReason = QStringLiteral("%1 cannot open in Code.").arg(location.File);
            return false;
        }
        CodeEditor& editor = tabOrNull->GetEditor();
        const QTextBlock block = editor.document()->findBlockByNumber(qMax(location.Line, 1) - 1);
        if (block.isValid() == true)
        {
            QTextCursor cursor(block);
            cursor.setPosition(block.position() + qBound(0, location.Column - 1, block.length() - 1));
            editor.setTextCursor(cursor);
            editor.ensureCursorVisible();
        }
        if (location.Context.isEmpty() == false)
        {
            preferShaderContext(location.File, location.Context);
        }
        editor.setFocus();
    }
    mShaderTarget = location.Target;
    mShaderTargetFile = location.Target.Node.isEmpty() == true ? QString() : location.File;
    return true;
}

bool RendererWorkspace::StepShaderLocation(bool isForward)
{
    const auto dropStep = [this, isForward]() {
        if (isForward == true)
        {
            mShaderVisits.DropForward();
        }
        else
        {
            mShaderVisits.DropBack();
        }
    };
    for (;;)
    {
        const RenderGraphShaderLocation* peekOrNull =
            isForward == true ? mShaderVisits.PeekForwardOrNull() : mShaderVisits.PeekBackOrNull();
        if (peekOrNull == nullptr)
        {
            refreshShaderNavigation();
            return false;
        }
        const RenderGraphShaderLocation current = captureShaderLocation();
        const RenderGraphShaderLocation location = *peekOrNull;
        if (IsSameRenderGraphShaderLocation(location, current) == true)
        {
            // Already here (a pin that was never left): skip it, keep going.
            dropStep();
            continue;
        }
        QString reason;
        if (restoreShaderLocation(location, reason) == false)
        {
            dropStep();
            if (mShaderNavigation.isNull() == false)
            {
                mShaderNavigation->ShowMessage(
                    QStringLiteral("%1 skipped: %2")
                        .arg(isForward == true ? QStringLiteral("Forward") : QStringLiteral("Back"), reason));
            }
            refreshShaderNavigation();
            return false;
        }
        if (isForward == true)
        {
            mShaderVisits.CommitForward(current);
        }
        else
        {
            mShaderVisits.CommitBack(current);
        }
        if (mShaderNavigation.isNull() == false)
        {
            mShaderNavigation->ShowMessage({});
        }
        refreshShaderNavigation();
        return true;
    }
}

bool RendererWorkspace::IsShaderPinned() const
{
    return mShaderPinTab.isNull() == false;
}

bool RendererWorkspace::SetShaderPinned(bool isPinned)
{
    if (isPinned == false)
    {
        releaseShaderPin();
        return true;
    }
    CodeDocumentTab* tabOrNull = activeGraphCodeTab();
    if (tabOrNull == nullptr || tabOrNull->GetSessionKey().startsWith(SHADER_SESSION_PREFIX) == false)
    {
        if (mShaderNavigation.isNull() == false)
        {
            mShaderNavigation->ShowMessage(QStringLiteral("Open a package shader to pin it."));
        }
        refreshShaderNavigation();
        return false;
    }
    if (mShaderTarget.Node.isEmpty() == true || mShaderTargetFile != tabOrNull->GetPath())
    {
        // A tab opened without a stage pins the selected pass when it compiles this file.
        const QList<RenderGraphNodeStage> stages =
            ListRenderGraphNodeStages(mDocument, mSelectedFile, mSelectedConfiguration, mSelectedNode);
        for (const RenderGraphNodeStage& stage : stages)
        {
            if (stage.Source == tabOrNull->GetPath() && stage.Problem.isEmpty() == true)
            {
                const QStringList callers =
                    mCanvas->GetFile() == mSelectedFile && mCanvas->GetConfiguration() == mSelectedConfiguration
                        ? MakeRenderGraphShaderCallers(mCanvas->GetHistory().GetPath())
                        : QStringList{};
                mShaderTarget = MakeRenderGraphShaderTarget(mDocument,
                                                            callers,
                                                            mSelectedFile,
                                                            mSelectedConfiguration,
                                                            mSelectedNode,
                                                            stage);
                mShaderTargetFile = stage.Source;
                break;
            }
        }
    }
    tabOrNull->MakePermanent();
    if (mShaderPinTab != tabOrNull)
    {
        releaseShaderPin();
        mShaderPinTab = tabOrNull;
        connect(tabOrNull, &CodeDocumentTab::SessionClosed, this, [this, tab = QPointer<CodeDocumentTab>(tabOrNull)]() {
            // Only the pinned tab's own close releases the pin; another tab's late signal cannot.
            if (tab.isNull() == false && mShaderPinTab == tab)
            {
                releaseShaderPin();
            }
        });
    }
    mShaderPin = captureShaderLocation();
    mShaderVisits.Record(mShaderPin);
    if (mShaderNavigation.isNull() == false)
    {
        mShaderNavigation->ShowMessage({});
    }
    refreshShaderNavigation();
    return true;
}

void RendererWorkspace::releaseShaderPin()
{
    if (mShaderPinTab.isNull() == false)
    {
        disconnect(mShaderPinTab, &CodeDocumentTab::SessionClosed, this, nullptr);
    }
    mShaderPinTab = nullptr;
    mShaderPin = {};
    if (mShaderNavigation.isNull() == false)
    {
        mShaderNavigation->SetPinProblem({}, false);
    }
    refreshShaderNavigation();
}

bool RendererWorkspace::ReselectShaderPin()
{
    if (IsShaderPinned() == false || mShaderPin.Target.Node.isEmpty() == true)
    {
        return false;
    }
    const RenderGraphShaderTarget& pinned = mShaderPin.Target;
    const QList<RenderGraphNodeStage> stages =
        ListRenderGraphNodeStages(mDocument, pinned.Graph, pinned.Configuration, pinned.Node);
    const RenderGraphNodeStage* stageOrNull = FindStageOrNull(stages, pinned.Slot);
    if (stageOrNull == nullptr || stageOrNull->Problem.isEmpty() == false)
    {
        validateShaderNavigation();
        return false;
    }
    const RenderGraphShaderTarget target = MakeRenderGraphShaderTarget(mDocument,
                                                                       pinned.Callers,
                                                                       pinned.Graph,
                                                                       pinned.Configuration,
                                                                       pinned.Node,
                                                                       *stageOrNull);
    QString reason;
    if (ResolveRenderGraphShaderTarget(mDocument, target, reason) != RenderGraphShaderTargetState::Current)
    {
        validateShaderNavigation();
        return false;
    }
    // The pin follows the new program and source: release the old tab and pin the new stage.
    releaseShaderPin();
    if (openShaderTarget(target, reason) == false)
    {
        if (mShaderNavigation.isNull() == false)
        {
            mShaderNavigation->ShowMessage(reason);
        }
        return false;
    }
    return SetShaderPinned(true);
}

void RendererWorkspace::refreshShaderPinLocation()
{
    if (mIsRestoringShaderLocation == true || IsShaderPinned() == false || mShaderPin.Node.isEmpty() == true ||
        mShaderPin.Path.isEmpty() == true)
    {
        return;
    }
    // Still at the pin: its node is selected in the shown pass. The selection may just have changed
    // (NodesSelected), but framing and the pinned tab's caret are as the author left them.
    RenderGraphShaderLocation here;
    here.Path = mShownCanvasPath;
    here.Node = mShaderPin.Node;
    here.File = mShaderPin.File;
    here.Line = mShaderPin.Line;
    here.Column = mShaderPin.Column;
    here.Target = mShaderPin.Target;
    // The shown path is updated when a visit completes, so also require the canvas to still show the
    // pin's configuration: a new configuration may already be on screen before its visit is recorded.
    if (IsSameRenderGraphShaderLocation(here, mShaderPin) == false ||
        mCanvas->GetFile() != mShaderPin.Path.constLast().File ||
        mCanvas->GetConfiguration() != mShaderPin.Path.constLast().Configuration)
    {
        return;
    }
    mShaderPin.View = mCanvas->CaptureViewState();
    mShaderPin.HasView = true;
    const QTextCursor cursor = mShaderPinTab->GetEditor().textCursor();
    mShaderPin.Line = cursor.blockNumber() + 1;
    mShaderPin.Column = cursor.positionInBlock() + 1;
    const RenderGraphShaderAssistance* assistanceOrNull = mShaderPinTab->findChild<RenderGraphShaderAssistance*>();
    if (assistanceOrNull != nullptr && assistanceOrNull->GetSelectedContext().isEmpty() == false)
    {
        mShaderPin.Context = assistanceOrNull->GetSelectedContext();
    }
    // Leaving the pin records it, so Back returns with its caller path, framing, caret and context.
    mShaderVisits.Record(mShaderPin);
    refreshShaderNavigation();
}

void RendererWorkspace::followShaderSelection(const QStringList& nodes)
{
    if (mIsRestoringShaderLocation == true || IsShaderPinned() == true || mShaderCodeArea.isNull() == true ||
        isGraphCodeVisible() == false || nodes.size() != 1 || mShaderTarget.Node.isEmpty() == true)
    {
        refreshShaderNavigation();
        return;
    }
    const CodeDocumentTab* activeOrNull = activeGraphCodeTab();
    if (activeOrNull == nullptr || activeOrNull->GetPath() != mShaderTargetFile)
    {
        refreshShaderNavigation();
        return;
    }
    const QString& node = nodes.constFirst();
    const QList<RenderGraphNodeStage> stages =
        ListRenderGraphNodeStages(mDocument, mCanvas->GetFile(), mCanvas->GetConfiguration(), node);
    // Follow into the same slot of the new pass, or its only stage; otherwise keep the source and
    // let the header list the choices.
    const RenderGraphNodeStage* stageOrNull = FindStageOrNull(stages, mShaderTarget.Slot);
    if (stageOrNull == nullptr && stages.size() == 1)
    {
        stageOrNull = &stages.constFirst();
    }
    if (stageOrNull == nullptr || stageOrNull->Problem.isEmpty() == false)
    {
        refreshShaderNavigation();
        return;
    }
    const RenderGraphShaderTarget target =
        MakeRenderGraphShaderTarget(mDocument,
                                    MakeRenderGraphShaderCallers(mCanvas->GetHistory().GetPath()),
                                    mCanvas->GetFile(),
                                    mCanvas->GetConfiguration(),
                                    node,
                                    *stageOrNull);
    if (target == mShaderTarget)
    {
        return;
    }
    const QPointer<QWidget> focus = QApplication::focusWidget();
    mIsFollowingShaderSelection = true;
    CodeDocumentTab* tabOrNull = openShaderCodeTab(target.Source, true);
    if (tabOrNull != nullptr)
    {
        const foundation::int32 line =
            FindRenderGraphEntryFunctionLine(mDocument.GetDraft(target.Source), target.Function);
        tabOrNull->GetEditor().GoToLine(line > 0 ? line : 1, 0, false);
        mShaderTarget = target;
        mShaderTargetFile = target.Source;
        preferShaderContext(target.Source, target.Program);
    }
    mIsFollowingShaderSelection = false;
    // Following never takes focus from the canvas the author is working in.
    if (focus.isNull() == false)
    {
        focus->setFocus();
    }
    refreshShaderNavigation();
}

void RendererWorkspace::validateShaderNavigation()
{
    if (mShaderTarget.Node.isEmpty() == false)
    {
        QString reason;
        if (ResolveRenderGraphShaderTarget(mDocument, mShaderTarget, reason) != RenderGraphShaderTargetState::Current &&
            IsShaderPinned() == false)
        {
            // An unpinned header just stops naming a pass that no longer compiles this source.
            mShaderTarget = {};
            mShaderTargetFile.clear();
        }
    }
    if (mShaderNavigation.isNull() == false)
    {
        QString problem;
        bool canReselect = false;
        if (IsShaderPinned() == true && mShaderPin.Target.Node.isEmpty() == false)
        {
            QString reason;
            const RenderGraphShaderTargetState state =
                ResolveRenderGraphShaderTarget(mDocument, mShaderPin.Target, reason);
            if (state != RenderGraphShaderTargetState::Current)
            {
                problem = DescribePinRepair(state, reason);
                canReselect = state == RenderGraphShaderTargetState::Rebound;
            }
        }
        mShaderNavigation->SetPinProblem(problem, canReselect);
    }
    if (mShaderExplorerWindow.isNull() == false && mShaderExplorerWindow->isVisible() == true)
    {
        mShaderExplorerWindow->Refresh();
    }
    refreshShaderNavigation();
}

void RendererWorkspace::resetShaderNavigation()
{
    releaseShaderPin();
    mShaderVisits.Reset();
    mShaderTarget = {};
    mShaderTargetFile.clear();
    if (mShaderNavigation.isNull() == false)
    {
        mShaderNavigation->ShowMessage({});
    }
    if (mShaderExplorerWindow.isNull() == false)
    {
        mShaderExplorerWindow->Refresh();
    }
    refreshShaderNavigation();
}

void RendererWorkspace::refreshShaderNavigation()
{
    // A same-file visit can change the caller or program without switching Code tabs.
    // The destructor also comes here, after the code area may have destroyed the interface page.
    if (mPassBindings.isNull() == false && mPassBindings->GetTarget() != getBindingTarget())
    {
        updateSourceInterfaceContents();
    }
    if (mShaderNavigation.isNull() == true)
    {
        return;
    }
    const CodeDocumentTab* activeOrNull = activeGraphCodeTab();
    const QString file = activeOrNull == nullptr ? QString() : activeOrNull->GetPath();
    const bool isPinnedTab = IsShaderPinned() == true && activeOrNull == mShaderPinTab.data();
    // The pinned tab always describes its pin; another tab describes the stage last opened in it.
    const RenderGraphShaderTarget target =
        isPinnedTab == true && mShaderPin.Target.Node.isEmpty() == false
            ? mShaderPin.Target
            : (file == mShaderTargetFile ? mShaderTarget : RenderGraphShaderTarget{});
    const QList<RenderGraphNodeStage> stages =
        target.Node.isEmpty() == true
            ? QList<RenderGraphNodeStage>{}
            : ListRenderGraphNodeStages(mDocument, target.Graph, target.Configuration, target.Node);
    mShaderNavigation->SetTarget(target, stages, file);
    mShaderNavigation->SetHistory(mShaderVisits.CanGoBack(), mShaderVisits.CanGoForward());
    mShaderNavigation->SetPin(isPinnedTab,
                              isPinnedTab == true ? (mShaderPin.Target.Node.isEmpty() == true
                                                         ? mShaderPin.File
                                                         : DescribeRenderGraphShaderTarget(mShaderPin.Target))
                                                  : QString());
    if (IsShaderPinned() == true && isPinnedTab == false)
    {
        mShaderNavigation->SetPinProblem({}, false);
    }
}

void RendererWorkspace::SetShaderExplorerWindow(RenderGraphShaderExplorerWindow* windowOrNull)
{
    mShaderExplorerWindow = windowOrNull;
    if (windowOrNull != nullptr)
    {
        windowOrNull->Attach(*this, *this);
    }
}

bool RendererWorkspace::ShowInShaderExplorer(const QString& file)
{
    if (mShaderExplorerWindow.isNull() == true)
    {
        return false;
    }
    return mShaderExplorerWindow->RevealFile(file);
}

RenderGraphShaderExplorer RendererWorkspace::BuildShaderExplorer() const
{
    if (mDocument.IsLoaded() == false)
    {
        RenderGraphShaderExplorer explorer;
        explorer.Message = QStringLiteral("Open a render graph in the Renderer to explore its shaders.");
        return explorer;
    }
    return BuildRenderGraphShaderExplorer(mDocument, mDocument.GetRootGraph(), GetConfiguration());
}

bool RendererWorkspace::OpenShaderExplorerStage(const RenderGraphShaderTarget& target, QString& outReason)
{
    if (target.PackageRoot != mDocument.GetPackageRoot())
    {
        outReason = QStringLiteral("This row belongs to another package. Refresh Shader Explorer.");
        return false;
    }
    if (openShaderTarget(target, outReason) == false)
    {
        outReason += QStringLiteral(" Refresh Shader Explorer to list the current stages.");
        return false;
    }
    return true;
}

bool RendererWorkspace::OpenShaderExplorerSource(const QString& file, QString& outReason)
{
    if (mDocument.GetFiles().contains(file) == false)
    {
        outReason = QStringLiteral("%1 is not a file of this package. Refresh Shader Explorer.").arg(file);
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        mShaderVisits.Record(captureShaderLocation());
    }
    openSourceLine(file, 1);
    refreshShaderNavigation();
    return true;
}

bool RendererWorkspace::ShowShaderExplorerNode(const RenderGraphShaderTarget& target, QString& outReason)
{
    QString reason;
    const RenderGraphShaderTargetState state = ResolveRenderGraphShaderTarget(mDocument, target, reason);
    if (state == RenderGraphShaderTargetState::Removed || state == RenderGraphShaderTargetState::Unrelated)
    {
        outReason = reason + QStringLiteral(" Refresh Shader Explorer.");
        return false;
    }
    if (mCanvas->GetHistory().VisitNodePath(MakeRenderGraphShaderPath(target), target.Node) == false)
    {
        outReason = QStringLiteral("The pass path to %1 changed. Refresh Shader Explorer.").arg(target.Node);
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        Q_EMIT GraphWorkspaceRequested();
    }
    FocusActiveView();
    return true;
}
} // namespace ludus::editor
