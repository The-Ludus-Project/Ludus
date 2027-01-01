#include "internal/graph_comparison_run.h"

#include "internal/captured_image_view.h"
#include "internal/reference_capture_window.h"
#include "internal/reference_comparison.h"
#include "internal/render_graph_capture_profile.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;

QString DescribeExtent(const QSize& size)
{
    return QStringLiteral("%1 × %2").arg(size.width()).arg(size.height());
}

QString MakeFilenameComponent(QString text, const QString& fallback)
{
    // Bound each component so even three UTF-8 names and the difference suffix fit in a filename.
    constexpr qsizetype MAXIMUM_COMPONENT_UNITS = 24;
    const QRegularExpression unsafe(QStringLiteral("[^\\p{L}\\p{N}\\p{M}_-]+"));
    text.replace(unsafe, QStringLiteral("-"));
    text.truncate(MAXIMUM_COMPONENT_UNITS);
    if (text.isEmpty() == false && text.back().isHighSurrogate() == true)
    {
        text.chop(1);
    }
    return text.isEmpty() == true ? fallback : text;
}

QString MakeCandidateStem(qsizetype index, const RenderGraphCaptureTarget& target)
{
    constexpr int32 DECIMAL_BASE = 10;
    QString graph = QFileInfo(target.Library).fileName();
    const QString sourceSuffix = QStringLiteral(".lurender.json");
    if (graph.endsWith(sourceSuffix) == true)
    {
        graph.chop(sourceSuffix.size());
    }
    return QStringLiteral("%1-%2--%3--%4")
        .arg(index + 1, 2, DECIMAL_BASE, QLatin1Char('0'))
        .arg(MakeFilenameComponent(graph, QStringLiteral("graph")),
             MakeFilenameComponent(target.Configuration, QStringLiteral("unknown-configuration")),
             MakeFilenameComponent(target.Output, QStringLiteral("final-output")));
}

RenderGraphCaptureTarget DescribeRuntimeTarget(const QString& path, const QString& output)
{
    const QString configuration =
        path == GetDefaultRenderGraphRuntime() ? QStringLiteral("Default") : QStringLiteral("Unknown configuration");
    return {QFileInfo(path).completeBaseName(), configuration, output, true};
}

QByteArray ReadPackageIdentity(const QString& path)
{
    if (path.isEmpty() == true)
    {
        return {};
    }
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (file.open(QIODevice::ReadOnly) == false || hash.addData(&file) == false)
    {
        return {};
    }
    return hash.result();
}

QByteArray ReadBuiltPackageIdentity(const QString& path)
{
    const QFileInfo file(path);
    if (file.isFile() == false || file.canonicalFilePath() != path ||
        file.size() > RenderGraphPreview::MAX_PACKAGE_BYTES)
    {
        return {};
    }
    return ReadPackageIdentity(path);
}

bool HasReferenceSamples(BorrowedView<const renderer::ReferencePixel> pixels)
{
    for (usize i = 0; i < pixels.GetSize(); ++i)
    {
        if (pixels[i].Samples != 0)
        {
            return true;
        }
    }
    return false;
}
} // namespace

QString GetGraphComparisonBaselineName(GraphComparisonBaselineKind kind)
{
    switch (kind)
    {
        case GraphComparisonBaselineKind::Reference:
            return QStringLiteral("rt1");
        case GraphComparisonBaselineKind::DisplayImage:
            return QStringLiteral("image");
        case GraphComparisonBaselineKind::FirstCandidate:
            return QStringLiteral("graph");
        case GraphComparisonBaselineKind::None:
            break;
    }
    return QStringLiteral("none");
}

GraphComparisonRun::~GraphComparisonRun()
{
    Stop();
}

