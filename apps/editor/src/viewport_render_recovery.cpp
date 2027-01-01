#include "internal/viewport_render_recovery.h"

#include "design_tokens.h"
#include "internal/flow_layout.h"
#include "internal/render_graph_availability.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/render_graph_preview.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QApplication>
#include <QBoxLayout>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>

namespace ludus::editor
{
namespace
{
QString GetActionLabel(ViewportRenderAction action)
{
    switch (action)
    {
        case ViewportRenderAction::ShowDiagnostics:
            return QStringLiteral("Show diagnostics");
        case ViewportRenderAction::OpenShader:
            return QStringLiteral("Open shader");
        case ViewportRenderAction::ShowGraphNode:
            return QStringLiteral("Show graph node");
        case ViewportRenderAction::RebuildGraph:
            return QStringLiteral("Build && Preview");
        case ViewportRenderAction::UseProjectRenderer:
            return QStringLiteral("Use project renderer");
        case ViewportRenderAction::RestartPreview:
        case ViewportRenderAction::RestartRasterPreview:
            return QStringLiteral("Restore preview");
        case ViewportRenderAction::AddUniformValues:
            return QStringLiteral("Add values…");
    }
    return {};
}

ViewportRenderAction
GetDiagnosticAction(const RenderGraphDocument& document, RenderGraphSource sourceVersion, const QJsonObject& location)
{
    const QString file = location.value(QStringLiteral("source")).toString();
    if (file.isEmpty() == true || location.contains(QStringLiteral("generated")) == true ||
        document.GetFiles().contains(file) == false ||
        (sourceVersion == RenderGraphSource::Saved && document.GetDraft(file) != document.GetSaved(file)))
    {
        return ViewportRenderAction::ShowDiagnostics;
    }
    const foundation::int32 line = location.value(QStringLiteral("line")).toInt();
    if (IsRenderGraphShaderSource(file) == true)
    {
        return ViewportRenderAction::OpenShader;
    }
    if (line == 0)
    {
        const QJsonObject target = ResolveRenderGraphDiagnosticTarget(document, location);
        if (target.value(QStringLiteral("node")).toString().isEmpty() == false)
        {
            return ViewportRenderAction::ShowGraphNode;
        }
    }
    return ViewportRenderAction::ShowDiagnostics;
}
} // namespace

ViewportRenderRecovery RendererWorkspace::GetViewportRenderRecovery() const
{
    ViewportRenderRecovery recovery;
    if (mPreviewOrNull == nullptr)
    {
        return recovery;
    }
    const RenderGraphPreview& preview = *mPreviewOrNull;
    if (GetRenderProblem().isEmpty() == true)
    {
        return recovery;
    }

    const graphics::renderer::RenderGraphActivationReport report = preview.GetReport();
    const RenderGraphJobRequest& request = mLastResult.Request;
    const bool isCurrentBuildFailure =
        mBuildProblem.isEmpty() == false && mSourceProblem.isEmpty() == true && mHasResult == true &&
        mLastResult.IsSuccessful == false && mLastResult.IsCancelled == false && request.ShouldPreview == true &&
        request.InputIdentity.isEmpty() == false && request.InputIdentity == getBuildIdentity(request.Source);
    const bool hasDeviceFailure = preview.HasFailedDevice();
    const bool hasRuntimeFailure = mActivationProblem.isEmpty() == false && mSourceProblem.isEmpty() == true;
    const bool hasLoadFailure = hasRuntimeFailure == true && preview.GetLoadProblem().isEmpty() == false;
    const bool isRasterFailure = hasRuntimeFailure == true && preview.GetRasterFallbackPath().isEmpty() == false &&
                                 preview.GetAttemptedPackagePath() == preview.GetRasterFallbackPath() &&
                                 preview.GetAttemptedPackagePath() != preview.GetRequestedPackagePath();
    const bool shouldShowBuildFailure =
        isCurrentBuildFailure == true && isRasterFailure == false && hasDeviceFailure == false;
    const bool isRuntimeFailure = hasRuntimeFailure == true && shouldShowBuildFailure == false;
    const bool isActivationFailure = isRuntimeFailure == true && hasLoadFailure == false;
    const bool hasFrame = preview.GetPresentedGeneration() != 0;
    const QString problem = shouldShowBuildFailure == true ? mBuildProblem : GetRenderProblem();

    recovery.Message = isRasterFailure == true          ? QStringLiteral("Raster fallback could not start.")
                       : shouldShowBuildFailure == true ? QStringLiteral("The renderer build failed.")
                                                        : QStringLiteral("The renderer preview could not update.");
    recovery.Diagnostics = hasDeviceFailure == true ? preview.GetDisplayStatus() : problem;
    if (hasDeviceFailure == true)
    {
        recovery.Diagnostics.prepend(QStringLiteral("The graphics session stopped accepting work.\n"));
    }
    const RenderGraphDeviceProfile device = mCanvas->GetDeviceProfile();
    if (device.DeviceName.isEmpty() == false)
    {
        recovery.Diagnostics += QStringLiteral("\nDevice: %1").arg(device.DeviceName);
    }
    if (mDocument.IsLoaded() == true)
    {
        recovery.Diagnostics +=
            QStringLiteral("\nGraph: %1\nConfiguration: %2").arg(mDocument.GetRootGraph(), GetConfiguration());
    }
    if (preview.GetAttemptedPackagePath().isEmpty() == false)
    {
        recovery.Diagnostics += QStringLiteral("\nRuntime package: %1").arg(preview.GetAttemptedPackagePath());
    }
    if (isRuntimeFailure == true && preview.GetRequestedPackagePath() != preview.GetAttemptedPackagePath())
    {
        recovery.Diagnostics += QStringLiteral("\nRequested runtime: %1").arg(preview.GetRequestedPackagePath());
    }
    if (isActivationFailure == true)
    {
        recovery.Diagnostics += QStringLiteral("\nCandidate generation: %1").arg(report.CandidateGeneration);
    }
    if (hasFrame == true)
    {
        recovery.Diagnostics += QStringLiteral("\nDisplayed generation: %1\nDisplayed World revision: %2")
                                    .arg(preview.GetPresentedGeneration())
                                    .arg(preview.GetPresentedRevision());
    }
    recovery.CanUseRaster =
        hasDeviceFailure == false && mPreviewSourceOrNull != nullptr && preview.HasRasterRecovery() == true;

    using graphics::renderer::RenderGraphCandidateState;
    using graphics::renderer::RenderGraphFailureStage;
    if (hasDeviceFailure == true)
    {
        recovery.Message = QStringLiteral("The graphics processor stopped drawing the preview.");
        if (mPreviewSourceOrNull != nullptr)
        {
            const bool hasFallback = preview.HasReadableRasterFallback();
            recovery.Action =
                hasFallback == true ? ViewportRenderAction::RestartRasterPreview : ViewportRenderAction::RestartPreview;
            recovery.Guidance = hasFallback == true
                                    ? QStringLiteral("Restore preview reconnects the graphics processor and uses the "
                                                     "standard renderer so you can keep editing.")
                                    : QStringLiteral("Restore preview reconnects the graphics processor and tries "
                                                     "drawing this World again.");
        }
        else
        {
            recovery.Guidance = QStringLiteral("Open a World to restore the preview.");
        }
    }
    else if (shouldShowBuildFailure == false && preview.GetUniformRepair().IsAvailable() == true)
    {
        recovery.Message = QStringLiteral("Some World objects have no values for per-draw fields the renderer reads.");
        recovery.Action = ViewportRenderAction::AddUniformValues;
        recovery.Guidance =
            QStringLiteral("Add values gives each of them the missing fields, set to 0, as one undoable World edit.");
    }
    else if (isRasterFailure == true)
    {
        if (preview.ShouldForceRaster() == true)
        {
            recovery.Action = ViewportRenderAction::UseProjectRenderer;
            recovery.Guidance = QStringLiteral("Switch back to the project renderer to try drawing this World again.");
        }
        else if (CanBuild() == true)
        {
            recovery.Action = ViewportRenderAction::RebuildGraph;
        }
    }
    else if (isActivationFailure == true && report.Candidate == RenderGraphCandidateState::RestartRequired)
    {
        // The editor's compiled vertex interface is fixed, so a restart never admits this generation.
        recovery.Message = QStringLiteral("This render graph's vertex interface differs from the one the editor "
                                          "supplies.");
        recovery.Guidance = QStringLiteral("Restarting Ludus does not change this. If the graph's RendererStatic "
                                           "vertex schema or vertex shader inputs were edited, restore them from a "
                                           "render graph template.");
        if (CanBuild() == true)
        {
            recovery.Action = ViewportRenderAction::RebuildGraph;
            recovery.Guidance.prepend(QStringLiteral("Build & Preview recooks the graph with this editor's tools. "));
        }
    }
    else if (isActivationFailure == true && report.CandidateFailureStage == RenderGraphFailureStage::Resize)
    {
        recovery.Message = QStringLiteral("The preview could not draw at this size.");
        recovery.Guidance =
            QStringLiteral("Make the viewport smaller or lower the graph's render scale, then try again.");
    }
    else if (isActivationFailure == true &&
             report.CandidateRejection != graphics::renderer::RenderGraphSceneRejection::None)
    {
        recovery.Message +=
            QLatin1Char(' ') + DescribeRenderGraphSceneRejection(report.CandidateRejection,
                                                                 report.CandidateReport,
                                                                 preview.GetRejectedObjectName(report.CandidateReport));
    }
    else
    {
        const RenderGraphFailureStage stage = report.CandidateFailureStage;
        if (isActivationFailure == true && stage == RenderGraphFailureStage::Setup)
        {
            recovery.Message = QStringLiteral("The renderer could not set up its passes and shaders.");
        }
        else if (isActivationFailure == true && stage == RenderGraphFailureStage::PipelinePreparation)
        {
            recovery.Message = QStringLiteral("The GPU could not prepare the renderer's pipelines.");
        }
        else if (isActivationFailure == true && stage != RenderGraphFailureStage::None)
        {
            recovery.Message =
                QStringLiteral("The renderer preview failed %1").arg(DescribeRenderGraphFailureStage(stage));
        }
        if (CanBuild() == true && (isRuntimeFailure == true || problem == mBuildProblem))
        {
            recovery.Action = ViewportRenderAction::RebuildGraph;
            recovery.Guidance =
                QStringLiteral("Build & Preview rebuilds the graph and tries to draw this World again.");
        }
    }

    if (shouldShowBuildFailure == true)
    {
        recovery.Request = request.Request;
        for (foundation::int32 row = 0; row < GetDiagnosticCount(); ++row)
        {
            const QJsonObject diagnostic = mLastResult.GetDiagnostic(row);
            const QString severity = diagnostic.value(QStringLiteral("severity")).toString();
            if (severity.compare(QLatin1StringView("error"), Qt::CaseInsensitive) != 0 &&
                severity.compare(QLatin1StringView("fatal error"), Qt::CaseInsensitive) != 0)
            {
                continue;
            }
            const QJsonObject location = diagnostic.value(QStringLiteral("location")).toObject();
            const QString file = location.value(QStringLiteral("source")).toString();
            const QString target = location.value(QStringLiteral("node")).toString();
            const foundation::int32 line = location.value(QStringLiteral("line")).toInt();
            const foundation::int32 column = location.value(QStringLiteral("column")).toInt();
            QString address = file;
            if (line > 0)
            {
                address += QStringLiteral(":%1:%2").arg(line).arg(column);
            }
            if (target.isEmpty() == false)
            {
                address += QStringLiteral(" (%1)").arg(target);
            }
            const QString description = DescribeRenderGraphDiagnostic(diagnostic);
            recovery.Diagnostics += QStringLiteral("\n\n%1 %2\n%3")
                                        .arg(diagnostic.value(QStringLiteral("code")).toString(), address, description);
            if (recovery.DiagnosticRow >= 0)
            {
                continue;
            }
            const ViewportRenderAction action = GetDiagnosticAction(mDocument, request.Source, location);
            if (action != ViewportRenderAction::ShowDiagnostics)
            {
                recovery.DiagnosticRow = row;
                recovery.Action = action;
                recovery.Guidance = action == ViewportRenderAction::OpenShader
                                        ? QStringLiteral("Open the shader at the line that needs attention.")
                                        : QStringLiteral("Open the graph at the node that needs attention.");
            }
        }
    }
    const bool isResourceContractDraftFailure = shouldShowBuildFailure == true &&
                                                request.Source == RenderGraphSource::Draft &&
                                                mLastResult.Code == QStringLiteral("RenderGraphBuildResourceContract");
    if (isResourceContractDraftFailure == true)
    {
        recovery.Message = QStringLiteral("Draft revision %1 rejected.").arg(request.DraftRevision);
        if (hasFrame == true)
        {
            recovery.Message +=
                QStringLiteral(" Showing retained generation %1.").arg(preview.GetPresentedGeneration());
        }
    }
    else if (hasFrame == true)
    {
        recovery.Message += QStringLiteral(" The last rendered image is still shown.");
    }
    if (recovery.Guidance.isEmpty() == true && recovery.Action == ViewportRenderAction::ShowDiagnostics)
    {
        recovery.Guidance =
            QStringLiteral("Copy the technical details to share with Ludus support if this keeps happening.");
    }
    return recovery;
}

bool RendererWorkspace::OpenViewportRenderDiagnostic(foundation::uint64 request, foundation::int32 row)
{
    if (request == 0 || row < 0 || mLastResult.Request.Request != request)
    {
        return false;
    }
    const ViewportRenderRecovery current = GetViewportRenderRecovery();
    if (current.Request != request || current.DiagnosticRow != row)
    {
        return false;
    }
    const QJsonObject location = getDiagnosticLocation(row);
    if (current.Action == ViewportRenderAction::OpenShader && location.value(QStringLiteral("line")).toInt() <= 0)
    {
        openSourceLine(location.value(QStringLiteral("source")).toString(), 1);
        return true;
    }
    return ActivateDiagnostic(row);
}

bool RendererWorkspace::RestoreViewportPreview(bool shouldUseRaster)
{
    if (mPreviewSourceOrNull == nullptr)
    {
        return false;
    }
    RenderPreview& preview = *mPreviewSourceOrNull;
    preview.Stop();
    if (shouldUseRaster == true)
    {
        preview.SetForceRaster(true);
    }
    preview.SetProjectGraphProblem({});
    return preview.Start();
}

ViewportRenderRecoveryNotice::ViewportRenderRecoveryNotice(RendererWorkspace& inoutWorkspace, QWidget* parent)
    : QWidget(parent), mWorkspace(inoutWorkspace), mMessage(new QLabel(this)), mActionProblem(new QLabel(this)),
      mPrimary(new QPushButton(this)), mDetails(new QPushButton(QStringLiteral("Show diagnostics"), this)),
      mRaster(new QPushButton(QStringLiteral("Use raster preview"), this)),
      mRow(new QBoxLayout(QBoxLayout::LeftToRight)), mActions(new FlowLayout(nullptr, design::SPACING_SMALL))
{
    setObjectName(QStringLiteral("viewportRenderRecovery"));
    // The wrapped message needs more height in a narrower viewport. A fixed height would stay at the size hint, cut
    // the message off and leave the rest of the row blank.
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    mMessage->setObjectName(QStringLiteral("viewportRenderRecoveryMessage"));
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setWordWrap(true);
    mActionProblem->setTextFormat(Qt::PlainText);
    mActionProblem->setWordWrap(true);
    mActionProblem->hide();
    mPrimary->setObjectName(QStringLiteral("viewportRenderRecoveryPrimary"));
    mPrimary->setProperty("visualRole", QStringLiteral("primary"));
    mDetails->setObjectName(QStringLiteral("viewportRenderRecoveryDetails"));
    mRaster->setObjectName(QStringLiteral("viewportRenderRecoveryRaster"));
    // One compact row where it fits: the message leads, and its actions sit beside it instead of under it, so the
    // notice takes one line of the document rather than a tall block. arrangeActions handles narrow viewports.
    QVBoxLayout* outer = new QVBoxLayout(this);
    outer->setContentsMargins(design::SPACING_SMALL,
                              design::SPACING_SMALL,
                              design::SPACING_SMALL,
                              design::SPACING_SMALL);
    outer->setSpacing(design::SPACING_EXTRA_SMALL);
    mRow->setContentsMargins(0, 0, 0, 0);
    mRow->setSpacing(design::SPACING_SMALL);
    mRow->addWidget(mMessage, 1);
    mRow->addLayout(mActions);
    mActions->addWidget(mPrimary);
    mActions->addWidget(mDetails);
    mActions->addWidget(mRaster);
    outer->addLayout(mRow);
    outer->addWidget(mActionProblem);

    connect(mPrimary, &QPushButton::clicked, this, &ViewportRenderRecoveryNotice::activatePrimary);
    connect(mDetails, &QPushButton::clicked, this, &ViewportRenderRecoveryNotice::showDiagnostics);
    connect(mRaster, &QPushButton::clicked, this, [this]() {
        if (mWorkspace.GetViewportRenderRecovery().CanUseRaster == true)
        {
            if (RenderPreview* previewOrNull = mWorkspace.GetPreviewSourceOrNull(); previewOrNull != nullptr)
            {
                previewOrNull->SetForceRaster(true);
            }
            refresh();
        }
    });
    if (RenderGraphPreview* previewOrNull = mWorkspace.GetPreviewOrNull(); previewOrNull != nullptr)
    {
        connect(previewOrNull,
                &RenderGraphPreview::Changed,
                this,
                &ViewportRenderRecoveryNotice::refresh,
                Qt::QueuedConnection);
    }
    connect(&mWorkspace, &RendererWorkspace::RenderProblemChanged, this, &ViewportRenderRecoveryNotice::refresh);
    connect(&mWorkspace, &RendererWorkspace::DocumentChanged, this, &ViewportRenderRecoveryNotice::refresh);
    connect(&mWorkspace, &RendererWorkspace::JobFinished, this, &ViewportRenderRecoveryNotice::refresh);
    connect(&mWorkspace, &RendererWorkspace::CommandsChanged, this, &ViewportRenderRecoveryNotice::refresh);
    refresh();
}

bool ViewportRenderRecoveryNotice::HasProblem() const
{
    return mRecovery.Message.isEmpty() == false;
}

void ViewportRenderRecoveryNotice::refresh()
{
    const bool hasPreviousProblem = HasProblem();
    const QString previousDiagnostic = mRecovery.Diagnostics;
    mRecovery = mWorkspace.GetViewportRenderRecovery();
    if (previousDiagnostic != mRecovery.Diagnostics)
    {
        mActionProblem->hide();
    }
    if (HasProblem() == true)
    {
        mMessage->setText(mRecovery.Guidance.isEmpty() == true
                              ? mRecovery.Message
                              : mRecovery.Message + QLatin1Char(' ') + mRecovery.Guidance);
        mPrimary->setText(GetActionLabel(mRecovery.Action));
        mDetails->setVisible(mRecovery.Action != ViewportRenderAction::ShowDiagnostics);
        mRaster->setVisible(mRecovery.CanUseRaster);
        arrangeActions();
    }
    setVisible(HasProblem());
    if (hasPreviousProblem != HasProblem())
    {
        Q_EMIT ProblemVisibilityChanged(HasProblem());
    }
}

void ViewportRenderRecoveryNotice::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    arrangeActions();
}

