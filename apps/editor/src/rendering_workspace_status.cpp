#include "internal/rendering_workspace_status.h"

#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_live_build.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/core.h>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <QFileInfo>
#include <QFontMetrics>
#include <QSizePolicy>
#include <QString>

namespace ludus::editor
{
namespace
{
QString DescribeLightingOverride(graphics::renderer::DeferredLightingSource source)
{
    using graphics::renderer::DeferredLightingSource;
    switch (source)
    {
        case DeferredLightingSource::Atmosphere:
            return QStringLiteral("Atmosphere uses built-in lighting. Rebuild the graph to see lighting edits.");
        case DeferredLightingSource::Skin:
            return QStringLiteral(
                "Skin diffusion replaces graph lighting. Set scattering distance to zero to see edits.");
        case DeferredLightingSource::LightingView:
            return QStringLiteral("Lighting view hides graph lighting. Choose Final to see edits.");
        case DeferredLightingSource::DiffuseBounce:
            return QStringLiteral("GI replaces graph lighting. Choose Final and turn off the GI trial.");
        case DeferredLightingSource::None:
        case DeferredLightingSource::Package:
            return {};
    }
    return {};
}
} // namespace

RenderingWorkspaceStatus::RenderingWorkspaceStatus(RendererWorkspace& inoutWorkspace, QWidget* parent)
    : QLabel(parent), mWorkspaceOrNull(&inoutWorkspace)
{
    LUDUS_REQUIRE(parent != nullptr && inoutWorkspace.GetPreviewOrNull() != nullptr);
    setObjectName(QStringLiteral("renderingWorkspaceStatus"));
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setFixedHeight(fontMetrics().lineSpacing() * 2);
    hide();
    mRefresh.setSingleShot(true);
    connect(&mRefresh, &QTimer::timeout, this, &RenderingWorkspaceStatus::refresh);
    connect(&inoutWorkspace, &RendererWorkspace::RenderingWorkspaceVisibilityChanged, this, [this](bool isVisible) {
        setVisible(isVisible);
        refreshDraft();
    });
    connect(&inoutWorkspace, &RendererWorkspace::DocumentChanged, this, &RenderingWorkspaceStatus::refreshDraft);
    connect(&inoutWorkspace, &RendererWorkspace::CommandsChanged, this, [this]() {
        if (isHidden() == false && mWorkspaceOrNull.isNull() == false)
        {
            mIsDirty = mWorkspaceOrNull->IsDirty();
            refresh();
        }
    });
    connect(&inoutWorkspace, &RendererWorkspace::JobFinished, this, &RenderingWorkspaceStatus::refresh);
    connect(&inoutWorkspace, &RendererWorkspace::RenderProblemChanged, this, &RenderingWorkspaceStatus::refresh);
    connect(inoutWorkspace.GetPreviewOrNull(), &RenderGraphPreview::Changed, this, &RenderingWorkspaceStatus::refresh);
}

void RenderingWorkspaceStatus::SetPresentedFrame(const GraphFrameOrigin& frame)
{
    mFrame = frame;
    if (isHidden() == false)
    {
        mRefresh.start();
    }
}

void RenderingWorkspaceStatus::SetBuiltInView(bool isShowing, bool isEmptyWorld)
{
    mIsShowingBuiltInView = isShowing;
    mIsEmptyWorld = isEmptyWorld;
    refresh();
}

void RenderingWorkspaceStatus::refreshDraft()
{
    if (isHidden() == true || mWorkspaceOrNull.isNull() == true)
    {
        return;
    }
    // Only edits and entry into the layout need to hash the draft. Camera motion never does.
    const RenderGraphDocument& document = mWorkspaceOrNull->GetDocument();
    mIsDirty = document.IsDirty();
    mDraftIdentity =
        ComputeRenderGraphBuildIdentity(document, mWorkspaceOrNull->GetConfiguration(), RenderGraphSource::Draft);
    refresh();
}

void RenderingWorkspaceStatus::refresh()
{
    if (isHidden() == true || mWorkspaceOrNull.isNull() == true)
    {
        return;
    }
    using graphics::renderer::RenderGraphCandidateState;
    RendererWorkspace& workspace = *mWorkspaceOrNull;
    const RenderGraphPreview& preview = *mWorkspaceOrNull->GetPreviewOrNull();
    const graphics::renderer::RenderGraphActivationReport report = preview.GetReport();
    const bool hasFrame = mIsShowingBuiltInView == false && mFrame.Generation != 0;
    const QString lighting = hasFrame == true ? DescribeLightingOverride(mFrame.LightingSource) : QString{};
    QString state;
    if (workspace.IsBuildPending() == true)
    {
        state = QStringLiteral("Building…");
    }
    else if (workspace.GetRenderProblem().isEmpty() == false)
    {
        state = QStringLiteral("Preview failed · see Error List");
    }
    else if (mIsShowingBuiltInView == true)
    {
        state = mIsEmptyWorld == true ? QStringLiteral("Add an object to preview") : QStringLiteral("Debug view");
    }
    else if (report.Candidate == RenderGraphCandidateState::Preparing ||
             report.Candidate == RenderGraphCandidateState::NeedsUpdate ||
             (report.ActiveGeneration != 0 && report.ActiveGeneration != mFrame.Generation))
    {
        state = QStringLiteral("Preparing preview…");
    }
    else if ((mIsDirty == true || (hasFrame == true && workspace.IsBuiltIn() == false)) &&
             mDraftIdentity != mFrame.InputIdentity)
    {
        state = QStringLiteral("Graph changes await preview");
    }
    else if (preview.IsAttached() == false)
    {
        state = QStringLiteral("Open a World to preview");
    }
    else if (hasFrame == false)
    {
        state = QStringLiteral("Use Build & Preview");
    }
    else
    {
        state = lighting.isEmpty() == true ? QStringLiteral("Presented") : QStringLiteral("Graph lighting bypassed");
    }
    const QString draft = QStringLiteral("%1 r%2 · %3")
                              .arg(mIsDirty == true ? QStringLiteral("Unsaved") : QStringLiteral("Saved"))
                              .arg(workspace.GetDocument().GetRevision())
                              .arg(state);
    QString origin = QStringLiteral("No graph frame presented");
    if (hasFrame == true)
    {
        QString graph = mFrame.Graph;
        if (mFrame.ProjectGraphPath.isEmpty() == false)
        {
            graph = GetProjectGraphLabel(mFrame.ProjectGraphPath);
        }
        else if (mFrame.InputIdentity.isEmpty() == true)
        {
            graph = QFileInfo(graph).fileName();
        }
        if (mFrame.InputIdentity.isEmpty() == false)
        {
            graph += QStringLiteral(" / %1 r%2").arg(mFrame.Configuration).arg(mFrame.SourceRevision);
        }
        origin = QStringLiteral("Showing G%1 · World r%2 · %3 · %4")
                     .arg(mFrame.Generation)
                     .arg(mFrame.WorldRevision)
                     .arg(mFrame.Output, graph);
    }
    if (hasFrame == true && mFrame.TargetChoice.isEmpty() == false)
    {
        origin.prepend(mFrame.TargetChoice + QStringLiteral(" · "));
    }
    if (lighting.isEmpty() == false)
    {
        origin.prepend(lighting + QStringLiteral(" · "));
    }
    const QString caption = draft + QLatin1Char('\n') + origin;
    if (text() != caption)
    {
        setText(caption);
        QString details = caption;
        if (hasFrame == true && mFrame.ProjectGraphPath.isEmpty() == false)
        {
            details += QLatin1Char('\n') + mFrame.ProjectGraphPath;
        }
        setToolTip(QStringLiteral("<p>%1</p>")
                       .arg(details.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
    }
}
} // namespace ludus::editor