bool GraphComparisonRun::Start(RenderPreview& inoutPreview,
                               RendererWorkspace& inoutWorkspace,
                               const ViewportReferenceSettings& settings,
                               const QVector<GraphComparisonCandidate>& candidates,
                               const GraphComparisonBaseline& baseline,
                               const QString& directory,
                               QString& outError)
{
    RenderGraphPreview* graphOrNull = inoutWorkspace.GetPreviewOrNull();
    if (IsRunning() == true || inoutPreview.HasDevice() == false || graphOrNull == nullptr ||
        candidates.isEmpty() == true)
    {
        outError = QStringLiteral("Open a World with a ready project graph and add a candidate.");
        return false;
    }
    const ViewportRasterSource source = GetViewportRasterSource(*graphOrNull);
    QByteArray identity;
    if (ViewportGraphCapture::ReadGenerationIdentity(source, identity, outError) == false)
    {
        return false;
    }
    QVector<GraphComparisonCandidate> frozen = candidates;
    const QMap<QString, QString> packages = inoutWorkspace.GetBuiltGraphPackages();
    for (GraphComparisonCandidate& candidate : frozen)
    {
        if (candidate.BuiltPackage.isEmpty() == true)
        {
            continue;
        }
        const QString folder = packages.key(candidate.BuiltPackage);
        candidate.BuiltIdentity =
            folder.isEmpty() == true ? QByteArray{} : ReadBuiltPackageIdentity(candidate.BuiltPackage);
        if (candidate.BuiltIdentity.isEmpty() == true ||
            candidate.Target.Library != folder + QLatin1Char('/') + DEFAULT_RENDER_GRAPH_ROOT)
        {
            outError =
                QStringLiteral("Build and preview %1 again, then reopen Compare with…").arg(candidate.Target.Library);
            return false;
        }
        if (candidate.IsDisplayFrame == false)
        {
            ViewportRasterSource built;
            built.PackagePath = candidate.BuiltPackage;
            QString configuration;
            if (ViewportGraphCapture::ReadGenerationIdentity(built,
                                                             candidate.BuiltGeneration,
                                                             outError,
                                                             &configuration) == false)
            {
                return false;
            }
            if (configuration.isEmpty() == false)
            {
                candidate.BuiltRayTarget = {QString(DEFAULT_RENDER_GRAPH_ROOT), configuration, {}, true, folder};
            }
        }
    }
    const bool hasDisplayBaseline = baseline.Kind == GraphComparisonBaselineKind::DisplayImage;
    if (hasDisplayBaseline == true && baseline.DisplayImage.isNull() == true)
    {
        outError = QStringLiteral("Choose a readable display image as the baseline, or choose another baseline.");
        return false;
    }
    const QSize extent = hasDisplayBaseline == true
                             ? baseline.DisplayImage.size()
                             : ComputeReferenceExtent(inoutPreview.GetDrawableSize(), settings.LongSide);
    if (extent.isEmpty() == true)
    {
        outError =
            QStringLiteral("Wait for the World viewport to draw, or supply a display baseline with a fixed extent.");
        return false;
    }
    renderer::ViewDescription view;
    if (inoutPreview.DescribeConventionalView(static_cast<uint32>(extent.width()),
                                              static_cast<uint32>(extent.height()),
                                              view,
                                              outError) == false)
    {
        return false;
    }
    view.WorldGrid.IsVisible = false;
    if (baseline.Kind == GraphComparisonBaselineKind::Reference)
    {
        if (mReference.Start(inoutPreview.GetDevice(),
                             inoutPreview.GetSurface(),
                             inoutPreview.Scene(),
                             view,
                             extent,
                             settings,
                             outError) == false)
        {
            return false;
        }
    }
    else if (hasDisplayBaseline == true && WritePngAtomically(QDir(directory).filePath(QStringLiteral("baseline.png")),
                                                              baseline.DisplayImage,
                                                              outError) == false)
    {
        return false;
    }
    mWorkspace = &inoutWorkspace;
    mDevice = inoutPreview.GetDevice();
    mSurface = inoutPreview.GetSurface();
    mScene = inoutPreview.Scene();
    mView = view;
    mExtent = extent;
    mViewportSource = source;
    mViewportPackageIdentity = ReadPackageIdentity(source.PackagePath);
    mViewportFallbackIdentity = ReadPackageIdentity(source.FallbackPath);
    mViewportConfiguration = inoutWorkspace.GetConfiguration();
    mGenerationIdentity = identity;
    mSettings = settings;
    mCandidates = Move(frozen);
    RenderGraphCaptureTarget viewportTarget = DescribeRuntimeTarget(source.PackagePath, source.OutputTarget);
    const RenderGraphPreviewSource& active = graphOrNull->GetActiveSource();
    if (active.RuntimeIdentity.isEmpty() == false && active.RuntimeIdentity == mViewportPackageIdentity.toHex())
    {
        if (active.RootFile.isEmpty() == false)
        {
            const QString folder = QFileInfo(active.ModelDirectory).fileName();
            viewportTarget.Library =
                folder.isEmpty() == true ? active.RootFile : folder + QLatin1Char('/') + active.RootFile;
        }
        if (active.Configuration.isEmpty() == false)
        {
            viewportTarget.Configuration = active.Configuration;
        }
    }
    for (GraphComparisonCandidate& candidate : mCandidates)
    {
        if (candidate.HasSavedTarget == false)
        {
            candidate.Target = viewportTarget;
        }
    }
    mBaselineKind = baseline.Kind;
    mDisplayBaseline = hasDisplayBaseline == true ? baseline.DisplayImage : QImage{};
    mBaselineSource = hasDisplayBaseline == true ? baseline.Source : QString{};
    mBaselineCapture = {};
    mBaselineTargetSamples = 0;
    switch (baseline.Kind)
    {
        case GraphComparisonBaselineKind::Reference:
            mBaselineState = QStringLiteral("rendering");
            break;
        case GraphComparisonBaselineKind::DisplayImage:
            mBaselineState = QStringLiteral("supplied");
            break;
        case GraphComparisonBaselineKind::FirstCandidate:
            mBaselineState = QStringLiteral("pending");
            break;
        case GraphComparisonBaselineKind::None:
            mBaselineState = QStringLiteral("none");
            break;
    }
    mBaselineError.clear();
    mDirectory = directory;
    mReferenceInfo = {};
    mReferencePixels = {};
    mResults = {};
    mCandidateIndex = 0;
    mHasRequestedCandidate = false;
    mPhase = baseline.Kind == GraphComparisonBaselineKind::Reference ? Phase::Reference : Phase::NextCandidate;
    mStatus = QStringLiteral("Frozen World and camera at %1.").arg(DescribeExtent(extent));
    writeManifest(QStringLiteral("running"));
    mPreview = &inoutPreview;
    mPreview->BeginGpuCapture();
    return true;
}

