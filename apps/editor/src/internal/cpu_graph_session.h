#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/cpu_graph.hpp>
#include <ludus/graphics/renderer/graph_capture_placement.hpp>

#include "internal/render_graph_extraction.h"
#include "internal/texture_inspection.h"

#include <QJsonObject>
#include <QObject>
#include <QSharedPointer>
#include <QTemporaryDir>
#include <QVector>

class QLibrary;

namespace ludus::editor
{
struct CpuGraphTexture final
{
    QString Name;
    InspectedTexture Texture;
};

/// Independent copies keep the last drawable and its raw texels together across failed replacements.
struct CpuGraphImage final
{
    QImage Image;
    QVector<CpuGraphTexture> Targets;
    QString Output;
    foundation::uint64 Frame = 0;
    foundation::uint32 Samples = 0;

    [[nodiscard]] QString DescribePixel(QPointF position) const;
};

/// One private, admitted host package. Prepare, Execute and destruction all run on the same worker thread.
class CpuGraphSession final : public QObject
{
public:
    explicit CpuGraphSession(const QSharedPointer<QTemporaryDir>& directory);
    ~CpuGraphSession() override;
    [[nodiscard]] QString Plan(const QJsonObject& request, QJsonObject& outReport);
    [[nodiscard]] QString
    Prepare(const QJsonObject& frame, const RenderGraphExtraction& extraction, const QString& output);
    [[nodiscard]] QString Execute(const graphics::renderer::CpuGraphFrame& frame,
                                  const TextureConversionCancellation& cancellation,
                                  CpuGraphImage& outImage);

private:
    [[nodiscard]] QString loadStages(const QJsonArray& stages);
    [[nodiscard]] QString bindOperations(const QJsonArray& operations);
    [[nodiscard]] QString bindResources(const QJsonObject& frame, const QString& output);

    QSharedPointer<QTemporaryDir> mDirectory;
    QVector<QSharedPointer<QLibrary>> mLibraries;
    foundation::Array<graphics::render_graph_cpu::CpuKernel> mKernels;
    QVector<QByteArray> mNames;
    QVector<QVector<graphics::renderer::CpuGraphBinding>> mBindings;
    QVector<graphics::renderer::CpuGraphOperation> mOperations;
    QVector<graphics::renderer::CpuGraphResource> mResources;
    QVector<CpuGraphTexture> mTargets;
    foundation::int32 mSelected = -1;
    foundation::uint32 mSamples = 0;
    graphics::renderer::CpuRenderGraph mGraph;
    graphics::renderer::GraphCapturePlacement mPlacement;
};
} // namespace ludus::editor
