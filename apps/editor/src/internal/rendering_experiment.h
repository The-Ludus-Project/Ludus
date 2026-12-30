#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/device.h>

#include "internal/graph_comparison_run.h"
#include "internal/reference_comparison.h"
#include "internal/render_graph_library_capture.h"
#include "internal/render_scene.h"
#include "internal/viewport_reference_capture.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// Schema version of a saved `.luexperiment.json` recipe file.
inline constexpr foundation::int32 EXPERIMENT_RECIPE_SCHEMA_VERSION = 1;
/// Schema version of a saved experiment `comparison.json` result manifest.
inline constexpr foundation::int32 EXPERIMENT_RESULT_SCHEMA_VERSION = 2;
/// Maximum camera poses admitted by one rendering experiment recipe.
inline constexpr foundation::int32 MAXIMUM_EXPERIMENT_POSES = 16;
/// Maximum outputs admitted by one rendering experiment recipe.
inline constexpr foundation::int32 MAXIMUM_EXPERIMENT_OUTPUTS = MAXIMUM_GRAPH_COMPARISON_CANDIDATES;
/// Maximum repetitions admitted by one rendering experiment recipe.
inline constexpr foundation::int32 MAXIMUM_EXPERIMENT_REPETITIONS = 16;
/// Hard ceiling on total planned rows in one experiment run.
inline constexpr foundation::int32 MAXIMUM_EXPERIMENT_ROWS = 64;
/// Hard ceiling on total requested samples per pixel summed across all planned rows.
inline constexpr foundation::uint64 MAXIMUM_EXPERIMENT_TOTAL_SAMPLES = 262'144;
/// Hard ceiling on estimated result storage for one experiment run, in MiB.
inline constexpr foundation::uint64 MAXIMUM_EXPERIMENT_STORAGE_MIB = 1024;
/// Default user-editable row budget for a new recipe.
inline constexpr foundation::int32 DEFAULT_EXPERIMENT_MAX_ROWS = 32;
/// Default user-editable total samples-per-pixel budget for a new recipe.
inline constexpr foundation::uint64 DEFAULT_EXPERIMENT_MAX_TOTAL_SAMPLES = 65'536;
/// Default user-editable storage budget for a new recipe, in MiB.
inline constexpr foundation::uint64 DEFAULT_EXPERIMENT_MAX_STORAGE_MIB = 256;
/// Default fixed base seed for deterministic experiment runs.
inline constexpr foundation::uint64 DEFAULT_EXPERIMENT_SEED = 1;
/// Default number of camera poses generated for the three-pose World sweep preset.
inline constexpr foundation::int32 DEFAULT_EXPERIMENT_POSE_COUNT = 3;
/// Maximum size in bytes of an admitted `.luexperiment.json` recipe file.
inline constexpr qint64 MAXIMUM_EXPERIMENT_RECIPE_BYTES = qint64{1024} * 1024;

/// Quantity and unit space in which experiment outputs are measured and compared.
enum class ExperimentMeasurementSpace : foundation::uint8
{
    /// Scene-linear RGB radiance from accumulating linear captures (`.lurgcap` / `.luhdr`).
    LinearRadiance,
    /// Display-encoded sRGB values in [0, 1] from display PNG / raster frame captures.
    DisplaySrgb,
    /// Dimensionless relative power; incompatible with radiance or display sRGB without an explicit conversion.
    RelativePower,
};

/// How per-row random seeds are assigned across outputs and repetitions.
enum class ExperimentSeedPolicy : foundation::uint8
{
    /// Baseline and candidates share identical per-pose sample addresses (same seed per pose and repeat),
    /// isolating algorithmic or traversal differences from Monte Carlo noise.
    MatchedSamples,
    /// Every repeat and variant receives an independent deterministic seed stream for stochastic uncertainty
    /// estimation (mean and sample standard deviation across repeats).
    IndependentRepeats,
};

/// One saved camera pose in a rendering experiment recipe.
struct ExperimentCameraPose final
{
    QString Name;
    PreviewStartView View{};
};

