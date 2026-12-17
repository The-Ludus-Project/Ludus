#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include "internal/rendering_experiment.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_raster_capture.h"
#include "internal/viewport_reference_capture.h"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class RenderPreview;
class RendererWorkspace;

/// Serial execution of a bounded multi-pose, multi-repeat rendering experiment or single-row repeat.
/// Freezes the World, poses and graph generation at Start, runs each row through isolated capture producers,
/// preserves complete, cancelled, skipped and failed rows, and writes an immutable result directory.
class RenderingExperimentRun final
{
public:
    ~RenderingExperimentRun();

    /// Validate recipe, freeze the current World and poses, and begin capturing into directory.
    /// Rejects missing baselines, incompatible units/metrics and over-budget requests before GPU dispatch.
    [[nodiscard]] bool Start(RenderPreview& inoutPreview,
                             RendererWorkspace& inoutWorkspace,
                             const ExperimentRecipe& recipe,
                             const QString& directory,
                             QString& outError,
                             const QString& worldPath = {});

    /// Repeat a single row from an earlier saved experiment manifest into a new immutable result directory.
    /// Preserves all files in parentManifestPath untouched, computes explicit input/device changes against the
    /// current World and graph, and reuses the parent baseline read-only when repeating a candidate row.
    [[nodiscard]] bool StartRepeatRow(RenderPreview& inoutPreview,
                                      RendererWorkspace& inoutWorkspace,
                                      const QString& parentManifestPath,
                                      const QString& rowId,
                                      const QString& directory,
                                      QString& outError,
                                      const QString& worldPath = {});

    /// Advance the active capture step without blocking.
    void Service();

    /// Cancel the running experiment: record the active row as cancelled (preserving partial readback),
    /// mark every remaining unstarted row as skipped, and commit comparison.json.
    void Stop();

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;
    [[nodiscard]] const QString& GetDirectory() const noexcept;
    [[nodiscard]] const QJsonArray& GetResults() const noexcept;
    [[nodiscard]] const QVector<ExperimentPlannedRow>& GetPlannedRows() const noexcept;
    [[nodiscard]] const ExperimentRecipe& GetRecipe() const noexcept;
    [[nodiscard]] GraphComparisonBaselineKind GetBaselineKind() const noexcept;
    [[nodiscard]] bool HasWrittenManifest() const noexcept;
    [[nodiscard]] const QJsonArray& GetInputChanges() const noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        NextRow,
        PreparingRow,
        Reference,
        Graph,
        DisplayFrame,
    };

    struct FrozenBaseline final
    {
        QString State;
        QString Error;
        QString Label;
        QString Origin;
        QImage DisplayImage;
        foundation::Array<graphics::renderer::RenderGraphCapturePixel> GraphPixels;
        foundation::uint32 GraphTargetSamples = 0;
        foundation::Array<graphics::renderer::ReferencePixel> ReferencePixels;
        graphics::renderer::ReferenceCaptureInfo ReferenceInfo{};
        foundation::float64 TotalMilliseconds = 0;
        bool IsReference = false;
        bool IsDisplayOnly = false;
    };

    [[nodiscard]] bool startPlannedRun(RenderPreview& inoutPreview,
                                       RendererWorkspace& inoutWorkspace,
                                       const ExperimentRecipe& recipe,
                                       const ExperimentValidationResult& plan,
                                       const QVector<ExperimentPlannedRow>& activeRows,
                                       const QImage& displayBaseline,
                                       const QString& directory,
                                       const QString& worldPath,
                                       const QString& parentManifestPath,
                                       const QString& repeatedRowId,
                                       const QJsonObject& parentManifest,
                                       const FrozenBaseline* parentBaselineOrNull,
                                       QString& outError);

    void prepareRow();
    void startGraphOrDisplayRow(const ViewportRasterSource& source, const QString& profile);
    void finishRow(const QString& state, const QString& message);
    void finishRun(QLatin1StringView state, const QString& message);
    void writeManifest(const QString& state);
    [[nodiscard]] bool compareWithBaseline(const ExperimentPlannedRow& row,
                                           const FrozenBaseline& baseline,
                                           const QImage& image,
                                           ReferenceComparison& outComparison,
                                           QImage& outDifference,
                                           QString& outError) const;

    QPointer<RendererWorkspace> mWorkspace;
    QPointer<RenderPreview> mPreview;
    graphics::rhi::DeviceHandle mDevice{};
    graphics::rhi::SurfaceHandle mSurface{};
    RenderScene mScene;
    foundation::uint64 mWorldRevision = 0;
    QString mWorldPath;
    QString mWorldFileSha256;
    QString mGraphSourceSha256;
    QSize mExtent;
    QByteArray mGenerationIdentity;
    QByteArray mViewportPackageIdentity;
    QByteArray mViewportFallbackIdentity;
    QString mViewportConfiguration;
    ViewportRasterSource mViewportSource;
    ExperimentRecipe mRecipe;
    QVector<ExperimentPlannedRow> mPlannedRows;
    QVector<graphics::renderer::ViewDescription> mPoseViews;
    QJsonObject mEnvironment;
    QString mParentManifestPath;
    QString mRepeatedRowId;
    QJsonObject mParentManifest;
    QJsonArray mInputChanges;
    QImage mDisplayBaseline;
    QHash<QString, FrozenBaseline> mBaselinesByRowId;
    ViewportReferenceCapture mReference;
    ViewportGraphCapture mGraph;
    ViewportRasterCapture mRaster;
    QElapsedTimer mPrepareTimer;
    QElapsedTimer mRenderTimer;
    foundation::float64 mActivePrepareMilliseconds = 0;
    QJsonArray mResults;
    QString mDirectory;
    QString mStatus;
    QString mBaselineState;
    QString mBaselineError;
    qsizetype mRowIndex = 0;
    Phase mPhase = Phase::Idle;
    bool mHasRequestedRow = false;
    bool mHasWrittenManifest = false;
};
} // namespace ludus::editor
