#include "internal/cpu_graph_session.h"

#include <QJsonDocument>

#include <ludus/content/render_graph_format/cpu_artifact.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/render_graph_cpu/kernel.hpp>
#include <ludus/graphics/render_graph_cpu/status.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLibrary>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
using namespace graphics::render_graph_cpu;
using namespace graphics::renderer;
using content::render_graph_format::CpuTextureFormat;
namespace
{
const QString REBUILD = QStringLiteral("CPU graph package is incomplete. Rebuild with matching Editor and SDK tools.");

template <typename T>
BorrowedView<const T> Borrow(const QVector<T>& values) noexcept
{
    return {values.constData(), static_cast<usize>(values.size())};
}

uint32 ReadIndex(const QJsonValue& value) noexcept
{
    return static_cast<uint32>(value.toInt(-1));
}

QString DescribeFailure(CpuGraphStatus status)
{
    switch (status)
    {
        case CpuGraphStatus::Cancelled:
            return QStringLiteral("CPU render cancelled.");
        case CpuGraphStatus::UnsupportedOperation:
            return QStringLiteral("CPU needs opaque static draws and supported shader operations. Remove foliage, "
                                  "custom draw uniforms or unsupported sampling, or choose a capable GPU.");
        case CpuGraphStatus::OutOfMemory:
        case CpuGraphStatus::BudgetExceeded:
            return QStringLiteral("CPU graph exceeds storage limits. Reduce the view size or graph Buffer capacity.");
        default:
            return QStringLiteral("CPU graph rejected the World or graph bindings (status %1). Check the camera's "
                                  "finite clipping planes, materials and shader bindings, then rebuild.")
                .arg(static_cast<uint32>(status));
    }
}
} // namespace

QString CpuGraphImage::DescribePixel(QPointF position) const
{
    if ((position.x() >= 0 && position.x() < 1 && position.y() >= 0 && position.y() < 1) == false)
    {
        return QStringLiteral("Click inside the rendered image, away from the letterbox.");
    }
    QStringList rows;
    for (const CpuGraphTexture& target : Targets)
    {
        const InspectedTexture& texture = target.Texture;
        const uint32 x = static_cast<uint32>(position.x() * texture.Width);
        const uint32 y = static_cast<uint32>(position.y() * texture.Height);
        rows.append(QStringLiteral("%1 · %2 · %3")
                        .arg(target.Name, GetEncodingName(texture.Encoding), DescribeTexel(texture, x, y)));
    }
    return rows.join(QLatin1Char('\n'));
}

CpuGraphSession::CpuGraphSession(const QSharedPointer<QTemporaryDir>& directory) : mDirectory(directory) {}
CpuGraphSession::~CpuGraphSession() = default;

