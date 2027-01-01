#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>

#include "internal/graph_display_frames.h"
#include "internal/ray_path_capture.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_result_reader.h"
#include "internal/render_graph_scene_participation.h"
#include "internal/render_graph_targets.h"
#include "internal/render_scene.h"
#include "internal/texture_comparison.h"
#include "internal/texture_inspection.h"
#include "internal/viewport_statistics.h"
#include "internal/viewport_trace.h"
#include "internal/world_data_render_state.h"
#include "internal/world_surface_bake.h"

#include <QByteArray>
#include <QImage>
#include <QJsonArray>
#include <QObject>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
struct CpuGraphImage;
/// Work admitted by a graph preview tick. In-flight frames are always serviced.
enum class RenderGraphPreviewWork : foundation::uint8
{
    Render,
    Prepare,
    FinishPending,
};

/// Name of an RHI raster status as diagnostics show it, for example "CapacityExceeded".
[[nodiscard]] QString DescribeRasterStatus(graphics::rhi::RasterStatus status);
/// One-line summary of how the drawing generation records a frame, for the viewport Stats: the execution mode,
/// cooked passes against RHI physical passes, which passes merged, the planned attachment store, load and sampled
/// bytes, and the first boundary the report attributes to an intervening operation, named by cooked pass, logical
/// resource and plan-dump version. Empty for Direct recording, which does not lower to an ordered graph.
[[nodiscard]] QString DescribeRenderGraphExecution(const graphics::renderer::RenderGraphExecutionReport& report);
/// Describe a rejected extraction, including measured memory admission and preservation of the last frame.
/// sourceName names the analytic surface of diagnostics.ErrorSourceId; when empty the message gives that identity.
[[nodiscard]] QString DescribeRenderGraphExtractionFailure(
    graphics::rhi::RasterStatus status,
    const graphics::renderer::SceneShaderDiagnostics& diagnostics,
    foundation::BorrowedView<const graphics::renderer::SceneShaderMaterial> materials = {},
    const QString& sourceName = {});
/// Name the World input a graph rejected and the repair, for example a camera with an infinite far plane. Coverage
/// counts, the per-draw value overflow and the refused analytic surface come from report. sourceName names the World
/// object of the rejection's source identity; when empty the message gives that identity instead. Empty for
/// RenderGraphSceneRejection::None.
[[nodiscard]] QString DescribeRenderGraphSceneRejection(graphics::renderer::RenderGraphSceneRejection rejection,
                                                        const graphics::renderer::RenderGraphReport& report,
                                                        const QString& sourceName = {});
/// Warning for a graph that draws the World without some of its features (RenderGraphReport::UnrenderedWorldFeatures):
/// what is not rendered, the scene functions that draw it, where the World features table is, and the other repairs.
/// Never blocks drawing. Feature text comes from graphics::renderer::DescribeWorldFeature.
/// @param configuration Display name of the drawing graph configuration; empty omits the name.
/// @param features Unrendered features; zero yields an empty string.
[[nodiscard]] QString DescribeUnrenderedWorldFeatures(const QString& configuration,
                                                      graphics::renderer::WorldFeatureMask features);
/// The same omission as one short line for a viewport, such as "Aerial perspective not rendered by this graph"; the
/// full DescribeUnrenderedWorldFeatures text stays in the Error List. Zero features yield an empty string.
[[nodiscard]] QString SummarizeUnrenderedWorldFeatures(graphics::renderer::WorldFeatureMask features);
/// The step a rejected generation failed at and its repair, as a clause that continues "Renderer generation N was
/// rejected (Status) ...", for example "while resizing its targets to the viewport. Reduce ...". Empty for None.
[[nodiscard]] QString DescribeRenderGraphFailureStage(graphics::renderer::RenderGraphFailureStage stage);
/// The external World Data inputs of `graph` that read an empty placeholder because nothing publishes them in the
/// Editor, and how a host supplies them. Empty when every input has a publication or the graph declares none.
[[nodiscard]] QString DescribeEmptyExternalInputs(const graphics::renderer::RenderGraph& graph);
/// Cause and repair for a candidate whose host vertex interface differs from the editor's compiled one
/// (RenderGraphCandidateState::RestartRequired), as a clause that continues "Renderer generation N ...: ". It names
/// the vertex schema/inputs and a recook as the repairs, because restarting the editor never changes its identity.
[[nodiscard]] QString DescribeRenderGraphInterfaceMismatch();
/// Viewport status for a failed or restart-requiring candidate. It names the scene-level cause when the renderer
/// attributed one, otherwise the failing stage and its repair, otherwise only the raw status; empty while the
/// candidate is neither Failed nor RestartRequired. sourceName is passed to DescribeRenderGraphSceneRejection.
[[nodiscard]] QString
DescribeRenderGraphActivationFailure(const graphics::renderer::RenderGraphActivationReport& report,
                                     const QString& sourceName = {});
