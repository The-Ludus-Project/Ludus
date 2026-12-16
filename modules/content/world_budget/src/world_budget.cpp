#include <ludus/content/world_budget/world_budget.h>

#include <ludus/content/foliage_format/limits.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain_format/limits.h>
#include <ludus/content/terrain_format/terrain_format.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::world_budget
{
namespace
{
namespace foliage_format = content::foliage_format;

constexpr float64 KIBIBYTE = 1024;
constexpr float64 MEBIBYTE = KIBIBYTE * KIBIBYTE;
constexpr float64 GIBIBYTE = MEBIBYTE * KIBIBYTE;
constexpr float64 MILLISECOND = 0.001;
constexpr float64 MINUTE = 60;
constexpr float64 FRAME_RATE_HERTZ = 60;
constexpr float64 FRAME_PERIOD = 1 / FRAME_RATE_HERTZ;
constexpr uint32 OUTPUT_WIDTH = 1920;
constexpr uint32 OUTPUT_HEIGHT = 1080;
/// Bytes per pixel of the profile's RGBA8 color target and its 32-bit depth target.
constexpr float64 FRAME_TARGET_BYTES_PER_PIXEL = 4 + 4;
/// The RHI's default upload ring: four slices of 256 KiB (StorageLimits::TransferSlices and TransferBytes).
constexpr float64 UPLOAD_RING_SLICES = 4;
constexpr float64 UPLOAD_RING_SLICE_BYTES = 256 * KIBIBYTE;
constexpr std::string_view PROFILE_NAME = "native-desktop-1080p60";
constexpr std::string_view TARGET_NAME = "Apple M5, 16 GiB, macOS 26.6, Metal (calibration host)";
constexpr std::string_view BUILD_PRESET = "macos-clang-release";

/// Indices of a triangle-list patch: two triangles of three indices per cell.
constexpr float64 INDICES_PER_CELL = 6;
/// Bytes of one shared 16-bit patch index.
constexpr float64 INDEX_BYTES = 2;
/// Bytes of one binary32 source elevation held while cooking.
constexpr float64 FIELD_SAMPLE_BYTES = 4;
/// A resident World replaces its revision whole: the candidate and the published copy coexist until publication.
constexpr float64 RESIDENT_REPLACEMENT_COPIES = 2;
/// Leading-edge pages a diagonal step brings in: one row and one column of the window, less their shared corner.
constexpr float64 WINDOW_EDGES_PER_STEP = 2;

// Terrain pass targets: docs/architecture/terrain.md#performance-and-delivery-gates (0.5 ms selection and
// extraction plus 0.25 ms install and upload submission on the CPU, 2 ms GPU, at the 99th percentile).
constexpr float64 TERRAIN_CPU_P99 = 0.75 * MILLISECOND;
constexpr float64 TERRAIN_GPU_P99 = 2 * MILLISECOND;
// Foliage pass targets: docs/architecture/foliage.md#qualification-and-backlog (95th percentile at 1080p/60 Hz).
constexpr float64 FOLIAGE_CPU_P95 = 0.75 * MILLISECOND;
constexpr float64 FOLIAGE_GPU_P95 = 2.5 * MILLISECOND;
constexpr float64 PREVIEW_SECONDS = 0.25;

// Resident baseline on the calibration host (docs/architecture/world-budgets.md#resident-baseline): 1,024 m at
// 1 m spacing, release build. Each rate is the best of three cold and five warm runs, because other processes on
// the host can only slow a run. Rates are rounded down and the startup time up to two significant figures.
// ludus-style: magic-number calibration rates are measured values owned by this table.
constexpr WorldBudgetCalibration NATIVE_DESKTOP_CALIBRATION
{
    .CookSamplesPerSecond = 2'600'000,
    .FoliagePlacementsPerSecond = 1'100'000,
    .ReadBytesPerSecond = 6.1e9,
    .PrepareBytesPerSecond = 130'000'000,
    .StartupSeconds = 0.097,
    .FrameTargetBytes = static_cast<float64>(OUTPUT_WIDTH) * OUTPUT_HEIGHT * FRAME_TARGET_BYTES_PER_PIXEL,
    .StagingBytes = UPLOAD_RING_SLICES * UPLOAD_RING_SLICE_BYTES,
};

struct ScaleLimits final
{
    float64 ColdSeconds = 0;
    float64 WarmSeconds = 0;
    float64 CpuBytes = 0;
    float64 GpuBytes = 0;
    float64 ReadBeforeControl = 0;
    float64 ReadPerMetre = 0;
    float64 GenerationSeconds = 0;
};

constexpr foundation::StaticArray<float64, WORLD_METRIC_COUNT> MakeLimits(const ScaleLimits& scale) noexcept
{
    return {
        scale.ColdSeconds,
        scale.WarmSeconds,
        scale.CpuBytes,
        scale.GpuBytes,
        scale.ReadBeforeControl,
        scale.ReadPerMetre,
        FRAME_PERIOD,
        FRAME_PERIOD,
        STALL_FRAME_PERIODS * FRAME_PERIOD,
        0,
        TERRAIN_CPU_P99,
        TERRAIN_GPU_P99,
        FOLIAGE_CPU_P95,
        FOLIAGE_GPU_P95,
        scale.GenerationSeconds,
        PREVIEW_SECONDS,
    };
}

constexpr WorldBudget MakeBudget(WorldScale scale, const ScaleLimits& limits) noexcept
{
    return
    {
        .Profile = PROFILE_NAME,
        .Target = TARGET_NAME,
        .BuildPreset = BUILD_PRESET,
        .Width = OUTPUT_WIDTH,
        .Height = OUTPUT_HEIGHT,
        .FrameRateHertz = FRAME_RATE_HERTZ,
        .Scale = scale,
        .Limits = MakeLimits(limits),
        .Calibration = NATIVE_DESKTOP_CALIBRATION,
    };
}

// ludus-style: magic-number the budget table is the owner of these limits.
constexpr ScaleLimits RESIDENT_LIMITS
{
    .ColdSeconds = 10,
    .WarmSeconds = 3,
    .CpuBytes = 1 * GIBIBYTE,
    .GpuBytes = 384 * MEBIBYTE,
    .ReadBeforeControl = 256 * MEBIBYTE,
    .ReadPerMetre = 0,
    .GenerationSeconds = 30,
};
// ludus-style: magic-number the budget table is the owner of these limits.
constexpr ScaleLimits TRAVERSAL_LIMITS
{
    .ColdSeconds = 20,
    .WarmSeconds = 5,
    .CpuBytes = 2 * GIBIBYTE,
    .GpuBytes = 768 * MEBIBYTE,
    .ReadBeforeControl = 512 * MEBIBYTE,
    .ReadPerMetre = 256 * KIBIBYTE,
    .GenerationSeconds = 30 * MINUTE,
};
// ludus-style: magic-number the budget table is the owner of these limits.
constexpr ScaleLimits STRESS_LIMITS
{
    .ColdSeconds = 20,
    .WarmSeconds = 5,
    .CpuBytes = 2 * GIBIBYTE,
    .GpuBytes = 768 * MEBIBYTE,
    .ReadBeforeControl = 512 * MEBIBYTE,
    .ReadPerMetre = 256 * KIBIBYTE,
    .GenerationSeconds = 60 * MINUTE,
};

constexpr foundation::StaticArray<WorldBudget, WORLD_SCALE_COUNT> NATIVE_DESKTOP_BUDGETS{
    MakeBudget(WorldScale::Resident, RESIDENT_LIMITS),
    MakeBudget(WorldScale::Traversal, TRAVERSAL_LIMITS),
    MakeBudget(WorldScale::Stress, STRESS_LIMITS),
};

// ludus-style: magic-number the reference workloads are pinned here and in the budgets document.
constexpr WorldWorkload RESIDENT_WORKLOAD
{
    .ExtentXMetres = 1024,
    .ExtentZMetres = 1024,
    .SampleSpacingMetres = 1,
    .FoliagePlacementsPerSquareMetre = 0.25,
    .FoliagePageMetres = 32,
    .ResidentRadiusMetres = 0,
    .TravelSpeedMetresPerSecond = 6,
};
// ludus-style: magic-number the reference workloads are pinned here and in the budgets document.
constexpr WorldWorkload TRAVERSAL_WORKLOAD
{
    .ExtentXMetres = 16384,
    .ExtentZMetres = 16384,
    .SampleSpacingMetres = 2,
    .FoliagePlacementsPerSquareMetre = 0.05,
    .FoliagePageMetres = 64,
    .ResidentRadiusMetres = 2048,
    .TravelSpeedMetresPerSecond = 20,
};
// ludus-style: magic-number the reference workloads are pinned here and in the budgets document.
constexpr WorldWorkload STRESS_WORKLOAD
{
    .ExtentXMetres = 65536,
    .ExtentZMetres = 65536,
    .SampleSpacingMetres = 4,
    .FoliagePlacementsPerSquareMetre = 0.002,
    .FoliagePageMetres = 128,
    .ResidentRadiusMetres = 4096,
    .TravelSpeedMetresPerSecond = 60,
};

bool IsPositiveFinite(float64 value) noexcept
{
    return foundation::math::IsFinite(value) == true && value > 0;
}

bool IsNonnegativeFinite(float64 value) noexcept
{
    return foundation::math::IsFinite(value) == true && value >= 0;
}

float64 CeilDivide(float64 numerator, float64 denominator) noexcept
{
    return foundation::math::Ceil(numerator / denominator);
}

void Set(WorldValues& inoutValues, WorldMetric metric, float64 value, WorldEvidence evidence) noexcept
{
    inoutValues[static_cast<usize>(metric)] = { .Value = value, .Evidence = evidence };
}

/// Sizes in the formats' own units, derived once per workload.
struct WorkloadSizes final
{
    float64 Samples = 0;
    float64 Pages = 0;
    float64 TerrainCookedBytes = 0;
    float64 TerrainCookedBytesPerSquareMetre = 0;
    float64 PageGpuBytes = 0;
    float64 IndexBytes = 0;
    float64 WindowPagesAxis = 0;
    float64 ResidentPages = 0;
    float64 RevisionSamples = 0;
    float64 Placements = 0;
    float64 FoliageCookedBytes = 0;
    float64 FoliageCookedBytesPerSquareMetre = 0;
    float64 ResidentArea = 0;
    bool IsStreamed = false;
};

WorkloadSizes MeasureWorkload(const WorldWorkload& workload) noexcept
{
    WorkloadSizes sizes;
    const float64 cellsPerPage = workload.CellsPerPage;
    const float64 pageMetres = cellsPerPage * workload.SampleSpacingMetres;
    const float64 pagesX = CeilDivide(workload.ExtentXMetres, pageMetres);
    const float64 pagesZ = CeilDivide(workload.ExtentZMetres, pageMetres);
    sizes.Pages = pagesX * pagesZ;
    sizes.Samples = ((pagesX * cellsPerPage) + 1) * ((pagesZ * cellsPerPage) + 1);

    // A revision holds at most MAX_DOMAIN_AXIS_CELLS cells and MAX_REVISION_PAGES pages; larger Worlds cook
    // several revisions, each with its own manifest.
    const float64 domainPagesAxis =
        foundation::math::Floor(static_cast<float64>(terrain_format::MAX_DOMAIN_AXIS_CELLS) / cellsPerPage);
    const float64 revisionPagesAxis = foundation::math::Min(
        domainPagesAxis,
        foundation::math::Floor(foundation::math::Sqrt(static_cast<float64>(terrain_format::MAX_REVISION_PAGES))));
    const float64 revisions = CeilDivide(pagesX, revisionPagesAxis) * CeilDivide(pagesZ, revisionPagesAxis);
    const float64 manifestOverhead = static_cast<float64>(terrain_format::GetManifestBytes(0)) * revisions +
                                     static_cast<float64>(terrain_format::PAGE_RECORD_BYTES) * sizes.Pages;
    const float64 pageBlobBytes =
        static_cast<float64>(terrain_format::GetPageBlobBytes(workload.Encoding, workload.CellsPerPage));
    sizes.TerrainCookedBytes = (pageBlobBytes * sizes.Pages) + manifestOverhead;
    sizes.TerrainCookedBytesPerSquareMetre = sizes.TerrainCookedBytes / (sizes.Pages * pageMetres * pageMetres);
    const float64 revisionCellsAxis = foundation::math::Min(pagesX, revisionPagesAxis) * cellsPerPage;
    sizes.RevisionSamples = (revisionCellsAxis + 1) * (revisionCellsAxis + 1);

    // The static terrain renderer prepares one vertex buffer per page and shares one patch index pattern.
    const float64 cellsPerPatch = workload.CellsPerPatch;
    const float64 patchesPerPageAxis = cellsPerPage / cellsPerPatch;
    const float64 verticesPerPatch = (cellsPerPatch + 1) * (cellsPerPatch + 1);
    sizes.PageGpuBytes =
        patchesPerPageAxis * patchesPerPageAxis * verticesPerPatch * static_cast<float64>(workload.TerrainVertexBytes);
    sizes.IndexBytes = cellsPerPatch * cellsPerPatch * INDICES_PER_CELL * INDEX_BYTES;

    const float64 area = workload.ExtentXMetres * workload.ExtentZMetres;
    sizes.IsStreamed = workload.ResidentRadiusMetres > 0;
    if (sizes.IsStreamed == true)
    {
        // Pages intersecting a square of side 2R placed anywhere: the covered span plus one partial page.
        sizes.WindowPagesAxis = CeilDivide(2 * workload.ResidentRadiusMetres, pageMetres) + 1;
        const float64 windowX = foundation::math::Min(sizes.WindowPagesAxis, pagesX);
        const float64 windowZ = foundation::math::Min(sizes.WindowPagesAxis, pagesZ);
        sizes.ResidentPages = windowX * windowZ;
        sizes.ResidentArea = sizes.ResidentPages * pageMetres * pageMetres;
    }
    else
    {
        sizes.ResidentPages = sizes.Pages;
        sizes.ResidentArea = area;
    }

    sizes.Placements = workload.FoliagePlacementsPerSquareMetre * area;
    const float64 foliagePages = CeilDivide(workload.ExtentXMetres, workload.FoliagePageMetres) *
                                 CeilDivide(workload.ExtentZMetres, workload.FoliagePageMetres);
    // Thanks to Markus Mäki and Olli Tervo, Alan Wake: The Writer Who Made Us Rewrite Our Engine,
    // GDC 2011, slides 21–23, 32–34 (https://www.gdcvault.com/play/1014669/ALAN-WAKE-The-Writer-Who).
    // Account for partition overhead using LUFOL's two independent limits and the baseline layer and species.
    const float64 setsByPages = CeilDivide(foliagePages, static_cast<float64>(foliage_format::MAX_PAGES));
    const float64 setsByPlacements = CeilDivide(sizes.Placements, static_cast<float64>(foliage_format::MAX_PLACEMENTS));
    const float64 pageSets = foundation::math::Max(setsByPages, setsByPlacements);
    constexpr usize METADATA_BYTES_PER_SET =
        foliage_format::HEADER_BYTES + foliage_format::LAYER_RECORD_BYTES + foliage_format::SPECIES_RECORD_BYTES;
    sizes.FoliageCookedBytes = (sizes.Placements * static_cast<float64>(foliage_format::PLACEMENT_RECORD_BYTES)) +
                               (foliagePages * static_cast<float64>(foliage_format::PAGE_RECORD_BYTES)) +
                               (pageSets * static_cast<float64>(METADATA_BYTES_PER_SET));
    if (workload.FoliagePlacementsPerSquareMetre <= 0)
    {
        sizes.FoliageCookedBytes = 0;
    }
    sizes.FoliageCookedBytesPerSquareMetre = sizes.FoliageCookedBytes / area;
    return sizes;
}

bool IsCalibrationValid(const WorldBudgetCalibration& calibration) noexcept
{
    return IsNonnegativeFinite(calibration.CookSamplesPerSecond) == true &&
           IsNonnegativeFinite(calibration.FoliagePlacementsPerSecond) == true &&
           IsNonnegativeFinite(calibration.ReadBytesPerSecond) == true &&
           IsNonnegativeFinite(calibration.PrepareBytesPerSecond) == true &&
           IsNonnegativeFinite(calibration.StartupSeconds) == true &&
           IsNonnegativeFinite(calibration.FrameTargetBytes) == true &&
           IsNonnegativeFinite(calibration.StagingBytes) == true;
}

bool IsBudgetValid(const WorldBudget& budget) noexcept
{
    for (const float64 limit : budget.Limits)
    {
        if (IsNonnegativeFinite(limit) == false)
        {
            return false;
        }
    }
    return true;
}

bool HasOverMetric(const WorldBudgetReport& report) noexcept
{
    return report.OverCount != 0;
}

/// Apply @p steps halvings or doublings of one parameter; false when the kind does not apply to the workload.
bool TryApplyReduction(const WorldWorkload& workload,
                       WorldReductionKind kind,
                       uint32 steps,
                       WorldWorkload& outWorkload,
                       // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): both values of one parameter.
                       float64& outCurrent,
                       float64& outProposed) noexcept
{
    const float64 factor = static_cast<float64>(uint32{1} << steps);
    WorldWorkload reduced = workload;
    switch (kind)
    {
        case WorldReductionKind::CoarserSampleSpacing:
            outCurrent = workload.SampleSpacingMetres;
            reduced.SampleSpacingMetres = workload.SampleSpacingMetres * factor;
            outProposed = reduced.SampleSpacingMetres;
            break;
        case WorldReductionKind::LowerFoliageDensity:
            if (workload.FoliagePlacementsPerSquareMetre <= 0)
            {
                return false;
            }
            outCurrent = workload.FoliagePlacementsPerSquareMetre;
            reduced.FoliagePlacementsPerSquareMetre = workload.FoliagePlacementsPerSquareMetre / factor;
            outProposed = reduced.FoliagePlacementsPerSquareMetre;
            break;
        case WorldReductionKind::SmallerResidentRadius:
            if (workload.ResidentRadiusMetres <= 0 ||
                workload.ResidentRadiusMetres / factor < MIN_REDUCED_RESIDENT_RADIUS_METRES)
            {
                return false;
            }
            outCurrent = workload.ResidentRadiusMetres;
            reduced.ResidentRadiusMetres = workload.ResidentRadiusMetres / factor;
            outProposed = reduced.ResidentRadiusMetres;
            break;
        case WorldReductionKind::SmallerExtent:
            if (workload.ExtentXMetres >= workload.ExtentZMetres)
            {
                outCurrent = workload.ExtentXMetres;
                reduced.ExtentXMetres = workload.ExtentXMetres / factor;
                outProposed = reduced.ExtentXMetres;
            }
            else
            {
                outCurrent = workload.ExtentZMetres;
                reduced.ExtentZMetres = workload.ExtentZMetres / factor;
                outProposed = reduced.ExtentZMetres;
            }
            break;
    }
    if (IsWorldWorkloadValid(reduced) == false)
    {
        return false;
    }
    outWorkload = reduced;
    return true;
}

/// Reduction kinds in tie-breaking order.
constexpr usize REDUCTION_KIND_COUNT = static_cast<usize>(WorldReductionKind::SmallerExtent) + 1;
constexpr foundation::StaticArray<WorldReductionKind, REDUCTION_KIND_COUNT> REDUCTION_ORDER{
    WorldReductionKind::CoarserSampleSpacing,
    WorldReductionKind::LowerFoliageDensity,
    WorldReductionKind::SmallerResidentRadius,
    WorldReductionKind::SmallerExtent,
};
} // namespace

std::string_view GetWorldMetricName(WorldMetric metric) noexcept
{
    switch (metric)
    {
        case WorldMetric::ColdTimeToFirstControl:
            return "cold_time_to_first_control";
        case WorldMetric::WarmTimeToFirstControl:
            return "warm_time_to_first_control";
        case WorldMetric::PeakCpuBytes:
            return "peak_cpu_bytes";
        case WorldMetric::PeakGpuBytes:
            return "peak_gpu_bytes";
        case WorldMetric::ReadBytesBeforeControl:
            return "read_bytes_before_control";
        case WorldMetric::ReadBytesPerMetre:
            return "read_bytes_per_metre";
        case WorldMetric::FrameCpuP99:
            return "frame_cpu_p99";
        case WorldMetric::FrameGpuP99:
            return "frame_gpu_p99";
        case WorldMetric::WorstFrame:
            return "worst_frame";
        case WorldMetric::StallFrames:
            return "stall_frames";
        case WorldMetric::TerrainCpuP99:
            return "terrain_cpu_p99";
        case WorldMetric::TerrainGpuP99:
            return "terrain_gpu_p99";
        case WorldMetric::FoliageCpuP95:
            return "foliage_cpu_p95";
        case WorldMetric::FoliageGpuP95:
            return "foliage_gpu_p95";
        case WorldMetric::Generation:
            return "generation";
        case WorldMetric::Preview:
            return "preview";
    }
    return "unknown";
}

WorldMetricUnit GetWorldMetricUnit(WorldMetric metric) noexcept
{
    switch (metric)
    {
        case WorldMetric::PeakCpuBytes:
        case WorldMetric::PeakGpuBytes:
        case WorldMetric::ReadBytesBeforeControl:
            return WorldMetricUnit::Bytes;
        case WorldMetric::ReadBytesPerMetre:
            return WorldMetricUnit::BytesPerMetre;
        case WorldMetric::StallFrames:
            return WorldMetricUnit::Frames;
        case WorldMetric::ColdTimeToFirstControl:
        case WorldMetric::WarmTimeToFirstControl:
        case WorldMetric::FrameCpuP99:
        case WorldMetric::FrameGpuP99:
        case WorldMetric::WorstFrame:
        case WorldMetric::TerrainCpuP99:
        case WorldMetric::TerrainGpuP99:
        case WorldMetric::FoliageCpuP95:
        case WorldMetric::FoliageGpuP95:
        case WorldMetric::Generation:
        case WorldMetric::Preview:
            return WorldMetricUnit::Seconds;
    }
    return WorldMetricUnit::Seconds;
}

std::string_view GetWorldEvidenceName(WorldEvidence evidence) noexcept
{
    switch (evidence)
    {
        case WorldEvidence::Unknown:
            return "unknown";
        case WorldEvidence::LowerBound:
            return "lower_bound";
        case WorldEvidence::Estimated:
            return "estimated";
        case WorldEvidence::Measured:
            return "measured";
    }
    return "unknown";
}

std::string_view GetWorldScaleName(WorldScale scale) noexcept
{
    switch (scale)
    {
        case WorldScale::Resident:
            return "resident";
        case WorldScale::Traversal:
            return "traversal";
        case WorldScale::Stress:
            return "stress";
    }
    return "unknown";
}

WorldWorkload GetReferenceWorldWorkload(WorldScale scale) noexcept
{
    switch (scale)
    {
        case WorldScale::Resident:
            return RESIDENT_WORKLOAD;
        case WorldScale::Traversal:
            return TRAVERSAL_WORKLOAD;
        case WorldScale::Stress:
            return STRESS_WORKLOAD;
    }
    return RESIDENT_WORKLOAD;
}

const WorldBudget& GetNativeDesktopWorldBudget(WorldScale scale) noexcept
{
    const usize index = static_cast<usize>(scale);
    return NATIVE_DESKTOP_BUDGETS[index < WORLD_SCALE_COUNT ? index : 0];
}

bool IsWorldWorkloadValid(const WorldWorkload& workload) noexcept
{
    return IsPositiveFinite(workload.ExtentXMetres) == true && IsPositiveFinite(workload.ExtentZMetres) == true &&
           IsPositiveFinite(workload.SampleSpacingMetres) == true && workload.CellsPerPage != 0 &&
           workload.CellsPerPage <= terrain_format::MAX_PAGE_AXIS_CELLS && workload.CellsPerPatch != 0 &&
           workload.CellsPerPage % workload.CellsPerPatch == 0 &&
           terrain_format::GetHeightCodeBytes(workload.Encoding) != 0 && workload.TerrainVertexBytes != 0 &&
           IsNonnegativeFinite(workload.FoliagePlacementsPerSquareMetre) == true &&
           IsPositiveFinite(workload.FoliagePageMetres) == true &&
           IsNonnegativeFinite(workload.ResidentRadiusMetres) == true &&
           IsPositiveFinite(workload.TravelSpeedMetresPerSecond) == true;
}

WorldBudgetStatus EstimateWorldCosts(const WorldWorkload& workload,
                                     const WorldBudgetCalibration& calibration,
                                     WorldValues& outValues) noexcept
{
    if (IsWorldWorkloadValid(workload) == false || IsCalibrationValid(calibration) == false)
    {
        return WorldBudgetStatus::InvalidArgument;
    }
    const WorkloadSizes sizes = MeasureWorkload(workload);
    WorldValues values{};
    const bool hasFoliage = workload.FoliagePlacementsPerSquareMetre > 0;
    const WorldEvidence gpuEvidence = hasFoliage == true ? WorldEvidence::LowerBound : WorldEvidence::Estimated;

    // GPU: the resident terrain plus, for a resident World, the replacement candidate; for a streamed World, one
    // arriving and one retiring window edge in flight.
    const float64 residentGpuBytes = (sizes.ResidentPages * sizes.PageGpuBytes) + sizes.IndexBytes;
    float64 peakGpuBytes = residentGpuBytes * RESIDENT_REPLACEMENT_COPIES;
    float64 residentCookedBytes = sizes.TerrainCookedBytes + sizes.FoliageCookedBytes;
    float64 readPerMetre = 0;
    if (sizes.IsStreamed == true)
    {
        const float64 edgePages = (WINDOW_EDGES_PER_STEP * sizes.WindowPagesAxis) - 1;
        peakGpuBytes = residentGpuBytes + (2 * edgePages * sizes.PageGpuBytes);
        residentCookedBytes =
            sizes.ResidentArea * (sizes.TerrainCookedBytesPerSquareMetre + sizes.FoliageCookedBytesPerSquareMetre);
        const float64 pageMetres = static_cast<float64>(workload.CellsPerPage) * workload.SampleSpacingMetres;
        const float64 windowWidth = sizes.WindowPagesAxis * pageMetres;
        readPerMetre = windowWidth * (sizes.TerrainCookedBytesPerSquareMetre + sizes.FoliageCookedBytesPerSquareMetre);
    }
    peakGpuBytes += calibration.FrameTargetBytes + calibration.StagingBytes;
    Set(values, WorldMetric::PeakGpuBytes, peakGpuBytes, gpuEvidence);
    Set(values, WorldMetric::ReadBytesBeforeControl, residentCookedBytes, WorldEvidence::Estimated);
    Set(values, WorldMetric::ReadBytesPerMetre, readPerMetre, WorldEvidence::Estimated);

    // CPU: the larger of cooking one revision (its binary32 field, cooked pages and foliage records) and running
    // (resident cooked products, a resident replacement copy and one page of prepared vertices).
    const float64 revisionShare = sizes.RevisionSamples / sizes.Samples;
    const float64 cookCpuBytes = (sizes.RevisionSamples * FIELD_SAMPLE_BYTES) +
                                 (revisionShare * (sizes.TerrainCookedBytes + sizes.FoliageCookedBytes));
    const float64 runtimeCopies = sizes.IsStreamed == true ? 1 : RESIDENT_REPLACEMENT_COPIES;
    const float64 runtimeCpuBytes = (residentCookedBytes * runtimeCopies) + sizes.PageGpuBytes;
    Set(values,
        WorldMetric::PeakCpuBytes,
        foundation::math::Max(cookCpuBytes, runtimeCpuBytes),
        WorldEvidence::Estimated);

    // Times divide sizes by the calibration's measured rates.
    const bool canTimeCook =
        calibration.CookSamplesPerSecond > 0 && (hasFoliage == false || calibration.FoliagePlacementsPerSecond > 0);
    const bool canTimeLoad = calibration.ReadBytesPerSecond > 0 && calibration.PrepareBytesPerSecond > 0;
    if (canTimeCook == true)
    {
        const float64 foliageSeconds =
            hasFoliage == true ? sizes.Placements / calibration.FoliagePlacementsPerSecond : 0;
        Set(values,
            WorldMetric::Generation,
            (sizes.Samples / calibration.CookSamplesPerSecond) + foliageSeconds,
            WorldEvidence::Estimated);
    }
    if (canTimeLoad == true)
    {
        const float64 warmSeconds = calibration.StartupSeconds +
                                    (residentCookedBytes / calibration.ReadBytesPerSecond) +
                                    (residentGpuBytes / calibration.PrepareBytesPerSecond);
        Set(values, WorldMetric::WarmTimeToFirstControl, warmSeconds, WorldEvidence::Estimated);
        if (canTimeCook == true)
        {
            // A cold start generates what the first view needs: the whole resident World or the spawn window.
            const float64 residentShare = sizes.ResidentArea / (workload.ExtentXMetres * workload.ExtentZMetres);
            const float64 coldCookSeconds =
                foundation::math::Min(1.0, residentShare) * values[static_cast<usize>(WorldMetric::Generation)].Value;
            Set(values, WorldMetric::ColdTimeToFirstControl, warmSeconds + coldCookSeconds, WorldEvidence::Estimated);
        }
    }
    outValues = values;
    return WorldBudgetStatus::Success;
}

WorldBudgetStatus
EvaluateWorldBudget(const WorldValues& values, const WorldBudget& budget, WorldBudgetReport& outReport) noexcept
{
    if (IsBudgetValid(budget) == false)
    {
        return WorldBudgetStatus::InvalidArgument;
    }
    WorldBudgetReport report;
    float64 largestRatio = 0;
    bool isLimitingZero = false;
    for (usize index = 0; index < WORLD_METRIC_COUNT; ++index)
    {
        const WorldValue& value = values[index];
        if (value.Evidence != WorldEvidence::Unknown && IsNonnegativeFinite(value.Value) == false)
        {
            return WorldBudgetStatus::InvalidArgument;
        }
        const float64 limit = budget.Limits[index];
        WorldMetricResult& result = report.Metrics[index];
        result.Value = value;
        result.Limit = limit;
        if (value.Evidence == WorldEvidence::Unknown)
        {
            result.Verdict = WorldVerdict::Unverified;
        }
        else if (value.Value > limit)
        {
            result.Verdict = WorldVerdict::Over;
        }
        else
        {
            result.Verdict =
                value.Evidence == WorldEvidence::LowerBound ? WorldVerdict::Unverified : WorldVerdict::Within;
        }
        if (result.Verdict == WorldVerdict::Unverified)
        {
            ++report.UnverifiedCount;
        }
        else if (result.Verdict == WorldVerdict::Over)
        {
            ++report.OverCount;
            // A zero limit admits nothing, so any excess over it outranks every finite ratio.
            const bool isZeroLimit = limit <= 0;
            const float64 ratio = isZeroLimit == true ? value.Value : value.Value / limit;
            const bool isMoreSevere = isZeroLimit == isLimitingZero ? ratio > largestRatio : isZeroLimit;
            if (report.OverCount == 1 || isMoreSevere == true)
            {
                largestRatio = ratio;
                isLimitingZero = isZeroLimit;
                report.LimitingMetric = static_cast<WorldMetric>(index);
            }
        }
    }
    outReport = report;
    return WorldBudgetStatus::Success;
}

WorldBudgetStatus CheckWorldBudget(const WorldWorkload& workload,
                                   const WorldBudget& budget,
                                   WorldValues& outValues,
                                   WorldBudgetReport& outReport) noexcept
{
    WorldValues values{};
    const WorldBudgetStatus estimated = EstimateWorldCosts(workload, budget.Calibration, values);
    if (estimated != WorldBudgetStatus::Success)
    {
        return estimated;
    }
    WorldBudgetReport report;
    const WorldBudgetStatus evaluated = EvaluateWorldBudget(values, budget, report);
    if (evaluated != WorldBudgetStatus::Success)
    {
        return evaluated;
    }
    outValues = values;
    outReport = report;
    return WorldBudgetStatus::Success;
}

WorldBudgetStatus TryFindWorldBudgetReduction(const WorldWorkload& workload,
                                              const WorldBudget& budget,
                                              WorldBudgetReduction& outReduction) noexcept
{
    WorldValues values{};
    WorldBudgetReport report;
    const WorldBudgetStatus checked = CheckWorldBudget(workload, budget, values, report);
    if (checked != WorldBudgetStatus::Success)
    {
        return checked;
    }
    if (HasOverMetric(report) == false)
    {
        return WorldBudgetStatus::WithinBudget;
    }
    bool hasProposal = false;
    WorldBudgetReduction best;
    for (const WorldReductionKind kind : REDUCTION_ORDER)
    {
        for (uint32 steps = 1; steps <= MAX_WORLD_REDUCTION_STEPS; ++steps)
        {
            if (hasProposal == true && steps >= best.Steps)
            {
                break;
            }
            WorldWorkload reduced;
            float64 current = 0;
            float64 proposed = 0;
            if (TryApplyReduction(workload, kind, steps, reduced, current, proposed) == false)
            {
                break;
            }
            WorldValues reducedValues{};
            WorldBudgetReport reducedReport;
            if (CheckWorldBudget(reduced, budget, reducedValues, reducedReport) != WorldBudgetStatus::Success)
            {
                break;
            }
            if (HasOverMetric(reducedReport) == false)
            {
                best =
                {
                    .Kind = kind,
                    .LimitingMetric = report.LimitingMetric,
                    .CurrentValue = current,
                    .ProposedValue = proposed,
                    .Steps = steps,
                    .ProposedWorkload = reduced,
                    .ProposedReport = reducedReport,
                };
                hasProposal = true;
                break;
            }
        }
    }
    if (hasProposal == false)
    {
        return WorldBudgetStatus::NoReduction;
    }
    outReduction = best;
    return WorldBudgetStatus::Success;
}
} // namespace ludus::content::world_budget