QString CpuGraphSession::loadStages(const QJsonArray& stages)
{
    if (stages.isEmpty() == true || mKernels.TryResize(static_cast<usize>(stages.size())) == false)
    {
        return REBUILD;
    }
    // Only the fixed filenames copied by prepare-cpu-frame into this invocation's private tree are executable.
    const QDir directory(mDirectory->filePath(QStringLiteral("host")));
    for (qsizetype index = 0; index < stages.size(); ++index)
    {
        const QJsonObject stage = stages.at(index).toObject();
        const QString library = stage.value(QStringLiteral("library")).toString();
        const QByteArray entry = stage.value(QStringLiteral("entry")).toString().toLatin1();
        const QFileInfo file(directory, library);
        QFile layout(file.absoluteFilePath() + QStringLiteral(".layout"));
        if (file.completeBaseName() != QStringLiteral("stage%1").arg(index) ||
            file.canonicalPath() != directory.canonicalPath() || file.isSymLink() == true ||
            (entry != "rgEntry" && entry != "EvaluateStage") || layout.open(QIODevice::ReadOnly) == false)
        {
            return REBUILD;
        }
        const QByteArray bytes = layout.readAll();
        QSharedPointer<QLibrary> module = QSharedPointer<QLibrary>::create(file.absoluteFilePath());
        CpuKernelEntryPoints entries;
        entries.MainOrNull = reinterpret_cast<CpuKernelFunction>(module->resolve(entry.constData()));
        entries.TakeAccessFailuresOrNull = reinterpret_cast<CpuKernelFailureFunction>(
            module->resolve(content::render_graph_format::CPU_KERNEL_FAILURE_SYMBOL));
        if (mKernels[static_cast<usize>(index)].Prepare(
                {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
                entries) != CpuGraphStatus::Success)
        {
            return REBUILD + QLatin1Char(' ') + module->errorString();
        }
        mLibraries.append(module);
    }
    return {};
}

QString CpuGraphSession::bindResources(const QJsonObject& frame, const QString& output)
{
    const QJsonArray resources = frame.value(QStringLiteral("resources")).toArray();
    for (const QJsonValue& value : resources)
    {
        const QJsonObject resource = value.toObject();
        CpuGraphResource description;
        description.BufferBytes = static_cast<usize>(resource.value(QStringLiteral("buffer_bytes")).toInteger());
        CpuGraphTexture target;
        target.Name = resource.value(QStringLiteral("name")).toString();
        if (description.BufferBytes == 0)
        {
            const QString format = resource.value(QStringLiteral("format")).toString();
            if (format == QStringLiteral("RGBA16Float"))
            {
                target.Texture.Encoding = TexelEncoding::Rgba16Float;
                description.Texture.Format = CpuTextureFormat::Rgba16Float;
            }
            else if (format == QStringLiteral("RGBA32Float"))
            {
                target.Texture.Encoding = TexelEncoding::Rgba32Float;
                description.Texture.Format = CpuTextureFormat::Rgba32Float;
            }
            else if (format == QStringLiteral("Depth32Float"))
            {
                target.Texture.Encoding = TexelEncoding::Depth32Float;
                description.Texture.Format = CpuTextureFormat::Depth32Float;
            }
            else if (format != QStringLiteral("RGBA8Unorm"))
            {
                return REBUILD;
            }
            description.Texture.Width = ReadIndex(resource.value(QStringLiteral("width")));
            description.Texture.Height = ReadIndex(resource.value(QStringLiteral("height")));
            description.IsExported = true;
            target.Texture.Width = description.Texture.Width;
            target.Texture.Height = description.Texture.Height;
            if (output == target.Name)
            {
                mSelected = static_cast<int32>(mTargets.size());
            }
        }
        mTargets.append(target);
        mResources.append(description);
    }
    const QJsonArray outputs = frame.value(QStringLiteral("outputs")).toArray();
    for (const QJsonValue& value : outputs)
    {
        const QJsonObject root = value.toObject();
        const int32 index = root.value(QStringLiteral("index")).toInt(-1);
        if (index < 0 || index >= mTargets.size() || mResources.at(index).BufferBytes != 0)
        {
            return REBUILD;
        }
        if (output == root.value(QStringLiteral("id")).toString() ||
            (output.isEmpty() == true && mTargets.at(index).Texture.Encoding != TexelEncoding::Depth32Float))
        {
            mSelected = index;
            break;
        }
    }
    return mSelected >= 0 ? QString{}
                          : QStringLiteral("CPU cannot find output '%1'. Select Final output or export "
                                           "a color texture and retry.")
                                .arg(output);
}

QString CpuGraphSession::bindOperations(const QJsonArray& operations)
{
    mBindings.resize(operations.size());
    for (const QJsonValue& value : operations)
    {
        const QJsonObject item = value.toObject();
        CpuGraphOperation operation;
        operation.Color = ReadIndex(item.value(QStringLiteral("color")));
        operation.Depth = ReadIndex(item.value(QStringLiteral("depth")));
        operation.ShouldLoadColor = item.value(QStringLiteral("color_load")).toBool();
        operation.ShouldLoadDepth = item.value(QStringLiteral("depth_load")).toBool();
        if (item.contains(QStringLiteral("raster")) == true)
        {
            const QJsonArray stages = item.value(QStringLiteral("stages")).toArray();
            const uint32 vertex = ReadIndex(stages.at(0));
            const uint32 fragment = ReadIndex(stages.at(1));
            if (vertex >= mKernels.GetSize() || fragment >= mKernels.GetSize())
            {
                return REBUILD;
            }
            operation.VertexOrNull = &mKernels[vertex];
            operation.FragmentOrNull = &mKernels[fragment];
            const QJsonObject raster = item.value(QStringLiteral("raster")).toObject();
            operation.Raster.Cull = static_cast<CpuCullMode>(raster.value(QStringLiteral("cull")).toInt());
            operation.Raster.Front = static_cast<CpuFrontFace>(raster.value(QStringLiteral("front")).toInt());
            operation.Raster.DepthCompare =
                static_cast<CpuDepthCompare>(raster.value(QStringLiteral("depth_compare")).toInt());
            operation.Raster.Blend = static_cast<CpuBlendMode>(raster.value(QStringLiteral("blend")).toInt());
            operation.Raster.ShouldWriteDepth = raster.value(QStringLiteral("depth_write")).toBool();
        }
        else
        {
            const uint32 kernel = ReadIndex(item.value(QStringLiteral("kernel")));
            if (kernel >= mKernels.GetSize())
            {
                return REBUILD;
            }
            operation.ComputeOrNull = &mKernels[kernel];
            const QJsonObject ray = item.value(QStringLiteral("ray")).toObject();
            operation.SceneData = ReadIndex(ray.value(QStringLiteral("scene_data")));
            operation.Launch.Program = ReadIndex(ray.value(QStringLiteral("program")));
            operation.Launch.WorkItemCount = static_cast<uint32>(
                ray.value(QStringLiteral("launch")).toObject().value(QStringLiteral("work_items")).toInteger());
            operation.Launch.AccumulationSamples = ReadIndex(ray.value(QStringLiteral("accumulation_samples")));
            operation.Launch.ToneMappingExposure =
                static_cast<float32>(ray.value(QStringLiteral("tone_mapping_exposure")).toDouble());
            operation.Launch.ShouldUsePbrNeutral = item.value(QStringLiteral("neutral")).toBool();
            if (operation.Color == static_cast<uint32>(mSelected))
            {
                mSamples = operation.Launch.AccumulationSamples;
            }
            QVector<CpuGraphBinding>& bindings = mBindings[mOperations.size()];
            const QJsonArray uses = item.value(QStringLiteral("bindings")).toArray();
            for (const QJsonValue& use : uses)
            {
                const QJsonArray fields = use.toArray();
                mNames.append(fields.at(0).toString().toLatin1());
                bindings.append(
                    CpuGraphBinding{mNames.constLast().constData(), ReadIndex(fields.at(1)), fields.at(2).toBool()});
            }
            operation.Bindings = Borrow(bindings);
        }
        mOperations.append(operation);
    }
    return {};
}

QString
CpuGraphSession::Prepare(const QJsonObject& frame, const RenderGraphExtraction& extraction, const QString& output)
{
    QString error = bindResources(frame, output);
    if (error.isEmpty() == true)
    {
        error = loadStages(frame.value(QStringLiteral("stages")).toArray());
    }
    if (error.isEmpty() == true)
    {
        error = bindOperations(frame.value(QStringLiteral("operations")).toArray());
    }
    if (error.isEmpty() == false)
    {
        return error;
    }
    RenderGraphSceneDescription scene;
    scene.Meshes = Borrow(extraction.Meshes);
    scene.Items = Borrow(extraction.Items);
    scene.Inputs = extraction.ShaderInputs;
    scene.Inputs.Lights = Borrow(extraction.Lights);
    scene.Inputs.Luminaires = Borrow(extraction.Luminaires);
    scene.HasMaterialInterface = true;
    scene.SourceGeneration = extraction.Revision;
    const CpuGraphStatus status = mGraph.Prepare(scene, extraction.View, Borrow(mResources), Borrow(mOperations));
    return status == CpuGraphStatus::Success ? QString{} : DescribeFailure(status);
}

QString CpuGraphSession::Plan(const QJsonObject& request, QJsonObject& outReport)
{
    const QByteArray bytes = QJsonDocument(request).toJson(QJsonDocument::Compact);
    const char* repairOrNull =
        mPlacement.Prepare({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())});
    if (repairOrNull != nullptr)
    {
        const BorrowedView<const char> subject = mPlacement.GetSubject();
        const QString prefix =
            subject.IsEmpty() == true
                ? QString{}
                : QString::fromUtf8(subject.GetDataOrNull(), static_cast<qsizetype>(subject.GetSize())) +
                      QStringLiteral(" · ");
        return prefix + QString::fromUtf8(repairOrNull);
    }
    const BorrowedView<const uint8> report = mPlacement.GetReport();
    outReport = QJsonDocument::fromJson(QByteArray::fromRawData(reinterpret_cast<const char*>(report.GetDataOrNull()),
                                                                static_cast<qsizetype>(report.GetSize())))
                    .object();
    if (outReport.isEmpty() == true)
    {
        return QStringLiteral("Cannot inspect the assignment. Check the execution tools.");
    }
    outReport.insert(QStringLiteral("allowed"), request.value(QStringLiteral("allowed")));
    return {};
}

