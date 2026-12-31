#include "internal/profiling_panel.h"
#include "design_tokens.h"
#include "internal/flow_layout.h"
#include "internal/gpu_recording_dialog.h"
#include "internal/panel_layout.h"

#include <algorithm>

#include <QAction>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QToolBar>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Characters of the Record choice's widest item ("Both") the choice keeps room for, so it is not as wide as its row.
constexpr int MODE_MINIMUM_CONTENTS_LENGTH = 6;
/// Characters a section needs to read comfortably: the label column, a field, and the text of its longest row.
constexpr int SECTION_MINIMUM_CHARACTERS = 44;
/// Characters a section is given when the dock opens, so the help text wraps to a few lines.
constexpr int SECTION_PREFERRED_CHARACTERS = 72;
/// Lines of text high the panel asks a dock to be. The recording state, its buttons and the capture controls fit; the
/// reference text below them scrolls into view, so the dock leaves the World above it its room.
constexpr int PREFERRED_HEIGHT_LINES = 20;
} // namespace

ProfilingPanel::ProfilingPanel(RenderPreview* preview, QAction* recordAction, QWidget* parentOrNull)
    : QWidget(parentOrNull), mController(preview, this), mRecordAction(recordAction), mMode(new QComboBox(this)),
      mDestination(new QLineEdit(this)), mTarget(new WrappingLabel(QString(), this)),
      mStatus(new WrappingLabel(QString(), this)), mRetry(new QPushButton(QStringLiteral("Retry Save..."), this)),
      mDiscard(new QPushButton(QStringLiteral("Discard Unsaved Recording"), this)),
      mReveal(new QPushButton(QStringLiteral("Reveal Last Trace"), this)),
      mCapturePanel(new GraphicsCapturePanel(preview, this))
{
    LUDUS_REQUIRE(recordAction != nullptr);
    setObjectName(QStringLiteral("profilingPanel"));
    mMode->setObjectName(QStringLiteral("profilingMode"));
    mMode->addItems({QStringLiteral("CPU"), QStringLiteral("GPU"), QStringLiteral("Both")});
    mDestination->setObjectName(QStringLiteral("profilingDestination"));
    mDestination->setPlaceholderText(QStringLiteral("Automatic: project out/profiling/<unique-id>.json"));
    mStatus->setObjectName(QStringLiteral("profilingStatus"));
    mTarget->setObjectName(QStringLiteral("profilingTarget"));
    mReveal->setObjectName(QStringLiteral("profilingReveal"));
    mReveal->setToolTip(QStringLiteral("Available after a recording has been saved successfully."));
    mDestination->setToolTip(QStringLiteral("Where the Perfetto JSON file is saved. Leave empty to save it under the "
                                            "project's out/profiling/ with a unique name."));
    ConfigureChoice(*mMode, MODE_MINIMUM_CONTENTS_LENGTH);
    // Three short choices do not need the row's width.
    mMode->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);

    // The panel scrolls rather than squeeze its rows: a dock shorter than the panel's text shows a scroll bar, and a
    // dock taller than it shows the panel at its own height. Without the scroll area the rows were laid out over one
    // another whenever the dock was shorter than its wrapped text.
    QVBoxLayout* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    QScrollArea* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("profilingScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    QWidget* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("profilingContent"));
    scroll->setWidget(content);
    // A bottom dock is wide and short: the recording controls and the frame capture sit side by side while each has
    // room to read, and stack when the dock is narrow.
    SectionColumns* sections =
        new SectionColumns(content, design::SPACING_MEDIUM, SECTION_MINIMUM_CHARACTERS, SECTION_PREFERRED_CHARACTERS);
    sections->setContentsMargins(design::SPACING_MEDIUM,
                                 design::SPACING_MEDIUM,
                                 design::SPACING_MEDIUM,
                                 design::SPACING_MEDIUM);
    QGroupBox* recording = new QGroupBox(QStringLiteral("Recording"), content);
    recording->setObjectName(QStringLiteral("profilingRecordGroup"));
    QVBoxLayout* layout = new QVBoxLayout(recording);
    layout->setSpacing(design::SPACING_SMALL);
    QToolBar* toolbar = new QToolBar(recording);
    toolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    toolbar->addAction(recordAction);
    layout->addWidget(toolbar);
    QFormLayout* fields = new QFormLayout;
    ConfigureForm(*fields);
    fields->addRow(QStringLiteral("Record"), mMode);
    fields->addRow(QStringLiteral("Output file"), mDestination);
    fields->addRow(QStringLiteral("Target"), mTarget);
    layout->addLayout(fields);
    layout->addWidget(mStatus);
    QPushButton* viewer = new QPushButton(QStringLiteral("Open Perfetto"), recording);
    viewer->setToolTip(
        QStringLiteral("Open Perfetto, then load the saved JSON file. No file is uploaded automatically."));
    // The buttons keep their own widths in one row while they fit, and wrap into rows when they do not.
    FlowLayout* buttons = new FlowLayout(nullptr, design::SPACING_SMALL);
    buttons->SetKeepsNaturalWidths(true);
    buttons->addWidget(mRetry);
    buttons->addWidget(mDiscard);
    buttons->addWidget(mReveal);
    QPushButton* inspect = new QPushButton(QStringLiteral("Inspect GPU costs…"), recording);
    inspect->setObjectName(QStringLiteral("inspectGpuCosts"));
    inspect->setToolTip(QStringLiteral("Pin the last saved trace or open a previous Editor recording."));
    buttons->addWidget(inspect);
    buttons->addWidget(viewer);
    connect(inspect, &QPushButton::clicked, this, [this]() {
        GpuRecordingDialog* dialog = new GpuRecordingDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog->GetCaptureButton(), &QPushButton::clicked, this, [this, dialog]() {
            dialog->showMinimized();
            window()->activateWindow();
            mCapturePanel->FocusTarget();
        });
        const QString last = mController.GetLastPath();
        if (last.isEmpty() == false)
        {
            dialog->Load(last);
        }
        dialog->show();
    });
    layout->addLayout(buttons);
    WrappingLabel* explanation =
        new WrappingLabel(QStringLiteral("CPU: editor process scopes. GPU: scene viewport device duration, or the "
                                         "game's own passes while it plays in the viewport. "
                                         "GPU counters are attributed to submission, not aligned execution "
                                         "slices. Recordings stop automatically after 30 seconds."),
                          recording);
    explanation->setObjectName(QStringLiteral("profilingHelp"));
    explanation->setProperty("visualRole", QStringLiteral("secondary"));
    layout->addWidget(explanation);
    layout->addStretch();
    QGroupBox* capture = new QGroupBox(QStringLiteral("Frame capture"), content);
    capture->setObjectName(QStringLiteral("graphicsCaptureGroup"));
    QVBoxLayout* captureLayout = new QVBoxLayout(capture);
    captureLayout->addWidget(mCapturePanel);
    captureLayout->addStretch();
    sections->addWidget(recording);
    sections->addWidget(capture);
    connect(recordAction, &QAction::triggered, this, &ProfilingPanel::toggleRecording);
    connect(&mController, &ProfilingController::Changed, this, &ProfilingPanel::refresh);
    // A vendor capture and a Perfetto recording exclude one another on the same target.
    connect(&mCapturePanel->GetController(), &GraphicsCaptureController::Changed, this, &ProfilingPanel::refresh);
    connect(mRetry, &QPushButton::clicked, this, [this]() {
        const QString destination = QFileDialog::getSaveFileName(this,
                                                                 QStringLiteral("Save Perfetto Recording"),
                                                                 mProjectRoot,
                                                                 QStringLiteral("Perfetto JSON (*.json)"));
        static_cast<void>(mController.RetrySave(destination));
    });
    connect(mDiscard, &QPushButton::clicked, &mController, &ProfilingController::Discard);
    connect(mReveal, &QPushButton::clicked, this, [this]() {
        static_cast<void>(
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(mController.GetLastPath()).absolutePath())));
    });
    connect(viewer, &QPushButton::clicked, this, []() {
        static_cast<void>(QDesktopServices::openUrl(QUrl(QStringLiteral("https://ui.perfetto.dev"))));
    });
    refresh();
}