void GraphComparisonRun::Service()
{
    const RenderGraphPreview* graphOrNull = mWorkspace.isNull() == true ? nullptr : mWorkspace->GetPreviewOrNull();
    if (mPreview.isNull() == true || mPreview->HasOpenViewportSubmission() == true ||
        (graphOrNull != nullptr && graphOrNull->HasOpenSubmission() == true))
    {
        return;
    }
    switch (mPhase)
    {
        case Phase::Idle:
            return;
        case Phase::Reference: {
            const ViewportReferencePhase phase = mReference.Service(REFERENCE_SERVICE_BUDGET_NANOSECONDS);
            if (phase == ViewportReferencePhase::Complete || phase == ViewportReferencePhase::Failed)
            {
                finishReference();
                return;
            }
            renderer::ReferenceCaptureInfo progress;
            const uint32 samples = mReference.GetInfo(progress) == true ? progress.MinimumSamples : 0;
            mStatus = QStringLiteral("RT1 baseline · %1 / %2 samples/pixel.").arg(samples).arg(mSettings.Samples);
            return;
        }
        case Phase::NextCandidate:
            if (mCandidateIndex == mCandidates.size())
            {
                finishRun(QStringLiteral("finished"), QStringLiteral("All candidates processed."));
                return;
            }
            mPhase = Phase::PreparingCandidate;
            break;
        case Phase::PreparingCandidate:
            break;
        case Phase::Graph: {
            const renderer::RenderGraphCapturePhase phase = mGraph.Service();
            if (phase == renderer::RenderGraphCapturePhase::Complete ||
                phase == renderer::RenderGraphCapturePhase::Failed)
            {
                finishCandidate(phase == renderer::RenderGraphCapturePhase::Complete ? QStringLiteral("complete")
                                                                                     : QStringLiteral("failed"),
                                mGraph.GetError());
                return;
            }
            const renderer::RenderGraphCaptureInfo info = mGraph.GetInfo();
            mStatus = QStringLiteral("%1 · %2 / %3 invocations including warm-up.")
                          .arg(mCandidates.at(mCandidateIndex).LabelPrefix +
                               mCandidates.at(mCandidateIndex).Target.GetLabel())
                          .arg(info.SubmittedSamples)
                          .arg(info.TargetSamples);
            return;
        }
        case Phase::DisplayFrame: {
            const ViewportRasterPhase phase = mRaster.Service();
            if (phase == ViewportRasterPhase::Complete || phase == ViewportRasterPhase::Failed)
            {
                finishCandidate(phase == ViewportRasterPhase::Complete ? QStringLiteral("complete")
                                                                       : QStringLiteral("failed"),
                                mRaster.GetError());
            }
            return;
        }
    }
    prepareCandidate();
}

void GraphComparisonRun::finishReference()
{
    QString error;
    const bool hasFailed = mReference.GetPhase() == ViewportReferencePhase::Failed;
    mBaselineState = hasFailed == true ? QStringLiteral("failed") : QStringLiteral("complete");
    mBaselineError = mReference.GetError();
    if (mReference.GetInfo(mReferenceInfo) == false || mReference.CopyPixels(mReferencePixels, error) == false ||
        HasReferenceSamples({mReferencePixels.GetData(), mReferencePixels.GetSize()}) == false)
    {
        mBaselineState = QStringLiteral("failed");
        mBaselineError = mBaselineError.isEmpty() == false ? mBaselineError : error;
        finishRun(QStringLiteral("failed"),
                  QStringLiteral("The baseline has no readable samples. %1").arg(mBaselineError));
        return;
    }
    if (mReference.Save(QDir(mDirectory).filePath(QStringLiteral("baseline.luhdr")), error) == false)
    {
        mBaselineError = error;
        finishRun(QStringLiteral("failed"), error);
        return;
    }
    mReference.Release();
    mPhase = Phase::NextCandidate;
}

