#include "internal/browser_render_graph.h"

#include "internal/render_graph_extraction.h"
#include "internal/render_preview.h"

#include "renderer_composite.h"
#include "renderer_flat.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/views.hpp>

#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <new>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
using Status = rhi::RasterStatus;
using Transfer = renderer::PresentationTransfer;
// Keep the decoded set bounded separately from the runtime's per-package byte limit.
constexpr usize MAX_BROWSER_CHOICES = 8;
constexpr qsizetype MAX_BROWSER_SET_BYTES = 4 * static_cast<qsizetype>(format::MAX_PACKAGE_BYTES);

[[nodiscard]] bool IsPending(Status status) noexcept
{
    return status == Status::Pending || status == Status::NotReady;
}

[[nodiscard]] Transfer GetExportTransfer(const renderer::RenderGraphPlan& plan, uint32 resource) noexcept
{
    // UNORM describes storage. A fused ToneMap already writes sRGB codes,
    // and image-only passes carry the source transfer through to the export.
    core::StaticArray<Transfer, format::MAX_RESOURCES> transfers{};
    for (const format::Pass& pass : plan.Passes)
    {
        const format::Technique family = format::GetTechniqueFamily(pass.Program);
        const bool isDepthOnly = family == format::Technique::DepthOnly || family == format::Technique::MaskedDepthOnly;
        if (pass.Color != format::ABSENT && (isDepthOnly == false || pass.ColorLoad != format::Load::Load))
        {
            Transfer transfer = pass.ToneMappingExposure > 0 ? Transfer::Srgb : Transfer::Linear;
            if (format::IsImageTechnique(pass.Program) == true)
            {
                transfer = transfers[plan.Resources[pass.SourceColor].Backing];
            }
            transfers[plan.Resources[pass.Color].Backing] = transfer;
        }
        for (uint32 slot = 0; slot < format::GetShaderTextureCount(pass); ++slot)
        {
            transfers[plan.Resources[pass.ShaderTextures[slot]].Backing] = Transfer::Linear;
        }
    }
    return transfers[plan.Resources[resource].Backing];
}

[[nodiscard]] QString DescribeMissing(const renderer::RenderGraphMissingCapabilities& missing)
{
    QStringList names;
    if (missing.IsComputeDispatchMissing == true)
    {
        names.append(QStringLiteral("compute dispatch"));
    }
    if (missing.IsWritableStorageMissing == true)
    {
        names.append(QStringLiteral("writable shader storage"));
    }
    if (missing.IsRgba16FloatAttachmentMissing == true)
    {
        names.append(QStringLiteral("RGBA16F color attachments"));
    }
    if (missing.IsCookedShaderMissing == true)
    {
        names.append(QStringLiteral("shaders for the active backend"));
    }
    if (missing.IsMetalFxSpatialMissing == true)
    {
        names.append(QStringLiteral("MetalFX Spatial"));
    }
    if (missing.IsNativeRayTracingMissing == true)
    {
        names.append(QStringLiteral("native ray tracing"));
    }
    return names.join(QStringLiteral(", "));
}

[[nodiscard]] QString DescribeFailure(const renderer::RenderGraphActivationReport& report)
{
    using Stage = renderer::RenderGraphFailureStage;
    switch (report.CandidateFailureStage)
    {
        case Stage::Setup:
            return QStringLiteral("Graph setup rejected the cooked passes or programs. Check the selected "
                                  "configuration's attachments and shader profiles, then recook and reload.");
        case Stage::PipelinePreparation:
            return QStringLiteral("Shader pipeline preparation failed. Fix the selected configuration's shader "
                                  "build, recook its browser profiles, and reload the Editor.");
        case Stage::Resize:
            return QStringLiteral("Graph target allocation failed. Reduce the configuration's target size and recook.");
        case Stage::ExternalInputs:
            return QStringLiteral("Binding the graph's external World Data inputs failed. Recook the configuration "
                                  "and reload the Editor.");
        case Stage::None:
            return QStringLiteral("The cooked interface was rejected. Cook all choices together with the same "
                                  "static vertex and uniform layouts.");
        default:
            return QStringLiteral("Graph scene preparation failed. Check the active camera, World materials, and "
                                  "per-draw values against the selected configuration.");
    }
}
} // namespace

