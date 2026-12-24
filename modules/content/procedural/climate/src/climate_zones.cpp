// EG5 climate zones: rectangles of contrasting height and exposure found on a coarse analysis grid over the EG0
// fields. Weather regions are rectangles, so zones are too.
#include <ludus/content/procedural/climate/climate_generation.h>

#include "internal/climate_response.h"
#include "internal/climate_text.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::int64;
using weather::WeatherBoundsMetres;

/// Analysis cells along each axis; enough to place a region without following every ridge.
constexpr uint32 MAX_ANALYSIS_CELLS = 16;
/// Smallest region in analysis cells, unless the terrain has fewer; smaller patches are detail, not climate.
constexpr uint32 MIN_REGION_CELLS = 4;
/// Share of a region's shorter side that its inward feather covers.
constexpr float64 REGION_FEATHER_SHARE = 0.25;

/// Height and exposure departure of one terrain sample.
struct TerrainSample final
{
    float64 HeightMetres = 0;
    float64 ExposureDeparture = 0;
};

/// Mean height and exposure departure of a set of samples.
struct TerrainMean final
{
    float64 HeightSum = 0;
    float64 ExposureSum = 0;
    foundation::uint64 Count = 0;

    void Add(const TerrainSample& sample) noexcept
    {
        HeightSum += sample.HeightMetres;
        ExposureSum += sample.ExposureDeparture;
        ++Count;
    }
    [[nodiscard]] float64 GetHeight() const noexcept
    {
        return Count == 0 ? 0 : HeightSum / static_cast<float64>(Count);
    }
    [[nodiscard]] float64 GetExposure() const noexcept
    {
        return Count == 0 ? 0 : ExposureSum / static_cast<float64>(Count);
    }
};

/// Terrain samples of a field set with their World positions.
class TerrainSampler final
{
public:
    explicit TerrainSampler(const EnvironmentFieldSet& fields) noexcept
        : mFields(fields),
          mRegion(fields.HasTerrain() == true ? fields.GetGridRegion() : terrain::TerrainSampleRegion{}),
          mFlatExposure(math::Sin(static_cast<float64>(fields.GetParameters().Exposure.ElevationRadians)))
    {
        if (fields.HasTerrain() == true)
        {
            mColumns = static_cast<uint32>(mRegion.Maximum.X - mRegion.Minimum.X) + 1;
            mRows = static_cast<uint32>(mRegion.Maximum.Z - mRegion.Minimum.Z) + 1;
        }
    }
    [[nodiscard]] uint32 GetColumns() const noexcept
    {
        return mColumns;
    }
    [[nodiscard]] uint32 GetRows() const noexcept
    {
        return mRows;
    }
    /// World position of a sample; column and row are inside the grid.
    void ReadPosition(uint32 column, uint32 row, float64& outX, float64& outZ) const noexcept
    {
        const EnvironmentFieldStatus status = mFields.TryGetSampleWorldPosition(getAddress(column, row), outX, outZ);
        LUDUS_ASSERT(status == EnvironmentFieldStatus::Success);
        static_cast<void>(status);
    }
    /// Height and exposure departure of a sample; column and row are inside the grid.
    [[nodiscard]] TerrainSample ReadSample(uint32 column, uint32 row) const noexcept
    {
        EnvironmentScalarSample height{};
        EnvironmentScalarSample exposure{};
        const EnvironmentFieldStatus heightStatus =
            mFields.TryReadGridSampleScalar(EnvironmentFieldChannel::Elevation, getAddress(column, row), height);
        const EnvironmentFieldStatus exposureStatus =
            mFields.TryReadGridSampleScalar(EnvironmentFieldChannel::Exposure, getAddress(column, row), exposure);
        LUDUS_ASSERT(heightStatus == EnvironmentFieldStatus::Success &&
                     exposureStatus == EnvironmentFieldStatus::Success);
        static_cast<void>(heightStatus);
        static_cast<void>(exposureStatus);
        return {
            static_cast<float64>(height.Value),
            static_cast<float64>(exposure.Value) - mFlatExposure,
        };
    }

private:
    [[nodiscard]] terrain::TerrainSampleAddress getAddress(uint32 column, uint32 row) const noexcept
    {
        return {mRegion.Minimum.X + static_cast<int64>(column), mRegion.Minimum.Z + static_cast<int64>(row)};
    }

    const EnvironmentFieldSet& mFields;
    terrain::TerrainSampleRegion mRegion{};
    float64 mFlatExposure = 0;
    uint32 mColumns = 0;
    uint32 mRows = 0;
};

