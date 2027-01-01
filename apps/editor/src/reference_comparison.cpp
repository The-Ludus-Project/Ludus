#include "internal/reference_comparison.h"

#include "internal/texture_inspection.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QColor>
#include <QJsonObject>
#include <QString>

// The relative mean squared error, squared error over squared reference plus 0.01, follows
// Fabrice Rousselle, Claude Knaus and Matthias Zwicker, "Adaptive Sampling and Reconstruction
// using Greedy Error Minimization", ACM Transactions on Graphics 30(6) (SIGGRAPH Asia 2011),
// where it measures rendering error without letting dark pixels dominate. The other statistics
// are the ordinary image-difference measures.
namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;
constexpr usize RGB_CHANNELS = 3;
constexpr float32 LUMINANCE_RED = 0.2126F;
constexpr float32 LUMINANCE_GREEN = 0.7152F;
constexpr float32 LUMINANCE_BLUE = 0.0722F;
/// Full-scale colours of the difference image, both at CIELAB lightness 69.
constexpr QRgb BRIGHTER_COLOUR = 0xFFFF8C00;
constexpr QRgb DARKER_COLOUR = 0xFF00B4FF;
/// Grey level marking pixels without a committed reference sample.
constexpr int32 UNCOMPARED_GREY = 64;
/// Decibels per decade of power ratio, and the base of that decade.
constexpr float64 DECIBELS_PER_DECADE = 10;
constexpr float64 DECADE_BASE = 10;

using RgbValue = StaticArray<float32, RGB_CHANNELS>;

float32 ComputeLuminance(const RgbValue& value) noexcept
{
    return value[0] * LUMINANCE_RED + value[1] * LUMINANCE_GREEN + value[2] * LUMINANCE_BLUE;
}

QString GetSpaceName(ReferenceComparisonSpace space)
{
    return space == ReferenceComparisonSpace::Display ? QStringLiteral("display") : QStringLiteral("linear");
}
} // namespace

QRgb GetSignedDifferenceColour(float64 fraction) noexcept
{
    const QRgb fullColour = fraction >= 0 ? BRIGHTER_COLOUR : DARKER_COLOUR;
    const float64 scale = math::Min(math::Abs(fraction), 1.0);
    return qRgb(qRound(qRed(fullColour) * scale),
                qRound(qGreen(fullColour) * scale),
                qRound(qBlue(fullColour) * scale));
}

