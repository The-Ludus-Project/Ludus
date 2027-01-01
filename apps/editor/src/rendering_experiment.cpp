#include "internal/rendering_experiment.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/graphics/rhi/rhi.h>

#include "internal/editor_camera_controller.h"
#include "internal/reference_capture_window.h"
#include "internal/render_graph_targets.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSysInfo>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;

constexpr uint64 BYTES_PER_MEBIBYTE = uint64{1024} * 1024;
constexpr uint64 LINEAR_CAPTURE_BYTES_PER_PIXEL = 16;
constexpr uint64 DISPLAY_PNG_BYTES_PER_PIXEL = 4;
constexpr uint64 MANIFEST_OVERHEAD_BYTES = 4096;
constexpr int32 DECIMAL_BASE = 10;
constexpr int32 ROW_INDEX_DIGITS = 2;
constexpr float64 DEFAULT_POSE_FOV_RADIANS = 0.9;
constexpr float64 DEFAULT_POSE_DISTANCE_MULTIPLIER = 2.5;
constexpr float64 MINIMUM_POSE_DISTANCE = 1.5;
constexpr float64 LEFT_ORBIT_AZIMUTH_RADIANS = 0.6108652381980153;   // +35 degrees
constexpr float64 RIGHT_ORBIT_AZIMUTH_RADIANS = -0.6108652381980153; // -35 degrees
constexpr float64 ELEVATED_PITCH_OFFSET_RATIO = 0.25;
constexpr float64 DEGENERATE_DIRECTION_LENGTH_SQUARED = 1.0e-12;
constexpr float64 MAXIMUM_ALLOWED_FOV_RADIANS = math::kPi - 1.0e-4;
constexpr float64 MINIMUM_ALLOWED_FOV_RADIANS = 1.0e-4;

// SplitMix64 mixing constants (Steele, Lea, Flood, OOPSLA 2014).
constexpr uint64 SPLITMIX_INCREMENT = 0x9E3779B97F4A7C15ULL;
constexpr uint64 SPLITMIX_MULTIPLIER_A = 0xBF58476D1CE4E5B9ULL;
constexpr uint64 SPLITMIX_MULTIPLIER_B = 0x94D049BB133111EBULL;
constexpr uint32 SPLITMIX_SHIFT_A = 30;
constexpr uint32 SPLITMIX_SHIFT_B = 27;
constexpr uint32 SPLITMIX_SHIFT_C = 31;
constexpr uint64 INDEPENDENT_REPEAT_SALT = 0xD1B54A32D192ED03ULL;
constexpr uint64 MATCHED_SAMPLE_SALT = 0x94D049BB133111EBULL;

uint64 MixSeedWord(uint64 state, uint64 input) noexcept
{
    uint64 mixed = state + input + SPLITMIX_INCREMENT;
    mixed = (mixed ^ (mixed >> SPLITMIX_SHIFT_A)) * SPLITMIX_MULTIPLIER_A;
    mixed = (mixed ^ (mixed >> SPLITMIX_SHIFT_B)) * SPLITMIX_MULTIPLIER_B;
    return mixed ^ (mixed >> SPLITMIX_SHIFT_C);
}

QString DescribeRhiBackend(rhi::Backend backend)
{
    switch (backend)
    {
        case rhi::Backend::Vulkan:
            return QStringLiteral("Vulkan");
        case rhi::Backend::Metal:
            return QStringLiteral("Metal");
        case rhi::Backend::Direct3D12:
            return QStringLiteral("Direct3D 12");
        case rhi::Backend::WebGPU:
            return QStringLiteral("WebGPU");
        case rhi::Backend::WebGL2:
            return QStringLiteral("WebGL 2");
    }
    return QStringLiteral("Unknown");
}

QString MakeAdapterString(const rhi::AdapterName& text)
{
    return QString::fromUtf8(text.GetData(), static_cast<qsizetype>(text.GetSize())).trimmed();
}

bool IsValidPoseView(const PreviewStartView& view) noexcept
{
    if (math::IsFinite(view.EyeWorld) == false || math::IsFinite(view.TargetWorld) == false ||
        math::IsFinite(view.UpWorld) == false || math::IsFinite(view.VerticalFov) == false)
    {
        return false;
    }
    if (static_cast<float64>(view.VerticalFov) <= MINIMUM_ALLOWED_FOV_RADIANS ||
        static_cast<float64>(view.VerticalFov) >= MAXIMUM_ALLOWED_FOV_RADIANS)
    {
        return false;
    }
    const math::Vector3d delta = view.TargetWorld - view.EyeWorld;
    const float64 distanceSquared = delta.X * delta.X + delta.Y * delta.Y + delta.Z * delta.Z;
    if (distanceSquared <= DEGENERATE_DIRECTION_LENGTH_SQUARED)
    {
        return false;
    }
    const math::Vector3d up{static_cast<float64>(view.UpWorld.X),
                            static_cast<float64>(view.UpWorld.Y),
                            static_cast<float64>(view.UpWorld.Z)};
    const math::Vector3d cross{delta.Y * up.Z - delta.Z * up.Y,
                               delta.Z * up.X - delta.X * up.Z,
                               delta.X * up.Y - delta.Y * up.X};
    const float64 crossSquared = cross.X * cross.X + cross.Y * cross.Y + cross.Z * cross.Z;
    return crossSquared > DEGENERATE_DIRECTION_LENGTH_SQUARED;
}

bool TryParseBaselineKind(const QString& text, GraphComparisonBaselineKind& outKind)
{
    if (text == QStringLiteral("rt1"))
    {
        outKind = GraphComparisonBaselineKind::Reference;
        return true;
    }
    if (text == QStringLiteral("image"))
    {
        outKind = GraphComparisonBaselineKind::DisplayImage;
        return true;
    }
    if (text == QStringLiteral("graph"))
    {
        outKind = GraphComparisonBaselineKind::FirstCandidate;
        return true;
    }
    if (text == QStringLiteral("none"))
    {
        outKind = GraphComparisonBaselineKind::None;
        return true;
    }
    return false;
}

bool TryParseReferenceTraversal(const QString& text, renderer::ReferenceTraversal& outTraversal)
{
    if (text == QStringLiteral("CPU oracle") || text == QStringLiteral("cpu_oracle"))
    {
        outTraversal = renderer::ReferenceTraversal::CpuOracle;
        return true;
    }
    if (text == QStringLiteral("GPU compute") || text == QStringLiteral("gpu_compute"))
    {
        outTraversal = renderer::ReferenceTraversal::GpuCompute;
        return true;
    }
    if (text == QStringLiteral("Native ray queries") || text == QStringLiteral("native_queries"))
    {
        outTraversal = renderer::ReferenceTraversal::NativeQueries;
        return true;
    }
    return false;
}

QString FormatBytesAsMiB(uint64 bytes)
{
    constexpr float64 MEBIBYTE_FLOAT = static_cast<float64>(BYTES_PER_MEBIBYTE);
    constexpr int32 DECIMAL_PLACES = 1;
    return QString::number(static_cast<float64>(bytes) / MEBIBYTE_FLOAT, 'f', DECIMAL_PLACES);
}