[[nodiscard]] bool IsInside(const WeatherBoundsMetres& bounds, float64 x, float64 z) noexcept
{
    return x >= bounds.MinimumX && x <= bounds.MaximumX && z >= bounds.MinimumZ && z <= bounds.MaximumZ;
}

[[nodiscard]] bool IsContained(const WeatherBoundsMetres& inner, const WeatherBoundsMetres& outer) noexcept
{
    return IsInside(outer, inner.MinimumX, inner.MinimumZ) == true &&
           IsInside(outer, inner.MaximumX, inner.MaximumZ) == true;
}

/// Whether the edges are finite and enclose an area.
[[nodiscard]] bool IsUsable(const WeatherBoundsMetres& bounds) noexcept
{
    return math::IsFinite(bounds.MinimumX) == true && math::IsFinite(bounds.MinimumZ) == true &&
           math::IsFinite(bounds.MaximumX) == true && math::IsFinite(bounds.MaximumZ) == true &&
           bounds.MinimumX < bounds.MaximumX && bounds.MinimumZ < bounds.MaximumZ;
}

[[nodiscard]] ClimateGenerationStatus
Fail(ClimateGenerationStatus status,
     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the message and its repair are distinct named texts.
     std::string_view message,
     std::string_view repair,
     ClimateGenerationFailure& outFailure) noexcept
{
    ClimateMessageBuffer messageText{};
    AppendClimateText(messageText, message);
    ClimateMessageBuffer repairText{};
    AppendClimateText(repairText, repair);
    outFailure = {};
    SetClimateMessage(outFailure.Message, messageText);
    SetClimateMessage(outFailure.Repair, repairText);
    return status;
}

/// One analysis cell; consecutive cells share their boundary samples.
struct AnalysisCell final
{
    /// Temperature departure from the terrain mean, in degrees Celsius.
    float64 Departure = 0;
    /// Whether the cell may still join a region.
    bool IsAvailable = false;
};

/// Inclusive rectangle of analysis cells.
struct CellRectangle final
{
    uint32 FirstColumn = 0;
    uint32 FirstRow = 0;
    uint32 LastColumn = 0;
    uint32 LastRow = 0;
    /// Sum of the absolute departures; zero when no rectangle qualifies.
    float64 Score = 0;
};

/// Coarse grid of temperature departures over the terrain.
class AnalysisGrid final
{
public:
    AnalysisGrid(const TerrainSampler& sampler,
                 const ClimateProfile& profile,
                 const WeatherBoundsMetres& domain) noexcept
        : mSampler(sampler), mColumns(math::Min(sampler.GetColumns() - 1, MAX_ANALYSIS_CELLS)),
          mRows(math::Min(sampler.GetRows() - 1, MAX_ANALYSIS_CELLS))
    {
        float64 departureSum = 0;
        for (uint32 row = 0; row < mRows; ++row)
        {
            for (uint32 column = 0; column < mColumns; ++column)
            {
                AnalysisCell& cell = getCell(column, row);
                cell.Departure = computeTemperature(profile, column, row);
                cell.IsAvailable = IsContained(ComputeBounds({column, row, column, row, 0}), domain);
                departureSum += cell.Departure;
            }
        }
        const float64 mean = departureSum / static_cast<float64>(mColumns * mRows);
        for (uint32 row = 0; row < mRows; ++row)
        {
            for (uint32 column = 0; column < mColumns; ++column)
            {
                getCell(column, row).Departure -= mean;
            }
        }
    }

    /// World rectangle of a cell rectangle.
    [[nodiscard]] WeatherBoundsMetres ComputeBounds(const CellRectangle& cells) const noexcept
    {
        WeatherBoundsMetres bounds{};
        mSampler.ReadPosition(getFirstSample(cells.FirstColumn, mColumns, mSampler.GetColumns()),
                              getFirstSample(cells.FirstRow, mRows, mSampler.GetRows()),
                              bounds.MinimumX,
                              bounds.MinimumZ);
        mSampler.ReadPosition(getFirstSample(cells.LastColumn + 1, mColumns, mSampler.GetColumns()),
                              getFirstSample(cells.LastRow + 1, mRows, mSampler.GetRows()),
                              bounds.MaximumX,
                              bounds.MaximumZ);
        return bounds;
    }

    /// Withdraw every cell that a region overlaps.
    void Reserve(const WeatherBoundsMetres& bounds) noexcept
    {
        for (uint32 row = 0; row < mRows; ++row)
        {
            for (uint32 column = 0; column < mColumns; ++column)
            {
                const WeatherBoundsMetres cell = ComputeBounds({column, row, column, row, 0});
                if (cell.MinimumX < bounds.MaximumX && cell.MaximumX > bounds.MinimumX &&
                    cell.MinimumZ < bounds.MaximumZ && cell.MaximumZ > bounds.MinimumZ)
                {
                    getCell(column, row).IsAvailable = false;
                }
            }
        }
    }