void ViewportRenderRecoveryNotice::arrangeActions()
{
    // The buttons or their labels may have changed since the layout last measured them.
    mActions->invalidate();
    const QSize actions = mActions->sizeHint();
    const foundation::int32 available = contentsRect().marginsRemoved(layout()->contentsMargins()).width();
    const foundation::int32 beside = available - mRow->spacing() - actions.width();
    // The minimum hint is as wide as the longest word, which cannot wrap.
    const bool canSitBeside =
        beside >= mMessage->minimumSizeHint().width() &&
        foundation::math::Max(mMessage->heightForWidth(beside), actions.height()) <=
            mMessage->heightForWidth(available) + mRow->spacing() + mActions->heightForWidth(available);
    const QBoxLayout::Direction direction = canSitBeside == true ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
    if (mRow->direction() != direction)
    {
        mRow->setDirection(direction);
    }
}

void ViewportRenderRecoveryNotice::activatePrimary()
{
    switch (mRecovery.Action)
    {
        case ViewportRenderAction::OpenShader:
        case ViewportRenderAction::ShowGraphNode:
            if (mWorkspace.OpenViewportRenderDiagnostic(mRecovery.Request, mRecovery.DiagnosticRow) == false)
            {
                refresh();
                mActionProblem->setText(QStringLiteral("The source location is unavailable. Build & Preview to refresh "
                                                       "it, or open the diagnostics for this failure."));
                mActionProblem->show();
            }
            return;
        case ViewportRenderAction::RebuildGraph:
            if (mWorkspace.BuildAndPreview() == false)
            {
                refresh();
                if (HasProblem() == true && mWorkspace.IsJobActive() == false)
                {
                    mActionProblem->setText(mWorkspace.GetStatusText());
                    mActionProblem->show();
                }
            }
            return;
        case ViewportRenderAction::AddUniformValues:
            mWorkspace.RequestUniformRepair();
            return;
        case ViewportRenderAction::UseProjectRenderer:
            if (RenderPreview* previewOrNull = mWorkspace.GetPreviewSourceOrNull(); previewOrNull != nullptr)
            {
                previewOrNull->SetForceRaster(false);
            }
            refresh();
            return;
        case ViewportRenderAction::RestartPreview:
        case ViewportRenderAction::RestartRasterPreview: {
            const bool shouldUseRaster = mRecovery.Action == ViewportRenderAction::RestartRasterPreview;
            const ViewportRenderRecovery failure = mRecovery;
            if (mWorkspace.RestoreViewportPreview(shouldUseRaster) == false)
            {
                mRecovery = failure;
                mRecovery.Message = QStringLiteral("The preview still couldn't start.");
                mRecovery.Guidance = QStringLiteral("Close and reopen Ludus, then open this World again.");
                mRecovery.Action = ViewportRenderAction::ShowDiagnostics;
                mMessage->setText(mRecovery.Message + QLatin1Char(' ') + mRecovery.Guidance);
                mPrimary->setText(GetActionLabel(mRecovery.Action));
                mDetails->hide();
                mRaster->hide();
                arrangeActions();
                show();
            }
            return;
        }
        case ViewportRenderAction::ShowDiagnostics:
            showDiagnostics();
            return;
    }
}