BrowserRenderGraph::BrowserRenderGraph(rhi::DeviceHandle device, rhi::SurfaceHandle surface) noexcept
    : mDevice(device), mSurface(surface), mRecording(device)
{
}

BrowserRenderGraph::~BrowserRenderGraph()
{
    if (mRecording.IsOpen() == true)
    {
        rhi::SubmissionToken completion;
        static_cast<void>(mRecording.End(completion));
    }
    mReader.Cancel();
    static_cast<void>(mDisplay.Release(mPresentation));
    if (mSdrTarget != rhi::TextureHandle{})
    {
        static_cast<void>(rhi::Destroy(mDevice, mSdrTarget));
    }
}

const QImage& BrowserRenderGraph::GetImage() const noexcept
{
    return mImage;
}
uint64 BrowserRenderGraph::GetImageSerial() const noexcept
{
    return mImageSerial;
}
const QByteArray& BrowserRenderGraph::GetImageWorld() const noexcept
{
    return mImageWorld;
}
uint64 BrowserRenderGraph::GetImageWorldRevision() const noexcept
{
    return mImageWorldRevision;
}
uint64 BrowserRenderGraph::GetImageValidationRequest() const noexcept
{
    return mImageValidationRequest;
}
const QString& BrowserRenderGraph::GetStatus() const noexcept
{
    return mStatus;
}

void BrowserRenderGraph::reject(const QString& reason)
{
    mHasRejected = true;
    mPhase = Phase::Idle;
    mStatus = mSelection.isEmpty() == true ? reason : mSelection + QStringLiteral(" · ") + reason;
}

