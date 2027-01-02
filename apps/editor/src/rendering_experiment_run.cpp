#include "internal/rendering_experiment_run.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/capture.h>

#include "internal/captured_image_view.h"
#include "internal/reference_capture_window.h"
#include "internal/reference_comparison.h"
#include "internal/render_graph_capture_profile.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_targets.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"

#include <QColorSpace>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QPainter>
#include <QRegularExpression>
#include <QSaveFile>

#include <bit>
#include <cstring>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;

constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
constexpr qint64 MAXIMUM_PARENT_MANIFEST_BYTES = qint64{2} * 1024 * 1024;
constexpr qint64 MAXIMUM_PARENT_CAPTURE_BYTES = qint64{256} * 1024 * 1024;
constexpr int32 DECIMAL_BASE = 10;
constexpr int32 STEM_INDEX_DIGITS = 2;

QString DescribeExtent(const QSize& size)
{
    return QStringLiteral("%1 × %2").arg(size.width()).arg(size.height());
}

QString MakeFilenameComponent(QString text, const QString& fallback)
{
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

QString MakeRowStem(qsizetype index, const ExperimentPlannedRow& row, const RenderGraphCaptureTarget& resolvedTarget)
{
    QString graph = row.IsReferenceBaseline == true ? QStringLiteral("rt1-reference")
                                                    : QFileInfo(resolvedTarget.Library).fileName();
    const QString sourceSuffix = QStringLiteral(".lurender.json");
    if (graph.endsWith(sourceSuffix) == true)
    {
        graph.chop(sourceSuffix.size());
    }
    const QString configuration =
        row.IsReferenceBaseline == true ? QStringLiteral("baseline") : resolvedTarget.Configuration;
    const QString output = row.IsReferenceBaseline == true ? QStringLiteral("radiance") : resolvedTarget.Output;
    return QStringLiteral("%1-p%2-r%3-%4--%5--%6")
        .arg(index + 1, STEM_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
        .arg(row.PoseIndex + 1, STEM_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
        .arg(row.RepeatIndex + 1, STEM_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
        .arg(MakeFilenameComponent(graph, QStringLiteral("graph")),
             MakeFilenameComponent(configuration, QStringLiteral("unknown-configuration")),
             MakeFilenameComponent(output, QStringLiteral("final-output")));
}

RenderGraphCaptureTarget DescribeRuntimeTarget(const QString& path, const QString& output)
{
    const QString configuration =
        path == GetDefaultRenderGraphRuntime() ? QStringLiteral("Default") : QStringLiteral("Unknown configuration");
    return {QFileInfo(path).completeBaseName(), configuration, output, true};
}

QByteArray ReadPackageIdentityBytes(const QString& path)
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

bool HasReferenceSamples(BorrowedView<const renderer::ReferencePixel> pixels)
{
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        if (pixels[index].Samples != 0)
        {
            return true;
        }
    }
    return false;
}

QImage ReadDisplayImageFile(const QString& path, QString& outError)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    if (size.isValid() == false || size.width() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) ||
        size.height() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE))
    {
        outError = QStringLiteral("Export a readable PNG, JPEG or WebP with a long side no larger than %1.")
                       .arg(MAXIMUM_REFERENCE_LONG_SIDE);
        return {};
    }
    QImage source = reader.read();
    if (source.isNull() == true)
    {
        outError = QStringLiteral("Could not read the baseline image %1: %2.").arg(path, reader.errorString());
        return {};
    }
    const QColorSpace srgb(QColorSpace::SRgb);
    if (source.colorSpace().isValid() == true && source.colorSpace() != srgb)
    {
        source.convertToColorSpace(srgb);
    }
    QImage opaque(source.size(), QImage::Format_RGB32);
    if (opaque.isNull() == true)
    {
        outError = QStringLiteral("Could not allocate the baseline image.");
        return {};
    }
    opaque.fill(Qt::black);
    QPainter painter(&opaque);
    painter.drawImage(QPoint{}, source);
    painter.end();
    opaque.setColorSpace(srgb);
    return opaque;
}

bool ReadGraphCaptureFile(const QString& path,
                          Array<renderer::RenderGraphCapturePixel>& outPixels,
                          QSize& outExtent,
                          uint32& outTargetSamples,
                          QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open saved capture %1: %2.").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(MAXIMUM_PARENT_CAPTURE_BYTES + 1);
    if (bytes.size() > MAXIMUM_PARENT_CAPTURE_BYTES ||
        static_cast<usize>(bytes.size()) < static_cast<usize>(format::CAPTURE_HEADER_BYTES))
    {
        outError = QStringLiteral("Saved capture %1 is truncated or exceeds the size limit.").arg(path);
        return false;
    }
    if (std::memcmp(bytes.constData(), format::CAPTURE_MAGIC, format::CAPTURE_MAGIC_BYTES) != 0)
    {
        outError = QStringLiteral("Saved capture %1 is not a valid LURGCAP file.").arg(path);
        return false;
    }
    const uint8* data = reinterpret_cast<const uint8*>(bytes.constData());
    const usize totalBytes = static_cast<usize>(bytes.size());
    uint32 version = 0;
    uint32 headerSize = 0;
    uint32 pixelSize = 0;
    uint32 width = 0;
    uint32 height = 0;
    uint32 targetSamples = 0;
    const auto readWord = [data, totalBytes](usize offset, uint32& outWord) {
        if (offset + sizeof(uint32) > totalBytes)
        {
            return false;
        }
        return foundation::TryReadLittleEndian({data + offset, sizeof(uint32)}, outWord);
    };
    if (readWord(format::CAPTURE_VERSION_OFFSET, version) == false ||
        readWord(format::CAPTURE_HEADER_SIZE_OFFSET, headerSize) == false ||
        readWord(format::CAPTURE_PIXEL_SIZE_OFFSET, pixelSize) == false ||
        readWord(format::CAPTURE_WIDTH_OFFSET, width) == false ||
        readWord(format::CAPTURE_HEIGHT_OFFSET, height) == false ||
        readWord(format::CAPTURE_TARGET_SAMPLES_OFFSET, targetSamples) == false || version != format::CAPTURE_VERSION ||
        headerSize != format::CAPTURE_HEADER_BYTES || pixelSize != format::CAPTURE_PIXEL_BYTES || width == 0 ||
        height == 0)
    {
        outError = QStringLiteral("Saved capture %1 has an unsupported header layout.").arg(path);
        return false;
    }
    const uint64 pixelCount = static_cast<uint64>(width) * static_cast<uint64>(height);
    const uint64 expectedBytes =
        static_cast<uint64>(headerSize) + pixelCount * static_cast<uint64>(format::CAPTURE_PIXEL_BYTES);
    if (expectedBytes != static_cast<uint64>(totalBytes))
    {
        outError = QStringLiteral("Saved capture %1 pixel payload size does not match its header.").arg(path);
        return false;
    }
    Array<renderer::RenderGraphCapturePixel> pixels;
    if (pixels.TryResize(static_cast<usize>(pixelCount)) == false)
    {
        outError = QStringLiteral("Could not allocate memory to read saved capture %1.").arg(path);
        return false;
    }
    constexpr usize RED_OFFSET = 0;
    constexpr usize GREEN_OFFSET = 4;
    constexpr usize BLUE_OFFSET = 8;
    constexpr usize SAMPLES_OFFSET = 12;
    for (uint64 index = 0; index < pixelCount; ++index)
    {
        const usize base = static_cast<usize>(headerSize) +
                           static_cast<usize>(index) * static_cast<usize>(format::CAPTURE_PIXEL_BYTES);
        uint32 redWord = 0;
        uint32 greenWord = 0;
        uint32 blueWord = 0;
        uint32 samples = 0;
        if (readWord(base + RED_OFFSET, redWord) == false || readWord(base + GREEN_OFFSET, greenWord) == false ||
            readWord(base + BLUE_OFFSET, blueWord) == false || readWord(base + SAMPLES_OFFSET, samples) == false)
        {
            outError = QStringLiteral("Could not decode pixel data from %1.").arg(path);
            return false;
        }
        pixels[static_cast<usize>(index)] = renderer::RenderGraphCapturePixel
        {
            .Mean = {std::bit_cast<float32>(redWord),
                     std::bit_cast<float32>(greenWord),
                     std::bit_cast<float32>(blueWord)},
            .Samples = samples,
        };
    }
    outPixels = Move(pixels);
    outExtent = QSize(static_cast<int32>(width), static_cast<int32>(height));
    outTargetSamples = targetSamples;
    return true;
}