QString MakeExperimentRowId(int32 poseIndex, int32 outputIndex, int32 repeatIndex)
{
    return QStringLiteral("pose-%1--output-%2--repeat-%3")
        .arg(poseIndex + 1, ROW_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
        .arg(outputIndex + 1, ROW_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
        .arg(repeatIndex + 1, ROW_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'));
}

struct PoseOrbitOffset final
{
    float64 AzimuthRadians = 0;
    float64 VerticalLiftRatio = 0;
};

PreviewStartView RotatePoseAroundTarget(const PreviewStartView& base, const PoseOrbitOffset& offsetAngles)
{
    const math::Vector3d offset = base.EyeWorld - base.TargetWorld;
    const float64 cosine = math::Cos(offsetAngles.AzimuthRadians);
    const float64 sine = math::Sin(offsetAngles.AzimuthRadians);
    const float64 horizontalRadius = math::Sqrt(offset.X * offset.X + offset.Z * offset.Z);
    const math::Vector3d rotated{offset.X * cosine - offset.Z * sine,
                                 offset.Y + horizontalRadius * offsetAngles.VerticalLiftRatio,
                                 offset.X * sine + offset.Z * cosine};
    PreviewStartView result = base;
    result.EyeWorld = base.TargetWorld + rotated;
    return result;
}

void RecordProvenanceChange(QJsonArray& inoutChanges,
                            const QString& category,
                            const QString& field,
                            const QString& previousValue,
                            const QString& currentValue)
{
    if (previousValue == currentValue)
    {
        return;
    }
    const QString previousDisplay = previousValue.isEmpty() == true ? QStringLiteral("(none)") : previousValue;
    const QString currentDisplay = currentValue.isEmpty() == true ? QStringLiteral("(unavailable)") : currentValue;
    inoutChanges.append(QJsonObject{
        {QStringLiteral("category"), category},
        {QStringLiteral("field"), field},
        {QStringLiteral("previous"), previousValue},
        {QStringLiteral("current"), currentValue},
        {QStringLiteral("summary"), QStringLiteral("%1 changed: %2 -> %3").arg(field, previousDisplay, currentDisplay)},
    });
}
} // namespace

QString GetExperimentMeasurementSpaceName(ExperimentMeasurementSpace space)
{
    switch (space)
    {
        case ExperimentMeasurementSpace::LinearRadiance:
            return QStringLiteral("linear_radiance");
        case ExperimentMeasurementSpace::DisplaySrgb:
            return QStringLiteral("display_srgb");
        case ExperimentMeasurementSpace::RelativePower:
            return QStringLiteral("relative_power");
    }
    return QStringLiteral("linear_radiance");
}

bool TryParseExperimentMeasurementSpace(const QString& text, ExperimentMeasurementSpace& outSpace)
{
    if (text == QStringLiteral("linear_radiance") || text == QStringLiteral("linear"))
    {
        outSpace = ExperimentMeasurementSpace::LinearRadiance;
        return true;
    }
    if (text == QStringLiteral("display_srgb") || text == QStringLiteral("display"))
    {
        outSpace = ExperimentMeasurementSpace::DisplaySrgb;
        return true;
    }
    if (text == QStringLiteral("relative_power"))
    {
        outSpace = ExperimentMeasurementSpace::RelativePower;
        return true;
    }
    return false;
}

QString DescribeExperimentMeasurementUnits(ExperimentMeasurementSpace space)
{
    switch (space)
    {
        case ExperimentMeasurementSpace::LinearRadiance:
            return QStringLiteral("Scene-linear RGB (W/(sr·m²))");
        case ExperimentMeasurementSpace::DisplaySrgb:
            return QStringLiteral("Display sRGB [0, 1]");
        case ExperimentMeasurementSpace::RelativePower:
            return QStringLiteral("Relative power (dimensionless)");
    }
    return QStringLiteral("Scene-linear RGB (W/(sr·m²))");
}

QString GetExperimentSeedPolicyName(ExperimentSeedPolicy policy)
{
    switch (policy)
    {
        case ExperimentSeedPolicy::MatchedSamples:
            return QStringLiteral("matched_samples");
        case ExperimentSeedPolicy::IndependentRepeats:
            return QStringLiteral("independent_repeats");
    }
    return QStringLiteral("matched_samples");
}

bool TryParseExperimentSeedPolicy(const QString& text, ExperimentSeedPolicy& outPolicy)
{
    if (text == QStringLiteral("matched_samples"))
    {
        outPolicy = ExperimentSeedPolicy::MatchedSamples;
        return true;
    }
    if (text == QStringLiteral("independent_repeats"))
    {
        outPolicy = ExperimentSeedPolicy::IndependentRepeats;
        return true;
    }
    return false;
}

QString DescribeExperimentSeedPolicy(ExperimentSeedPolicy policy)
{
    switch (policy)
    {
        case ExperimentSeedPolicy::MatchedSamples:
            return QStringLiteral("Matched samples (identical per-pose sample addresses)");
        case ExperimentSeedPolicy::IndependentRepeats:
            return QStringLiteral("Independent stochastic repeats (distinct seeds per repeat)");
    }
    return QStringLiteral("Matched samples");
}

QString DescribeExperimentMetrics(const ExperimentMetricSelection& metrics)
{
    QStringList names;
    if (metrics.HasMae == true)
    {
        names.append(QStringLiteral("MAE"));
    }
    if (metrics.HasRmse == true)
    {
        names.append(QStringLiteral("RMSE"));
    }
    if (metrics.HasMaxError == true)
    {
        names.append(QStringLiteral("Max error"));
    }
    if (metrics.HasLuminanceBias == true)
    {
        names.append(QStringLiteral("Luminance bias"));
    }
    if (metrics.HasRelativeMse == true)
    {
        names.append(QStringLiteral("Relative MSE"));
    }
    if (metrics.HasPsnr == true)
    {
        names.append(QStringLiteral("PSNR"));
    }
    if (metrics.HasVisiblyDifferent == true)
    {
        names.append(QStringLiteral("Visibly different"));
    }
    if (metrics.HasTiming == true)
    {
        names.append(QStringLiteral("End-to-end time"));
    }
    return names.isEmpty() == true ? QStringLiteral("None") : names.join(QStringLiteral(", "));
}

bool HasAnyExperimentTolerance(const ExperimentTolerances& tolerances) noexcept
{
    return tolerances.HasMaxMae == true || tolerances.HasMaxRmse == true || tolerances.HasMaxAbsoluteError == true ||
           tolerances.HasMaxRelativeMse == true || tolerances.HasMinPsnrDb == true ||
           tolerances.HasMaxVisiblyDifferentFraction == true;
}

uint64 ComputeExperimentRowSeed(uint64 baseSeed,
                                ExperimentSeedPolicy policy,
                                const ExperimentRowCoordinates& coordinates) noexcept
{
    const uint64 effectiveBase = baseSeed == 0 ? DEFAULT_EXPERIMENT_SEED : baseSeed;
    uint64 state =
        MixSeedWord(effectiveBase,
                    policy == ExperimentSeedPolicy::MatchedSamples ? MATCHED_SAMPLE_SALT : INDEPENDENT_REPEAT_SALT);
    state = MixSeedWord(state, static_cast<uint64>(coordinates.PoseIndex >= 0 ? coordinates.PoseIndex : 0));
    state = MixSeedWord(state, static_cast<uint64>(coordinates.RepeatIndex >= 0 ? coordinates.RepeatIndex : 0));
    if (policy == ExperimentSeedPolicy::IndependentRepeats)
    {
        state = MixSeedWord(state, static_cast<uint64>(coordinates.OutputIndex >= 0 ? coordinates.OutputIndex : 0));
    }
    return state == 0 ? DEFAULT_EXPERIMENT_SEED : state;
}

uint64 EstimateExperimentRowStorageBytes(const QSize& extent,
                                         ExperimentMeasurementSpace space,
                                         bool hasDifferenceImage) noexcept
{
    if (extent.isValid() == false || extent.width() <= 0 || extent.height() <= 0)
    {
        return MANIFEST_OVERHEAD_BYTES;
    }
    const uint64 pixels = static_cast<uint64>(extent.width()) * static_cast<uint64>(extent.height());
    const uint64 rawBytes =
        space == ExperimentMeasurementSpace::LinearRadiance ? pixels * LINEAR_CAPTURE_BYTES_PER_PIXEL : 0;
    const uint64 displayBytes = pixels * DISPLAY_PNG_BYTES_PER_PIXEL;
    const uint64 differenceBytes = hasDifferenceImage == true ? pixels * DISPLAY_PNG_BYTES_PER_PIXEL : 0;
    return rawBytes + displayBytes + differenceBytes + MANIFEST_OVERHEAD_BYTES;
}

ExperimentValidationResult ValidateAndPlanExperiment(const ExperimentRecipe& recipe,
                                                     const QSize& fallbackDrawableSize,
                                                     const QImage* loadedDisplayBaselineOrNull)
{
    ExperimentValidationResult result;

    if (recipe.BaseSeed == 0)
    {
        result.Errors.append(QStringLiteral("Invalid seed: set a fixed base seed of at least 1."));
    }
    if (recipe.Repetitions == 0 || recipe.Repetitions > static_cast<uint32>(MAXIMUM_EXPERIMENT_REPETITIONS))
    {
        result.Errors.append(QStringLiteral("Over-budget repetitions: requested %1, admitted range is 1 to %2. "
                                            "Reduce Repetitions before dispatch.")
                                 .arg(recipe.Repetitions)
                                 .arg(MAXIMUM_EXPERIMENT_REPETITIONS));
    }
    if (recipe.Poses.isEmpty() == true)
    {
        result.Errors.append(QStringLiteral("Missing camera poses: add at least one camera pose from the World."));
    }
    else if (recipe.Poses.size() > MAXIMUM_EXPERIMENT_POSES)
    {
        result.Errors.append(QStringLiteral("Over-budget camera poses: %1 poses exceed the limit of %2. "
                                            "Remove extra poses before dispatch.")
                                 .arg(recipe.Poses.size())
                                 .arg(MAXIMUM_EXPERIMENT_POSES));
    }
    for (qsizetype poseIndex = 0; poseIndex < recipe.Poses.size(); ++poseIndex)
    {
        if (IsValidPoseView(recipe.Poses.at(poseIndex).View) == false)
        {
            result.Errors.append(QStringLiteral("Invalid camera pose %1 (%2): eye and target must be distinct finite "
                                                "points with a valid up axis and vertical FOV in (0, pi).")
                                     .arg(poseIndex + 1)
                                     .arg(recipe.Poses.at(poseIndex).Name));
        }
    }

    if (recipe.Outputs.isEmpty() == true)
    {
        result.Errors.append(QStringLiteral("Missing outputs: add a baseline and at least one candidate output."));
    }
    else if (recipe.Outputs.size() > MAXIMUM_EXPERIMENT_OUTPUTS)
    {
        result.Errors.append(QStringLiteral("Over-budget outputs: %1 outputs exceed the limit of %2. "
                                            "Remove extra outputs before dispatch.")
                                 .arg(recipe.Outputs.size())
                                 .arg(MAXIMUM_EXPERIMENT_OUTPUTS));
    }

    // Validate baseline presence before dispatch.
    QSize displayBaselineExtent;
    if (recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate)
    {
        if (recipe.Outputs.isEmpty() == true || recipe.BaselineOutputIndex < 0 ||
            recipe.BaselineOutputIndex >= recipe.Outputs.size())
        {
            result.Errors.append(QStringLiteral("Missing baseline: select a valid graph output row as the baseline, "
                                                "or switch Baseline to RT1 reference."));
        }
    }
    else if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
    {
        if (loadedDisplayBaselineOrNull != nullptr && loadedDisplayBaselineOrNull->isNull() == false)
        {
            displayBaselineExtent = loadedDisplayBaselineOrNull->size();
        }
        else if (recipe.BaselineDisplayImagePath.isEmpty() == true)
        {
            result.Errors.append(QStringLiteral("Missing baseline: choose a readable display image file, "
                                                "or select another baseline."));
        }
        else
        {
            QImageReader reader(recipe.BaselineDisplayImagePath);
            reader.setAutoTransform(true);
            displayBaselineExtent = reader.size();
            if (displayBaselineExtent.isValid() == false || displayBaselineExtent.isEmpty() == true)
            {
                result.Errors.append(
                    QStringLiteral("Missing baseline: could not read %1. Restore the image or choose another baseline.")
                        .arg(recipe.BaselineDisplayImagePath));
            }
        }
    }
    else if (recipe.BaselineKind == GraphComparisonBaselineKind::None &&
             HasAnyExperimentTolerance(recipe.Tolerances) == true)
    {
        result.Errors.append(QStringLiteral("Missing baseline: pass/fail tolerances require a baseline. "
                                            "Choose a baseline output or RT1 reference, or clear tolerances."));
    }

    // Resolve and validate extent.
    QSize resolvedExtent = recipe.ExplicitExtent;
    if (recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage && displayBaselineExtent.isValid() == true)
    {
        if (resolvedExtent.isValid() == true && resolvedExtent.isEmpty() == false &&
            resolvedExtent != displayBaselineExtent)
        {
            result.Errors.append(
                QStringLiteral("Incompatible extent: recipe requests %1 × %2, but display baseline is %3 × %4. "
                               "Match the extent to the baseline or clear the explicit extent.")
                    .arg(resolvedExtent.width())
                    .arg(resolvedExtent.height())
                    .arg(displayBaselineExtent.width())
                    .arg(displayBaselineExtent.height()));
        }
        resolvedExtent = displayBaselineExtent;
    }
    else if (resolvedExtent.isValid() == false || resolvedExtent.isEmpty() == true)
    {
        const QSize referenceDrawable =
            fallbackDrawableSize.isEmpty() == false
                ? fallbackDrawableSize
                : QSize(256, 256); // ludus-style: magic-number default fallback preview aspect
        resolvedExtent = ComputeReferenceExtent(referenceDrawable, recipe.ReferenceSettings.LongSide);
    }
    if (resolvedExtent.isEmpty() == true || resolvedExtent.width() < static_cast<int32>(MINIMUM_REFERENCE_LONG_SIDE) ||
        resolvedExtent.height() < static_cast<int32>(MINIMUM_REFERENCE_LONG_SIDE) ||
        resolvedExtent.width() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) ||
        resolvedExtent.height() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE))
    {
        result.Errors.append(QStringLiteral("Over-budget or invalid extent: %1 × %2 is outside [%3, %4] pixels. "
                                            "Adjust Long side or explicit extent before dispatch.")
                                 .arg(resolvedExtent.width())
                                 .arg(resolvedExtent.height())
                                 .arg(MINIMUM_REFERENCE_LONG_SIDE)
                                 .arg(MAXIMUM_REFERENCE_LONG_SIDE));
    }
    result.ResolvedExtent = resolvedExtent;

    // Validate measurement space, units and metric compatibility before dispatch.
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::RelativePower)
    {
        result.Errors.append(
            QStringLiteral("Incompatible units: Capture images produces scene-linear radiance or Display sRGB, "
                           "not %1, and no radiometric-to-relative-power conversion is defined here. "
                           "Switch Measurement space to Scene-linear radiance or Display sRGB.")
                .arg(DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
    }
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::LinearRadiance &&
        recipe.BaselineKind == GraphComparisonBaselineKind::DisplayImage)
    {
        result.Errors.append(
            QStringLiteral("Incompatible units: a Display sRGB image baseline cannot be compared in %1 "
                           "without a defined inverse display transform. Switch Measurement space to Display sRGB "
                           "or select a linear baseline (RT1 reference or an accumulating graph output).")
                .arg(DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
    }
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::LinearRadiance && recipe.Metrics.HasPsnr == true)
    {
        result.Errors.append(QStringLiteral("Incompatible metric: PSNR is defined for Display sRGB [0, 1], not %1. "
                                            "Uncheck PSNR or switch Measurement space to Display sRGB.")
                                 .arg(DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
    }
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::DisplaySrgb && recipe.Metrics.HasRelativeMse == true)
    {
        result.Errors.append(
            QStringLiteral("Incompatible metric: Relative MSE is defined for scene-linear radiance, not %1. "
                           "Uncheck Relative MSE or switch Measurement space to Scene-linear radiance.")
                .arg(DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
    }
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::LinearRadiance && recipe.Tolerances.HasMinPsnrDb == true)
    {
        result.Errors.append(QStringLiteral("Incompatible tolerance: minimum PSNR applies only to Display sRGB. "
                                            "Clear the PSNR tolerance or switch Measurement space to Display sRGB."));
    }
    if (recipe.MeasurementSpace == ExperimentMeasurementSpace::DisplaySrgb &&
        recipe.Tolerances.HasMaxRelativeMse == true)
    {
        result.Errors.append(
            QStringLiteral("Incompatible tolerance: maximum Relative MSE applies only to Scene-linear radiance. "
                           "Clear the Relative MSE tolerance or switch Measurement space to Scene-linear radiance."));
    }

    // Validate tolerance values.
    const auto checkNonNegativeTolerance = [&result](bool isEnabled, float64 value, const QString& label) {
        if (isEnabled == true && (math::IsFinite(value) == false || value < 0))
        {
            result.Errors.append(
                QStringLiteral("Invalid tolerance for %1: value must be finite and non-negative.").arg(label));
        }
    };
    checkNonNegativeTolerance(recipe.Tolerances.HasMaxMae, recipe.Tolerances.MaxMae, QStringLiteral("MAE"));
    checkNonNegativeTolerance(recipe.Tolerances.HasMaxRmse, recipe.Tolerances.MaxRmse, QStringLiteral("RMSE"));
    checkNonNegativeTolerance(recipe.Tolerances.HasMaxAbsoluteError,
                              recipe.Tolerances.MaxAbsoluteError,
                              QStringLiteral("Max error"));
    checkNonNegativeTolerance(recipe.Tolerances.HasMaxRelativeMse,
                              recipe.Tolerances.MaxRelativeMse,
                              QStringLiteral("Relative MSE"));
    checkNonNegativeTolerance(recipe.Tolerances.HasMinPsnrDb, recipe.Tolerances.MinPsnrDb, QStringLiteral("PSNR (dB)"));
    if (recipe.Tolerances.HasMaxVisiblyDifferentFraction == true &&
        (math::IsFinite(recipe.Tolerances.MaxVisiblyDifferentFraction) == false ||
         recipe.Tolerances.MaxVisiblyDifferentFraction < 0 || recipe.Tolerances.MaxVisiblyDifferentFraction > 1))
    {
        result.Errors.append(
            QStringLiteral("Invalid tolerance for Visibly different fraction: value must be in [0, 1]."));
    }

    // Validate outputs and unit compatibility per output.
    for (qsizetype outputIndex = 0; outputIndex < recipe.Outputs.size(); ++outputIndex)
    {
        const ExperimentOutputSpec& output = recipe.Outputs.at(outputIndex);
        const QString outputLabel =
            output.HasSavedTarget == true ? output.Target.GetLabel() : QStringLiteral("Viewport output");
        if (output.OutputSpace == ExperimentMeasurementSpace::RelativePower)
        {
            result.Errors.append(QStringLiteral("Incompatible units: output %1 (%2) declares %3, which cannot be "
                                                "combined with %4 without an explicit conversion.")
                                     .arg(outputIndex + 1)
                                     .arg(outputLabel,
                                          DescribeExperimentMeasurementUnits(output.OutputSpace),
                                          DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
        }
        if (recipe.MeasurementSpace == ExperimentMeasurementSpace::LinearRadiance &&
            (output.IsDisplayFrame == true || output.OutputSpace == ExperimentMeasurementSpace::DisplaySrgb))
        {
            result.Errors.append(
                QStringLiteral("Incompatible units: output %1 (%2) uses Display frame / sRGB, which cannot be "
                               "measured in %3. Switch the output to Accumulate or select Display sRGB.")
                    .arg(outputIndex + 1)
                    .arg(outputLabel, DescribeExperimentMeasurementUnits(recipe.MeasurementSpace)));
        }
        if (output.IsDisplayFrame == false)
        {
            const uint32 effectiveSamples = output.Samples > 0 ? output.Samples : recipe.ReferenceSettings.Samples;
            if (effectiveSamples == 0 || effectiveSamples > MAXIMUM_REFERENCE_SAMPLES)
            {
                result.Errors.append(
                    QStringLiteral("Over-budget samples on output %1 (%2): requested %3 spp, limit is %4 spp. "
                                   "Lower Samples before dispatch.")
                        .arg(outputIndex + 1)
                        .arg(outputLabel)
                        .arg(effectiveSamples)
                        .arg(MAXIMUM_REFERENCE_SAMPLES));
            }
        }
    }

    if (recipe.BaselineKind == GraphComparisonBaselineKind::Reference &&
        (recipe.ReferenceSettings.Samples == 0 || recipe.ReferenceSettings.Samples > MAXIMUM_REFERENCE_SAMPLES))
    {
        result.Errors.append(QStringLiteral("Over-budget RT1 baseline samples: requested %1 spp, limit is %2 spp.")
                                 .arg(recipe.ReferenceSettings.Samples)
                                 .arg(MAXIMUM_REFERENCE_SAMPLES));
    }

    // Build ordered output indices (baseline output first when BaselineKind == FirstCandidate).
    QVector<int32> outputOrder;
    outputOrder.reserve(recipe.Outputs.size());
    if (recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate && recipe.BaselineOutputIndex >= 0 &&
        recipe.BaselineOutputIndex < recipe.Outputs.size())
    {
        outputOrder.append(recipe.BaselineOutputIndex);
    }
    for (int32 outputIndex = 0; outputIndex < static_cast<int32>(recipe.Outputs.size()); ++outputIndex)
    {
        if (recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate &&
            outputIndex == recipe.BaselineOutputIndex)
        {
            continue;
        }
        outputOrder.append(outputIndex);
    }

    // Expand planned rows: pose -> repeat -> baseline then candidates.
    const uint32 repetitionCount = recipe.Repetitions > 0 ? recipe.Repetitions : static_cast<uint32>(1);
    for (int32 poseIndex = 0; poseIndex < static_cast<int32>(recipe.Poses.size()); ++poseIndex)
    {
        const ExperimentCameraPose& pose = recipe.Poses.at(poseIndex);
        const QString poseName =
            pose.Name.trimmed().isEmpty() == false ? pose.Name.trimmed() : QStringLiteral("Pose %1").arg(poseIndex + 1);
        for (uint32 repeat = 0; repeat < repetitionCount; ++repeat)
        {
            const int32 repeatIndex = static_cast<int32>(repeat);
            QString poseBaselineRowId;
            if (recipe.BaselineKind == GraphComparisonBaselineKind::Reference)
            {
                ExperimentPlannedRow baselineRow;
                baselineRow.RowId = QStringLiteral("pose-%1--rt1--repeat-%2")
                                        .arg(poseIndex + 1, ROW_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'))
                                        .arg(repeatIndex + 1, ROW_INDEX_DIGITS, DECIMAL_BASE, QLatin1Char('0'));
                baselineRow.PoseIndex = poseIndex;
                baselineRow.PoseName = poseName;
                baselineRow.Pose = pose;
                baselineRow.OutputIndex = -1;
                baselineRow.IsBaseline = true;
                baselineRow.IsReferenceBaseline = true;
                baselineRow.RepeatIndex = repeatIndex;
                baselineRow.RepeatCount = repetitionCount;
                baselineRow.SeedPolicy = recipe.SeedPolicy;
                baselineRow.Seed =
                    ComputeExperimentRowSeed(recipe.BaseSeed,
                                             recipe.SeedPolicy,
                                             { .PoseIndex = poseIndex, .OutputIndex = -1, .RepeatIndex = repeatIndex });
                baselineRow.EffectiveSamples = recipe.ReferenceSettings.Samples;
                baselineRow.EstimatedStorageBytes =
                    EstimateExperimentRowStorageBytes(resolvedExtent,
                                                      ExperimentMeasurementSpace::LinearRadiance,
                                                      false);
                poseBaselineRowId = baselineRow.RowId;
                result.TotalSamples += baselineRow.EffectiveSamples;
                result.EstimatedStorageBytes += baselineRow.EstimatedStorageBytes;
                result.Rows.append(baselineRow);
            }
            for (const int32 outputIndex : outputOrder)
            {
                const ExperimentOutputSpec& output = recipe.Outputs.at(outputIndex);
                const bool isBaselineRow = recipe.BaselineKind == GraphComparisonBaselineKind::FirstCandidate &&
                                           outputIndex == recipe.BaselineOutputIndex;
                ExperimentPlannedRow row;
                row.RowId = MakeExperimentRowId(poseIndex, outputIndex, repeatIndex);
                row.PoseIndex = poseIndex;
                row.PoseName = poseName;
                row.Pose = pose;
                row.OutputIndex = outputIndex;
                row.Output = output;
                row.IsBaseline = isBaselineRow;
                row.IsReferenceBaseline = false;
                row.RepeatIndex = repeatIndex;
                row.RepeatCount = repetitionCount;
                row.SeedPolicy = recipe.SeedPolicy;
                row.Seed = ComputeExperimentRowSeed(
                    recipe.BaseSeed,
                    recipe.SeedPolicy,
                    { .PoseIndex = poseIndex, .OutputIndex = outputIndex, .RepeatIndex = repeatIndex });
                row.EffectiveSamples = output.IsDisplayFrame == true
                                           ? 1
                                           : (output.Samples > 0 ? output.Samples : recipe.ReferenceSettings.Samples);
                const bool hasDifference =
                    isBaselineRow == false && recipe.BaselineKind != GraphComparisonBaselineKind::None;
                row.EstimatedStorageBytes =
                    EstimateExperimentRowStorageBytes(resolvedExtent, recipe.MeasurementSpace, hasDifference);
                if (isBaselineRow == true)
                {
                    poseBaselineRowId = row.RowId;
                }
                else
                {
                    row.BaselineRowId = poseBaselineRowId;
                }
                result.TotalSamples += row.EffectiveSamples;
                result.EstimatedStorageBytes += row.EstimatedStorageBytes;
                result.Rows.append(row);
            }
        }
    }

    // Validate aggregate budgets before dispatch.
    const int32 effectiveMaxRows = recipe.Budgets.MaxRows > 0 && recipe.Budgets.MaxRows <= MAXIMUM_EXPERIMENT_ROWS
                                       ? recipe.Budgets.MaxRows
                                       : MAXIMUM_EXPERIMENT_ROWS;
    if (recipe.Budgets.MaxRows <= 0 || recipe.Budgets.MaxRows > MAXIMUM_EXPERIMENT_ROWS)
    {
        result.Errors.append(QStringLiteral("Over-budget row limit: budget %1 must be between 1 and %2.")
                                 .arg(recipe.Budgets.MaxRows)
                                 .arg(MAXIMUM_EXPERIMENT_ROWS));
    }
    if (result.Rows.size() > effectiveMaxRows)
    {
        result.Errors.append(
            QStringLiteral("Over-budget request: experiment expands to %1 rows, exceeding the "
                           "row budget of %2. Reduce poses, outputs or repetitions, or raise Max rows.")
                .arg(result.Rows.size())
                .arg(effectiveMaxRows));
    }

    const uint64 effectiveMaxSamples =
        recipe.Budgets.MaxTotalSamples > 0 && recipe.Budgets.MaxTotalSamples <= MAXIMUM_EXPERIMENT_TOTAL_SAMPLES
            ? recipe.Budgets.MaxTotalSamples
            : MAXIMUM_EXPERIMENT_TOTAL_SAMPLES;
    if (recipe.Budgets.MaxTotalSamples == 0 || recipe.Budgets.MaxTotalSamples > MAXIMUM_EXPERIMENT_TOTAL_SAMPLES)
    {
        result.Errors.append(QStringLiteral("Over-budget sample limit: budget %1 must be between 1 and %2.")
                                 .arg(recipe.Budgets.MaxTotalSamples)
                                 .arg(MAXIMUM_EXPERIMENT_TOTAL_SAMPLES));
    }
    if (result.TotalSamples > effectiveMaxSamples)
    {
        result.Errors.append(
            QStringLiteral("Over-budget request: experiment totals %1 samples/pixel across %2 rows, exceeding the "
                           "budget of %3 total samples/pixel. Lower Samples, poses or repetitions.")
                .arg(result.TotalSamples)
                .arg(result.Rows.size())
                .arg(effectiveMaxSamples));
    }

    const uint64 effectiveMaxStorageMiB =
        recipe.Budgets.MaxStorageMiB > 0 && recipe.Budgets.MaxStorageMiB <= MAXIMUM_EXPERIMENT_STORAGE_MIB
            ? recipe.Budgets.MaxStorageMiB
            : MAXIMUM_EXPERIMENT_STORAGE_MIB;
    if (recipe.Budgets.MaxStorageMiB == 0 || recipe.Budgets.MaxStorageMiB > MAXIMUM_EXPERIMENT_STORAGE_MIB)
    {
        result.Errors.append(QStringLiteral("Over-budget storage limit: budget %1 MiB must be between 1 and %2 MiB.")
                                 .arg(recipe.Budgets.MaxStorageMiB)
                                 .arg(MAXIMUM_EXPERIMENT_STORAGE_MIB));
    }
    const uint64 maxStorageBytes = effectiveMaxStorageMiB * BYTES_PER_MEBIBYTE;
    if (result.EstimatedStorageBytes > maxStorageBytes)
    {
        result.Errors.append(
            QStringLiteral("Over-budget storage: estimated %1 MiB for %2 rows at %3 × %4 exceeds the %5 MiB budget. "
                           "Reduce Long side, poses or repetitions, or raise Max storage.")
                .arg(FormatBytesAsMiB(result.EstimatedStorageBytes))
                .arg(result.Rows.size())
                .arg(resolvedExtent.width())
                .arg(resolvedExtent.height())
                .arg(effectiveMaxStorageMiB));
    }

    if (recipe.SeedPolicy == ExperimentSeedPolicy::IndependentRepeats && recipe.Repetitions < 2)
    {
        result.Warnings.append(
            QStringLiteral("Independent stochastic repeats with Repetitions = 1 cannot estimate repeat variance. "
                           "Increase Repetitions to at least 2 to report uncertainty."));
    }
    if (recipe.SeedPolicy == ExperimentSeedPolicy::MatchedSamples && recipe.Repetitions > 1)
    {
        result.Warnings.append(
            QStringLiteral("Matched samples repeats %1 paired seeds; use Independent stochastic repeats to "
                           "measure estimator variance across independent draws.")
                .arg(recipe.Repetitions));
    }

    result.IsValid = result.Errors.isEmpty();
    return result;
}

QVector<ExperimentCameraPose> BuildDefaultExperimentPoses(const RenderScene& scene,
                                                          const PreviewStartView* currentViewOrNull)
{
    QVector<ExperimentCameraPose> poses;
    for (qsizetype index = 0; index < scene.Cameras.size() && poses.size() < DEFAULT_EXPERIMENT_POSE_COUNT; ++index)
    {
        const PreviewCamera& camera = scene.Cameras.at(index);
        const math::Vector3d eye = camera.Sample.Pose.Position;
        const math::Vector3 forward = math::Rotate(camera.Sample.Pose.Orientation, math::Vector3{0, 0, -1});
        const math::Vector3 up = math::Rotate(camera.Sample.Pose.Orientation, math::Vector3{0, 1, 0});
        const PreviewStartView view
        {
            .EyeWorld = eye,
            .TargetWorld = eye + math::Vector3d{static_cast<float64>(forward.X),
                                                static_cast<float64>(forward.Y),
                                                static_cast<float64>(forward.Z)},
            .UpWorld = up,
            .VerticalFov = camera.Sample.Lens.VerticalFov,
        };
        if (IsValidPoseView(view) == true)
        {
            const QString name =
                camera.Name.isEmpty() == false ? camera.Name : QStringLiteral("Camera %1").arg(index + 1);
            poses.append({name, view});
        }
    }
    if (poses.size() == DEFAULT_EXPERIMENT_POSE_COUNT)
    {
        return poses;
    }

    PreviewStartView anchor{};
    if (currentViewOrNull != nullptr && IsValidPoseView(*currentViewOrNull) == true)
    {
        anchor = *currentViewOrNull;
    }
    else if (scene.HasStartView == true && IsValidPoseView(scene.StartView) == true)
    {
        anchor = scene.StartView;
    }
    else
    {
        const math::Vector3d center{static_cast<float64>(scene.Center.X),
                                    static_cast<float64>(scene.Center.Y),
                                    static_cast<float64>(scene.Center.Z)};
        const float64 distance =
            math::Max(static_cast<float64>(scene.Radius) * DEFAULT_POSE_DISTANCE_MULTIPLIER, MINIMUM_POSE_DISTANCE);
        anchor.TargetWorld = center;
        anchor.EyeWorld = center + math::Vector3d{0, distance * ELEVATED_PITCH_OFFSET_RATIO, distance};
        anchor.UpWorld = {0, 1, 0};
        anchor.VerticalFov = static_cast<float32>(DEFAULT_POSE_FOV_RADIANS);
    }

    if (poses.isEmpty() == true)
    {
        poses.append({QStringLiteral("Pose 1 (Primary)"), anchor});
    }
    if (poses.size() < DEFAULT_EXPERIMENT_POSE_COUNT)
    {
        const PreviewStartView leftOrbit =
            RotatePoseAroundTarget(anchor, { .AzimuthRadians = LEFT_ORBIT_AZIMUTH_RADIANS, .VerticalLiftRatio = 0 });
        poses.append({QStringLiteral("Pose 2 (Left orbit)"), IsValidPoseView(leftOrbit) == true ? leftOrbit : anchor});
    }
    if (poses.size() < DEFAULT_EXPERIMENT_POSE_COUNT)
    {
        const PreviewStartView rightElevated = RotatePoseAroundTarget(
            anchor,
            { .AzimuthRadians = RIGHT_ORBIT_AZIMUTH_RADIANS, .VerticalLiftRatio = ELEVATED_PITCH_OFFSET_RATIO });
        poses.append({QStringLiteral("Pose 3 (Right elevated)"),
                      IsValidPoseView(rightElevated) == true ? rightElevated : anchor});
    }
    return poses;
}

bool DescribeExperimentPoseView(const RenderScene& scene,
                                const ExperimentCameraPose& pose,
                                uint32 width,
                                uint32 height,
                                renderer::ViewDescription& outView,
                                QString& outError)
{
    EditorCameraController camera;
    if (IsValidPoseView(pose.View) == false ||
        camera.TrySetLookAt(pose.View.EyeWorld, pose.View.TargetWorld, pose.View.UpWorld, pose.View.VerticalFov) ==
            false)
    {
        outError = QStringLiteral("Camera pose '%1' is invalid. Give it distinct eye and target points and a "
                                  "vertical FOV in (0, pi).")
                       .arg(pose.Name);
        return false;
    }
    const PreviewViewOptions options
    {
        .Width = width,
        .Height = height,
        .EditorCameraOrNull = &camera.GetSample(),
        .ShouldUseFiniteFar = true,
        .ShouldUseConventionalDepth = true,
    };
    renderer::ViewDescription candidate;
    if (scene.View(options, candidate, outError) == false)
    {
        return false;
    }
    candidate.WorldGrid.IsVisible = false;
    candidate.Atmosphere = scene.GetAtmosphereForView();
    outView = candidate;
    return true;
}

void EvaluateExperimentTolerances(const ReferenceComparison& comparison,
                                  const ExperimentTolerances& tolerances,
                                  bool isDiagnostic,
                                  QString& outVerdict,
                                  QStringList& outFailures)
{
    outFailures.clear();
    if (isDiagnostic == true)
    {
        outVerdict = QStringLiteral("diagnostic");
        return;
    }
    if (tolerances.HasMaxMae == true && comparison.MeanAbsoluteError > tolerances.MaxMae)
    {
        outFailures.append(
            QStringLiteral("MAE %1 exceeds limit %2").arg(comparison.MeanAbsoluteError).arg(tolerances.MaxMae));
    }
    if (tolerances.HasMaxRmse == true && comparison.RootMeanSquareError > tolerances.MaxRmse)
    {
        outFailures.append(
            QStringLiteral("RMSE %1 exceeds limit %2").arg(comparison.RootMeanSquareError).arg(tolerances.MaxRmse));
    }
    if (tolerances.HasMaxAbsoluteError == true && comparison.MaximumAbsoluteError > tolerances.MaxAbsoluteError)
    {
        outFailures.append(QStringLiteral("Max error %1 exceeds limit %2")
                               .arg(comparison.MaximumAbsoluteError)
                               .arg(tolerances.MaxAbsoluteError));
    }
    if (tolerances.HasMaxRelativeMse == true && comparison.Space == ReferenceComparisonSpace::Linear &&
        comparison.RelativeMeanSquareError > tolerances.MaxRelativeMse)
    {
        outFailures.append(QStringLiteral("Relative MSE %1 exceeds limit %2")
                               .arg(comparison.RelativeMeanSquareError)
                               .arg(tolerances.MaxRelativeMse));
    }
    if (tolerances.HasMinPsnrDb == true && comparison.Space == ReferenceComparisonSpace::Display &&
        comparison.PeakSignalToNoiseRatio < tolerances.MinPsnrDb)
    {
        outFailures.append(QStringLiteral("PSNR %1 dB is below limit %2 dB")
                               .arg(comparison.PeakSignalToNoiseRatio)
                               .arg(tolerances.MinPsnrDb));
    }
    if (tolerances.HasMaxVisiblyDifferentFraction == true &&
        comparison.VisiblyDifferentFraction > tolerances.MaxVisiblyDifferentFraction)
    {
        outFailures.append(QStringLiteral("Visibly different %1 exceeds limit %2")
                               .arg(comparison.VisiblyDifferentFraction)
                               .arg(tolerances.MaxVisiblyDifferentFraction));
    }
    outVerdict = outFailures.isEmpty() == true ? QStringLiteral("pass") : QStringLiteral("fail");
}

ExperimentRawObservations
ComputeGraphRawObservations(BorrowedView<const renderer::RenderGraphCapturePixel> pixels) noexcept
{
    ExperimentRawObservations observations;
    observations.TotalPixels = static_cast<uint64>(pixels.GetSize());
    float64 sumRed = 0;
    float64 sumGreen = 0;
    float64 sumBlue = 0;
    bool hasFinite = false;
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const renderer::RenderGraphCapturePixel& pixel = pixels[index];
        if (pixel.Samples == 0)
        {
            continue;
        }
        ++observations.SampledPixels;
        if (math::IsFinite(pixel.Mean.X) == false || math::IsFinite(pixel.Mean.Y) == false ||
            math::IsFinite(pixel.Mean.Z) == false)
        {
            ++observations.NonFinitePixels;
            continue;
        }
        const float64 red = static_cast<float64>(pixel.Mean.X);
        const float64 green = static_cast<float64>(pixel.Mean.Y);
        const float64 blue = static_cast<float64>(pixel.Mean.Z);
        if (hasFinite == false)
        {
            observations.MinRed = red;
            observations.MinGreen = green;
            observations.MinBlue = blue;
            observations.MaxRed = red;
            observations.MaxGreen = green;
            observations.MaxBlue = blue;
            hasFinite = true;
        }
        else
        {
            observations.MinRed = math::Min(observations.MinRed, red);
            observations.MinGreen = math::Min(observations.MinGreen, green);
            observations.MinBlue = math::Min(observations.MinBlue, blue);
            observations.MaxRed = math::Max(observations.MaxRed, red);
            observations.MaxGreen = math::Max(observations.MaxGreen, green);
            observations.MaxBlue = math::Max(observations.MaxBlue, blue);
        }
        sumRed += red;
        sumGreen += green;
        sumBlue += blue;
        ++observations.FinitePixels;
    }
    if (observations.FinitePixels > 0)
    {
        const float64 count = static_cast<float64>(observations.FinitePixels);
        observations.MeanRed = sumRed / count;
        observations.MeanGreen = sumGreen / count;
        observations.MeanBlue = sumBlue / count;
    }
    return observations;
}

ExperimentRawObservations ComputeReferenceRawObservations(BorrowedView<const renderer::ReferencePixel> pixels) noexcept
{
    ExperimentRawObservations observations;
    observations.TotalPixels = static_cast<uint64>(pixels.GetSize());
    float64 sumRed = 0;
    float64 sumGreen = 0;
    float64 sumBlue = 0;
    bool hasFinite = false;
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const renderer::ReferencePixel& pixel = pixels[index];
        if (pixel.Samples == 0)
        {
            continue;
        }
        ++observations.SampledPixels;
        if (math::IsFinite(pixel.Radiance.X) == false || math::IsFinite(pixel.Radiance.Y) == false ||
            math::IsFinite(pixel.Radiance.Z) == false)
        {
            ++observations.NonFinitePixels;
            continue;
        }
        const float64 red = static_cast<float64>(pixel.Radiance.X);
        const float64 green = static_cast<float64>(pixel.Radiance.Y);
        const float64 blue = static_cast<float64>(pixel.Radiance.Z);
        if (hasFinite == false)
        {
            observations.MinRed = red;
            observations.MinGreen = green;
            observations.MinBlue = blue;
            observations.MaxRed = red;
            observations.MaxGreen = green;
            observations.MaxBlue = blue;
            hasFinite = true;
        }
        else
        {
            observations.MinRed = math::Min(observations.MinRed, red);
            observations.MinGreen = math::Min(observations.MinGreen, green);
            observations.MinBlue = math::Min(observations.MinBlue, blue);
            observations.MaxRed = math::Max(observations.MaxRed, red);
            observations.MaxGreen = math::Max(observations.MaxGreen, green);
            observations.MaxBlue = math::Max(observations.MaxBlue, blue);
        }
        sumRed += red;
        sumGreen += green;
        sumBlue += blue;
        ++observations.FinitePixels;
    }
    if (observations.FinitePixels > 0)
    {
        const float64 count = static_cast<float64>(observations.FinitePixels);
        observations.MeanRed = sumRed / count;
        observations.MeanGreen = sumGreen / count;
        observations.MeanBlue = sumBlue / count;
    }
    return observations;
}

QJsonObject MakeRawObservationsJson(const ExperimentRawObservations& observations)
{
    return QJsonObject{
        {QStringLiteral("totalPixels"), static_cast<qint64>(observations.TotalPixels)},
        {QStringLiteral("sampledPixels"), static_cast<qint64>(observations.SampledPixels)},
        {QStringLiteral("finitePixels"), static_cast<qint64>(observations.FinitePixels)},
        {QStringLiteral("nonFinitePixels"), static_cast<qint64>(observations.NonFinitePixels)},
        {QStringLiteral("minRgb"), QJsonArray{observations.MinRed, observations.MinGreen, observations.MinBlue}},
        {QStringLiteral("maxRgb"), QJsonArray{observations.MaxRed, observations.MaxGreen, observations.MaxBlue}},
        {QStringLiteral("meanRgb"), QJsonArray{observations.MeanRed, observations.MeanGreen, observations.MeanBlue}},
    };
}

QJsonObject CaptureExperimentEnvironmentProvenance(rhi::DeviceHandle device)
{
    QJsonObject deviceObject{
        {QStringLiteral("available"), false},
        {QStringLiteral("backend"), QStringLiteral("Unavailable")},
        {QStringLiteral("adapterName"), QString{}},
        {QStringLiteral("vendorId"), 0},
        {QStringLiteral("deviceId"), 0},
        {QStringLiteral("driverVersion"), 0},
        {QStringLiteral("driverName"), QString{}},
        {QStringLiteral("driverInfo"), QString{}},
    };
    rhi::DeviceInfo information;
    if (rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready)
    {
        deviceObject.insert(QStringLiteral("available"), true);
        deviceObject.insert(QStringLiteral("backend"), DescribeRhiBackend(information.Startup.SelectedBackend));
        deviceObject.insert(QStringLiteral("adapterName"), MakeAdapterString(information.Adapter.Name));
        deviceObject.insert(QStringLiteral("vendorId"), static_cast<qint64>(information.Adapter.VendorId));
        deviceObject.insert(QStringLiteral("deviceId"), static_cast<qint64>(information.Adapter.DeviceId));
        deviceObject.insert(QStringLiteral("driverVersion"), static_cast<qint64>(information.Adapter.DriverVersion));
        deviceObject.insert(QStringLiteral("driverName"), MakeAdapterString(information.Adapter.Driver.Name));
        deviceObject.insert(QStringLiteral("driverInfo"), MakeAdapterString(information.Adapter.Driver.Info));
        deviceObject.insert(QStringLiteral("features"),
                            QJsonObject{
                                {QStringLiteral("portableRaster"), information.Enabled.PortableRaster},
                                {QStringLiteral("compute"), information.Enabled.Compute},
                                {QStringLiteral("rayQueries"), information.Enabled.RayQueries},
                                {QStringLiteral("indirectRendering"), information.Enabled.IndirectRendering},
                            });
    }
    const QString appVersion = QCoreApplication::applicationVersion();
    const QJsonObject toolsObject{
        {QStringLiteral("editorVersion"), appVersion.isEmpty() == false ? appVersion : QStringLiteral("development")},
        {QStringLiteral("qtVersion"), QString::fromLatin1(qVersion())},
        {QStringLiteral("operatingSystem"), QSysInfo::prettyProductName()},
        {QStringLiteral("cpuArchitecture"), QSysInfo::currentCpuArchitecture()},
    };
    return QJsonObject{
        {QStringLiteral("device"), deviceObject},
        {QStringLiteral("tools"), toolsObject},
    };
}

QJsonArray ComputeExperimentRepeatSummary(const QJsonArray& results, ExperimentSeedPolicy policy)
{
    struct GroupBucket final
    {
        QString Key;
        int32 PoseIndex = 0;
        QString PoseName;
        QString Label;
        bool IsBaseline = false;
        int32 CompleteCount = 0;
        int32 FailedCount = 0;
        int32 CancelledCount = 0;
        int32 SkippedCount = 0;
        QVector<float64> RmseValues;
        QVector<float64> MaeValues;
        QVector<float64> TotalMilliseconds;
    };

    QVector<GroupBucket> buckets;
    for (const QJsonValueConstRef value : results)
    {
        const QJsonObject row = value.toObject();
        const int32 poseIndex = row.value(QStringLiteral("poseIndex")).toInt(0);
        const QString poseName = row.value(QStringLiteral("poseName")).toString();
        const QString label = row.value(QStringLiteral("label")).toString();
        const bool isBaseline = row.value(QStringLiteral("isBaseline")).toBool(false);
        const QString key = QStringLiteral("%1|%2|%3").arg(poseIndex).arg(label).arg(isBaseline == true ? 1 : 0);
        qsizetype bucketIndex = -1;
        for (qsizetype index = 0; index < buckets.size(); ++index)
        {
            if (buckets.at(index).Key == key)
            {
                bucketIndex = index;
                break;
            }
        }
        if (bucketIndex < 0)
        {
            bucketIndex = buckets.size();
            buckets.append({key, poseIndex, poseName, label, isBaseline, 0, 0, 0, 0, {}, {}, {}});
        }
        GroupBucket& bucket = buckets[bucketIndex];
        const QString state = row.value(QStringLiteral("state")).toString();
        if (state == QStringLiteral("complete"))
        {
            ++bucket.CompleteCount;
            const QJsonObject metrics = row.value(QStringLiteral("metrics")).toObject();
            if (metrics.value(QStringLiteral("rootMeanSquareError")).isDouble() == true)
            {
                bucket.RmseValues.append(metrics.value(QStringLiteral("rootMeanSquareError")).toDouble());
            }
            if (metrics.value(QStringLiteral("meanAbsoluteError")).isDouble() == true)
            {
                bucket.MaeValues.append(metrics.value(QStringLiteral("meanAbsoluteError")).toDouble());
            }
            const QJsonObject timings = row.value(QStringLiteral("timings")).toObject();
            if (timings.value(QStringLiteral("totalMilliseconds")).isDouble() == true)
            {
                bucket.TotalMilliseconds.append(timings.value(QStringLiteral("totalMilliseconds")).toDouble());
            }
        }
        else if (state == QStringLiteral("failed"))
        {
            ++bucket.FailedCount;
        }
        else if (state == QStringLiteral("cancelled") || state == QStringLiteral("partial"))
        {
            ++bucket.CancelledCount;
        }
        else if (state == QStringLiteral("skipped"))
        {
            ++bucket.SkippedCount;
        }
    }

    const auto summarizeSeries = [](const QVector<float64>& samples, bool shouldComputeUncertainty) {
        QJsonObject summary{
            {QStringLiteral("count"), static_cast<qint64>(samples.size())},
        };
        if (samples.isEmpty() == true)
        {
            return summary;
        }
        float64 sum = 0;
        for (const float64 sample : samples)
        {
            sum += sample;
        }
        const float64 mean = sum / static_cast<float64>(samples.size());
        summary.insert(QStringLiteral("mean"), mean);
        if (shouldComputeUncertainty == true && samples.size() >= 2)
        {
            float64 squaredDeviationSum = 0;
            for (const float64 sample : samples)
            {
                const float64 delta = sample - mean;
                squaredDeviationSum += delta * delta;
            }
            const float64 sampleVariance = squaredDeviationSum / static_cast<float64>(samples.size() - 1);
            const float64 standardDeviation = math::Sqrt(sampleVariance);
            const float64 standardError = standardDeviation / math::Sqrt(static_cast<float64>(samples.size()));
            summary.insert(QStringLiteral("sampleStandardDeviation"), standardDeviation);
            summary.insert(QStringLiteral("standardError"), standardError);
        }
        return summary;
    };

    const bool isIndependent = policy == ExperimentSeedPolicy::IndependentRepeats;
    QJsonArray summaryArray;
    for (const GroupBucket& bucket : buckets)
    {
        QJsonObject entry{
            {QStringLiteral("policy"), GetExperimentSeedPolicyName(policy)},
            {QStringLiteral("comparisonKind"),
             isIndependent == true ? QStringLiteral("independent_stochastic_repeats")
                                   : QStringLiteral("matched_sample_comparison")},
            {QStringLiteral("poseIndex"), bucket.PoseIndex},
            {QStringLiteral("poseName"), bucket.PoseName},
            {QStringLiteral("label"), bucket.Label},
            {QStringLiteral("isBaseline"), bucket.IsBaseline},
            {QStringLiteral("completeRepeats"), bucket.CompleteCount},
            {QStringLiteral("failedRepeats"), bucket.FailedCount},
            {QStringLiteral("cancelledRepeats"), bucket.CancelledCount},
            {QStringLiteral("skippedRepeats"), bucket.SkippedCount},
        };
        if (bucket.RmseValues.isEmpty() == false)
        {
            entry.insert(QStringLiteral("rootMeanSquareError"), summarizeSeries(bucket.RmseValues, isIndependent));
        }
        if (bucket.MaeValues.isEmpty() == false)
        {
            entry.insert(QStringLiteral("meanAbsoluteError"), summarizeSeries(bucket.MaeValues, isIndependent));
        }
        if (bucket.TotalMilliseconds.isEmpty() == false)
        {
            entry.insert(QStringLiteral("totalMilliseconds"), summarizeSeries(bucket.TotalMilliseconds, isIndependent));
        }
        summaryArray.append(entry);
    }
    return summaryArray;
}

QJsonArray CompareExperimentProvenance(const QJsonObject& originalManifest,
                                       const QJsonObject& currentProvenance,
                                       const QString& repeatedRowId)
{
    QJsonArray changes;
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("worldPath"),
                           originalManifest.value(QStringLiteral("worldPath")).toString(),
                           currentProvenance.value(QStringLiteral("worldPath")).toString());
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("worldFileSha256"),
                           originalManifest.value(QStringLiteral("worldFileSha256")).toString(),
                           currentProvenance.value(QStringLiteral("worldFileSha256")).toString());
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("sceneIdentity"),
                           originalManifest.value(QStringLiteral("sceneIdentity")).toString(),
                           currentProvenance.value(QStringLiteral("sceneIdentity")).toString());
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("sceneAssetsIdentity"),
                           originalManifest.value(QStringLiteral("sceneAssetsIdentity")).toString(),
                           currentProvenance.value(QStringLiteral("sceneAssetsIdentity")).toString());
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("graphGeneration"),
                           originalManifest.value(QStringLiteral("graphGeneration")).toString(),
                           currentProvenance.value(QStringLiteral("graphGeneration")).toString());
    RecordProvenanceChange(changes,
                           QStringLiteral("input"),
                           QStringLiteral("graphSourceSha256"),
                           originalManifest.value(QStringLiteral("graphSourceSha256")).toString(),
                           currentProvenance.value(QStringLiteral("graphSourceSha256")).toString());

    if (repeatedRowId.isEmpty() == false)
    {
        QString previousPackageSha;
        QJsonObject previousBindings;
        for (const QJsonValueConstRef value : originalManifest.value(QStringLiteral("results")).toArray())
        {
            const QJsonObject row = value.toObject();
            if (row.value(QStringLiteral("rowId")).toString() == repeatedRowId)
            {
                previousPackageSha = row.value(QStringLiteral("cookedPackageSha256")).toString();
                previousBindings = row.value(QStringLiteral("bindings")).toObject();
                break;
            }
        }
        const QString currentPackageSha = currentProvenance.value(QStringLiteral("cookedPackageSha256")).toString();
        if (previousPackageSha.isEmpty() == false && currentPackageSha.isEmpty() == false)
        {
            RecordProvenanceChange(changes,
                                   QStringLiteral("input"),
                                   QStringLiteral("cookedPackageSha256"),
                                   previousPackageSha,
                                   currentPackageSha);
            // Results saved before providers were recorded compare as "(none)" only when this package has some.
            RecordProvenanceChange(
                changes,
                QStringLiteral("input"),
                QStringLiteral("queryProviders"),
                DescribeQueryProviders(previousBindings.value(QStringLiteral("queryProviders")).toObject()),
                DescribeQueryProviders(currentProvenance.value(QStringLiteral("bindings"))
                                           .toObject()
                                           .value(QStringLiteral("queryProviders"))
                                           .toObject()));
        }
    }

    const QJsonObject originalDevice =
        originalManifest.value(QStringLiteral("environment")).toObject().value(QStringLiteral("device")).toObject();
    const QJsonObject currentDevice =
        currentProvenance.value(QStringLiteral("environment")).toObject().value(QStringLiteral("device")).toObject();
    if (originalDevice.isEmpty() == false || currentDevice.isEmpty() == false)
    {
        const bool isCurrentAvailable = currentDevice.value(QStringLiteral("available")).toBool(false);
        if (isCurrentAvailable == false)
        {
            RecordProvenanceChange(changes,
                                   QStringLiteral("device"),
                                   QStringLiteral("deviceAvailability"),
                                   QStringLiteral("available"),
                                   QStringLiteral("unavailable"));
        }
        RecordProvenanceChange(changes,
                               QStringLiteral("device"),
                               QStringLiteral("device.backend"),
                               originalDevice.value(QStringLiteral("backend")).toString(),
                               currentDevice.value(QStringLiteral("backend")).toString());
        RecordProvenanceChange(changes,
                               QStringLiteral("device"),
                               QStringLiteral("device.adapterName"),
                               originalDevice.value(QStringLiteral("adapterName")).toString(),
                               currentDevice.value(QStringLiteral("adapterName")).toString());
        RecordProvenanceChange(changes,
                               QStringLiteral("device"),
                               QStringLiteral("device.driverInfo"),
                               originalDevice.value(QStringLiteral("driverInfo")).toString(),
                               currentDevice.value(QStringLiteral("driverInfo")).toString());
    }

    const QJsonObject originalTools =
        originalManifest.value(QStringLiteral("environment")).toObject().value(QStringLiteral("tools")).toObject();
    const QJsonObject currentTools =
        currentProvenance.value(QStringLiteral("environment")).toObject().value(QStringLiteral("tools")).toObject();
    if (originalTools.isEmpty() == false && currentTools.isEmpty() == false)
    {
        RecordProvenanceChange(changes,
                               QStringLiteral("tool"),
                               QStringLiteral("tools.editorVersion"),
                               originalTools.value(QStringLiteral("editorVersion")).toString(),
                               currentTools.value(QStringLiteral("editorVersion")).toString());
        RecordProvenanceChange(changes,
                               QStringLiteral("tool"),
                               QStringLiteral("tools.qtVersion"),
                               originalTools.value(QStringLiteral("qtVersion")).toString(),
                               currentTools.value(QStringLiteral("qtVersion")).toString());
    }
    return changes;
}

