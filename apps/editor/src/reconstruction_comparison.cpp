#include "internal/reconstruction_comparison.h"

#include "internal/captured_image_view.h"

#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <bit>
#include <cmath>
#include <cstring>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;

constexpr char REFERENCE_MAGIC[] = "LUHDR01";
constexpr usize REFERENCE_MAGIC_BYTES = sizeof(REFERENCE_MAGIC);
constexpr usize REFERENCE_HEADER_SIZE_OFFSET = 20;

constexpr char LINEAR_BUFFER_MAGIC[] = "LURECON";
constexpr usize LINEAR_BUFFER_MAGIC_BYTES = sizeof(LINEAR_BUFFER_MAGIC);
constexpr uint32 LINEAR_BUFFER_VERSION = 1;
constexpr usize LINEAR_BUFFER_HEADER_BYTES = 24;
constexpr usize LINEAR_BUFFER_PIXEL_BYTES = 16;

constexpr float32 LUMINANCE_RED = 0.2126F;
constexpr float32 LUMINANCE_GREEN = 0.7152F;
constexpr float32 LUMINANCE_BLUE = 0.0722F;
constexpr float32 DISPLAY_CHANNEL_MAXIMUM = 255.0F;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
constexpr int32 METRIC_DECIMALS = 5;
constexpr int32 EXPOSURE_DECIMALS = 3;
constexpr usize RED_BYTE_OFFSET = 0;
constexpr usize GREEN_BYTE_OFFSET = 4;
constexpr usize BLUE_BYTE_OFFSET = 8;
constexpr usize SAMPLES_BYTE_OFFSET = 12;
constexpr qsizetype RGBA8_BYTES_PER_PIXEL = 4;

constexpr char EVIDENCE_ROLE_RAW[] = "raw_accumulation_unfiltered";
constexpr char EVIDENCE_ROLE_FILTERED[] = "reconstruction_filtered_not_reference_transport";
constexpr char SCRATCH_ACCOUNTING_NONE[] = "none";

[[nodiscard]] float32 ComputeLuminance(math::Vector3 color) noexcept
{
    return color.X * LUMINANCE_RED + color.Y * LUMINANCE_GREEN + color.Z * LUMINANCE_BLUE;
}

[[nodiscard]] int32 QuantizeDisplayChannel(float32 value) noexcept
{
    const float32 clamped = math::Clamp(value, 0.0F, 1.0F);
    return static_cast<int32>(std::lround(clamped * DISPLAY_CHANNEL_MAXIMUM));
}

[[nodiscard]] QString DescribeToneCurve(renderer::ToneCurve curve)
{
    return curve == renderer::ToneCurve::PbrNeutral ? QStringLiteral("PbrNeutral") : QStringLiteral("Reinhard");
}

[[nodiscard]] bool TryParseToneCurve(const QString& text, renderer::ToneCurve& outCurve)
{
    if (text == QStringLiteral("PbrNeutral"))
    {
        outCurve = renderer::ToneCurve::PbrNeutral;
        return true;
    }
    if (text == QStringLiteral("Reinhard"))
    {
        outCurve = renderer::ToneCurve::Reinhard;
        return true;
    }
    return false;
}

void AppendLittleEndianUint32(QByteArray& inoutBytes, uint32 value)
{
    uint8 encoded[sizeof(uint32)]{};
    static_cast<void>(TryWriteLittleEndian(value, {encoded, sizeof(encoded)}));
    inoutBytes.append(reinterpret_cast<const char*>(encoded), static_cast<qsizetype>(sizeof(encoded)));
}

void AppendLittleEndianFloat32(QByteArray& inoutBytes, float32 value)
{
    AppendLittleEndianUint32(inoutBytes, std::bit_cast<uint32>(value));
}

[[nodiscard]] bool ReadLittleEndianUint32(const uint8* data, usize totalBytes, usize offset, uint32& outValue) noexcept
{
    if (offset > totalBytes || totalBytes - offset < sizeof(uint32))
    {
        return false;
    }
    return TryReadLittleEndian({data + offset, sizeof(uint32)}, outValue);
}

[[nodiscard]] bool
ReadLittleEndianFloat32(const uint8* data, usize totalBytes, usize offset, float32& outValue) noexcept
{
    uint32 bits = 0;
    if (ReadLittleEndianUint32(data, totalBytes, offset, bits) == false)
    {
        return false;
    }
    outValue = std::bit_cast<float32>(bits);
    return true;
}

[[nodiscard]] QString FormatIdentityHex(const uint8* data, usize totalBytes, usize offset, usize length)
{
    if (offset > totalBytes || totalBytes - offset < length)
    {
        return {};
    }
    bool isAllZero = true;
    for (usize index = 0; index < length; ++index)
    {
        if (data[offset + index] != 0)
        {
            isAllZero = false;
            break;
        }
    }
    if (isAllZero == true)
    {
        return {};
    }
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(data + offset), static_cast<qsizetype>(length)).toHex());
}

[[nodiscard]] bool PopulateLinearFrozenBuffer(BorrowedView<const renderer::RenderGraphCapturePixel> pixels,
                                              const QSize& extent,
                                              uint32 targetSamples,
                                              ReconstructionSourceKind sourceKind,
                                              const QString& sourceLabel,
                                              const QString& sourcePath,
                                              const QString& packageIdentityHex,
                                              const QString& sceneIdentityHex,
                                              const ViewportDisplayTransform& display,
                                              uint64 freezeStartTicks,
                                              FrozenRawBuffer& outBuffer,
                                              QString& outError)
{
    if (extent.width() <= 0 || extent.height() <= 0)
    {
        outError = QStringLiteral("Frozen raw input has an invalid extent (%1 × %2).")
                       .arg(extent.width())
                       .arg(extent.height());
        return false;
    }
    const uint32 width = static_cast<uint32>(extent.width());
    const uint32 height = static_cast<uint32>(extent.height());
    usize pixelCount = 0;
    if (width == 0 || height == 0 || width > MAXIMUM_REFERENCE_LONG_SIDE || height > MAXIMUM_REFERENCE_LONG_SIDE ||
        TryMultiply(usize{width}, usize{height}, pixelCount) == false || pixels.GetSize() != pixelCount)
    {
        outError = QStringLiteral("Frozen raw input has an invalid extent (%1 × %2) or mismatched pixel count.")
                       .arg(width)
                       .arg(height);
        return false;
    }

    FrozenRawBuffer frozen;
    frozen.SourceKind = sourceKind;
    frozen.SourceLabel = sourceLabel;
    frozen.SourcePath = sourcePath;
    frozen.PackageIdentityHex = packageIdentityHex;
    frozen.SceneIdentityHex = sceneIdentityHex;
    frozen.Width = width;
    frozen.Height = height;
    frozen.TargetSamples = targetSamples;
    frozen.Space = ReconstructionColorSpace::LinearRadiance;
    frozen.DisplayTransform = display;
    frozen.ConversionOrder = DescribeInputConversionOrder(frozen.Space, frozen.DisplayTransform);

    if (frozen.LinearPixels.TryResize(pixelCount) == false)
    {
        outError = QStringLiteral("Could not allocate %1 pixels for the frozen raw buffer.").arg(pixelCount);
        return false;
    }

    Array<math::Vector3> linearRgb;
    if (linearRgb.TryResize(pixelCount) == false)
    {
        outError = QStringLiteral("Could not allocate display preview pixels for the frozen raw buffer.");
        return false;
    }

    uint32 minimumSamples = ~uint32{0};
    uint32 maximumSamples = 0;
    uint64 sampledPixels = 0;
    uint64 nonFinitePixels = 0;
    for (usize index = 0; index < pixelCount; ++index)
    {
        const renderer::RenderGraphCapturePixel& pixel = pixels[index];
        frozen.LinearPixels[index] = pixel;
        linearRgb[index] = pixel.Mean;
        if (pixel.Samples > 0)
        {
            ++sampledPixels;
            minimumSamples = math::Min(minimumSamples, pixel.Samples);
            maximumSamples = math::Max(maximumSamples, pixel.Samples);
        }
        if (math::IsFinite(pixel.Mean.X) == false || math::IsFinite(pixel.Mean.Y) == false ||
            math::IsFinite(pixel.Mean.Z) == false)
        {
            ++nonFinitePixels;
        }
    }
    if (sampledPixels == 0)
    {
        outError = QStringLiteral("The raw input has no committed samples yet; finish or advance capture first.");
        return false;
    }
    frozen.MinimumSamples = sampledPixels == pixelCount ? minimumSamples : 0;
    frozen.MaximumSamples = maximumSamples;
    frozen.SampledPixels = sampledPixels;
    frozen.NonFinitePixels = nonFinitePixels;
    frozen.DisplayImage =
        RenderLinearRgbToDisplayImage({linearRgb.GetData(), linearRgb.GetSize()}, width, height, display);
    if (frozen.DisplayImage.isNull() == true)
    {
        outError = QStringLiteral("Could not create the frozen display preview image.");
        return false;
    }
    frozen.SourceRawBytes = static_cast<uint64>(pixelCount) * static_cast<uint64>(LINEAR_BUFFER_PIXEL_BYTES);
    frozen.InputSha256 = ComputeFrozenRawBufferSha256(frozen);
    const uint64 nowTicks = time::NowTicks();
    frozen.FreezeMilliseconds = nowTicks >= freezeStartTicks
                                    ? static_cast<float64>(nowTicks - freezeStartTicks) / NANOSECONDS_PER_MILLISECOND
                                    : 0.0;

    outBuffer = Move(frozen);
    return true;
}

[[nodiscard]] bool WriteLinearBufferFile(const QString& path,
                                         uint32 width,
                                         uint32 height,
                                         BorrowedView<const renderer::RenderGraphCapturePixel> pixels,
                                         QString& outError)
{
    usize pixelCount = 0;
    if (TryMultiply(usize{width}, usize{height}, pixelCount) == false || pixels.GetSize() != pixelCount)
    {
        outError = QStringLiteral("Linear buffer dimensions do not match pixel count for %1.").arg(path);
        return false;
    }
    QByteArray payload;
    const qsizetype reserveBytes =
        static_cast<qsizetype>(LINEAR_BUFFER_HEADER_BYTES) +
        static_cast<qsizetype>(pixelCount) * static_cast<qsizetype>(LINEAR_BUFFER_PIXEL_BYTES);
    payload.reserve(reserveBytes);
    payload.append(LINEAR_BUFFER_MAGIC, static_cast<qsizetype>(LINEAR_BUFFER_MAGIC_BYTES));
    AppendLittleEndianUint32(payload, LINEAR_BUFFER_VERSION);
    AppendLittleEndianUint32(payload, static_cast<uint32>(LINEAR_BUFFER_HEADER_BYTES));
    AppendLittleEndianUint32(payload, width);
    AppendLittleEndianUint32(payload, height);
    for (usize index = 0; index < pixelCount; ++index)
    {
        const renderer::RenderGraphCapturePixel& pixel = pixels[index];
        AppendLittleEndianFloat32(payload, pixel.Mean.X);
        AppendLittleEndianFloat32(payload, pixel.Mean.Y);
        AppendLittleEndianFloat32(payload, pixel.Mean.Z);
        AppendLittleEndianUint32(payload, pixel.Samples);
    }
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) == false || file.write(payload) != payload.size() || file.commit() == false)
    {
        outError = QStringLiteral("Could not write linear buffer %1: %2.").arg(path, file.errorString());
        return false;
    }
    return true;
}