/// Optional authoring provenance for a cooked package. The preview admits it only when
/// Generation and RuntimeIdentity match the decoded build generation and exact package bytes.
/// InputIdentity is the editor semantic source/configuration digest; empty means unverified.
struct RenderGraphPreviewSource final
{
    QByteArray InputIdentity;
    QString Configuration;
    QByteArray Generation;        ///< Hex build-generation identity, as reported by the cooker.
    QByteArray RuntimeIdentity{}; ///< Hex SHA-256 of the cooked runtime bytes, binding the configuration too.
    QString ModelDirectory{};     ///< Source package root for optional external trained-model assets.
    QString RootFile{};           ///< Package-relative root graph that was cooked.
    GraphEditTrace EditTrace{};
    foundation::uint64 SourceRevision = 0; ///< Document revision captured by the build; 0 when unverified.
    QString ProjectGraphPath{}; ///< Project-relative package root for display, independent of the build identity.
};

/// Immutable metadata carried with a completed image until the viewport accepts that image.
/// No device, draft or edit-trace lifetime is retained.
struct GraphFrameOrigin final
{
    foundation::uint64 Generation = 0;
    foundation::uint64 WorldRevision = 0;
    foundation::uint64 SourceRevision = 0;
    QString Graph;
    QString Configuration;
    QString Output;
    QByteArray InputIdentity;
    QString TargetChoice{};     ///< World or scene and selected renderer at submission, independent of later requests.
    QString ProjectGraphPath{}; ///< Project-relative root of this frame, even after another graph opens.
    graphics::renderer::DeferredLightingSource LightingSource = graphics::renderer::DeferredLightingSource::None;
};

/// Result of an explicit request to preview a cooked runtime generation.
enum class RenderGraphPreviewLoad : foundation::uint8
{
    Staged,          ///< The generation is preparing beside the drawing one.
    Waiting,         ///< Decoded; it stages once a viewport device is attached.
    Unreadable,      ///< The `.lurgrt` file is missing, unreadable or larger than the runtime bound.
    Malformed,       ///< RenderGraphPackage::Decode rejected the bytes.
    Unsupported,     ///< Decoded, but the plan has no exported color result the editor can show.
    RestartRequired, ///< The CPU interface differs from this editor's compiled interface.
    Failed,          ///< Staging failed on the device; the drawing generation is unchanged.
};

/// Outcome of RenderGraphPreview::RequestDetector.
enum class RenderGraphDetectorRequest : foundation::uint8
{
    Ordered,     ///< DetectorRead follows, unless the preview drops its results first.
    Waiting,     ///< The drawing graph has not completed the requested scene, or copies are busy. Ask again later.
    Unavailable, ///< The drawing graph measures no detector, or its buffer cannot be copied.
};

/// Live replacement of one named pass's authored inputs, for render scripts.
struct RenderGraphPassValue final
{
    QString Pass; ///< Expanded operation ID, for example "Main/map".
    graphics::renderer::RenderGraphPassInputs Inputs;
};

// RG3b trusted in-editor preview of a cooked render-graph generation. It owns one
// RenderGraphActivation on the existing editor viewport device (borrowed from the World
// RenderPreview), feeds it the World extraction, renders the active generation's exported
// color into retained GPU display snapshots (or an explicit CPU fallback). The presented image changes
// only when a complete copy of an active generation's drawable frame arrives: a pending,
// failed, coverage-rejected or restart-requiring candidate, a lost device or a failed copy keep
// the last drawable view. Export consumers (the copy) always finish before a Poll that may
// activate or a new Render. Owner (GUI) thread only; call Detach before the device is destroyed.
// See docs/development/render-graph-authoring.md#node-canvas-and-preview-rg3b.
class RenderGraphPreview final : public QObject
{
    Q_OBJECT
public:
    /// Maximum `.lurgrt` size read from disk; matches the runtime format's 16 MiB bound.
    static constexpr qsizetype MAX_PACKAGE_BYTES = qsizetype{16} * 1024 * 1024;

    /// @param interfaceIdentity IDENTITY_BYTES digest of the editor's compiled CPU interface; copied.
    /// @param compositeVertex Installed renderer_composite recipe; static storage outliving this object.
    /// @param compositeFragment Installed renderer_composite recipe; same lifetime.
    RenderGraphPreview(foundation::BorrowedView<const foundation::uint8> interfaceIdentity,
                       const graphics::rhi::RasterShaderDescription& compositeVertex,
                       const graphics::rhi::RasterShaderDescription& compositeFragment,
                       QObject* parentOrNull = nullptr);
    ~RenderGraphPreview() override;
    RenderGraphPreview(const RenderGraphPreview&) = delete;
    RenderGraphPreview& operator=(const RenderGraphPreview&) = delete;

