#include "internal/viewport_graph_capture.h"

#include "internal/render_graph_targets.h"
#include "internal/render_scene.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include "renderer_composite.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <cstring>
#include <new>

// Design: docs/architecture/render-graph-frame-capture.md (phase 2).
namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace format = content::render_graph_format;

/// Why the engine capture rejected the route, in the terms of the viewport's output list.
QString DescribeProblem(renderer::RenderGraphCaptureProblem problem, graphics::rhi::RasterStatus status)
{
    switch (problem)
    {
        case renderer::RenderGraphCaptureProblem::None:
            return {};
        case renderer::RenderGraphCaptureProblem::NoOutput:
            return QStringLiteral("The selected output is not an exported colour texture of this graph.");
        case renderer::RenderGraphCaptureProblem::RasterRoute:
            return QStringLiteral("The selected output is drawn by raster passes, which store display colour rather "
                                  "than linear radiance. Graph capture needs a ray-traced output with an Accumulate.");
        case renderer::RenderGraphCaptureProblem::NoAccumulation:
            return QStringLiteral("The ray pass that draws the selected output shows individual samples. Add an "
                                  "Accumulate after it to capture a converged image.");
        case renderer::RenderGraphCaptureProblem::InvalidSettings:
            return QStringLiteral("The sample count or image size is outside the capture's range.");
        case renderer::RenderGraphCaptureProblem::GraphFailure:
            return QStringLiteral("The render graph failed while capturing (%1).").arg(DescribeRasterStatus(status));
        case renderer::RenderGraphCaptureProblem::ReadbackFailure:
            return QStringLiteral("Reading the capture back failed (%1).").arg(DescribeRasterStatus(status));
        case renderer::RenderGraphCaptureProblem::LatchedPixels:
            return QStringLiteral("Some pixels show the graph's failure colour: a shader failed there, for example "
                                  "by exceeding its query budget. Their counts stop at the failure.");
        case renderer::RenderGraphCaptureProblem::UntiledPackage:
            return QStringLiteral("This capture needs to render each sample in several submissions to stay under "
                                  "the GPU timeout, but the graph's package was cooked before tiled capture. "
                                  "Rebuild the graph and capture again.");
    }
    return {};
}

QString DescribeForceRaster()
{
    return QStringLiteral("Force raster draws the raster fallback, whose output is display colour. Turn it off to "
                          "capture the render graph.");
}

QString DescribeAbsentOutput(const QString& outputTarget)
{
    return QStringLiteral("The selected output %1 is not part of the active graph generation.").arg(outputTarget);
}

QString DescribeRayTraversal(format::RayTraversal traversal)
{
    switch (traversal)
    {
        case format::RayTraversal::NativeQuery:
            return QStringLiteral("NativeQuery");
        case format::RayTraversal::TriangleLoop:
            return QStringLiteral("TriangleLoop");
        case format::RayTraversal::Custom:
            return QStringLiteral("Custom");
        case format::RayTraversal::HardwarePipeline:
            return QStringLiteral("HardwarePipeline");
        case format::RayTraversal::ComputeBvh:
            return QStringLiteral("ComputeBvh");
    }
    return QStringLiteral("Unknown");
}

/// Read a cooked package of at most RenderGraphPreview::MAX_PACKAGE_BYTES.
bool ReadPackageBytes(const QString& path, QByteArray& outBytes)
{
    QFile file(path);
    if (QFileInfo(path).isFile() == false || QFileInfo(path).size() > RenderGraphPreview::MAX_PACKAGE_BYTES ||
        file.open(QIODevice::ReadOnly) == false)
    {
        return false;
    }
    outBytes = file.read(RenderGraphPreview::MAX_PACKAGE_BYTES);
    return true;
}
} // namespace