[[nodiscard]] bool ReadLinearBufferFile(const QString& path,
                                        QSize& outExtent,
                                        Array<renderer::RenderGraphCapturePixel>& outPixels,
                                        QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open linear buffer %1: %2.").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(MAXIMUM_RECONSTRUCTION_BUFFER_BYTES + 1);
    if (bytes.size() > MAXIMUM_RECONSTRUCTION_BUFFER_BYTES ||
        static_cast<usize>(bytes.size()) < LINEAR_BUFFER_HEADER_BYTES)
    {
        outError = QStringLiteral("Linear buffer %1 is truncated or exceeds the size limit.").arg(path);
        return false;
    }
    if (std::memcmp(bytes.constData(), LINEAR_BUFFER_MAGIC, LINEAR_BUFFER_MAGIC_BYTES) != 0)
    {
        outError = QStringLiteral("Linear buffer %1 does not have a valid LURECON header.").arg(path);
        return false;
    }
    const uint8* data = reinterpret_cast<const uint8*>(bytes.constData());
    const usize totalBytes = static_cast<usize>(bytes.size());
    uint32 version = 0;
    uint32 headerBytes = 0;
    uint32 width = 0;
    uint32 height = 0;
    constexpr usize VERSION_OFFSET = 8;
    constexpr usize HEADER_OFFSET = 12;
    constexpr usize WIDTH_OFFSET = 16;
    constexpr usize HEIGHT_OFFSET = 20;
    if (ReadLittleEndianUint32(data, totalBytes, VERSION_OFFSET, version) == false ||
        ReadLittleEndianUint32(data, totalBytes, HEADER_OFFSET, headerBytes) == false ||
        ReadLittleEndianUint32(data, totalBytes, WIDTH_OFFSET, width) == false ||
        ReadLittleEndianUint32(data, totalBytes, HEIGHT_OFFSET, height) == false || version != LINEAR_BUFFER_VERSION ||
        headerBytes != LINEAR_BUFFER_HEADER_BYTES || width == 0 || height == 0 || width > MAXIMUM_REFERENCE_LONG_SIDE ||
        height > MAXIMUM_REFERENCE_LONG_SIDE)
    {
        outError = QStringLiteral("Linear buffer %1 has an unsupported header.").arg(path);
        return false;
    }
    usize pixelCount = 0;
    usize payloadBytes = 0;
    if (TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
        TryMultiply(pixelCount, LINEAR_BUFFER_PIXEL_BYTES, payloadBytes) == false ||
        totalBytes != LINEAR_BUFFER_HEADER_BYTES + payloadBytes)
    {
        outError =
            QStringLiteral("Linear buffer %1 payload size does not match %2 × %3.").arg(path).arg(width).arg(height);
        return false;
    }
    Array<renderer::RenderGraphCapturePixel> pixels;
    if (pixels.TryResize(pixelCount) == false)
    {
        outError = QStringLiteral("Could not allocate pixels while loading %1.").arg(path);
        return false;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        const usize base = LINEAR_BUFFER_HEADER_BYTES + index * LINEAR_BUFFER_PIXEL_BYTES;
        renderer::RenderGraphCapturePixel& pixel = pixels[index];
        if (ReadLittleEndianFloat32(data, totalBytes, base + RED_BYTE_OFFSET, pixel.Mean.X) == false ||
            ReadLittleEndianFloat32(data, totalBytes, base + GREEN_BYTE_OFFSET, pixel.Mean.Y) == false ||
            ReadLittleEndianFloat32(data, totalBytes, base + BLUE_BYTE_OFFSET, pixel.Mean.Z) == false ||
            ReadLittleEndianUint32(data, totalBytes, base + SAMPLES_BYTE_OFFSET, pixel.Samples) == false)
        {
            outError = QStringLiteral("Could not decode pixel %1 in %2.").arg(index).arg(path);
            return false;
        }
    }
    outExtent = QSize(static_cast<int32>(width), static_cast<int32>(height));
    outPixels = Move(pixels);
    return true;
}

[[nodiscard]] bool ParseReferenceComparisonJson(const QJsonObject& object, ReferenceComparison& outComparison)
{
    if (object.isEmpty() == true)
    {
        return false;
    }
    ReferenceComparison comparison;
    const QString spaceText = object.value(QStringLiteral("space")).toString();
    comparison.Space =
        spaceText == QStringLiteral("linear") ? ReferenceComparisonSpace::Linear : ReferenceComparisonSpace::Display;
    comparison.Width = static_cast<uint32>(object.value(QStringLiteral("width")).toInteger(0));
    comparison.Height = static_cast<uint32>(object.value(QStringLiteral("height")).toInteger(0));
    comparison.ComparedPixels = static_cast<uint64>(object.value(QStringLiteral("comparedPixels")).toInteger(0));
    comparison.MinimumReferenceSamples =
        static_cast<uint32>(object.value(QStringLiteral("minimumReferenceSamples")).toInteger(0));
    comparison.TargetReferenceSamples =
        static_cast<uint32>(object.value(QStringLiteral("targetReferenceSamples")).toInteger(0));
    comparison.MinimumImageSamples =
        static_cast<uint32>(object.value(QStringLiteral("minimumImageSamples")).toInteger(0));
    comparison.IsReferenceComplete = object.value(QStringLiteral("referenceComplete")).toBool(false);
    comparison.HasReferenceFailed = object.value(QStringLiteral("referenceFailed")).toBool(false);
    comparison.MeanAbsoluteError = object.value(QStringLiteral("mae")).toDouble(0.0);
    comparison.RootMeanSquareError = object.value(QStringLiteral("rmse")).toDouble(0.0);
    comparison.MaximumAbsoluteError = object.value(QStringLiteral("maxError")).toDouble(0.0);
    comparison.MeanSignedLuminanceError = object.value(QStringLiteral("meanSignedLuminanceError")).toDouble(0.0);
    comparison.PeakSignalToNoiseRatio = object.value(QStringLiteral("psnrDb")).toDouble(0.0);
    comparison.RelativeMeanSquareError = object.value(QStringLiteral("relativeMse")).toDouble(0.0);
    comparison.VisiblyDifferentFraction = object.value(QStringLiteral("visiblyDifferentFraction")).toDouble(0.0);
    outComparison = comparison;
    return true;
}

[[nodiscard]] QJsonObject SerializeRouteSpec(const ReconstructionRouteSpec& spec)
{
    QJsonObject object;
    object.insert(QStringLiteral("routeId"), spec.RouteId);
    object.insert(QStringLiteral("label"), spec.Label);
    object.insert(QStringLiteral("kind"), GetReconstructionRouteKindName(spec.Kind));
    object.insert(QStringLiteral("oidnQuality"), GetProcessingQualityName(spec.OidnQuality));
    object.insert(QStringLiteral("requiredSpace"), GetReconstructionColorSpaceName(spec.RequiredSpace));
    if (spec.ExpectedExtent.isValid() == true && spec.ExpectedExtent.width() > 0 && spec.ExpectedExtent.height() > 0)
    {
        object.insert(QStringLiteral("expectedWidth"), spec.ExpectedExtent.width());
        object.insert(QStringLiteral("expectedHeight"), spec.ExpectedExtent.height());
    }
    object.insert(QStringLiteral("historyEnabled"), spec.IsHistoryEnabled);
    QJsonArray historyInputs;
    for (const QString& inputName : spec.DeclaredHistoryInputs)
    {
        historyInputs.append(inputName);
    }
    object.insert(QStringLiteral("declaredHistoryInputs"), historyInputs);
    object.insert(QStringLiteral("temporalBlendAlpha"), static_cast<float64>(spec.TemporalBlendAlpha));
    object.insert(QStringLiteral("simulateUnavailable"), spec.ShouldSimulateUnavailable);
    return object;
}

[[nodiscard]] bool ParseRouteSpec(const QJsonObject& object, ReconstructionRouteSpec& outSpec, QString& outError)
{
    ReconstructionRouteSpec spec;
    spec.RouteId = object.value(QStringLiteral("routeId")).toString();
    spec.Label = object.value(QStringLiteral("label")).toString();
    if (TryParseReconstructionRouteKind(object.value(QStringLiteral("kind")).toString(), spec.Kind) == false)
    {
        outError = QStringLiteral("Unsupported reconstruction route kind in processing chain.");
        return false;
    }
    const QString qualityText = object.value(QStringLiteral("oidnQuality")).toString(QStringLiteral("Balanced"));
    if (TryParseProcessingQuality(qualityText, spec.OidnQuality) == false)
    {
        outError = QStringLiteral("Unsupported OIDN quality in processing chain.");
        return false;
    }
    const QString spaceText = object.value(QStringLiteral("requiredSpace")).toString(QStringLiteral("linear_radiance"));
    if (TryParseReconstructionColorSpace(spaceText, spec.RequiredSpace) == false)
    {
        outError = QStringLiteral("Unsupported required color space in processing chain.");
        return false;
    }
    const int32 expectedWidth = object.value(QStringLiteral("expectedWidth")).toInt(0);
    const int32 expectedHeight = object.value(QStringLiteral("expectedHeight")).toInt(0);
    if (expectedWidth > 0 && expectedHeight > 0)
    {
        spec.ExpectedExtent = QSize(expectedWidth, expectedHeight);
    }
    spec.IsHistoryEnabled = object.value(QStringLiteral("historyEnabled")).toBool(false);
    const QJsonArray historyInputs = object.value(QStringLiteral("declaredHistoryInputs")).toArray();
    for (const QJsonValueConstRef value : historyInputs)
    {
        const QString name = value.toString();
        if (name.isEmpty() == false)
        {
            spec.DeclaredHistoryInputs.append(name);
        }
    }
    spec.TemporalBlendAlpha = static_cast<float32>(object.value(QStringLiteral("temporalBlendAlpha"))
                                                       .toDouble(static_cast<float64>(DEFAULT_TEMPORAL_BLEND_ALPHA)));
    spec.ShouldSimulateUnavailable = object.value(QStringLiteral("simulateUnavailable")).toBool(false);
    outSpec = Move(spec);
    return true;
}

[[nodiscard]] QJsonObject SerializeRouteCost(const ReconstructionRouteCost& cost)
{
    QJsonObject object;
    object.insert(QStringLiteral("prepareMs"), cost.PrepareMilliseconds);
    object.insert(QStringLiteral("executeMs"), cost.ExecuteMilliseconds);
    object.insert(QStringLiteral("totalProcessingMs"), cost.TotalProcessingMilliseconds);
    object.insert(QStringLiteral("hostWorkingBytes"), static_cast<qint64>(cost.HostWorkingBytes));
    object.insert(QStringLiteral("deviceBufferBytes"), static_cast<qint64>(cost.DeviceBufferBytes));
    object.insert(QStringLiteral("filterScratchTargetBytes"), static_cast<qint64>(cost.FilterScratchTargetBytes));
    object.insert(QStringLiteral("filterScratchAccounting"), cost.FilterScratchAccounting);
    object.insert(QStringLiteral("historyStateBytes"), static_cast<qint64>(cost.HistoryStateBytes));
    return object;
}

void ParseRouteCost(const QJsonObject& object, ReconstructionRouteCost& outCost)
{
    ReconstructionRouteCost cost;
    cost.PrepareMilliseconds = object.value(QStringLiteral("prepareMs")).toDouble(0.0);
    cost.ExecuteMilliseconds = object.value(QStringLiteral("executeMs")).toDouble(0.0);
    cost.TotalProcessingMilliseconds = object.value(QStringLiteral("totalProcessingMs")).toDouble(0.0);
    cost.HostWorkingBytes = static_cast<uint64>(object.value(QStringLiteral("hostWorkingBytes")).toInteger(0));
    cost.DeviceBufferBytes = static_cast<uint64>(object.value(QStringLiteral("deviceBufferBytes")).toInteger(0));
    cost.FilterScratchTargetBytes =
        static_cast<uint64>(object.value(QStringLiteral("filterScratchTargetBytes")).toInteger(0));
    cost.FilterScratchAccounting = object.value(QStringLiteral("filterScratchAccounting")).toString();
    cost.HistoryStateBytes = static_cast<uint64>(object.value(QStringLiteral("historyStateBytes")).toInteger(0));
    outCost = Move(cost);
}

[[nodiscard]] bool SaveRouteArtifactsAndJson(const QDir& directory,
                                             const QString& prefix,
                                             const FrozenRawBuffer& input,
                                             const ReconstructionRouteResult& route,
                                             QJsonObject& outJson,
                                             QString& outError)
{
    QJsonObject object;
    object.insert(QStringLiteral("spec"), SerializeRouteSpec(route.Spec));
    object.insert(QStringLiteral("status"), GetReconstructionRouteStatusName(route.Status));
    object.insert(QStringLiteral("error"), route.Error);
    object.insert(QStringLiteral("repairGuidance"), route.RepairGuidance);
    object.insert(QStringLiteral("conversionOrder"), route.ConversionOrder);
    object.insert(QStringLiteral("filtered"), route.IsFiltered);
    object.insert(QStringLiteral("isReferenceTransportEvidence"), false);
    object.insert(QStringLiteral("evidenceRole"),
                  route.EvidenceRole.isEmpty() == false
                      ? route.EvidenceRole
                      : (route.IsFiltered == true ? QString::fromLatin1(EVIDENCE_ROLE_FILTERED)
                                                  : QString::fromLatin1(EVIDENCE_ROLE_RAW)));
    object.insert(QStringLiteral("sourceSha256Before"), route.SourceSha256Before);
    object.insert(QStringLiteral("sourceSha256After"), route.SourceSha256After);
    object.insert(QStringLiteral("sourceIntegrityVerified"), route.IsSourceIntegrityVerified);
    object.insert(QStringLiteral("cost"), SerializeRouteCost(route.Cost));
    object.insert(QStringLiteral("accumulatedHistoryFrames"), static_cast<qint64>(route.AccumulatedHistoryFrames));
    object.insert(QStringLiteral("historyResetCount"), static_cast<qint64>(route.HistoryResetCount));
    object.insert(QStringLiteral("lastHistoryResetReason"),
                  GetReconstructionHistoryResetReasonName(route.LastHistoryResetReason));
    if (route.HasDeltaVsInput == true)
    {
        object.insert(QStringLiteral("deltaVsInput"), MakeReferenceComparisonJson(route.DeltaVsInput));
    }

    QJsonObject artifacts;
    if (route.Status == ReconstructionRouteStatus::Completed)
    {
        if (route.DisplayOutput.isNull() == false)
        {
            const QString displayName = prefix + QStringLiteral("_display.png");
            if (WritePngAtomically(directory.filePath(displayName), route.DisplayOutput, outError) == false)
            {
                return false;
            }
            artifacts.insert(QStringLiteral("displayPng"), displayName);
        }
        if (route.ResidualImage.isNull() == false)
        {
            const QString residualName = prefix + QStringLiteral("_residual.png");
            if (WritePngAtomically(directory.filePath(residualName), route.ResidualImage, outError) == false)
            {
                return false;
            }
            artifacts.insert(QStringLiteral("residualPng"), residualName);
        }
        if (input.Space == ReconstructionColorSpace::LinearRadiance &&
            route.LinearOutput.GetSize() == static_cast<usize>(input.Width) * static_cast<usize>(input.Height))
        {
            Array<renderer::RenderGraphCapturePixel> encodedPixels;
            if (encodedPixels.TryResize(route.LinearOutput.GetSize()) == false)
            {
                outError = QStringLiteral("Could not allocate memory while saving linear output for %1.").arg(prefix);
                return false;
            }
            for (usize index = 0; index < route.LinearOutput.GetSize(); ++index)
            {
                encodedPixels[index].Mean = route.LinearOutput[index];
                encodedPixels[index].Samples =
                    index < input.LinearPixels.GetSize() ? input.LinearPixels[index].Samples : 1;
            }
            const QString linearName = prefix + QStringLiteral("_linear.lurecon.bin");
            if (WriteLinearBufferFile(directory.filePath(linearName),
                                      input.Width,
                                      input.Height,
                                      {encodedPixels.GetData(), encodedPixels.GetSize()},
                                      outError) == false)
            {
                return false;
            }
            artifacts.insert(QStringLiteral("linearBuffer"), linearName);
        }
    }
    object.insert(QStringLiteral("artifacts"), artifacts);
    outJson = Move(object);
    return true;
}