void BrowserRenderGraph::stage(const RenderScene& scene)
{
    mChoices = scene.BrowserGraphChoices;
    mBindingProblem = scene.BrowserGraphProblem;
    mStatus.clear();
    mSelection.clear();
    mHasRejected = false;
    mPreparedGeneration = 0;
    mWorldRevision = 0;
    mValidationRequest = 0;
    mPreparedWorld.clear();
    if (mBindingProblem.isEmpty() == false)
    {
        reject(mBindingProblem);
        return;
    }
    if (mChoices.isEmpty() == true)
    {
        mImage = {};
        mActivation.Reset();
        mIsActivationReady = false;
        mPhase = Phase::Idle;
        return;
    }
    if (static_cast<usize>(mChoices.size()) > MAX_BROWSER_CHOICES)
    {
        reject(QStringLiteral("Reduce browserGraph to eight configurations, including the requested configuration."));
        return;
    }
    core::StaticArray<QByteArray, MAX_BROWSER_CHOICES> names;
    core::StaticArray<renderer::RenderGraphBrowserConfiguration, MAX_BROWSER_CHOICES> configurations;
    qsizetype admittedBytes = 0;
    for (qsizetype i = 0; i < mChoices.size(); ++i)
    {
        const PreviewBrowserGraphChoice& choice = mChoices.at(i);
        const QFileInfo info(choice.PackagePath);
        QFile file(choice.PackagePath);
        if (info.isFile() == false || info.canonicalFilePath() != info.absoluteFilePath() || info.size() <= 0 ||
            info.size() > static_cast<int64>(format::MAX_PACKAGE_BYTES) ||
            info.size() > MAX_BROWSER_SET_BYTES - admittedBytes || file.open(QIODevice::ReadOnly) == false)
        {
            reject(QStringLiteral("Cannot read the cooked package for %1. Cook the listed configurations and put "
                                  "their .lurgrt files at the project paths in browserGraph.")
                       .arg(choice.Name));
            return;
        }
        const QByteArray bytes = file.read(info.size() + 1);
        if (bytes.size() != info.size())
        {
            reject(
                QStringLiteral("The cooked package for %1 changed while reading. Finish cooking and reopen the World.")
                    .arg(choice.Name));
            return;
        }
        admittedBytes += bytes.size();
        const usize index = static_cast<usize>(i);
        names[index] = choice.Name.toUtf8();
        renderer::RenderGraphBrowserConfiguration& configuration = configurations[index];
        configuration.Name = {names[index].constData(), static_cast<usize>(names[index].size())};
        configuration.Package.Reset(new (std::nothrow) renderer::RenderGraphPackage);
        if (configuration.Package.Get() == nullptr ||
            configuration.Package->Decode(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) !=
                renderer::RenderGraphPackageStatus::Ready)
        {
            reject(QStringLiteral("The cooked package for %1 could not be decoded. Recook it with this SDK.")
                       .arg(choice.Name));
            return;
        }
    }
    const usize count = static_cast<usize>(mChoices.size());
    renderer::RenderGraphBrowserSelection selection;
    const Status selected =
        renderer::SelectRenderGraphBrowserConfiguration(mDevice, {configurations.GetData(), count}, selection);
    if (selected != Status::Ready && selected != Status::Unsupported)
    {
        reject(QStringLiteral("Could not check graph capabilities. Reopen the World to start a new graphics session."));
        return;
    }
    mSelection = QStringLiteral("Requested %1 · Effective %2")
                     .arg(mChoices.first().Name,
                          selected == Status::Ready ? mChoices.at(static_cast<qsizetype>(selection.EffectiveIndex)).Name
                                                    : QStringLiteral("none"));
    const QString requestedMissing = DescribeMissing(selection.RequestedMissing);
    if (requestedMissing.isEmpty() == false)
    {
        mSelection += QStringLiteral(" · %1 needs %2").arg(mChoices.first().Name, requestedMissing);
    }
    const QString fallbacksMissing = DescribeMissing(selection.FallbacksMissing);
    if (selected == Status::Unsupported)
    {
        reject((fallbacksMissing.isEmpty() == false ? QStringLiteral("Fallbacks need %1. ").arg(fallbacksMissing)
                                                    : QString{}) +
               QStringLiteral("No compatible authored configuration. Cook a compatible raster fallback or reopen "
                              "the World on WebGPU."));
        return;
    }
    if (fallbacksMissing.isEmpty() == false)
    {
        mSelection += QStringLiteral(" · Earlier fallbacks need %1").arg(fallbacksMissing);
    }
    const renderer::RenderGraphPackage& package = *configurations[selection.EffectiveIndex].Package;
    const renderer::RenderGraphPlan plan = package.GetPlan();
    bool hasExport = false;
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        const format::Resource& resource = plan.Resources[i];
        if (resource.IsSurface != 0)
        {
            reject(QStringLiteral("The browser Editor needs an offscreen ColorTexture Export. Replace the Present "
                                  "root in the preview configuration and recook."));
            return;
        }
        if (hasExport == false && resource.Kind == format::Aspect::Color && resource.IsExported != 0)
        {
            mColorResource = static_cast<uint32>(i);
            hasExport = true;
        }
    }
    if (hasExport == false || plan.Description.UniformValueCount != 0)
    {
        reject(QStringLiteral("The browser Editor needs a ColorTexture Export and no custom per-draw uniform "
                              "values. Cook a configuration with those bindings and an offscreen output."));
        return;
    }
    mTransfer = GetExportTransfer(plan, mColorResource);
    if (mIsActivationReady == false)
    {
        const Status initialized = mActivation.Initialize(mDevice,
                                                          package.GetInterfaceIdentity(),
                                                          shaders::renderer_composite::Vertex(),
                                                          shaders::renderer_composite::Fragment());
        if (initialized != Status::Ready)
        {
            reject(QStringLiteral("Could not initialize the graph preview. Reopen the World to retry."));
            return;
        }
        // The browser Editor publishes no World Data, so its inputs read empty sets.
        mActivation.SetMissingExternalInput(renderer::RenderGraphMissingExternalInput::UseEmpty);
        mIsActivationReady = true;
    }
    static_cast<void>(
        mActivation.Resize(static_cast<uint32>(mDrawableSize.width()), static_cast<uint32>(mDrawableSize.height())));
    const Status staged = mActivation.StageBrowserConfiguration({configurations.GetData(), count}, selection);
    if (staged != Status::Ready && staged != Status::Pending)
    {
        reject(DescribeFailure(mActivation.GetReport()));
        return;
    }
    mCameraCount = plan.Description.CameraCount;
    mStatus = mSelection + QStringLiteral(" · Preparing");
    mPhase = Phase::Graph;
}