QString FindViewportGraphCaptureProblem(const RenderGraphPreview& liveGraph)
{
    if (liveGraph.CanCaptureTarget() == false)
    {
        return liveGraph.ShouldForceRaster() == true
                   ? DescribeForceRaster()
                   : QStringLiteral("Wait for the selected World and graph to present before capturing.");
    }
    const ViewportRasterSource source = GetViewportRasterSource(liveGraph);
    if (source.PackagePath.isEmpty() == true)
    {
        return {};
    }
    if (source.ShouldForceRaster == true)
    {
        return DescribeForceRaster();
    }
    if (source.OutputTarget.isEmpty() == false && source.OutputResource == format::ABSENT)
    {
        return DescribeAbsentOutput(source.OutputTarget);
    }
    renderer::RenderGraphCaptureProblem problem = renderer::RenderGraphCaptureProblem::None;
    if (liveGraph.FindActiveCaptureProblem(source.OutputResource, problem) == false)
    {
        return {};
    }
    return DescribeProblem(problem, graphics::rhi::RasterStatus::Ready);
}

ViewportGraphCapture::ViewportGraphCapture() noexcept = default;
ViewportGraphCapture::~ViewportGraphCapture() noexcept
{
    Release();
}

bool ViewportGraphCapture::ReadPackage(const QString& path, QByteArray& outBytes)
{
    return ReadPackageBytes(path, outBytes) == true && outBytes.isEmpty() == false;
}

bool ViewportGraphCapture::EncodeLinear(foundation::Array<foundation::uint8>& outBytes) const noexcept
{
    return GetPhase() == renderer::RenderGraphCapturePhase::Complete &&
           mCapture.Encode(outBytes) == graphics::rhi::RasterStatus::Ready;
}