[[nodiscard]] bool LoadRouteArtifactsAndJson(const QDir& directory,
                                             const QJsonObject& object,
                                             const FrozenRawBuffer& input,
                                             ReconstructionRouteResult& outRoute,
                                             QString& outError)
{
    ReconstructionRouteResult route;
    if (ParseRouteSpec(object.value(QStringLiteral("spec")).toObject(), route.Spec, outError) == false)
    {
        return false;
    }
    if (TryParseReconstructionRouteStatus(object.value(QStringLiteral("status")).toString(), route.Status) == false)
    {
        outError = QStringLiteral("Unsupported route status in saved processing chain.");
        return false;
    }
    route.Error = object.value(QStringLiteral("error")).toString();
    route.RepairGuidance = object.value(QStringLiteral("repairGuidance")).toString();
    route.ConversionOrder = object.value(QStringLiteral("conversionOrder")).toString();
    route.IsFiltered = object.value(QStringLiteral("filtered")).toBool(false);
    route.IsReferenceTransportEvidence = false;
    route.EvidenceRole = object.value(QStringLiteral("evidenceRole"))
                             .toString(route.IsFiltered == true ? QString::fromLatin1(EVIDENCE_ROLE_FILTERED)
                                                                : QString::fromLatin1(EVIDENCE_ROLE_RAW));
    route.SourceSha256Before = object.value(QStringLiteral("sourceSha256Before")).toString();
    route.SourceSha256After = object.value(QStringLiteral("sourceSha256After")).toString();
    route.IsSourceIntegrityVerified = object.value(QStringLiteral("sourceIntegrityVerified")).toBool(false);
    ParseRouteCost(object.value(QStringLiteral("cost")).toObject(), route.Cost);
    route.AccumulatedHistoryFrames =
        static_cast<uint32>(object.value(QStringLiteral("accumulatedHistoryFrames")).toInteger(0));
    route.HistoryResetCount = static_cast<uint32>(object.value(QStringLiteral("historyResetCount")).toInteger(0));
    const QString resetText = object.value(QStringLiteral("lastHistoryResetReason")).toString(QStringLiteral("none"));
    if (TryParseReconstructionHistoryResetReason(resetText, route.LastHistoryResetReason) == false)
    {
        route.LastHistoryResetReason = ReconstructionHistoryResetReason::None;
    }
    route.HasDeltaVsInput =
        ParseReferenceComparisonJson(object.value(QStringLiteral("deltaVsInput")).toObject(), route.DeltaVsInput);

    const QJsonObject artifacts = object.value(QStringLiteral("artifacts")).toObject();
    const QString displayName = artifacts.value(QStringLiteral("displayPng")).toString();
    if (displayName.isEmpty() == false)
    {
        route.DisplayOutput = QImage(directory.filePath(displayName));
    }
    const QString residualName = artifacts.value(QStringLiteral("residualPng")).toString();
    if (residualName.isEmpty() == false)
    {
        route.ResidualImage = QImage(directory.filePath(residualName));
    }
    const QString linearName = artifacts.value(QStringLiteral("linearBuffer")).toString();
    if (linearName.isEmpty() == false)
    {
        QSize loadedExtent;
        Array<renderer::RenderGraphCapturePixel> loadedPixels;
        if (ReadLinearBufferFile(directory.filePath(linearName), loadedExtent, loadedPixels, outError) == false)
        {
            return false;
        }
        if (loadedExtent.width() != static_cast<int32>(input.Width) ||
            loadedExtent.height() != static_cast<int32>(input.Height))
        {
            outError =
                QStringLiteral("Saved route linear output extent (%1 × %2) does not match frozen input (%3 × %4).")
                    .arg(loadedExtent.width())
                    .arg(loadedExtent.height())
                    .arg(input.Width)
                    .arg(input.Height);
            return false;
        }
        if (route.LinearOutput.TryResize(loadedPixels.GetSize()) == false)
        {
            outError = QStringLiteral("Could not allocate linear output while reopening processing chain.");
            return false;
        }
        for (usize index = 0; index < loadedPixels.GetSize(); ++index)
        {
            route.LinearOutput[index] = loadedPixels[index].Mean;
        }
    }
    outRoute = Move(route);
    return true;
}

[[nodiscard]] ReconstructionRoutePixelReadout InspectRoutePixel(const FrozenRawBuffer& input,
                                                                const ReconstructionRouteResult& route,
                                                                uint32 x,
                                                                uint32 y,
                                                                math::Vector3 inputLinear,
                                                                QColor inputDisplay)
{
    ReconstructionRoutePixelReadout readout;
    if (route.Status != ReconstructionRouteStatus::Completed)
    {
        return readout;
    }
    const usize index = static_cast<usize>(y) * static_cast<usize>(input.Width) + static_cast<usize>(x);
    if (input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        if (index >= route.LinearOutput.GetSize())
        {
            return readout;
        }
        readout.HasOutput = true;
        readout.OutputLinear = route.LinearOutput[index];
        readout.OutputLuminance = ComputeLuminance(readout.OutputLinear);
        readout.ResidualLinear = readout.OutputLinear - inputLinear;
        readout.ResidualLuminance = readout.OutputLuminance - ComputeLuminance(inputLinear);
        readout.ResidualMaximumAbsolute =
            math::Max(math::Abs(readout.ResidualLinear.X),
                      math::Max(math::Abs(readout.ResidualLinear.Y), math::Abs(readout.ResidualLinear.Z)));
        if (route.DisplayOutput.isNull() == false && static_cast<int32>(x) < route.DisplayOutput.width() &&
            static_cast<int32>(y) < route.DisplayOutput.height())
        {
            readout.OutputDisplay = route.DisplayOutput.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
        }
        else
        {
            const math::Vector3 encoded = EncodeReferenceDisplayColor(readout.OutputLinear, input.DisplayTransform);
            readout.OutputDisplay = QColor(QuantizeDisplayChannel(encoded.X),
                                           QuantizeDisplayChannel(encoded.Y),
                                           QuantizeDisplayChannel(encoded.Z));
        }
    }
    else
    {
        if (route.DisplayOutput.isNull() == true || static_cast<int32>(x) >= route.DisplayOutput.width() ||
            static_cast<int32>(y) >= route.DisplayOutput.height())
        {
            return readout;
        }
        readout.HasOutput = true;
        readout.OutputDisplay = route.DisplayOutput.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
        readout.OutputLinear = {static_cast<float32>(readout.OutputDisplay.redF()),
                                static_cast<float32>(readout.OutputDisplay.greenF()),
                                static_cast<float32>(readout.OutputDisplay.blueF())};
        readout.OutputLuminance = ComputeLuminance(readout.OutputLinear);
        readout.ResidualLinear = readout.OutputLinear - inputLinear;
        readout.ResidualLuminance = readout.OutputLuminance - ComputeLuminance(inputLinear);
        readout.ResidualMaximumAbsolute =
            math::Max(math::Abs(readout.ResidualLinear.X),
                      math::Max(math::Abs(readout.ResidualLinear.Y), math::Abs(readout.ResidualLinear.Z)));
    }
    readout.ResidualDisplay = {static_cast<float32>(readout.OutputDisplay.redF() - inputDisplay.redF()),
                               static_cast<float32>(readout.OutputDisplay.greenF() - inputDisplay.greenF()),
                               static_cast<float32>(readout.OutputDisplay.blueF() - inputDisplay.blueF())};
    return readout;
}
} // namespace

bool FrozenRawBuffer::IsValid() const noexcept
{
    if (Width == 0 || Height == 0 || InputSha256.isEmpty() == true)
    {
        return false;
    }
    if (Space == ReconstructionColorSpace::LinearRadiance)
    {
        return LinearPixels.GetSize() == static_cast<usize>(Width) * static_cast<usize>(Height) &&
               DisplayImage.isNull() == false;
    }
    return DisplayImage.isNull() == false && static_cast<uint32>(DisplayImage.width()) == Width &&
           static_cast<uint32>(DisplayImage.height()) == Height;
}

void TemporalHistoryState::Reset(ReconstructionHistoryResetReason reason) noexcept
{
    Width = 0;
    Height = 0;
    AccumulatedFrames = 0;
    ++ResetCount;
    LastResetReason = reason;
    PreviousLinear.Clear();
    PreviousDepth.Clear();
    HistoryStateBytes = 0;
}

QString GetReconstructionColorSpaceName(ReconstructionColorSpace space)
{
    return space == ReconstructionColorSpace::LinearRadiance ? QStringLiteral("linear_radiance")
                                                             : QStringLiteral("display_srgb");
}

bool TryParseReconstructionColorSpace(const QString& text, ReconstructionColorSpace& outSpace)
{
    if (text == QStringLiteral("linear_radiance"))
    {
        outSpace = ReconstructionColorSpace::LinearRadiance;
        return true;
    }
    if (text == QStringLiteral("display_srgb"))
    {
        outSpace = ReconstructionColorSpace::DisplaySrgb;
        return true;
    }
    return false;
}

QString DescribeReconstructionColorSpace(ReconstructionColorSpace space)
{
    return space == ReconstructionColorSpace::LinearRadiance ? QStringLiteral("Scene-linear radiance (float32 RGB)")
                                                             : QStringLiteral("Display sRGB (8-bit [0, 1])");
}

QString GetReconstructionSourceKindName(ReconstructionSourceKind kind)
{
    switch (kind)
    {
        case ReconstructionSourceKind::None:
            return QStringLiteral("none");
        case ReconstructionSourceKind::RenderGraphCapture:
            return QStringLiteral("render_graph_capture");
        case ReconstructionSourceKind::ReferenceCapture:
            return QStringLiteral("reference_capture");
        case ReconstructionSourceKind::SavedLurgcap:
            return QStringLiteral("saved_lurgcap");
        case ReconstructionSourceKind::SavedLuhdr:
            return QStringLiteral("saved_luhdr");
        case ReconstructionSourceKind::DisplayImage:
            return QStringLiteral("display_image");
    }
    return QStringLiteral("none");
}

bool TryParseReconstructionSourceKind(const QString& text, ReconstructionSourceKind& outKind)
{
    if (text == QStringLiteral("none"))
    {
        outKind = ReconstructionSourceKind::None;
        return true;
    }
    if (text == QStringLiteral("render_graph_capture"))
    {
        outKind = ReconstructionSourceKind::RenderGraphCapture;
        return true;
    }
    if (text == QStringLiteral("reference_capture"))
    {
        outKind = ReconstructionSourceKind::ReferenceCapture;
        return true;
    }
    if (text == QStringLiteral("saved_lurgcap"))
    {
        outKind = ReconstructionSourceKind::SavedLurgcap;
        return true;
    }
    if (text == QStringLiteral("saved_luhdr"))
    {
        outKind = ReconstructionSourceKind::SavedLuhdr;
        return true;
    }
    if (text == QStringLiteral("display_image"))
    {
        outKind = ReconstructionSourceKind::DisplayImage;
        return true;
    }
    return false;
}

QString GetReconstructionRouteKindName(ReconstructionRouteKind kind)
{
    switch (kind)
    {
        case ReconstructionRouteKind::RawPassthrough:
            return QStringLiteral("raw_passthrough");
        case ReconstructionRouteKind::OidnRtHdr:
            return QStringLiteral("oidn_rt_hdr");
        case ReconstructionRouteKind::TemporalHistory:
            return QStringLiteral("temporal_history");
    }
    return QStringLiteral("raw_passthrough");
}

bool TryParseReconstructionRouteKind(const QString& text, ReconstructionRouteKind& outKind)
{
    if (text == QStringLiteral("raw_passthrough"))
    {
        outKind = ReconstructionRouteKind::RawPassthrough;
        return true;
    }
    if (text == QStringLiteral("oidn_rt_hdr"))
    {
        outKind = ReconstructionRouteKind::OidnRtHdr;
        return true;
    }
    if (text == QStringLiteral("temporal_history"))
    {
        outKind = ReconstructionRouteKind::TemporalHistory;
        return true;
    }
    return false;
}

