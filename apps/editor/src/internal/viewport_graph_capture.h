#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/graphics/rhi/device.h>

#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include "internal/render_graph_preview.h"
#include "internal/viewport_raster_capture.h"
#include "internal/viewport_tone_curve.h"

#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>

namespace ludus::editor
{
/// Samples between the progress read-backs a viewport graph capture shows while it renders.
inline constexpr foundation::uint32 VIEWPORT_GRAPH_CAPTURE_PREVIEW_INTERVAL = 16;
/// Measured time each band of a viewport graph capture targets (RenderGraphCaptureSettings::TileNanoseconds), in
/// nanoseconds. The capture submits on the viewport's device, whose queue Qt Quick shares, so a frame of the
/// Editor waits for the band in flight: a third of the 100 ms frame-interval budget leaves room for that frame and
/// the input behind it. See docs/architecture/render-graph-frame-capture.md, "Editor frame interval during captures".
inline constexpr foundation::uint64 VIEWPORT_GRAPH_CAPTURE_TILE_NANOSECONDS = 33'000'000;

/// Why ViewportGraphCapture::Load would reject the live graph's current output, judged before a capture starts
/// from the active generation's route (RenderGraphPreview::FindActiveCaptureProblem), the selected output and
/// **Force raster**. Package reads, settings and GPU failures are found only by Load and later.
/// @return The explanation Load would give; empty when the output can be captured or while no generation of the
/// requested package is active yet.
[[nodiscard]] QString FindViewportGraphCaptureProblem(const RenderGraphPreview& liveGraph);

/// One World viewport render graph captured to a target sample count at a frozen camera, as linear radiance.
///
/// A RenderGraphCapture on the viewport's device decodes the same cooked package the viewport shows and reads
/// the linear mean of the Accumulate that feeds the selected output. The viewport keeps drawing; its image and
/// accumulation are unchanged. Only accumulating ray outputs qualify: a raster output, a ray output without an
/// Accumulate and **Force raster** are rejected with an explanation. See
/// docs/architecture/render-graph-frame-capture.md. Owner (GUI) thread only; Release before the device stops.
class ViewportGraphCapture final
{
public:
    ViewportGraphCapture() noexcept;
    ~ViewportGraphCapture() noexcept;
    ViewportGraphCapture(const ViewportGraphCapture&) = delete;
    ViewportGraphCapture& operator=(const ViewportGraphCapture&) = delete;

    /// Decode the source's package, resolve the captured route and begin initializing the private graph. Any
    /// earlier capture is released first.
    /// @param captureProfilePath The `.lurgcp` capture profile of the source package's generation
    /// (RenderGraphCaptureProfile), decoded in its place so the capture links the graph's capture budget;
    /// empty captures the source package itself.
    /// @param requestedSize Drawable extent for view-relative resources.
    /// @param samples Target samples per pixel, at most MAX_RENDER_GRAPH_CAPTURE_SAMPLES.
    /// @param outExtent Receives the captured output's extent, which differs from requestedSize when the graph
    /// renders at a scaled resolution. Describe the camera at this extent and pass it to Begin.
    /// @param frozenPackage Optional package snapshot held fixed through an offline run.
    /// @param generation Optional runtime generation that the snapshot must match, as raw bytes.
    /// @param outProblemOrNull Receives the engine rejection, or None for other failures and success.
    /// @param sceneIdentity SHA-256 of the frozen scene to pass to Begin. Empty leaves the identity unknown.
    /// @return False with outError when the package, route or identity cannot be captured.
    [[nodiscard]] bool Load(graphics::rhi::DeviceHandle device,
                            graphics::rhi::SurfaceHandle surface,
                            const ViewportRasterSource& source,
                            const QString& captureProfilePath,
                            const QSize& requestedSize,
                            foundation::uint32 samples,
                            QSize& outExtent,
                            QString& outError,
                            const QByteArray& sceneIdentity = {},
                            const QByteArray& frozenPackage = {},
                            const QByteArray& generation = {},
                            graphics::renderer::RenderGraphCaptureProblem* outProblemOrNull = nullptr);
    /// Snapshot one admitted package for a series of independent captures.
    [[nodiscard]] static bool ReadPackage(const QString& path, QByteArray& outBytes);
    /// Copy the last completed linear capture into the caller's publication transaction.
    [[nodiscard]] bool EncodeLinear(foundation::Array<foundation::uint8>& outBytes) const noexcept;
    /// Freeze the scene and camera; they are submitted once the private graph is ready.
    /// @param view From RenderPreview::DescribeConventionalView at the extent Load returned.
    /// @param seed Nonzero sampling revision passed to the graph extraction; defaults to 1.
    [[nodiscard]] bool Begin(const RenderScene& scene,
                             const graphics::renderer::ViewDescription& view,
                             QString& outError,
                             foundation::uint64 seed = 1);
    /// Advance the capture without waiting; returns the resulting phase.
    graphics::renderer::RenderGraphCapturePhase Service() noexcept;
    /// Submit no further frames and keep the committed samples.
    void Stop() noexcept;
    /// Release the private graph and its pixels. Idempotent.
    void Release() noexcept;