    /// Fill each generation's per-draw uniform values by field name from World coverage (renderable "coverage"
    /// values matched against the generation's names sidecar), and so admit generations whose uniform schemas
    /// differ from the editor's compiled ones while their vertex interface matches. Applies from the next Attach.
    /// @param vertexIdentity IDENTITY_BYTES VERTEX_INTERFACE_IDENTITY of the editor's generated header; copied.
    /// @return False, changing nothing, for an identity of the wrong width.
    [[nodiscard]] bool AdmitNamedUniforms(foundation::BorrowedView<const foundation::uint8> vertexIdentity);
    /// Bind the viewport device and its (headless) surface; stages a waiting generation.
    /// @return False when already attached or activation initialization fails.
    [[nodiscard]] bool Attach(graphics::rhi::DeviceHandle device, graphics::rhi::SurfaceHandle surface);
    /// Release every generation and in-flight copy before the device is destroyed. The last
    /// presented image stays visible and is reported as stale.
    void Detach() noexcept;
    [[nodiscard]] bool IsAttached() const noexcept;
    /// Explicitly preview one cooked runtime generation; the previous request is superseded.
    /// While Force raster is selected, rasterFallbackPath (the engine default raster graph in the World
    /// viewport) is drawn instead of any requested package, including raster graphs and graphs that trace
    /// rays in authored compute pipelines. Without Force raster, an RT request selects it only when native
    /// traversal is unavailable. The fallback must be an authored raster-only package.
    /// Optional source provenance is copied and accepted only for its exact decoded generation.
    /// Without a fallback, a raster request is drawn even under Force raster (its status says so) and a
    /// Force raster RT request is Unsupported. Selection is repeated on device attachment.
    [[nodiscard]] RenderGraphPreviewLoad Load(const QString& runtimePackagePath,
                                              const QString& rasterFallbackPath = {},
                                              const RenderGraphPreviewSource& source = {});
    /// Draw the raster fallback instead of the requested package. Selection is queued between frames and
    /// the last drawable image is retained while the replacement prepares.
    void SetForceRaster(bool shouldForceRaster);
    /// Revoke the previous target immediately. Retire it after its consumers finish, keeping the display snapshot.
    void BeginTargetSession(const QString& choice);
    [[nodiscard]] bool CanCaptureTarget() const noexcept;
    /// Record later frames Direct, through the serial OrderedGraph control or through the MergedOrderedGraph
    /// candidate (RenderGraphActivation::SetExecution). Applied between frames to the drawing generation and to
    /// every generation that activates later, so a resize or reload keeps the mode. A graph outside the ordered
    /// profile keeps recording Direct and reports so in the status. The next frame is redrawn. GUI thread only.
    void SetExecution(graphics::renderer::RenderGraphExecution execution);
    /// The last mode passed to SetExecution; Direct before the first call.
    [[nodiscard]] graphics::renderer::RenderGraphExecution GetExecution() const noexcept;
    /// The drawing generation's latest lowering (RenderGraph::GetExecutionReport); a Direct report when no
    /// generation is active.
    [[nodiscard]] graphics::renderer::RenderGraphExecutionReport GetExecutionReport() const noexcept;
    [[nodiscard]] bool ShouldForceRaster() const noexcept;
    /// Choose the World display attachment by expanded name; empty selects the exported output.
    /// Missing targets retain the last image and report a diagnostic. Applies after producer completion.
    void SetOutputTarget(const QString& name);
    /// Whether the active final output directly resolves an enabled clustered deferred ToneMap
    /// and the graph camera can accept a view update.
    [[nodiscard]] bool CanAdjustRasterExposure() const noexcept;
    /// The authored ToneMap multiplier of the clustered deferred pass that draws the active output, before
    /// ViewDescription exposure; zero when no enabled clustered deferred ToneMap draws it, including before a
    /// generation is active. Pass it to ComputeReferenceDisplayExposure. GUI thread only.
    [[nodiscard]] foundation::float32 GetRasterToneMappingExposure() const noexcept;
    /// The curve of that ToneMap; Reinhard when GetRasterToneMappingExposure is zero. GUI thread only.
    [[nodiscard]] graphics::renderer::ToneCurve GetRasterToneCurve() const noexcept;
    /// Whether the active final output is drawn by a raster colour pass whose clustered deferred resolve honours
    /// ViewDescription::LightingView. Clustered forward graphs ignore lighting views.
    [[nodiscard]] bool CanShowLightingViews() const noexcept;
    [[nodiscard]] bool CanShowDefaultRasterLighting() const noexcept;
    /// Set the World viewport's session-local camera spotlight preference, initially off.
    void SetWorkLightEnabled(bool isEnabled);
    /// Set the World viewport's session-local opt-in to the clear-glass raster trial.
    void SetClearGlassEnabled(bool isEnabled);
    void SetDynamicGiEnabled(bool isEnabled);
    [[nodiscard]] bool IsDynamicGiEnabled() const noexcept;
    void SetScreenSpaceGiEnabled(bool isEnabled);
    [[nodiscard]] bool IsScreenSpaceGiEnabled() const noexcept;
    [[nodiscard]] bool IsClearGlassEnabled() const noexcept;
    [[nodiscard]] bool IsWorkLightEnabled() const noexcept;
    /// Whether the built-in raster graph is drawing its final output and can accept camera updates.
    [[nodiscard]] bool CanShowWorkLight() const noexcept;
    /// Whether to request the spotlight when submitting the live viewport camera.
    [[nodiscard]] bool ShouldShowWorkLight() const noexcept;
    /// Analytic lights of the retained World extraction, in extraction order; empty before one is set.
    [[nodiscard]] QVector<graphics::renderer::DirectLight> GetExtractionLights() const;
    /// True while a completed graph attachment is being copied for display.
    [[nodiscard]] bool IsCopyingOutput() const noexcept;
    /// Replace the World extraction. A new revision is prepared by the active graph and candidate.
    void SetExtraction(const RenderGraphExtraction& extraction);
    /// Whether the graph rejected this extraction revision during preparation.
    [[nodiscard]] bool WasExtractionRejected(foundation::uint64 revision) const noexcept;
    /// The World objects that lack per-draw values of the drawing generation, or of a replacement that failed for
    /// them; unavailable when every drawn object has its values or the generation's names file lists no fields.
    [[nodiscard]] RenderGraphUniformRepair GetUniformRepair() const;
    /// Replace only the camera and publication revision of the retained extraction.
    void SetCamera(const graphics::renderer::ViewDescription& view, foundation::uint64 revision);
    /// Replace the World Data of every external input. The shown frame keeps the records it was drawn with until a
    /// newer version is uploaded and compatible; WorldDataReady then asks for a new extraction or camera revision. An
    /// input that is left out reads an empty set. The records survive a device change.
    /// Call it before SetExtraction when both describe a changed World: an extraction with another ContentRevision is
    /// drawn only together with these records. A freeze or step keeps the records it started with.
    /// @param hasFailedReplacement Whether an input has no valid records for the changed World, so that its set still
    /// describes the previous one. The last complete image then stays until the next call.
    void SetWorldData(const QVector<WorldDataRecordSet>& records, bool hasFailedReplacement = false);
    /// What the shown frame read for one input, and why it does not read the newest version.
    [[nodiscard]] WorldDataRenderState GetWorldDataState(const QString& input) const;
    /// Replace the live pass values of render scripts. They take effect with the next extraction or camera revision and
    /// follow a replacement generation, which draws only once they are in place. Passes absent here use their authored
    /// inputs. No shader, resource or scene is rebuilt.
    void SetPassValues(const QVector<RenderGraphPassValue>& values);
    /// Passes whose latest value the drawing generation lacks or refused; they draw with their authored inputs.
    [[nodiscard]] const QStringList& GetRefusedPassValues() const noexcept;
    /// Order a copy of render-script results while handling ResultsReadable. See RenderGraphResultReader::Request.
    [[nodiscard]] bool RequestResults(foundation::uint64 request, const QJsonArray& ports, QString& outProblem);
    /// Drop one outstanding copy; ResultsRead is never emitted for it.
    void CancelResults(foundation::uint64 request);
    /// Order a copy of the virtual detector cells that the drawing graph measured for one scene. Call while handling
    /// ResultsReadable.
    /// @param sceneIdentity RenderScene::Identity that the completed frame must have drawn.
    /// @param outProblem Cause and repair when Unavailable; otherwise unchanged.
    [[nodiscard]] RenderGraphDetectorRequest RequestDetector(const QByteArray& sceneIdentity, QString& outProblem);
    /// Queue the owning viewport's drawable size (physical pixels before rendering scale).
    /// Applied between output consumers; zero suspends new submissions and keeps the image.
    void SetReferenceSize(const QSize& size);
    /// As SetReferenceSize, but allow a live viewport to fit oversized per-pixel ray buffers.
    /// Captures keep their exact requested reference through SetReferenceSize.
    void SetViewportSize(const QSize& drawable);
    /// Export extent of the generation the next frame will show (candidate first), or 0x0.
    [[nodiscard]] QSize GetTargetSize() const noexcept;
    /// Stop new submissions at a frame boundary. Work already submitted still drains.
    void SetPaused(bool isPaused);
    /// Publish the paused CPU image and its raw attachments without changing the live GPU generation.
    void PresentCpuStep(const CpuGraphImage& image,
                        const GraphFrameOrigin& origin,
                        const graphics::renderer::ViewDescription& view);
    [[nodiscard]] bool HasCpuStep() const noexcept;
    [[nodiscard]] bool IsPaused() const noexcept;
    /// Request one submission, waiting for the selected generation and World revision to become drawable.
    /// Returns false outside pause, while a frame is in flight or if the request cannot run.
    [[nodiscard]] bool Step();
    [[nodiscard]] bool IsStepping() const noexcept;
    /// Metadata of the published frame, independent of newer, pending or rejected generations.
    [[nodiscard]] RenderGraphCompletedRender GetPresentedRender() const noexcept;
    /// Borrow the graph for diagnostics between presentation and the next Tick. Null during replacement or submission.
    [[nodiscard]] const graphics::renderer::RenderGraph* GetPresentedGraphOrNull() const noexcept;
    /// Probe a normalized top-left position on the paused image. Completion emits DebugChanged.
    void InspectPixel(QPointF position);
    [[nodiscard]] bool IsReadingPixel() const noexcept;
    [[nodiscard]] QString GetPixelReport() const;
    /// Advance activation, preparation, rendering and the asynchronous copy without waiting.
    /// @param preparationMilliseconds Active caller work converting the current World/camera, in ms.
    /// @param work Prepare without drawing when hidden, or finish pending work while a capture uses the device.
    void Tick(foundation::float64 preparationMilliseconds = 0,
              RenderGraphPreviewWork work = RenderGraphPreviewWork::Render);
    [[nodiscard]] bool HasOpenSubmission() const noexcept;
    /// GUI-thread observer for frame stages and image-to-paint correlation.
    [[nodiscard]] ViewportFrameTrace& GetFrameTrace() noexcept;
    /// Completed output statistics; retained while preparation is pending or fails, reset on Detach.
    [[nodiscard]] const GraphViewportStatistics& GetStatistics() const noexcept;
    /// GUI-thread delivery of an accepted conversion. Worker execution is a separate series;
    /// only publicationMilliseconds contributes to owner-thread CPU work. Ignored after Detach.
    void RecordInspectionConversion(foundation::float64 workMilliseconds,
                                    foundation::float64 elapsedMilliseconds,
                                    foundation::float64 publicationMilliseconds) noexcept;