QString GetReconstructionRouteStatusName(ReconstructionRouteStatus status)
{
    switch (status)
    {
        case ReconstructionRouteStatus::Pending:
            return QStringLiteral("pending");
        case ReconstructionRouteStatus::Running:
            return QStringLiteral("running");
        case ReconstructionRouteStatus::Completed:
            return QStringLiteral("completed");
        case ReconstructionRouteStatus::Unavailable:
            return QStringLiteral("unavailable");
        case ReconstructionRouteStatus::Rejected:
            return QStringLiteral("rejected");
        case ReconstructionRouteStatus::Failed:
            return QStringLiteral("failed");
    }
    return QStringLiteral("pending");
}

bool TryParseReconstructionRouteStatus(const QString& text, ReconstructionRouteStatus& outStatus)
{
    if (text == QStringLiteral("pending"))
    {
        outStatus = ReconstructionRouteStatus::Pending;
        return true;
    }
    if (text == QStringLiteral("running"))
    {
        outStatus = ReconstructionRouteStatus::Running;
        return true;
    }
    if (text == QStringLiteral("completed"))
    {
        outStatus = ReconstructionRouteStatus::Completed;
        return true;
    }
    if (text == QStringLiteral("unavailable"))
    {
        outStatus = ReconstructionRouteStatus::Unavailable;
        return true;
    }
    if (text == QStringLiteral("rejected"))
    {
        outStatus = ReconstructionRouteStatus::Rejected;
        return true;
    }
    if (text == QStringLiteral("failed"))
    {
        outStatus = ReconstructionRouteStatus::Failed;
        return true;
    }
    return false;
}

QString GetReconstructionHistoryResetReasonName(ReconstructionHistoryResetReason reason)
{
    switch (reason)
    {
        case ReconstructionHistoryResetReason::None:
            return QStringLiteral("none");
        case ReconstructionHistoryResetReason::InitialFrame:
            return QStringLiteral("initial_frame");
        case ReconstructionHistoryResetReason::CameraCut:
            return QStringLiteral("camera_cut");
        case ReconstructionHistoryResetReason::ExtentResize:
            return QStringLiteral("extent_resize");
        case ReconstructionHistoryResetReason::SpaceChanged:
            return QStringLiteral("space_changed");
        case ReconstructionHistoryResetReason::ManualReset:
            return QStringLiteral("manual_reset");
    }
    return QStringLiteral("none");
}

bool TryParseReconstructionHistoryResetReason(const QString& text, ReconstructionHistoryResetReason& outReason)
{
    if (text == QStringLiteral("none"))
    {
        outReason = ReconstructionHistoryResetReason::None;
        return true;
    }
    if (text == QStringLiteral("initial_frame"))
    {
        outReason = ReconstructionHistoryResetReason::InitialFrame;
        return true;
    }
    if (text == QStringLiteral("camera_cut"))
    {
        outReason = ReconstructionHistoryResetReason::CameraCut;
        return true;
    }
    if (text == QStringLiteral("extent_resize"))
    {
        outReason = ReconstructionHistoryResetReason::ExtentResize;
        return true;
    }
    if (text == QStringLiteral("space_changed"))
    {
        outReason = ReconstructionHistoryResetReason::SpaceChanged;
        return true;
    }
    if (text == QStringLiteral("manual_reset"))
    {
        outReason = ReconstructionHistoryResetReason::ManualReset;
        return true;
    }
    return false;
}

QString GetProcessingQualityName(format::ProcessingQuality quality)
{
    switch (quality)
    {
        case format::ProcessingQuality::Fast:
            return QStringLiteral("Fast");
        case format::ProcessingQuality::Balanced:
            return QStringLiteral("Balanced");
        case format::ProcessingQuality::High:
            return QStringLiteral("High");
    }
    return QStringLiteral("Balanced");
}

bool TryParseProcessingQuality(const QString& text, format::ProcessingQuality& outQuality)
{
    if (text == QStringLiteral("Fast"))
    {
        outQuality = format::ProcessingQuality::Fast;
        return true;
    }
    if (text == QStringLiteral("Balanced"))
    {
        outQuality = format::ProcessingQuality::Balanced;
        return true;
    }
    if (text == QStringLiteral("High"))
    {
        outQuality = format::ProcessingQuality::High;
        return true;
    }
    return false;
}

QStringList GetDefaultTemporalHistoryInputNames()
{
    return {
        QStringLiteral("previous_color"),
        QStringLiteral("motion_vectors"),
        QStringLiteral("depth"),
        QStringLiteral("camera_cut_flag"),
    };
}

ReconstructionRouteSpec MakeRawPassthroughRouteSpec(const QString& routeId)
{
    ReconstructionRouteSpec spec;
    spec.RouteId = routeId;
    spec.Label = QStringLiteral("Raw accumulation (unfiltered)");
    spec.Kind = ReconstructionRouteKind::RawPassthrough;
    spec.RequiredSpace = ReconstructionColorSpace::LinearRadiance;
    spec.IsHistoryEnabled = false;
    return spec;
}

ReconstructionRouteSpec MakeOidnRouteSpec(const QString& routeId, format::ProcessingQuality quality)
{
    ReconstructionRouteSpec spec;
    spec.RouteId = routeId;
    spec.Label = QStringLiteral("OIDN RT HDR (%1)").arg(GetProcessingQualityName(quality));
    spec.Kind = ReconstructionRouteKind::OidnRtHdr;
    spec.OidnQuality = quality;
    spec.RequiredSpace = ReconstructionColorSpace::LinearRadiance;
    spec.IsHistoryEnabled = false;
    return spec;
}

ReconstructionRouteSpec MakeTemporalHistoryRouteSpec(const QString& routeId, float32 blendAlpha)
{
    ReconstructionRouteSpec spec;
    spec.RouteId = routeId;
    spec.Label = QStringLiteral("Temporal history (EMA α=%1)").arg(static_cast<float64>(blendAlpha), 0, 'f', 2);
    spec.Kind = ReconstructionRouteKind::TemporalHistory;
    spec.RequiredSpace = ReconstructionColorSpace::LinearRadiance;
    spec.IsHistoryEnabled = true;
    spec.DeclaredHistoryInputs = GetDefaultTemporalHistoryInputNames();
    spec.TemporalBlendAlpha = math::Clamp(blendAlpha, MINIMUM_TEMPORAL_BLEND_ALPHA, MAXIMUM_TEMPORAL_BLEND_ALPHA);
    return spec;
}

QString DescribeInputConversionOrder(ReconstructionColorSpace space, const ViewportDisplayTransform& display)
{
    if (space == ReconstructionColorSpace::DisplaySrgb)
    {
        return QStringLiteral("Display sRGB RGBA8 (already tone-mapped and sRGB-encoded; cannot enter linear HDR "
                              "filters)");
    }
    return QStringLiteral("Scene-linear float32 RGB → Exposure (%1×) → %2 → Clamp [0, 1] → sRGB encode (display)")
        .arg(static_cast<float64>(display.Exposure), 0, 'f', EXPOSURE_DECIMALS)
        .arg(DescribeToneCurve(display.Curve));
}

QString DescribeRouteConversionOrder(const ReconstructionRouteSpec& spec,
                                     ReconstructionColorSpace inputSpace,
                                     const ViewportDisplayTransform& display)
{
    if (inputSpace == ReconstructionColorSpace::DisplaySrgb && spec.Kind == ReconstructionRouteKind::RawPassthrough)
    {
        return QStringLiteral("Display sRGB RGBA8 → Passthrough (unfiltered)");
    }
    QString displayTail = QStringLiteral("Exposure (%1×) → %2 → Clamp [0, 1] → sRGB encode (display)")
                              .arg(static_cast<float64>(display.Exposure), 0, 'f', EXPOSURE_DECIMALS)
                              .arg(DescribeToneCurve(display.Curve));
    switch (spec.Kind)
    {
        case ReconstructionRouteKind::RawPassthrough:
            return QStringLiteral("Scene-linear float32 RGB (unfiltered) → %1").arg(displayTail);
        case ReconstructionRouteKind::OidnRtHdr:
            return QStringLiteral("Scene-linear float32 RGB → OIDN RT HDR (%1, color-only) → Linear float32 RGB → %2")
                .arg(GetProcessingQualityName(spec.OidnQuality), displayTail);
        case ReconstructionRouteKind::TemporalHistory:
            return QStringLiteral(
                       "Scene-linear float32 RGB + declared history (motion, depth, cut/resize) → Linear temporal "
                       "blend (α=%1) → Linear float32 RGB → %2")
                .arg(static_cast<float64>(spec.TemporalBlendAlpha), 0, 'f', 2)
                .arg(displayTail);
    }
    return displayTail;
}

QString ComputeFrozenRawBufferSha256(const FrozenRawBuffer& buffer)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray header;
    AppendLittleEndianUint32(header, buffer.Width);
    AppendLittleEndianUint32(header, buffer.Height);
    AppendLittleEndianUint32(header, static_cast<uint32>(buffer.Space));
    hash.addData(header);
    if (buffer.Space == ReconstructionColorSpace::LinearRadiance)
    {
        QByteArray pixelBytes;
        const qsizetype pixelReserveBytes =
            static_cast<qsizetype>(buffer.LinearPixels.GetSize()) * static_cast<qsizetype>(LINEAR_BUFFER_PIXEL_BYTES);
        pixelBytes.reserve(pixelReserveBytes);
        for (usize index = 0; index < buffer.LinearPixels.GetSize(); ++index)
        {
            const renderer::RenderGraphCapturePixel& pixel = buffer.LinearPixels[index];
            AppendLittleEndianFloat32(pixelBytes, pixel.Mean.X);
            AppendLittleEndianFloat32(pixelBytes, pixel.Mean.Y);
            AppendLittleEndianFloat32(pixelBytes, pixel.Mean.Z);
            AppendLittleEndianUint32(pixelBytes, pixel.Samples);
        }
        hash.addData(pixelBytes);
    }
    else if (buffer.DisplayImage.isNull() == false)
    {
        const QImage canonical = buffer.DisplayImage.convertToFormat(QImage::Format_RGBA8888);
        for (int32 row = 0; row < canonical.height(); ++row)
        {
            const uchar* scanLine = canonical.constScanLine(row);
            hash.addData(QByteArrayView(reinterpret_cast<const char*>(scanLine),
                                        static_cast<qsizetype>(canonical.width()) * RGBA8_BYTES_PER_PIXEL));
        }
    }
    return QString::fromLatin1(hash.result().toHex());
}

QImage RenderLinearRgbToDisplayImage(BorrowedView<const math::Vector3> linearPixels,
                                     uint32 width,
                                     uint32 height,
                                     const ViewportDisplayTransform& display)
{
    usize pixelCount = 0;
    if (width == 0 || height == 0 || TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
        linearPixels.GetSize() != pixelCount)
    {
        return {};
    }
    QImage image(static_cast<int32>(width), static_cast<int32>(height), QImage::Format_RGB32);
    if (image.isNull() == true)
    {
        return {};
    }
    for (uint32 y = 0; y < height; ++y)
    {
        QRgb* row = reinterpret_cast<QRgb*>(image.scanLine(static_cast<int32>(y)));
        for (uint32 x = 0; x < width; ++x)
        {
            const math::Vector3 encoded =
                EncodeReferenceDisplayColor(linearPixels[static_cast<usize>(y) * width + x], display);
            row[x] = qRgb(QuantizeDisplayChannel(encoded.X),
                          QuantizeDisplayChannel(encoded.Y),
                          QuantizeDisplayChannel(encoded.Z));
        }
    }
    return image;
}

bool FreezeRawBufferFromGraphCapture(BorrowedView<const renderer::RenderGraphCapturePixel> pixels,
                                     uint32 width,
                                     uint32 height,
                                     uint32 targetSamples,
                                     const QString& sourceLabel,
                                     const QString& packageIdentityHex,
                                     const QString& sceneIdentityHex,
                                     const ViewportDisplayTransform& display,
                                     FrozenRawBuffer& outBuffer,
                                     QString& outError)
{
    const uint64 startTicks = time::NowTicks();
    return PopulateLinearFrozenBuffer(pixels,
                                      QSize(static_cast<int32>(width), static_cast<int32>(height)),
                                      targetSamples,
                                      ReconstructionSourceKind::RenderGraphCapture,
                                      sourceLabel,
                                      {},
                                      packageIdentityHex,
                                      sceneIdentityHex,
                                      display,
                                      startTicks,
                                      outBuffer,
                                      outError);
}

bool FreezeRawBufferFromReferenceCapture(BorrowedView<const renderer::ReferencePixel> pixels,
                                         const renderer::ReferenceCaptureInfo& information,
                                         const QString& sourceLabel,
                                         const ViewportDisplayTransform& display,
                                         FrozenRawBuffer& outBuffer,
                                         QString& outError)
{
    const uint64 startTicks = time::NowTicks();
    usize pixelCount = 0;
    if (information.Width == 0 || information.Height == 0 ||
        TryMultiply(usize{information.Width}, usize{information.Height}, pixelCount) == false ||
        pixels.GetSize() != pixelCount)
    {
        outError = QStringLiteral("Reference capture has an invalid extent or mismatched pixel count.");
        return false;
    }
    Array<renderer::RenderGraphCapturePixel> converted;
    if (converted.TryResize(pixelCount) == false)
    {
        outError = QStringLiteral("Could not allocate frozen pixels for the reference capture.");
        return false;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        converted[index].Mean = pixels[index].Radiance;
        converted[index].Samples = pixels[index].Samples;
    }
    return PopulateLinearFrozenBuffer(
        {converted.GetData(), converted.GetSize()},
        QSize(static_cast<int32>(information.Width), static_cast<int32>(information.Height)),
        information.TargetSamples,
        ReconstructionSourceKind::ReferenceCapture,
        sourceLabel,
        {},
        {},
        {},
        display,
        startTicks,
        outBuffer,
        outError);
}