bool ViewportGraphCapture::Load(graphics::rhi::DeviceHandle device,
                                graphics::rhi::SurfaceHandle surface,
                                const ViewportRasterSource& source,
                                const QString& captureProfilePath,
                                const QSize& requestedSize,
                                uint32 samples,
                                QSize& outExtent,
                                QString& outError,
                                const QByteArray& sceneIdentity,
                                const QByteArray& frozenPackage,
                                const QByteArray& generation,
                                renderer::RenderGraphCaptureProblem* outProblemOrNull)
{
    if (outProblemOrNull != nullptr)
    {
        *outProblemOrNull = renderer::RenderGraphCaptureProblem::None;
    }
    Release();
    mError.clear();
    if (sceneIdentity.isEmpty() == false && static_cast<usize>(sceneIdentity.size()) != format::CAPTURE_IDENTITY_BYTES)
    {
        outError =
            QStringLiteral("The World capture needs a SHA-256 scene identity. Refresh the World and capture again.");
        return false;
    }
    if (source.PackagePath.isEmpty() == true || requestedSize.isEmpty() == true)
    {
        outError = QStringLiteral("The viewport has no project graph output to capture yet.");
        return false;
    }
    if (source.ShouldForceRaster == true)
    {
        outError = DescribeForceRaster();
        return false;
    }
    if (source.OutputTarget.isEmpty() == false && source.OutputResource == format::ABSENT)
    {
        outError = DescribeAbsentOutput(source.OutputTarget);
        return false;
    }
    // A capture profile is cooked from the runtime package's generation with the same plan, so the source's
    // output resource and pass indices apply to it unchanged.
    mIsCaptureProfile = captureProfilePath.isEmpty() == false;
    const QString path = mIsCaptureProfile == true ? captureProfilePath : source.PackagePath;
    QByteArray bytes = frozenPackage;
    if (bytes.isEmpty() == true && ReadPackageBytes(path, bytes) == false)
    {
        outError = mIsCaptureProfile == true
                       ? QStringLiteral("No readable capture profile at %1; capture again to rebuild it.")
                             .arg(QFileInfo(path).fileName())
                       : QStringLiteral("No readable runtime generation at %1; cook the runtime first.")
                             .arg(QFileInfo(path).fileName());
        return false;
    }
    renderer::RenderGraphPackage* packageOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    mPackage.Reset(packageOrNull);
    const BorrowedView<const uint8> view{reinterpret_cast<const uint8*>(bytes.constData()),
                                         static_cast<usize>(bytes.size())};
    if (mPackage.Get() == nullptr ||
        (mIsCaptureProfile == true ? mPackage->DecodeCaptureProfile(view) : mPackage->Decode(view)) !=
            renderer::RenderGraphPackageStatus::Ready)
    {
        // Name the package before Release forgets which kind was decoded.
        outError = QStringLiteral("The %1 %2 could not be decoded for capture.")
                       .arg(mIsCaptureProfile == true ? QStringLiteral("capture profile")
                                                      : QStringLiteral("runtime generation"),
                            QFileInfo(path).fileName());
        Release();
        return false;
    }
    const BorrowedView<const uint8> decodedGeneration = mPackage->GetGenerationIdentity();
    if (generation.isEmpty() == false &&
        (static_cast<usize>(generation.size()) != decodedGeneration.GetSize() ||
         std::memcmp(generation.constData(), decodedGeneration.GetDataOrNull(), decodedGeneration.GetSize()) != 0))
    {
        outError = QStringLiteral("The capture package changed. Rebuild the selected graph and start a new run.");
        Release();
        return false;
    }
    // The programs record is tens of KiB; keep it off the stack. Its artifacts stay borrowed from the package.
    renderer::RenderGraphPrograms* programsOrNull = new (std::nothrow) renderer::RenderGraphPrograms(
        mPackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()));
    mProgramsOrNull.Reset(programsOrNull);
    if (mProgramsOrNull.Get() == nullptr)
    {
        Release();
        outError = QStringLiteral("The capture could not be allocated.");
        return false;
    }
    const renderer::RenderGraphPlan plan = mPackage->GetPlan();
    renderer::RenderGraphCaptureSettings settings;
    settings.TargetSamples = samples;
    settings.PreviewInterval = VIEWPORT_GRAPH_CAPTURE_PREVIEW_INTERVAL;
    // The capture shares the viewport's queue, so Qt's next frame waits for the band in flight.
    settings.TileNanoseconds = VIEWPORT_GRAPH_CAPTURE_TILE_NANOSECONDS;
    settings.Output = source.OutputResource;
    if (settings.Output == format::ABSENT)
    {
        for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
        {
            if (plan.Resources[resource].IsExported == 1 && plan.Resources[resource].Kind == format::Aspect::Color)
            {
                settings.Output = resource;
                break;
            }
        }
    }
    const QByteArray identity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    if (static_cast<usize>(identity.size()) == settings.PackageIdentity.GetSize())
    {
        std::memcpy(settings.PackageIdentity.GetData(), identity.constData(), settings.PackageIdentity.GetSize());
    }
    if (sceneIdentity.isEmpty() == false)
    {
        std::memcpy(settings.SceneIdentity.GetData(), sceneIdentity.constData(), settings.SceneIdentity.GetSize());
    }
    const graphics::rhi::RasterStatus started = mCapture.Start(device,
                                                               surface,
                                                               plan,
                                                               *mProgramsOrNull,
                                                               static_cast<uint32>(requestedSize.width()),
                                                               static_cast<uint32>(requestedSize.height()),
                                                               settings);
    if (started != graphics::rhi::RasterStatus::Ready && started != graphics::rhi::RasterStatus::Pending)
    {
        if (outProblemOrNull != nullptr)
        {
            *outProblemOrNull = mCapture.GetProblem();
        }
        outError = DescribeProblem(mCapture.GetProblem(), mCapture.GetStatus());
        const uint32 warmup = mCapture.GetInfo().WarmupSamples;
        if (warmup >= renderer::MAX_RENDER_GRAPH_CAPTURE_SAMPLES ||
            samples > renderer::MAX_RENDER_GRAPH_CAPTURE_SAMPLES - warmup)
        {
            outError = QStringLiteral("The capture requests %1 samples plus %2 warm-up invocations; the total "
                                      "limit is %3. Reduce Samples or the graph's warm-up setting.")
                           .arg(samples)
                           .arg(warmup)
                           .arg(renderer::MAX_RENDER_GRAPH_CAPTURE_SAMPLES);
        }
        Release();
        return false;
    }
    const renderer::RenderGraphCaptureInfo info = mCapture.GetInfo();
    mExpectedSceneIdentity = sceneIdentity;
    mPackageIdentityHex = QString::fromLatin1(identity.toHex());
    outExtent = QSize(static_cast<int32>(info.Width), static_cast<int32>(info.Height));
    return true;
}

