#pragma once

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace terrain_physics_fixture
{
using namespace ludus::foundation;
namespace surface = ludus::content::terrain;
constexpr uint32 CELLS = 4;
constexpr uint32 SIDE = CELLS + 1;
constexpr usize SAMPLE_COUNT = static_cast<usize>(SIDE) * SIDE;
constexpr float64 RADIUS = 0.25;
constexpr float64 START = 2;
constexpr float64 HIT_END = -1;
constexpr float64 MISS_END = 1;
constexpr float64 HIT_DISTANCE = START - RADIUS;
constexpr float64 METRE_TOLERANCE = 0.00001;

struct FlatPage final
{
    uint64 Revision;
    float32 HeightMetres;
};
constexpr FlatPage INITIAL_PAGE{ .Revision = 1, .HeightMetres = 0 };
constexpr FlatPage LOWER_PAGE{ .Revision = 2, .HeightMetres = -1 };

inline bool TryCook(FlatPage page, surface::TerrainCookedRevision& outRevision) noexcept
{
    surface::TerrainRevisionLayout layout;
    layout.Revision = page.Revision;
    layout.RecipeVersion = 1;
    layout.CellsPerPage = CELLS;
    layout.PagesX = 1;
    layout.PagesZ = 1;
    layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, 1.0F / 1024.0F};
    StaticArray<float32, SAMPLE_COUNT> heights{};
    for (float32& sample : heights)
    {
        sample = page.HeightMetres;
    }
    const surface::TerrainFieldGrid grid{SIDE, SIDE};
    return surface::TryComputeTerrainFieldDigest(grid, heights, layout.SourceDigest) ==
               surface::TerrainCookStatus::Success &&
           surface::TryCookTerrainRevision(layout, grid, heights, outRevision) == surface::TerrainCookStatus::Success;
}
} // namespace terrain_physics_fixture
