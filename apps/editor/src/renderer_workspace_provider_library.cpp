// Algorithm Library (#3695): list the query providers a pass can bind, bind or copy one through the package draft
// and explain rejected choices. The tool window and the modal chooser share these document operations with
// Properties and Details. See docs/development/render-graph-ray-passes.md#use-the-algorithm-library.
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_provider_library_window.h"

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// The CLI's captured-draft limit (ludus_tools.shader_context.MAX_DRAFT_INPUT_BYTES).
constexpr isize MAX_PROVIDER_DRAFT_BYTES = LUDUS_EDITOR_SHADER_CONTEXT_INPUT_BYTES;
constexpr isize BYTES_PER_MEBIBYTE = isize{1024} * 1024;
constexpr int32 CHOOSER_WIDTH = 860;
constexpr int32 CHOOSER_HEIGHT = 640;
} // namespace

void RendererWorkspace::SetProviderLibraryWindow(RenderGraphProviderLibraryWindow* windowOrNull)
{
    mProviderLibraryWindow = windowOrNull;
    if (windowOrNull == nullptr)
    {
        return;
    }
    windowOrNull->Attach(*this, *this);
    connect(this,
            &RendererWorkspace::DocumentChanged,
            windowOrNull,
            &RenderGraphProviderLibraryWindow::MarkDraftChanged);
    connect(this,
            &RendererWorkspace::RenderProblemChanged,
            windowOrNull,
            &RenderGraphProviderLibraryWindow::RefreshPreviewState);
}

bool RendererWorkspace::CaptureProviderRequest(const QString& draftDirectory,
                                               RenderGraphJobRequest& outRequest,
                                               QString& outReason)
{
    const QString manifest = manifestFile();
    if (mDocument.IsLoaded() == false || mProjectRoot.isEmpty() == true)
    {
        outReason = QStringLiteral("Open a render graph of a project, then Refresh.");
        return false;
    }
    if (mDocument.GetFiles().contains(manifest) == false)
    {
        outReason =
            QStringLiteral("The package has no build manifest '%1'. Restore it in Source, then Refresh.").arg(manifest);
        return false;
    }
    QJsonObject files;
    for (const QString& file : mDocument.GetFiles())
    {
        files.insert(file, QString::fromLatin1(mDocument.GetDraft(file).toBase64()));
    }
    RenderGraphJobRequest request;
    request.StandardInput = QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("files"), files}})
                                .toJson(QJsonDocument::Compact);
    if (request.StandardInput.size() > MAX_PROVIDER_DRAFT_BYTES)
    {
        outReason = QStringLiteral("The package draft is larger than the %1 MiB the provider list can read. Remove "
                                   "unused shaders from the canvas menu, then Refresh.")
                        .arg(MAX_PROVIDER_DRAFT_BYTES / BYTES_PER_MEBIBYTE);
        return false;
    }
    request.Action = QStringLiteral("providers");
    request.ProjectEpoch = mEpoch;
    request.Revision = mDocument.GetRevision();
    request.DraftRevision = request.Revision;
    request.Arguments = {QDir(draftDirectory).filePath(manifest),
                         QStringLiteral("--root"),
                         draftDirectory,
                         QStringLiteral("--draft-stdin")};
    const QString build = buildDirectory();
    if (build.isEmpty() == false && QFileInfo(build).isDir() == true)
    {
        request.Arguments += {QStringLiteral("--build-directory"), build};
    }
    if (mBuildSettings.ShouldOverrideTools == true)
    {
        request.Arguments += {QStringLiteral("--helper"), mBuildSettings.Tools.Helper};
    }
    else
    {
        appendShaderToolArguments(request.Arguments);
    }
    outRequest = Move(request);
    return true;
}

ToolingPaths RendererWorkspace::GetProviderTooling() const
{
    return mTooling;
}

uint64 RendererWorkspace::GetProviderDraftRevision() const
{
    return mDocument.GetRevision();
}

RenderGraphNodeSelection RendererWorkspace::GetProviderCaller() const
{
    return UsesRayLaunch(selectedNode()) == true
               ? RenderGraphNodeSelection{mSelectedFile, mSelectedConfiguration, mSelectedNode}
               : RenderGraphNodeSelection{};
}

QStringList RendererWorkspace::GetProviderPackageFiles() const
{
    return mDocument.GetFiles();
}

QByteArray RendererWorkspace::GetProviderSource(const QString& file) const
{
    return mDocument.GetFiles().contains(file) == true ? mDocument.GetDraft(file) : QByteArray{};
}

QString RendererWorkspace::DescribeProviderPreview() const
{
    const RenderGraphPreviewIdentity shown = GetPresentedPreview();
    const QString drawing = shown.Generation == 0
                                ? QString()
                                : QStringLiteral("Drawing generation %1%2.")
                                      .arg(shown.Generation)
                                      .arg(shown.SourceRevision == 0 ? QString()
                                                                     : QStringLiteral(" (%1, draft revision %2)")
                                                                           .arg(shown.Configuration)
                                                                           .arg(shown.SourceRevision));
    const QString candidate = mBuildProblem.isEmpty() == true
                                  ? QString()
                                  : QStringLiteral("The latest candidate did not replace it: %1").arg(mBuildProblem);
    return QStringList{drawing, candidate}.join(QLatin1Char(' ')).trimmed();
}

