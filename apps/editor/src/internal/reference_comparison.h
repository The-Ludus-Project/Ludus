#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>

#include "internal/texture_inspection.h"
#include "internal/viewport_tone_curve.h"

#include <QImage>
#include <QJsonObject>
#include <QRgb>
#include <QString>

namespace ludus::editor
{
/// Display-space error above which a pixel counts as visibly different: about 13 of 255 levels.
inline constexpr foundation::float64 REFERENCE_VISIBLE_DISPLAY_ERROR = 0.05;
/// Signed display-luminance difference drawn at full colour in the difference image.
inline constexpr foundation::float32 REFERENCE_DIFFERENCE_FULL_SCALE = 0.25F;

/// Colour of a signed difference on black: orange above zero, blue below it, black at zero.
/// The two end colours have the same CIELAB lightness, so an equal loss and gain look equally strong. Pure red and
/// pure blue do not: blue is far darker. Thanks to Rune Madsen, "Perceptually uniform color spaces", Programming
/// Design Systems, whose warning about data scales prompted this:
/// https://programmingdesignsystems.com/color/perceptually-uniform-color-spaces/index.html
/// @param fraction Difference as a fraction of full scale; values beyond -1 and 1 saturate.
[[nodiscard]] QRgb GetSignedDifferenceColour(foundation::float64 fraction) noexcept;
/// Denominator offset of the relative mean squared error, in linear radiance units; keeps dark
/// reference pixels from dominating, following the convention of Rousselle et al.
inline constexpr foundation::float64 REFERENCE_RELATIVE_ERROR_EPSILON = 0.01;
/// PSNR reported for identical display images, in decibels, instead of an infinite value.
inline constexpr foundation::float64 REFERENCE_MAXIMUM_PSNR = 100;

/// Space in which raster and reference values are compared, chosen by the raster output encoding.
enum class ReferenceComparisonSpace : foundation::uint8
{
    /// RGBA8 graph output is the displayed image; the reference passes through the viewport's
    /// output's display transform (exposure, tone curve, sRGB) before comparison. Values in [0, 1].
    Display,
    /// RGBA16F graph output is scene-linear radiance, compared with the raw reference means.
    Linear,
};

/// Raster-minus-reference error over the pixels that have committed reference samples.
/// Channel errors are averaged over R, G and B; alpha is ignored. The reference's own Monte Carlo
/// noise is included in every statistic, so compare captures with enough samples per pixel.
struct ReferenceComparison final
{
    ReferenceComparisonSpace Space = ReferenceComparisonSpace::Display;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    /// Pixels with at least one committed reference sample; the statistics cover only these.
    foundation::uint64 ComparedPixels = 0;
    /// Fewest committed reference samples among the compared pixels.
    foundation::uint32 MinimumReferenceSamples = 0;
    /// Requested samples per pixel; completion requires this count across the whole image.
    foundation::uint32 TargetReferenceSamples = 0;
    /// Fewest samples over the whole reference image, including unsampled pixels.
    foundation::uint32 MinimumImageSamples = 0;
    /// True only when every image pixel has reached the requested count without a capture failure.
    bool IsReferenceComplete = false;
    /// The capture terminated with an error; any metrics are partial diagnostics.
    bool HasReferenceFailed = false;
    /// Mean absolute channel error, in the comparison space.
    foundation::float64 MeanAbsoluteError = 0;
    /// Root mean squared channel error, in the comparison space.
    foundation::float64 RootMeanSquareError = 0;
    /// Largest absolute channel error, in the comparison space.
    foundation::float64 MaximumAbsoluteError = 0;
    /// Mean of raster minus reference Rec. 709 luminance, in the comparison space. Negative
    /// means the raster image is darker, for example where it omits indirect light.
    foundation::float64 MeanSignedLuminanceError = 0;
    /// Display space only: peak signal-to-noise ratio in decibels for a peak of one.
    foundation::float64 PeakSignalToNoiseRatio = 0;
    /// Linear space only: mean of squared error over squared reference plus epsilon, per channel.
    foundation::float64 RelativeMeanSquareError = 0;
    /// Fraction of compared pixels whose largest display-space channel error exceeds
    /// REFERENCE_VISIBLE_DISPLAY_ERROR; linear rasters are display-encoded for this test.
    foundation::float64 VisiblyDifferentFraction = 0;
};

/// One comparison in progress, a group of rows at a time from the top. Begin it with BeginRasterComparison or
/// BeginGraphComparison, compare every row in order, then call FinishComparison. The sums run in pixel order, so the
/// result does not depend on how many rows each group holds. Callers read only NextRow.
struct ReferenceComparisonRows final
{
    /// Extent, space and running counts; the averages stay zero until FinishComparison.
    ReferenceComparison Comparison;
    ViewportDisplayTransform Display;
    /// Difference image, valid above NextRow.
    QImage Difference;
    foundation::float64 AbsoluteSum = 0;
    foundation::float64 SquaredSum = 0;
    foundation::float64 RelativeSum = 0;
    foundation::float64 SignedLuminanceSum = 0;
    foundation::uint64 VisiblyDifferent = 0;
    foundation::uint32 MinimumSamples = ~foundation::uint32{0};
    /// First row not compared yet; the image height once every row is.
    foundation::uint32 NextRow = 0;
};

/// Begin CompareRasterWithReference in rows.
/// @return False with outError (outRows unchanged) for mismatched extents, an invalid or depth raster, or when the
/// difference image cannot be allocated.
[[nodiscard]] bool BeginRasterComparison(const graphics::renderer::ReferenceCaptureInfo& information,
                                         bool hasReferenceFailed,
                                         const InspectedTexture& raster,
                                         const ViewportDisplayTransform& display,
                                         ReferenceComparisonRows& outRows,
                                         QString& outError);

/// Begin CompareGraphCaptureWithReference in rows.
/// @return False with outError (outRows unchanged) for mismatched extents or when the difference image cannot be
/// allocated.
[[nodiscard]] bool
BeginGraphComparison(const graphics::renderer::ReferenceCaptureInfo& information,
                     bool hasReferenceFailed,
                     foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> capture,
                     foundation::uint32 captureWidth,
                     foundation::uint32 captureHeight,
                     const ViewportDisplayTransform& display,
                     ReferenceComparisonRows& outRows,
                     QString& outError);

/// Compare the next rows with a raster output.
/// @param referenceRows Whole rows of reference means starting at NextRow, borrowed for the call.
/// @param raster The complete raster that BeginRasterComparison accepted.
/// @return False (inoutRows unchanged) for partial, missing or surplus rows, or a raster of another extent.
[[nodiscard]] bool CompareRasterRows(foundation::BorrowedView<const graphics::renderer::ReferencePixel> referenceRows,
                                     const InspectedTexture& raster,
                                     ReferenceComparisonRows& inoutRows);

/// Compare the next rows with a render graph capture's linear means.
/// @param referenceRows Whole rows of reference means starting at NextRow, borrowed for the call.
/// @param capture The complete Width * Height capture, borrowed for the call.
/// @return False (inoutRows unchanged) for partial, missing or surplus rows, or a capture of another extent.
[[nodiscard]] bool CompareGraphRows(foundation::BorrowedView<const graphics::renderer::ReferencePixel> referenceRows,
                                    foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> capture,
                                    ReferenceComparisonRows& inoutRows);

/// Turn the sums of a fully compared image into its statistics and hand over the difference image.
/// @return False with outError (outputs unchanged) while rows remain or when no pixel was compared.
[[nodiscard]] bool FinishComparison(ReferenceComparisonRows& inoutRows,
                                    ReferenceComparison& outComparison,
                                    QImage& outDifference,
                                    QString& outError);

/// Compare one raster output with reference means of the same extent and camera.
/// @param reference Width * Height top-left pixels, borrowed for the call.
/// @param information Capture dimensions and requested sample count, matching reference.
/// @param hasReferenceFailed Whether capture ended with an error, including backend failures.
/// @param raster Read-back raster output; RGBA8 compares in display space, RGBA16F in linear space.
/// @param display Display transform of the raster output (ComputeReferenceDisplayTransform). The reference, and a
/// linear raster for the visible-difference test and the difference image, are display-encoded with it.
/// @param outDifference Receives a signed display-luminance difference image: orange where the raster
/// is brighter, blue where it is darker, black where they agree and grey where no reference sample
/// exists, saturating at REFERENCE_DIFFERENCE_FULL_SCALE.
/// @return False with outError (outputs unchanged) for mismatched extents, an invalid or depth
/// raster, or a reference without any committed sample.
[[nodiscard]] bool
CompareRasterWithReference(foundation::BorrowedView<const graphics::renderer::ReferencePixel> reference,
                           const graphics::renderer::ReferenceCaptureInfo& information,
                           bool hasReferenceFailed,
                           const InspectedTexture& raster,
                           const ViewportDisplayTransform& display,
                           ReferenceComparison& outComparison,
                           QImage& outDifference,
                           QString& outError);

/// Compare a render graph capture's linear means with reference means of the same extent and camera, in linear
/// space. Pixels without graph samples are left uncompared, like pixels without reference samples.
/// @param capture Width * Height top-left pixels from RenderGraphCapture, borrowed for the call.
/// @param captureWidth Capture width in pixels; must equal the reference's.
/// @param captureHeight Capture height in pixels; must equal the reference's.
/// @param display Display transform for the visible-difference test and difference image, as for
/// CompareRasterWithReference. The linear statistics do not use it.
/// @return False with outError (outputs unchanged) for mismatched extents or no pixel compared.
[[nodiscard]] bool
CompareGraphCaptureWithReference(foundation::BorrowedView<const graphics::renderer::ReferencePixel> reference,
                                 const graphics::renderer::ReferenceCaptureInfo& information,
                                 bool hasReferenceFailed,
                                 foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> capture,
                                 foundation::uint32 captureWidth,
                                 foundation::uint32 captureHeight,
                                 const ViewportDisplayTransform& display,
                                 ReferenceComparison& outComparison,
                                 QImage& outDifference,
                                 QString& outError);

/// Compare two render graph captures of the same extent and camera in linear space: candidate minus baseline.
/// A pixel without samples on either side is uncompared. The baseline's sample counts stand in for the reference's,
/// so completion reports whether every baseline pixel reached baselineTargetSamples.
/// @param baseline Width * Height top-left pixels of the capture measured against, borrowed for the call.
/// @param baselineTargetSamples Invocations requested for the baseline; zero never reports completion.
/// @param hasBaselineFailed Whether the baseline capture ended with an error; any metrics are then partial.
/// @param candidate Width * Height top-left pixels of the capture being measured, borrowed for the call.
/// @param display Display transform for the visible-difference test and difference image, as for
/// CompareGraphCaptureWithReference.
/// @return False with outError (outputs unchanged) for mismatched or empty extents, or no pixel compared.
[[nodiscard]] bool
CompareGraphCaptures(foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> baseline,
                     foundation::uint32 baselineTargetSamples,
                     bool hasBaselineFailed,
                     foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> candidate,
                     foundation::uint32 width,
                     foundation::uint32 height,
                     const ViewportDisplayTransform& display,
                     ReferenceComparison& outComparison,
                     QImage& outDifference,
                     QString& outError);

/// Compare equal-sized sRGB display images. A nonempty samples view masks uncommitted candidate pixels.
[[nodiscard]] bool
CompareDisplayImages(const QImage& reference,
                     const QImage& candidate,
                     foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> samples,
                     ReferenceComparison& outComparison,
                     QImage& outDifference,
                     QString& outError);

/// Machine-readable record of a comparison, with field names matching ReferenceComparison.
[[nodiscard]] QJsonObject MakeReferenceComparisonJson(const ReferenceComparison& comparison);

/// One-paragraph summary for the capture window.
[[nodiscard]] QString DescribeReferenceComparison(const ReferenceComparison& comparison);
} // namespace ludus::editor