    /// Rectangle of available cells on one side of the mean, each at least contrast away from it, with the largest
    /// summed departure. The first in row order wins a tie. A zero score means that none qualifies.
    [[nodiscard]] CellRectangle FindRegion(float64 contrast) const noexcept
    {
        const RegionRule rule{contrast, math::Min(MIN_REGION_CELLS, mColumns * mRows)};
        CellRectangle best{};
        for (uint32 row = 0; row < mRows; ++row)
        {
            for (uint32 column = 0; column < mColumns; ++column)
            {
                extendRegion(column, row, rule, best);
            }
        }
        return best;
    }

private:
    /// What a rectangle of cells needs to form a region.
    struct RegionRule final
    {
        /// Least temperature departure of every cell, in degrees Celsius.
        float64 Contrast = 0;
        uint32 MinimumCells = 0;
    };

    [[nodiscard]] static uint32 getFirstSample(uint32 cell, uint32 cellCount, uint32 sampleCount) noexcept
    {
        return static_cast<uint32>((static_cast<foundation::uint64>(cell) * (sampleCount - 1)) / cellCount);
    }
    [[nodiscard]] AnalysisCell& getCell(uint32 column, uint32 row) noexcept
    {
        return mCells[(static_cast<usize>(row) * MAX_ANALYSIS_CELLS) + column];
    }
    [[nodiscard]] const AnalysisCell& getCell(uint32 column, uint32 row) const noexcept
    {
        return mCells[(static_cast<usize>(row) * MAX_ANALYSIS_CELLS) + column];
    }

    /// Mean temperature change of a cell's samples.
    [[nodiscard]] float64 computeTemperature(const ClimateProfile& profile, uint32 column, uint32 row) const noexcept
    {
        TerrainMean mean{};
        const uint32 lastColumn = getFirstSample(column + 1, mColumns, mSampler.GetColumns());
        const uint32 lastRow = getFirstSample(row + 1, mRows, mSampler.GetRows());
        for (uint32 z = getFirstSample(row, mRows, mSampler.GetRows()); z <= lastRow; ++z)
        {
            for (uint32 x = getFirstSample(column, mColumns, mSampler.GetColumns()); x <= lastColumn; ++x)
            {
                mean.Add(mSampler.ReadSample(x, z));
            }
        }
        return ComputeHeightTemperature(profile, mean.GetHeight()) +
               ComputeExposureTemperature(profile, mean.GetExposure());
    }

    /// Grow rectangles from one corner toward larger columns and rows and keep the best.
    void
    extendRegion(uint32 firstColumn, uint32 firstRow, const RegionRule& rule, CellRectangle& inoutBest) const noexcept
    {
        const bool isWarm = getCell(firstColumn, firstRow).Departure > 0;
        uint32 endColumn = mColumns;
        // Sums of absolute departures of the columns, from the first row to the current one.
        foundation::StaticArray<float64, MAX_ANALYSIS_CELLS> columnSums{};
        for (uint32 row = firstRow; row < mRows; ++row)
        {
            uint32 column = firstColumn;
            for (; column < endColumn && isMember(column, row, isWarm, rule.Contrast) == true; ++column)
            {
                columnSums[column] += math::Abs(getCell(column, row).Departure);
            }
            endColumn = column;
            float64 score = 0;
            for (uint32 last = firstColumn; last < endColumn; ++last)
            {
                score += columnSums[last];
                const uint32 cellCount = (last - firstColumn + 1) * (row - firstRow + 1);
                if (cellCount >= rule.MinimumCells && score > inoutBest.Score)
                {
                    inoutBest = {firstColumn, firstRow, last, row, score};
                }
            }
        }
    }

    [[nodiscard]] bool isMember(uint32 column, uint32 row, bool isWarm, float64 contrast) const noexcept
    {
        const AnalysisCell& cell = getCell(column, row);
        return cell.IsAvailable == true && (isWarm == true ? cell.Departure >= contrast : cell.Departure <= -contrast);
    }

    const TerrainSampler& mSampler;
    uint32 mColumns = 0;
    uint32 mRows = 0;
    foundation::StaticArray<AnalysisCell, static_cast<usize>(MAX_ANALYSIS_CELLS) * MAX_ANALYSIS_CELLS> mCells{};
};

