// Open-world OW1 budget table: reference workloads, exact cooked and GPU byte models, evidence labelling, budget
// verdicts and the smallest single-parameter reduction. Contracts: docs/architecture/world-budgets.md.

#include <ludus/content/world_budget/world_budget.h>

#include <ludus/content/foliage_format/limits.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain_format/terrain_format.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::content::world_budget;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;
namespace terrain_format = ludus::content::terrain_format;
namespace foliage_format = ludus::content::foliage_format;

namespace
{
constexpr float64 MEBIBYTE = 1024.0 * 1024.0;
constexpr usize RESIDENT_PAGES = 16;
constexpr usize PATCHES_PER_PAGE = 64;
constexpr usize VERTICES_PER_PATCH = usize{33} * 33;
constexpr usize VERTEX_BYTES = 48;
constexpr usize PATCH_INDEX_BYTES = usize{32} * 32 * 6 * 2;
constexpr usize PLACEMENTS = usize{1024} * 1024 / 4;
constexpr usize FOLIAGE_PAGES = usize{32} * 32;

const WorldValue& Get(const WorldValues& values, WorldMetric metric)
{
    return values[static_cast<usize>(metric)];
}

const WorldMetricResult& Get(const WorldBudgetReport& report, WorldMetric metric)
{
    return report.Metrics[static_cast<usize>(metric)];
}
/// The native desktop row with its time calibration removed: the byte model alone, independent of the host rates
/// that a baseline run may update.
WorldBudget GetBytesOnlyBudget(WorldScale scale)
{
    WorldBudget budget = GetNativeDesktopWorldBudget(scale);
    const WorldBudgetCalibration native = budget.Calibration;
    budget.Calibration = {};
    budget.Calibration.FrameTargetBytes = native.FrameTargetBytes;
    budget.Calibration.StagingBytes = native.StagingBytes;
    return budget;
}
} // namespace

TEST_CASE("Reference workloads and budget rows are valid and named", "[world-budget]")
{
    for (usize index = 0; index < WORLD_SCALE_COUNT; ++index)
    {
        const WorldScale scale = static_cast<WorldScale>(index);
        CAPTURE(GetWorldScaleName(scale));
        CHECK(IsWorldWorkloadValid(GetReferenceWorldWorkload(scale)) == true);
        const WorldBudget& budget = GetNativeDesktopWorldBudget(scale);
        CHECK(budget.Scale == scale);
        CHECK(budget.Width == 1920);
        CHECK(budget.Height == 1080);
        CHECK(budget.FrameRateHertz == 60);
        CHECK(budget.Profile.empty() == false);
        CHECK(budget.Target.empty() == false);
        CHECK(budget.BuildPreset.empty() == false);
    }
    CHECK(GetWorldScaleName(WorldScale::Traversal) == "traversal");
    for (usize index = 0; index < WORLD_METRIC_COUNT; ++index)
    {
        CHECK(GetWorldMetricName(static_cast<WorldMetric>(index)) != "unknown");
    }
    CHECK(GetWorldMetricUnit(WorldMetric::PeakGpuBytes) == WorldMetricUnit::Bytes);
    CHECK(GetWorldMetricUnit(WorldMetric::ReadBytesPerMetre) == WorldMetricUnit::BytesPerMetre);
    CHECK(GetWorldMetricUnit(WorldMetric::StallFrames) == WorldMetricUnit::Frames);
    CHECK(GetWorldMetricUnit(WorldMetric::TerrainGpuP99) == WorldMetricUnit::Seconds);
    CHECK(GetWorldEvidenceName(WorldEvidence::LowerBound) == "lower_bound");

    // The budget reuses the terrain and foliage pass targets.
    const WorldBudget& resident = GetNativeDesktopWorldBudget(WorldScale::Resident);
    CHECK(resident.Limits[static_cast<usize>(WorldMetric::TerrainCpuP99)] == Catch::Approx(0.00075));
    CHECK(resident.Limits[static_cast<usize>(WorldMetric::TerrainGpuP99)] == Catch::Approx(0.002));
    CHECK(resident.Limits[static_cast<usize>(WorldMetric::FoliageCpuP95)] == Catch::Approx(0.00075));
    CHECK(resident.Limits[static_cast<usize>(WorldMetric::FoliageGpuP95)] == Catch::Approx(0.0025));
    CHECK(resident.Limits[static_cast<usize>(WorldMetric::StallFrames)] == 0);
}

