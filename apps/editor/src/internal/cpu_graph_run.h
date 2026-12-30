#pragma once

#include <ludus/foundation/base/compiler.h>

#include "internal/cpu_graph_session.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_preview.h"

#include <QPointer>
#include <QThread>

namespace ludus::editor
{
class RendererWorkspace;
class RenderPreview;

/// One UI owner's cancellable CPU lane. A paused series reuses the worker's history only for identical inputs.
class CpuGraphRun final : public QObject
{
    Q_OBJECT
public:
    explicit CpuGraphRun(QObject* parent);
    ~CpuGraphRun() override;
    [[nodiscard]] bool Start(QWidget& inoutOwner,
                             RendererWorkspace& inoutWorkspace,
                             RenderPreview& inoutSource,
                             QSize size,
                             bool isStep,
                             QString& outError,
                             bool shouldValidateOnly = false);
    void Cancel();
    void Reset();
    [[nodiscard]] LUDUS_INLINE bool IsBusy() const noexcept
    {
        return mIsBusy;
    }
    [[nodiscard]] LUDUS_INLINE const GraphFrameOrigin& GetOrigin() const noexcept
    {
        return mOrigin;
    }
    [[nodiscard]] LUDUS_INLINE const graphics::renderer::ViewDescription& GetView() const noexcept
    {
        return mExtraction.View;
    }

Q_SIGNALS:
    void Progress(const QString& text);
    void Finished(const CpuGraphImage& image, const QString& error);

private:
    void execute(const QJsonObject& frame);
    void finish(const CpuGraphImage& image, const QString& error);
    [[nodiscard]] bool isCurrent() const;
    void retire();

    QThread mThread;
    CpuGraphSession* mSessionOrNull = nullptr;
    QSharedPointer<QTemporaryDir> mDirectory;
    RenderGraphJob mBuild;
    TextureConversionCancellation mCancellation;
    RenderGraphExtraction mExtraction;
    GraphFrameOrigin mOrigin;
    QPointer<RendererWorkspace> mWorkspace;
    QPointer<RenderPreview> mSource;
    QSize mSize;
    foundation::uint64 mCamera = 0;
    foundation::uint64 mSequence = 0;
    QJsonObject mExecution;
    bool mShouldValidateOnly = false;
    bool mIsStep = false;
    bool mIsBusy = false;
};
} // namespace ludus::editor
