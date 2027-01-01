#include "products.h"

#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain/terrain_fields.h>

#include <string_view>

namespace ludus::gameplay::world::testing
{
namespace
{
namespace cells = content::world_cells;
namespace wire = content::world_cell_format;
namespace pages = content::foliage_pages;
namespace format = content::foliage_format;
namespace surface = content::terrain;
using ResourceStatus = resources::Status;
constexpr uint64 REVISION = 2;
constexpr uint32 PLAYER = 2;
constexpr uint32 WORLD = 5;
constexpr uint32 OWNED = wire::ENTRY_OWNED | wire::ENTRY_INTERSECTS;
constexpr usize CELL_COUNT = 2;
constexpr usize OBJECTS = 3;
constexpr usize STRINGS = 6;
constexpr usize ENTRIES = 3;
constexpr uint32 LEVEL_KIND = 3;
constexpr uint32 LEVEL_ID = 4;
constexpr uint32 COLUMNS = EDGE * PAGE_COUNT + 1;
constexpr uint32 ROWS = EDGE + 1;
constexpr uint32 SAMPLE_COUNT = COLUMNS * ROWS;
constexpr uint32 UNIT = format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
constexpr int32 HEIGHT = format::ROOT_HEIGHT_UNITS_PER_METRE;

bool CookCells(Products& outProducts) noexcept
{
    // The bridge spans the seam. A pickup lives only in the west. The distant landing has bare terrain.
    constexpr StaticArray<std::string_view, STRINGS> NAMES{"bridge",
                                                           "collectible",
                                                           "hero",
                                                           "level",
                                                           "level/bridge",
                                                           "world"};
    StaticArray<cells::WorldCell, CELL_COUNT> records{};
    records[0].Address = {-1, 0};
    records[0].Bounds = {-static_cast<float64>(EDGE), 0, 0, EDGE};
    records[0].EntryCount = 2;
    records[0].UseCount = 1;
    records[1].Bounds = {0, 0, EDGE, EDGE};
    records[1].FirstEntry = 2;
    records[1].EntryCount = 1;
    records[1].FirstUse = 1;
    records[1].UseCount = 1;
    StaticArray<cells::WorldCellObject, OBJECTS> objects{};
    objects[0].OwnerCell = 0;
    objects[0].UseCount = 1;
    objects[0].Minimum = {-1, 0, 0};
    objects[0].Maximum = {1, 0, 1};
    objects[0].Pivot = objects[0].Minimum;
    objects[1].Id = 1;
    objects[1].Anchor = 1;
    objects[1].OwnerCell = 0;
    objects[1].FirstUse = 1;
    objects[1].Pivot = {-2, 0, 1};
    objects[1].Minimum = objects[1].Pivot;
    objects[1].Maximum = objects[1].Pivot;
    objects[PLAYER].Residency = cells::WorldCellResidency::WorldWide;
    objects[PLAYER].Id = PLAYER;
    objects[PLAYER].Anchor = PLAYER;
    objects[PLAYER].FirstUse = 1;
    constexpr StaticArray<cells::WorldCellEntry, ENTRIES> ENTRIES_BY_CELL{
        {{0, OWNED}, {1, OWNED}, {0, wire::ENTRY_INTERSECTS}}};
    const cells::WorldCellDependency asset{LEVEL_ID, LEVEL_KIND, sizeof(EDGE), outProducts.Binding.Key};
    constexpr cells::WorldCellDependencyUse REQUIRED{0, cells::WorldCellDependencyLevel::Required};
    constexpr StaticArray<cells::WorldCellDependencyUse, CELL_COUNT> USES{REQUIRED, REQUIRED};
    cells::WorldCellManifestDescription description;
    description.GeneratorVersion = 1;
    description.Partition = { .Kind = wire::PARTITION_REGULAR_GRID, .Version = 1, .Parameters = {} };
    description.WorldId = WORLD;
    description.Strings = NAMES;
    description.Objects = objects;
    description.Cells = records;
    description.Entries = ENTRIES_BY_CELL;
    description.Dependencies = {&asset, 1};
    description.ObjectUses = {&REQUIRED, 1};
    description.CellUses = USES;
    cells::WorldCellDiagnostic diagnostic;
    return cells::WriteWorldCellManifest(description, outProducts.Manifest, diagnostic) == cells::WorldCellStatus::Ok &&
           cells::ReadWorldCellManifest(outProducts.Manifest.AsView(),
                                        PAYLOAD_LIMIT,
                                        outProducts.Source.Cells,
                                        diagnostic) == cells::WorldCellStatus::Ok;
}

struct TileDescription final
{
    int32 Column = 0;
    uint64 Revision = REVISION;
    int32 Height = 0;
};

bool CookTile(TileDescription tile, Array<uint8>& outBytes) noexcept
{
    const int32 cell = tile.Column * static_cast<int32>(EDGE);
    const int64 x = int64{cell} * UNIT;
    const pages::FoliageLayer layer{1, 1, UNIT};
    const pages::FoliageSpecies species{1, 1, 1};
    const pages::FoliagePlacement root
    {
        .Layer = 1,
        .CellX = cell,
        .CellZ = 1,
        .Height = tile.Height,
        .Scale = format::SCALE_UNITS_PER_ONE,
    };
    const pages::FoliagePage page{tile.Column, 0, 0, 1, {x, UNIT, x, UNIT, tile.Height, tile.Height}};
    const pages::FoliagePageSetDescription description
    {
        .Header =
        {
            .GeneratorVersion = 1,
            .PageSize = UNIT * EDGE,
            .DomainId = DOMAIN,
            .TerrainRevision = tile.Revision,
        },
        .Layers = {&layer, 1},
        .Species = {&species, 1},
        .Pages = {&page, 1},
        .Placements = {&root, 1},
    };
    pages::FoliagePageDiagnostic diagnostic;
    usize size = 0;
    return pages::GetFoliagePageSetBytes(description, {}, size, diagnostic) == pages::FoliagePageStatus::Ok &&
           outBytes.TryResize(size) == true &&
           pages::WriteFoliagePageSet(description, {}, outBytes.AsView(), size, diagnostic) ==
               pages::FoliagePageStatus::Ok;
}

// Delay the immutable bridge definition independently of terrain I/O.
resources::Adapter MakeAdapter(Products& inoutProducts) noexcept
{
    resources::Adapter adapter;
    adapter.Type = content::Kind::Level;
    adapter.Context = &inoutProducts;
    adapter.Peak = {sizeof(EDGE), sizeof(EDGE)};
    adapter.Epoch = [](void*) noexcept -> uint64 { return REVISION; };
    adapter.Begin = [](void* context, const content::Resource&, void*& outCandidate) noexcept {
        outCandidate = context;
        return ResourceStatus::Pending;
    };
    adapter.Poll = [](void*, void* candidate, const void*& outPayload) noexcept {
        const Products& products = *static_cast<const Products*>(candidate);
        if (products.IsReady == false)
        {
            return ResourceStatus::Pending;
        }
        if (products.LoadResult != ResourceStatus::Ok)
        {
            return products.LoadResult;
        }
        outPayload = &EDGE;
        return ResourceStatus::Ok;
    };
    adapter.Cancel = [](void*, void*) noexcept {};
    adapter.Retire = [](void*, void*) noexcept { return ResourceStatus::Ok; };
    adapter.Validate = [](void*, const void* payload) noexcept {
        return payload == &EDGE ? ResourceStatus::Ok : ResourceStatus::Failed;
    };
    return adapter;
}
} // namespace

bool Products::TryCook() noexcept
{
    surface::TerrainRevisionLayout layout;
    layout.Revision = REVISION;
    layout.RecipeVersion = 1;
    layout.FirstPage = {-1, 0};
    layout.PagesX = PAGE_COUNT;
    layout.PagesZ = 1;
    layout.CellsPerPage = EDGE;
    layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, 1.0F / HEIGHT};
    const StaticArray<float32, SAMPLE_COUNT> heights{};
    if (surface::TryCookTerrainRevision(layout, {COLUMNS, ROWS}, heights, Field) != surface::TerrainCookStatus::Success)
    {
        return false;
    }
    for (usize index = 0; index < PAGE_COUNT; ++index)
    {
        if (CookTile({ .Column = static_cast<int32>(index) - 1 }, Plants[index]) == false)
        {
            return false;
        }
    }
    Binding.Type = content::Kind::Level;
    Binding.Key.Data[0] = EDGE;
    Source.Bindings = {&Binding, 1};
    Source.Terrain = Field.GetManifestBytes();
    Source.Domain = DOMAIN;
    Source.ManagerOrNull = &Manager;
    content::Catalog catalog;
    content::Resource bridge;
    bridge.Type = Binding.Type;
    const resources::Adapter adapter = MakeAdapter(*this);
    return CookCells(*this) == true && CookTile({ .Column = -1, .Revision = REVISION - 1 }, Stale) == true &&
           CookTile({ .Column = -1, .Height = HEIGHT }, Floating) == true && bridge.Id.Set("level/bridge") == true &&
           bridge.Path.Set("bridge.bin") == true && catalog.Put(bridge) == content::Status::Ok &&
           Manager.Initialize(catalog, &adapter, 1) == ResourceStatus::Ok &&
           Manager.OpenScope(bridge.Id, Source.Scope) == ResourceStatus::Ok;
}

bool Products::HasLeases(uint32 count) const noexcept
{
    resources::ScopeInfo info;
    return Manager.GetScope(Source.Scope, info) == ResourceStatus::Ok && info.Leases == count && info.Requests == 0;
}

Products::~Products() noexcept
{
    if (Source.Scope.Owner != 0)
    {
        IsReady = true;
        constexpr usize DRAIN_STEPS = 32;
        for (usize i = 0; i < DRAIN_STEPS && Manager.Shutdown() == ResourceStatus::Pending; ++i)
        {
            Manager.Service();
        }
    }
}
} // namespace ludus::gameplay::world::testing