QJsonArray MakeWorldToClipArray(const renderer::ViewDescription& view)
{
    QJsonArray worldToClip;
    for (const math::Vector4& column : view.WorldToClip.Columns)
    {
        worldToClip.append(static_cast<float64>(column.X));
        worldToClip.append(static_cast<float64>(column.Y));
        worldToClip.append(static_cast<float64>(column.Z));
        worldToClip.append(static_cast<float64>(column.W));
    }
    return worldToClip;
}

QString GetPlannedRowLabel(const ExperimentPlannedRow& row)
{
    if (row.IsReferenceBaseline == true)
    {
        return QStringLiteral("RT1 reference");
    }
    return row.Output.Target.GetLabel();
}
} // namespace

RenderingExperimentRun::~RenderingExperimentRun()
{
    Stop();
}

bool RenderingExperimentRun::Start(RenderPreview& inoutPreview,
                                   RendererWorkspace& inoutWorkspace,
                                   const ExperimentRecipe& recipe,
                                   const QString& directory,
                                   QString& outError,
                                   const QString& worldPath)
{
    QImage loadedDisplayBaseline;
    if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
    {
        if (recipe.BaselineDisplayImagePath.isEmpty() == false)
        {
            loadedDisplayBaseline = ReadDisplayImageFile(recipe.BaselineDisplayImagePath, outError);
            if (loadedDisplayBaseline.isNull() == true)
            {
                return false;
            }
        }
    }
    const ExperimentValidationResult plan =
        ValidateAndPlanExperiment(recipe,
                                  inoutPreview.GetDrawableSize(),
                                  loadedDisplayBaseline.isNull() == false ? &loadedDisplayBaseline : nullptr);
    if (plan.IsValid == false)
    {
        outError = plan.Errors.join(QLatin1Char('\n'));
        return false;
    }
    return startPlannedRun(inoutPreview,
                           inoutWorkspace,
                           recipe,
                           plan,
                           plan.Rows,
                           loadedDisplayBaseline,
                           directory,
                           worldPath,
                           {},
                           {},
                           {},
                           nullptr,
                           outError);
}

bool RenderingExperimentRun::StartRepeatRow(RenderPreview& inoutPreview,
                                            RendererWorkspace& inoutWorkspace,
                                            const QString& parentManifestPath,
                                            const QString& rowId,
                                            const QString& directory,
                                            QString& outError,
                                            const QString& worldPath)
{
    QFile manifestFile(parentManifestPath);
    if (manifestFile.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open saved comparison manifest %1: %2.")
                       .arg(parentManifestPath, manifestFile.errorString());
        return false;
    }
    const QByteArray bytes = manifestFile.read(MAXIMUM_PARENT_MANIFEST_BYTES + 1);
    if (bytes.size() > MAXIMUM_PARENT_MANIFEST_BYTES)
    {
        outError =
            QStringLiteral("Saved comparison manifest %1 exceeds the admitted size limit.").arg(parentManifestPath);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument manifestDoc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || manifestDoc.isObject() == false)
    {
        outError = QStringLiteral("Could not parse saved comparison manifest %1: %2.")
                       .arg(parentManifestPath, parseError.errorString());
        return false;
    }
    const QJsonObject parentManifest = manifestDoc.object();
    const QDir parentDirectory = QFileInfo(parentManifestPath).absoluteDir();
    const QString recipeFileName =
        parentManifest.value(QStringLiteral("recipeFile")).toString(QStringLiteral("recipe.luexperiment.json"));
    ExperimentRecipe recipe;
    if (LoadExperimentRecipeFile(parentDirectory.filePath(recipeFileName), recipe, outError) == false)
    {
        return false;
    }
    const QSize parentExtent(parentManifest.value(QStringLiteral("width")).toInt(0),
                             parentManifest.value(QStringLiteral("height")).toInt(0));
    if (parentExtent.isEmpty() == false)
    {
        recipe.ExplicitExtent = parentExtent;
    }

    QImage loadedDisplayBaseline;
    if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
    {
        const QString parentBaselinePng = parentDirectory.filePath(QStringLiteral("baseline.png"));
        const QString imageSource =
            QFileInfo::exists(parentBaselinePng) == true ? parentBaselinePng : recipe.BaselineDisplayImagePath;
        loadedDisplayBaseline = ReadDisplayImageFile(imageSource, outError);
        if (loadedDisplayBaseline.isNull() == true)
        {
            return false;
        }
    }
    const ExperimentValidationResult plan =
        ValidateAndPlanExperiment(recipe,
                                  parentExtent.isEmpty() == false ? parentExtent : inoutPreview.GetDrawableSize(),
                                  loadedDisplayBaseline.isNull() == false ? &loadedDisplayBaseline : nullptr);
    if (plan.IsValid == false)
    {
        outError = plan.Errors.join(QLatin1Char('\n'));
        return false;
    }

    QVector<ExperimentPlannedRow> selectedRows;
    for (const ExperimentPlannedRow& row : plan.Rows)
    {
        if (row.RowId == rowId)
        {
            selectedRows.append(row);
            break;
        }
    }
    if (selectedRows.isEmpty() == true)
    {
        outError = QStringLiteral("Row '%1' was not found in the saved experiment recipe.").arg(rowId);
        return false;
    }

    // If repeating a non-baseline row, load the parent's frozen baseline artifact read-only so the original
    // folder stays untouched and we never silently replace the baseline.
    FrozenBaseline parentBaseline;
    const FrozenBaseline* parentBaselineOrNull = nullptr;
    const ExperimentPlannedRow& targetRow = selectedRows.front();
    if (targetRow.IsBaseline == false && targetRow.BaselineRowId.isEmpty() == false &&
        recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate)
    {
        for (const QJsonValueConstRef value : parentManifest.value(QStringLiteral("results")).toArray())
        {
            const QJsonObject candidate = value.toObject();
            if (candidate.value(QStringLiteral("rowId")).toString() != targetRow.BaselineRowId)
            {
                continue;
            }
            parentBaseline.State = candidate.value(QStringLiteral("state")).toString();
            parentBaseline.Error = candidate.value(QStringLiteral("message")).toString();
            parentBaseline.Label = candidate.value(QStringLiteral("label")).toString();
            parentBaseline.Origin = QStringLiteral("parent_result");
            parentBaseline.TotalMilliseconds = candidate.value(QStringLiteral("timings"))
                                                   .toObject()
                                                   .value(QStringLiteral("totalMilliseconds"))
                                                   .toDouble(0);
            const QString imageName = candidate.value(QStringLiteral("image")).toString();
            if (imageName.isEmpty() == false)
            {
                QString ignoredError;
                parentBaseline.DisplayImage = ReadDisplayImageFile(parentDirectory.filePath(imageName), ignoredError);
            }
            const QString captureName = candidate.value(QStringLiteral("capture")).toString();
            if (captureName.isEmpty() == false)
            {
                QSize captureExtent;
                uint32 targetSamples = 0;
                QString captureError;
                if (ReadGraphCaptureFile(parentDirectory.filePath(captureName),
                                         parentBaseline.GraphPixels,
                                         captureExtent,
                                         targetSamples,
                                         captureError) == true &&
                    captureExtent == plan.ResolvedExtent)
                {
                    parentBaseline.GraphTargetSamples = targetSamples;
                }
                else
                {
                    parentBaseline.GraphPixels = {};
                }
            }
            if (parentBaseline.DisplayImage.isNull() == false || parentBaseline.GraphPixels.IsEmpty() == false)
            {
                parentBaselineOrNull = &parentBaseline;
            }
            break;
        }
    }

    return startPlannedRun(inoutPreview,
                           inoutWorkspace,
                           recipe,
                           plan,
                           selectedRows,
                           loadedDisplayBaseline,
                           directory,
                           worldPath.isEmpty() == false ? worldPath : recipe.WorldPath,
                           parentManifestPath,
                           rowId,
                           parentManifest,
                           parentBaselineOrNull,
                           outError);
}

