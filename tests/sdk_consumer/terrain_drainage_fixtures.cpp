#include "terrain_drainage_fixtures.h"

#include <ludus/foundation/math/scalar.hpp>

// The source digest is over binary32 heights, so preserve the same intermediate arithmetic on each host.
#if defined(__clang__)
#    pragma clang fp contract(off)
#elif defined(_MSC_VER)
#    pragma fp_contract(off)
#endif

namespace ludus::content::terrain::testing
{
namespace
{
using foundation::StaticArray;
namespace math = foundation::math;

/// A raised trough between the two tributaries along z = 34, with its sill at x = 24.
constexpr float64 DIVIDE_WEST_X = 12;
constexpr float64 DIVIDE_EAST_X = 36;
/// The sill stands this far above the channel beds where the trough meets them.
constexpr float64 DIVIDE_SILL_RISE_METRES = 1.5;
/// The trough floor falls this many metres per metre from the sill toward each tributary.
constexpr float64 DIVIDE_FALL = 0.05;
constexpr float64 CHANNEL_BASE_METRES = 10;
/// Channel beds rise this many metres per metre of +Z.
constexpr float64 CHANNEL_GRADIENT = 0.1;
/// Valley walls rise this many metres per metre of distance from the nearest channel or trough.
constexpr float64 VALLEY_SIDE_SLOPE = 0.6;
/// Every border sample but the outlet, above the whole interior.
constexpr float32 RIM_METRES = 45;
/// The dam crest, above the divide's sill, so tributary B's upper reach spills across the divide into A.
constexpr float32 DAM_CREST_METRES = 24;

/// The main stem and the two tributaries.
constexpr usize BASIN_CHANNEL_COUNT = 3;

/// A straight channel from its upstream point to its downstream point.
struct ChannelLine final
{
    float64 UpstreamX = 0;
    float64 UpstreamZ = 0;
    float64 DownstreamX = 0;
    float64 DownstreamZ = 0;
};

/// Distance from (x, z) to the closest point of a line, and that point.
struct LineProximity final
{
    float64 Distance = 0;
    float64 ClosestX = 0;
    float64 ClosestZ = 0;
};

[[nodiscard]] LineProximity MeasureLineProximity(const ChannelLine& line, float64 x, float64 z)
{
    const float64 directionX = line.DownstreamX - line.UpstreamX;
    const float64 directionZ = line.DownstreamZ - line.UpstreamZ;
    const float64 lengthSquared = (directionX * directionX) + (directionZ * directionZ);
    const float64 projection =
        (((x - line.UpstreamX) * directionX) + ((z - line.UpstreamZ) * directionZ)) / lengthSquared;
    const float64 t = math::Clamp(projection, 0.0, 1.0);
    LineProximity proximity;
    proximity.ClosestX = line.UpstreamX + (t * directionX);
    proximity.ClosestZ = line.UpstreamZ + (t * directionZ);
    const float64 offsetX = x - proximity.ClosestX;
    const float64 offsetZ = z - proximity.ClosestZ;
    proximity.Distance = math::Sqrt((offsetX * offsetX) + (offsetZ * offsetZ));
    return proximity;
}

/// The basin: the lowest of a cone around each channel (bed rising with +Z) and around the divide trough (floor
/// falling from its sill to both tributaries), inside a rim broken only by the outlet.
[[nodiscard]] float32 ComputeBasinElevation(uint32 column, uint32 row, uint32 columns, uint32 rows)
{
    const bool isBorder = column == 0 || row == 0 || column + 1 == columns || row + 1 == rows;
    if (isBorder == true && (column != OUTLET_COLUMN || row != OUTLET_ROW))
    {
        return RIM_METRES;
    }
    const float64 x = static_cast<float64>(column);
    const float64 z = static_cast<float64>(row);
    const StaticArray<ChannelLine, BASIN_CHANNEL_COUNT> channels{{
        {CONFLUENCE_COLUMN, CONFLUENCE_ROW, OUTLET_COLUMN, OUTLET_ROW},
        {TRIBUTARY_A_HEAD_COLUMN, TRIBUTARY_HEAD_ROW, CONFLUENCE_COLUMN, CONFLUENCE_ROW},
        {TRIBUTARY_B_HEAD_COLUMN, TRIBUTARY_HEAD_ROW, CONFLUENCE_COLUMN, CONFLUENCE_ROW},
    }};
    float64 elevation = static_cast<float64>(RIM_METRES);
    for (const ChannelLine& channel : channels)
    {
        const LineProximity proximity = MeasureLineProximity(channel, x, z);
        const float64 bed = CHANNEL_BASE_METRES + (CHANNEL_GRADIENT * proximity.ClosestZ);
        elevation = math::Min(elevation, bed + (VALLEY_SIDE_SLOPE * proximity.Distance));
    }
    const ChannelLine divide{DIVIDE_WEST_X, DIVIDE_ROW, DIVIDE_EAST_X, DIVIDE_ROW};
    const LineProximity proximity = MeasureLineProximity(divide, x, z);
    const float64 sill = CHANNEL_BASE_METRES + (CHANNEL_GRADIENT * DIVIDE_ROW) + DIVIDE_SILL_RISE_METRES;
    const float64 floor = sill - (DIVIDE_FALL * math::Abs(proximity.ClosestX - DIVIDE_SILL_X));
    elevation = math::Min(elevation, floor + (VALLEY_SIDE_SLOPE * proximity.Distance));
    return static_cast<float32>(elevation);
}

constexpr float32 LAKE_FLOOR_METRES = 5;
/// The lake floor rises this many metres per metre from its centre, so it has a single sink.
constexpr float32 LAKE_FLOOR_RISE = 0.125F;
/// Ridge, rim and every sample outside the lake and the spill channels.
constexpr float32 HIGHLAND_METRES = 40;
/// Each spill channel runs from its pass along its row to an outlet on the +X border, falling this much per metre.
constexpr float32 SPILL_CHANNEL_FALL = 0.25F;
/// Pass heights are set relative to this exact code boundary.
constexpr float32 PASS_BASE_METRES = 20;

[[nodiscard]] float32 ComputeSaddleElevation(const SaddleCase& saddle, uint32 column, uint32 row, uint32 rows)
{
    const bool isLake = column >= 1 && column < RIDGE_COLUMN && row >= 1 && row + 1 < rows;
    if (isLake == true)
    {
        const uint32 columnOffset =
            column > LAKE_CENTRE_COLUMN ? column - LAKE_CENTRE_COLUMN : LAKE_CENTRE_COLUMN - column;
        const uint32 rowOffset = row > LAKE_CENTRE_ROW ? row - LAKE_CENTRE_ROW : LAKE_CENTRE_ROW - row;
        return LAKE_FLOOR_METRES + (LAKE_FLOOR_RISE * static_cast<float32>(columnOffset + rowOffset));
    }
    if (column >= RIDGE_COLUMN && (row == FIRST_PASS_ROW || row == SECOND_PASS_ROW))
    {
        const float32 pass = row == FIRST_PASS_ROW ? saddle.FirstPassMetres : saddle.SecondPassMetres;
        return pass - (SPILL_CHANNEL_FALL * static_cast<float32>(column - RIDGE_COLUMN));
    }
    return HIGHLAND_METRES;
}

[[nodiscard]] usize GetSampleIndex(const TerrainFieldGrid& grid, uint32 column, uint32 row) noexcept
{
    return (static_cast<usize>(row) * grid.Columns) + column;
}
} // namespace

const StaticArray<SaddleCase, SADDLE_CASE_COUNT>& GetSaddleCases() noexcept
{
    constexpr float32 QUARTER = DRAINAGE_QUANTUM_METRES / 4;
    constexpr float32 EIGHTH = DRAINAGE_QUANTUM_METRES / 8;
    // Rounding to the nearest code is monotone, so quantization can merge two pass heights into one code but never
    // reverse them; a merged pair then resolves by the flood's tie rule, ascending sample index.
    static constexpr StaticArray<SaddleCase, SADDLE_CASE_COUNT> CASES{{
        {"passes 1.25 quanta apart",
         PASS_BASE_METRES + DRAINAGE_QUANTUM_METRES,
         PASS_BASE_METRES - QUARTER,
         false,
         false,
         0},
        {"passes half a quantum apart in one code, the tie favouring the other route",
         PASS_BASE_METRES + QUARTER,
         PASS_BASE_METRES - QUARTER,
         true,
         true,
         0},
        {"passes a quarter quantum apart across a code boundary",
         PASS_BASE_METRES + (5 * EIGHTH),
         PASS_BASE_METRES + (3 * EIGHTH),
         false,
         false,
         0},
        {"passes half a quantum apart in one code, the tie favouring the same route",
         PASS_BASE_METRES - QUARTER,
         PASS_BASE_METRES + QUARTER,
         true,
         false,
         -1},
    }};
    return CASES;
}

bool TryBuildBasinField(TerrainReadbackField& outField) noexcept
{
    TerrainReadbackField field;
    field.Grid.Columns = (BASIN_COARSE_PAGES * DRAINAGE_PAGE_CELLS) + 1;
    field.Grid.Rows = field.Grid.Columns;
    if (field.ElevationsMetres.TryResize(GetTerrainSampleCount(field.Grid)) == false)
    {
        return false;
    }
    for (uint32 row = 0; row < field.Grid.Rows; ++row)
    {
        for (uint32 column = 0; column < field.Grid.Columns; ++column)
        {
            field.ElevationsMetres[GetSampleIndex(field.Grid, column, row)] =
                ComputeBasinElevation(column, row, field.Grid.Columns, field.Grid.Rows);
        }
    }
    outField = foundation::Move(field);
    return true;
}

bool TryBuildSaddleField(const SaddleCase& saddle, TerrainReadbackField& outField) noexcept
{
    TerrainReadbackField field;
    field.Grid.Columns = (SADDLE_COARSE_PAGES_X * DRAINAGE_PAGE_CELLS) + 1;
    field.Grid.Rows = (SADDLE_COARSE_PAGES_Z * DRAINAGE_PAGE_CELLS) + 1;
    if (field.ElevationsMetres.TryResize(GetTerrainSampleCount(field.Grid)) == false)
    {
        return false;
    }
    for (uint32 row = 0; row < field.Grid.Rows; ++row)
    {
        for (uint32 column = 0; column < field.Grid.Columns; ++column)
        {
            field.ElevationsMetres[GetSampleIndex(field.Grid, column, row)] =
                ComputeSaddleElevation(saddle, column, row, field.Grid.Rows);
        }
    }
    outField = foundation::Move(field);
    return true;
}

void StampBasinDam(TerrainReadbackField& inoutField) noexcept
{
    for (uint32 row = DAM_FIRST_ROW; row <= DAM_LAST_ROW; ++row)
    {
        for (uint32 column = DAM_FIRST_COLUMN; column <= DAM_LAST_COLUMN; ++column)
        {
            float32& elevation = inoutField.ElevationsMetres[GetSampleIndex(inoutField.Grid, column, row)];
            elevation = math::Max(elevation, DAM_CREST_METRES);
        }
    }
}
} // namespace ludus::content::terrain::testing