/// Set each zone's terrain evidence from the samples it covers. The default zone takes the samples outside every
/// region, or all samples when regions cover the terrain.
void MeasureZones(const TerrainSampler& sampler, ClimateZones& inoutZones) noexcept
{
    foundation::StaticArray<TerrainMean, MAX_CLIMATE_ZONES> means{};
    TerrainMean everywhere{};
    for (uint32 row = 0; row < sampler.GetRows(); ++row)
    {
        for (uint32 column = 0; column < sampler.GetColumns(); ++column)
        {
            float64 x = 0;
            float64 z = 0;
            sampler.ReadPosition(column, row, x, z);
            const TerrainSample sample = sampler.ReadSample(column, row);
            everywhere.Add(sample);
            bool isInRegion = false;
            for (usize i = 1; i < inoutZones.GetSize(); ++i)
            {
                if (IsInside(inoutZones[i].BoundsWorld, x, z) == true)
                {
                    means[i].Add(sample);
                    isInRegion = true;
                }
            }
            if (isInRegion == false)
            {
                means[0].Add(sample);
            }
        }
    }
    if (means[0].Count == 0)
    {
        means[0] = everywhere;
    }
    for (usize i = 0; i < inoutZones.GetSize(); ++i)
    {
        inoutZones[i].HasTerrainEvidence = means[i].Count != 0;
        inoutZones[i].HeightMetres = means[i].GetHeight();
        inoutZones[i].ExposureDeparture = means[i].GetExposure();
    }
}

/// Name a derived zone after the terrain property that sets it apart from the default zone.
void NameZone(const ClimateProfile& profile, usize index, ClimateZones& inoutZones) noexcept
{
    ClimateZone& zone = inoutZones[index];
    const ClimateZone& surroundings = inoutZones[0];
    const float64 heightTerm = ComputeHeightTemperature(profile, zone.HeightMetres) -
                               ComputeHeightTemperature(profile, surroundings.HeightMetres);
    const float64 exposureTerm = ComputeExposureTemperature(profile, zone.ExposureDeparture) -
                                 ComputeExposureTemperature(profile, surroundings.ExposureDeparture);
    std::string_view base = zone.ExposureDeparture > surroundings.ExposureDeparture ? "Sunlit ground" : "Shaded ground";
    if (math::Abs(heightTerm) >= math::Abs(exposureTerm))
    {
        base = zone.HeightMetres > surroundings.HeightMetres ? "High ground" : "Low ground";
    }
    uint32 suffix = 1;
    bool isUnique = false;
    while (isUnique == false)
    {
        zone.Name.Clear();
        AppendClimateText(zone.Name, base);
        if (suffix > 1)
        {
            AppendClimateText(zone.Name, " ");
            AppendClimateNumber(zone.Name, static_cast<float64>(suffix));
        }
        isUnique = true;
        for (usize i = 0; i < inoutZones.GetSize(); ++i)
        {
            if (i != index && inoutZones[i].Name.GetView() == zone.Name.GetView())
            {
                isUnique = false;
            }
        }
        ++suffix;
    }
}

[[nodiscard]] uint32 FindFreeKey(const ClimateZones& zones) noexcept
{
    uint32 key = 0;
    bool isUsed = true;
    while (isUsed == true)
    {
        ++key;
        isUsed = false;
        for (const ClimateZone& zone : zones)
        {
            isUsed = isUsed == true || zone.Key == key;
        }
    }
    return key;
}