namespace
{
/// Start comparing images of information's extent at the first row.
bool BeginComparison(const renderer::ReferenceCaptureInfo& information,
                     bool hasReferenceFailed,
                     ReferenceComparisonSpace space,
                     const ViewportDisplayTransform& display,
                     ReferenceComparisonRows& outRows,
                     QString& outError)
{
    ReferenceComparisonRows rows;
    rows.Comparison.Space = space;
    rows.Comparison.Width = information.Width;
    rows.Comparison.Height = information.Height;
    rows.Comparison.TargetReferenceSamples = information.TargetSamples;
    rows.Comparison.HasReferenceFailed = hasReferenceFailed == true || information.InvalidContributions != 0;
    rows.Display = display;
    rows.Difference =
        QImage(static_cast<int32>(information.Width), static_cast<int32>(information.Height), QImage::Format_RGB32);
    if (rows.Difference.isNull() == true)
    {
        outError = QStringLiteral("Could not allocate the difference image.");
        return false;
    }
    outRows = Move(rows);
    return true;
}

/// Compare the next rowCount rows of reference means with another image of the same extent. readColor(x, y, outColor)
/// supplies the other image's stored colour: display values in [0, 1] for ReferenceComparisonSpace::Display, linear
/// radiance for Linear. It returns false for a pixel that has no value to compare. Linear values are display-encoded
/// with the comparison's display transform, as the viewport output they stand for is.
template <typename ReadReference, typename ReadColor>
void CompareRows(uint32 rowCount,
                 bool isReferenceDisplayEncoded,
                 const ReadReference& readReference,
                 const ReadColor& readColor,
                 ReferenceComparisonRows& inoutRows)
{
    ReferenceComparison& comparison = inoutRows.Comparison;
    const ViewportDisplayTransform& display = inoutRows.Display;
    const uint32 width = comparison.Width;
    const uint32 end = inoutRows.NextRow + rowCount;
    for (uint32 y = inoutRows.NextRow; y < end; ++y)
    {
        QRgb* row = reinterpret_cast<QRgb*>(inoutRows.Difference.scanLine(static_cast<int32>(y)));
        for (uint32 x = 0; x < width; ++x)
        {
            const renderer::ReferencePixel& pixel = readReference(x, y);
            math::Vector3 storedColor{};
            if (pixel.Samples == 0 || readColor(x, y, storedColor) == false)
            {
                row[x] = qRgb(UNCOMPARED_GREY, UNCOMPARED_GREY, UNCOMPARED_GREY);
                continue;
            }
            const RgbValue referenceLinear{pixel.Radiance.X, pixel.Radiance.Y, pixel.Radiance.Z};
            RgbValue rasterValue{};
            RgbValue referenceValue{};
            RgbValue rasterDisplay{};
            RgbValue referenceDisplay{};
            const math::Vector3 referenceEncoded = isReferenceDisplayEncoded == true
                                                       ? pixel.Radiance
                                                       : EncodeReferenceDisplayColor(pixel.Radiance, display);
            const math::Vector3 rasterEncoded = EncodeReferenceDisplayColor(storedColor, display);
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const float32 stored = channel == 0 ? storedColor.X : channel == 1 ? storedColor.Y : storedColor.Z;
                referenceDisplay[channel] = channel == 0   ? referenceEncoded.X
                                            : channel == 1 ? referenceEncoded.Y
                                                           : referenceEncoded.Z;
                rasterDisplay[channel] = comparison.Space == ReferenceComparisonSpace::Linear
                                             ? (channel == 0   ? rasterEncoded.X
                                                : channel == 1 ? rasterEncoded.Y
                                                               : rasterEncoded.Z)
                                             : math::Clamp(stored, 0.0F, 1.0F);
                rasterValue[channel] =
                    comparison.Space == ReferenceComparisonSpace::Linear ? stored : rasterDisplay[channel];
                referenceValue[channel] = comparison.Space == ReferenceComparisonSpace::Linear
                                              ? referenceLinear[channel]
                                              : referenceDisplay[channel];
            }
            float64 largestDisplayError = 0;
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const float64 error =
                    static_cast<float64>(rasterValue[channel]) - static_cast<float64>(referenceValue[channel]);
                inoutRows.AbsoluteSum += math::Abs(error);
                inoutRows.SquaredSum += error * error;
                comparison.MaximumAbsoluteError = math::Max(comparison.MaximumAbsoluteError, math::Abs(error));
                const float64 referenceChannel = static_cast<float64>(referenceValue[channel]);
                inoutRows.RelativeSum +=
                    error * error / (referenceChannel * referenceChannel + REFERENCE_RELATIVE_ERROR_EPSILON);
                largestDisplayError =
                    math::Max(largestDisplayError,
                              math::Abs(static_cast<float64>(rasterDisplay[channel] - referenceDisplay[channel])));
            }
            inoutRows.SignedLuminanceSum += static_cast<float64>(ComputeLuminance(rasterValue)) -
                                            static_cast<float64>(ComputeLuminance(referenceValue));
            if (largestDisplayError > REFERENCE_VISIBLE_DISPLAY_ERROR)
            {
                ++inoutRows.VisiblyDifferent;
            }
            const float32 displayDifference = ComputeLuminance(rasterDisplay) - ComputeLuminance(referenceDisplay);
            row[x] =
                GetSignedDifferenceColour(static_cast<float64>(displayDifference / REFERENCE_DIFFERENCE_FULL_SCALE));
            inoutRows.MinimumSamples = math::Min(inoutRows.MinimumSamples, pixel.Samples);
            ++comparison.ComparedPixels;
        }
    }
    inoutRows.NextRow = end;
}

