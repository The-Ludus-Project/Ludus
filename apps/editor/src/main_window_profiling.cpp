#include "internal/controller.h"
#include "internal/editor_commands.h"
#include "internal/editor_icons.h"
#include "internal/main_window.h"
#include "internal/profiling_panel.h"
#include "internal/world_workspace.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/play_viewport_source.h"
#endif

#include <QAction>
#include <QDockWidget>
#include <QStatusBar>

namespace ludus::editor
{
void MainWindow::setupProfiling()
{
    mProfilingDock->setObjectName(QStringLiteral("profilingDock"));
    mProfilingDock->setWindowIcon(GetEditorIcon(EditorIcon::Profiling));
    mProfilingPanel = new ProfilingPanel(&World_->GetRenderPreview(), mRecordProfileAction, mProfilingDock);
    mProfilingDock->setWidget(mProfilingPanel);
    addDockWidget(Qt::BottomDockWidgetArea, mProfilingDock);
    tabifyDockWidget(TimingDock_, mProfilingDock);
    mProfilingDock->hide();
    // Follow the same visible World source as the renderer. An in-flight recording
    // retains its source; the completion notification retries the binding afterward.
    const auto updatePreview = [this]() {
        static_cast<void>(mProfilingPanel->GetController().SetPreviewSource(&World_->GetRenderPreview()));
    };
    connect(World_, &WorldWorkspace::RenderPreviewChanged, mProfilingPanel, updatePreview);
    connect(&mProfilingPanel->GetController(), &ProfilingController::Changed, World_, updatePreview);
    // Frame captures follow the same viewport; an armed or active capture keeps its own, and
    // records the World it was requested for.
    GraphicsCaptureController& capture = mProfilingPanel->GetCapturePanel().GetController();
    const auto updateCapturePreview = [this, &capture]() {
        static_cast<void>(capture.SetPreviewSource(&World_->GetRenderPreview()));
        capture.SetWorldIdentity(World_->Path());
    };
    connect(World_, &WorldWorkspace::RenderPreviewChanged, mProfilingPanel, updateCapturePreview);
    connect(World_, &WorldWorkspace::DocumentChanged, mProfilingPanel, updateCapturePreview);
    connect(&capture, &GraphicsCaptureController::Changed, World_, updateCapturePreview);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // GPU recordings target the game while one plays in the World viewport; an active
    // recording keeps its game, and the completion notification retries the binding.
    const auto updateHosted = [this]() {
        PlayViewportSource* playOrNull = World_->GetPlaySourceOrNull();
        static_cast<void>(mProfilingPanel->GetController().SetHostedTarget(playOrNull, playOrNull));
    };
    connect(World_, &WorldWorkspace::PlayInViewportChanged, mProfilingPanel, updateHosted);
    connect(&mProfilingPanel->GetController(), &ProfilingController::Changed, World_, updateHosted);
    // The capture target list names the game by its process and Play session, so a replacement
    // game is a new target; a capture pending for the old one ends without being redirected.
    const auto updateCaptureHosted = [this, &capture]() { capture.SetHostedTarget(World_->GetPlaySourceOrNull(), {}); };
    connect(World_, &WorldWorkspace::PlayInViewportChanged, mProfilingPanel, updateCaptureHosted);
#endif
    // The standalone fallback plays the starting World in its own window with a capture request; the
    // Play job's end tells the capture to read the player's manifest.
    connect(&capture, &GraphicsCaptureController::StandaloneCaptureRequested, this, [this](const QString& directory) {
        captureStandalone(directory);
    });
    connect(&capture, &GraphicsCaptureController::StandaloneCaptureCancelRequested, this, [this]() { stopRun(); });
    const auto updateStandalone = [this, &capture]() {
        capture.SetStandaloneAvailability(canPlayBuiltInWorld(),
                                          QStringLiteral("Open a project, finish the active job and save Project "
                                                         "settings. The built-in first-person player runs on macOS."));
        if (mStandaloneCaptureJob != 0 && Controller_->State().ActiveJob != mStandaloneCaptureJob)
        {
            endStandaloneCapture({});
        }
    };
    connect(Controller_, &EditorController::StateChanged, this, updateStandalone);
    updateStandalone();
    // Play starts games with Metal's capture layer when the Frame capture group asks for it.
    Controller_->SetHostedCaptureLayer(GraphicsCaptureController::IsHostedCaptureLayerEnabled());
    connect(&capture, &GraphicsCaptureController::HostedCaptureLayerChanged, Controller_, [this](bool isEnabled) {
        Controller_->SetHostedCaptureLayer(isEnabled);
    });
    connect(mCaptureFrameAction, &QAction::triggered, this, [this]() {
        showToolWindow(mProfilingDock);
        mProfilingPanel->GetCapturePanel().TriggerCapture();
    });

    // Keep recording controls independent of the dock layout so the measured viewport keeps its size.
    ProfilingController& profiling = mProfilingPanel->GetController();
    const auto showRecordingFailure = [this, &profiling]() {
        constexpr foundation::int32 FAILURE_MESSAGE_MILLISECONDS = 8000;
        statusBar()->showMessage(profiling.GetStatus(), FAILURE_MESSAGE_MILLISECONDS);
    };
    // The panel handles the shared action first. A rejected start can leave the controller in its prior state.
    connect(mRecordProfileAction, &QAction::triggered, this, [&profiling, showRecordingFailure]() {
        const ProfilingState state = profiling.GetState();
        if (state != ProfilingState::Recording && state != ProfilingState::Finalizing)
        {
            showRecordingFailure();
        }
    });
    connect(&profiling,
            &ProfilingController::Changed,
            this,
            [&profiling, showRecordingFailure, previousState = profiling.GetState()]() mutable {
                const ProfilingState state = profiling.GetState();
                if (state == ProfilingState::Failed && previousState != state)
                {
                    showRecordingFailure();
                }
                previousState = state;
            });
}
} // namespace ludus::editor