[[nodiscard]] ClimateGenerationStatus CheckArguments(const ClimateProfile& profile,
                                                     const ClimateZoneParameters& parameters,
                                                     foundation::BorrowedView<const ClimateZone> pinnedZones,
                                                     ClimateGenerationFailure& outFailure) noexcept
{
    ClimateProfileFailure profileFailure{};
    if (ValidateClimateProfile(profile, profileFailure) != ClimateProfileStatus::Success)
    {
        return Fail(ClimateGenerationStatus::InvalidProfile,
                    profileFailure.Message.View(),
                    profileFailure.Repair.View(),
                    outFailure);
    }
    if (IsUsable(parameters.DomainWorld) == false)
    {
        return Fail(ClimateGenerationStatus::InvalidArgument,
                    "The climate domain is empty or not finite.",
                    "Enter a domain whose east and south edges lie beyond its west and north edges.",
                    outFailure);
    }
    if (parameters.MaximumRegions > weather_format::MAX_WEATHER_REGIONS ||
        pinnedZones.GetSize() > weather_format::MAX_WEATHER_REGIONS)
    {
        return Fail(ClimateGenerationStatus::InvalidArgument,
                    "A climate holds at most 8 regions.",
                    "Lower the region limit to 8 or less.",
                    outFailure);
    }
    if (math::IsFinite(parameters.ContrastCelsius) == false || parameters.ContrastCelsius <= 0)
    {
        return Fail(ClimateGenerationStatus::InvalidArgument,
                    "The region contrast must be greater than zero.",
                    "Enter a contrast such as 0.5 degrees Celsius.",
                    outFailure);
    }
    for (usize i = 0; i < pinnedZones.GetSize(); ++i)
    {
        const ClimateZone& zone = pinnedZones[i];
        bool isValid = zone.Key > 0 && zone.Key < MAX_CLIMATE_ZONES && IsUsable(zone.BoundsWorld) == true &&
                       IsContained(zone.BoundsWorld, parameters.DomainWorld) == true;
        for (usize other = 0; other < i; ++other)
        {
            isValid = isValid == true && pinnedZones[other].Key != zone.Key;
        }
        if (isValid == false)
        {
            ClimateMessageBuffer message{};
            AppendClimateTexts(
                message,
                {"Region \"", zone.Name.GetView(), "\" is empty or reaches outside the climate domain."});
            return Fail(ClimateGenerationStatus::InvalidArgument,
                        message.GetView(),
                        "Shrink the region or enlarge the climate domain.",
                        outFailure);
        }
    }
    return ClimateGenerationStatus::Success;
}
} // namespace

ClimateGenerationStatus TryDeriveClimateZones(const EnvironmentFieldSet& fields,
                                              const ClimateProfile& profile,
                                              const ClimateZoneParameters& parameters,
                                              foundation::BorrowedView<const ClimateZone> pinnedZones,
                                              ClimateZones& outZones,
                                              ClimateGenerationFailure& outFailure) noexcept
{
    const ClimateGenerationStatus status = CheckArguments(profile, parameters, pinnedZones, outFailure);
    if (status != ClimateGenerationStatus::Success)
    {
        return status;
    }
    ClimateZones zones;
    ClimateZone surroundings{};
    AppendClimateText(surroundings.Name, "Surroundings");
    bool isAdded = zones.TryAdd(surroundings);
    for (const ClimateZone& pinned : pinnedZones)
    {
        isAdded = isAdded == true && zones.TryAdd(pinned) == true;
    }
    LUDUS_ASSERT(isAdded == true);
    const TerrainSampler sampler(fields);
    if (sampler.GetColumns() < 2 || sampler.GetRows() < 2)
    {
        for (ClimateZone& zone : zones)
        {
            zone.HasTerrainEvidence = false;
            zone.HeightMetres = profile.ReferenceHeightMetres;
            zone.ExposureDeparture = 0;
        }
        outZones = zones;
        outFailure = {};
        return ClimateGenerationStatus::Success;
    }
    AnalysisGrid grid(sampler, profile, parameters.DomainWorld);
    const usize firstDerived = zones.GetSize();
    for (const ClimateZone& pinned : pinnedZones)
    {
        grid.Reserve(pinned.BoundsWorld);
    }
    bool canExtend = true;
    while (canExtend == true && zones.GetSize() <= parameters.MaximumRegions)
    {
        const CellRectangle cells = grid.FindRegion(parameters.ContrastCelsius);
        canExtend = cells.Score > 0;
        if (canExtend == true)
        {
            ClimateZone zone{};
            zone.Key = FindFreeKey(zones);
            zone.BoundsWorld = grid.ComputeBounds(cells);
            zone.FeatherMetres =
                REGION_FEATHER_SHARE * math::Min(zone.BoundsWorld.MaximumX - zone.BoundsWorld.MinimumX,
                                                 zone.BoundsWorld.MaximumZ - zone.BoundsWorld.MinimumZ);
            grid.Reserve(zone.BoundsWorld);
            isAdded = zones.TryAdd(zone);
            LUDUS_ASSERT(isAdded == true);
        }
    }
    static_cast<void>(isAdded);
    MeasureZones(sampler, zones);
    // A region without samples of its own, such as one the author moved off the terrain, follows the reference height.
    for (ClimateZone& zone : zones)
    {
        if (zone.HasTerrainEvidence == false)
        {
            zone.HeightMetres = profile.ReferenceHeightMetres;
            zone.ExposureDeparture = 0;
        }
    }
    for (usize i = firstDerived; i < zones.GetSize(); ++i)
    {
        NameZone(profile, i, zones);
    }
    outZones = zones;
    outFailure = {};
    return ClimateGenerationStatus::Success;
}
} // namespace ludus::content::procedural