/// CompareRows over a whole image.
template <typename ReadReference, typename ReadColor>
bool CompareWithReference(const ReadReference& readReference,
                          const renderer::ReferenceCaptureInfo& information,
                          bool hasReferenceFailed,
                          ReferenceComparisonSpace space,
                          bool isReferenceDisplayEncoded,
                          const ViewportDisplayTransform& display,
                          const ReadColor& readColor,
                          ReferenceComparison& outComparison,
                          QImage& outDifference,
                          QString& outError)
{
    ReferenceComparisonRows rows;
    if (BeginComparison(information, hasReferenceFailed, space, display, rows, outError) == false)
    {
        return false;
    }
    CompareRows(information.Height, isReferenceDisplayEncoded, readReference, readColor, rows);
    return FinishComparison(rows, outComparison, outDifference, outError);
}

/// Rows that referenceRows holds for the next group; zero when they are no whole rows or exceed the image.
uint32 CountNextRows(BorrowedView<const renderer::ReferencePixel> referenceRows,
                     const ReferenceComparisonRows& rows) noexcept
{
    const usize width = rows.Comparison.Width;
    const usize remaining = usize{rows.Comparison.Height} - rows.NextRow;
    if (width == 0 || referenceRows.GetSize() % width != 0 || referenceRows.GetSize() / width > remaining)
    {
        return 0;
    }
    return static_cast<uint32>(referenceRows.GetSize() / width);
}

QString DescribeReferenceSizeMismatch(usize pixels, const renderer::ReferenceCaptureInfo& information)
{
    return QStringLiteral("The reference (%1 pixels) does not match its extent (%2 × %3).")
        .arg(pixels)
        .arg(information.Width)
        .arg(information.Height);
}
} // namespace

bool BeginRasterComparison(const renderer::ReferenceCaptureInfo& information,
                           bool hasReferenceFailed,
                           const InspectedTexture& raster,
                           const ViewportDisplayTransform& display,
                           ReferenceComparisonRows& outRows,
                           QString& outError)
{
    const uint32 width = information.Width;
    const uint32 height = information.Height;
    if (width == 0 || height == 0 || raster.IsValid() == false || raster.Width != width || raster.Height != height)
    {
        outError = QStringLiteral("The raster image (%1 × %2) does not match the reference extent (%3 × %4).")
                       .arg(raster.Width)
                       .arg(raster.Height)
                       .arg(width)
                       .arg(height);
        return false;
    }
    if (raster.Encoding == TexelEncoding::Depth32Float)
    {
        outError = QStringLiteral("The viewport output is a depth texture; choose a colour output to compare.");
        return false;
    }
    return BeginComparison(information,
                           hasReferenceFailed,
                           raster.Encoding == TexelEncoding::Rgba16Float ? ReferenceComparisonSpace::Linear
                                                                         : ReferenceComparisonSpace::Display,
                           display,
                           outRows,
                           outError);
}

bool BeginGraphComparison(const renderer::ReferenceCaptureInfo& information,
                          bool hasReferenceFailed,
                          BorrowedView<const renderer::RenderGraphCapturePixel> capture,
                          uint32 captureWidth,
                          uint32 captureHeight,
                          const ViewportDisplayTransform& display,
                          ReferenceComparisonRows& outRows,
                          QString& outError)
{
    const uint32 width = information.Width;
    const uint32 height = information.Height;
    if (width == 0 || height == 0 || capture.GetSize() != usize{width} * height || captureWidth != width ||
        captureHeight != height)
    {
        outError = QStringLiteral("The graph capture (%1 × %2) does not match the reference extent (%3 × %4).")
                       .arg(captureWidth)
                       .arg(captureHeight)
                       .arg(width)
                       .arg(height);
        return false;
    }
    return BeginComparison(information,
                           hasReferenceFailed,
                           ReferenceComparisonSpace::Linear,
                           display,
                           outRows,
                           outError);
}