bool ViewportGraphCapture::Begin(const RenderScene& scene,
                                 const renderer::ViewDescription& view,
                                 QString& outError,
                                 uint64 seed)
{
    if (mProgramsOrNull.Get() == nullptr || mExtractionOrNull.Get() != nullptr)
    {
        outError = QStringLiteral("Load the render graph before beginning its capture.");
        return false;
    }
    if (mExpectedSceneIdentity.isEmpty() == false && scene.Identity != mExpectedSceneIdentity)
    {
        outError = QStringLiteral("The World changed before capture began. Capture again to use the current World.");
        Release();
        return false;
    }
    RenderGraphExtraction* extractionOrNull = new (std::nothrow) RenderGraphExtraction;
    mExtractionOrNull.Reset(extractionOrNull);
    // A fixed nonzero revision identifies the frozen extraction and seeds the graph's sampling.
    const uint64 captureRevision = seed == 0 ? static_cast<uint64>(1) : seed;
    QString error;
    if (mExtractionOrNull.Get() == nullptr ||
        MakeRenderGraphExtraction(scene, view, captureRevision, *mExtractionOrNull, error) == false)
    {
        outError = QStringLiteral("The scene cannot be prepared for the graph capture: %1").arg(error);
        Release();
        return false;
    }
    // Accumulating graphs trace rays, whose scene cannot expand a stand.
    static_cast<void>(ExcludeFoliageItems(mExtractionOrNull->Items));
    return true;
}

renderer::RenderGraphCapturePhase ViewportGraphCapture::Service() noexcept
{
    renderer::RenderGraphCapturePhase phase = mCapture.Service();
    if (phase == renderer::RenderGraphCapturePhase::AwaitingScene && mExtractionOrNull.Get() != nullptr)
    {
        // As in the viewport, the one editor view feeds every camera of the plan, and authored lights join
        // the shader inputs.
        const RenderGraphExtraction& extraction = *mExtractionOrNull;
        const QVector<renderer::ViewDescription> cameras(
            static_cast<qsizetype>(mPackage->GetPlan().Description.CameraCount),
            extraction.View);
        renderer::SceneShaderInputs shaderInputs = extraction.ShaderInputs;
        shaderInputs.Lights = {extraction.Scene.AuthoredLights.Lights, extraction.Scene.AuthoredLights.Count};
        shaderInputs.Luminaires = {extraction.Scene.Luminaires.Luminaires, extraction.Scene.Luminaires.Count};
        const graphics::rhi::RasterStatus submitted =
            mCapture.SubmitScene({extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())},
                                 {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())},
                                 {cameras.constData(), static_cast<usize>(cameras.size())},
                                 extraction.Revision,
                                 &shaderInputs);
        phase = mCapture.GetPhase();
        if (submitted != graphics::rhi::RasterStatus::Ready && submitted != graphics::rhi::RasterStatus::Pending)
        {
            fail(DescribeProblem(mCapture.GetProblem(), mCapture.GetStatus()));
            return phase;
        }
    }
    if (phase == renderer::RenderGraphCapturePhase::Failed && mError.isEmpty() == true)
    {
        fail(DescribeProblem(mCapture.GetProblem(), mCapture.GetStatus()));
    }
    // The private graph copied the scene; release the borrowed World as soon as rendering began.
    if (phase == renderer::RenderGraphCapturePhase::Rendering)
    {
        mExtractionOrNull.Reset();
    }
    return phase;
}

void ViewportGraphCapture::Stop() noexcept
{
    mCapture.Stop();
}

void ViewportGraphCapture::Release() noexcept
{
    mCapture.Release();
    mExpectedSceneIdentity.clear();
    mPackageIdentityHex.clear();
    mExtractionOrNull.Reset();
    mProgramsOrNull.Reset();
    mPackage.Reset();
    mIsCaptureProfile = false;
}