void GraphComparisonRun::prepareCandidate()
{
    const GraphComparisonCandidate& candidate = mCandidates.at(mCandidateIndex);
    mStatus = QStringLiteral("Preparing %1.").arg(candidate.LabelPrefix + candidate.Target.GetLabel());
    ViewportRasterSource source = mViewportSource;
    QString profile;
    QString error;
    if (mWorkspace.isNull() == true)
    {
        finishRun(QStringLiteral("stopped"), QStringLiteral("The graph workspace closed."));
        return;
    }
    if (candidate.BuiltPackage.isEmpty() == false)
    {
        source = {};
        source.PackagePath = candidate.BuiltPackage;
        if (ReadBuiltPackageIdentity(source.PackagePath) != candidate.BuiltIdentity)
        {
            finishCandidate(QStringLiteral("failed"), QStringLiteral("This graph changed. Start a new comparison."));
            return;
        }
    }
    const bool isBuiltRay = candidate.BuiltRayTarget.BuiltFolder.isEmpty() == false;
    if (isBuiltRay == true || (candidate.BuiltPackage.isEmpty() == true && candidate.HasSavedTarget == true))
    {
        const QByteArray& generation = isBuiltRay == true ? candidate.BuiltGeneration : mGenerationIdentity;
        const RenderGraphCaptureTarget& target = isBuiltRay == true ? candidate.BuiltRayTarget : candidate.Target;
        RenderGraphLibraryCapture* libraryOrNull = mWorkspace->GetLibraryCaptureOrNull();
        if (libraryOrNull == nullptr)
        {
            finishCandidate(QStringLiteral("failed"),
                            QStringLiteral("Build the project graph before capturing libraries."));
            return;
        }
        const bool isRequested =
            libraryOrNull->GetGenerationIdentity() == generation && libraryOrNull->GetTarget() == target;
        if (mHasRequestedCandidate == false && libraryOrNull->IsReadyFor(generation, target) == false)
        {
            if (mWorkspace->IsJobActive() == false)
            {
                mHasRequestedCandidate = true;
                libraryOrNull->Request(generation, target);
            }
            return;
        }
        if (isRequested == false || libraryOrNull->GetState() == LibraryCaptureState::Failed)
        {
            finishCandidate(
                QStringLiteral("failed"),
                isRequested == true
                    ? libraryOrNull->GetError()
                    : QStringLiteral(
                          "The capture build request was replaced. Start a new run after other graph jobs finish."));
            return;
        }
        if (libraryOrNull->IsReadyFor(generation, target) == false)
        {
            return;
        }
        source = {};
        source.PackagePath = libraryOrNull->GetPackagePath();
        // A root capture recooks the selected configuration alongside its optional higher-budget profile.
        if (isBuiltRay == true && ReadBuiltPackageIdentity(source.PackagePath) != candidate.BuiltIdentity)
        {
            finishCandidate(QStringLiteral("failed"),
                            QStringLiteral("The capture build differs from the selected graph. "
                                           "Build & Preview it again and restart the comparison."));
            return;
        }
        source.OutputTarget =
            target.IsRootConfiguration == true ? target.Output : QString::fromLatin1(LIBRARY_CAPTURE_EXPORT);
        if (source.OutputTarget.isEmpty() == false && ViewportGraphCapture::FindExportResource(source.PackagePath,
                                                                                               source.OutputTarget,
                                                                                               source.OutputResource,
                                                                                               error) == false)
        {
            finishCandidate(QStringLiteral("failed"), error);
            return;
        }
        profile = libraryOrNull->GetProfilePath();
    }
    else if (candidate.BuiltPackage.isEmpty() == true)
    {
        RenderGraphCaptureProfile* profileOrNull = mWorkspace->GetCaptureProfileOrNull();
        if (candidate.IsDisplayFrame == false && profileOrNull != nullptr)
        {
            if (mWorkspace->GetConfiguration() != mViewportConfiguration)
            {
                finishCandidate(
                    QStringLiteral("failed"),
                    QStringLiteral(
                        "The viewport configuration changed. "
                        "Select a saved root configuration row to capture it independently of the viewport."));
                return;
            }
            if (mHasRequestedCandidate == false && profileOrNull->IsReadyFor(mGenerationIdentity) == false)
            {
                if (mWorkspace->IsJobActive() == false)
                {
                    mHasRequestedCandidate = true;
                    profileOrNull->Request(mGenerationIdentity);
                }
                return;
            }
            if (profileOrNull->GetGenerationIdentity() != mGenerationIdentity ||
                profileOrNull->GetState() == CaptureProfileState::Failed)
            {
                finishCandidate(QStringLiteral("failed"),
                                profileOrNull->GetError().isEmpty() == false
                                    ? profileOrNull->GetError()
                                    : QStringLiteral("The capture profile request was replaced. Start a new run."));
                return;
            }
            if (profileOrNull->IsReadyFor(mGenerationIdentity) == false)
            {
                return;
            }
            profile = profileOrNull->GetPackagePath();
        }
        if (mViewportPackageIdentity.isEmpty() == true ||
            ReadPackageIdentity(source.PackagePath) != mViewportPackageIdentity ||
            (candidate.IsDisplayFrame == true && ReadPackageIdentity(source.FallbackPath) != mViewportFallbackIdentity))
        {
            finishCandidate(QStringLiteral("failed"),
                            QStringLiteral("The frozen viewport package is unavailable. "
                                           "Build and start a new run, or add a saved root configuration row."));
            return;
        }
    }
    startCandidate(source, profile);
}

