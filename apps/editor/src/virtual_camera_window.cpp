#include "internal/virtual_camera.h"

#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_raster_capture.h"
#include "internal/world_workspace.h"

#include <ludus/graphics/renderer/renderer.hpp>

#include <QDialog>
#include <QElapsedTimer>
#include <QLabel>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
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
        layout->addWidget(mImage, 1);
        mStatus = new QLabel(this);
        mStatus->setWordWrap(true);
        mStatus->setTextFormat(Qt::PlainText);
        layout->addWidget(mStatus);
        QPushButton* restart = new QPushButton(QStringLiteral("Restart from current view"), this);
        layout->addWidget(restart, 0, Qt::AlignLeft);
        resize(MONITOR_WIDTH, MONITOR_HEIGHT + restart->sizeHint().height() + layout->spacing() * 2);
        connect(restart, &QPushButton::clicked, this, &VirtualCameraWindow::start);
        connect(&mTimer, &QTimer::timeout, this, &VirtualCameraWindow::service);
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
    void resizeEvent(QResizeEvent* event) override
    {
        QDialog::resizeEvent(event);
        fitImage();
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
        mTimer.stop();
        releaseCapture();
        if (mOverlay.isNull() == false)
        {
            mOverlay->SetCameraFrustum({});
        }
    }

    void fail(const QString& error)
    {
        mTimer.stop();
        releaseCapture();
        mStatus->setText(error +
                         QStringLiteral(" Check the World and raster graph, then restart from the current view."));
    }

    void start()
    {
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
        service();
    }

    void service()
    {
        if (mWorld.isNull() == true || mPreview.isNull() == true || mGraph.isNull() == true ||
            mOverlay.isNull() == true || mWorld->Path() != mPath || &mWorld->GetRenderPreview() != mPreview.data() ||
            mPreview->HasDevice() == false)
        {
            stop();
            close();
            return;
        }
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
                mOverlay->SetCameraFrustum(MakeCameraFrustum(mPendingView.WorldToClip));
                mStatus->setText(QStringLiteral("Synthetic replay · Orbit the World view to see the camera frustum."));
            }
            return;
        }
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
        const uint64 elapsedUs =
            mClock.isValid() == true ? static_cast<uint64>(mClock.nsecsElapsed()) / NANOSECONDS_PER_MICROSECOND : 0;
        foundation::math::Aabb3 boundsWorld;
        const bool hasBounds = mPreview->TryGetSceneBounds(boundsWorld);
        graphics::renderer::ViewDescription view;
        if (mReplay.Prepare(mPreview->Scene(),
                            mExtent,
                            elapsedUs,
                            view,
                            error,
                            hasBounds == true ? &boundsWorld : nullptr) == false)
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
        mPendingView = view;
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