TEST_CASE("The resident estimate follows the cooked formats and the static renderer layout", "[world-budget]")
{
    const WorldWorkload workload = GetReferenceWorldWorkload(WorldScale::Resident);
    WorldValues values{};
    REQUIRE(EstimateWorldCosts(workload, {}, values) == WorldBudgetStatus::Success);

    const usize terrainBytes =
        (RESIDENT_PAGES * terrain_format::GetPageBlobBytes(terrain_format::HeightEncodingTag::Unsigned16, 256)) +
        terrain_format::GetManifestBytes(RESIDENT_PAGES);
    const usize foliageBytes = (PLACEMENTS * foliage_format::PLACEMENT_RECORD_BYTES) +
                               (FOLIAGE_PAGES * foliage_format::PAGE_RECORD_BYTES) + foliage_format::HEADER_BYTES +
                               foliage_format::LAYER_RECORD_BYTES + foliage_format::SPECIES_RECORD_BYTES;
    const usize gpuBytes = (RESIDENT_PAGES * PATCHES_PER_PAGE * VERTICES_PER_PATCH * VERTEX_BYTES) + PATCH_INDEX_BYTES;

    CHECK(Get(values, WorldMetric::ReadBytesBeforeControl).Value ==
          Catch::Approx(static_cast<float64>(terrainBytes + foliageBytes)));
    CHECK(Get(values, WorldMetric::ReadBytesBeforeControl).Evidence == WorldEvidence::Estimated);
    // A resident replacement keeps the candidate and the published revision together.
    CHECK(Get(values, WorldMetric::PeakGpuBytes).Value == Catch::Approx(2.0 * static_cast<float64>(gpuBytes)));
    // Foliage has no GPU model, so the GPU total is only a lower bound.
    CHECK(Get(values, WorldMetric::PeakGpuBytes).Evidence == WorldEvidence::LowerBound);
    CHECK(Get(values, WorldMetric::ReadBytesPerMetre).Value == 0);
    CHECK(Get(values, WorldMetric::PeakCpuBytes).Evidence == WorldEvidence::Estimated);
    CHECK(Get(values, WorldMetric::PeakCpuBytes).Value > static_cast<float64>(terrainBytes));

    // Without a calibration, time metrics stay unknown; frame metrics are only ever measured.
    CHECK(Get(values, WorldMetric::Generation).Evidence == WorldEvidence::Unknown);
    CHECK(Get(values, WorldMetric::ColdTimeToFirstControl).Evidence == WorldEvidence::Unknown);
    CHECK(Get(values, WorldMetric::FrameGpuP99).Evidence == WorldEvidence::Unknown);
    CHECK(Get(values, WorldMetric::Preview).Evidence == WorldEvidence::Unknown);

    // Without foliage the GPU model is complete.
    WorldWorkload bare = workload;
    bare.FoliagePlacementsPerSquareMetre = 0;
    REQUIRE(EstimateWorldCosts(bare, {}, values) == WorldBudgetStatus::Success);
    CHECK(Get(values, WorldMetric::PeakGpuBytes).Evidence == WorldEvidence::Estimated);
    CHECK(Get(values, WorldMetric::ReadBytesBeforeControl).Value == Catch::Approx(static_cast<float64>(terrainBytes)));
}

TEST_CASE("Foliage metadata repeats when either page-set limit binds", "[world-budget]")
{
    WorldWorkload workload = GetReferenceWorldWorkload(WorldScale::Resident);
    usize pages = foliage_format::MAX_PAGES;
    usize sets = 1;
    SECTION("Exactly one full directory")
    {
        workload.FoliagePageMetres = 8;
    }
    SECTION("One more page than a directory holds")
    {
        ++pages;
        workload.ExtentXMetres = static_cast<float64>(pages);
        workload.ExtentZMetres = 1;
        workload.FoliagePageMetres = 1;
        workload.FoliagePlacementsPerSquareMetre = 1;
        sets = 2;
    }
    SECTION("Traversal needs seven sets for placements even though its pages fit in four")
    {
        workload = GetReferenceWorldWorkload(WorldScale::Traversal);
        pages = usize{256} * 256;
        sets = 7;
    }
    SECTION("Stress needs sixteen directories even though its placements fit in five")
    {
        workload = GetReferenceWorldWorkload(WorldScale::Stress);
        pages = usize{512} * 512;
        sets = 16;
    }

    // Read the entire product before control to isolate its bytes from streaming window estimates.
    workload.ResidentRadiusMetres = 0;
    WorldValues populated{};
    WorldValues bare{};
    REQUIRE(EstimateWorldCosts(workload, {}, populated) == WorldBudgetStatus::Success);
    const float64 placements =
        workload.ExtentXMetres * workload.ExtentZMetres * workload.FoliagePlacementsPerSquareMetre;
    workload.FoliagePlacementsPerSquareMetre = 0;
    REQUIRE(EstimateWorldCosts(workload, {}, bare) == WorldBudgetStatus::Success);
    const float64 foliageBytes = Get(populated, WorldMetric::ReadBytesBeforeControl).Value -
                                 Get(bare, WorldMetric::ReadBytesBeforeControl).Value;
    const float64 recordBytes = placements * foliage_format::PLACEMENT_RECORD_BYTES +
                                static_cast<float64>(pages * foliage_format::PAGE_RECORD_BYTES);
    const usize metadataBytes = sets * (foliage_format::HEADER_BYTES + foliage_format::LAYER_RECORD_BYTES +
                                        foliage_format::SPECIES_RECORD_BYTES);
    CHECK(foliageBytes - recordBytes == Catch::Approx(static_cast<float64>(metadataBytes)));
}

