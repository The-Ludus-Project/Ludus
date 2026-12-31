#include "internal/viewport_debug_panel.h"

#include "internal/cpu_graph_run.h"
#include "internal/graph_execution_panel.h"
#include "internal/render_graph_preview.h"
#include "internal/render_graph_result_reader.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
ViewportDebugPanel::ViewportDebugPanel(RendererWorkspace& inoutWorkspace, RenderGraphPreview& inoutPreview)
    : QDialog(&inoutWorkspace, Qt::Tool), mWorkspace(inoutWorkspace), mPreview(inoutPreview)
{
    setObjectName(QStringLiteral("viewportDebugPanel"));
    setWindowTitle(QStringLiteral("World graph · Pixel inspector"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* commands = new QHBoxLayout;
    layout->addLayout(commands);
    const auto addCommand = [this, commands](const QString& title, const QString& name) {
        QAction* action = new QAction(title, this);
        action->setObjectName(name);
        QToolButton* button = new QToolButton(this);
        button->setDefaultAction(action);
        commands->addWidget(button);
        return action;
    };
    mPause = addCommand(QStringLiteral("Pause"), QStringLiteral("viewportPauseGraph"));
    mStep = addCommand(QStringLiteral("Step"), QStringLiteral("viewportStepGraph"));
    mCpuStep = addCommand(QStringLiteral("Step on CPU…"), QStringLiteral("viewportStepCpu"));
    mExecution = addCommand(QStringLiteral("Execution"), QStringLiteral("viewportExecution"));
    mExecution->setCheckable(true);
    mControls = new GraphExecutionPanel(mWorkspace, *this);
    mControls->hide();
    layout->addWidget(mControls);
    mCancel = addCommand(QStringLiteral("Cancel CPU step"), QStringLiteral("viewportCancelCpu"));
    mCpu = new CpuGraphRun(this);
    mResume = addCommand(QStringLiteral("Resume"), QStringLiteral("viewportResumeGraph"));
    mInspect = new QAction(QStringLiteral("Inspect Pixel…"), this);
    mInspect->setObjectName(QStringLiteral("viewportInspectPixel"));
    commands->addStretch();
    QPushButton* copy = new QPushButton(QStringLiteral("Copy all"), this);
    commands->addWidget(copy);
    mValues = new QPlainTextEdit(this);
    mValues->setObjectName(QStringLiteral("viewportPixelValues"));
    mValues->setReadOnly(true);
    layout->addWidget(mValues);
    const auto pause = [this]() {
        mProblem.clear();
        mPreview.SetPaused(true);
        reveal();
    };
    connect(mPause, &QAction::triggered, this, pause);
    connect(mInspect, &QAction::triggered, this, pause);
    connect(mStep, &QAction::triggered, this, [this]() {
        mProblem.clear();
        if (mWorkspace.IsBuildPending() == true)
        {
            mProblem = QStringLiteral("Building the selected configuration. Step again when the build finishes.");
        }
        else if (mWorkspace.GetRenderProblem().isEmpty() == false)
        {
            mProblem = mWorkspace.GetRenderProblem();
        }
        else
        {
            mCpu->Reset();
            static_cast<void>(mPreview.Step());
        }
        reveal();
    });
    connect(mExecution, &QAction::toggled, this, [this, pause](bool isOpen) {
        mControls->setVisible(isOpen);
        if (isOpen == true)
        {
            if (mWorkspace.GetCaptureExecution().isEmpty() == true)
            {
                mWorkspace.SetCaptureExecution({{QStringLiteral("placement"), QStringLiteral("single")},
                                                {QStringLiteral("schedule"), QStringLiteral("serial")},
                                                {QStringLiteral("allowed"), QJsonArray{QStringLiteral("cpu")}}});
            }
            pause();
        }
    });
    const auto run = [this](bool shouldValidateOnly) {
        RenderPreview* sourceOrNull = mWorkspace.GetPreviewSourceOrNull();
        mProblem.clear();
        if (sourceOrNull == nullptr)
        {
            mProblem = QStringLiteral("Open a drawable World before stepping on CPU.");
        }
        else
        {
            static_cast<void>(mCpu->Start(*this,
                                          mWorkspace,
                                          *sourceOrNull,
                                          sourceOrNull->GetDrawableSize(),
                                          true,
                                          mProblem,
                                          shouldValidateOnly));
        }
        reveal();
    };
    connect(mCpuStep, &QAction::triggered, this, [run]() { run(false); });
    connect(mControls, &GraphExecutionPanel::ValidateRequested, this, [run]() { run(true); });
    connect(mCancel, &QAction::triggered, mCpu, &CpuGraphRun::Cancel);
    connect(mCpu, &CpuGraphRun::Progress, this, [this](const QString& text) {
        mProblem = text;
        refresh();
    });
    connect(mCpu, &CpuGraphRun::Finished, this, [this](const CpuGraphImage& image, const QString& error) {
        mProblem = error;
        if (error.isEmpty() == true && image.Image.isNull() == true)
        {
            mProblem = QStringLiteral("Placement validated. No frame submitted.");
        }
        else if (error.isEmpty() == true)
        {
            mPreview.PresentCpuStep(image, mCpu->GetOrigin(), mCpu->GetView());
        }
        refresh();
    });
    connect(mResume, &QAction::triggered, this, [this]() {
        mProblem.clear();
        mCpu->Reset();
        mPreview.SetPaused(false);
        hide();
    });
    connect(copy, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(mValues->toPlainText());
    });
    connect(&mPreview, &RenderGraphPreview::DebugChanged, this, &ViewportDebugPanel::refresh);
    connect(&mPreview, &RenderGraphPreview::Changed, this, &ViewportDebugPanel::refresh);
    connect(&mPreview, &RenderGraphPreview::FramePresented, this, &ViewportDebugPanel::refresh);
    connect(&mWorkspace, &RendererWorkspace::RenderProblemChanged, this, &ViewportDebugPanel::refresh);
    refresh();
}
void ViewportDebugPanel::AddActions(QMenu& inoutMenu)
{
    QMenu* debug = inoutMenu.addMenu(QStringLiteral("World Graph"));
    debug->setObjectName(QStringLiteral("viewportDebugMenu"));
    debug->menuAction()->setToolTip(QStringLiteral("Pause the World graph, step one frame or read raw pixels."));
    debug->addActions({mPause, mStep, mCpuStep, mExecution, mCancel, mResume, mInspect});
}
void ViewportDebugPanel::InspectPixel(QPointF position)
{
    mProblem.clear();
    mPreview.InspectPixel(position);
    reveal();
}
void ViewportDebugPanel::reveal()
{
    refresh();
    show();
    raise();
}
void ViewportDebugPanel::refresh()
{
    const bool isPaused = mPreview.IsPaused();
    mPause->setEnabled(isPaused == false);
    const bool canStep = isPaused == true && mPreview.IsStepping() == false && mCpu->IsBusy() == false;
    mStep->setEnabled(canStep);
    mCpuStep->setEnabled(canStep);
    mControls->SetRunning(canStep == false);
    mExecution->setEnabled(mCpu->IsBusy() == false);
    mCancel->setVisible(mCpu->IsBusy());
    mResume->setEnabled(isPaused);
    if (isPaused == false)
    {
        return;
    }
    const RenderGraphCompletedRender frame = mPreview.GetPresentedRender();
    QString text = mPreview.IsStepping() == true ? QStringLiteral("Stepping…") : QStringLiteral("Paused");
    if (frame.Serial != 0)
    {
        const GraphFrameOrigin& origin = mPreview.GetPublishedOrigin();
        text += QStringLiteral(" · Frame %1 · Generation %2 · World revision %3")
                    .arg(frame.Serial)
                    .arg(frame.Generation)
                    .arg(frame.Revision);
        if (frame.Samples != 0)
        {
            text += QStringLiteral(" · Samples %1").arg(frame.Samples);
        }
        text += QStringLiteral("\n%1 %2 · %3").arg(origin.Graph, origin.Configuration, origin.Output);
    }
    const QString problem =
        mPreview.HasCpuStep() == true || mCpu->IsBusy() == true ? QString{} : mWorkspace.GetRenderProblem();
    const QString status = mCpu->IsBusy() == true ? QString{} : mPreview.GetDisplayStatus();
    if (problem.isEmpty() == false)
    {
        text += QLatin1Char('\n') + problem;
    }
    if (status.isEmpty() == false && status != problem)
    {
        text += QLatin1Char('\n') + status;
    }
    if (mProblem.isEmpty() == false && mProblem != problem)
    {
        text += QLatin1Char('\n') + mProblem;
    }
    text += QStringLiteral("\n\nClick the World image for raw texels or Step to render once.\n");
    text += mPreview.IsReadingPixel() == true ? QStringLiteral("Reading pixel…") : mPreview.GetPixelReport();
    if (text != mValues->toPlainText())
    {
        mValues->setPlainText(text);
    }
}
} // namespace ludus::editor