QJsonObject SerializeExperimentRecipe(const ExperimentRecipe& recipe)
{
    QJsonArray posesArray;
    for (const ExperimentCameraPose& pose : recipe.Poses)
    {
        posesArray.append(QJsonObject{
            {QStringLiteral("name"), pose.Name},
            {QStringLiteral("camera"), MakeStartViewJson(pose.View)},
        });
    }
    QJsonArray outputsArray;
    for (const ExperimentOutputSpec& output : recipe.Outputs)
    {
        outputsArray.append(QJsonObject{
            {QStringLiteral("hasSavedTarget"), output.HasSavedTarget},
            {QStringLiteral("library"), output.Target.Library},
            {QStringLiteral("projectFolder"), output.Target.ProjectFolder},
            {QStringLiteral("configuration"), output.Target.Configuration},
            {QStringLiteral("output"), output.Target.Output},
            {QStringLiteral("isRootConfiguration"), output.Target.IsRootConfiguration},
            {QStringLiteral("isDisplayFrame"), output.IsDisplayFrame},
            {QStringLiteral("outputSpace"), GetExperimentMeasurementSpaceName(output.OutputSpace)},
            {QStringLiteral("samples"), static_cast<qint64>(output.Samples)},
            {QStringLiteral("expectedBounces"), static_cast<qint64>(output.ExpectedBounces)},
        });
    }
    QJsonObject extentObject;
    if (recipe.ExplicitExtent.isValid() == true && recipe.ExplicitExtent.isEmpty() == false)
    {
        extentObject.insert(QStringLiteral("width"), recipe.ExplicitExtent.width());
        extentObject.insert(QStringLiteral("height"), recipe.ExplicitExtent.height());
    }
    const QJsonObject metricsObject{
        {QStringLiteral("mae"), recipe.Metrics.HasMae},
        {QStringLiteral("rmse"), recipe.Metrics.HasRmse},
        {QStringLiteral("maxError"), recipe.Metrics.HasMaxError},
        {QStringLiteral("luminanceBias"), recipe.Metrics.HasLuminanceBias},
        {QStringLiteral("relativeMse"), recipe.Metrics.HasRelativeMse},
        {QStringLiteral("psnr"), recipe.Metrics.HasPsnr},
        {QStringLiteral("visiblyDifferent"), recipe.Metrics.HasVisiblyDifferent},
        {QStringLiteral("timing"), recipe.Metrics.HasTiming},
    };
    QJsonObject tolerancesObject;
    if (recipe.Tolerances.HasMaxMae == true)
    {
        tolerancesObject.insert(QStringLiteral("maxMae"), recipe.Tolerances.MaxMae);
    }
    if (recipe.Tolerances.HasMaxRmse == true)
    {
        tolerancesObject.insert(QStringLiteral("maxRmse"), recipe.Tolerances.MaxRmse);
    }
    if (recipe.Tolerances.HasMaxAbsoluteError == true)
    {
        tolerancesObject.insert(QStringLiteral("maxAbsoluteError"), recipe.Tolerances.MaxAbsoluteError);
    }
    if (recipe.Tolerances.HasMaxRelativeMse == true)
    {
        tolerancesObject.insert(QStringLiteral("maxRelativeMse"), recipe.Tolerances.MaxRelativeMse);
    }
    if (recipe.Tolerances.HasMinPsnrDb == true)
    {
        tolerancesObject.insert(QStringLiteral("minPsnrDb"), recipe.Tolerances.MinPsnrDb);
    }
    if (recipe.Tolerances.HasMaxVisiblyDifferentFraction == true)
    {
        tolerancesObject.insert(QStringLiteral("maxVisiblyDifferentFraction"),
                                recipe.Tolerances.MaxVisiblyDifferentFraction);
    }
    return QJsonObject{
        {QStringLiteral("schemaVersion"), EXPERIMENT_RECIPE_SCHEMA_VERSION},
        {QStringLiteral("name"), recipe.Name},
        {QStringLiteral("worldPath"), recipe.WorldPath},
        {QStringLiteral("worldFileSha256"), recipe.WorldFileSha256},
        {QStringLiteral("baseline"),
         QJsonObject{
             {QStringLiteral("kind"), GetGraphComparisonBaselineName(recipe.BaselineKind)},
             {QStringLiteral("outputIndex"), recipe.BaselineOutputIndex},
             {QStringLiteral("displayImagePath"), recipe.BaselineDisplayImagePath},
         }},
        {QStringLiteral("reference"),
         QJsonObject{
             {QStringLiteral("longSide"), static_cast<qint64>(recipe.ReferenceSettings.LongSide)},
             {QStringLiteral("samples"), static_cast<qint64>(recipe.ReferenceSettings.Samples)},
             {QStringLiteral("maxDepth"), static_cast<qint64>(recipe.ReferenceSettings.MaxDepth)},
             {QStringLiteral("traversal"), DescribeReferenceTraversal(recipe.ReferenceSettings.Traversal)},
             {QStringLiteral("centerRays"), recipe.ReferenceSettings.ShouldCenterRays},
         }},
        {QStringLiteral("explicitExtent"), extentObject},
        {QStringLiteral("measurementSpace"), GetExperimentMeasurementSpaceName(recipe.MeasurementSpace)},
        {QStringLiteral("seedPolicy"), GetExperimentSeedPolicyName(recipe.SeedPolicy)},
        {QStringLiteral("baseSeed"), QString::number(recipe.BaseSeed)},
        {QStringLiteral("repetitions"), static_cast<qint64>(recipe.Repetitions)},
        {QStringLiteral("metrics"), metricsObject},
        {QStringLiteral("tolerances"), tolerancesObject},
        {QStringLiteral("budgets"),
         QJsonObject{
             {QStringLiteral("maxRows"), recipe.Budgets.MaxRows},
             {QStringLiteral("maxTotalSamples"), static_cast<qint64>(recipe.Budgets.MaxTotalSamples)},
             {QStringLiteral("maxStorageMiB"), static_cast<qint64>(recipe.Budgets.MaxStorageMiB)},
         }},
        {QStringLiteral("poses"), posesArray},
        {QStringLiteral("outputs"), outputsArray},
    };
}

