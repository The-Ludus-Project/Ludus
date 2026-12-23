#include "internal/code_editor_area.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/editor_icons.h"
#include "internal/error_list.h"
#include "internal/main_window.h"
#include "internal/render_callback_panel.h"

#include <QDockWidget>
#include <QFileInfo>
#include <QSizePolicy>

namespace ludus::editor
{
namespace
{
/// Fits the name, type, value and owner of a row.
constexpr int LOGIC_DOCK_WIDTH = 460;
/// A narrower window keeps its document readable instead.
constexpr int WINDOW_WIDTHS_FOR_WIDE_DOCK = 3;
} // namespace

void MainWindow::setupRenderCallbacks()
{
    mRenderCallbacksDockOrNull = new QDockWidget(QStringLiteral("Logic"), this);
    mRenderCallbacksDockOrNull->setObjectName(QStringLiteral("renderCallbacksDock"));
    mRenderCallbacksDockOrNull->setWindowIcon(GetEditorIcon(EditorIcon::Code));
    mRenderCallbacksOrNull = new RenderCallbackPanel(mRenderCallbacksDockOrNull);
    mRenderCallbacksOrNull->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Ignored);
    mRenderCallbacksDockOrNull->setWidget(mRenderCallbacksOrNull);
    addDockWidget(Qt::RightDockWidgetArea, mRenderCallbacksDockOrNull);
    mRenderCallbacksDockOrNull->hide();
    mCodeArea->SetGeneratedSourceResolver(mRenderCallbacksOrNull);
    connect(mRenderCallbacksOrNull,
            &RenderCallbackPanel::BuildRequested,
            this,
            [this](const RenderCallbackTarget& target) { buildRenderCallbacks(target); });
    connect(mRenderCallbacksOrNull, &RenderCallbackPanel::BuildCancelRequested, Controller_, &EditorController::Stop);
    connect(mRenderCallbacksOrNull, &RenderCallbackPanel::ProjectSetupRequested, this, &MainWindow::OnSetupProject);
    connect(mRenderCallbacksOrNull, &RenderCallbackPanel::ProjectSettingsRequested, this, [this]() {
        static_cast<void>(mDocuments->OpenDocument(ProjectSettings_));
    });
    connect(mRenderCallbacksOrNull,
            &RenderCallbackPanel::SourceRequested,
            this,
            [this](const QString& path, foundation::int32 line) { openCodeFile(path, false, line, 1); });
    connect(mRenderCallbacksOrNull, &RenderCallbackPanel::ProblemsChanged, this, [this]() {
        mErrorList->ReplaceEntries(ErrorListProducer::RenderCallback, mRenderCallbacksOrNull->GetEntries());
    });
    connect(Controller_,
            &EditorController::RenderCallbackBuildFinished,
            mRenderCallbacksOrNull,
            &RenderCallbackPanel::ShowBuildFinished);
}

void MainWindow::buildRenderCallbacks(const RenderCallbackTarget& target)
{
    mCodeArea->SaveAllCodeBuffers();
    if (mCodeArea->HasDirtyBuffers() == true)
    {
        RenderCallbackBuildResult result;
        result.Code = ResultCode::Conflict;
        result.Message = QStringLiteral("An open source could not be saved. Resolve the message in its Code tab, then "
                                        "choose Build & Apply again.");
        mRenderCallbacksOrNull->ShowBuildFinished(result);
        return;
    }
    mRenderCallbacksOrNull->ShowBuildStarted();
    Controller_->BuildRenderCallbacks(target);
}

void MainWindow::renderRenderCallbacks()
{
    if (mRenderCallbacksOrNull == nullptr)
    {
        return;
    }
    const WorkspaceState& state = Controller_->State();
    const bool isLoaded = state.Document == DocumentState::ProjectLoaded;
    mRenderCallbacksOrNull->SetProject(isLoaded == true ? QFileInfo(state.DescriptorPath).absolutePath() : QString(),
                                       isLoaded == true ? state.Saved.Preset : QString(),
                                       Controller_->Tooling());
    mRenderCallbacksOrNull->SetBuildBlocker(
        Controller_->CanBuildRenderCallbacks() == true
            ? QString()
            : QStringLiteral("Wait for the running build or play session, or stop it."));
}

void MainWindow::showRenderCallbacks()
{
    if (mRenderCallbacksDockOrNull->isHidden() == true && mRenderCallbacksDockOrNull->isFloating() == false)
    {
        tabifyDockWidget(mPropertiesDock, mRenderCallbacksDockOrNull);
    }
    showToolWindow(mRenderCallbacksDockOrNull);
    if (mRenderCallbacksDockOrNull->isFloating() == false && mRenderCallbacksDockOrNull->width() < LOGIC_DOCK_WIDTH &&
        width() >= LOGIC_DOCK_WIDTH * WINDOW_WIDTHS_FOR_WIDE_DOCK)
    {
        resizeDocks({mRenderCallbacksDockOrNull}, {LOGIC_DOCK_WIDTH}, Qt::Horizontal);
    }
}
} // namespace ludus::editor
