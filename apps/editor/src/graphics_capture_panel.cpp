#include "internal/graphics_capture_panel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QUrl>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace rhi = graphics::rhi;
namespace
{
/// The file a viewer opens: a RenderDoc bundle holds one .rdc, a Metal trace is its own bundle.
[[nodiscard]] QString GetViewerPath(const QString& artifact)
{
    const QFileInfo info(artifact);
    if (info.isDir() == true && info.suffix() == QStringLiteral("renderdoc"))
    {
        const QStringList captures = QDir(artifact).entryList({QStringLiteral("*.rdc")}, QDir::Files, QDir::Name);
        return captures.size() == 1 ? QDir(artifact).filePath(captures.first()) : QString();
    }
    return info.exists() == true ? artifact : QString();
}
} // namespace

GraphicsCapturePanel::GraphicsCapturePanel(RenderPreview* preview, QWidget* parentOrNull)
    : QWidget(parentOrNull), mController(preview, this), mTarget(new QComboBox(this)), mCapability(new QLabel(this)),
      mStatus(new QLabel(this)), mCapture(new QPushButton(QStringLiteral("Capture Frame"), this)),
      mCancel(new QPushButton(QStringLiteral("Cancel"), this)),
      mReveal(new QPushButton(QStringLiteral("Reveal Capture"), this)),
      mOpen(new QPushButton(QStringLiteral("Open in Viewer"), this)),
      mPlayCaptureLayer(new QCheckBox(QStringLiteral("Enable GPU capture in Play"), this))
{
    setObjectName(QStringLiteral("graphicsCapturePanel"));
    mTarget->setObjectName(QStringLiteral("graphicsCaptureTarget"));
    mCapability->setObjectName(QStringLiteral("graphicsCaptureCapability"));
    mCapability->setWordWrap(true);
    mStatus->setObjectName(QStringLiteral("graphicsCaptureStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mCapture->setObjectName(QStringLiteral("graphicsCaptureButton"));
    mCancel->setObjectName(QStringLiteral("graphicsCaptureCancel"));
    mReveal->setObjectName(QStringLiteral("graphicsCaptureReveal"));
    mOpen->setObjectName(QStringLiteral("graphicsCaptureOpen"));
    mPlayCaptureLayer->setObjectName(QStringLiteral("graphicsCapturePlayLayer"));
    mPlayCaptureLayer->setToolTip(
        QStringLiteral("Start games played in the World viewport with Metal's capture layer "
                       "(MTL_CAPTURE_ENABLED=1), so the game playing in the viewport can be captured. "
                       "Takes effect the next time Play starts."));
    mReveal->setToolTip(QStringLiteral("Show the last completed capture and its manifest."));
    mOpen->setToolTip(
        QStringLiteral("Open the last completed capture in the application registered for it: Xcode for a "
                       ".gputrace, RenderDoc for an .rdc."));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QFormLayout* fields = new QFormLayout;
    fields->addRow(QStringLiteral("Capture target"), mTarget);
    fields->addRow(QStringLiteral("Capability"), mCapability);
    layout->addLayout(fields);
    QLabel* explanation = new QLabel(QStringLiteral("Captures one GPU frame of the target's own device for Xcode "
                                                    "or RenderDoc, into the project's out/captures/."),
                                     this);
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    layout->addWidget(mPlayCaptureLayer);
    layout->addWidget(mStatus);
    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->addWidget(mCapture);
    buttons->addWidget(mCancel);
    buttons->addWidget(mReveal);
    buttons->addWidget(mOpen);
    layout->addLayout(buttons);
    connect(&mController, &GraphicsCaptureController::Changed, this, &GraphicsCapturePanel::refresh);
    // activated fires for the current item too, so choosing a replaced target again selects it.
    connect(mTarget, &QComboBox::activated, this, [this](int index) {
        mIsUserSelection = true;
        selectIndex(index);
    });
    connect(mCapture, &QPushButton::clicked, this, &GraphicsCapturePanel::TriggerCapture);
    connect(mCancel, &QPushButton::clicked, &mController, &GraphicsCaptureController::Cancel);
    connect(mReveal, &QPushButton::clicked, this, [this]() {
        static_cast<void>(QDesktopServices::openUrl(QUrl::fromLocalFile(mController.GetLastResult().Directory)));
    });
    connect(mOpen, &QPushButton::clicked, this, [this]() { static_cast<void>(OpenLastCapture()); });
    connect(mPlayCaptureLayer,
            &QCheckBox::toggled,
            &mController,
            &GraphicsCaptureController::SetHostedCaptureLayerEnabled);
    refresh();
}

GraphicsCaptureController& GraphicsCapturePanel::GetController() noexcept
{
    return mController;
}

void GraphicsCapturePanel::TriggerCapture()
{
    mOpenStatus.clear();
    static_cast<void>(mController.Capture());
    refresh();
}

bool GraphicsCapturePanel::OpenLastCapture()
{
    const QString path = GetViewerPath(mController.GetLastResult().Artifact);
    if (path.isEmpty() == true)
    {
        mOpenStatus = QStringLiteral("The last capture is missing from %1. Capture again.")
                          .arg(QDir::toNativeSeparators(mController.GetLastResult().Directory));
    }
    else if (QDesktopServices::openUrl(QUrl::fromLocalFile(path)) == false)
    {
        mOpenStatus = QStringLiteral("No application opens %1. Install Xcode (Metal) or RenderDoc (Vulkan or D3D12), "
                                     "or open the file from the tool.")
                          .arg(QDir::toNativeSeparators(path));
    }
    else
    {
        mOpenStatus.clear();
    }
    refresh();
    return mOpenStatus.isEmpty() == true;
}

void GraphicsCapturePanel::selectIndex(int index)
{
    if (index >= 0 && index < mTargets.size())
    {
        mController.SelectTarget(mTargets[index]);
    }
}

void GraphicsCapturePanel::refresh()
{
    mTargets = mController.GetTargets();
    const GraphicsCaptureTargetOption& selected = mController.GetSelectedTarget();
    // Until the user picks a target, follow the current editor viewport. An explicit choice
    // is kept as chosen, so a replacement asks for a fresh selection.
    if (mIsUserSelection == false && mController.IsBusy() == false && mTargets.isEmpty() == false &&
        (selected.Role != mTargets.first().Role || selected.SurfaceGeneration != mTargets.first().SurfaceGeneration ||
         selected.IsAvailable != mTargets.first().IsAvailable))
    {
        const QSignalBlocker blocker(&mController);
        mController.SelectTarget(mTargets.first());
    }
    {
        const QSignalBlocker blocker(mTarget);
        mTarget->clear();
        int current = -1;
        for (int i = 0; i < mTargets.size(); ++i)
        {
            const GraphicsCaptureTargetOption& target = mTargets[i];
            mTarget->addItem(target.Label);
            mTarget->setItemData(i, target.IsAvailable == true ? target.Capability : target.Reason, Qt::ToolTipRole);
            if (target.Role == mController.GetSelectedTarget().Role)
            {
                current = i;
            }
        }
        mTarget->setCurrentIndex(current);
        mTarget->setEnabled(mController.IsBusy() == false);
    }
    const int index = mTarget->currentIndex();
    mCapability->setText(index >= 0 ? mTargets[index].Capability : QString());
    const QString problem = mController.GetSelectionProblem();
    const bool isBusy = mController.IsBusy();
    mCapture->setEnabled(isBusy == false && problem.isEmpty() == true);
    mCapture->setToolTip(problem.isEmpty() == true ? QStringLiteral("Capture the next frame of the selected target.")
                                                   : problem);
    mCancel->setEnabled(isBusy);
    mReveal->setEnabled(mController.GetLastResult().Directory.isEmpty() == false);
    mOpen->setEnabled(mController.GetLastResult().Artifact.isEmpty() == false);
    {
        const QSignalBlocker blocker(mPlayCaptureLayer);
        mPlayCaptureLayer->setChecked(GraphicsCaptureController::IsHostedCaptureLayerEnabled());
    }
    QString status = mController.GetStatus();
    if (isBusy == false && problem.isEmpty() == false)
    {
        status = problem;
    }
    if (mOpenStatus.isEmpty() == false)
    {
        status = mOpenStatus;
    }
    mStatus->setText(status.isEmpty() == true ? QStringLiteral("Ready to capture.") : status);
}
} // namespace ludus::editor
