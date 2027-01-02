#include "internal/virtual_camera.h"

#include <ludus/foundation/base/config.h>

#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
#    include "internal/tracker_controls.h"
#endif
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_raster_capture.h"
#include "internal/world_workspace.h"

#include <ludus/graphics/renderer/renderer.hpp>

#include <QDialog>
#include <QElapsedTimer>
#include <QEvent>
#include <QLabel>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using foundation::int32;
using foundation::uint64;
constexpr int32 SERVICE_INTERVAL_MS = 16;
constexpr int32 MONITOR_WIDTH = 640;
constexpr int32 MONITOR_HEIGHT = 360;
constexpr uint64 NANOSECONDS_PER_MICROSECOND = 1000;

class VirtualCameraWindow final : public QDialog
{
public:
    VirtualCameraWindow(PreviewViewport& inoutViewport,
                        RenderPreview& inoutPreview,
                        WorldWorkspace& inoutWorld,
                        RenderGraphPreview& inoutGraph)
        : QDialog(&inoutViewport), mPreview(&inoutPreview), mWorld(&inoutWorld), mGraph(&inoutGraph),
          mOverlay(&inoutViewport.GetObjectInteraction()), mPath(inoutWorld.Path())
    {
        setWindowTitle(QStringLiteral("Virtual Camera · Replay"));
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName(QStringLiteral("virtualCameraReplay"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        mImage = new QLabel(this);
        mImage->setObjectName(QStringLiteral("virtualCameraImage"));
        mImage->setAlignment(Qt::AlignCenter);
        mImage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        mImage->installEventFilter(this);
        layout->addWidget(mImage, 1);
        mStatus = new QLabel(this);
        mStatus->setWordWrap(true);
        mStatus->setTextFormat(Qt::PlainText);
        layout->addWidget(mStatus);
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mTracker = new TrackerControls(*this, inoutPreview, static_cast<uint64>(qHash(mPath)) | 1U);
        layout->addWidget(mTracker);
        connect(mTracker, &TrackerControls::PoseReady, this, [this]() {
            if (mTimer.isActive() == true && mTracker->IsTracking() == true)
            {
                service(true);
            }
        });
        QPushButton* restart = new QPushButton(QStringLiteral("Switch to replay from current view"), this);
#else
        QPushButton* restart = new QPushButton(QStringLiteral("Restart from current view"), this);
#endif
        layout->addWidget(restart, 0, Qt::AlignLeft);
        resize(MONITOR_WIDTH, MONITOR_HEIGHT + restart->sizeHint().height() + layout->spacing() * 2);
        connect(restart, &QPushButton::clicked, this, &VirtualCameraWindow::start);
        connect(&mTimer, &QTimer::timeout, this, [this]() { service(false); });
        connect(this, &QDialog::finished, this, [this]() { stop(); });
        connect(&inoutPreview, &RenderPreview::DeviceStopping, this, [this]() {
            stop();
            close();
        });
        connect(&inoutWorld, &WorldWorkspace::RenderTargetChanged, this, &QDialog::close);
        connect(&inoutWorld, &WorldWorkspace::RenderPreviewChanged, this, &QDialog::close);
        start();
    }

    ~VirtualCameraWindow() override
    {
        releaseCapture();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        // The controls can resize the image area without resizing the dialog.
        // Refit the last published frame even while tracking is paused.
        if (watched == mImage && event->type() == QEvent::Resize)
        {
            fitImage();
        }
        return QDialog::eventFilter(watched, event);
    }

private:
    void fitImage()
    {
        if (mPresented.isNull() == false && mImage->size().isEmpty() == false)
        {
            mImage->setPixmap(mPresented.scaled(mImage->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }

    void releaseCapture()
    {
        const bool hasOpenFrame = mCapture.HasOpenSubmission();
        mCapture.Release();
        if (hasOpenFrame == true && mPreview.isNull() == false)
        {
            mPreview->SetMonitorSubmissionOpen(false);
        }
    }

    void stop()
    {
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mTracker->Stop();
#endif
        mTimer.stop();
        releaseCapture();
        if (mOverlay.isNull() == false)
        {
            mOverlay->SetCameraFrustum({});
        }
    }

    void fail(const QString& error)
    {
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mTracker->Stop();
        mTracker->setEnabled(false);
        mImage->show();
        mStatus->show();
#endif
        mTimer.stop();
        releaseCapture();
        mStatus->setText(error +
                         QStringLiteral(" Check the World and raster graph, then restart from the current view."));
    }

    void start()
    {
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mTracker->Stop();
        mTracker->setEnabled(true);
        mImage->show();
        mStatus->show();
        setWindowTitle(QStringLiteral("Virtual Camera · Replay"));
#endif
        releaseCapture();
        if (mPreview.isNull() == true || mPreview->HasDevice() == false ||
            mReplay.Start(mPreview->GetVisibleCameraSample(), static_cast<uint64>(qHash(mPath)) | 1U) == false)
        {
            fail(QStringLiteral("A running World preview is required."));
            return;
        }
        mHasExtraction = false;
        mStatus->setText(QStringLiteral("Preparing the camera view…"));
        mClock.invalidate();
        mTimer.start(SERVICE_INTERVAL_MS);
        service(false);
    }

    bool prepareView(graphics::renderer::ViewDescription& outView, QString& outError)
    {
        foundation::math::Aabb3 boundsWorld;
        const bool hasBounds = mPreview->TryGetSceneBounds(boundsWorld);
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        if (mTracker->IsSelected() == true)
        {
            mPendingShot = mTracker->Sample();
            return PrepareCameraView(mPreview->Scene(),
                                     mExtent,
                                     mPendingShot,
                                     outView,
                                     outError,
                                     hasBounds == true ? &boundsWorld : nullptr);
        }
#endif
        const uint64 elapsedUs =
            mClock.isValid() == true ? static_cast<uint64>(mClock.nsecsElapsed()) / NANOSECONDS_PER_MICROSECOND : 0;
        return mReplay.Prepare(mPreview->Scene(),
                               mExtent,
                               elapsedUs,
                               outView,
                               outError,
                               hasBounds == true ? &boundsWorld : nullptr);
    }

    void advanceCapture(bool hasOpenFrame)
    {
        const ViewportRasterPhase phase = mCapture.Service();
        const bool isOpen = mCapture.HasOpenSubmission();
        if (hasOpenFrame != isOpen)
        {
            mPreview->SetMonitorSubmissionOpen(isOpen);
        }
        if (phase == ViewportRasterPhase::Failed)
        {
            fail(mCapture.GetError());
        }
        else if (phase == ViewportRasterPhase::Complete)
        {
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
            // Retire a pending readback after loss, revocation or a rebase.
            if (mPendingEpoch != mTracker->GetEpoch())
            {
                return;
            }
#endif
            if (mCapture.GetImage().isNull() == true)
            {
                fail(QStringLiteral("The camera graph returned no colour image."));
                return;
            }
            if (mClock.isValid() == false)
            {
                mClock.start();
            }
            mPresented = QPixmap::fromImage(mCapture.GetImage());
            fitImage();
            mOverlay->SetCameraFrustum(MakeCameraFrustum(mPendingView));
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
            if (mTracker->IsSelected() == true)
            {
                // The image holds no window chrome, gizmos or outlines.
                mTracker->ShowOnTracker(mCapture.GetImage(), mRevision);
                mTracker->Published(mPendingShot);
                return;
            }
#endif
            mStatus->setText(QStringLiteral("Synthetic replay · Orbit the World view to see the camera frustum."));
        }
    }

    void service(bool isPoseReady)
    {
        if (mWorld.isNull() == true || mPreview.isNull() == true || mGraph.isNull() == true ||
            mOverlay.isNull() == true || mWorld->Path() != mPath || &mWorld->GetRenderPreview() != mPreview.data() ||
            mPreview->HasDevice() == false)
        {
            stop();
            close();
            return;
        }
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mTracker->Refresh();
        if (mTracker->IsSelected() == true)
        {
            setWindowTitle(QStringLiteral("Virtual Camera · Session Camera"));
            mImage->setVisible(mTracker->IsShowingCode() == false);
            mStatus->hide();
        }
#endif
        // Only the producer holding an unfinished frame can resume it on the shared surface.
        const bool hasOpenFrame = mCapture.HasOpenSubmission();
        if (hasOpenFrame == false &&
            (mGraph->HasOpenSubmission() == true || mPreview->HasOpenViewportSubmission() == true ||
             mPreview->HasActiveGpuCapture() == true || mPreview->IsPausedForPlay() == true))
        {
            return;
        }
        const uint64 revision = mPreview->GetWorldRevision();
        if (hasOpenFrame == false && mHasExtraction == true &&
            (revision != mRevision || mPackage != mGraph->GetRequestedPackagePath()))
        {
            releaseCapture();
            mHasExtraction = false;
        }
        if (mCapture.GetPhase() == ViewportRasterPhase::Rendering)
        {
            advanceCapture(hasOpenFrame);
            return;
        }
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        // During live tracking the next accepted pose triggers extraction.
        // The timer still services in-flight GPU work and detects loss.
        if (isPoseReady == false && mTracker->IsTracking() == true && mHasExtraction == true)
        {
            return;
        }
#else
        static_cast<void>(isPoseReady);
#endif
        QString error;
        if (mHasExtraction == false)
        {
            ViewportRasterSource source = GetViewportRasterSource(*mGraph);
            source.ShouldForceRaster = true;
            source.OutputTarget.clear();
            mPackage = source.PackagePath;
            if (mCapture.Load(mPreview->GetDevice(),
                              mPreview->GetSurface(),
                              source,
                              QSize(MONITOR_WIDTH, MONITOR_HEIGHT),
                              mExtent,
                              error) == false)
            {
                fail(error);
                return;
            }
            mCapture.EnableContinuousPresentation();
            mRevision = revision;
        }
        graphics::renderer::ViewDescription view;
        if (prepareView(view, error) == false)
        {
            fail(error);
            return;
        }
        if (mHasExtraction == false)
        {
            if (mCapture.Begin(mPreview->Scene(), view, error) == false)
            {
                fail(error);
                return;
            }
            mHasExtraction = true;
        }
        else
        {
            view.HasPreviousCamera = true;
            view.PreviousWorldToClip = mPendingView.WorldToClip;
            if (mCapture.AdvanceCamera(view) == false)
            {
                fail(QStringLiteral("The camera output was interrupted."));
                return;
            }
        }
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
        mPendingEpoch = mTracker->GetEpoch();
#endif
        mPendingView = view;
        // Submit now while the camera is fresh. Further ticks still respect
        // the shared surface's exclusive producer until the frame completes.
        advanceCapture(hasOpenFrame);
    }

    QPointer<RenderPreview> mPreview;
    QPointer<WorldWorkspace> mWorld;
    QPointer<RenderGraphPreview> mGraph;
    QPointer<ViewportObjectInteraction> mOverlay;
    QString mPath;
    QString mPackage;
    QLabel* mImage;
    QLabel* mStatus;
    QPixmap mPresented;
    QElapsedTimer mClock;
    QTimer mTimer;
#if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    TrackerControls* mTracker;
    gameplay::camera::CameraSample mPendingShot;
    uint64 mPendingEpoch = 0;
#endif
    VirtualCameraReplay mReplay;
    ViewportRasterCapture mCapture;
    graphics::renderer::ViewDescription mPendingView;
    QSize mExtent;
    uint64 mRevision = 0;
    bool mHasExtraction = false;
};
} // namespace

QDialog* CreateVirtualCamera(PreviewViewport& inoutViewport,
                             RenderPreview& inoutPreview,
                             WorldWorkspace& inoutWorld,
                             RenderGraphPreview& inoutGraph)
{
    return new VirtualCameraWindow(inoutViewport, inoutPreview, inoutWorld, inoutGraph);
}
} // namespace ludus::editor