void GraphComparisonRun::startCandidate(const ViewportRasterSource& source, const QString& profile)
{
    GraphComparisonCandidate& candidate = mCandidates[mCandidateIndex];
    QString error;
    QSize extent;
    bool isLoaded = false;
    if (candidate.IsDisplayFrame == false)
    {
        renderer::RenderGraphCaptureProblem problem{};
        isLoaded = mGraph.Load(mDevice,
                               mSurface,
                               source,
                               profile,
                               mExtent,
                               candidate.Samples,
                               extent,
                               error,
                               {},
                               {},
                               {},
                               &problem);
        if (isLoaded == false && candidate.IsAutomatic == true &&
            problem == renderer::RenderGraphCaptureProblem::RasterRoute)
        {
            candidate.IsDisplayFrame = true;
            candidate.Samples = 0;
            candidate.ExpectedBounces = 0;
            error.clear();
        }
    }
    if (candidate.IsDisplayFrame == true)
    {
        isLoaded = mRaster.Load(mDevice, mSurface, source, mExtent, extent, error);
    }
    if (isLoaded == true && candidate.BuiltPackage.isEmpty() == false &&
        ReadBuiltPackageIdentity(candidate.BuiltPackage) != candidate.BuiltIdentity)
    {
        finishCandidate(QStringLiteral("failed"), QStringLiteral("This graph changed. Start a new comparison."));
        return;
    }
    if (isLoaded == false)
    {
        finishCandidate(QStringLiteral("failed"), error);
        return;
    }
    if (extent != mExtent)
    {
        finishCandidate(QStringLiteral("failed"),
                        QStringLiteral("The graph produces %1 at the frozen %2 extent. Choose a full-size graph "
                                       "output or author it at scale 1.")
                            .arg(DescribeExtent(extent), DescribeExtent(mExtent)));
        return;
    }
    const bool hasStarted =
        candidate.IsDisplayFrame == true ? mRaster.Begin(mScene, mView, error) : mGraph.Begin(mScene, mView, error);
    if (hasStarted == false)
    {
        finishCandidate(QStringLiteral("failed"), error);
        return;
    }
    mPhase = candidate.IsDisplayFrame == true ? Phase::DisplayFrame : Phase::Graph;
}