bool FreezeRawBufferFromFile(const QString& path,
                             const ViewportDisplayTransform& display,
                             FrozenRawBuffer& outBuffer,
                             QString& outError)
{
    const uint64 startTicks = time::NowTicks();
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open %1: %2.").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(MAXIMUM_RECONSTRUCTION_BUFFER_BYTES + 1);
    if (bytes.size() > MAXIMUM_RECONSTRUCTION_BUFFER_BYTES)
    {
        outError = QStringLiteral("%1 exceeds the maximum admitted raw buffer size.").arg(path);
        return false;
    }
    const QString label = QFileInfo(path).fileName();

    const bool isGraph = static_cast<usize>(bytes.size()) >= format::CAPTURE_HEADER_BYTES &&
                         std::memcmp(bytes.constData(), format::CAPTURE_MAGIC, format::CAPTURE_MAGIC_BYTES) == 0;
    const bool isReference = static_cast<usize>(bytes.size()) >= format::CAPTURE_HEADER_BYTES &&
                             std::memcmp(bytes.constData(), REFERENCE_MAGIC, REFERENCE_MAGIC_BYTES) == 0;

    if (isGraph == true || isReference == true)
    {
        const uint8* data = reinterpret_cast<const uint8*>(bytes.constData());
        const usize totalBytes = static_cast<usize>(bytes.size());
        uint32 version = 0;
        uint32 headerSize = 0;
        uint32 pixelSize = format::CAPTURE_PIXEL_BYTES;
        uint32 width = 0;
        uint32 height = 0;
        uint32 targetSamples = 0;
        const usize headerSizeOffset =
            isGraph == true ? format::CAPTURE_HEADER_SIZE_OFFSET : REFERENCE_HEADER_SIZE_OFFSET;
        if (ReadLittleEndianUint32(data, totalBytes, format::CAPTURE_VERSION_OFFSET, version) == false ||
            ReadLittleEndianUint32(data, totalBytes, headerSizeOffset, headerSize) == false ||
            (isGraph == true &&
             ReadLittleEndianUint32(data, totalBytes, format::CAPTURE_PIXEL_SIZE_OFFSET, pixelSize) == false) ||
            ReadLittleEndianUint32(data, totalBytes, format::CAPTURE_WIDTH_OFFSET, width) == false ||
            ReadLittleEndianUint32(data, totalBytes, format::CAPTURE_HEIGHT_OFFSET, height) == false ||
            ReadLittleEndianUint32(data, totalBytes, format::CAPTURE_TARGET_SAMPLES_OFFSET, targetSamples) == false ||
            version != format::CAPTURE_VERSION || headerSize != format::CAPTURE_HEADER_BYTES ||
            pixelSize != format::CAPTURE_PIXEL_BYTES || width == 0 || height == 0 ||
            width > MAXIMUM_REFERENCE_LONG_SIDE || height > MAXIMUM_REFERENCE_LONG_SIDE)
        {
            outError = QStringLiteral("%1 has an unsupported or malformed capture header.").arg(path);
            return false;
        }
        usize pixelCount = 0;
        usize payloadBytes = 0;
        if (TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
            TryMultiply(pixelCount, usize{format::CAPTURE_PIXEL_BYTES}, payloadBytes) == false ||
            totalBytes != usize{format::CAPTURE_HEADER_BYTES} + payloadBytes)
        {
            outError = QStringLiteral("%1 pixel payload size does not match its declared extent (%2 × %3).")
                           .arg(path)
                           .arg(width)
                           .arg(height);
            return false;
        }
        Array<renderer::RenderGraphCapturePixel> pixels;
        if (pixels.TryResize(pixelCount) == false)
        {
            outError = QStringLiteral("Could not allocate pixels for %1.").arg(path);
            return false;
        }
        for (usize index = 0; index < pixelCount; ++index)
        {
            const usize base = usize{format::CAPTURE_HEADER_BYTES} + index * usize{format::CAPTURE_PIXEL_BYTES};
            renderer::RenderGraphCapturePixel& pixel = pixels[index];
            if (ReadLittleEndianFloat32(data, totalBytes, base + RED_BYTE_OFFSET, pixel.Mean.X) == false ||
                ReadLittleEndianFloat32(data, totalBytes, base + GREEN_BYTE_OFFSET, pixel.Mean.Y) == false ||
                ReadLittleEndianFloat32(data, totalBytes, base + BLUE_BYTE_OFFSET, pixel.Mean.Z) == false ||
                ReadLittleEndianUint32(data, totalBytes, base + SAMPLES_BYTE_OFFSET, pixel.Samples) == false)
            {
                outError = QStringLiteral("Failed to decode pixel %1 of %2.").arg(index).arg(path);
                return false;
            }
        }
        const QString packageId = isGraph == true ? FormatIdentityHex(data,
                                                                      totalBytes,
                                                                      format::CAPTURE_PACKAGE_IDENTITY_OFFSET,
                                                                      format::CAPTURE_IDENTITY_BYTES)
                                                  : QString();
        const QString sceneId = isGraph == true ? FormatIdentityHex(data,
                                                                    totalBytes,
                                                                    format::CAPTURE_SCENE_IDENTITY_OFFSET,
                                                                    format::CAPTURE_IDENTITY_BYTES)
                                                : QString();
        return PopulateLinearFrozenBuffer({pixels.GetData(), pixels.GetSize()},
                                          QSize(static_cast<int32>(width), static_cast<int32>(height)),
                                          targetSamples,
                                          isGraph == true ? ReconstructionSourceKind::SavedLurgcap
                                                          : ReconstructionSourceKind::SavedLuhdr,
                                          label,
                                          path,
                                          packageId,
                                          sceneId,
                                          display,
                                          startTicks,
                                          outBuffer,
                                          outError);
    }

    QImage displayImage;
    if (displayImage.loadFromData(bytes) == false || displayImage.isNull() == true)
    {
        outError =
            QStringLiteral("Could not read %1 as a Ludus linear capture (.lurgcap/.luhdr) or display image.").arg(path);
        return false;
    }
    const QImage rgbImage = displayImage.convertToFormat(QImage::Format_RGB32);
    if (rgbImage.width() <= 0 || rgbImage.height() <= 0 ||
        static_cast<uint32>(rgbImage.width()) > MAXIMUM_REFERENCE_LONG_SIDE ||
        static_cast<uint32>(rgbImage.height()) > MAXIMUM_REFERENCE_LONG_SIDE)
    {
        outError = QStringLiteral("Display image %1 extent (%2 × %3) is outside admitted limits.")
                       .arg(path)
                       .arg(rgbImage.width())
                       .arg(rgbImage.height());
        return false;
    }
    FrozenRawBuffer frozen;
    frozen.SourceKind = ReconstructionSourceKind::DisplayImage;
    frozen.SourceLabel = label;
    frozen.SourcePath = path;
    frozen.Width = static_cast<uint32>(rgbImage.width());
    frozen.Height = static_cast<uint32>(rgbImage.height());
    frozen.MinimumSamples = 1;
    frozen.MaximumSamples = 1;
    frozen.TargetSamples = 1;
    frozen.SampledPixels = static_cast<uint64>(frozen.Width) * static_cast<uint64>(frozen.Height);
    frozen.NonFinitePixels = 0;
    frozen.Space = ReconstructionColorSpace::DisplaySrgb;
    frozen.DisplayTransform = display;
    frozen.ConversionOrder = DescribeInputConversionOrder(frozen.Space, display);
    frozen.DisplayImage = rgbImage;
    frozen.SourceRawBytes = static_cast<uint64>(rgbImage.sizeInBytes());
    frozen.InputSha256 = ComputeFrozenRawBufferSha256(frozen);
    const uint64 nowTicks = time::NowTicks();
    frozen.FreezeMilliseconds =
        nowTicks >= startTicks ? static_cast<float64>(nowTicks - startTicks) / NANOSECONDS_PER_MILLISECOND : 0.0;
    outBuffer = Move(frozen);
    return true;
}

bool MakeStationaryTemporalHistoryInputs(const QSize& extent,
                                         uint32 frameIndex,
                                         bool isCameraCut,
                                         TemporalHistoryInputs& outInputs,
                                         float32 uniformDepth)
{
    usize pixelCount = 0;
    if (extent.width() <= 0 || extent.height() <= 0)
    {
        return false;
    }
    const uint32 width = static_cast<uint32>(extent.width());
    const uint32 height = static_cast<uint32>(extent.height());
    if (TryMultiply(usize{width}, usize{height}, pixelCount) == false)
    {
        return false;
    }
    TemporalHistoryInputs inputs;
    if (inputs.MotionVectors.TryResize(pixelCount) == false || inputs.Depth.TryResize(pixelCount) == false)
    {
        return false;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        inputs.MotionVectors[index] = {0.0F, 0.0F};
        inputs.Depth[index] = uniformDepth;
    }
    inputs.HasMotionVectors = true;
    inputs.MotionWidth = width;
    inputs.MotionHeight = height;
    inputs.HasDepth = true;
    inputs.DepthWidth = width;
    inputs.DepthHeight = height;
    inputs.IsCameraCut = isCameraCut;
    inputs.FrameIndex = frameIndex;
    outInputs = Move(inputs);
    return true;
}

ReconstructionRouteValidation ValidateReconstructionRoute(const FrozenRawBuffer& input,
                                                          const ReconstructionRouteSpec& spec,
                                                          bool isOidnAvailable,
                                                          const TemporalHistoryInputs* historyInputsOrNull)
{
    ReconstructionRouteValidation validation;
    if (input.IsValid() == false)
    {
        validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
        validation.Error = QStringLiteral("No frozen raw input buffer is loaded.");
        validation.RepairGuidance =
            QStringLiteral("Freeze the current capture from Capture images or load a saved .lurgcap/.luhdr file.");
        return validation;
    }

    if (spec.ExpectedExtent.isValid() == true && spec.ExpectedExtent.width() > 0 && spec.ExpectedExtent.height() > 0)
    {
        if (static_cast<uint32>(spec.ExpectedExtent.width()) != input.Width ||
            static_cast<uint32>(spec.ExpectedExtent.height()) != input.Height)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error =
                QStringLiteral("Extent mismatch: route %1 expects %2 × %3, but the frozen input is %4 × %5.")
                    .arg(spec.Label)
                    .arg(spec.ExpectedExtent.width())
                    .arg(spec.ExpectedExtent.height())
                    .arg(input.Width)
                    .arg(input.Height);
            validation.RepairGuidance =
                QStringLiteral("Freeze an input matching %1 × %2 or clear the route's extent constraint.")
                    .arg(spec.ExpectedExtent.width())
                    .arg(spec.ExpectedExtent.height());
            return validation;
        }
    }

    if (spec.Kind != ReconstructionRouteKind::RawPassthrough && spec.RequiredSpace != input.Space)
    {
        validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
        validation.Error = QStringLiteral("Space mismatch: route %1 requires %2, but the frozen input is %3.")
                               .arg(spec.Label,
                                    DescribeReconstructionColorSpace(spec.RequiredSpace),
                                    DescribeReconstructionColorSpace(input.Space));
        validation.RepairGuidance =
            QStringLiteral("Freeze an unfiltered scene-linear .lurgcap or .luhdr capture before ToneMap, or inspect "
                           "the frozen input through the Raw accumulation passthrough route.");
        return validation;
    }

    if (spec.Kind == ReconstructionRouteKind::OidnRtHdr)
    {
        if (spec.ShouldSimulateUnavailable == true || isOidnAvailable == false)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Unavailable;
            validation.Error =
                spec.ShouldSimulateUnavailable == true
                    ? QStringLiteral("Filter unavailable: OIDN RT HDR (%1) is marked unavailable for this run.")
                          .arg(GetProcessingQualityName(spec.OidnQuality))
                    : QStringLiteral("Filter unavailable: this build does not include the OIDN RT HDR denoiser.");
            validation.RepairGuidance =
                QStringLiteral("On Apple silicon macOS, run ./init.sh --with-denoiser to enable OIDN 2.5.1. The raw "
                               "comparison remains available while OIDN is unavailable.");
            return validation;
        }
    }

    if (spec.IsHistoryEnabled == true || spec.Kind == ReconstructionRouteKind::TemporalHistory)
    {
        const usize expectedPixels = static_cast<usize>(input.Width) * static_cast<usize>(input.Height);
        if (historyInputsOrNull == nullptr)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error =
                QStringLiteral("Missing declared history inputs: %1 requires %2.")
                    .arg(spec.Label,
                         (spec.DeclaredHistoryInputs.isEmpty() == false ? spec.DeclaredHistoryInputs
                                                                        : GetDefaultTemporalHistoryInputNames())
                             .join(QStringLiteral(", ")));
            validation.RepairGuidance =
                QStringLiteral("Supply motion_vectors and depth buffers matching %1 × %2 before running this "
                               "history-enabled route.")
                    .arg(input.Width)
                    .arg(input.Height);
            return validation;
        }
        QStringList missing;
        if (historyInputsOrNull->HasMotionVectors == false)
        {
            missing.append(QStringLiteral("motion_vectors"));
        }
        if (historyInputsOrNull->HasDepth == false)
        {
            missing.append(QStringLiteral("depth"));
        }
        if (missing.isEmpty() == false)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error = QStringLiteral("Missing declared history inputs for %1: %2.")
                                   .arg(spec.Label, missing.join(QStringLiteral(", ")));
            validation.RepairGuidance = QStringLiteral("Enable or attach the declared history inputs (%1) matching "
                                                       "%2 × %3.")
                                            .arg(missing.join(QStringLiteral(", ")))
                                            .arg(input.Width)
                                            .arg(input.Height);
            return validation;
        }
        if (historyInputsOrNull->MotionWidth != input.Width || historyInputsOrNull->MotionHeight != input.Height ||
            historyInputsOrNull->MotionVectors.GetSize() != expectedPixels)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error =
                QStringLiteral("Extent mismatch: declared motion_vectors (%1 × %2) does not match frozen input "
                               "(%3 × %4).")
                    .arg(historyInputsOrNull->MotionWidth)
                    .arg(historyInputsOrNull->MotionHeight)
                    .arg(input.Width)
                    .arg(input.Height);
            validation.RepairGuidance = QStringLiteral("Provide motion_vectors at %1 × %2 matching the frozen input.")
                                            .arg(input.Width)
                                            .arg(input.Height);
            return validation;
        }
        if (historyInputsOrNull->DepthWidth != input.Width || historyInputsOrNull->DepthHeight != input.Height ||
            historyInputsOrNull->Depth.GetSize() != expectedPixels)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error =
                QStringLiteral("Extent mismatch: declared depth (%1 × %2) does not match frozen input (%3 × %4).")
                    .arg(historyInputsOrNull->DepthWidth)
                    .arg(historyInputsOrNull->DepthHeight)
                    .arg(input.Width)
                    .arg(input.Height);
            validation.RepairGuidance = QStringLiteral("Provide depth at %1 × %2 matching the frozen input.")
                                            .arg(input.Width)
                                            .arg(input.Height);
            return validation;
        }
        if (math::IsFinite(spec.TemporalBlendAlpha) == false ||
            spec.TemporalBlendAlpha < MINIMUM_TEMPORAL_BLEND_ALPHA ||
            spec.TemporalBlendAlpha > MAXIMUM_TEMPORAL_BLEND_ALPHA)
        {
            validation.RejectionStatus = ReconstructionRouteStatus::Rejected;
            validation.Error = QStringLiteral("Temporal blend alpha (%1) must be in [%2, %3].")
                                   .arg(static_cast<float64>(spec.TemporalBlendAlpha))
                                   .arg(static_cast<float64>(MINIMUM_TEMPORAL_BLEND_ALPHA))
                                   .arg(static_cast<float64>(MAXIMUM_TEMPORAL_BLEND_ALPHA));
            validation.RepairGuidance = QStringLiteral("Choose a temporal blend weight between 0.01 and 1.00.");
            return validation;
        }
    }

    validation.IsAdmitted = true;
    return validation;
}