QStringList RendererWorkspace::ListProviderRemovals(const RenderGraphNodeSelection& caller,
                                                    const QueryProviderChoice& choice) const
{
    return mDocument.ListProviderBindingRemovals(caller, choice);
}

bool RendererWorkspace::finishProviderEdit(RenderGraphDocumentStatus status, const QString& reason)
{
    if (status != RenderGraphDocumentStatus::Ok)
    {
        // The library shows reason; Details and the status line repeat it for a chooser opened from them.
        mStatus->setText(reason);
        Q_EMIT NodeOperationFailed(reason);
        return false;
    }
    documentEdited(status);
    return true;
}

bool RendererWorkspace::BindProvider(const RenderGraphNodeSelection& caller,
                                     const QueryProviderChoice& choice,
                                     QString& outReason)
{
    const RenderGraphDocumentStatus status = mDocument.BindQueryProvider(caller, choice, outReason);
    return finishProviderEdit(status, outReason);
}

bool RendererWorkspace::CreateProviderDraft(const QueryProviderDraft& draft,
                                            const RenderGraphNodeSelection& caller,
                                            QString& outReason)
{
    const RenderGraphDocumentStatus status = mDocument.CreateQueryProviderDraft(draft, caller, outReason);
    return finishProviderEdit(status, outReason);
}

bool RendererWorkspace::SetProviderDefault(const QString& slot, const QString& provider, QString& outReason)
{
    const RenderGraphDocumentStatus status = mDocument.SetQuerySlotDefault(slot, provider, outReason);
    return finishProviderEdit(status, outReason);
}

bool RendererWorkspace::OpenProviderSource(const QString& file, QString& outReason)
{
    if (mDocument.GetFiles().contains(file) == false)
    {
        outReason = QStringLiteral("%1 is not a file of this package. Refresh the Algorithm Library.").arg(file);
        return false;
    }
    openSourceLine(file, 1);
    return true;
}

bool RendererWorkspace::ShowProviderCaller(const RenderGraphNodeSelection& caller, QString& outReason)
{
    if (SelectNode(caller.File, caller.Configuration, caller.Node) == false)
    {
        outReason = QStringLiteral("%1 / %2 is no longer in the draft. Refresh the Algorithm Library.")
                        .arg(caller.Configuration, caller.Node);
        return false;
    }
    if (mShaderCodeArea.isNull() == false)
    {
        Q_EMIT GraphWorkspaceRequested();
    }
    FocusActiveView();
    return true;
}

void RendererWorkspace::ChooseQueryProvider(QWidget* parentOrNull)
{
    const RenderGraphNodeSelection caller = GetProviderCaller();
    if (caller.Node.isEmpty() == true || CanCreateSubgraph() == false)
    {
        mStatus->setText(QStringLiteral("Select one scene ray pass, then choose its query provider."));
        return;
    }
    QWidget* surface = parentOrNull != nullptr ? parentOrNull : this;
    QDialog* detailsOrNull = qobject_cast<QDialog*>(surface->window());
    // Applying a binding rebuilds the Details controls while the chooser is still open.
    QDialog dialog(surface->window());
    dialog.setObjectName(QStringLiteral("renderGraphProviderChooser"));
    dialog.setWindowTitle(QStringLiteral("Algorithm Library — %1 / %2").arg(caller.Configuration, caller.Node));
    QVBoxLayout layout(&dialog);
    RenderGraphProviderLibraryWindow* library = new RenderGraphProviderLibraryWindow(&dialog);
    library->Attach(*this, *this);
    library->SetCaller(caller);
    layout.addWidget(library);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout.addWidget(buttons);
    connect(this, &RendererWorkspace::DocumentChanged, library, &RenderGraphProviderLibraryWindow::MarkDraftChanged);
    connect(this,
            &RendererWorkspace::RenderProblemChanged,
            library,
            &RenderGraphProviderLibraryWindow::RefreshPreviewState);
    connect(library, &RenderGraphProviderLibraryWindow::NavigationStarted, &dialog, [&dialog, detailsOrNull]() {
        // The source or canvas behind both modal surfaces is what the author asked to see.
        dialog.accept();
        if (detailsOrNull != nullptr)
        {
            detailsOrNull->accept();
        }
    });
    dialog.resize(CHOOSER_WIDTH, CHOOSER_HEIGHT);
    static_cast<void>(dialog.exec());
}

void RendererWorkspace::addProviderActions(QMenu& inoutMenu, const QJsonObject& node)
{
    if (UsesRayLaunch(node) == false)
    {
        return;
    }
    QAction* choose = inoutMenu.addAction(QStringLiteral("Choose Query Provider..."));
    choose->setObjectName(QStringLiteral("renderGraphChooseProviderAction"));
    choose->setEnabled(CanCreateSubgraph());
    choose->setToolTip(QStringLiteral("Find a compatible query provider in this project or the SDK, bind it or copy it "
                                      "into the project. Undo restores the previous choice."));
    connect(choose, &QAction::triggered, this, [this]() { ChooseQueryProvider(); });
}

bool RendererWorkspace::ShowInProviderLibrary(const QString& file)
{
    if (mProviderLibraryWindow.isNull() == true || mDocument.GetFiles().contains(file) == false)
    {
        return false;
    }
    return mProviderLibraryWindow->RevealSource(file);
}
} // namespace ludus::editor