TEST_CASE("A calibration turns sizes into time estimates", "[world-budget]")
{
    const WorldWorkload workload = GetReferenceWorldWorkload(WorldScale::Resident);
    const WorldBudgetCalibration calibration
    {
        .CookSamplesPerSecond = 1.0e6,
        .FoliagePlacementsPerSecond = 1.0e6,
        .ReadBytesPerSecond = 1.0e9,
        .PrepareBytesPerSecond = 1.0e9,
        .StartupSeconds = 0.5,
    };
    WorldValues values{};
    REQUIRE(EstimateWorldCosts(workload, calibration, values) == WorldBudgetStatus::Success);
    const float64 samples = 1025.0 * 1025.0;
    const float64 generation = (samples / 1.0e6) + (static_cast<float64>(PLACEMENTS) / 1.0e6);
    CHECK(Get(values, WorldMetric::Generation).Value == Catch::Approx(generation));
    CHECK(Get(values, WorldMetric::Generation).Evidence == WorldEvidence::Estimated);
    const float64 warm = Get(values, WorldMetric::WarmTimeToFirstControl).Value;
    CHECK(warm > 0.5);
    // A resident cold start generates the whole World before the first frame.
    CHECK(Get(values, WorldMetric::ColdTimeToFirstControl).Value == Catch::Approx(warm + generation));

    WorldBudgetCalibration negative = calibration;
    negative.ReadBytesPerSecond = -1;
    CHECK(EstimateWorldCosts(workload, negative, values) == WorldBudgetStatus::InvalidArgument);
}

TEST_CASE("Streamed workloads keep a bounded window and read along the route", "[world-budget]")
{
    for (const WorldScale scale : {WorldScale::Traversal, WorldScale::Stress})
    {
        CAPTURE(GetWorldScaleName(scale));
        WorldValues values{};
        WorldBudgetReport report;
        REQUIRE(CheckWorldBudget(GetReferenceWorldWorkload(scale), GetBytesOnlyBudget(scale), values, report) ==
                WorldBudgetStatus::Success);
        CHECK(report.OverCount == 0);
        CHECK(Get(values, WorldMetric::ReadBytesPerMetre).Value > 0);
        // A 2R window of 9 by 9 pages, plus one arriving and one retiring edge of 17 pages, beside the 1080p color
        // and depth targets.
        const float64 pageGpuBytes = static_cast<float64>(PATCHES_PER_PAGE * VERTICES_PER_PATCH * VERTEX_BYTES);
        const float64 frameTargetBytes = 1920.0 * 1080.0 * 8.0;
        const float64 stagingBytes = 4.0 * 256.0 * 1024.0;
        CHECK(GetNativeDesktopWorldBudget(scale).Calibration.FrameTargetBytes == frameTargetBytes);
        CHECK(GetNativeDesktopWorldBudget(scale).Calibration.StagingBytes == stagingBytes);
        CHECK(Get(values, WorldMetric::PeakGpuBytes).Value ==
              Catch::Approx(((81.0 + 34.0) * pageGpuBytes) + PATCH_INDEX_BYTES + frameTargetBytes + stagingBytes));
    }
}