bool CompareRasterRows(BorrowedView<const renderer::ReferencePixel> referenceRows,
                       const InspectedTexture& raster,
                       ReferenceComparisonRows& inoutRows)
{
    const uint32 rowCount = CountNextRows(referenceRows, inoutRows);
    if (rowCount == 0 || raster.Width != inoutRows.Comparison.Width || raster.Height != inoutRows.Comparison.Height)
    {
        return false;
    }
    const auto readReference = [&referenceRows, first = inoutRows.NextRow, width = inoutRows.Comparison.Width](
                                   uint32 x,
                                   uint32 y) -> const renderer::ReferencePixel& {
        return referenceRows[usize{y - first} * width + x];
    };
    const auto readTexel = [&raster](uint32 x, uint32 y, math::Vector3& outColor) {
        TexelValue texel;
        if (ReadTexel(raster, x, y, texel) == false)
        {
            return false;
        }
        outColor = {texel.Channels[0], texel.Channels[1], texel.Channels[2]};
        return true;
    };
    CompareRows(rowCount, false, readReference, readTexel, inoutRows);
    return true;
}

bool CompareGraphRows(BorrowedView<const renderer::ReferencePixel> referenceRows,
                      BorrowedView<const renderer::RenderGraphCapturePixel> capture,
                      ReferenceComparisonRows& inoutRows)
{
    const uint32 width = inoutRows.Comparison.Width;
    const uint32 rowCount = CountNextRows(referenceRows, inoutRows);
    if (rowCount == 0 || capture.GetSize() != usize{width} * inoutRows.Comparison.Height)
    {
        return false;
    }
    const auto readReference =
        [&referenceRows, first = inoutRows.NextRow, width](uint32 x, uint32 y) -> const renderer::ReferencePixel& {
        return referenceRows[usize{y - first} * width + x];
    };
    // Linear means compare with the reference's means directly; a pixel without graph samples is uncompared.
    const auto readMean = [&capture, width](uint32 x, uint32 y, math::Vector3& outColor) {
        const renderer::RenderGraphCapturePixel& pixel = capture[usize{y} * width + x];
        outColor = pixel.Mean;
        return pixel.Samples != 0;
    };
    CompareRows(rowCount, false, readReference, readMean, inoutRows);
    return true;
}

bool FinishComparison(ReferenceComparisonRows& inoutRows,
                      ReferenceComparison& outComparison,
                      QImage& outDifference,
                      QString& outError)
{
    ReferenceComparison comparison = inoutRows.Comparison;
    if (inoutRows.NextRow != comparison.Height)
    {
        outError = QStringLiteral("The comparison has rows left to compare.");
        return false;
    }
    if (comparison.ComparedPixels == 0)
    {
        outError = QStringLiteral("No reference pixel has a committed sample on both sides yet.");
        return false;
    }
    const float64 pixels = static_cast<float64>(comparison.ComparedPixels);
    const float64 channels = pixels * static_cast<float64>(RGB_CHANNELS);
    comparison.MinimumReferenceSamples = inoutRows.MinimumSamples;
    comparison.MinimumImageSamples =
        comparison.ComparedPixels == uint64{comparison.Width} * comparison.Height ? inoutRows.MinimumSamples : 0;
    comparison.IsReferenceComplete = comparison.HasReferenceFailed == false && comparison.TargetReferenceSamples != 0 &&
                                     comparison.MinimumImageSamples >= comparison.TargetReferenceSamples;
    comparison.MeanAbsoluteError = inoutRows.AbsoluteSum / channels;
    const float64 meanSquare = inoutRows.SquaredSum / channels;
    comparison.RootMeanSquareError = math::Sqrt(meanSquare);
    comparison.MeanSignedLuminanceError = inoutRows.SignedLuminanceSum / pixels;
    comparison.VisiblyDifferentFraction = static_cast<float64>(inoutRows.VisiblyDifferent) / pixels;
    if (comparison.Space == ReferenceComparisonSpace::Display)
    {
        comparison.PeakSignalToNoiseRatio =
            meanSquare > 0 ? math::Min(REFERENCE_MAXIMUM_PSNR,
                                       -DECIBELS_PER_DECADE * math::Log(meanSquare) / math::Log(DECADE_BASE))
                           : REFERENCE_MAXIMUM_PSNR;
    }
    else
    {
        comparison.RelativeMeanSquareError = inoutRows.RelativeSum / channels;
    }
    outComparison = comparison;
    outDifference = Move(inoutRows.Difference);
    inoutRows = {};
    return true;
}