void GraphComparisonRun::finishCandidate(const QString& state, const QString& message)
{
    const GraphComparisonCandidate& candidate = mCandidates.at(mCandidateIndex);
    const QDir directory(mDirectory);
    RenderGraphCaptureTarget target = candidate.Target;
    if (mPhase == Phase::DisplayFrame && candidate.HasSavedTarget == false &&
        mRaster.GetRenderedPackagePath().isEmpty() == false &&
        mRaster.GetRenderedPackagePath() != mViewportSource.PackagePath)
    {
        target = DescribeRuntimeTarget(mRaster.GetRenderedPackagePath(), mViewportSource.OutputTarget);
    }
    const QString stem = MakeCandidateStem(mCandidateIndex, target);
    const QString imageName = stem + QStringLiteral(".png");
    QJsonObject result{
        {QStringLiteral("label"), candidate.LabelPrefix + target.GetLabel()},
        {QStringLiteral("state"), state},
        {QStringLiteral("message"), message},
        {QStringLiteral("requestedSamples"), static_cast<qint64>(candidate.Samples)},
        {QStringLiteral("expectedBounces"), static_cast<qint64>(candidate.ExpectedBounces)},
        {QStringLiteral("actualBounces"), QJsonValue::Null},
        {QStringLiteral("mode"),
         candidate.IsDisplayFrame == true ? QStringLiteral("display_frame") : QStringLiteral("accumulation")},
    };
    if (candidate.BuiltIdentity.isEmpty() == false)
    {
        result.insert(QStringLiteral("cookedPackageSha256"), QString::fromLatin1(candidate.BuiltIdentity.toHex()));
    }
    const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
    QImage image;
    QString error;
    if (mPhase == Phase::Graph && mGraph.GetPixels().IsEmpty() == false)
    {
        const QString captureName = stem + QStringLiteral(".lurgcap");
        result.insert(QStringLiteral("warmupSamples"), static_cast<qint64>(graph.WarmupSamples));
        result.insert(QStringLiteral("targetInvocations"), static_cast<qint64>(graph.TargetSamples));
        result.insert(QStringLiteral("minimumCommittedInvocations"), static_cast<qint64>(graph.MinimumSamples));
        result.insert(QStringLiteral("submittedInvocations"), static_cast<qint64>(graph.SubmittedSamples));
        result.insert(QStringLiteral("failedPixels"), static_cast<qint64>(graph.FailedPixels));
        result.insert(QStringLiteral("authoredAccumulationLimit"), static_cast<qint64>(graph.AuthoredLimit));
        result.insert(QStringLiteral("outputResource"), static_cast<qint64>(graph.Output));
        image = mGraph.MakeDisplayImage();
        if (mGraph.Save(directory.filePath(captureName), error) == true)
        {
            result.insert(QStringLiteral("image"), imageName);
            result.insert(QStringLiteral("capture"), captureName);
        }
    }
    else if (mPhase == Phase::DisplayFrame && mRaster.GetImage().isNull() == false)
    {
        image = mRaster.GetImage();
        result.insert(QStringLiteral("renderedFrames"), static_cast<qint64>(mRaster.GetFrameCount()));
        result.insert(QStringLiteral("wasStillAccumulating"), mRaster.WasStillAccumulating());
        if (WritePngAtomically(directory.filePath(imageName), image, error) == true)
        {
            result.insert(QStringLiteral("image"), imageName);
        }
    }
    if (error.isEmpty() == false)
    {
        result.insert(QStringLiteral("exportError"), error);
    }
    const bool isBaselineRow = mBaselineKind == GraphComparisonBaselineKind::FirstCandidate && mCandidateIndex == 0;
    if (isBaselineRow == true)
    {
        result.insert(QStringLiteral("isBaseline"), true);
        result.insert(QStringLiteral("summary"),
                      image.isNull() == true
                          ? QStringLiteral("Baseline · no image, so the other outputs have no metrics.")
                          : QStringLiteral("Baseline · the other outputs are measured against this image."));
        keepCandidateBaseline(image, state, message.isEmpty() == false ? message : error);
    }
    else if (image.isNull() == false && mBaselineKind != GraphComparisonBaselineKind::None)
    {
        ReferenceComparison comparison;
        QImage difference;
        const bool hasReferenceFailed =
            mBaselineState == QStringLiteral("failed") || mBaselineState == QStringLiteral("partial");
        const bool hasMetrics = compareCandidate(image, comparison, difference, error);
        if (hasMetrics == true)
        {
            result.insert(QStringLiteral("metrics"), MakeReferenceComparisonJson(comparison));
            const QString space = comparison.Space == ReferenceComparisonSpace::Linear
                                      ? QStringLiteral("Scene-linear RGB")
                                      : QStringLiteral("sRGB display");
            const bool isDiagnostic = hasReferenceFailed == true || state != QStringLiteral("complete") ||
                                      (candidate.IsDisplayFrame == true && mRaster.WasStillAccumulating() == true);
            const QString against = mBaselineKind == GraphComparisonBaselineKind::FirstCandidate
                                        ? QStringLiteral(" · vs %1")
                                              .arg(mResults.at(0).toObject().value(QStringLiteral("label")).toString())
                                        : QString{};
            result.insert(
                QStringLiteral("summary"),
                QStringLiteral("%1%2 · %3 pixels · MAE %4 · RMSE %5 · max %6 · luminance bias %7")
                    .arg(space + against, isDiagnostic == true ? QStringLiteral(" · partial diagnostic") : QString{})
                    .arg(comparison.ComparedPixels)
                    .arg(comparison.MeanAbsoluteError)
                    .arg(comparison.RootMeanSquareError)
                    .arg(comparison.MaximumAbsoluteError)
                    .arg(comparison.MeanSignedLuminanceError));
            const QString differenceName = stem + QStringLiteral(".difference.png");
            if (WritePngAtomically(directory.filePath(differenceName), difference, error) == true)
            {
                result.insert(QStringLiteral("difference"), differenceName);
            }
            else
            {
                result.insert(QStringLiteral("differenceError"), error);
            }
        }
        else
        {
            result.insert(QStringLiteral("comparisonError"), error);
        }
    }
    mResults.append(result);
    mGraph.Release();
    mRaster.Release();
    ++mCandidateIndex;
    mHasRequestedCandidate = false;
    mPhase = Phase::NextCandidate;
    writeManifest(QStringLiteral("running"));
}