TEST_CASE("The resident reference fits its budget but needs measurements to qualify", "[world-budget]")
{
    WorldValues values{};
    WorldBudgetReport report;
    REQUIRE(CheckWorldBudget(GetReferenceWorldWorkload(WorldScale::Resident),
                             GetNativeDesktopWorldBudget(WorldScale::Resident),
                             values,
                             report) == WorldBudgetStatus::Success);
    CHECK(report.OverCount == 0);
    CHECK(report.UnverifiedCount > 0);
    CHECK(Get(report, WorldMetric::PeakGpuBytes).Verdict == WorldVerdict::Unverified);
    CHECK(Get(report, WorldMetric::ReadBytesBeforeControl).Verdict == WorldVerdict::Within);
    CHECK(Get(report, WorldMetric::FrameCpuP99).Verdict == WorldVerdict::Unverified);

    WorldBudgetReduction reduction;
    reduction.Steps = 99;
    CHECK(TryFindWorldBudgetReduction(GetReferenceWorldWorkload(WorldScale::Resident),
                                      GetNativeDesktopWorldBudget(WorldScale::Resident),
                                      reduction) == WorldBudgetStatus::WithinBudget);
    CHECK(reduction.Steps == 99);
}

TEST_CASE("An over-budget spacing names its limit and the smallest coarser spacing that fits", "[world-budget]")
{
    WorldWorkload workload = GetReferenceWorldWorkload(WorldScale::Resident);
    workload.SampleSpacingMetres = 0.25;
    const WorldBudget budget = GetBytesOnlyBudget(WorldScale::Resident);
    WorldValues values{};
    WorldBudgetReport report;
    REQUIRE(CheckWorldBudget(workload, budget, values, report) == WorldBudgetStatus::Success);
    REQUIRE(report.OverCount > 0);
    CHECK(report.LimitingMetric == WorldMetric::PeakGpuBytes);
    // A lower bound above the limit is a definite overrun.
    CHECK(Get(report, WorldMetric::PeakGpuBytes).Verdict == WorldVerdict::Over);
    CHECK(Get(values, WorldMetric::PeakGpuBytes).Value > 384 * MEBIBYTE);

    WorldBudgetReduction reduction;
    REQUIRE(TryFindWorldBudgetReduction(workload, budget, reduction) == WorldBudgetStatus::Success);
    CHECK(reduction.Kind == WorldReductionKind::CoarserSampleSpacing);
    CHECK(reduction.LimitingMetric == WorldMetric::PeakGpuBytes);
    CHECK(reduction.CurrentValue == 0.25);
    // 0.5 m still needs 428 MiB with the replacement copy; 1 m fits.
    CHECK(reduction.Steps == 2);
    CHECK(reduction.ProposedValue == 1);
    CHECK(reduction.ProposedWorkload.SampleSpacingMetres == 1);
    CHECK(reduction.ProposedReport.OverCount == 0);

    // A dense foliage cover is limited by bytes before control and reduced through its density.
    WorldWorkload dense = GetReferenceWorldWorkload(WorldScale::Resident);
    dense.FoliagePlacementsPerSquareMetre = 16;
    REQUIRE(CheckWorldBudget(dense, budget, values, report) == WorldBudgetStatus::Success);
    CHECK(report.LimitingMetric == WorldMetric::ReadBytesBeforeControl);
    REQUIRE(TryFindWorldBudgetReduction(dense, budget, reduction) == WorldBudgetStatus::Success);
    CHECK(reduction.Kind == WorldReductionKind::LowerFoliageDensity);
    CHECK(reduction.ProposedValue < 16);

    // With the measured rates, loading the 0.25 m revision also takes longer than a warm start allows. The GPU
    // bytes stay the limiting metric, and the same coarser spacing answers both.
    const WorldBudget& calibrated = GetNativeDesktopWorldBudget(WorldScale::Resident);
    REQUIRE(CheckWorldBudget(workload, calibrated, values, report) == WorldBudgetStatus::Success);
    CHECK(report.LimitingMetric == WorldMetric::PeakGpuBytes);
    CHECK(Get(report, WorldMetric::WarmTimeToFirstControl).Verdict == WorldVerdict::Over);
    CHECK(Get(values, WorldMetric::WarmTimeToFirstControl).Evidence == WorldEvidence::Estimated);
    REQUIRE(TryFindWorldBudgetReduction(workload, calibrated, reduction) == WorldBudgetStatus::Success);
    CHECK(reduction.Kind == WorldReductionKind::CoarserSampleSpacing);
    CHECK(reduction.ProposedValue == 1);
    CHECK(reduction.ProposedReport.OverCount == 0);
    // The dense cover's generation also overruns a cold start; quartering the density answers it and its reads.
    REQUIRE(CheckWorldBudget(dense, calibrated, values, report) == WorldBudgetStatus::Success);
    CHECK(Get(report, WorldMetric::ColdTimeToFirstControl).Verdict == WorldVerdict::Over);
    REQUIRE(TryFindWorldBudgetReduction(dense, calibrated, reduction) == WorldBudgetStatus::Success);
    CHECK(reduction.Kind == WorldReductionKind::LowerFoliageDensity);
    CHECK(reduction.ProposedValue == 4);
    CHECK(reduction.ProposedReport.OverCount == 0);
}