void ViewportRenderRecoveryNotice::showDiagnostics()
{
    QDialog* dialog = new QDialog(this);
    dialog->setWindowTitle(QStringLiteral("Renderer diagnostics"));
    dialog->setObjectName(QStringLiteral("viewportRenderDiagnosticsDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    QLabel* message = new QLabel(mRecovery.Message, dialog);
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    QLabel* guidance = new QLabel(mRecovery.Guidance, dialog);
    guidance->setTextFormat(Qt::PlainText);
    guidance->setWordWrap(true);
    QToolButton* technicalDetails = new QToolButton(dialog);
    technicalDetails->setText(QStringLiteral("Technical details"));
    technicalDetails->setCheckable(true);
    QPlainTextEdit* details = new QPlainTextEdit(mRecovery.Diagnostics, dialog);
    details->setReadOnly(true);
    details->hide();
    connect(technicalDetails, &QToolButton::toggled, details, &QWidget::setVisible);
    details->setAccessibleName(QStringLiteral("Renderer failure details"));
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    QPushButton* copy = buttons->addButton(QStringLiteral("Copy diagnostics"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("viewportCopyRenderDiagnostics"));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    layout->addWidget(message);
    layout->addWidget(guidance);
    const ViewportRenderAction action = mRecovery.Action;
    if (action != ViewportRenderAction::ShowDiagnostics)
    {
        QPushButton* next = buttons->addButton(GetActionLabel(action), QDialogButtonBox::ActionRole);
        next->setDefault(true);
        connect(next, &QPushButton::clicked, this, [this, dialog, action]() {
            dialog->accept();
            if (HasProblem() == true && mRecovery.Action == action)
            {
                activatePrimary();
            }
        });
    }
    layout->addWidget(technicalDetails, 0, Qt::AlignLeft);
    layout->addWidget(details, 1);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(copy, &QPushButton::clicked, dialog, [details]() {
        QApplication::clipboard()->setText(details->toPlainText());
    });
    dialog->open();
}
} // namespace ludus::editor