bool CompareRasterWithReference(BorrowedView<const renderer::ReferencePixel> reference,
                                const renderer::ReferenceCaptureInfo& information,
                                bool hasReferenceFailed,
                                const InspectedTexture& raster,
                                const ViewportDisplayTransform& display,
                                ReferenceComparison& outComparison,
                                QImage& outDifference,
                                QString& outError)
{
    ReferenceComparisonRows rows;
    if (BeginRasterComparison(information, hasReferenceFailed, raster, display, rows, outError) == false)
    {
        return false;
    }
    if (reference.GetSize() != usize{information.Width} * information.Height ||
        CompareRasterRows(reference, raster, rows) == false)
    {
        outError = DescribeReferenceSizeMismatch(reference.GetSize(), information);
        return false;
    }
    return FinishComparison(rows, outComparison, outDifference, outError);
}

bool CompareGraphCaptureWithReference(BorrowedView<const renderer::ReferencePixel> reference,
                                      const renderer::ReferenceCaptureInfo& information,
                                      bool hasReferenceFailed,
                                      BorrowedView<const renderer::RenderGraphCapturePixel> capture,
                                      uint32 captureWidth,
                                      uint32 captureHeight,
                                      const ViewportDisplayTransform& display,
                                      ReferenceComparison& outComparison,
                                      QImage& outDifference,
                                      QString& outError)
{
    ReferenceComparisonRows rows;
    if (BeginGraphComparison(information,
                             hasReferenceFailed,
                             capture,
                             captureWidth,
                             captureHeight,
                             display,
                             rows,
                             outError) == false)
    {
        return false;
    }
    if (reference.GetSize() != usize{information.Width} * information.Height ||
        CompareGraphRows(reference, capture, rows) == false)
    {
        outError = DescribeReferenceSizeMismatch(reference.GetSize(), information);
        return false;
    }
    return FinishComparison(rows, outComparison, outDifference, outError);
}

bool CompareGraphCaptures(BorrowedView<const renderer::RenderGraphCapturePixel> baseline,
                          uint32 baselineTargetSamples,
                          bool hasBaselineFailed,
                          BorrowedView<const renderer::RenderGraphCapturePixel> candidate,
                          uint32 width,
                          uint32 height,
                          const ViewportDisplayTransform& display,
                          ReferenceComparison& outComparison,
                          QImage& outDifference,
                          QString& outError)
{
    const usize count = static_cast<usize>(width) * height;
    if (width == 0 || height == 0 || baseline.GetSize() != count || candidate.GetSize() != count)
    {
        outError = QStringLiteral("The graph captures (%1 and %2 pixels) do not match the %3 × %4 extent.")
                       .arg(baseline.GetSize())
                       .arg(candidate.GetSize())
                       .arg(width)
                       .arg(height);
        return false;
    }
    renderer::ReferenceCaptureInfo information;
    information.Width = width;
    information.Height = height;
    information.TargetSamples = baselineTargetSamples;
    // The baseline capture's linear means stand in for reference radiance; its sample counts gate comparison.
    const auto readBaseline = [&baseline, width](uint32 x, uint32 y) {
        const renderer::RenderGraphCapturePixel& pixel = baseline[static_cast<usize>(y) * width + x];
        return renderer::ReferencePixel{ .Radiance = pixel.Mean, .Samples = pixel.Samples };
    };
    const auto readCandidate = [&candidate, width](uint32 x, uint32 y, math::Vector3& outColor) {
        const renderer::RenderGraphCapturePixel& pixel = candidate[static_cast<usize>(y) * width + x];
        outColor = pixel.Mean;
        return pixel.Samples != 0;
    };
    return CompareWithReference(readBaseline,
                                information,
                                hasBaselineFailed,
                                ReferenceComparisonSpace::Linear,
                                false,
                                display,
                                readCandidate,
                                outComparison,
                                outDifference,
                                outError);
}