void ExecuteRawPassthroughRoute(const FrozenRawBuffer& input,
                                const ReconstructionRouteSpec& spec,
                                ReconstructionRouteResult& outResult)
{
    ReconstructionRouteResult result;
    result.Spec = spec;
    result.ConversionOrder = DescribeRouteConversionOrder(spec, input.Space, input.DisplayTransform);
    result.IsFiltered = false;
    result.IsReferenceTransportEvidence = false;
    result.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_RAW);
    result.Cost.FilterScratchAccounting = QString::fromLatin1(SCRATCH_ACCOUNTING_NONE);

    const ReconstructionRouteValidation validation = ValidateReconstructionRoute(input, spec, true, nullptr);
    if (validation.IsAdmitted == false)
    {
        result.Status = validation.RejectionStatus;
        result.Error = validation.Error;
        result.RepairGuidance = validation.RepairGuidance;
        outResult = Move(result);
        return;
    }

    const uint64 prepareStartTicks = time::NowTicks();
    result.SourceSha256Before = ComputeFrozenRawBufferSha256(input);
    const usize pixelCount = static_cast<usize>(input.Width) * static_cast<usize>(input.Height);
    if (input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        if (result.LinearOutput.TryResize(pixelCount) == false)
        {
            result.Status = ReconstructionRouteStatus::Failed;
            result.Error = QStringLiteral("Could not allocate output buffer for raw passthrough.");
            outResult = Move(result);
            return;
        }
    }
    const uint64 executeStartTicks = time::NowTicks();
    result.Cost.PrepareMilliseconds =
        executeStartTicks >= prepareStartTicks
            ? static_cast<float64>(executeStartTicks - prepareStartTicks) / NANOSECONDS_PER_MILLISECOND
            : 0.0;

    if (input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        for (usize index = 0; index < pixelCount; ++index)
        {
            result.LinearOutput[index] = input.LinearPixels[index].Mean;
        }
        result.DisplayOutput = input.DisplayImage;
        QString comparisonError;
        result.HasDeltaVsInput = CompareGraphCaptures({input.LinearPixels.GetData(), input.LinearPixels.GetSize()},
                                                      input.TargetSamples,
                                                      false,
                                                      {input.LinearPixels.GetData(), input.LinearPixels.GetSize()},
                                                      input.Width,
                                                      input.Height,
                                                      input.DisplayTransform,
                                                      result.DeltaVsInput,
                                                      result.ResidualImage,
                                                      comparisonError);
        result.Cost.HostWorkingBytes = static_cast<uint64>(pixelCount) * static_cast<uint64>(sizeof(math::Vector3)) +
                                       static_cast<uint64>(result.DisplayOutput.sizeInBytes()) +
                                       static_cast<uint64>(result.ResidualImage.sizeInBytes());
    }
    else
    {
        result.DisplayOutput = input.DisplayImage;
        QString comparisonError;
        result.HasDeltaVsInput = CompareDisplayImages(input.DisplayImage,
                                                      result.DisplayOutput,
                                                      {},
                                                      result.DeltaVsInput,
                                                      result.ResidualImage,
                                                      comparisonError);
        result.Cost.HostWorkingBytes = static_cast<uint64>(result.DisplayOutput.sizeInBytes()) +
                                       static_cast<uint64>(result.ResidualImage.sizeInBytes());
    }

    const uint64 endTicks = time::NowTicks();
    result.Cost.ExecuteMilliseconds =
        endTicks >= executeStartTicks ? static_cast<float64>(endTicks - executeStartTicks) / NANOSECONDS_PER_MILLISECOND
                                      : 0.0;
    result.Cost.TotalProcessingMilliseconds = result.Cost.PrepareMilliseconds + result.Cost.ExecuteMilliseconds;
    result.SourceSha256After = ComputeFrozenRawBufferSha256(input);
    result.IsSourceIntegrityVerified =
        result.SourceSha256Before.isEmpty() == false && result.SourceSha256Before == result.SourceSha256After;
    result.Status = ReconstructionRouteStatus::Completed;
    outResult = Move(result);
}

void ExecuteTemporalHistoryRoute(const FrozenRawBuffer& input,
                                 const ReconstructionRouteSpec& spec,
                                 const TemporalHistoryInputs* historyInputsOrNull,
                                 TemporalHistoryState& inoutHistoryState,
                                 ReconstructionRouteResult& outResult)
{
    ReconstructionRouteResult result;
    result.Spec = spec;
    result.ConversionOrder = DescribeRouteConversionOrder(spec, input.Space, input.DisplayTransform);
    result.IsFiltered = true;
    result.IsReferenceTransportEvidence = false;
    result.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
    result.Cost.FilterScratchAccounting = QString::fromLatin1(SCRATCH_ACCOUNTING_NONE);

    const ReconstructionRouteValidation validation =
        ValidateReconstructionRoute(input, spec, true, historyInputsOrNull);
    if (validation.IsAdmitted == false)
    {
        result.Status = validation.RejectionStatus;
        result.Error = validation.Error;
        result.RepairGuidance = validation.RepairGuidance;
        result.AccumulatedHistoryFrames = inoutHistoryState.AccumulatedFrames;
        result.HistoryResetCount = inoutHistoryState.ResetCount;
        result.LastHistoryResetReason = inoutHistoryState.LastResetReason;
        result.Cost.HistoryStateBytes = inoutHistoryState.HistoryStateBytes;
        outResult = Move(result);
        return;
    }

    const uint64 prepareStartTicks = time::NowTicks();
    result.SourceSha256Before = ComputeFrozenRawBufferSha256(input);
    const usize pixelCount = static_cast<usize>(input.Width) * static_cast<usize>(input.Height);

    ReconstructionHistoryResetReason resetReason = ReconstructionHistoryResetReason::None;
    const bool hasValidHistory =
        inoutHistoryState.AccumulatedFrames > 0 &&
        inoutHistoryState.PreviousLinear.GetSize() ==
            static_cast<usize>(inoutHistoryState.Width) * static_cast<usize>(inoutHistoryState.Height) &&
        inoutHistoryState.PreviousDepth.GetSize() == inoutHistoryState.PreviousLinear.GetSize();
    if (hasValidHistory == false)
    {
        resetReason = ReconstructionHistoryResetReason::InitialFrame;
    }
    else if (historyInputsOrNull->IsCameraCut == true)
    {
        resetReason = ReconstructionHistoryResetReason::CameraCut;
    }
    else if (inoutHistoryState.Width != input.Width || inoutHistoryState.Height != input.Height)
    {
        resetReason = ReconstructionHistoryResetReason::ExtentResize;
    }
    else if (inoutHistoryState.Space != input.Space)
    {
        resetReason = ReconstructionHistoryResetReason::SpaceChanged;
    }

    if (resetReason != ReconstructionHistoryResetReason::None)
    {
        inoutHistoryState.Reset(resetReason);
    }

    Array<math::Vector3> outputPixels;
    Array<math::Vector3> nextHistoryLinear;
    Array<float32> nextHistoryDepth;
    if (outputPixels.TryResize(pixelCount) == false || nextHistoryLinear.TryResize(pixelCount) == false ||
        nextHistoryDepth.TryResize(pixelCount) == false)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Could not allocate temporal history working buffers.");
        outResult = Move(result);
        return;
    }

    const uint64 executeStartTicks = time::NowTicks();
    const float32 alpha =
        math::Clamp(spec.TemporalBlendAlpha, MINIMUM_TEMPORAL_BLEND_ALPHA, MAXIMUM_TEMPORAL_BLEND_ALPHA);
    const bool shouldBlend = resetReason == ReconstructionHistoryResetReason::None;
    for (uint32 y = 0; y < input.Height; ++y)
    {
        for (uint32 x = 0; x < input.Width; ++x)
        {
            const usize index = static_cast<usize>(y) * static_cast<usize>(input.Width) + static_cast<usize>(x);
            const math::Vector3 current = input.LinearPixels[index].Mean;
            const float32 currentDepth = historyInputsOrNull->Depth[index];
            math::Vector3 blended = current;
            if (shouldBlend == true)
            {
                const math::Vector2 motion = historyInputsOrNull->MotionVectors[index];
                const float32 previousXFloat = static_cast<float32>(x) + motion.X;
                const float32 previousYFloat = static_cast<float32>(y) + motion.Y;
                const int32 previousX = static_cast<int32>(math::Floor(static_cast<float64>(previousXFloat) + 0.5));
                const int32 previousY = static_cast<int32>(math::Floor(static_cast<float64>(previousYFloat) + 0.5));
                if (previousX >= 0 && previousX < static_cast<int32>(input.Width) && previousY >= 0 &&
                    previousY < static_cast<int32>(input.Height))
                {
                    const usize previousIndex =
                        static_cast<usize>(previousY) * static_cast<usize>(input.Width) + static_cast<usize>(previousX);
                    const float32 previousDepth = inoutHistoryState.PreviousDepth[previousIndex];
                    const float32 depthScale = math::Max(math::Abs(currentDepth), 1.0F);
                    const float32 relativeDepthError = math::Abs(currentDepth - previousDepth) / depthScale;
                    if (math::IsFinite(currentDepth) == true && math::IsFinite(previousDepth) == true &&
                        relativeDepthError <= TEMPORAL_DEPTH_DISCONTINUITY_THRESHOLD)
                    {
                        const math::Vector3 historyColor = inoutHistoryState.PreviousLinear[previousIndex];
                        blended = historyColor * (1.0F - alpha) + current * alpha;
                    }
                }
            }
            outputPixels[index] = blended;
            nextHistoryLinear[index] = blended;
            nextHistoryDepth[index] = currentDepth;
        }
    }

    inoutHistoryState.Width = input.Width;
    inoutHistoryState.Height = input.Height;
    inoutHistoryState.Space = input.Space;
    inoutHistoryState.AccumulatedFrames = shouldBlend == true ? inoutHistoryState.AccumulatedFrames + 1 : 1;
    inoutHistoryState.PreviousLinear = Move(nextHistoryLinear);
    inoutHistoryState.PreviousDepth = Move(nextHistoryDepth);
    inoutHistoryState.HistoryStateBytes =
        static_cast<uint64>(pixelCount) * static_cast<uint64>(sizeof(math::Vector3) + sizeof(float32));

    const uint64 endTicks = time::NowTicks();
    ReconstructionRouteCost cost;
    cost.PrepareMilliseconds =
        executeStartTicks >= prepareStartTicks
            ? static_cast<float64>(executeStartTicks - prepareStartTicks) / NANOSECONDS_PER_MILLISECOND
            : 0.0;
    cost.ExecuteMilliseconds = endTicks >= executeStartTicks
                                   ? static_cast<float64>(endTicks - executeStartTicks) / NANOSECONDS_PER_MILLISECOND
                                   : 0.0;
    cost.TotalProcessingMilliseconds = cost.PrepareMilliseconds + cost.ExecuteMilliseconds;
    cost.HistoryStateBytes = inoutHistoryState.HistoryStateBytes;
    cost.FilterScratchAccounting = QString::fromLatin1(SCRATCH_ACCOUNTING_NONE);

    if (FinalizeFilteredLinearRoute(input,
                                    spec,
                                    result.SourceSha256Before,
                                    {outputPixels.GetData(), outputPixels.GetSize()},
                                    cost,
                                    outResult) == false)
    {
        return;
    }
    outResult.AccumulatedHistoryFrames = inoutHistoryState.AccumulatedFrames;
    outResult.HistoryResetCount = inoutHistoryState.ResetCount;
    outResult.LastHistoryResetReason = inoutHistoryState.LastResetReason;
}

