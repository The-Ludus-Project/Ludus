#pragma once

#include "internal/offscreen_frame_reader.h"
#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/frame_producer.h>

#include <QImage>
#include <QSize>
#include <QString>

namespace ludus::editor
{
class RenderPreview;

/// Owns authored graph candidates and the completed browser viewport image on the preview's device.
class BrowserRenderGraph final
{
public:
    BrowserRenderGraph(graphics::rhi::DeviceHandle device, graphics::rhi::SurfaceHandle surface) noexcept;
    ~BrowserRenderGraph();

    /// Advance admission, scene preparation and presentation between built-in viewport submissions.
    /// Returns false when the viewport should use the ordinary raster renderer.
    [[nodiscard]] bool Tick(const RenderPreview& preview, const QSize& drawableSize);
    [[nodiscard]] const QImage& GetImage() const noexcept;
    [[nodiscard]] foundation::uint64 GetImageSerial() const noexcept;
    [[nodiscard]] const QByteArray& GetImageWorld() const noexcept;
    [[nodiscard]] foundation::uint64 GetImageWorldRevision() const noexcept;
    [[nodiscard]] foundation::uint64 GetImageValidationRequest() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        Graph,
        SubmitGraph,
        Export,
        Convert,
        ConversionPending,
        Readback,
    };
    void stage(const RenderScene& scene);
    void draw(const RenderPreview& preview, const QSize& drawableSize);
    void submitGraph();
    void exportColor();
    void convertColor();
    void finishConversion();
    void finishReadback();
    void reject(const QString& reason);

    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SurfaceHandle mSurface;
    graphics::renderer::RenderGraphActivation mActivation;
    graphics::renderer::Renderer mDisplay;
    graphics::renderer::Presentation mPresentation;
    graphics::renderer::PresentationTransfer mTransfer = graphics::renderer::PresentationTransfer::Linear;
    graphics::rhi::TextureHandle mSdrTarget;
    graphics::rhi::SubmissionToken mGraphProduction;
    graphics::rhi::SubmissionToken mConversion;
    graphics::rhi::FrameRecording mRecording;
    OffscreenFrameReader mReader;
    QVector<PreviewBrowserGraphChoice> mChoices;
    QString mBindingProblem;
    QString mSelection;
    QString mStatus;
    QSize mDrawableSize;
    QSize mOutputSize;
    Phase mPhase = Phase::Idle;
    foundation::uint64 mWorldRevision = 0;
    foundation::uint64 mValidationRequest = 0;
    foundation::uint64 mSequencePreviewRevision = 0;
    foundation::uint64 mCameraRevision = 0;
    foundation::uint64 mSceneRevision = 0;
    foundation::uint64 mPreparedGeneration = 0;
    foundation::uint64 mRenderedGeneration = 0;
    foundation::uint64 mRenderedRevision = 0;
    foundation::uint64 mRenderedWorldRevision = 0;
    foundation::uint64 mRenderedValidationRequest = 0;
    foundation::uint64 mImageSerial = 0;
    foundation::uint64 mImageWorldRevision = 0;
    foundation::uint64 mImageValidationRequest = 0;
    foundation::uint32 mColorResource = 0;
    foundation::uint32 mCameraCount = 0;
    bool mIsActivationReady = false;
    bool mIsDisplayInitialized = false;
    bool mHasDisplayViews = false;
    bool mHasRejected = false;
    QImage mImage;
    QByteArray mPreparedWorld;
    QByteArray mRenderedWorld;
    QByteArray mImageWorld;
};
} // namespace ludus::editor