bool ParseExperimentRecipe(const QJsonObject& object, ExperimentRecipe& outRecipe, QString& outError)
{
    const int32 version = object.value(QStringLiteral("schemaVersion")).toInt(0);
    if (version != EXPERIMENT_RECIPE_SCHEMA_VERSION)
    {
        outError = QStringLiteral("Unsupported experiment recipe schema version %1; expected %2.")
                       .arg(version)
                       .arg(EXPERIMENT_RECIPE_SCHEMA_VERSION);
        return false;
    }
    ExperimentRecipe parsed;
    parsed.Name = object.value(QStringLiteral("name")).toString();
    parsed.WorldPath = object.value(QStringLiteral("worldPath")).toString();
    parsed.WorldFileSha256 = object.value(QStringLiteral("worldFileSha256")).toString();

    const QJsonObject baselineObject = object.value(QStringLiteral("baseline")).toObject();
    if (TryParseBaselineKind(baselineObject.value(QStringLiteral("kind")).toString(), parsed.BaselineKind) == false)
    {
        outError = QStringLiteral("Unknown baseline kind in experiment recipe.");
        return false;
    }
    parsed.BaselineOutputIndex = baselineObject.value(QStringLiteral("outputIndex")).toInt(0);
    parsed.BaselineDisplayImagePath = baselineObject.value(QStringLiteral("displayImagePath")).toString();

    const QJsonObject referenceObject = object.value(QStringLiteral("reference")).toObject();
    parsed.ReferenceSettings.LongSide = static_cast<uint32>(
        referenceObject.value(QStringLiteral("longSide")).toInteger(static_cast<qint64>(DEFAULT_REFERENCE_LONG_SIDE)));
    parsed.ReferenceSettings.Samples = static_cast<uint32>(
        referenceObject.value(QStringLiteral("samples")).toInteger(static_cast<qint64>(DEFAULT_REFERENCE_SAMPLES)));
    parsed.ReferenceSettings.MaxDepth = static_cast<uint32>(
        referenceObject.value(QStringLiteral("maxDepth")).toInteger(static_cast<qint64>(DEFAULT_REFERENCE_DEPTH)));
    parsed.ReferenceSettings.ShouldCenterRays = referenceObject.value(QStringLiteral("centerRays")).toBool(false);
    const QString traversalText = referenceObject.value(QStringLiteral("traversal")).toString();
    if (traversalText.isEmpty() == false &&
        TryParseReferenceTraversal(traversalText, parsed.ReferenceSettings.Traversal) == false)
    {
        outError = QStringLiteral("Unknown RT1 traversal '%1' in experiment recipe.").arg(traversalText);
        return false;
    }

    const QJsonObject extentObject = object.value(QStringLiteral("explicitExtent")).toObject();
    if (extentObject.isEmpty() == false)
    {
        parsed.ExplicitExtent = QSize(extentObject.value(QStringLiteral("width")).toInt(0),
                                      extentObject.value(QStringLiteral("height")).toInt(0));
    }

    if (TryParseExperimentMeasurementSpace(object.value(QStringLiteral("measurementSpace")).toString(),
                                           parsed.MeasurementSpace) == false)
    {
        outError = QStringLiteral("Unknown measurementSpace in experiment recipe.");
        return false;
    }
    if (TryParseExperimentSeedPolicy(object.value(QStringLiteral("seedPolicy")).toString(), parsed.SeedPolicy) == false)
    {
        outError = QStringLiteral("Unknown seedPolicy in experiment recipe.");
        return false;
    }

    const QJsonValue seedValue = object.value(QStringLiteral("baseSeed"));
    bool isSeedParsed = false;
    if (seedValue.isString() == true)
    {
        parsed.BaseSeed = seedValue.toString().toULongLong(&isSeedParsed);
    }
    else if (seedValue.isDouble() == true)
    {
        const qint64 signedSeed = seedValue.toInteger(-1);
        if (signedSeed >= 0)
        {
            parsed.BaseSeed = static_cast<uint64>(signedSeed);
            isSeedParsed = true;
        }
    }
    if (isSeedParsed == false)
    {
        outError = QStringLiteral("Invalid baseSeed in experiment recipe.");
        return false;
    }
    parsed.ReferenceSettings.Seed = parsed.BaseSeed;

    const qint64 repetitions = object.value(QStringLiteral("repetitions")).toInteger(1);
    parsed.Repetitions = repetitions > 0 ? static_cast<uint32>(repetitions) : 0;

    const QJsonObject metricsObject = object.value(QStringLiteral("metrics")).toObject();
    if (metricsObject.isEmpty() == false)
    {
        parsed.Metrics.HasMae = metricsObject.value(QStringLiteral("mae")).toBool(true);
        parsed.Metrics.HasRmse = metricsObject.value(QStringLiteral("rmse")).toBool(true);
        parsed.Metrics.HasMaxError = metricsObject.value(QStringLiteral("maxError")).toBool(true);
        parsed.Metrics.HasLuminanceBias = metricsObject.value(QStringLiteral("luminanceBias")).toBool(true);
        parsed.Metrics.HasRelativeMse = metricsObject.value(QStringLiteral("relativeMse")).toBool(false);
        parsed.Metrics.HasPsnr = metricsObject.value(QStringLiteral("psnr")).toBool(false);
        parsed.Metrics.HasVisiblyDifferent = metricsObject.value(QStringLiteral("visiblyDifferent")).toBool(true);
        parsed.Metrics.HasTiming = metricsObject.value(QStringLiteral("timing")).toBool(true);
    }

    const QJsonObject tolerancesObject = object.value(QStringLiteral("tolerances")).toObject();
    if (tolerancesObject.contains(QStringLiteral("maxMae")) == true)
    {
        parsed.Tolerances.HasMaxMae = true;
        parsed.Tolerances.MaxMae = tolerancesObject.value(QStringLiteral("maxMae")).toDouble(-1);
    }
    if (tolerancesObject.contains(QStringLiteral("maxRmse")) == true)
    {
        parsed.Tolerances.HasMaxRmse = true;
        parsed.Tolerances.MaxRmse = tolerancesObject.value(QStringLiteral("maxRmse")).toDouble(-1);
    }
    if (tolerancesObject.contains(QStringLiteral("maxAbsoluteError")) == true)
    {
        parsed.Tolerances.HasMaxAbsoluteError = true;
        parsed.Tolerances.MaxAbsoluteError = tolerancesObject.value(QStringLiteral("maxAbsoluteError")).toDouble(-1);
    }
    if (tolerancesObject.contains(QStringLiteral("maxRelativeMse")) == true)
    {
        parsed.Tolerances.HasMaxRelativeMse = true;
        parsed.Tolerances.MaxRelativeMse = tolerancesObject.value(QStringLiteral("maxRelativeMse")).toDouble(-1);
    }
    if (tolerancesObject.contains(QStringLiteral("minPsnrDb")) == true)
    {
        parsed.Tolerances.HasMinPsnrDb = true;
        parsed.Tolerances.MinPsnrDb = tolerancesObject.value(QStringLiteral("minPsnrDb")).toDouble(-1);
    }
    if (tolerancesObject.contains(QStringLiteral("maxVisiblyDifferentFraction")) == true)
    {
        parsed.Tolerances.HasMaxVisiblyDifferentFraction = true;
        parsed.Tolerances.MaxVisiblyDifferentFraction =
            tolerancesObject.value(QStringLiteral("maxVisiblyDifferentFraction")).toDouble(-1);
    }

    const QJsonObject budgetsObject = object.value(QStringLiteral("budgets")).toObject();
    if (budgetsObject.isEmpty() == false)
    {
        parsed.Budgets.MaxRows = budgetsObject.value(QStringLiteral("maxRows")).toInt(DEFAULT_EXPERIMENT_MAX_ROWS);
        const qint64 maxSamples = budgetsObject.value(QStringLiteral("maxTotalSamples"))
                                      .toInteger(static_cast<qint64>(DEFAULT_EXPERIMENT_MAX_TOTAL_SAMPLES));
        parsed.Budgets.MaxTotalSamples = maxSamples > 0 ? static_cast<uint64>(maxSamples) : 0;
        const qint64 maxStorage = budgetsObject.value(QStringLiteral("maxStorageMiB"))
                                      .toInteger(static_cast<qint64>(DEFAULT_EXPERIMENT_MAX_STORAGE_MIB));
        parsed.Budgets.MaxStorageMiB = maxStorage > 0 ? static_cast<uint64>(maxStorage) : 0;
    }

    const QJsonArray posesArray = object.value(QStringLiteral("poses")).toArray();
    for (const QJsonValueConstRef value : posesArray)
    {
        const QJsonObject poseObject = value.toObject();
        PreviewStartView view;
        if (TryParseStartView(poseObject.value(QStringLiteral("camera")).toObject(), view) == false)
        {
            outError = QStringLiteral("Invalid camera pose '%1' in experiment recipe.")
                           .arg(poseObject.value(QStringLiteral("name")).toString());
            return false;
        }
        parsed.Poses.append({poseObject.value(QStringLiteral("name")).toString(), view});
    }

    const QJsonArray outputsArray = object.value(QStringLiteral("outputs")).toArray();
    for (const QJsonValueConstRef value : outputsArray)
    {
        const QJsonObject outputObject = value.toObject();
        ExperimentOutputSpec output;
        output.HasSavedTarget = outputObject.value(QStringLiteral("hasSavedTarget")).toBool(false);
        output.Target.ProjectFolder = outputObject.value(QStringLiteral("projectFolder")).toString();
        output.Target.Library = outputObject.value(QStringLiteral("library")).toString();
        output.Target.Configuration = outputObject.value(QStringLiteral("configuration")).toString();
        output.Target.Output = outputObject.value(QStringLiteral("output")).toString();
        output.Target.IsRootConfiguration = outputObject.value(QStringLiteral("isRootConfiguration")).toBool(true);
        output.IsDisplayFrame = outputObject.value(QStringLiteral("isDisplayFrame")).toBool(false);
        const QString spaceText = outputObject.value(QStringLiteral("outputSpace")).toString();
        if (spaceText.isEmpty() == false && TryParseExperimentMeasurementSpace(spaceText, output.OutputSpace) == false)
        {
            outError = QStringLiteral("Unknown outputSpace '%1' in experiment recipe.").arg(spaceText);
            return false;
        }
        const qint64 samples = outputObject.value(QStringLiteral("samples")).toInteger(0);
        const qint64 bounces = outputObject.value(QStringLiteral("expectedBounces")).toInteger(0);
        output.Samples = samples > 0 ? static_cast<uint32>(samples) : 0;
        output.ExpectedBounces = bounces > 0 ? static_cast<uint32>(bounces) : 0;
        parsed.Outputs.append(output);
    }

    outRecipe = Move(parsed);
    return true;
}