/// One baseline or candidate output route in a rendering experiment recipe.
struct ExperimentOutputSpec final
{
    RenderGraphCaptureTarget Target{};
    bool HasSavedTarget = false;
    bool IsDisplayFrame = false;
    ExperimentMeasurementSpace OutputSpace = ExperimentMeasurementSpace::LinearRadiance;
    foundation::uint32 Samples = 0;
    foundation::uint32 ExpectedBounces = 0;
};

/// Metrics selected for preview, evaluation and reporting.
struct ExperimentMetricSelection final
{
    bool HasMae = true;
    bool HasRmse = true;
    bool HasMaxError = true;
    bool HasLuminanceBias = true;
    bool HasRelativeMse = true;
    bool HasPsnr = false;
    bool HasVisiblyDifferent = true;
    bool HasTiming = true;
};

/// Optional pass/fail thresholds on measured comparison metrics.
struct ExperimentTolerances final
{
    bool HasMaxMae = false;
    foundation::float64 MaxMae = 0;
    bool HasMaxRmse = false;
    foundation::float64 MaxRmse = 0;
    bool HasMaxAbsoluteError = false;
    foundation::float64 MaxAbsoluteError = 0;
    bool HasMaxRelativeMse = false;
    foundation::float64 MaxRelativeMse = 0;
    bool HasMinPsnrDb = false;
    foundation::float64 MinPsnrDb = 0;
    bool HasMaxVisiblyDifferentFraction = false;
    foundation::float64 MaxVisiblyDifferentFraction = 0;
};

/// Explicit pre-dispatch work and storage bounds for one experiment run.
struct ExperimentBudgets final
{
    foundation::int32 MaxRows = DEFAULT_EXPERIMENT_MAX_ROWS;
    foundation::uint64 MaxTotalSamples = DEFAULT_EXPERIMENT_MAX_TOTAL_SAMPLES;
    foundation::uint64 MaxStorageMiB = DEFAULT_EXPERIMENT_MAX_STORAGE_MIB;
};

/// Reusable, editable rendering experiment recipe saved separately from immutable run results.
struct ExperimentRecipe final
{
    QString Name;
    QString WorldPath;
    QString WorldFileSha256;
    GraphComparisonBaselineKind BaselineKind = GraphComparisonBaselineKind::FirstCandidate;
    QString BaselineDisplayImagePath;
    foundation::int32 BaselineOutputIndex = 0;
    ViewportReferenceSettings ReferenceSettings{};
    QSize ExplicitExtent;
    ExperimentMeasurementSpace MeasurementSpace = ExperimentMeasurementSpace::LinearRadiance;
    ExperimentSeedPolicy SeedPolicy = ExperimentSeedPolicy::MatchedSamples;
    foundation::uint64 BaseSeed = DEFAULT_EXPERIMENT_SEED;
    foundation::uint32 Repetitions = 1;
    ExperimentMetricSelection Metrics{};
    ExperimentTolerances Tolerances{};
    ExperimentBudgets Budgets{};
    QVector<ExperimentCameraPose> Poses;
    QVector<ExperimentOutputSpec> Outputs;
};

/// One concrete row expanded from a validated ExperimentRecipe before GPU dispatch.
struct ExperimentPlannedRow final
{
    QString RowId;
    foundation::int32 PoseIndex = 0;
    QString PoseName;
    ExperimentCameraPose Pose;
    foundation::int32 OutputIndex = 0;
    ExperimentOutputSpec Output;
    bool IsBaseline = false;
    bool IsReferenceBaseline = false;
    foundation::int32 RepeatIndex = 0;
    foundation::uint32 RepeatCount = 1;
    ExperimentSeedPolicy SeedPolicy = ExperimentSeedPolicy::MatchedSamples;
    foundation::uint64 Seed = DEFAULT_EXPERIMENT_SEED;
    foundation::uint32 EffectiveSamples = 0;
    foundation::uint64 EstimatedStorageBytes = 0;
    QString BaselineRowId;
    QByteArray SourceIdentity{};
};