    /// Select shared-device GPU snapshots; CPU readback remains the explicit offscreen fallback.
    void SetDirectPresentation(bool shouldPresentDirectly) noexcept;
    /// Whether further Ticks advance something: a frame, a copy, a preparation or a requested package that Tick has not
    /// staged yet. Paused previews and requests that wait for a device or a nonzero reference size do not count.
    [[nodiscard]] bool HasPendingWork() const noexcept;
    /// Whether the presented scene needs more frames to draw its shadow maps; shadows are missing from the shown image
    /// until then. False without an active graph, and once a frame draws no more of them or is rejected.
    [[nodiscard]] bool HasPendingShadowMaps() const noexcept;
    /// True when the last published frame is a GPU snapshot; false for depth/readback display.
    [[nodiscard]] bool HasGpuFrame() const noexcept;
    [[nodiscard]] GraphDisplayFrames& GetDisplayFrames() noexcept;
    /// Lighting provenance of the last published graph image, including the readback route.
    [[nodiscard]] const WorldLightingFrame& GetPublishedLighting() const noexcept;
    /// Copy alongside the latest image or GPU read lease, before another frame can publish.
    [[nodiscard]] const GraphFrameOrigin& GetPublishedOrigin() const noexcept;
    /// The retained CPU image may predate the latest GPU publication.
    [[nodiscard]] const GraphFrameOrigin& GetImageOrigin() const noexcept;