bool CompareDisplayImages(const QImage& reference,
                          const QImage& candidate,
                          BorrowedView<const renderer::RenderGraphCapturePixel> samples,
                          ReferenceComparison& outComparison,
                          QImage& outDifference,
                          QString& outError)
{
    if (reference.isNull() == true || reference.size() != candidate.size())
    {
        outError = QStringLiteral("Export both display images at the same resolution.");
        return false;
    }
    renderer::ReferenceCaptureInfo information;
    information.Width = static_cast<uint32>(reference.width());
    information.Height = static_cast<uint32>(reference.height());
    information.TargetSamples = 1;
    if (samples.IsEmpty() == false && samples.GetSize() != usize{information.Width} * information.Height)
    {
        outError = QStringLiteral("The candidate sample counts do not match the display image.");
        return false;
    }
    const auto readReference = [&reference](uint32 x, uint32 y) {
        const QColor color = reference.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
        return renderer::ReferencePixel{ .Radiance = {color.redF(), color.greenF(), color.blueF()}, .Samples = 1 };
    };
    const auto readCandidate =
        [&candidate, samples, width = information.Width](uint32 x, uint32 y, math::Vector3& outColor) {
            if (samples.IsEmpty() == false && samples[usize{y} * width + x].Samples == 0)
            {
                return false;
            }
            const QColor color = candidate.pixelColor(static_cast<int32>(x), static_cast<int32>(y));
            outColor = {color.redF(), color.greenF(), color.blueF()};
            return true;
        };
    return CompareWithReference(readReference,
                                information,
                                false,
                                ReferenceComparisonSpace::Display,
                                true,
                                ViewportDisplayTransform{},
                                readCandidate,
                                outComparison,
                                outDifference,
                                outError);
}

QJsonObject MakeReferenceComparisonJson(const ReferenceComparison& comparison)
{
    QJsonObject json{
        {QStringLiteral("space"), GetSpaceName(comparison.Space)},
        {QStringLiteral("width"), static_cast<qint64>(comparison.Width)},
        {QStringLiteral("height"), static_cast<qint64>(comparison.Height)},
        {QStringLiteral("comparedPixels"), static_cast<qint64>(comparison.ComparedPixels)},
        {QStringLiteral("minimumReferenceSamples"), static_cast<qint64>(comparison.MinimumReferenceSamples)},
        {QStringLiteral("targetReferenceSamples"), static_cast<qint64>(comparison.TargetReferenceSamples)},
        {QStringLiteral("minimumImageSamples"), static_cast<qint64>(comparison.MinimumImageSamples)},
        {QStringLiteral("referenceComplete"), comparison.IsReferenceComplete},
        {QStringLiteral("referenceFailed"), comparison.HasReferenceFailed},
        {QStringLiteral("totalPixels"), static_cast<qint64>(comparison.Width) * comparison.Height},
        {QStringLiteral("meanAbsoluteError"), comparison.MeanAbsoluteError},
        {QStringLiteral("rootMeanSquareError"), comparison.RootMeanSquareError},
        {QStringLiteral("maximumAbsoluteError"), comparison.MaximumAbsoluteError},
        {QStringLiteral("meanSignedLuminanceError"), comparison.MeanSignedLuminanceError},
        {QStringLiteral("visiblyDifferentFraction"), comparison.VisiblyDifferentFraction},
        {QStringLiteral("visibleDisplayErrorThreshold"), REFERENCE_VISIBLE_DISPLAY_ERROR},
    };
    if (comparison.Space == ReferenceComparisonSpace::Display)
    {
        json.insert(QStringLiteral("peakSignalToNoiseRatio"), comparison.PeakSignalToNoiseRatio);
    }
    else
    {
        json.insert(QStringLiteral("relativeMeanSquareError"), comparison.RelativeMeanSquareError);
        json.insert(QStringLiteral("relativeErrorEpsilon"), REFERENCE_RELATIVE_ERROR_EPSILON);
    }
    return json;
}