TEST_CASE("Evaluation keeps measured, estimated, lower-bound and unknown values apart", "[world-budget]")
{
    const WorldBudget& budget = GetNativeDesktopWorldBudget(WorldScale::Resident);
    WorldValues values{};
    values[static_cast<usize>(WorldMetric::FrameGpuP99)] = { .Value = 0.020, .Evidence = WorldEvidence::Measured };
    values[static_cast<usize>(WorldMetric::FrameCpuP99)] = { .Value = 0.004, .Evidence = WorldEvidence::Measured };
    values[static_cast<usize>(WorldMetric::PeakGpuBytes)] =
    {
        .Value = MEBIBYTE,
        .Evidence = WorldEvidence::LowerBound,
    };
    values[static_cast<usize>(WorldMetric::PeakCpuBytes)] = { .Value = MEBIBYTE, .Evidence = WorldEvidence::Estimated };
    WorldBudgetReport report;
    REQUIRE(EvaluateWorldBudget(values, budget, report) == WorldBudgetStatus::Success);
    CHECK(Get(report, WorldMetric::FrameGpuP99).Verdict == WorldVerdict::Over);
    CHECK(Get(report, WorldMetric::FrameCpuP99).Verdict == WorldVerdict::Within);
    CHECK(Get(report, WorldMetric::PeakGpuBytes).Verdict == WorldVerdict::Unverified);
    CHECK(Get(report, WorldMetric::PeakCpuBytes).Verdict == WorldVerdict::Within);
    CHECK(Get(report, WorldMetric::Preview).Verdict == WorldVerdict::Unverified);
    CHECK(report.OverCount == 1);
    CHECK(report.LimitingMetric == WorldMetric::FrameGpuP99);

    // An excess over a zero limit outranks any finite ratio.
    values[static_cast<usize>(WorldMetric::StallFrames)] = { .Value = 1, .Evidence = WorldEvidence::Measured };
    REQUIRE(EvaluateWorldBudget(values, budget, report) == WorldBudgetStatus::Success);
    CHECK(report.OverCount == 2);
    CHECK(report.LimitingMetric == WorldMetric::StallFrames);
}

TEST_CASE("Invalid inputs preserve outputs", "[world-budget]")
{
    WorldValues values{};
    values[0] = { .Value = 7, .Evidence = WorldEvidence::Measured };
    WorldWorkload invalid = GetReferenceWorldWorkload(WorldScale::Resident);
    invalid.CellsPerPatch = 3;
    CHECK(IsWorldWorkloadValid(invalid) == false);
    CHECK(EstimateWorldCosts(invalid, {}, values) == WorldBudgetStatus::InvalidArgument);
    CHECK(values[0].Value == 7);
    invalid = GetReferenceWorldWorkload(WorldScale::Resident);
    invalid.SampleSpacingMetres = 0;
    CHECK(IsWorldWorkloadValid(invalid) == false);
    invalid.SampleSpacingMetres = 1;
    invalid.CellsPerPage = terrain_format::MAX_PAGE_AXIS_CELLS + 1;
    CHECK(IsWorldWorkloadValid(invalid) == false);

    WorldBudget budget = GetNativeDesktopWorldBudget(WorldScale::Resident);
    budget.Limits[0] = -1;
    WorldBudgetReport report;
    report.OverCount = 5;
    CHECK(EvaluateWorldBudget(values, budget, report) == WorldBudgetStatus::InvalidArgument);
    CHECK(report.OverCount == 5);

    values[0] = { .Value = -1, .Evidence = WorldEvidence::Measured };
    CHECK(EvaluateWorldBudget(values, GetNativeDesktopWorldBudget(WorldScale::Resident), report) ==
          WorldBudgetStatus::InvalidArgument);
}

TEST_CASE("A streamed workload cannot fit a budget that streams nothing", "[world-budget]")
{
    // The resident row admits no reads after first control; no single reduction removes them.
    WorldBudgetReduction reduction;
    CHECK(TryFindWorldBudgetReduction(GetReferenceWorldWorkload(WorldScale::Traversal),
                                      GetNativeDesktopWorldBudget(WorldScale::Resident),
                                      reduction) == WorldBudgetStatus::NoReduction);
}
