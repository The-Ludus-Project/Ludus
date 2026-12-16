#pragma once

/// @file
/// Landscape budgets (open world OW1): the reproducible reference workloads, the numeric budget table shared by
/// editor preview, cooking and runtime admission, a cost estimator that labels every value as measured, estimated,
/// a lower bound or unknown, and the smallest single-parameter reduction that brings an over-budget workload back
/// within its budget. Contracts and the measurement procedure: docs/architecture/world-budgets.md.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain_format/terrain_format.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::content::world_budget
{
using foundation::float64;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// @brief Outcome of estimation, evaluation and reduction.
enum class WorldBudgetStatus : uint8
{
    /// The outputs were written.
    Success,
    /// A workload or budget field is outside its documented range; outputs are unchanged.
    InvalidArgument,
    /// The workload already fits its budget, so no reduction was proposed; outputs are unchanged.
    WithinBudget,
    /// No single supported reduction within the search range fits the budget; outputs are unchanged.
    NoReduction,
};

/// @brief One budgeted quantity. Every reference workload budgets every metric.
enum class WorldMetric : uint8
{
    /// Seconds from opening the World with no cooked products until the player can move with ground and
    /// collision under the spawn point.
    ColdTimeToFirstControl,
    /// Seconds from opening the World with its cooked products already on disk until the player can move.
    WarmTimeToFirstControl,
    /// Peak engine-owned CPU bytes of the World, including cook scratch, staging and retiring copies.
    PeakCpuBytes,
    /// Peak GPU resource bytes of the World, including candidates awaiting publication and retiring revisions.
    PeakGpuBytes,
    /// Bytes read from cooked products before first control.
    ReadBytesBeforeControl,
    /// Bytes read per metre travelled along the route after first control.
    ReadBytesPerMetre,
    /// 99th percentile CPU frame time in seconds over the warm route.
    FrameCpuP99,
    /// 99th percentile GPU frame time in seconds over the warm route.
    FrameGpuP99,
    /// Longest single frame of the warm route, CPU or GPU, in seconds.
    WorstFrame,
    /// Frames of the warm route longer than STALL_FRAME_PERIODS frame periods.
    StallFrames,
    /// 99th percentile terrain selection, extraction and submission CPU seconds per frame.
    TerrainCpuP99,
    /// 99th percentile terrain GPU seconds per frame.
    TerrainGpuP99,
    /// 95th percentile incremental foliage cull and submission CPU seconds per frame.
    FoliageCpuP95,
    /// 95th percentile incremental foliage GPU seconds per frame.
    FoliageGpuP95,
    /// Seconds to generate and cook every terrain and foliage product of the World.
    Generation,
    /// Seconds from accepting a landscape recipe edit until its editor preview is drawable.
    Preview,
};

/// Number of WorldMetric values.
inline constexpr usize WORLD_METRIC_COUNT = static_cast<usize>(WorldMetric::Preview) + 1;
/// A frame counts as a stall when it is longer than this many frame periods.
inline constexpr float64 STALL_FRAME_PERIODS = 2;

/// @brief Unit of a metric's values and limits.
enum class WorldMetricUnit : uint8
{
    /// Seconds.
    Seconds,
    /// Bytes.
    Bytes,
    /// Bytes per metre travelled.
    BytesPerMetre,
    /// A count of frames.
    Frames,
};

/// @brief Where a value comes from. Reports keep the kinds apart; an estimate never stands in for a measurement.
enum class WorldEvidence : uint8
{
    /// No value: the estimator has no model or calibration for the metric. Measure it.
    Unknown,
    /// A modelled value that omits a component the estimator cannot model; the true value is at least this.
    LowerBound,
    /// A modelled value from the workload and the profile's calibration.
    Estimated,
    /// A value recorded by a measurement run on the profile's hardware.
    Measured,
};

/// @brief One metric value and its provenance.
struct WorldValue final
{
    /// Value in the metric's unit; zero when Evidence is Unknown.
    float64 Value = 0;
    /// Provenance of Value.
    WorldEvidence Evidence = WorldEvidence::Unknown;
};

/// One value per WorldMetric, indexed by the metric.
using WorldValues = foundation::StaticArray<WorldValue, WORLD_METRIC_COUNT>;

/// @brief The three reproducible reference workloads.
enum class WorldScale : uint8
{
    /// A 1,024 × 1,024 m landscape that stays fully resident.
    Resident,
    /// A 16,384 × 16,384 m landscape traversed with streaming.
    Traversal,
    /// A sparse 65,536 × 65,536 m desert that stresses coordinates, residency and I/O.
    Stress,
};

/// Number of WorldScale values.
inline constexpr usize WORLD_SCALE_COUNT = static_cast<usize>(WorldScale::Stress) + 1;

/// Default render patch edge in cells: the static terrain renderer's DEFAULT_TERRAIN_RENDER_PATCH_CELLS.
inline constexpr uint32 DEFAULT_WORLD_PATCH_CELLS = 32;
/// GPU bytes of one prepared terrain vertex: the static terrain renderer's TERRAIN_VERTEX_STRIDE_BYTES.
inline constexpr uint32 DEFAULT_WORLD_TERRAIN_VERTEX_BYTES = 48;
/// Default foliage page edge in metres.
inline constexpr float64 DEFAULT_WORLD_FOLIAGE_PAGE_METRES = 32;

/// @brief The landscape parameters that drive cost. Distances are metres; counts are per axis unless stated.
struct WorldWorkload final
{
    /// Landscape extent along X; positive and finite.
    float64 ExtentXMetres = 0;
    /// Landscape extent along Z; positive and finite.
    float64 ExtentZMetres = 0;
    /// Terrain sample spacing; positive and finite.
    float64 SampleSpacingMetres = 1;
    /// Cooked terrain page edge in cells, 1 through terrain_format::MAX_PAGE_AXIS_CELLS.
    uint32 CellsPerPage = terrain_format::MAX_PAGE_AXIS_CELLS;
    /// Render patch edge in cells; positive and dividing CellsPerPage.
    uint32 CellsPerPatch = DEFAULT_WORLD_PATCH_CELLS;
    /// Height code of every cooked page.
    terrain_format::HeightEncodingTag Encoding = terrain_format::HeightEncodingTag::Unsigned16;
    /// GPU bytes of one prepared terrain vertex; the static terrain renderer's TERRAIN_VERTEX_STRIDE_BYTES.
    uint32 TerrainVertexBytes = DEFAULT_WORLD_TERRAIN_VERTEX_BYTES;
    /// Cooked foliage placements per square metre; nonnegative and finite.
    float64 FoliagePlacementsPerSquareMetre = 0;
    /// Foliage page edge; positive and finite.
    float64 FoliagePageMetres = DEFAULT_WORLD_FOLIAGE_PAGE_METRES;
    /// Half-width of the square kept resident around each demand point; zero keeps the whole World resident.
    float64 ResidentRadiusMetres = 0;
    /// Route speed; positive and finite.
    float64 TravelSpeedMetresPerSecond = 1;
};

/// @brief Host rates measured by a baseline run, used to turn sizes into time estimates. A zero rate leaves its
/// time metrics Unknown.
struct WorldBudgetCalibration final
{
    /// Terrain samples generated and cooked per second.
    float64 CookSamplesPerSecond = 0;
    /// Foliage placements cooked per second.
    float64 FoliagePlacementsPerSecond = 0;
    /// Cooked bytes read and validated per second.
    float64 ReadBytesPerSecond = 0;
    /// Terrain GPU bytes prepared and uploaded per second.
    float64 PrepareBytesPerSecond = 0;
    /// Fixed seconds before the first frame: device, pipelines and the first view.
    float64 StartupSeconds = 0;
    /// GPU bytes of the profile's color and depth frame targets, which every frame holds beside the terrain. Zero
    /// leaves them out of PeakGpuBytes.
    float64 FrameTargetBytes = 0;
    /// GPU-visible upload staging the device keeps beside its resources: the RHI upload ring's capacity
    /// (StorageLimits TransferSlices × TransferBytes). Zero leaves it out of PeakGpuBytes.
    float64 StagingBytes = 0;
};

/// @brief One row of the budget table: the limits of one reference workload on one qualified profile.
struct WorldBudget final
{
    /// Stable profile identifier, for example "native-desktop-1080p60".
    std::string_view Profile;
    /// Hardware class or named device the limits are qualified on.
    std::string_view Target;
    /// Build preset of every measurement.
    std::string_view BuildPreset;
    /// Output width in pixels.
    uint32 Width = 0;
    /// Output height in pixels.
    uint32 Height = 0;
    /// Presentation rate in hertz; the frame period is its reciprocal.
    float64 FrameRateHertz = 0;
    /// Workload these limits apply to.
    WorldScale Scale = WorldScale::Resident;
    /// Inclusive maximum of every metric, in its unit, indexed by WorldMetric.
    foundation::StaticArray<float64, WORLD_METRIC_COUNT> Limits{};
    /// Rates used by EstimateWorldCosts on this profile.
    WorldBudgetCalibration Calibration{};
};

/// @brief How a value compares with its limit.
enum class WorldVerdict : uint8
{
    /// A measured or estimated value at or below the limit.
    Within,
    /// A measured, estimated or lower-bound value above the limit.
    Over,
    /// An unknown value, or a lower bound at or below the limit: measure before relying on the metric.
    Unverified,
};

/// @brief One evaluated metric.
struct WorldMetricResult final
{
    /// The evaluated value and its provenance.
    WorldValue Value{};
    /// The budget's limit.
    float64 Limit = 0;
    /// Comparison of Value with Limit.
    WorldVerdict Verdict = WorldVerdict::Unverified;
};

/// @brief A budget evaluation.
struct WorldBudgetReport final
{
    /// One result per WorldMetric.
    foundation::StaticArray<WorldMetricResult, WORLD_METRIC_COUNT> Metrics{};
    /// Metrics whose verdict is Over.
    usize OverCount = 0;
    /// Metrics whose verdict is Unverified.
    usize UnverifiedCount = 0;
    /// The Over metric with the largest value-to-limit ratio; meaningful only when OverCount is nonzero.
    WorldMetric LimitingMetric = WorldMetric::ColdTimeToFirstControl;
};

/// @brief The workload parameter a reduction changes.
enum class WorldReductionKind : uint8
{
    /// Double the terrain sample spacing one or more times.
    CoarserSampleSpacing,
    /// Halve the foliage density one or more times.
    LowerFoliageDensity,
    /// Halve the resident radius one or more times; streamed workloads only.
    SmallerResidentRadius,
    /// Halve the larger extent one or more times.
    SmallerExtent,
};

/// @brief A proposed change. Callers show it and apply it only on an explicit choice; nothing is reduced silently.
struct WorldBudgetReduction final
{
    /// The changed parameter.
    WorldReductionKind Kind = WorldReductionKind::CoarserSampleSpacing;
    /// The metric that limited the original workload.
    WorldMetric LimitingMetric = WorldMetric::ColdTimeToFirstControl;
    /// The parameter's current value, in metres or placements per square metre.
    float64 CurrentValue = 0;
    /// The parameter's proposed value.
    float64 ProposedValue = 0;
    /// Halvings or doublings applied.
    uint32 Steps = 0;
    /// The original workload with the change applied.
    WorldWorkload ProposedWorkload{};
    /// Evaluation of the proposed workload's estimate against the same budget.
    WorldBudgetReport ProposedReport{};
};

/// Most halvings or doublings TryFindWorldBudgetReduction tries per parameter.
inline constexpr uint32 MAX_WORLD_REDUCTION_STEPS = 4;
/// Smallest resident radius a reduction proposes.
inline constexpr float64 MIN_REDUCED_RESIDENT_RADIUS_METRES = 256;

/// @brief Stable lowercase identifier of a metric, as measurement records name it.
[[nodiscard]] std::string_view GetWorldMetricName(WorldMetric metric) noexcept;

/// @brief Unit of a metric's values and limits.
[[nodiscard]] WorldMetricUnit GetWorldMetricUnit(WorldMetric metric) noexcept;

/// @brief Stable lowercase identifier of an evidence kind.
[[nodiscard]] std::string_view GetWorldEvidenceName(WorldEvidence evidence) noexcept;

/// @brief Stable lowercase identifier of a reference workload.
[[nodiscard]] std::string_view GetWorldScaleName(WorldScale scale) noexcept;

/// @brief The pinned parameters of a reference workload; see the workload table in the budgets document.
[[nodiscard]] WorldWorkload GetReferenceWorldWorkload(WorldScale scale) noexcept;

/// @brief The native desktop budget of a reference workload: 1920 × 1080 at 60 Hz, release build.
///
/// Its calibration comes from the recorded resident baseline on the named target. Other targets, backends and
/// resolutions have no row yet and must be qualified separately.
[[nodiscard]] const WorldBudget& GetNativeDesktopWorldBudget(WorldScale scale) noexcept;

/// @brief Whether every workload field lies within its documented range.
[[nodiscard]] bool IsWorldWorkloadValid(const WorldWorkload& workload) noexcept;

/// @brief Model a workload's costs on a calibrated profile.
///
/// Byte metrics follow the cooked terrain and foliage formats exactly and the static terrain renderer's vertex
/// and index layout; time metrics divide those sizes by the calibration rates. Foliage GPU cost has no model, so
/// PeakGpuBytes is a LowerBound whenever the workload places foliage. Frame percentiles, stalls and preview are
/// Unknown: only a measurement run supplies them.
/// @param workload Validated with IsWorldWorkloadValid.
/// @param calibration Rates of the target profile; zero rates leave their time metrics Unknown.
/// @param outValues Replaced only on Success.
/// @return Success, or InvalidArgument for an invalid workload or a negative or nonfinite rate.
[[nodiscard]] WorldBudgetStatus EstimateWorldCosts(const WorldWorkload& workload,
                                                   const WorldBudgetCalibration& calibration,
                                                   WorldValues& outValues) noexcept;

/// @brief Compare values, measured or estimated, with a budget row.
/// @param values One value per metric.
/// @param budget Every limit finite and nonnegative.
/// @param outReport Replaced only on Success.
/// @return Success, or InvalidArgument for an invalid limit or value.
[[nodiscard]] WorldBudgetStatus
EvaluateWorldBudget(const WorldValues& values, const WorldBudget& budget, WorldBudgetReport& outReport) noexcept;

/// @brief Estimate and evaluate a workload on a budget row, for preview and cook admission.
/// @param workload Valid per IsWorldWorkloadValid.
/// @param budget The row to evaluate against; its Calibration drives the time estimates.
/// @param outValues Replaced only on Success.
/// @param outReport Replaced only on Success.
/// @return Success, or InvalidArgument for an invalid workload, calibration or limit.
[[nodiscard]] WorldBudgetStatus CheckWorldBudget(const WorldWorkload& workload,
                                                 const WorldBudget& budget,
                                                 WorldValues& outValues,
                                                 WorldBudgetReport& outReport) noexcept;

/// @brief Find the smallest single-parameter change whose estimate has no Over metric.
///
/// Tries up to MAX_WORLD_REDUCTION_STEPS doublings of the sample spacing, halvings of the foliage density, halvings
/// of the resident radius (streamed workloads, not below MIN_REDUCED_RESIDENT_RADIUS_METRES) and halvings of the
/// larger extent. Picks the kind needing the fewest steps, preferring the order above on ties. Metrics that only a
/// measurement can supply stay Unverified and do not block a proposal.
/// @param workload Valid per IsWorldWorkloadValid.
/// @param budget The row to fit; its Calibration drives the time estimates.
/// @param outReduction Replaced only on Success.
/// @return Success, WithinBudget when the estimate has no Over metric, NoReduction, or InvalidArgument.
[[nodiscard]] WorldBudgetStatus TryFindWorldBudgetReduction(const WorldWorkload& workload,
                                                            const WorldBudget& budget,
                                                            WorldBudgetReduction& outReduction) noexcept;
} // namespace ludus::content::world_budget