    /// Last complete CPU fallback frame; direct presentation publishes through GetDisplayFrames.
    [[nodiscard]] const QImage& GetImage() const noexcept
    {
        return mImage;
    }
    /// Raw texels of the output GetImage was converted from; invalid until a CPU fallback frame
    /// is published. Unlike GetImage, HDR outputs keep their linear RGBA16F values.
    [[nodiscard]] const InspectedTexture& GetOutputTexture() const noexcept
    {
        return mOutputTexture;
    }
    /// Runtime package and raster fallback of the latest Load request; empty before one.
    [[nodiscard]] const QString& GetRequestedPackagePath() const noexcept;
    /// Whether the latest Load request named these packages, and the generation that draws next still comes from the
    /// bytes now stored at runtimePackagePath: it waits for the device, prepares or already draws. A repeated Load
    /// would then only draw the same package again from an empty history. False after a rejected load, preparation or
    /// resize, and on a failed device, where another Load can recover. Reads the package file. GUI thread only.
    [[nodiscard]] bool IsLoadingOrDrawing(const QString& runtimePackagePath, const QString& rasterFallbackPath) const;
    /// Package of the active graph, including a raster fallback when selected.
    [[nodiscard]] const QString& GetActivePackagePath() const noexcept;
    [[nodiscard]] const QString& GetRasterFallbackPath() const noexcept;
    /// Package selected for the latest attempted load, including a rejected raster fallback.
    [[nodiscard]] const QString& GetAttemptedPackagePath() const noexcept;
    /// True if a different, readable raster package can be selected by this preview.
    [[nodiscard]] bool HasRasterRecovery() const;
    /// First rejected World object's name or ID, empty when the latest extraction has no such object.
    [[nodiscard]] QString GetRejectedObjectName(const graphics::renderer::RenderGraphReport& report) const;
    /// Failure from the newest load when it stopped before staging. Empty after a successful decode and stage.
    [[nodiscard]] const QString& GetLoadProblem() const noexcept;
    /// The attached GPU session has stopped accepting work and must be recreated before retrying.
    [[nodiscard]] bool HasFailedDevice() const noexcept;
    /// Whether the engine raster package can be opened after resetting the preview.
    [[nodiscard]] bool HasReadableRasterFallback() const;
    /// True when the requested package draws and Force raster would replace it with the authored raster
    /// fallback (the engine default raster graph in the World viewport).
    [[nodiscard]] bool CanSwitchToRasterFallback() const noexcept;
    /// Claim the suggestion announced by SlowFramesDetected. Several viewports can present one preview, so only
    /// the first visible one should ask the user. True at most once per active package for the lifetime of this
    /// preview, and only while CanSwitchToRasterFallback; whatever the user answers, that package is not
    /// suggested again. GUI thread only.
    [[nodiscard]] bool TakeSlowFrameSuggestion();
    /// Replace the frame time that counts as slow, in milliseconds (default
    /// ViewportSlowFrameMonitor::DEFAULT_SLOW_FRAME_MILLISECONDS). Zero counts every frame; tests use it to reach a
    /// streak without a slow GPU. Invalid values preserve the threshold.
    void SetSlowFrameMilliseconds(foundation::float64 milliseconds) noexcept;
    /// Display attachment chosen by SetOutputTarget; empty selects the exported output.
    [[nodiscard]] const QString& GetOutputTarget() const noexcept;
    /// Whether a frame capture could capture one output of the active generation, judged without a device by
    /// FindRenderGraphCaptureProblem when the generation was loaded.
    /// @param resource Logical resource; ABSENT selects the generation's exported output, as the viewport does.
    /// @param outProblem Receives None when the route can be captured, otherwise why not; unchanged on false.
    /// @return False when no generation of GetRequestedPackagePath is active, for example while its first
    /// generation prepares or while the raster fallback is shown instead.
    [[nodiscard]] bool
    FindActiveCaptureProblem(foundation::uint32 resource,
                             graphics::renderer::RenderGraphCaptureProblem& outProblem) const noexcept;
    /// Activation serial whose frame is shown; 0 when nothing was presented.
    [[nodiscard]] foundation::uint64 GetPresentedGeneration() const noexcept
    {
        return mPresentedGeneration;
    }
    /// Extraction revision of the shown frame; 0 when nothing was presented.
    [[nodiscard]] foundation::uint64 GetPresentedRevision() const noexcept
    {
        return mPresentedRevision;
    }
    /// Camera the shown frame was rendered with: the conventional-depth view supplied with
    /// GetPresentedRevision, at the export extent of that frame. Overlays drawn over the image
    /// project through it so they stay on the pixels while newer cameras are still rendering.
    /// @return False when nothing was presented or that revision's view was not retained;
    /// outView is then unchanged.
    [[nodiscard]] bool TryGetPresentedView(graphics::renderer::ViewDescription& outView) const noexcept
    {
        if (mHasPresentedView == false)
        {
            return false;
        }
        outView = mPresentedView;
        return true;
    }
    [[nodiscard]] graphics::renderer::RenderGraphActivationReport GetReport() const noexcept;