/// Result of pre-dispatch recipe validation and row expansion.
struct ExperimentValidationResult final
{
    bool IsValid = false;
    QStringList Errors;
    QStringList Warnings;
    QVector<ExperimentPlannedRow> Rows;
    foundation::uint64 TotalSamples = 0;
    foundation::uint64 EstimatedStorageBytes = 0;
    QSize ResolvedExtent;
};

/// Raw numerical summary computed directly from an unencoded linear pixel buffer.
struct ExperimentRawObservations final
{
    foundation::uint64 TotalPixels = 0;
    foundation::uint64 SampledPixels = 0;
    foundation::uint64 FinitePixels = 0;
    foundation::uint64 NonFinitePixels = 0;
    foundation::float64 MinRed = 0;
    foundation::float64 MinGreen = 0;
    foundation::float64 MinBlue = 0;
    foundation::float64 MaxRed = 0;
    foundation::float64 MaxGreen = 0;
    foundation::float64 MaxBlue = 0;
    foundation::float64 MeanRed = 0;
    foundation::float64 MeanGreen = 0;
    foundation::float64 MeanBlue = 0;
};

/// Canonical manifest string for a measurement space: "linear_radiance", "display_srgb" or "relative_power".
[[nodiscard]] QString GetExperimentMeasurementSpaceName(ExperimentMeasurementSpace space);
/// Parse a canonical measurement space string. Failure leaves outSpace unchanged.
[[nodiscard]] bool TryParseExperimentMeasurementSpace(const QString& text, ExperimentMeasurementSpace& outSpace);
/// Human-readable quantity and unit description for a measurement space.
[[nodiscard]] QString DescribeExperimentMeasurementUnits(ExperimentMeasurementSpace space);

/// Canonical manifest string for a seed policy: "matched_samples" or "independent_repeats".
[[nodiscard]] QString GetExperimentSeedPolicyName(ExperimentSeedPolicy policy);
/// Parse a canonical seed policy string. Failure leaves outPolicy unchanged.
[[nodiscard]] bool TryParseExperimentSeedPolicy(const QString& text, ExperimentSeedPolicy& outPolicy);
/// Human-readable summary of a seed policy.
[[nodiscard]] QString DescribeExperimentSeedPolicy(ExperimentSeedPolicy policy);

/// Human-readable list of selected metrics.
[[nodiscard]] QString DescribeExperimentMetrics(const ExperimentMetricSelection& metrics);
/// True when at least one pass/fail threshold is configured.
[[nodiscard]] bool HasAnyExperimentTolerance(const ExperimentTolerances& tolerances) noexcept;

/// Zero-based coordinates identifying one planned row's pose, output and repetition.
struct ExperimentRowCoordinates final
{
    foundation::int32 PoseIndex = 0;
    foundation::int32 OutputIndex = 0;
    foundation::int32 RepeatIndex = 0;
};

/// Deterministically derive a nonzero per-row seed.
/// MatchedSamples depends only on (baseSeed, poseIndex, repeatIndex), giving baseline and candidates identical
/// sample addresses at each pose. IndependentRepeats derives a distinct stream per (poseIndex, outputIndex, repeat).
[[nodiscard]] foundation::uint64 ComputeExperimentRowSeed(foundation::uint64 baseSeed,
                                                          ExperimentSeedPolicy policy,
                                                          const ExperimentRowCoordinates& coordinates) noexcept;

/// Estimate raw + display + difference storage bytes for one captured row at extent in space.
[[nodiscard]] foundation::uint64 EstimateExperimentRowStorageBytes(const QSize& extent,
                                                                   ExperimentMeasurementSpace space,
                                                                   bool hasDifferenceImage) noexcept;