bool RenderingExperimentRun::startPlannedRun(RenderPreview& inoutPreview,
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
                                             QString& outError)
{
    RenderGraphPreview* graphOrNull = inoutWorkspace.GetPreviewOrNull();
    if (IsRunning() == true || inoutPreview.HasDevice() == false || graphOrNull == nullptr ||
        activeRows.isEmpty() == true)
    {
        outError = QStringLiteral("Open a World with a ready project render graph before starting an experiment.");
        return false;
    }
    const ViewportRasterSource source = GetViewportRasterSource(*graphOrNull);
    QByteArray identity;
    if (ViewportGraphCapture::ReadGenerationIdentity(source, identity, outError) == false)
    {
        return false;
    }
    const QSize extent = plan.ResolvedExtent;
    const RenderScene frozenScene = inoutPreview.Scene();

    // Freeze every pose's ViewDescription against the frozen scene before dispatching any GPU work.
    QVector<renderer::ViewDescription> frozenPoseViews;
    frozenPoseViews.reserve(recipe.Poses.size());
    for (const ExperimentCameraPose& pose : recipe.Poses)
    {
        renderer::ViewDescription view;
        if (DescribeExperimentPoseView(frozenScene,
                                       pose,
                                       static_cast<uint32>(extent.width()),
                                       static_cast<uint32>(extent.height()),
                                       view,
                                       outError) == false)
        {
            return false;
        }
        frozenPoseViews.append(view);
    }

    const QDir outputDirectory(directory);
    if (outputDirectory.exists() == false && QDir().mkpath(directory) == false)
    {
        outError = QStringLiteral("Could not create experiment results folder %1.").arg(directory);
        return false;
    }

    if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage &&
        WritePngAtomically(outputDirectory.filePath(QStringLiteral("baseline.png")), displayBaseline, outError) ==
            false)
    {
        return false;
    }

    ExperimentRecipe frozenRecipe = recipe;
    if (worldPath.isEmpty() == false)
    {
        frozenRecipe.WorldPath = worldPath;
    }
    const QString worldFileSha256 = ComputeFileSha256Hex(frozenRecipe.WorldPath);
    if (worldFileSha256.isEmpty() == false)
    {
        frozenRecipe.WorldFileSha256 = worldFileSha256;
    }
    if (SaveExperimentRecipeFile(outputDirectory.filePath(QStringLiteral("recipe.luexperiment.json")),
                                 frozenRecipe,
                                 outError) == false)
    {
        return false;
    }

    const QByteArray viewportPackageIdentity = ReadPackageIdentityBytes(source.PackagePath);
    const QByteArray viewportFallbackIdentity = ReadPackageIdentityBytes(source.FallbackPath);
    RenderGraphCaptureTarget viewportTarget = DescribeRuntimeTarget(source.PackagePath, source.OutputTarget);
    const RenderGraphPreviewSource& active = graphOrNull->GetActiveSource();
    if (active.RuntimeIdentity.isEmpty() == false && active.RuntimeIdentity == viewportPackageIdentity.toHex())
    {
        if (active.RootFile.isEmpty() == false)
        {
            viewportTarget.Library = active.RootFile;
            if (active.ModelDirectory.isEmpty() == false)
            {
                viewportTarget.ProjectFolder = QDir(active.ModelDirectory).dirName();
            }
        }
        if (active.Configuration.isEmpty() == false)
        {
            viewportTarget.Configuration = active.Configuration;
        }
    }

    QVector<ExperimentPlannedRow> resolvedRows = activeRows;
    for (ExperimentPlannedRow& row : resolvedRows)
    {
        if (row.IsReferenceBaseline == false && row.Output.HasSavedTarget == false)
        {
            row.Output.Target = viewportTarget;
        }
        else if (row.Output.Target.IsRootConfiguration == false)
        {
            row.Output.Target.ProjectFolder = viewportTarget.ProjectFolder;
        }
        row.SourceIdentity = row.Output.HasSavedTarget == true && row.Output.Target.IsRootConfiguration == true &&
                                     row.Output.Target.ProjectFolder.isEmpty() == false
                                 ? inoutWorkspace.GetSavedCaptureIdentity(row.Output.Target)
                                 : identity;
    }

    const QByteArray rootGraphSaved =
        inoutWorkspace.GetDocument().GetSaved(inoutWorkspace.GetDocument().GetRootGraph());
    const QString graphSourceSha256 =
        rootGraphSaved.isEmpty() == false
            ? QString::fromLatin1(QCryptographicHash::hash(rootGraphSaved, QCryptographicHash::Sha256).toHex())
            : QString{};

    mWorkspace = &inoutWorkspace;
    mDevice = inoutPreview.GetDevice();
    mSurface = inoutPreview.GetSurface();
    mScene = frozenScene;
    mWorldRevision = inoutPreview.GetWorldRevision();
    mWorldPath = frozenRecipe.WorldPath;
    mWorldFileSha256 = worldFileSha256;
    mGraphSourceSha256 = graphSourceSha256;
    mExtent = extent;
    mViewportSource = source;
    mViewportPackageIdentity = viewportPackageIdentity;
    mViewportFallbackIdentity = viewportFallbackIdentity;
    mViewportConfiguration = inoutWorkspace.GetConfiguration();
    mGenerationIdentity = identity;
    mRecipe = frozenRecipe;
    mPlannedRows = resolvedRows;
    mPoseViews = frozenPoseViews;
    mEnvironment = CaptureExperimentEnvironmentProvenance(mDevice);
    mParentManifestPath = parentManifestPath;
    mRepeatedRowId = repeatedRowId;
    mParentManifest = parentManifest;
    mInputChanges = {};
    if (mParentManifest.isEmpty() == false)
    {
        const QJsonObject currentProvenance{
            {QStringLiteral("worldPath"), mWorldPath},
            {QStringLiteral("worldFileSha256"), mWorldFileSha256},
            {QStringLiteral("sceneIdentity"), QString::fromLatin1(mScene.Identity.toHex())},
            {QStringLiteral("sceneAssetsIdentity"), QString::fromLatin1(mScene.AssetsIdentity.toHex())},
            {QStringLiteral("graphGeneration"), QString::fromLatin1(mGenerationIdentity.toHex())},
            {QStringLiteral("graphSourceSha256"), mGraphSourceSha256},
            {QStringLiteral("environment"), mEnvironment},
        };
        mInputChanges = CompareExperimentProvenance(mParentManifest, currentProvenance, mRepeatedRowId);
    }

    mDisplayBaseline = displayBaseline;
    mBaselinesByRowId.clear();
    if (parentBaselineOrNull != nullptr && mPlannedRows.front().BaselineRowId.isEmpty() == false)
    {
        FrozenBaseline copied;
        copied.State = parentBaselineOrNull->State;
        copied.Error = parentBaselineOrNull->Error;
        copied.Label = parentBaselineOrNull->Label;
        copied.Origin = parentBaselineOrNull->Origin;
        copied.DisplayImage = parentBaselineOrNull->DisplayImage;
        if (parentBaselineOrNull->GraphPixels.IsEmpty() == false)
        {
            static_cast<void>(copied.GraphPixels.TryAddRange(
                {parentBaselineOrNull->GraphPixels.GetData(), parentBaselineOrNull->GraphPixels.GetSize()}));
        }
        copied.GraphTargetSamples = parentBaselineOrNull->GraphTargetSamples;
        copied.TotalMilliseconds = parentBaselineOrNull->TotalMilliseconds;
        copied.IsReference = parentBaselineOrNull->IsReference;
        copied.IsDisplayOnly = parentBaselineOrNull->IsDisplayOnly;
        mBaselinesByRowId.insert(mPlannedRows.front().BaselineRowId, Move(copied));
        if (parentBaselineOrNull->DisplayImage.isNull() == false)
        {
            QString ignoredError;
            static_cast<void>(WritePngAtomically(outputDirectory.filePath(QStringLiteral("baseline.png")),
                                                 parentBaselineOrNull->DisplayImage,
                                                 ignoredError));
        }
    }

    switch (recipe.BaselineKind)
    {
        case GraphComparisonBaselineKind::Reference:
            mBaselineState = QStringLiteral("pending");
            break;
        case GraphComparisonBaselineKind::DisplayImage:
            mBaselineState = QStringLiteral("supplied");
            break;
        case GraphComparisonBaselineKind::FirstCandidate:
            mBaselineState = parentBaselineOrNull != nullptr ? parentBaselineOrNull->State : QStringLiteral("pending");
            break;
        case GraphComparisonBaselineKind::None:
            mBaselineState = QStringLiteral("none");
            break;
    }
    mBaselineError.clear();
    mDirectory = directory;
    mResults = {};
    mRowIndex = 0;
    mHasRequestedRow = false;
    mPhase = Phase::NextRow;
    mStatus =
        QStringLiteral("Frozen World and %1 planned %2 at %3.")
            .arg(mPlannedRows.size())
            .arg(mPlannedRows.size() == 1 ? QStringLiteral("row") : QStringLiteral("rows"), DescribeExtent(extent));
    writeManifest(QStringLiteral("running"));
    mPreview = &inoutPreview;
    mPreview->BeginGpuCapture();
    return true;
}