QString DescribeReferenceComparison(const ReferenceComparison& comparison)
{
    constexpr float64 PERCENT = 100;
    // Decimal places shown; errors are display units or radiance near one.
    constexpr int32 ERROR_DECIMALS = 4;
    constexpr int32 PSNR_DECIMALS = 2;
    constexpr int32 RELATIVE_ERROR_DECIMALS = 5;
    const QString bias =
        comparison.MeanSignedLuminanceError < 0 ? QStringLiteral("darker") : QStringLiteral("brighter");
    const uint64 totalPixels = static_cast<uint64>(comparison.Width) * comparison.Height;
    const QString state = comparison.HasReferenceFailed == true    ? QStringLiteral("FAILED / INCOMPLETE")
                          : comparison.IsReferenceComplete == true ? QStringLiteral("complete")
                                                                   : QStringLiteral("INCOMPLETE");
    QString text =
        QStringLiteral("Reference %1: %2/%3 pixels sampled (%4%); %5/%6 samples per pixel across the full image. ")
            .arg(state)
            .arg(comparison.ComparedPixels)
            .arg(totalPixels)
            .arg(totalPixels == 0
                     ? 0
                     : PERCENT * static_cast<float64>(comparison.ComparedPixels) / static_cast<float64>(totalPixels),
                 0,
                 'f',
                 1)
            .arg(comparison.MinimumImageSamples)
            .arg(comparison.TargetReferenceSamples);
    if (comparison.IsReferenceComplete == false)
    {
        text += QStringLiteral("Partial diagnostic metrics only. ");
    }
    text += QStringLiteral("Render graph vs reference (%1 space, %2 pixels, ≥%3 samples each): "
                           "MAE %4, RMSE %5, max %6. The render graph is %7 on average by %8 luminance. "
                           "%9% of pixels differ visibly.")
                .arg(GetSpaceName(comparison.Space))
                .arg(comparison.ComparedPixels)
                .arg(comparison.MinimumReferenceSamples)
                .arg(comparison.MeanAbsoluteError, 0, 'f', ERROR_DECIMALS)
                .arg(comparison.RootMeanSquareError, 0, 'f', ERROR_DECIMALS)
                .arg(comparison.MaximumAbsoluteError, 0, 'f', ERROR_DECIMALS)
                .arg(bias)
                .arg(math::Abs(comparison.MeanSignedLuminanceError), 0, 'f', ERROR_DECIMALS)
                .arg(comparison.VisiblyDifferentFraction * PERCENT, 0, 'f', 1);
    if (comparison.Space == ReferenceComparisonSpace::Display)
    {
        text += QStringLiteral(" PSNR %1 dB.").arg(comparison.PeakSignalToNoiseRatio, 0, 'f', PSNR_DECIMALS);
    }
    else
    {
        text += QStringLiteral(" relMSE %1.").arg(comparison.RelativeMeanSquareError, 0, 'f', RELATIVE_ERROR_DECIMALS);
    }
    return text;
}
} // namespace ludus::editor