    /// Current phase; Idle before Load or after Release.
    [[nodiscard]] graphics::renderer::RenderGraphCapturePhase GetPhase() const noexcept;
    /// True while the capture prepares, renders or reads back.
    [[nodiscard]] bool IsRunning() const noexcept;
    /// Explanation of a rejection or failure; empty otherwise.
    [[nodiscard]] LUDUS_INLINE const QString& GetError() const noexcept
    {
        return mError;
    }
    /// Progress and provenance of the capture.
    [[nodiscard]] graphics::renderer::RenderGraphCaptureInfo GetInfo() const noexcept;
    /// Linear means and committed counts of the last read-back, top-left rows; empty before one finished.
    [[nodiscard]] foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel>
    GetPixels() const noexcept;
    /// The captured ray pass's authored ToneMap, or the default display transform if it has none.
    [[nodiscard]] ViewportDisplayTransform GetDisplayTransform() const noexcept;
    /// Display image of the last read-back using the supplied transform. Empty before a read-back finished.
    [[nodiscard]] QImage MakeDisplayImage(const ViewportDisplayTransform& display = {}) const;
    /// Write rows of the image MakeDisplayImage makes, so a caller can spread it over several service ticks
    /// (ReferenceDisplayPass).
    /// @param inoutImage A Format_RGB32 image of the capture's extent.
    /// @return False with outError before a read-back finished, for another image or rows outside it; inoutImage is
    /// unchanged then.
    [[nodiscard]] bool EncodeDisplayRows(const ViewportDisplayTransform& display,
                                         foundation::int32 firstRow,
                                         foundation::int32 rowCount,
                                         QImage& inoutImage,
                                         QString& outError) const;
    /// Write the `.lurgcap` capture and, beside it, its display PNG (GetDisplayImagePath).
    [[nodiscard]] bool
    Save(const QString& capturePath, QString& outError, const ViewportDisplayTransform& display = {}) const;
    /// PNG path written beside a `.lurgcap` path by Save.
    [[nodiscard]] static QString GetDisplayImagePath(const QString& capturePath);
    /// Read the generation identity of the runtime package a capture of source would decode.
    /// @param outRayConfigurationOrNull When supplied, require matching build metadata for a ray graph
    /// and return its root configuration. Raster graphs return an empty string without needing metadata.
    /// @return False with outError when the package cannot be read or decoded; outIdentity is unchanged then.
    [[nodiscard]] static bool ReadGenerationIdentity(const ViewportRasterSource& source,
                                                     QByteArray& outIdentity,
                                                     QString& outError,
                                                     QString* outRayConfigurationOrNull = nullptr);
    /// Resolve the logical resource that one Export root of a cooked runtime package exports, through the names
    /// sidecar the cooker writes beside it (GetTargetNamesPath), so a capture can name an Export that is not the
    /// package's first exported colour.
    /// @param outTargetOrNull Receives the expanded resource name on success when supplied.
    /// @param exportId Expanded Export node ID, such as LIBRARY_CAPTURE_EXPORT.
    /// @return False with outError when the package or its names cannot be read, or it has no such Export;
    /// outResource is unchanged then.
    [[nodiscard]] static bool FindExportResource(const QString& packagePath,
                                                 const QString& exportId,
                                                 foundation::uint32& outResource,
                                                 QString& outError,
                                                 QString* outTargetOrNull = nullptr);
    /// True when the loaded capture decodes a capture profile rather than the runtime package.
    [[nodiscard]] LUDUS_INLINE bool IsCaptureProfile() const noexcept
    {
        return mIsCaptureProfile;
    }
    /// Hex-encoded SHA-256 of the cooked package or capture profile decoded by Load; empty before Load.
    [[nodiscard]] LUDUS_INLINE const QString& GetPackageIdentityHex() const noexcept
    {
        return mPackageIdentityHex;
    }
    /// Compiled pass and ray-traversal bindings extracted from the decoded package plan; empty before Load.
    [[nodiscard]] QJsonObject GetActiveBindings() const;

private:
    void fail(const QString& message) noexcept;
    foundation::core::UniquePtr<graphics::renderer::RenderGraphPackage> mPackage;
    foundation::core::UniquePtr<graphics::renderer::RenderGraphPrograms> mProgramsOrNull;
    graphics::renderer::RenderGraphCapture mCapture;
    /// Frozen World converted to graph records; kept until the private graph accepts it.
    foundation::core::UniquePtr<RenderGraphExtraction> mExtractionOrNull;
    QByteArray mExpectedSceneIdentity;
    QString mPackageIdentityHex;
    QString mError;
    bool mIsCaptureProfile = false;
};
} // namespace ludus::editor