void RenderingExperimentRun::Service()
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
        case Phase::NextRow:
            if (mRowIndex >= mPlannedRows.size())
            {
                finishRun(QLatin1StringView("finished"), QStringLiteral("All experiment rows processed."));
                return;
            }
            mPrepareTimer.restart();
            mActivePrepareMilliseconds = 0;
            mPhase = Phase::PreparingRow;
            break;
        case Phase::PreparingRow:
            break;
        case Phase::Reference: {
            const ViewportReferencePhase phase = mReference.Service(REFERENCE_SERVICE_BUDGET_NANOSECONDS);
            if (phase == ViewportReferencePhase::Complete || phase == ViewportReferencePhase::Failed)
            {
                finishRow(phase == ViewportReferencePhase::Complete ? QStringLiteral("complete")
                                                                    : QStringLiteral("failed"),
                          mReference.GetError());
                return;
            }
            renderer::ReferenceCaptureInfo progress;
            const uint32 samples = mReference.GetInfo(progress) == true ? progress.MinimumSamples : 0;
            const ExperimentPlannedRow& row = mPlannedRows.at(mRowIndex);
            mStatus = QStringLiteral("Row %1/%2 · %3 · RT1 · %4 / %5 spp.")
                          .arg(mRowIndex + 1)
                          .arg(mPlannedRows.size())
                          .arg(row.PoseName)
                          .arg(samples)
                          .arg(row.EffectiveSamples);
            return;
        }
        case Phase::Graph: {
            const renderer::RenderGraphCapturePhase phase = mGraph.Service();
            if (phase == renderer::RenderGraphCapturePhase::Complete ||
                phase == renderer::RenderGraphCapturePhase::Failed)
            {
                finishRow(phase == renderer::RenderGraphCapturePhase::Complete ? QStringLiteral("complete")
                                                                               : QStringLiteral("failed"),
                          mGraph.GetError());
                return;
            }
            const renderer::RenderGraphCaptureInfo info = mGraph.GetInfo();
            const ExperimentPlannedRow& row = mPlannedRows.at(mRowIndex);
            mStatus = QStringLiteral("Row %1/%2 · %3 · %4 · %5 / %6 invocations.")
                          .arg(mRowIndex + 1)
                          .arg(mPlannedRows.size())
                          .arg(row.PoseName, GetPlannedRowLabel(row))
                          .arg(info.SubmittedSamples)
                          .arg(info.TargetSamples);
            return;
        }
        case Phase::DisplayFrame: {
            const ViewportRasterPhase phase = mRaster.Service();
            if (phase == ViewportRasterPhase::Complete || phase == ViewportRasterPhase::Failed)
            {
                finishRow(phase == ViewportRasterPhase::Complete ? QStringLiteral("complete")
                                                                 : QStringLiteral("failed"),
                          mRaster.GetError());
            }
            return;
        }
    }
    prepareRow();
}