QString CpuGraphSession::Execute(const CpuGraphFrame& frame,
                                 const TextureConversionCancellation& cancellation,
                                 CpuGraphImage& outImage)
{
    CpuExecutionReport report;
    const CpuGraphStatus status = mGraph.Execute(frame, report);
    if (status != CpuGraphStatus::Success)
    {
        return DescribeFailure(status);
    }
    for (qsizetype index = 0; index < mOperations.size(); ++index)
    {
        RenderGraphRayFailures failures;
        if (mOperations.at(index).ComputeOrNull != nullptr &&
            (mGraph.ReadFailures(static_cast<uint32>(index), failures) != CpuGraphStatus::Success ||
             failures.TotalPixels != 0))
        {
            return QStringLiteral("CPU shader failed on %1 pixels. Inspect the ray budgets and scene inputs.")
                .arg(failures.TotalPixels);
        }
    }
    if (mPlacement.FinishExports(mGraph, frame.Cancellation) == false)
    {
        return QStringLiteral("Export failed. Check the selected device or move the export to cpu.");
    }
    CpuGraphImage image;
    image.Frame = mGraph.GetFrameCount();
    image.Samples = image.Frame < mSamples ? static_cast<uint32>(image.Frame) : mSamples;
    for (qsizetype index = 0; index < mTargets.size(); ++index)
    {
        if (mResources.at(index).BufferBytes != 0)
        {
            continue;
        }
        CpuGraphTexture target = mTargets.at(index);
        InspectedTexture& texture = target.Texture;
        texture.Bytes.resize(static_cast<qsizetype>(texture.Width) * texture.Height * GetTexelBytes(texture.Encoding));
        const CpuGraphStatus copied = mPlacement.ReadOutput(
            mGraph,
            static_cast<uint32>(index),
            {reinterpret_cast<uint8*>(texture.Bytes.data()), static_cast<usize>(texture.Bytes.size())});
        if (copied != CpuGraphStatus::Success)
        {
            return DescribeFailure(copied);
        }
        if (index == mSelected)
        {
            TextureValueRange range;
            image.Image = MakeDisplayImage(texture, {}, range, &cancellation);
            image.Output = target.Name;
        }
        image.Targets.append(target);
    }
    if (image.Image.isNull() == true)
    {
        return QStringLiteral("CPU image conversion stopped. Retry at a smaller view size.");
    }
    outImage = Move(image);
    return {};
}
} // namespace ludus::editor