void GraphComparisonRun::keepCandidateBaseline(const QImage& image, const QString& state, const QString& message)
{
    mBaselineState = image.isNull() == true ? QStringLiteral("failed") : state;
    mBaselineError = state == QStringLiteral("complete") ? QString{} : message;
    if (image.isNull() == true)
    {
        return;
    }
    QString error;
    if (WritePngAtomically(QDir(mDirectory).filePath(QStringLiteral("baseline.png")), image, error) == false)
    {
        mBaselineError = Move(error);
    }
    mDisplayBaseline = image;
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = mGraph.GetPixels();
    if (mPhase == Phase::Graph && pixels.IsEmpty() == false)
    {
        mBaselineCapture = {};
        if (mBaselineCapture.TryAddRange(pixels) == false)
        {
            mBaselineCapture = {};
            mBaselineError = QStringLiteral("Could not keep the baseline's linear samples; outputs compare in display "
                                            "space. Capture at a smaller Long side for linear metrics.");
        }
        mBaselineTargetSamples = mGraph.GetInfo().TargetSamples;
    }
}

bool GraphComparisonRun::compareCandidate(const QImage& image,
                                          ReferenceComparison& outComparison,
                                          QImage& outDifference,
                                          QString& outError) const
{
    const GraphComparisonCandidate& candidate = mCandidates.at(mCandidateIndex);
    const bool hasReferenceFailed =
        mBaselineState == QStringLiteral("failed") || mBaselineState == QStringLiteral("partial");
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = mGraph.GetPixels();
    switch (mBaselineKind)
    {
        case GraphComparisonBaselineKind::None:
            outError = QStringLiteral("No baseline was chosen.");
            return false;
        case GraphComparisonBaselineKind::FirstCandidate:
            if (mDisplayBaseline.isNull() == true)
            {
                outError = QStringLiteral("The baseline output has no image, so this output has no metrics. "
                                          "Fix the first graph output, or choose another baseline.");
                return false;
            }
            if (mPhase == Phase::Graph && mBaselineCapture.IsEmpty() == false)
            {
                const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
                return CompareGraphCaptures({mBaselineCapture.GetData(), mBaselineCapture.GetSize()},
                                            mBaselineTargetSamples,
                                            hasReferenceFailed,
                                            pixels,
                                            graph.Width,
                                            graph.Height,
                                            ViewportDisplayTransform{},
                                            outComparison,
                                            outDifference,
                                            outError);
            }
            return CompareDisplayImages(mDisplayBaseline, image, pixels, outComparison, outDifference, outError);
        case GraphComparisonBaselineKind::DisplayImage:
            return CompareDisplayImages(mDisplayBaseline, image, pixels, outComparison, outDifference, outError);
        case GraphComparisonBaselineKind::Reference:
            break;
    }
    const BorrowedView<const renderer::ReferencePixel> reference{mReferencePixels.GetData(),
                                                                 mReferencePixels.GetSize()};
    if (candidate.IsDisplayFrame == true)
    {
        return CompareRasterWithReference(reference,
                                          mReferenceInfo,
                                          hasReferenceFailed,
                                          mRaster.GetTexture(),
                                          ViewportDisplayTransform{},
                                          outComparison,
                                          outDifference,
                                          outError);
    }
    const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
    return CompareGraphCaptureWithReference(reference,
                                            mReferenceInfo,
                                            hasReferenceFailed,
                                            pixels,
                                            graph.Width,
                                            graph.Height,
                                            ViewportDisplayTransform{},
                                            outComparison,
                                            outDifference,
                                            outError);
}

void GraphComparisonRun::finishRun(const QString& state, const QString& message)
{
    mReference.Release();
    mGraph.Release();
    mRaster.Release();
    mReferencePixels = {};
    mDisplayBaseline = {};
    mBaselineCapture = {};
    mPhase = Phase::Idle;
    if (mPreview.isNull() == false)
    {
        mPreview->EndGpuCapture();
        mPreview.clear();
    }
    mStatus = message;
    writeManifest(state);
    mScene = {};
}