QJsonObject ViewportGraphCapture::GetActiveBindings() const
{
    if (mPackage.Get() == nullptr)
    {
        return {};
    }
    const renderer::RenderGraphPlan plan = mPackage->GetPlan();
    const renderer::RenderGraphCaptureInfo info = mCapture.GetInfo();
    QJsonArray passes;
    QString primaryTraversal;
    for (usize passIndex = 0; passIndex < plan.Passes.GetSize(); ++passIndex)
    {
        const format::Pass& pass = plan.Passes[passIndex];
        const bool isRayPass = pass.Program == format::Technique::RayTracing;
        const QString traversalName =
            isRayPass == true ? DescribeRayTraversal(pass.Traversal) : QStringLiteral("Raster");
        if (passIndex == static_cast<usize>(info.AccumulationPass) ||
            (primaryTraversal.isEmpty() == true && isRayPass == true))
        {
            primaryTraversal = traversalName;
        }
        passes.append(QJsonObject{
            {QStringLiteral("passIndex"), static_cast<qint64>(passIndex)},
            {QStringLiteral("isRayPass"), isRayPass},
            {QStringLiteral("rayTraversal"), traversalName},
            {QStringLiteral("rayProgram"), static_cast<qint64>(pass.RayProgram)},
            {QStringLiteral("accumulationSamples"), static_cast<qint64>(pass.AccumulationSamples)},
            {QStringLiteral("toneMappingExposure"), static_cast<float64>(pass.ToneMappingExposure)},
            {QStringLiteral("denoisingQuality"), static_cast<qint64>(pass.DenoisingQuality)},
        });
    }
    return QJsonObject{
        {QStringLiteral("cookedPackageSha256"), mPackageIdentityHex},
        {QStringLiteral("isCaptureProfile"), mIsCaptureProfile},
        {QStringLiteral("rayTraversal"),
         primaryTraversal.isEmpty() == false ? primaryTraversal : QStringLiteral("Raster")},
        {QStringLiteral("passCount"), static_cast<qint64>(plan.Passes.GetSize())},
        {QStringLiteral("cameraCount"), static_cast<qint64>(plan.Description.CameraCount)},
        {QStringLiteral("accumulationPass"), static_cast<qint64>(info.AccumulationPass)},
        {QStringLiteral("outputResource"), static_cast<qint64>(info.Output)},
        {QStringLiteral("passes"), passes},
    };
}

bool ViewportGraphCapture::ReadGenerationIdentity(const ViewportRasterSource& source,
                                                  QByteArray& outIdentity,
                                                  QString& outError,
                                                  QString* outRayConfigurationOrNull)
{
    QByteArray bytes;
    if (source.PackagePath.isEmpty() == true || ReadPackageBytes(source.PackagePath, bytes) == false)
    {
        outError = QStringLiteral("The viewport has no readable runtime generation to capture yet.");
        return false;
    }
    renderer::RenderGraphPackage* packageOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    const core::UniquePtr<renderer::RenderGraphPackage> package{packageOrNull};
    if (package.Get() == nullptr ||
        package->Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) !=
            renderer::RenderGraphPackageStatus::Ready)
    {
        outError = QStringLiteral("The runtime generation %1 could not be decoded for capture.")
                       .arg(QFileInfo(source.PackagePath).fileName());
        return false;
    }
    const BorrowedView<const uint8> identity = package->GetGenerationIdentity();
    const QByteArray generation(reinterpret_cast<const char*>(identity.GetDataOrNull()),
                                static_cast<qsizetype>(identity.GetSize()));
    if (outRayConfigurationOrNull != nullptr)
    {
        outRayConfigurationOrNull->clear();
        const renderer::RenderGraphPlan plan = package->GetPlan();
        for (const format::Pass& pass : plan.Passes)
        {
            if (pass.Program != format::Technique::RayTracing)
            {
                continue;
            }
            // The same generation can be cooked for different root configurations.
            QByteArray names;
            const QString path = GetTargetNamesPath(source.PackagePath);
            const bool hasNames = QFileInfo(path).canonicalFilePath() == path && ReadPackageBytes(path, names) == true;
            const QJsonObject metadata = hasNames == true ? QJsonDocument::fromJson(names).object() : QJsonObject{};
            const QString configuration = metadata.value(QStringLiteral("timing_context"))
                                              .toObject()
                                              .value(QStringLiteral("configuration"))
                                              .toString();
            if (configuration.isEmpty() == true ||
                metadata.value(QStringLiteral("generation")).toString().toLatin1() != generation.toHex() ||
                metadata.value(QStringLiteral("runtime_sha256")).toString().toLatin1() !=
                    QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
            {
                outError = QStringLiteral("The ray graph has no matching build metadata. "
                                          "Build & Preview it again, then reopen Compare with…");
                return false;
            }
            *outRayConfigurationOrNull = configuration;
            break;
        }
    }
    outIdentity = generation;
    return true;
}