bool FinalizeFilteredLinearRoute(const FrozenRawBuffer& input,
                                 const ReconstructionRouteSpec& spec,
                                 const QString& sourceSha256Before,
                                 BorrowedView<const math::Vector3> linearOutput,
                                 const ReconstructionRouteCost& cost,
                                 ReconstructionRouteResult& outResult)
{
    ReconstructionRouteResult result;
    result.Spec = spec;
    result.ConversionOrder = DescribeRouteConversionOrder(spec, input.Space, input.DisplayTransform);
    result.IsFiltered = true;
    result.IsReferenceTransportEvidence = false;
    result.EvidenceRole = QString::fromLatin1(EVIDENCE_ROLE_FILTERED);
    result.SourceSha256Before = sourceSha256Before;
    result.Cost = cost;

    const usize pixelCount = static_cast<usize>(input.Width) * static_cast<usize>(input.Height);
    if (input.IsValid() == false || input.Space != ReconstructionColorSpace::LinearRadiance ||
        linearOutput.GetSize() != pixelCount)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Filtered output extent does not match the frozen linear buffer.");
        outResult = Move(result);
        return false;
    }

    if (result.LinearOutput.TryResize(pixelCount) == false)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Could not allocate host memory for the reconstructed output.");
        outResult = Move(result);
        return false;
    }
    Array<renderer::RenderGraphCapturePixel> candidatePixels;
    if (candidatePixels.TryResize(pixelCount) == false)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Could not allocate comparison buffer for the reconstructed output.");
        outResult = Move(result);
        return false;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        result.LinearOutput[index] = linearOutput[index];
        candidatePixels[index].Mean = linearOutput[index];
        candidatePixels[index].Samples = input.LinearPixels[index].Samples;
    }

    result.DisplayOutput = RenderLinearRgbToDisplayImage({result.LinearOutput.GetData(), result.LinearOutput.GetSize()},
                                                         input.Width,
                                                         input.Height,
                                                         input.DisplayTransform);
    if (result.DisplayOutput.isNull() == true)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Could not display-encode the reconstructed output.");
        outResult = Move(result);
        return false;
    }

    QString comparisonError;
    result.HasDeltaVsInput = CompareGraphCaptures({input.LinearPixels.GetData(), input.LinearPixels.GetSize()},
                                                  input.TargetSamples,
                                                  false,
                                                  {candidatePixels.GetData(), candidatePixels.GetSize()},
                                                  input.Width,
                                                  input.Height,
                                                  input.DisplayTransform,
                                                  result.DeltaVsInput,
                                                  result.ResidualImage,
                                                  comparisonError);
    const uint64 hostBytes = static_cast<uint64>(pixelCount) * static_cast<uint64>(sizeof(math::Vector3)) +
                             static_cast<uint64>(result.DisplayOutput.sizeInBytes()) +
                             static_cast<uint64>(result.ResidualImage.sizeInBytes());
    result.Cost.HostWorkingBytes = math::Max(result.Cost.HostWorkingBytes, hostBytes);
    result.Cost.TotalProcessingMilliseconds = result.Cost.PrepareMilliseconds + result.Cost.ExecuteMilliseconds;

    result.SourceSha256After = ComputeFrozenRawBufferSha256(input);
    result.IsSourceIntegrityVerified =
        result.SourceSha256Before.isEmpty() == false && result.SourceSha256Before == result.SourceSha256After;
    if (result.IsSourceIntegrityVerified == false)
    {
        result.Status = ReconstructionRouteStatus::Failed;
        result.Error = QStringLiteral("Frozen raw input integrity check failed: source SHA-256 changed.");
        outResult = Move(result);
        return false;
    }

    result.Status = ReconstructionRouteStatus::Completed;
    outResult = Move(result);
    return true;
}

bool ComputeCrossRouteComparison(const FrozenRawBuffer& input,
                                 const ReconstructionRouteResult& routeA,
                                 const ReconstructionRouteResult& routeB,
                                 ReferenceComparison& outComparison,
                                 QImage& outDifference,
                                 QString& outError)
{
    if (input.IsValid() == false || routeA.Status != ReconstructionRouteStatus::Completed ||
        routeB.Status != ReconstructionRouteStatus::Completed)
    {
        outError = QStringLiteral("Both reconstruction routes must complete before computing a cross-route delta.");
        return false;
    }
    if (input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        const usize pixelCount = static_cast<usize>(input.Width) * static_cast<usize>(input.Height);
        if (routeA.LinearOutput.GetSize() != pixelCount || routeB.LinearOutput.GetSize() != pixelCount)
        {
            outError = QStringLiteral("Route linear outputs do not match the frozen input extent.");
            return false;
        }
        Array<renderer::RenderGraphCapturePixel> pixelsA;
        Array<renderer::RenderGraphCapturePixel> pixelsB;
        if (pixelsA.TryResize(pixelCount) == false || pixelsB.TryResize(pixelCount) == false)
        {
            outError = QStringLiteral("Could not allocate cross-route comparison buffers.");
            return false;
        }
        for (usize index = 0; index < pixelCount; ++index)
        {
            pixelsA[index].Mean = routeA.LinearOutput[index];
            pixelsA[index].Samples = input.LinearPixels[index].Samples;
            pixelsB[index].Mean = routeB.LinearOutput[index];
            pixelsB[index].Samples = input.LinearPixels[index].Samples;
        }
        return CompareGraphCaptures({pixelsA.GetData(), pixelsA.GetSize()},
                                    input.TargetSamples,
                                    false,
                                    {pixelsB.GetData(), pixelsB.GetSize()},
                                    input.Width,
                                    input.Height,
                                    input.DisplayTransform,
                                    outComparison,
                                    outDifference,
                                    outError);
    }
    return CompareDisplayImages(routeA.DisplayOutput, routeB.DisplayOutput, {}, outComparison, outDifference, outError);
}

ReconstructionPixelInspection InspectReconstructionPixel(const FrozenRawBuffer& input,
                                                         const ReconstructionRouteResult& routeA,
                                                         const ReconstructionRouteResult& routeB,
                                                         uint32 x,
                                                         uint32 y)
{
    ReconstructionPixelInspection inspection;
    if (input.IsValid() == false || x >= input.Width || y >= input.Height)
    {
        return inspection;
    }
    inspection.IsValid = true;
    inspection.X = x;
    inspection.Y = y;
    inspection.Space = input.Space;

    const usize index = static_cast<usize>(y) * static_cast<usize>(input.Width) + static_cast<usize>(x);
    if (input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        const renderer::RenderGraphCapturePixel& pixel = input.LinearPixels[index];
        inspection.Samples = pixel.Samples;
        inspection.InputLinear = pixel.Mean;
        inspection.InputLuminance = ComputeLuminance(pixel.Mean);
        inspection.InputDisplay = input.DisplayImage.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
    }
    else
    {
        inspection.Samples = 1;
        inspection.InputDisplay = input.DisplayImage.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
        inspection.InputLinear = {static_cast<float32>(inspection.InputDisplay.redF()),
                                  static_cast<float32>(inspection.InputDisplay.greenF()),
                                  static_cast<float32>(inspection.InputDisplay.blueF())};
        inspection.InputLuminance = ComputeLuminance(inspection.InputLinear);
    }

    inspection.RouteA = InspectRoutePixel(input, routeA, x, y, inspection.InputLinear, inspection.InputDisplay);
    inspection.RouteB = InspectRoutePixel(input, routeB, x, y, inspection.InputLinear, inspection.InputDisplay);
    if (inspection.RouteA.HasOutput == true && inspection.RouteB.HasOutput == true)
    {
        inspection.HasCrossRouteDelta = true;
        inspection.CrossRouteLinearDelta = inspection.RouteB.OutputLinear - inspection.RouteA.OutputLinear;
        inspection.CrossRouteMaximumAbsolute = math::Max(
            math::Abs(inspection.CrossRouteLinearDelta.X),
            math::Max(math::Abs(inspection.CrossRouteLinearDelta.Y), math::Abs(inspection.CrossRouteLinearDelta.Z)));
    }
    return inspection;
}

QString DescribeReconstructionPixelInspection(const ReconstructionPixelInspection& inspection,
                                              const QString& routeALabel,
                                              const QString& routeBLabel)
{
    if (inspection.IsValid == false)
    {
        return QStringLiteral("No pixel selected. Freeze a raw buffer, then click any image or use X/Y controls.");
    }
    const QString spaceTag = inspection.Space == ReconstructionColorSpace::LinearRadiance
                                 ? QStringLiteral("linear RGB")
                                 : QStringLiteral("sRGB [0,1]");
    const auto formatVector = [](math::Vector3 value) {
        return QStringLiteral("(%1, %2, %3)")
            .arg(static_cast<float64>(value.X), 0, 'f', METRIC_DECIMALS)
            .arg(static_cast<float64>(value.Y), 0, 'f', METRIC_DECIMALS)
            .arg(static_cast<float64>(value.Z), 0, 'f', METRIC_DECIMALS);
    };
    const auto formatColor = [](const QColor& color) {
        return QStringLiteral("sRGB(%1, %2, %3)").arg(color.red()).arg(color.green()).arg(color.blue());
    };

    QStringList lines;
    lines.append(QStringLiteral("Pixel (%1, %2) · %3 spp · Input [%4]: %5  Y=%6  %7")
                     .arg(inspection.X)
                     .arg(inspection.Y)
                     .arg(inspection.Samples)
                     .arg(spaceTag, formatVector(inspection.InputLinear))
                     .arg(static_cast<float64>(inspection.InputLuminance), 0, 'f', METRIC_DECIMALS)
                     .arg(formatColor(inspection.InputDisplay)));

    if (inspection.RouteA.HasOutput == true)
    {
        lines.append(
            QStringLiteral("Route A (%1): %2  %3 · Residual (A−Input): Δ=%4  max|Δ|=%5")
                .arg(routeALabel,
                     formatVector(inspection.RouteA.OutputLinear),
                     formatColor(inspection.RouteA.OutputDisplay),
                     formatVector(inspection.RouteA.ResidualLinear))
                .arg(static_cast<float64>(inspection.RouteA.ResidualMaximumAbsolute), 0, 'f', METRIC_DECIMALS));
    }
    else
    {
        lines.append(QStringLiteral("Route A (%1): unavailable / not completed").arg(routeALabel));
    }

    if (inspection.RouteB.HasOutput == true)
    {
        lines.append(
            QStringLiteral("Route B (%1): %2  %3 · Residual (B−Input): Δ=%4  max|Δ|=%5")
                .arg(routeBLabel,
                     formatVector(inspection.RouteB.OutputLinear),
                     formatColor(inspection.RouteB.OutputDisplay),
                     formatVector(inspection.RouteB.ResidualLinear))
                .arg(static_cast<float64>(inspection.RouteB.ResidualMaximumAbsolute), 0, 'f', METRIC_DECIMALS));
    }
    else
    {
        lines.append(QStringLiteral("Route B (%1): unavailable / not completed").arg(routeBLabel));
    }

    if (inspection.HasCrossRouteDelta == true)
    {
        lines.append(QStringLiteral("Route B − Route A: Δ=%1  max|Δ|=%2")
                         .arg(formatVector(inspection.CrossRouteLinearDelta))
                         .arg(static_cast<float64>(inspection.CrossRouteMaximumAbsolute), 0, 'f', METRIC_DECIMALS));
    }
    return lines.join(QLatin1Char('\n'));
}