void RenderingExperimentRun::prepareRow()
{
    const ExperimentPlannedRow& row = mPlannedRows.at(mRowIndex);
    mStatus = QStringLiteral("Preparing row %1/%2 · %3 · %4.")
                  .arg(mRowIndex + 1)
                  .arg(mPlannedRows.size())
                  .arg(row.PoseName, GetPlannedRowLabel(row));
    if (mWorkspace.isNull() == true)
    {
        Stop();
        return;
    }

    if (row.IsReferenceBaseline == true)
    {
        ViewportReferenceSettings settings = mRecipe.ReferenceSettings;
        settings.Samples = row.EffectiveSamples;
        settings.Seed = row.Seed;
        QString error;
        mActivePrepareMilliseconds = static_cast<float64>(mPrepareTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
        mRenderTimer.restart();
        if (mReference.Start(mDevice, mSurface, mScene, mPoseViews.at(row.PoseIndex), mExtent, settings, error) ==
            false)
        {
            finishRow(QStringLiteral("failed"), error);
            return;
        }
        mPhase = Phase::Reference;
        return;
    }

    ViewportRasterSource source = mViewportSource;
    QString profile;
    QString error;
    if (row.Output.HasSavedTarget == true)
    {
        RenderGraphLibraryCapture* libraryOrNull = mWorkspace->GetLibraryCaptureOrNull();
        if (libraryOrNull == nullptr)
        {
            finishRow(QStringLiteral("failed"),
                      QStringLiteral("Build the project render graph before capturing saved configurations."));
            return;
        }
        const bool isRequested = libraryOrNull->GetGenerationIdentity() == row.SourceIdentity &&
                                 libraryOrNull->GetTarget() == row.Output.Target;
        if (mHasRequestedRow == false && libraryOrNull->IsReadyFor(row.SourceIdentity, row.Output.Target) == false)
        {
            if (mWorkspace->IsJobActive() == false)
            {
                mHasRequestedRow = true;
                libraryOrNull->Request(row.SourceIdentity, row.Output.Target);
            }
            return;
        }
        if (isRequested == false || libraryOrNull->GetState() == LibraryCaptureState::Failed)
        {
            finishRow(QStringLiteral("failed"),
                      isRequested == true
                          ? libraryOrNull->GetError()
                          : QStringLiteral("The capture build request was replaced. Retry after graph jobs finish."));
            return;
        }
        if (libraryOrNull->IsReadyFor(row.SourceIdentity, row.Output.Target) == false)
        {
            return;
        }
        source = {};
        source.PackagePath = libraryOrNull->GetPackagePath();
        source.OutputTarget = row.Output.Target.IsRootConfiguration == true
                                  ? row.Output.Target.Output
                                  : QString::fromLatin1(LIBRARY_CAPTURE_EXPORT);
        if (source.OutputTarget.isEmpty() == false &&
            ViewportGraphCapture::FindExportResource(source.PackagePath,
                                                     source.OutputTarget,
                                                     source.OutputResource,
                                                     error,
                                                     &source.OutputTarget) == false)
        {
            finishRow(QStringLiteral("failed"), error);
            return;
        }
        profile = libraryOrNull->GetProfilePath();
    }
    else
    {
        RenderGraphCaptureProfile* profileOrNull = mWorkspace->GetCaptureProfileOrNull();
        if (row.Output.IsDisplayFrame == false && profileOrNull != nullptr)
        {
            if (mWorkspace->GetConfiguration() != mViewportConfiguration)
            {
                finishRow(QStringLiteral("failed"),
                          QStringLiteral("The viewport configuration changed. Select a saved root configuration "
                                         "row to capture it independently of the viewport."));
                return;
            }
            if (mHasRequestedRow == false && profileOrNull->IsReadyFor(mGenerationIdentity) == false)
            {
                if (mWorkspace->IsJobActive() == false)
                {
                    mHasRequestedRow = true;
                    profileOrNull->Request(mGenerationIdentity);
                }
                return;
            }
            if (profileOrNull->GetGenerationIdentity() != mGenerationIdentity ||
                profileOrNull->GetState() == CaptureProfileState::Failed)
            {
                finishRow(QStringLiteral("failed"),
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
            ReadPackageIdentityBytes(source.PackagePath) != mViewportPackageIdentity ||
            (row.Output.IsDisplayFrame == true &&
             ReadPackageIdentityBytes(source.FallbackPath) != mViewportFallbackIdentity))
        {
            finishRow(QStringLiteral("failed"),
                      QStringLiteral("The frozen viewport package is unavailable. Build and start a new run, "
                                     "or select a saved root configuration row."));
            return;
        }
    }
    startGraphOrDisplayRow(source, profile);
}

void RenderingExperimentRun::startGraphOrDisplayRow(const ViewportRasterSource& source, const QString& profile)
{
    const ExperimentPlannedRow& row = mPlannedRows.at(mRowIndex);
    QString error;
    QSize extent;
    const bool isLoaded = row.Output.IsDisplayFrame == true
                              ? mRaster.Load(mDevice, mSurface, source, mExtent, extent, error)
                              : mGraph.Load(mDevice,
                                            mSurface,
                                            source,
                                            profile,
                                            mExtent,
                                            row.EffectiveSamples,
                                            extent,
                                            error,
                                            mScene.Identity);
    if (isLoaded == false)
    {
        finishRow(QStringLiteral("failed"), error);
        return;
    }
    if (extent != mExtent)
    {
        finishRow(QStringLiteral("failed"),
                  QStringLiteral("The graph produces %1 at the frozen %2 extent. Choose a full-size graph output "
                                 "or author it at scale 1.")
                      .arg(DescribeExtent(extent), DescribeExtent(mExtent)));
        return;
    }
    mActivePrepareMilliseconds = static_cast<float64>(mPrepareTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
    mRenderTimer.restart();
    const renderer::ViewDescription& poseView = mPoseViews.at(row.PoseIndex);
    const bool hasStarted = row.Output.IsDisplayFrame == true ? mRaster.Begin(mScene, poseView, error)
                                                              : mGraph.Begin(mScene, poseView, error, row.Seed);
    if (hasStarted == false)
    {
        finishRow(QStringLiteral("failed"), error);
        return;
    }
    mPhase = row.Output.IsDisplayFrame == true ? Phase::DisplayFrame : Phase::Graph;
}

void RenderingExperimentRun::finishRow(const QString& state, const QString& message)
{
    const ExperimentPlannedRow& row = mPlannedRows.at(mRowIndex);
    const QDir directory(mDirectory);
    RenderGraphCaptureTarget resolvedTarget = row.Output.Target;
    if (mPhase == Phase::DisplayFrame && row.Output.HasSavedTarget == false &&
        mRaster.GetRenderedPackagePath().isEmpty() == false &&
        mRaster.GetRenderedPackagePath() != mViewportSource.PackagePath)
    {
        resolvedTarget = DescribeRuntimeTarget(mRaster.GetRenderedPackagePath(), mViewportSource.OutputTarget);
    }
    const QString stem = MakeRowStem(mRowIndex, row, resolvedTarget);
    const QString imageName = stem + QStringLiteral(".png");
    const float64 renderMilliseconds =
        mPhase == Phase::Reference || mPhase == Phase::Graph || mPhase == Phase::DisplayFrame
            ? static_cast<float64>(mRenderTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND
            : 0;
    const float64 totalMilliseconds = mActivePrepareMilliseconds + renderMilliseconds;

    QJsonObject result{
        {QStringLiteral("rowId"), row.RowId},
        {QStringLiteral("poseIndex"), row.PoseIndex},
        {QStringLiteral("poseName"), row.PoseName},
        {QStringLiteral("outputIndex"), row.OutputIndex},
        {QStringLiteral("repeatIndex"), row.RepeatIndex},
        {QStringLiteral("repeatCount"), static_cast<qint64>(row.RepeatCount)},
        {QStringLiteral("seedPolicy"), GetExperimentSeedPolicyName(row.SeedPolicy)},
        {QStringLiteral("seed"), QString::number(row.Seed)},
        {QStringLiteral("isBaseline"), row.IsBaseline},
        {QStringLiteral("baselineRowId"), row.BaselineRowId},
        {QStringLiteral("label"),
         row.IsReferenceBaseline == true ? QStringLiteral("RT1 reference") : resolvedTarget.GetLabel()},
        {QStringLiteral("state"), state},
        {QStringLiteral("message"), message},
        {QStringLiteral("requestedSamples"), static_cast<qint64>(row.EffectiveSamples)},
        {QStringLiteral("expectedBounces"), static_cast<qint64>(row.Output.ExpectedBounces)},
        {QStringLiteral("actualBounces"), QJsonValue::Null},
        {QStringLiteral("mode"),
         row.IsReferenceBaseline == true
             ? QStringLiteral("rt1_reference")
             : (row.Output.IsDisplayFrame == true ? QStringLiteral("display_frame") : QStringLiteral("accumulation"))},
        {QStringLiteral("timings"),
         QJsonObject{
             {QStringLiteral("prepareMilliseconds"), mActivePrepareMilliseconds},
             {QStringLiteral("renderMilliseconds"), renderMilliseconds},
             {QStringLiteral("totalMilliseconds"), totalMilliseconds},
             {QStringLiteral("estimatedMemoryBytes"), static_cast<qint64>(row.EstimatedStorageBytes)},
         }},
    };

    QImage image;
    QString exportError;
    Array<renderer::ReferencePixel> referencePixels;
    renderer::ReferenceCaptureInfo referenceInfo{};
    QString cookedPackageSha256;

    if (mPhase == Phase::Reference)
    {
        QString copyError;
        if (mReference.GetInfo(referenceInfo) == true && mReference.CopyPixels(referencePixels, copyError) == true &&
            HasReferenceSamples({referencePixels.GetData(), referencePixels.GetSize()}) == true)
        {
            result.insert(QStringLiteral("minimumCommittedInvocations"),
                          static_cast<qint64>(referenceInfo.MinimumSamples));
            result.insert(QStringLiteral("warmupSamples"), 0);
            result.insert(QStringLiteral("rawObservations"),
                          MakeRawObservationsJson(
                              ComputeReferenceRawObservations({referencePixels.GetData(), referencePixels.GetSize()})));
            result.insert(
                QStringLiteral("bindings"),
                QJsonObject{
                    {QStringLiteral("rayTraversal"), DescribeReferenceTraversal(mRecipe.ReferenceSettings.Traversal)},
                    {QStringLiteral("maxDepth"), static_cast<qint64>(mRecipe.ReferenceSettings.MaxDepth)},
                    {QStringLiteral("centerRays"), mRecipe.ReferenceSettings.ShouldCenterRays},
                });
            const QString hdrName = stem + QStringLiteral(".luhdr");
            if (mReference.Save(directory.filePath(hdrName), exportError) == true)
            {
                result.insert(QStringLiteral("capture"), hdrName);
                const QString pngPath = ViewportReferenceCapture::GetDisplayImagePath(directory.filePath(hdrName));
                result.insert(QStringLiteral("image"), QFileInfo(pngPath).fileName());
                image = QImage(pngPath);
            }
        }
        else if (copyError.isEmpty() == false)
        {
            exportError = Move(copyError);
        }
    }
    else if (mPhase == Phase::Graph)
    {
        const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
        const QJsonObject bindings = mGraph.GetActiveBindings();
        cookedPackageSha256 = mGraph.GetPackageIdentityHex();
        if (bindings.isEmpty() == false)
        {
            result.insert(QStringLiteral("bindings"), bindings);
        }
        if (cookedPackageSha256.isEmpty() == false)
        {
            result.insert(QStringLiteral("cookedPackageSha256"), cookedPackageSha256);
        }
        result.insert(QStringLiteral("warmupSamples"), static_cast<qint64>(graph.WarmupSamples));
        result.insert(QStringLiteral("targetInvocations"), static_cast<qint64>(graph.TargetSamples));
        result.insert(QStringLiteral("minimumCommittedInvocations"), static_cast<qint64>(graph.MinimumSamples));
        result.insert(QStringLiteral("submittedInvocations"), static_cast<qint64>(graph.SubmittedSamples));
        result.insert(QStringLiteral("failedPixels"), static_cast<qint64>(graph.FailedPixels));
        result.insert(QStringLiteral("authoredAccumulationLimit"), static_cast<qint64>(graph.AuthoredLimit));
        result.insert(QStringLiteral("outputResource"), static_cast<qint64>(graph.Output));
        result.insert(QStringLiteral("actualSceneRevisionSeed"), QString::number(graph.SceneRevision));
        if (mGraph.GetPixels().IsEmpty() == false)
        {
            result.insert(QStringLiteral("rawObservations"),
                          MakeRawObservationsJson(ComputeGraphRawObservations(mGraph.GetPixels())));
            const QString captureName = stem + QStringLiteral(".lurgcap");
            image = mGraph.MakeDisplayImage();
            if (mGraph.Save(directory.filePath(captureName), exportError) == true)
            {
                result.insert(QStringLiteral("image"), imageName);
                result.insert(QStringLiteral("capture"), captureName);
            }
        }
    }
    else if (mPhase == Phase::DisplayFrame)
    {
        cookedPackageSha256 = ComputeFileSha256Hex(mRaster.GetRenderedPackagePath());
        if (cookedPackageSha256.isEmpty() == false)
        {
            result.insert(QStringLiteral("cookedPackageSha256"), cookedPackageSha256);
        }
        QJsonObject bindings{
            {QStringLiteral("cookedPackageSha256"), cookedPackageSha256},
            {QStringLiteral("rayTraversal"), QStringLiteral("Raster")},
            {QStringLiteral("isCaptureProfile"), false},
        };
        const QJsonObject providers = ReadQueryProviders(mRaster.GetRenderedPackagePath(), cookedPackageSha256);
        if (providers.isEmpty() == false)
        {
            bindings.insert(QStringLiteral("queryProviders"), providers);
        }
        result.insert(QStringLiteral("bindings"), bindings);
        result.insert(QStringLiteral("warmupSamples"), 0);
        if (mRaster.GetImage().isNull() == false)
        {
            image = mRaster.GetImage();
            result.insert(QStringLiteral("renderedFrames"), static_cast<qint64>(mRaster.GetFrameCount()));
            result.insert(QStringLiteral("wasStillAccumulating"), mRaster.WasStillAccumulating());
            if (WritePngAtomically(directory.filePath(imageName), image, exportError) == true)
            {
                result.insert(QStringLiteral("image"), imageName);
            }
        }
    }

    if (exportError.isEmpty() == false)
    {
        result.insert(QStringLiteral("exportError"), exportError);
    }

    // Check cookedPackageSha256 drift for a single-row repeat once the package is known.
    if (mParentManifest.isEmpty() == false && mRepeatedRowId == row.RowId && cookedPackageSha256.isEmpty() == false)
    {
        const QJsonObject currentWithPackage{
            {QStringLiteral("worldPath"), mWorldPath},
            {QStringLiteral("worldFileSha256"), mWorldFileSha256},
            {QStringLiteral("sceneIdentity"), QString::fromLatin1(mScene.Identity.toHex())},
            {QStringLiteral("sceneAssetsIdentity"), QString::fromLatin1(mScene.AssetsIdentity.toHex())},
            {QStringLiteral("graphGeneration"), QString::fromLatin1(mGenerationIdentity.toHex())},
            {QStringLiteral("graphSourceSha256"), mGraphSourceSha256},
            {QStringLiteral("cookedPackageSha256"), cookedPackageSha256},
            {QStringLiteral("bindings"), result.value(QStringLiteral("bindings"))},
            {QStringLiteral("environment"), mEnvironment},
        };
        mInputChanges = CompareExperimentProvenance(mParentManifest, currentWithPackage, mRepeatedRowId);
    }

    // Store frozen baseline for this pose/repeat or compare candidate against its baseline.
    if (row.IsBaseline == true)
    {
        result.insert(QStringLiteral("toleranceVerdict"), QStringLiteral("baseline"));
        result.insert(QStringLiteral("summary"),
                      image.isNull() == true
                          ? QStringLiteral("Baseline (%1) · no image, so candidates for this pose have no metrics.")
                                .arg(row.PoseName)
                          : QStringLiteral("Baseline (%1) · candidates at this pose are measured against this row.")
                                .arg(row.PoseName));
        FrozenBaseline frozen;
        frozen.State = image.isNull() == true ? QStringLiteral("failed") : state;
        frozen.Error =
            state == QStringLiteral("complete") ? QString{} : (message.isEmpty() == false ? message : exportError);
        frozen.Label = result.value(QStringLiteral("label")).toString();
        frozen.Origin = QStringLiteral("current_run");
        frozen.DisplayImage = image;
        frozen.TotalMilliseconds = totalMilliseconds;
        frozen.IsReference = mPhase == Phase::Reference;
        frozen.IsDisplayOnly = mPhase == Phase::DisplayFrame;
        if (mPhase == Phase::Reference && referencePixels.IsEmpty() == false)
        {
            frozen.ReferencePixels = Move(referencePixels);
            frozen.ReferenceInfo = referenceInfo;
        }
        else if (mPhase == Phase::Graph && mGraph.GetPixels().IsEmpty() == false)
        {
            static_cast<void>(frozen.GraphPixels.TryAddRange(mGraph.GetPixels()));
            frozen.GraphTargetSamples = mGraph.GetInfo().TargetSamples;
        }
        if (mBaselinesByRowId.isEmpty() == true && image.isNull() == false)
        {
            mBaselineState = frozen.State;
            mBaselineError = frozen.Error;
            QString ignoredBaselineError;
            static_cast<void>(
                WritePngAtomically(directory.filePath(QStringLiteral("baseline.png")), image, ignoredBaselineError));
        }
        mBaselinesByRowId.insert(row.RowId, Move(frozen));
    }
    else if (mRecipe.BaselineKind == GraphComparisonBaselineKind::None)
    {
        result.insert(QStringLiteral("toleranceVerdict"), QStringLiteral("unmeasured"));
    }
    else if (image.isNull() == false)
    {
        FrozenBaseline displayFileBaseline;
        const FrozenBaseline* baselineOrNull = nullptr;
        if (mRecipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
        {
            displayFileBaseline.State = QStringLiteral("supplied");
            displayFileBaseline.Label = QFileInfo(mRecipe.BaselineDisplayImagePath).fileName();
            displayFileBaseline.Origin = QStringLiteral("display_file");
            displayFileBaseline.DisplayImage = mDisplayBaseline;
            displayFileBaseline.IsDisplayOnly = true;
            baselineOrNull = &displayFileBaseline;
        }
        else
        {
            const QHash<QString, FrozenBaseline>::const_iterator found = mBaselinesByRowId.constFind(row.BaselineRowId);
            if (found != mBaselinesByRowId.constEnd())
            {
                baselineOrNull = &found.value();
            }
        }

        if (baselineOrNull == nullptr)
        {
            result.insert(QStringLiteral("toleranceVerdict"), QStringLiteral("unmeasured"));
            result.insert(QStringLiteral("comparisonError"),
                          QStringLiteral("No baseline artifact is available for %1; compare against a completed "
                                         "baseline row.")
                              .arg(row.PoseName));
        }
        else
        {
            ReferenceComparison comparison;
            QImage difference;
            QString compareError;
            if (compareWithBaseline(row, *baselineOrNull, image, comparison, difference, compareError) == true)
            {
                result.insert(QStringLiteral("metrics"), MakeReferenceComparisonJson(comparison));
                result.insert(QStringLiteral("baselineOrigin"), baselineOrNull->Origin);
                const bool isBaselineIncomplete = baselineOrNull->State != QStringLiteral("complete") &&
                                                  baselineOrNull->State != QStringLiteral("supplied");
                const bool isDiagnostic = isBaselineIncomplete == true || state != QStringLiteral("complete") ||
                                          (row.Output.IsDisplayFrame == true && mRaster.WasStillAccumulating() == true);
                QString verdict;
                QStringList toleranceFailures;
                EvaluateExperimentTolerances(comparison, mRecipe.Tolerances, isDiagnostic, verdict, toleranceFailures);
                result.insert(QStringLiteral("toleranceVerdict"), verdict);
                if (toleranceFailures.isEmpty() == false)
                {
                    result.insert(QStringLiteral("toleranceFailures"), QJsonArray::fromStringList(toleranceFailures));
                }
                // Compare end-to-end time only for equivalent (passing) results.
                if (mRecipe.Metrics.HasTiming == true && verdict == QStringLiteral("pass") &&
                    baselineOrNull->TotalMilliseconds > 0 && totalMilliseconds > 0)
                {
                    result.insert(
                        QStringLiteral("timeComparison"),
                        QJsonObject{
                            {QStringLiteral("baselineTotalMilliseconds"), baselineOrNull->TotalMilliseconds},
                            {QStringLiteral("candidateTotalMilliseconds"), totalMilliseconds},
                            {QStringLiteral("deltaMilliseconds"),
                             totalMilliseconds - baselineOrNull->TotalMilliseconds},
                            {QStringLiteral("speedupRatio"), baselineOrNull->TotalMilliseconds / totalMilliseconds},
                        });
                }
                const QString space = comparison.Space == ReferenceComparisonSpace::Linear
                                          ? QStringLiteral("Scene-linear RGB")
                                          : QStringLiteral("sRGB display");
                const QString policyTag = row.SeedPolicy == ExperimentSeedPolicy::MatchedSamples
                                              ? QStringLiteral("matched seeds")
                                              : QStringLiteral("independent repeat");
                result.insert(QStringLiteral("summary"),
                              QStringLiteral("%1 · %2 · %3 · %4 · RMSE %5 · MAE %6 · max %7 · %8 ms")
                                  .arg(row.PoseName, space, policyTag, verdict.toUpper())
                                  .arg(comparison.RootMeanSquareError)
                                  .arg(comparison.MeanAbsoluteError)
                                  .arg(comparison.MaximumAbsoluteError)
                                  .arg(totalMilliseconds, 0, 'f', 1));
                const QString differenceName = stem + QStringLiteral(".difference.png");
                QString diffError;
                if (WritePngAtomically(directory.filePath(differenceName), difference, diffError) == true)
                {
                    result.insert(QStringLiteral("difference"), differenceName);
                }
                else
                {
                    result.insert(QStringLiteral("differenceError"), diffError);
                }
            }
            else
            {
                result.insert(QStringLiteral("toleranceVerdict"), QStringLiteral("unmeasured"));
                result.insert(QStringLiteral("comparisonError"), compareError);
            }
        }
    }
    else
    {
        result.insert(QStringLiteral("toleranceVerdict"), QStringLiteral("diagnostic"));
    }

    mResults.append(result);
    mReference.Release();
    mGraph.Release();
    mRaster.Release();
    ++mRowIndex;
    mHasRequestedRow = false;
    mPhase = Phase::NextRow;
    writeManifest(QStringLiteral("running"));
}

bool RenderingExperimentRun::compareWithBaseline(const ExperimentPlannedRow& row,
                                                 const FrozenBaseline& baseline,
                                                 const QImage& image,
                                                 ReferenceComparison& outComparison,
                                                 QImage& outDifference,
                                                 QString& outError) const
{
    const bool hasBaselineFailed =
        baseline.State != QStringLiteral("complete") && baseline.State != QStringLiteral("supplied");
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = mGraph.GetPixels();
    if (baseline.IsReference == true && baseline.ReferencePixels.IsEmpty() == false)
    {
        const BorrowedView<const renderer::ReferencePixel> reference{baseline.ReferencePixels.GetData(),
                                                                     baseline.ReferencePixels.GetSize()};
        if (row.Output.IsDisplayFrame == true)
        {
            return CompareRasterWithReference(reference,
                                              baseline.ReferenceInfo,
                                              hasBaselineFailed,
                                              mRaster.GetTexture(),
                                              ViewportDisplayTransform{},
                                              outComparison,
                                              outDifference,
                                              outError);
        }
        const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
        return CompareGraphCaptureWithReference(reference,
                                                baseline.ReferenceInfo,
                                                hasBaselineFailed,
                                                pixels,
                                                graph.Width,
                                                graph.Height,
                                                ViewportDisplayTransform{},
                                                outComparison,
                                                outDifference,
                                                outError);
    }
    if (mRecipe.MeasurementSpace == ExperimentMeasurementSpace::LinearRadiance &&
        baseline.GraphPixels.IsEmpty() == false && pixels.IsEmpty() == false)
    {
        const renderer::RenderGraphCaptureInfo graph = mGraph.GetInfo();
        return CompareGraphCaptures({baseline.GraphPixels.GetData(), baseline.GraphPixels.GetSize()},
                                    baseline.GraphTargetSamples,
                                    hasBaselineFailed,
                                    pixels,
                                    graph.Width,
                                    graph.Height,
                                    ViewportDisplayTransform{},
                                    outComparison,
                                    outDifference,
                                    outError);
    }
    if (baseline.DisplayImage.isNull() == true)
    {
        outError = QStringLiteral("The baseline row has no readable image for comparison.");
        return false;
    }
    return CompareDisplayImages(baseline.DisplayImage, image, pixels, outComparison, outDifference, outError);
}

void RenderingExperimentRun::finishRun(QLatin1StringView state, const QString& message)
{
    mReference.Release();
    mGraph.Release();
    mRaster.Release();
    mBaselinesByRowId.clear();
    mDisplayBaseline = {};
    mPhase = Phase::Idle;
    if (mPreview.isNull() == false)
    {
        mPreview->EndGpuCapture();
        mPreview.clear();
    }
    mStatus = message;
    writeManifest(QString::fromLatin1(state));
    mScene = {};
}

void RenderingExperimentRun::writeManifest(const QString& state)
{
    QJsonArray candidates;
    for (const ExperimentPlannedRow& row : mPlannedRows)
    {
        candidates.append(QJsonObject{
            {QStringLiteral("rowId"), row.RowId},
            {QStringLiteral("poseIndex"), row.PoseIndex},
            {QStringLiteral("poseName"), row.PoseName},
            {QStringLiteral("outputIndex"), row.OutputIndex},
            {QStringLiteral("repeatIndex"), row.RepeatIndex},
            {QStringLiteral("repeatCount"), static_cast<qint64>(row.RepeatCount)},
            {QStringLiteral("seedPolicy"), GetExperimentSeedPolicyName(row.SeedPolicy)},
            {QStringLiteral("seed"), QString::number(row.Seed)},
            {QStringLiteral("isBaseline"), row.IsBaseline},
            {QStringLiteral("baselineRowId"), row.BaselineRowId},
            {QStringLiteral("label"), GetPlannedRowLabel(row)},
            {QStringLiteral("requestedSamples"), static_cast<qint64>(row.EffectiveSamples)},
            {QStringLiteral("expectedBounces"), static_cast<qint64>(row.Output.ExpectedBounces)},
            {QStringLiteral("mode"),
             row.IsReferenceBaseline == true ? QStringLiteral("rt1_reference")
                                             : (row.Output.IsDisplayFrame == true ? QStringLiteral("display_frame")
                                                                                  : QStringLiteral("accumulation"))},
        });
    }

    QJsonArray posesArray;
    for (qsizetype poseIndex = 0; poseIndex < mRecipe.Poses.size() && poseIndex < mPoseViews.size(); ++poseIndex)
    {
        const ExperimentCameraPose& pose = mRecipe.Poses.at(poseIndex);
        const renderer::ViewDescription& view = mPoseViews.at(poseIndex);
        posesArray.append(QJsonObject{
            {QStringLiteral("poseIndex"), static_cast<qint64>(poseIndex)},
            {QStringLiteral("name"), pose.Name},
            {QStringLiteral("camera"), MakeStartViewJson(pose.View)},
            {QStringLiteral("worldToClip"), MakeWorldToClipArray(view)},
            {QStringLiteral("cameraPosition"),
             QJsonArray{static_cast<float64>(view.CameraPosition.X),
                        static_cast<float64>(view.CameraPosition.Y),
                        static_cast<float64>(view.CameraPosition.Z)}},
            {QStringLiteral("orthographic"), view.OrthographicCamera},
        });
    }

    QJsonObject baseline{
        {QStringLiteral("kind"), GetGraphComparisonBaselineName(mRecipe.BaselineKind)},
        {QStringLiteral("source"),
         mRecipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage ? mRecipe.BaselineDisplayImagePath
                                                                           : QString{}},
        {QStringLiteral("state"), mBaselineState},
        {QStringLiteral("error"), mBaselineError},
    };
    if (mRecipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate && mRecipe.Outputs.isEmpty() == false &&
        mRecipe.BaselineOutputIndex >= 0 && mRecipe.BaselineOutputIndex < mRecipe.Outputs.size())
    {
        baseline.insert(QStringLiteral("candidate"), 0);
        baseline.insert(QStringLiteral("label"), mRecipe.Outputs.at(mRecipe.BaselineOutputIndex).Target.GetLabel());
    }
    if (mRecipe.BaselineKind == GraphComparisonBaselineKind::Reference)
    {
        baseline.insert(QStringLiteral("requestedSamples"), static_cast<qint64>(mRecipe.ReferenceSettings.Samples));
        baseline.insert(QStringLiteral("maxDepth"), static_cast<qint64>(mRecipe.ReferenceSettings.MaxDepth));
        baseline.insert(QStringLiteral("traversal"), DescribeReferenceTraversal(mRecipe.ReferenceSettings.Traversal));
        baseline.insert(QStringLiteral("centerRays"), mRecipe.ReferenceSettings.ShouldCenterRays);
    }

    const renderer::ViewDescription firstView =
        mPoseViews.isEmpty() == false ? mPoseViews.front() : renderer::ViewDescription{};
    QJsonObject manifest{
        {QStringLiteral("schemaVersion"), EXPERIMENT_RESULT_SCHEMA_VERSION},
        {QStringLiteral("isExperiment"), true},
        {QStringLiteral("recipeFile"), QStringLiteral("recipe.luexperiment.json")},
        {QStringLiteral("state"), state},
        {QStringLiteral("width"), mExtent.width()},
        {QStringLiteral("height"), mExtent.height()},
        {QStringLiteral("worldPath"), mWorldPath},
        {QStringLiteral("worldFileSha256"), mWorldFileSha256},
        {QStringLiteral("worldRevision"), QString::number(mWorldRevision)},
        {QStringLiteral("sceneIdentity"), QString::fromLatin1(mScene.Identity.toHex())},
        {QStringLiteral("sceneAssetsIdentity"), QString::fromLatin1(mScene.AssetsIdentity.toHex())},
        {QStringLiteral("graphGeneration"), QString::fromLatin1(mGenerationIdentity.toHex())},
        {QStringLiteral("graphSourceSha256"), mGraphSourceSha256},
        {QStringLiteral("environment"), mEnvironment},
        {QStringLiteral("experiment"),
         QJsonObject{
             {QStringLiteral("name"), mRecipe.Name},
             {QStringLiteral("measurementSpace"), GetExperimentMeasurementSpaceName(mRecipe.MeasurementSpace)},
             {QStringLiteral("measurementUnits"), DescribeExperimentMeasurementUnits(mRecipe.MeasurementSpace)},
             {QStringLiteral("seedPolicy"), GetExperimentSeedPolicyName(mRecipe.SeedPolicy)},
             {QStringLiteral("seedPolicyDescription"), DescribeExperimentSeedPolicy(mRecipe.SeedPolicy)},
             {QStringLiteral("baseSeed"), QString::number(mRecipe.BaseSeed)},
             {QStringLiteral("repetitions"), static_cast<qint64>(mRecipe.Repetitions)},
             {QStringLiteral("selectedMetrics"), DescribeExperimentMetrics(mRecipe.Metrics)},
             {QStringLiteral("tolerances"),
              SerializeExperimentRecipe(mRecipe).value(QStringLiteral("tolerances")).toObject()},
             {QStringLiteral("budgets"),
              SerializeExperimentRecipe(mRecipe).value(QStringLiteral("budgets")).toObject()},
         }},
        {QStringLiteral("baseline"), baseline},
        {QStringLiteral("poses"), posesArray},
        {QStringLiteral("worldToClip"), MakeWorldToClipArray(firstView)},
        {QStringLiteral("cameraPosition"),
         QJsonArray{static_cast<float64>(firstView.CameraPosition.X),
                    static_cast<float64>(firstView.CameraPosition.Y),
                    static_cast<float64>(firstView.CameraPosition.Z)}},
        {QStringLiteral("orthographic"), firstView.OrthographicCamera},
        {QStringLiteral("captureDisplayTransform"), QStringLiteral("Exposure one, Khronos PBR Neutral, sRGB")},
        {QStringLiteral("candidates"), candidates},
        {QStringLiteral("results"), mResults},
        {QStringLiteral("repeatSummary"), ComputeExperimentRepeatSummary(mResults, mRecipe.SeedPolicy)},
    };
    if (mParentManifestPath.isEmpty() == false)
    {
        manifest.insert(QStringLiteral("parentManifest"), mParentManifestPath);
        manifest.insert(QStringLiteral("repeatedRowId"), mRepeatedRowId);
        manifest.insert(QStringLiteral("inputChanges"), mInputChanges);
    }

    QSaveFile file(QDir(mDirectory).filePath(QStringLiteral("comparison.json")));
    const QByteArray bytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
    mHasWrittenManifest =
        file.open(QIODevice::WriteOnly) == true && file.write(bytes) == bytes.size() && file.commit() == true;
    if (mHasWrittenManifest == false)
    {
        mStatus += QStringLiteral(" Could not write %1: %2. Choose a writable results folder.")
                       .arg(file.fileName(), file.errorString());
    }
}

void RenderingExperimentRun::Stop()
{
    if (IsRunning() == false)
    {
        return;
    }
    // Preserve the active row as cancelled (with any partial readback) before marking remaining rows skipped.
    if (mRowIndex < mPlannedRows.size() && (mPhase == Phase::Reference || mPhase == Phase::Graph ||
                                            mPhase == Phase::DisplayFrame || mPhase == Phase::PreparingRow))
    {
        finishRow(QStringLiteral("cancelled"),
                  QStringLiteral("Cancelled before completion; partial observations preserved."));
    }
    // Record every remaining unstarted row explicitly as skipped.
    while (mRowIndex < mPlannedRows.size())
    {
        const ExperimentPlannedRow& skipped = mPlannedRows.at(mRowIndex);
        mResults.append(QJsonObject{
            {QStringLiteral("rowId"), skipped.RowId},
            {QStringLiteral("poseIndex"), skipped.PoseIndex},
            {QStringLiteral("poseName"), skipped.PoseName},
            {QStringLiteral("outputIndex"), skipped.OutputIndex},
            {QStringLiteral("repeatIndex"), skipped.RepeatIndex},
            {QStringLiteral("repeatCount"), static_cast<qint64>(skipped.RepeatCount)},
            {QStringLiteral("seedPolicy"), GetExperimentSeedPolicyName(skipped.SeedPolicy)},
            {QStringLiteral("seed"), QString::number(skipped.Seed)},
            {QStringLiteral("isBaseline"), skipped.IsBaseline},
            {QStringLiteral("baselineRowId"), skipped.BaselineRowId},
            {QStringLiteral("label"), GetPlannedRowLabel(skipped)},
            {QStringLiteral("state"), QStringLiteral("skipped")},
            {QStringLiteral("message"), QStringLiteral("Skipped after the experiment was cancelled.")},
            {QStringLiteral("requestedSamples"), static_cast<qint64>(skipped.EffectiveSamples)},
            {QStringLiteral("expectedBounces"), static_cast<qint64>(skipped.Output.ExpectedBounces)},
            {QStringLiteral("mode"),
             skipped.IsReferenceBaseline == true
                 ? QStringLiteral("rt1_reference")
                 : (skipped.Output.IsDisplayFrame == true ? QStringLiteral("display_frame")
                                                          : QStringLiteral("accumulation"))},
            {QStringLiteral("toleranceVerdict"), QStringLiteral("unmeasured")},
        });
        ++mRowIndex;
    }
    finishRun(QLatin1StringView("cancelled"),
              QStringLiteral("Experiment cancelled. Completed, cancelled and skipped rows were preserved."));
}

bool RenderingExperimentRun::IsRunning() const noexcept
{
    return mPhase != Phase::Idle;
}

const QString& RenderingExperimentRun::GetStatus() const noexcept
{
    return mStatus;
}

const QString& RenderingExperimentRun::GetDirectory() const noexcept
{
    return mDirectory;
}

const QJsonArray& RenderingExperimentRun::GetResults() const noexcept
{
    return mResults;
}

const QVector<ExperimentPlannedRow>& RenderingExperimentRun::GetPlannedRows() const noexcept
{
    return mPlannedRows;
}

const ExperimentRecipe& RenderingExperimentRun::GetRecipe() const noexcept
{
    return mRecipe;
}

GraphComparisonBaselineKind RenderingExperimentRun::GetBaselineKind() const noexcept
{
    return mRecipe.BaselineKind;
}

bool RenderingExperimentRun::HasWrittenManifest() const noexcept
{
    return mHasWrittenManifest;
}

const QJsonArray& RenderingExperimentRun::GetInputChanges() const noexcept
{
    return mInputChanges;
}
} // namespace ludus::editor