/// Validate an experiment recipe and expand all planned rows before GPU dispatch.
/// Rejects missing baselines, incompatible units/metrics and over-budget requests with repair messages.
[[nodiscard]] ExperimentValidationResult ValidateAndPlanExperiment(const ExperimentRecipe& recipe,
                                                                   const QSize& fallbackDrawableSize,
                                                                   const QImage* loadedDisplayBaselineOrNull = nullptr);

/// Build up to three valid camera poses from a loaded World scene and optional current viewport view.
/// Prefers authored World cameras when present, otherwise derives three distinct poses around the scene target.
[[nodiscard]] QVector<ExperimentCameraPose> BuildDefaultExperimentPoses(const RenderScene& scene,
                                                                        const PreviewStartView* currentViewOrNull);

/// Describe a pose's conventional-depth finite-far ViewDescription on scene without mutating the live viewport.
[[nodiscard]] bool DescribeExperimentPoseView(const RenderScene& scene,
                                              const ExperimentCameraPose& pose,
                                              foundation::uint32 width,
                                              foundation::uint32 height,
                                              graphics::renderer::ViewDescription& outView,
                                              QString& outError);

/// Evaluate comparison metrics against configured tolerances.
/// Sets outVerdict to "diagnostic", "pass" or "fail" and populates outFailures when failing.
void EvaluateExperimentTolerances(const ReferenceComparison& comparison,
                                  const ExperimentTolerances& tolerances,
                                  bool isDiagnostic,
                                  QString& outVerdict,
                                  QStringList& outFailures);

/// Compute raw linear observation statistics directly from RenderGraphCapture pixels.
[[nodiscard]] ExperimentRawObservations ComputeGraphRawObservations(
    foundation::BorrowedView<const graphics::renderer::RenderGraphCapturePixel> pixels) noexcept;

/// Compute raw linear observation statistics directly from RT1 reference pixels.
[[nodiscard]] ExperimentRawObservations
ComputeReferenceRawObservations(foundation::BorrowedView<const graphics::renderer::ReferencePixel> pixels) noexcept;

/// Serialize raw observation statistics to JSON.
[[nodiscard]] QJsonObject MakeRawObservationsJson(const ExperimentRawObservations& observations);

/// Capture device, backend, driver and tool versions for a run manifest.
[[nodiscard]] QJsonObject CaptureExperimentEnvironmentProvenance(graphics::rhi::DeviceHandle device);

/// Aggregate per-(pose, output) repeat statistics, keeping independent stochastic repeats strictly distinct from
/// matched-sample comparisons.
[[nodiscard]] QJsonArray ComputeExperimentRepeatSummary(const QJsonArray& results, ExperimentSeedPolicy policy);

/// Compare an earlier saved manifest's frozen inputs/device/tools against current provenance, returning explicit
/// change records for every differing field (including changed revisions and unavailable or changed devices).
[[nodiscard]] QJsonArray CompareExperimentProvenance(const QJsonObject& originalManifest,
                                                     const QJsonObject& currentProvenance,
                                                     const QString& repeatedRowId = {});

/// Serialize an ExperimentRecipe to canonical JSON.
[[nodiscard]] QJsonObject SerializeExperimentRecipe(const ExperimentRecipe& recipe);
/// Parse an ExperimentRecipe from JSON. Failure leaves outRecipe unchanged and reports outError.
[[nodiscard]] bool ParseExperimentRecipe(const QJsonObject& object, ExperimentRecipe& outRecipe, QString& outError);
/// Atomically write an ExperimentRecipe to a `.luexperiment.json` file.
[[nodiscard]] bool SaveExperimentRecipeFile(const QString& path, const ExperimentRecipe& recipe, QString& outError);
/// Read and validate an ExperimentRecipe from a `.luexperiment.json` file.
[[nodiscard]] bool LoadExperimentRecipeFile(const QString& path, ExperimentRecipe& outRecipe, QString& outError);
/// Compute the hex-encoded SHA-256 of a file, or empty if unreadable.
[[nodiscard]] QString ComputeFileSha256Hex(const QString& path);
} // namespace ludus::editor