bool SaveReconstructionChain(const QString& directoryPath,
                             QString& outManifestPath,
                             const ReconstructionChainSnapshot& snapshot,
                             QString& outError)
{
    if (snapshot.Input.IsValid() == false)
    {
        outError = QStringLiteral("There is no frozen raw buffer to save.");
        return false;
    }
    QDir directory(directoryPath);
    if (directory.exists() == false && directory.mkpath(QStringLiteral(".")) == false)
    {
        outError = QStringLiteral("Could not create processing chain directory %1.").arg(directoryPath);
        return false;
    }

    QJsonObject inputJson;
    inputJson.insert(QStringLiteral("sourceKind"), GetReconstructionSourceKindName(snapshot.Input.SourceKind));
    inputJson.insert(QStringLiteral("sourceLabel"), snapshot.Input.SourceLabel);
    inputJson.insert(QStringLiteral("sourcePath"), snapshot.Input.SourcePath);
    inputJson.insert(QStringLiteral("inputSha256"), snapshot.Input.InputSha256);
    inputJson.insert(QStringLiteral("packageIdentityHex"), snapshot.Input.PackageIdentityHex);
    inputJson.insert(QStringLiteral("sceneIdentityHex"), snapshot.Input.SceneIdentityHex);
    inputJson.insert(QStringLiteral("width"), static_cast<qint64>(snapshot.Input.Width));
    inputJson.insert(QStringLiteral("height"), static_cast<qint64>(snapshot.Input.Height));
    inputJson.insert(QStringLiteral("minimumSamples"), static_cast<qint64>(snapshot.Input.MinimumSamples));
    inputJson.insert(QStringLiteral("maximumSamples"), static_cast<qint64>(snapshot.Input.MaximumSamples));
    inputJson.insert(QStringLiteral("targetSamples"), static_cast<qint64>(snapshot.Input.TargetSamples));
    inputJson.insert(QStringLiteral("sampledPixels"), static_cast<qint64>(snapshot.Input.SampledPixels));
    inputJson.insert(QStringLiteral("nonFinitePixels"), static_cast<qint64>(snapshot.Input.NonFinitePixels));
    inputJson.insert(QStringLiteral("space"), GetReconstructionColorSpaceName(snapshot.Input.Space));
    inputJson.insert(QStringLiteral("conversionOrder"), snapshot.Input.ConversionOrder);
    inputJson.insert(QStringLiteral("sourceRawBytes"), static_cast<qint64>(snapshot.Input.SourceRawBytes));
    inputJson.insert(QStringLiteral("freezeMs"), snapshot.Input.FreezeMilliseconds);

    QJsonObject displayJson;
    displayJson.insert(QStringLiteral("exposure"), static_cast<float64>(snapshot.Input.DisplayTransform.Exposure));
    displayJson.insert(QStringLiteral("toneCurve"), DescribeToneCurve(snapshot.Input.DisplayTransform.Curve));
    inputJson.insert(QStringLiteral("displayTransform"), displayJson);

    const QString inputDisplayName = QStringLiteral("frozen_input_display.png");
    if (WritePngAtomically(directory.filePath(inputDisplayName), snapshot.Input.DisplayImage, outError) == false)
    {
        return false;
    }
    inputJson.insert(QStringLiteral("displayPng"), inputDisplayName);

    if (snapshot.Input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        const QString inputLinearName = QStringLiteral("frozen_input_linear.lurecon.bin");
        if (WriteLinearBufferFile(directory.filePath(inputLinearName),
                                  snapshot.Input.Width,
                                  snapshot.Input.Height,
                                  {snapshot.Input.LinearPixels.GetData(), snapshot.Input.LinearPixels.GetSize()},
                                  outError) == false)
        {
            return false;
        }
        inputJson.insert(QStringLiteral("linearBuffer"), inputLinearName);
    }

    QJsonObject routeAJson;
    if (SaveRouteArtifactsAndJson(directory,
                                  QStringLiteral("route_a"),
                                  snapshot.Input,
                                  snapshot.RouteA,
                                  routeAJson,
                                  outError) == false)
    {
        return false;
    }
    QJsonObject routeBJson;
    if (SaveRouteArtifactsAndJson(directory,
                                  QStringLiteral("route_b"),
                                  snapshot.Input,
                                  snapshot.RouteB,
                                  routeBJson,
                                  outError) == false)
    {
        return false;
    }

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), RECONSTRUCTION_CHAIN_SCHEMA_VERSION);
    root.insert(QStringLiteral("kind"), QStringLiteral("ludus_reconstruction_chain"));
    root.insert(QStringLiteral("isReferenceTransportEvidence"), false);
    root.insert(QStringLiteral("referenceTransportNotice"),
                QStringLiteral("Filtered reconstruction outputs cannot establish reference transport parity."));
    root.insert(QStringLiteral("frozenInput"), inputJson);
    QJsonArray routes;
    routes.append(routeAJson);
    routes.append(routeBJson);
    root.insert(QStringLiteral("routes"), routes);

    if (snapshot.HasCrossRouteComparison == true)
    {
        QJsonObject crossJson;
        crossJson.insert(QStringLiteral("comparison"), MakeReferenceComparisonJson(snapshot.CrossRouteComparison));
        if (snapshot.CrossRouteDifference.isNull() == false)
        {
            const QString crossName = QStringLiteral("cross_route_difference.png");
            if (WritePngAtomically(directory.filePath(crossName), snapshot.CrossRouteDifference, outError) == false)
            {
                return false;
            }
            crossJson.insert(QStringLiteral("differencePng"), crossName);
        }
        root.insert(QStringLiteral("crossRouteComparison"), crossJson);
    }

    QJsonObject selectionJson;
    selectionJson.insert(QStringLiteral("x"), static_cast<qint64>(snapshot.SelectedPixelX));
    selectionJson.insert(QStringLiteral("y"), static_cast<qint64>(snapshot.SelectedPixelY));
    root.insert(QStringLiteral("selectedPixel"), selectionJson);
    root.insert(QStringLiteral("environment"), snapshot.EnvironmentProvenance);

    const QString manifestPath = directory.filePath(QStringLiteral("reconstruction_chain.lurecon.json"));
    QSaveFile file(manifestPath);
    const QByteArray jsonBytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.open(QIODevice::WriteOnly) == false || file.write(jsonBytes) != jsonBytes.size() || file.commit() == false)
    {
        outError = QStringLiteral("Could not write %1: %2.").arg(manifestPath, file.errorString());
        return false;
    }
    outManifestPath = manifestPath;
    return true;
}

bool LoadReconstructionChain(const QString& manifestPath, ReconstructionChainSnapshot& outSnapshot, QString& outError)
{
    QFile file(manifestPath);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open processing chain %1: %2.").arg(manifestPath, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(MAXIMUM_RECONSTRUCTION_CHAIN_BYTES + 1);
    if (bytes.size() > MAXIMUM_RECONSTRUCTION_CHAIN_BYTES)
    {
        outError = QStringLiteral("Processing chain %1 exceeds the maximum admitted manifest size.").arg(manifestPath);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outError =
            QStringLiteral("Could not parse processing chain %1: %2.").arg(manifestPath, parseError.errorString());
        return false;
    }
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("schemaVersion")).toInt(0) != RECONSTRUCTION_CHAIN_SCHEMA_VERSION ||
        root.value(QStringLiteral("kind")).toString() != QStringLiteral("ludus_reconstruction_chain"))
    {
        outError = QStringLiteral("Processing chain %1 has an unsupported schema version or kind.").arg(manifestPath);
        return false;
    }

    const QDir directory = QFileInfo(manifestPath).absoluteDir();
    const QJsonObject inputJson = root.value(QStringLiteral("frozenInput")).toObject();
    ReconstructionChainSnapshot snapshot;
    snapshot.SavedDirectory = directory.absolutePath();

    if (TryParseReconstructionSourceKind(inputJson.value(QStringLiteral("sourceKind")).toString(),
                                         snapshot.Input.SourceKind) == false ||
        TryParseReconstructionColorSpace(inputJson.value(QStringLiteral("space")).toString(), snapshot.Input.Space) ==
            false)
    {
        outError = QStringLiteral("Processing chain %1 has invalid frozen input metadata.").arg(manifestPath);
        return false;
    }
    snapshot.Input.SourceLabel = inputJson.value(QStringLiteral("sourceLabel")).toString();
    snapshot.Input.SourcePath = inputJson.value(QStringLiteral("sourcePath")).toString();
    snapshot.Input.InputSha256 = inputJson.value(QStringLiteral("inputSha256")).toString();
    snapshot.Input.PackageIdentityHex = inputJson.value(QStringLiteral("packageIdentityHex")).toString();
    snapshot.Input.SceneIdentityHex = inputJson.value(QStringLiteral("sceneIdentityHex")).toString();
    snapshot.Input.Width = static_cast<uint32>(inputJson.value(QStringLiteral("width")).toInteger(0));
    snapshot.Input.Height = static_cast<uint32>(inputJson.value(QStringLiteral("height")).toInteger(0));
    snapshot.Input.MinimumSamples = static_cast<uint32>(inputJson.value(QStringLiteral("minimumSamples")).toInteger(0));
    snapshot.Input.MaximumSamples = static_cast<uint32>(inputJson.value(QStringLiteral("maximumSamples")).toInteger(0));
    snapshot.Input.TargetSamples = static_cast<uint32>(inputJson.value(QStringLiteral("targetSamples")).toInteger(0));
    snapshot.Input.SampledPixels = static_cast<uint64>(inputJson.value(QStringLiteral("sampledPixels")).toInteger(0));
    snapshot.Input.NonFinitePixels =
        static_cast<uint64>(inputJson.value(QStringLiteral("nonFinitePixels")).toInteger(0));
    snapshot.Input.ConversionOrder = inputJson.value(QStringLiteral("conversionOrder")).toString();
    snapshot.Input.SourceRawBytes = static_cast<uint64>(inputJson.value(QStringLiteral("sourceRawBytes")).toInteger(0));
    snapshot.Input.FreezeMilliseconds = inputJson.value(QStringLiteral("freezeMs")).toDouble(0.0);

    const QJsonObject displayJson = inputJson.value(QStringLiteral("displayTransform")).toObject();
    snapshot.Input.DisplayTransform.Exposure =
        static_cast<float32>(displayJson.value(QStringLiteral("exposure")).toDouble(1.0));
    renderer::ToneCurve curve = VIEWPORT_TONE_CURVE;
    if (TryParseToneCurve(displayJson.value(QStringLiteral("toneCurve")).toString(), curve) == true)
    {
        snapshot.Input.DisplayTransform.Curve = curve;
    }

    const QString inputDisplayName = inputJson.value(QStringLiteral("displayPng")).toString();
    snapshot.Input.DisplayImage = QImage(directory.filePath(inputDisplayName));
    if (snapshot.Input.DisplayImage.isNull() == true)
    {
        outError =
            QStringLiteral("Could not load frozen display preview %1.").arg(directory.filePath(inputDisplayName));
        return false;
    }

    if (snapshot.Input.Space == ReconstructionColorSpace::LinearRadiance)
    {
        const QString inputLinearName = inputJson.value(QStringLiteral("linearBuffer")).toString();
        QSize loadedExtent;
        if (ReadLinearBufferFile(directory.filePath(inputLinearName),
                                 loadedExtent,
                                 snapshot.Input.LinearPixels,
                                 outError) == false)
        {
            return false;
        }
        if (loadedExtent.width() != static_cast<int32>(snapshot.Input.Width) ||
            loadedExtent.height() != static_cast<int32>(snapshot.Input.Height))
        {
            outError = QStringLiteral("Frozen linear buffer extent (%1 × %2) does not match manifest (%3 × %4).")
                           .arg(loadedExtent.width())
                           .arg(loadedExtent.height())
                           .arg(snapshot.Input.Width)
                           .arg(snapshot.Input.Height);
            return false;
        }
    }

    const QString verifiedSha256 = ComputeFrozenRawBufferSha256(snapshot.Input);
    if (snapshot.Input.InputSha256.isEmpty() == true || verifiedSha256 != snapshot.Input.InputSha256)
    {
        outError = QStringLiteral("Frozen raw input SHA-256 mismatch on reopen (expected %1, computed %2).")
                       .arg(snapshot.Input.InputSha256, verifiedSha256);
        return false;
    }

    const QJsonArray routes = root.value(QStringLiteral("routes")).toArray();
    if (routes.size() < 2)
    {
        outError = QStringLiteral("Processing chain %1 must contain two reconstruction routes.").arg(manifestPath);
        return false;
    }
    if (LoadRouteArtifactsAndJson(directory, routes.at(0).toObject(), snapshot.Input, snapshot.RouteA, outError) ==
            false ||
        LoadRouteArtifactsAndJson(directory, routes.at(1).toObject(), snapshot.Input, snapshot.RouteB, outError) ==
            false)
    {
        return false;
    }

    const QJsonObject crossJson = root.value(QStringLiteral("crossRouteComparison")).toObject();
    if (crossJson.isEmpty() == false)
    {
        snapshot.HasCrossRouteComparison =
            ParseReferenceComparisonJson(crossJson.value(QStringLiteral("comparison")).toObject(),
                                         snapshot.CrossRouteComparison);
        const QString crossName = crossJson.value(QStringLiteral("differencePng")).toString();
        if (crossName.isEmpty() == false)
        {
            snapshot.CrossRouteDifference = QImage(directory.filePath(crossName));
        }
    }

    const QJsonObject selectionJson = root.value(QStringLiteral("selectedPixel")).toObject();
    const uint32 selectedX = static_cast<uint32>(selectionJson.value(QStringLiteral("x")).toInteger(0));
    const uint32 selectedY = static_cast<uint32>(selectionJson.value(QStringLiteral("y")).toInteger(0));
    snapshot.SelectedPixelX = snapshot.Input.Width > 0 ? math::Min(selectedX, snapshot.Input.Width - 1) : 0;
    snapshot.SelectedPixelY = snapshot.Input.Height > 0 ? math::Min(selectedY, snapshot.Input.Height - 1) : 0;
    snapshot.EnvironmentProvenance = root.value(QStringLiteral("environment")).toObject();

    outSnapshot = Move(snapshot);
    return true;
}
} // namespace ludus::editor