bool SaveExperimentRecipeFile(const QString& path, const ExperimentRecipe& recipe, QString& outError)
{
    QSaveFile file(path);
    const QByteArray bytes = QJsonDocument(SerializeExperimentRecipe(recipe)).toJson(QJsonDocument::Indented);
    if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outError = QStringLiteral("Could not save experiment recipe %1: %2. Choose a writable location.")
                       .arg(path, file.errorString());
        return false;
    }
    return true;
}

bool LoadExperimentRecipeFile(const QString& path, ExperimentRecipe& outRecipe, QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open experiment recipe %1: %2.").arg(path, file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(MAXIMUM_EXPERIMENT_RECIPE_BYTES + 1);
    if (bytes.size() > MAXIMUM_EXPERIMENT_RECIPE_BYTES)
    {
        outError = QStringLiteral("Experiment recipe %1 exceeds the %2-byte size limit.")
                       .arg(path)
                       .arg(MAXIMUM_EXPERIMENT_RECIPE_BYTES);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outError = QStringLiteral("Experiment recipe %1 is not valid JSON: %2.").arg(path, parseError.errorString());
        return false;
    }
    return ParseExperimentRecipe(document.object(), outRecipe, outError);
}

QString ComputeFileSha256Hex(const QString& path)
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
    return QString::fromLatin1(hash.result().toHex());
}
} // namespace ludus::editor