void GraphComparisonRun::writeManifest(const QString& state)
{
    QJsonArray candidates;
    for (const GraphComparisonCandidate& candidate : mCandidates)
    {
        candidates.append(QJsonObject{
            {QStringLiteral("label"), candidate.LabelPrefix + candidate.Target.GetLabel()},
            {QStringLiteral("requestedSamples"), static_cast<qint64>(candidate.Samples)},
            {QStringLiteral("expectedBounces"), static_cast<qint64>(candidate.ExpectedBounces)},
            {QStringLiteral("mode"),
             candidate.IsDisplayFrame == true ? QStringLiteral("display_frame") : QStringLiteral("accumulation")},
        });
    }
    QJsonObject baseline{
        {QStringLiteral("kind"), GetGraphComparisonBaselineName(mBaselineKind)},
        {QStringLiteral("source"), mBaselineSource},
        {QStringLiteral("state"), mBaselineState},
        {QStringLiteral("error"), mBaselineError},
    };
    if (mBaselineKind == GraphComparisonBaselineKind::FirstCandidate && mCandidates.isEmpty() == false)
    {
        baseline.insert(QStringLiteral("candidate"), 0);
        baseline.insert(QStringLiteral("label"),
                        mCandidates.front().LabelPrefix + mCandidates.front().Target.GetLabel());
    }
    if (mBaselineKind == GraphComparisonBaselineKind::Reference)
    {
        baseline.insert(QStringLiteral("requestedSamples"), static_cast<qint64>(mSettings.Samples));
        baseline.insert(QStringLiteral("minimumSamples"), static_cast<qint64>(mReferenceInfo.MinimumSamples));
        baseline.insert(QStringLiteral("maxDepth"), static_cast<qint64>(mSettings.MaxDepth));
        baseline.insert(QStringLiteral("traversal"), DescribeReferenceTraversal(mSettings.Traversal));
        baseline.insert(QStringLiteral("centerRays"), mSettings.ShouldCenterRays);
    }
    QJsonArray worldToClip;
    for (const math::Vector4& column : mView.WorldToClip.Columns)
    {
        worldToClip.append(static_cast<float64>(column.X));
        worldToClip.append(static_cast<float64>(column.Y));
        worldToClip.append(static_cast<float64>(column.Z));
        worldToClip.append(static_cast<float64>(column.W));
    }
    const QJsonObject manifest{
        {QStringLiteral("state"), state},
        {QStringLiteral("width"), mExtent.width()},
        {QStringLiteral("height"), mExtent.height()},
        {QStringLiteral("sceneIdentity"), QString::fromLatin1(mScene.Identity.toHex())},
        {QStringLiteral("graphGeneration"), QString::fromLatin1(mGenerationIdentity.toHex())},
        {QStringLiteral("baseline"), baseline},
        {QStringLiteral("worldToClip"), worldToClip},
        {QStringLiteral("cameraPosition"),
         QJsonArray{static_cast<float64>(mView.CameraPosition.X),
                    static_cast<float64>(mView.CameraPosition.Y),
                    static_cast<float64>(mView.CameraPosition.Z)}},
        {QStringLiteral("orthographic"), mView.OrthographicCamera},
        {QStringLiteral("captureDisplayTransform"), QStringLiteral("Exposure one, Khronos PBR Neutral, sRGB")},
        {QStringLiteral("candidates"), candidates},
        {QStringLiteral("results"), mResults},
    };
    QSaveFile file(QDir(mDirectory).filePath(QStringLiteral("comparison.json")));
    const QByteArray bytes = QJsonDocument(manifest).toJson();
    mHasWrittenManifest =
        file.open(QIODevice::WriteOnly) == true && file.write(bytes) == bytes.size() && file.commit() == true;
    if (mHasWrittenManifest == false)
    {
        mStatus += QStringLiteral(" Could not write %1: %2. Choose a writable results folder.")
                       .arg(file.fileName(), file.errorString());
    }
}

void GraphComparisonRun::Stop()
{
    if (IsRunning() == false)
    {
        return;
    }
    if (mPhase == Phase::Graph)
    {
        finishCandidate(QStringLiteral("partial"), QStringLiteral("Stopped; showing the last committed readback."));
    }
    else if (mPhase == Phase::Reference)
    {
        mBaselineState = QStringLiteral("partial");
        if (mReference.GetInfo(mReferenceInfo) == true)
        {
            if (mReference.Save(QDir(mDirectory).filePath(QStringLiteral("baseline.luhdr")), mBaselineError) == false)
            {
                mStatus = mBaselineError;
            }
        }
    }
    finishRun(QStringLiteral("stopped"), QStringLiteral("Comparison stopped."));
}

bool GraphComparisonRun::IsRunning() const noexcept
{
    return mPhase != Phase::Idle;
}

const QString& GraphComparisonRun::GetStatus() const noexcept
{
    return mStatus;
}

const QString& GraphComparisonRun::GetDirectory() const noexcept
{
    return mDirectory;
}

const QJsonArray& GraphComparisonRun::GetResults() const noexcept
{
    return mResults;
}

GraphComparisonBaselineKind GraphComparisonRun::GetBaselineKind() const noexcept
{
    return mBaselineKind;
}

bool GraphComparisonRun::HasWrittenManifest() const noexcept
{
    return mHasWrittenManifest;
}
} // namespace ludus::editor