bool BrowserRenderGraph::Tick(const RenderPreview& preview, const QSize& drawableSize)
{
    if (drawableSize.isEmpty() == true)
    {
        return mPhase != Phase::Idle || mImage.isNull() == false;
    }
    switch (mPhase)
    {
        case Phase::SubmitGraph:
            submitGraph();
            return true;
        case Phase::Export:
            exportColor();
            return true;
        case Phase::Convert:
            convertColor();
            return true;
        case Phase::ConversionPending:
            finishConversion();
            return true;
        case Phase::Readback:
            finishReadback();
            return true;
        case Phase::Idle:
        case Phase::Graph:
            break;
    }
    const RenderScene& scene = preview.Scene();
    if (mChoices != scene.BrowserGraphChoices || mBindingProblem != scene.BrowserGraphProblem)
    {
        mDrawableSize = drawableSize;
        stage(scene);
    }
    if (mChoices.isEmpty() == true || mHasRejected == true)
    {
        return mImage.isNull() == false;
    }
    draw(preview, drawableSize);
    return true;
}

void BrowserRenderGraph::draw(const RenderPreview& preview, const QSize& drawableSize)
{
    const uint32 width = static_cast<uint32>(drawableSize.width());
    const uint32 height = static_cast<uint32>(drawableSize.height());
    if (mDrawableSize != drawableSize)
    {
        const Status resized = mActivation.Resize(width, height);
        if (resized != Status::Ready && IsPending(resized) == false)
        {
            reject(QStringLiteral(
                "Could not resize graph targets. Use a smaller viewport or recook at a lower resolution."));
            return;
        }
        mDrawableSize = drawableSize;
        mPreparedGeneration = 0;
    }
    const Status polled = mActivation.Poll();
    const renderer::RenderGraphActivationReport report = mActivation.GetReport();
    using Candidate = renderer::RenderGraphCandidateState;
    if (report.Candidate == Candidate::Failed || report.Candidate == Candidate::RestartRequired ||
        (polled != Status::Ready && IsPending(polled) == false))
    {
        reject(DescribeFailure(report));
        return;
    }
    if (report.IsCandidateSetupReady == true ||
        (report.ActiveGeneration != 0 && report.ActiveGeneration == report.CandidateGeneration))
    {
        const uint64 generation = report.CandidateGeneration;
        const uint64 validationRequest = preview.GetActiveValidationRequest();
        const bool hasNewValidationRequest = validationRequest != 0 && validationRequest != mValidationRequest;
        if (mWorldRevision != preview.GetWorldRevision() ||
            mSequencePreviewRevision != preview.GetSequencePreviewRevision() ||
            mCameraRevision != preview.GetCameraRevision() || hasNewValidationRequest == true ||
            generation != mPreparedGeneration)
        {
            renderer::ViewDescription view;
            QString error;
            RenderGraphExtraction extraction;
            if (preview.DescribeGraphView(width, height, view, error) == false ||
                MakeRenderGraphExtraction(preview.MakeSequencePreviewScene(),
                                          view,
                                          mSceneRevision + 1,
                                          extraction,
                                          error,
                                          {},
                                          RenderGraphMaterialSource::World) == false)
            {
                reject(error + QStringLiteral(" Check that the World has a valid view and supported meshes."));
                return;
            }
            const renderer::RenderGraph* activeGraphOrNull = mActivation.GetActiveOrNull();
            const renderer::WorldFeatureSupport foliageSupport =
                report.IsCandidateSetupReady == true
                    ? mActivation.GetCandidateWorldFeatureSupport(renderer::WorldFeature::Foliage)
                : activeGraphOrNull != nullptr
                    ? activeGraphOrNull->GetWorldFeatureSupport(renderer::WorldFeature::Foliage)
                    : renderer::WorldFeatureSupport::NotRendered;
            if (foliageSupport == renderer::WorldFeatureSupport::NotRendered)
            {
                static_cast<void>(ExcludeFoliageItems(extraction.Items));
            }
            core::StaticArray<renderer::ViewDescription, format::MAX_CAMERAS> cameras;
            for (uint32 i = 0; i < mCameraCount; ++i)
            {
                cameras[i] = extraction.View;
            }
            renderer::RenderGraphReport sceneReport;
            const Status updated =
                mActivation.Update({extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())},
                                   {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())},
                                   {cameras.GetData(), mCameraCount},
                                   extraction.Revision,
                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                   sceneReport,
                                   &extraction.ShaderInputs,
                                   preview.GetWorldRevision());
            if (updated == Status::NotReady)
            {
                return;
            }
            if (updated != Status::Ready && updated != Status::Pending)
            {
                reject(DescribeFailure(mActivation.GetReport()));
                return;
            }
            mSceneRevision = extraction.Revision;
            mWorldRevision = preview.GetWorldRevision();
            mValidationRequest = validationRequest;
            mPreparedWorld = preview.Scene().Identity;
            mSequencePreviewRevision = preview.GetSequencePreviewRevision();
            mCameraRevision = preview.GetCameraRevision();
            mPreparedGeneration = generation;
        }
    }
    renderer::RenderGraph* graphOrNull = mActivation.GetActiveOrNull();
    if (graphOrNull == nullptr || report.ActiveGeneration != report.CandidateGeneration ||
        graphOrNull->GetDrawableSceneRevision() != mSceneRevision || mSceneRevision == 0)
    {
        return;
    }
    if (mRenderedGeneration == report.ActiveGeneration && mRenderedRevision == mSceneRevision &&
        graphOrNull->HasPendingSamples() == false && graphOrNull->HasPendingShadowMaps() == false)
    {
        return;
    }
    if (rhi::SetFrameTarget(mDevice, mSurface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready)
    {
        return;
    }
    mRenderedWorld = mPreparedWorld;
    mRenderedWorldRevision = mWorldRevision;
    mRenderedValidationRequest = mValidationRequest;
    submitGraph();
}

