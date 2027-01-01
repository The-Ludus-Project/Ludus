#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include "internal/render_graph_library_capture.h"
#include "internal/render_scene.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_reference_capture.h"

#include <QImage>
#include <QJsonArray>
#include <QPointer>
#include <QString>

namespace ludus::editor
{
class RendererWorkspace;
class RenderPreview;
struct ReferenceComparison;

/// Maximum rows authored by the capture comparison and admitted by its saved run viewer.
inline constexpr foundation::int32 MAXIMUM_GRAPH_COMPARISON_CANDIDATES = 16;

/// One candidate route and its requested budget. Zero expected bounces means no target was specified.
struct GraphComparisonCandidate final
{
    RenderGraphCaptureTarget Target{};
    foundation::uint32 Samples = 0;
    foundation::uint32 ExpectedBounces = 0;
    bool HasSavedTarget = false;
    bool IsDisplayFrame = false;
    /// Prefix a saved configuration's display label without changing the package-relative cook request.
    QString LabelPrefix{};
    /// Allow a raster route to use a display frame, keeping explicit Accumulate strict.
    bool IsAutomatic = false;
    /// Nonempty for a project's already built package, independent of the live workspace generation.
    QString BuiltPackage{};
    QByteArray BuiltIdentity{};
    /// For ray accumulation, pin the build generation and root configuration separately from the UI label.
    QByteArray BuiltGeneration{};
    RenderGraphCaptureTarget BuiltRayTarget{};
};

/// What a graph comparison measures each candidate against.
enum class GraphComparisonBaselineKind : foundation::uint8
{
    /// An RT1 reference rendered first at the frozen view; candidates compare in their output's space.
    Reference,
    /// A supplied sRGB display image whose size sets the extent; candidates compare in display space.
    DisplayImage,
    /// The first candidate renders first and is the baseline. Two accumulated captures compare in linear space,
    /// any other pair in display space.
    FirstCandidate,
    /// No baseline: candidates are rendered and saved side by side without differences or metrics.
    None,
};

/// The baseline of one comparison run.
struct GraphComparisonBaseline final
{
    GraphComparisonBaselineKind Kind = GraphComparisonBaselineKind::Reference;
    /// DisplayImage only: the sRGB image to compare with; its size sets the capture extent.
    QImage DisplayImage;
    /// DisplayImage only: the file the image was read from, recorded in the manifest.
    QString Source;
};

/// Manifest name of a baseline kind: "rt1", "image", "graph" or "none".
[[nodiscard]] QString GetGraphComparisonBaselineName(GraphComparisonBaselineKind kind);

/// Serial capture of an optional baseline and several candidates at one frozen scene, view and output extent.
/// Owns one candidate producer at a time; completed evidence is written to an owned results directory.
class GraphComparisonRun final
{
public:
    ~GraphComparisonRun();
    [[nodiscard]] bool Start(RenderPreview& inoutPreview,
                             RendererWorkspace& inoutWorkspace,
                             const ViewportReferenceSettings& settings,
                             const QVector<GraphComparisonCandidate>& candidates,
                             const GraphComparisonBaseline& baseline,
                             const QString& directory,
                             QString& outError);
    void Service();
    /// Device is still alive. Releases all captures and leaves completed files inspectable.
    void Stop();
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;
    [[nodiscard]] const QString& GetDirectory() const noexcept;
    [[nodiscard]] const QJsonArray& GetResults() const noexcept;
    /// Baseline of the latest run; FirstCandidate's image is results[0] once that row finishes.
    [[nodiscard]] GraphComparisonBaselineKind GetBaselineKind() const noexcept;
    /// True when the latest manifest was committed to the results directory.
    [[nodiscard]] bool HasWrittenManifest() const noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        Reference,
        NextCandidate,
        PreparingCandidate,
        Graph,
        DisplayFrame,
    };

    void finishReference();
    void prepareCandidate();
    void startCandidate(const ViewportRasterSource& source, const QString& profile);
    void finishCandidate(const QString& state, const QString& message);
    void finishRun(const QString& state, const QString& message);
    void writeManifest(const QString& state);
    void keepCandidateBaseline(const QImage& image, const QString& state, const QString& message);
    [[nodiscard]] bool compareCandidate(const QImage& image,
                                        ReferenceComparison& outComparison,
                                        QImage& outDifference,
                                        QString& outError) const;

    QPointer<RendererWorkspace> mWorkspace;
    QPointer<RenderPreview> mPreview;
    graphics::rhi::DeviceHandle mDevice{};
    graphics::rhi::SurfaceHandle mSurface{};
    RenderScene mScene;
    graphics::renderer::ViewDescription mView{};
    QSize mExtent;
    QByteArray mGenerationIdentity;
    QByteArray mViewportPackageIdentity;
    QByteArray mViewportFallbackIdentity;
    QString mViewportConfiguration;
    ViewportRasterSource mViewportSource;
    ViewportReferenceSettings mSettings;
    QVector<GraphComparisonCandidate> mCandidates;
    GraphComparisonBaselineKind mBaselineKind = GraphComparisonBaselineKind::Reference;
    QString mBaselineSource;
    /// Display image of a DisplayImage or completed FirstCandidate baseline.
    QImage mDisplayBaseline;
    /// Linear means of an accumulated FirstCandidate baseline; empty for a display-frame baseline.
    foundation::Array<graphics::renderer::RenderGraphCapturePixel> mBaselineCapture;
    foundation::uint32 mBaselineTargetSamples = 0;
    foundation::Array<graphics::renderer::ReferencePixel> mReferencePixels;
    graphics::renderer::ReferenceCaptureInfo mReferenceInfo{};
    ViewportReferenceCapture mReference;
    ViewportGraphCapture mGraph;
    ViewportRasterCapture mRaster;
    QJsonArray mResults;
    QString mDirectory;
    QString mStatus;
    QString mBaselineState;
    QString mBaselineError;
    qsizetype mCandidateIndex = 0;
    Phase mPhase = Phase::Idle;
    bool mHasRequestedCandidate = false;
    bool mHasWrittenManifest = false;
};
} // namespace ludus::editor
