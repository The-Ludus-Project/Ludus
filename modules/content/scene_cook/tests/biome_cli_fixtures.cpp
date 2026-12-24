// Writes the cooked inputs of biome_cli_tests.py below a directory: two terrain revisions that differ in one hill, and
// two climates that differ in the temperature normal of one region.
#include <ludus/content/content.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace
{
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::int64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;
using ludus::foundation::usize;
namespace content = ludus::content;
namespace terrain = ludus::content::terrain;
namespace weather = ludus::content::weather;

// 2560 m by 1280 m around the World origin at 20 m, in 4 by 2 pages.
constexpr uint32 PAGES_X = 4;
constexpr uint32 PAGES_Z = 2;
constexpr uint32 CELLS_PER_PAGE = 32;
constexpr float32 SPACING_METRES = 20.0F;

[[nodiscard]] bool TrySave(std::string_view root, std::string_view path, BorrowedView<const uint8> bytes) noexcept
{
    return content::SaveFile(root, path, {bytes.GetDataOrNull(), bytes.GetSize()}, nullptr) == content::Status::Ok;
}

/// A plain at 500 m in the west that climbs to 1400 m in the east, with an optional hill on the plain.
[[nodiscard]] float32 GetElevation(float64 xMetres, float64 zMetres, bool hasHill) noexcept
{
    constexpr float64 PLAIN_METRES = 500.0;
    constexpr float64 RAMP_START_METRES = -400.0;
    constexpr float64 RAMP_SLOPE = 0.5;
    constexpr float64 HILL_METRES = 900.0;
    if (hasHill == true && xMetres == -800.0 && zMetres == -200.0)
    {
        return static_cast<float32>(HILL_METRES);
    }
    const float64 rise = xMetres > RAMP_START_METRES ? (xMetres - RAMP_START_METRES) * RAMP_SLOPE : 0.0;
    return static_cast<float32>(PLAIN_METRES + rise);
}

[[nodiscard]] bool
TryWriteTerrain(std::string_view root, std::string_view manifestPath, std::string_view pagesPath, bool hasHill) noexcept
{
    const terrain::TerrainFieldGrid grid
    {
        .Columns = PAGES_X * CELLS_PER_PAGE + 1,
        .Rows = PAGES_Z * CELLS_PER_PAGE + 1,
        .SpacingXMetres = SPACING_METRES,
        .SpacingZMetres = SPACING_METRES,
    };
    terrain::TerrainRevisionLayout layout{};
    layout.Revision = hasHill == true ? 2 : 1;
    layout.FirstPage = {-2, -1};
    layout.PagesX = PAGES_X;
    layout.PagesZ = PAGES_Z;
    layout.CellsPerPage = CELLS_PER_PAGE;
    layout.SpacingMetres = SPACING_METRES;
    Array<float32> elevations;
    for (uint32 row = 0; row < grid.Rows; ++row)
    {
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            const float64 x = (static_cast<float64>(column) - static_cast<float64>(PAGES_X * CELLS_PER_PAGE) * 0.5) *
                              static_cast<float64>(SPACING_METRES);
            const float64 z = (static_cast<float64>(row) - static_cast<float64>(PAGES_Z * CELLS_PER_PAGE) * 0.5) *
                              static_cast<float64>(SPACING_METRES);
            if (elevations.TryAdd(GetElevation(x, z, hasHill)) == false)
            {
                return false;
            }
        }
    }
    terrain::TerrainCookedRevision revision;
    return terrain::TryCookTerrainRevision(layout, grid, elevations.AsView(), revision) ==
               terrain::TerrainCookStatus::Success &&
           TrySave(root, manifestPath, revision.GetManifestBytes()) == true &&
           TrySave(root, pagesPath, revision.GetPagePackBytes()) == true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the preset ID, then its temperature.
[[nodiscard]] weather::WeatherPresetSource MakePreset(uint32 id, float64 temperatureCelsius) noexcept
{
    weather::WeatherPresetSource preset{};
    preset.Id = id;
    preset.TemperatureCelsius = temperatureCelsius;
    preset.RelativeHumidity = 0.5;
    preset.FogScaleHeightMetres = 100.0;
    return preset;
}

[[nodiscard]] bool
TryWriteClimate(std::string_view root, std::string_view path, float64 regionTemperatureCelsius) noexcept
{
    constexpr float64 MILD_CELSIUS = 14.0;
    const StaticArray<weather::WeatherPresetSource, 2> presets = {
        MakePreset(1, MILD_CELSIUS),
        MakePreset(2, regionTemperatureCelsius),
    };
    const StaticArray<weather::WeatherScheduleEntrySource, 1> mild = {
        weather::WeatherScheduleEntrySource{ .PresetId = 1, .HoldTicks = 60, .BlendTicks = 0 },
    };
    const StaticArray<weather::WeatherScheduleEntrySource, 1> regional = {
        weather::WeatherScheduleEntrySource{ .PresetId = 2, .HoldTicks = 60, .BlendTicks = 0 },
    };
    const StaticArray<weather::WeatherScheduleSource, 2> schedules = {
        weather::WeatherScheduleSource{ .Id = 10, .Entries = mild, .LoopStartEntry = 0 },
        weather::WeatherScheduleSource{ .Id = 20, .Entries = regional, .LoopStartEntry = 0 },
    };
    const StaticArray<weather::WeatherRegionSource, 1> regions = {
        weather::WeatherRegionSource
        {
            .Id = 100,
            .Priority = 1,
            .ScheduleId = 20,
            .BoundsWorld = { .MinimumX = -1000.0, .MinimumZ = -200.0, .MaximumX = -600.0, .MaximumZ = 200.0 },
            .FeatherMetres = 50.0,
        },
    };
    const weather::ClimateSource source
    {
        .Id = 7,
        .Revision = 1,
        .TicksPerSecond = 60,
        .DomainWorld = { .MinimumX = -2000.0, .MinimumZ = -2000.0, .MaximumX = 2000.0, .MaximumZ = 2000.0 },
        .DefaultScheduleId = 10,
        .Presets = presets,
        .Schedules = schedules,
        .Regions = regions,
    };
    Array<uint8> blob;
    return weather::TryCookClimate(source, blob).Status == weather::ClimateCookStatus::Success &&
           TrySave(root, path, blob.AsView()) == true;
}
} // namespace

/// Usage: ludus_biome_cli_fixtures DIRECTORY, which already holds `terrain` and `terrain_hill` directories.
int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 2;
    }
    const std::string_view root = argv[1];
    const bool isWritten =
        TryWriteTerrain(root, "terrain/manifest.lutrn", "terrain/pages.bin", false) == true &&
        TryWriteTerrain(root, "terrain_hill/manifest.lutrn", "terrain_hill/pages.bin", true) == true &&
        TryWriteClimate(root, "mild.luwth", 14.0) == true && TryWriteClimate(root, "cold.luwth", 0.0) == true;
    return isWritten == true ? 0 : 1;
}