    /// Provenance belonging to GetTargetCatalogue's active generation, never a pending candidate.
    /// Empty when no verified build identity was supplied or the selected package differs.
    /// Borrowed until activation/reset; copy it to retain a snapshot.
    [[nodiscard]] const RenderGraphPreviewSource& GetActiveSource() const noexcept;
    /// True when the active catalogue belongs to a completed presented frame in this device
    /// session and drawable extent. False during activation/resize until the new frame presents.
    [[nodiscard]] bool HasPresentedCatalogue() const noexcept;
    /// Textures of the active generation; empty before one is active.
    [[nodiscard]] const RenderGraphTargetCatalogue& GetTargetCatalogue() const noexcept;
    /// Suspend diagnostics while the texture viewer is hidden; cancels unfinished reads.
    /// The selection and last completed snapshot survive. Re-enabling requests a fresh snapshot.
    void SetInspectionEnabled(bool isEnabled) noexcept;
    /// Choose the texture the viewer reads back, by expanded resource name; empty stops reading.
    /// The name is resolved against each newly active generation, so a selection survives
    /// rebuilds while the texture still exists. When enabled, selection requests an immediate
    /// snapshot between frames; automatic refreshes are limited to four per second.
    /// Band readbacks use an independent GPU snapshot and do not hold up later rendering.
    void SetInspectedTarget(const QString& name);
    [[nodiscard]] const QString& GetInspectedTarget() const noexcept;
    /// Last read of the inspected texture; invalid when none completed or the texture was undefined.
    [[nodiscard]] const InspectedTexture& GetInspectedTexture() const noexcept
    {
        return mInspected;
    }
    /// Why the inspected texture is not shown; empty after a successful read.
    [[nodiscard]] const QString& GetInspectionStatus() const noexcept
    {
        return mInspectionStatus;
    }
    /// Metadata of the captured frame, independent of later presentations.
    [[nodiscard]] LUDUS_INLINE const TextureFrame& GetInspectedFrame() const noexcept
    {
        return mInspectedFrame;
    }
    /// Activation serial and World revision of the frame GetInspectedTexture came from.
    [[nodiscard]] foundation::uint64 GetInspectedGeneration() const noexcept
    {
        return mInspectedFrame.Generation;
    }
    [[nodiscard]] foundation::uint64 GetInspectedRevision() const noexcept
    {
        return mInspectedFrame.Revision;
    }
    /// Why the drawing generation's ray paths cannot be captured here; empty when they can.
    /// Capture needs an attached device, a drawn generation and a ray renderer, with native ray
    /// queries or software (compute) traversal: a raster selection (no ray pass, a GPU/API without
    /// the native queries the graph requires, or Force raster) reports unavailable, while that
    /// renderer keeps drawing and navigating normally.
    [[nodiscard]] QString DescribeRayPathCaptureProblem() const;
    /// Freeze the live graph for ray path inspection. Copies the graph camera, World revision,
    /// content revision (the capture graph's sampling seed), reference and output sizes, generation
    /// serial and identity of the drawing generation. While frozen, SetCamera no longer reaches the
    /// graph camera (the latest camera is kept for ThawRayPaths), the live graph submits no frames,
    /// and SetExtraction, a different reference size or a newly active generation marks the capture
    /// stale; the frozen capture is never mixed with newer inputs.
    /// @return False with outError (DescribeRayPathCaptureProblem) when ray paths cannot be captured.
    [[nodiscard]] bool FreezeRayPaths(QString& outError);
    /// Leave ray path inspection: release the capture and return the live graph to the latest
    /// World extraction and camera supplied while frozen. No effect when not frozen.
    void ThawRayPaths();
    [[nodiscard]] bool IsRayPathFrozen() const noexcept;
    /// Inputs copied by FreezeRayPaths; default values when not frozen.
    [[nodiscard]] const RayPathFreeze& GetRayPathFreeze() const noexcept;
    /// Report that the capture variant of the frozen generation is compiling.
    void BeginRayPathBuild();
    /// Report that compiling the capture variant failed, or that capture is unavailable.
    void FailRayPathCapture(const QString& reason, bool isUnavailable = false);
    /// Trace a compiled diagnostic capture package of the frozen generation in its own graph,
    /// with the frozen extraction and camera; Tick advances it between frames without waiting.
    /// @param packagePath `.lurgrd` written by `render-graph ray-path-capture`, at most MAX_PACKAGE_BYTES.
    /// @param pixel Normalized position in the exported output, [0, 1), top row zero.
    /// @param target Node whose ray pass is traced, or the whole graph.
    /// @param sampleCount Progressive samples to record.
    /// @return False when not frozen or the run cannot begin; GetRayPathCapture reports why.
    [[nodiscard]] bool StartRayPathCapture(const QString& packagePath,
                                           foundation::math::Vector2 pixel,
                                           const RayPathTarget& target,
                                           foundation::uint32 sampleCount);
    /// The capture of the frozen generation and its decoded results.
    [[nodiscard]] const RayPathCapture& GetRayPathCapture() const noexcept;
    /// Why the frozen capture no longer matches the World, viewport or graph; empty while current.
    [[nodiscard]] const QString& GetRayPathStaleReason() const noexcept;
    /// Human-readable state, distinguishing the shown frame from a pending or failed candidate.
    [[nodiscard]] QString GetStatus() const;
    /// World-facing progress or error text; empty after a successful frame. When pixels of a ray pass latched the
    /// graph's failure colour, it names the pass, the pixel count and the main failure reason, after any progress
    /// text (the active graph keeps drawing while its first frame is presented or a replacement prepares). It also
    /// names the external World Data inputs that the drawn frame reads as empty (DescribeEmptyExternalInputs).
    [[nodiscard]] QString GetDisplayStatus() const;
    /// Explanation of the last presented indirect-diffuse view, empty for other graph outputs.
    [[nodiscard]] QString GetPresentedIndirectDiffuseStatus() const;
    [[nodiscard]] foundation::usize GetSurfaceChartDrawCount() const noexcept;
    /// Draws of the active graph sampling the baked probe volume; zero without a deferred Baked Lighting pass.
    [[nodiscard]] foundation::usize GetProbeReceiverDrawCount() const noexcept;
    /// World features the latest extraction uses that the active graph does not render; zero without an active graph.
    /// See DescribeUnrenderedWorldFeatures.
    [[nodiscard]] graphics::renderer::WorldFeatureMask GetUnrenderedWorldFeatures() const noexcept;
    /// Warning for the drawing graph, with its verified configuration name when available.
    [[nodiscard]] QString GetWorldFeatureWarning() const;
    /// How much of a World feature the active graph draws (RenderGraph::GetWorldFeatureSupport). False, leaving
    /// outSupport unchanged, without an active graph.
    [[nodiscard]] bool GetWorldFeatureSupport(graphics::renderer::WorldFeature feature,
                                              graphics::renderer::WorldFeatureSupport& outSupport) const noexcept;
    /// How one World object takes part in each role of the active graph (RenderGraph::GetSceneParticipation).
    /// @param objectId PreviewObject::Id or PreviewAnalyticSurface::Id, the World entity key.
    /// @param outRows Empty when that extraction does not draw the object; unchanged on failure.
    /// @return False without an active graph, or when the extraction's objects are no longer known.
    [[nodiscard]] bool GetObjectParticipation(graphics::renderer::SceneExtraction extraction,
                                              const QString& objectId,
                                              QVector<RenderGraphParticipationRow>& outRows) const;
    /// Members, pass service and pass work of one extraction of the active graph; SceneRevision is zero without one.
    [[nodiscard]] graphics::renderer::SceneParticipationReport
    GetSceneParticipationReport(graphics::renderer::SceneExtraction extraction) const noexcept;
    /// Find a drawing receiver to inspect, preferring a false negative, then a culled source, then a retained one.
    /// Resolves only on request against this generation's World names. Empty if none is addressable.
    [[nodiscard]] QString FindCameraExample() const;
    /// Changes whenever GetObjectParticipation may answer differently. Cheap enough to compare each tick.
    [[nodiscard]] QByteArray GetParticipationIdentity() const;
    /// Pixels and main reason of the latched failure colour, or empty; part of GetDisplayStatus.
    [[nodiscard]] LUDUS_INLINE const QString& GetFailureText() const noexcept
    {
        return mFailureText;
    }

Q_SIGNALS:
    /// A replacement generation became the drawing one. A new camera revision set in this signal is its first frame.
    void GenerationActivated(quint64 generation);
    /// No frame is open: the drawing generation's outputs hold this completed render until the next submission.
    void ResultsReadable(const ludus::editor::RenderGraphCompletedRender& completed);
    /// A copy ordered with RequestResults finished or failed.
    void ResultsRead(const ludus::editor::RenderGraphResultValues& values);
    /// The cells ordered with RequestDetector, as LUDUS_DETECTOR_MAX_CELLS records; empty when the copy failed.
    void DetectorRead(const QByteArray& records);
    /// Every outstanding copy was dropped with its device or target.
    void ResultsDropped();
    void PreparingSubmission();
    /// Exact cooked-package SHA-256 of the graph that submitted this frame.
    void SubmissionRecorded(const QByteArray& runtimeIdentity);
    /// A new complete GPU snapshot or CPU fallback image replaced the presented frame.
    void FramePresented();
    /// A pause, step or pixel request changed state.
    void DebugChanged();
    /// Activation or candidate state changed; the status text may differ.
    void Changed();
    /// A new generation became active; GetTargetCatalogue may list other textures.
    void TargetsChanged();
    /// GetInspectedTexture or GetInspectionStatus changed.
    void TargetInspected();
    /// Records of SetWorldData can be drawn. Offer a new extraction or camera revision, which binds them.
    void WorldDataReady();
    /// The freeze, its staleness or the ray path capture's state changed.
    void RayPathCaptureChanged();
    /// ViewportSlowFrameMonitor::SLOW_FRAME_STREAK consecutive frames of the active ray generation each took at
    /// least the slow-frame threshold, from the camera update before submission to presentation, and its raster
    /// fallback has not been suggested yet. Emitted after the tick that presented the last of them, again after
    /// every further streak until a viewport claims it with TakeSlowFrameSuggestion.
    /// @param frameMilliseconds Mean frame time of the streak in milliseconds.
    void SlowFramesDetected(foundation::float64 frameMilliseconds);

private:
    struct State;
    [[nodiscard]] bool initializeActivation(graphics::rhi::DeviceHandle device);
    [[nodiscard]] RenderGraphPreviewLoad stage();
    void tick(RenderGraphPreviewWork work);
    /// Read the failure summaries of the active generation's ray passes in turn and name the main reason.
    void pollFailures();
    void advance(bool shouldSubmitFrame);
    /// Hand SetPassValues to the drawing generation before its next update.
    void applyPassValues();
    /// Deliver finished result copies.
    void serviceResults();
    void dropResults();
    void submitFrame(graphics::renderer::RenderGraph& inoutGraph,
                     foundation::uint64 generation,
                     foundation::uint64 drawableRevision);
    void finishCopy();
    void retainTargetImage() noexcept;
    void finishDisplayCopy();
    void publishFrame(bool isGpuFrame = false);
    [[nodiscard]] bool beginInspection();
    void finishInspection();
    void setStatus(const QString& text);
    void markRayPathStale(const QString& reason);

    foundation::UniquePtr<State> mState;
    QImage mImage;
    GraphFrameOrigin mPublishedOrigin;
    GraphFrameOrigin mImageOrigin;
    InspectedTexture mOutputTexture;
    foundation::uint64 mPresentedGeneration = 0;
    foundation::uint64 mPresentedRevision = 0;
    graphics::renderer::ViewDescription mPresentedView{};
    bool mHasPresentedView = false;
    foundation::uint64 mPresentedSession = 0;
    QString mStatus;
    QString mPresentedIndirectDiffuseStatus;
    /// GetFailureText: the main latched failure of the active generation, or empty.
    QString mFailureText;
    InspectedTexture mInspected;
    QString mInspectionStatus;
    TextureFrame mInspectedFrame;
};
} // namespace ludus::editor