void BrowserRenderGraph::submitGraph()
{
    renderer::RenderGraph* graphOrNull = mActivation.GetActiveOrNull();
    LUDUS_REQUIRE(graphOrNull != nullptr);
    rhi::SubmissionToken completion;
    const Status rendered = graphOrNull->Render(mSurface,
                                                static_cast<uint32>(mDrawableSize.width()),
                                                static_cast<uint32>(mDrawableSize.height()),
                                                completion);
    if (IsPending(rendered) == true)
    {
        rhi::DeviceInfo info;
        mPhase = rhi::GetDeviceInfo(mDevice, info) == rhi::DeviceStatus::Ready && info.FrameOpen == true
                     ? Phase::SubmitGraph
                     : Phase::Graph;
        return;
    }
    if (rendered != Status::Ready)
    {
        reject(QStringLiteral("The graph could not submit its frame. Check the exported target and recook."));
        return;
    }
    mRenderedGeneration = mActivation.GetReport().ActiveGeneration;
    mRenderedRevision = mSceneRevision;
    mGraphProduction = completion;
    mPhase = Phase::Export;
}

void BrowserRenderGraph::exportColor()
{
    const Status produced = rhi::GetStatus(mDevice, mGraphProduction);
    if (IsPending(produced) == true)
    {
        return;
    }
    if (produced != Status::Ready)
    {
        reject(QStringLiteral("The graph frame did not complete. Check the selected shaders and recook."));
        return;
    }
    renderer::RenderGraph* graphOrNull = mActivation.GetActiveOrNull();
    if (graphOrNull == nullptr)
    {
        return;
    }
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    const Status exported = graphOrNull->GetExport(mColorResource, texture, aspect);
    if (IsPending(exported) == true)
    {
        return;
    }
    format::Resource resource;
    if (exported != Status::Ready || aspect != rhi::TextureAspect::Color ||
        graphOrNull->GetResourceDescription(mColorResource, resource) == false)
    {
        reject(QStringLiteral("Could not read the graph color export. Check that its final pass stores the target."));
        return;
    }
    if (mIsDisplayInitialized == false)
    {
        const Status started =
            mDisplay.Initialize(mDevice, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment());
        if (started != Status::Ready && IsPending(started) == false)
        {
            reject(QStringLiteral("The browser cannot start the graph display conversion. Reopen the World to retry."));
            return;
        }
        mIsDisplayInitialized = true;
    }
    if (mHasDisplayViews == false)
    {
        const Status polled = mDisplay.Poll();
        if (IsPending(polled) == true)
        {
            return;
        }
        if (polled != Status::Ready)
        {
            reject(QStringLiteral("The graph display shaders failed to prepare. Reopen the World to retry."));
            return;
        }
        const Status views =
            mDisplay.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        if (views != Status::Ready && IsPending(views) == false)
        {
            reject(QStringLiteral("The graph display pipelines failed to prepare. Reopen the World to retry."));
            return;
        }
        mHasDisplayViews = true;
    }
    const Status views = mDisplay.PollViews();
    if (IsPending(views) == true)
    {
        return;
    }
    const uint32 width = resource.Width;
    const uint32 height = resource.Height;
    const QSize size(static_cast<int32>(width), static_cast<int32>(height));
    if (mOutputSize != size)
    {
        if (mSdrTarget != rhi::TextureHandle{})
        {
            static_cast<void>(rhi::Destroy(mDevice, mSdrTarget));
            mSdrTarget = {};
        }
        const Status created =
            rhi::CreateTexture(mDevice, {width, height, rhi::RasterFormat::Rgba8Unorm, true}, {}, mSdrTarget);
        if (created != Status::Ready && IsPending(created) == false)
        {
            reject(QStringLiteral("Cannot allocate the display image. Reduce the graph's export size and recook."));
            return;
        }
        mOutputSize = size;
    }
    if (IsPending(rhi::GetStatus(mDevice, mSdrTarget)) == true)
    {
        return;
    }
    renderer::ViewMapping mapping;
    const renderer::VirtualScreen logical{static_cast<float32>(width), static_cast<float32>(height)};
    if (views != Status::Ready ||
        renderer::ResolveViewMapping(logical, {0, 0, width, height}, width, height, mapping) != Status::Ready)
    {
        reject(QStringLiteral("The color export cannot be mapped for browser display. Check the export dimensions."));
        return;
    }
    const Status prepared =
        mDisplay.PrepareSdrPresentation(texture, mapping, mTransfer, rhi::RasterTarget::Rgba8Unorm, mPresentation);
    if (prepared != Status::Ready && prepared != Status::Pending)
    {
        reject(QStringLiteral("The color export cannot be displayed. Use an RGBA8Unorm or RGBA16Float color export."));
        return;
    }
    mPhase = Phase::Convert;
}