bool ViewportGraphCapture::FindExportResource(const QString& packagePath,
                                              const QString& exportId,
                                              uint32& outResource,
                                              QString& outError,
                                              QString* outTargetOrNull)
{
    QByteArray bytes;
    renderer::RenderGraphPackage* packageOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    const core::UniquePtr<renderer::RenderGraphPackage> package{packageOrNull};
    if (ReadPackageBytes(packagePath, bytes) == false || package.Get() == nullptr ||
        package->Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) !=
            renderer::RenderGraphPackageStatus::Ready)
    {
        outError = QStringLiteral("The capture package %1 could not be read or decoded; capture again to rebuild it.")
                       .arg(QFileInfo(packagePath).fileName());
        return false;
    }
    QFile names(GetTargetNamesPath(packagePath));
    const QByteArray namesDocument =
        names.open(QIODevice::ReadOnly) == true ? names.read(RenderGraphPreview::MAX_PACKAGE_BYTES) : QByteArray();
    const RenderGraphTargetCatalogue catalogue =
        MakeTargetCatalogue(package->GetPlan(),
                            package->GetGenerationIdentity(),
                            namesDocument,
                            QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    if (catalogue.HasNames == false)
    {
        outError = QStringLiteral("The capture package %1 has no usable resource names (%2); capture again to rebuild "
                                  "it.")
                       .arg(QFileInfo(packagePath).fileName(), catalogue.NamesProblem);
        return false;
    }
    for (const RenderGraphOperation& operation : catalogue.Operations)
    {
        if (operation.Id != exportId || operation.Kind != QStringLiteral("Export"))
        {
            continue;
        }
        for (const RenderGraphAttachmentUse& attachment : operation.Attachments)
        {
            const qsizetype index = catalogue.Find(attachment.Resource);
            if (attachment.Aspect == QStringLiteral("texture") && index >= 0)
            {
                outResource = catalogue.Targets[index].Resource;
                if (outTargetOrNull != nullptr)
                {
                    *outTargetOrNull = catalogue.Targets[index].Name;
                }
                return true;
            }
        }
    }
    outError = QStringLiteral("The capture package %1 has no Export %2; capture again to rebuild it.")
                   .arg(QFileInfo(packagePath).fileName(), exportId);
    return false;
}

renderer::RenderGraphCapturePhase ViewportGraphCapture::GetPhase() const noexcept
{
    return mCapture.GetPhase();
}

bool ViewportGraphCapture::IsRunning() const noexcept
{
    const renderer::RenderGraphCapturePhase phase = mCapture.GetPhase();
    return phase != renderer::RenderGraphCapturePhase::Idle && phase != renderer::RenderGraphCapturePhase::Complete &&
           phase != renderer::RenderGraphCapturePhase::Stopped && phase != renderer::RenderGraphCapturePhase::Failed;
}

renderer::RenderGraphCaptureInfo ViewportGraphCapture::GetInfo() const noexcept
{
    return mCapture.GetInfo();
}

BorrowedView<const renderer::RenderGraphCapturePixel> ViewportGraphCapture::GetPixels() const noexcept
{
    return mCapture.GetPixels();
}