QSize ProfilingPanel::sizeHint() const
{
    const QSize wanted = QWidget::sizeHint();
    return {wanted.width(), std::min(wanted.height(), PREFERRED_HEIGHT_LINES * fontMetrics().lineSpacing())};
}

void ProfilingPanel::SetProjectRoot(const QString& root)
{
    mProjectRoot = root;
    mCapturePanel->GetController().SetProjectRoot(root);
}
ProfilingController& ProfilingPanel::GetController() noexcept
{
    return mController;
}
GraphicsCapturePanel& ProfilingPanel::GetCapturePanel() noexcept
{
    return *mCapturePanel;
}

void ProfilingPanel::toggleRecording()
{
    if (mController.GetState() == ProfilingState::Recording)
    {
        mController.Stop();
        return;
    }
    if (mCapturePanel->GetController().IsBusy() == true)
    {
        refresh();
        return;
    }
    QString destination = mDestination->text().trimmed();
    if (destination.isEmpty() == true)
    {
        const QString root = mProjectRoot.isEmpty() == true ? QDir::currentPath() : mProjectRoot;
        destination = QDir(root).filePath(
            QStringLiteral("out/profiling/%1.json").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    }
    static_cast<void>(mController.Start(static_cast<ProfilingMode>(mMode->currentIndex()), destination));
    refresh();
}

void ProfilingPanel::refresh()
{
    const ProfilingState state = mController.GetState();
    const bool isRecording = state == ProfilingState::Recording;
    const bool isBusy = isRecording == true || state == ProfilingState::Finalizing;
    const QSignalBlocker blocker(mRecordAction);
    mRecordAction->setText(isRecording == true ? QStringLiteral("Stop Profiling") : QStringLiteral("Record Profiling"));
    mRecordAction->setIconText(isRecording == true ? QStringLiteral("Stop Profiling")
                                                   : QStringLiteral("Record Profiling"));
    mRecordAction->setChecked(isRecording);
    const bool isCapturing = mCapturePanel->GetController().IsBusy();
    mRecordAction->setEnabled(state != ProfilingState::Finalizing && mController.HasUnsavedSnapshot() == false &&
                              (isCapturing == false || isRecording == true));
    mCapturePanel->GetController().SetBusyReason(
        isBusy == true ? QStringLiteral("A profiling recording is in progress. Stop it, then Capture.") : QString());
    mMode->setEnabled(isBusy == false);
    mDestination->setEnabled(isBusy == false);
    if (isCapturing == true && isBusy == false)
    {
        mStatus->setText(QStringLiteral("A frame capture is in progress. Record after it finishes or is cancelled."));
    }
    else
    {
        mStatus->setText(mController.GetStatus().isEmpty() == true
                             ? QStringLiteral("Ready. Choose CPU, GPU or Both, then select Record Profiling.")
                             : mController.GetStatus());
    }
    mTarget->setText(mController.GetTargetDescription());
    mRetry->setEnabled(mController.HasUnsavedSnapshot());
    mDiscard->setEnabled(state == ProfilingState::Failed);
    mReveal->setEnabled(mController.GetLastPath().isEmpty() == false);
}
} // namespace ludus::editor