void BrowserRenderGraph::convertColor()
{
    if (mRecording.IsOpen() == false)
    {
        const Status ready = mDisplay.GetStatus(mPresentation);
        if (IsPending(ready) == true)
        {
            return;
        }
        if (ready != Status::Ready)
        {
            reject(QStringLiteral("The display copy failed to prepare. Reopen the World to retry."));
            return;
        }
        const Status begun = mRecording.Begin(mSurface);
        if (IsPending(begun) == true)
        {
            return;
        }
        if (begun != Status::Ready)
        {
            reject(QStringLiteral("The display copy could not start. Reopen the World to retry."));
            return;
        }
        rhi::RasterPassDescription description;
        description.Color = mSdrTarget;
        mRecording.Record(mDisplay.DrawPresentation(mPresentation, description));
    }
    const Status copied = mRecording.End(mConversion);
    if (mRecording.IsOpen() == true)
    {
        return;
    }
    static_cast<void>(mDisplay.Release(mPresentation));
    if (copied != Status::Ready)
    {
        reject(QStringLiteral("Could not convert the color export for display. Reopen the World to retry."));
        return;
    }
    mPhase = Phase::ConversionPending;
}

void BrowserRenderGraph::finishConversion()
{
    const Status copied = rhi::GetStatus(mDevice, mConversion);
    if (IsPending(copied) == true)
    {
        return;
    }
    mConversion = {};
    if (copied != Status::Ready || mReader.Begin(mDevice,
                                                 mSdrTarget,
                                                 static_cast<uint32>(mOutputSize.width()),
                                                 static_cast<uint32>(mOutputSize.height())) == false)
    {
        reject(QStringLiteral("Could not copy the color export to the viewport. Reduce the export size and recook."));
        return;
    }
    mPhase = Phase::Readback;
}

void BrowserRenderGraph::finishReadback()
{
    const OffscreenReadStatus copied = mReader.Poll();
    if (copied == OffscreenReadStatus::Pending)
    {
        return;
    }
    if (copied != OffscreenReadStatus::Complete)
    {
        mReader.Cancel();
        reject(QStringLiteral("The viewport copy did not finish. Reopen the World to retry."));
        return;
    }
    mImage = mReader.TakeImage();
    mImageWorld = mRenderedWorld;
    mImageWorldRevision = mRenderedWorldRevision;
    mImageValidationRequest = mRenderedValidationRequest;
    ++mImageSerial;
    const renderer::RenderGraph* drawnOrNull = mActivation.GetActiveOrNull();
    mStatus = drawnOrNull != nullptr && drawnOrNull->GetExternalInputCount() != 0
                  ? mSelection + QStringLiteral(" · World Data inputs are empty in the browser Editor")
                  : mSelection;
    mPhase = Phase::Graph;
}
} // namespace ludus::editor