ViewportDisplayTransform ViewportGraphCapture::GetDisplayTransform() const noexcept
{
    if (mPackage.Get() == nullptr)
    {
        return {};
    }
    const renderer::RenderGraphPlan plan = mPackage->GetPlan();
    const uint32 passIndex = mCapture.GetInfo().AccumulationPass;
    if (passIndex >= plan.Passes.GetSize() || plan.Passes[passIndex].ToneMappingExposure <= 0)
    {
        return {};
    }
    const format::Pass& pass = plan.Passes[passIndex];
    const renderer::ToneCurve curve = pass.ToneMappingCurve == format::DisplayCurve::PbrNeutral
                                          ? renderer::ToneCurve::PbrNeutral
                                          : renderer::ToneCurve::Reinhard;
    return { .Exposure = pass.ToneMappingExposure, .Curve = curve };
}

QImage ViewportGraphCapture::MakeDisplayImage(const ViewportDisplayTransform& display) const
{
    const renderer::RenderGraphCaptureInfo info = mCapture.GetInfo();
    const int32 height = static_cast<int32>(info.Height);
    QImage image(static_cast<int32>(info.Width), height, QImage::Format_RGB32);
    QString error;
    if (image.isNull() == true || EncodeDisplayRows(display, 0, height, image, error) == false)
    {
        return {};
    }
    return image;
}

bool ViewportGraphCapture::EncodeDisplayRows(const ViewportDisplayTransform& display,
                                             int32 firstRow,
                                             int32 rowCount,
                                             QImage& inoutImage,
                                             QString& outError) const
{
    const renderer::RenderGraphCaptureInfo info = mCapture.GetInfo();
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = mCapture.GetPixels();
    if (pixels.IsEmpty() == true || pixels.GetSize() != usize{info.Width} * info.Height)
    {
        outError = QStringLiteral("The render graph capture has no read-back pixels yet.");
        return false;
    }
    if (inoutImage.size() != QSize(static_cast<int32>(info.Width), static_cast<int32>(info.Height)) ||
        inoutImage.format() != QImage::Format_RGB32 || firstRow < 0 || rowCount <= 0 ||
        rowCount > inoutImage.height() - firstRow)
    {
        outError = QStringLiteral("The display image does not match the render graph capture.");
        return false;
    }
    constexpr float32 CHANNEL_MAXIMUM = 255;
    for (int32 y = firstRow; y < firstRow + rowCount; ++y)
    {
        QRgb* row = reinterpret_cast<QRgb*>(inoutImage.scanLine(y));
        for (uint32 x = 0; x < info.Width; ++x)
        {
            const math::Vector3 encoded =
                EncodeReferenceDisplayColor(pixels[static_cast<usize>(y) * info.Width + x].Mean, display);
            row[x] = qRgb(qRound(encoded.X * CHANNEL_MAXIMUM),
                          qRound(encoded.Y * CHANNEL_MAXIMUM),
                          qRound(encoded.Z * CHANNEL_MAXIMUM));
        }
    }
    return true;
}

QString ViewportGraphCapture::GetDisplayImagePath(const QString& capturePath)
{
    const QFileInfo info(capturePath);
    return info.dir().filePath(info.completeBaseName() + QStringLiteral(".png"));
}

bool ViewportGraphCapture::Save(const QString& capturePath,
                                QString& outError,
                                const ViewportDisplayTransform& display) const
{
    Array<uint8> bytes;
    if (mCapture.Encode(bytes) != graphics::rhi::RasterStatus::Ready)
    {
        outError = QStringLiteral("The render graph capture has no read-back pixels to save yet.");
        return false;
    }
    const QImage image = MakeDisplayImage(display);
    QSaveFile capture(capturePath);
    if (capture.open(QIODevice::WriteOnly) == false ||
        capture.write(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qint64>(bytes.GetSize())) !=
            static_cast<qint64>(bytes.GetSize()) ||
        capture.commit() == false)
    {
        outError = QStringLiteral("Could not write %1: %2").arg(capturePath, capture.errorString());
        return false;
    }
    const QString pngPath = GetDisplayImagePath(capturePath);
    QSaveFile png(pngPath);
    if (png.open(QIODevice::WriteOnly) == false || image.save(&png, "PNG") == false || png.commit() == false)
    {
        outError = QStringLiteral("Could not write %1: %2").arg(pngPath, png.errorString());
        return false;
    }
    return true;
}

void ViewportGraphCapture::fail(const QString& message) noexcept
{
    mError = message;
}
} // namespace ludus::editor
