#include "foliage_player.h"

#include "renderer_flat.h"
#include "terrain_static_scenes.h"

#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>

namespace ludus::gameplay::foliage::sample
{
using namespace foundation;
namespace render = graphics::renderer;
namespace rhi = graphics::rhi;
namespace pages = content::foliage_pages;
namespace format = content::foliage_format;
namespace surface = content::terrain;
using Status = terrain::TerrainStreamStatus;
using Raster = rhi::RasterStatus;
namespace
{
constexpr uint32 UNIT = format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
constexpr int32 HEIGHT = format::ROOT_HEIGHT_UNITS_PER_METRE;
constexpr usize COLUMNS = CELLS * TILES + 1;
constexpr usize SAMPLES = COLUMNS * (CELLS + 1);
} // namespace

// Two authored roots a quarter sample either side of the signed seam. Raise its three samples
// so both roots move by three quarters of the ridge height on the canonical triangles.
bool TryEncodeTile(uint64 revision, TileRoot placement, Array<uint8>& outBytes) noexcept
{
    const int32 column = placement.Column;
    const int32 height = placement.Height;
    const int32 cell = column == -1 ? -1 : column * static_cast<int32>(CELLS);
    const uint16 offset = column == -1 ? 3 * UNIT / 4 : UNIT / 4;
    const int64 x = int64{cell} * UNIT + offset;
    const pages::FoliageLayer layer{1, 1, UNIT};
    const pages::FoliageSpecies species{SPECIES, 1, 1};
    const pages::FoliagePlacement root
    {
        .Layer = 1,
        .CellX = cell,
        .CellZ = 1,
        .OffsetX = offset,
        .Height = height,
        .Scale = format::SCALE_UNITS_PER_ONE,
    };
    const pages::FoliagePage page{column, 0, 0, 1, {x, UNIT, x, UNIT, height, height}};
    const pages::FoliagePageSetDescription description
    {
        .Header =
        {
            .GeneratorVersion = 1,
            .PageSize = UNIT * CELLS,
            .DomainId = TREE_DOMAIN,
            .TerrainRevision = revision,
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

bool FieldRevision::TryCook(RidgeEdit edit) noexcept
{
    surface::TerrainRevisionLayout layout;
    layout.Revision = edit.Revision;
    layout.RecipeVersion = 1;
    layout.FirstPage = {-1, 0};
    layout.PagesX = TILES;
    layout.PagesZ = 1;
    layout.CellsPerPage = CELLS;
    layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, 1.0F / HEIGHT};
    StaticArray<float32, SAMPLES> heights{};
    for (usize i = CELLS; i < SAMPLES; i += COLUMNS)
    {
        heights[i] = static_cast<float32>(edit.ElevationMetres);
    }
    if (graphics::terrain::testing::TryCookField(layout, heights, Field) == false)
    {
        return false;
    }
    for (usize i = 0; i < TILES; ++i)
    {
        const TileRoot placement
        {
            .Column = static_cast<int32>(i) - 1,
            .Height = i < 2 ? edit.ElevationMetres * HEIGHT * 3 / 4 : 0,
        };
        if (TryEncodeTile(edit.Revision, placement, Plants[i]) == false)
        {
            return false;
        }
    }
    return true;
}

bool FieldRevision::TrySupplyTerrain(FoliageStream& inoutStream) const noexcept
{
    terrain::TerrainPageRequest request;
    const BorrowedView<const uint8> pack = Field.Revision.GetPagePackBytes();
    while (inoutStream.GetNext(request) == Status::Pending)
    {
        if (inoutStream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) != Status::Success)
        {
            return false;
        }
    }
    return inoutStream.GetNext(request) == Status::Success;
}

bool TryCreateView(rhi::DeviceHandle device,
                   render::Renderer& outRenderer,
                   FoliagePart& outPart,
                   FoliageStreamView& outView) noexcept
{
    render::Limits limits;
    limits.Meshes = 12;
    limits.Views = 2;
    const math::Vector3 positions[]{{-0.125F, 0, 0}, {0.125F, 0, 0}, {0, 0.75F, 0}};
    const uint32 indices[]{0, 1, 2};
    if (outRenderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment(), limits) !=
            Raster::Ready ||
        outRenderer.CreateMesh({positions, 3, indices, 3}, outPart.Item.Geometry) != Raster::Ready)
    {
        return false;
    }
    outPart.SpeciesKey = SPECIES;
    outPart.Item.Material.Color = {0, 1, 0, 1};
    outView.Parts = {&outPart, 1};
    outView.Ground.Color = {0, 0, 1, 1};
    outView.Camera.OrthographicCamera = true;
    outView.Camera.WorldToClip = {{{0.5F, 0, 0, 0}, {0, 0.5F, 0, 0}, {0, -0.25F, -0.125F, 0}, {0, -0.125F, 0.75F, 1}}};
    return true;
}

world::Status FoliagePlayer::Commit(void* contextOrNull, world::TickInput) noexcept
{
    if (contextOrNull == nullptr)
    {
        return world::Status::InvalidConfiguration;
    }
    FoliagePlayer& player = *static_cast<FoliagePlayer*>(contextOrNull);
    player.Publication = Raster::NotReady;
    if (player.TreeOrNull != nullptr)
    {
        InteractiveTree& tree = *player.TreeOrNull;
        const world::Status status = tree.TryCommit(tree.GetFrame().Version, true, player.Action);
        if (status != world::Status::Success)
        {
            return status;
        }
        player.Action = TreeAction::UpdateDemand;
        player.View.Tree = tree.GetFrame();
    }
    const uint64 ticket = player.Stream.GetCandidate().Generation;
    if (ticket != 0)
    {
        player.Publication = player.Stream.TryPublish(ticket, player.View);
    }
    return world::Status::Success;
}

bool TryPlayBorder(rhi::DeviceHandle device, rhi::SurfaceHandle surface) noexcept
{
    using namespace graphics::terrain::testing;
    render::Renderer renderer;
    FoliagePart part;
    FoliageStreamView view;
    FoliageStream stream;
    if (TryCreateView(device, renderer, part, view) == false ||
        stream.TryInitialize({ .Domain = TREE_DOMAIN, .Slots = TILES, .MaximumCells = CELLS, .Budget = BUDGET }) !=
            Status::Success ||
        stream.TryConnect(renderer, device) == false)
    {
        return false;
    }

    world::TickDriver driver;
    driver.SetMode(world::TickMode::Paused);
    FoliagePlayer player{stream, view};
    const world::TickCallback tick{FoliagePlayer::Commit, &player};
    for (uint64 revision = 1; revision <= 2; ++revision)
    {
        FieldRevision field;
        uint64 ticket = 0;
        if (field.TryCook({ .Revision = revision, .ElevationMetres = static_cast<int32>(revision - 1) }) == false ||
            stream.TryBegin(field.Field.Revision.GetManifestBytes(), {BORDER, BORDER}, BORDER.GetSize(), ticket) !=
                Status::Success ||
            field.TrySupplyTerrain(stream) == false)
        {
            return false;
        }
        // One delivery per fixed tick. Even after the final delivery, only Commit can switch views.
        for (usize ordinal = 0; ordinal < BORDER.GetSize(); ++ordinal)
        {
            const bool isComplete = ordinal + 1 == BORDER.GetSize();
            const uint64 expected = isComplete == true ? revision : revision - 1;
            if (stream.TrySupplyFoliage({ .Generation = ticket, .Ordinal = ordinal }, field.Plants[ordinal].AsView()) !=
                    Status::Success ||
                stream.GetActive().Revision != revision - 1 || driver.Step(tick) != world::Status::Success ||
                player.Publication != (isComplete == true ? Raster::Ready : Raster::Pending) ||
                stream.GetActive().Revision != expected)
            {
                return false;
            }
            if (expected == 0)
            {
                continue;
            }
            for (usize index : BORDER)
            {
                const pages::FoliagePageSetView* tileOrNull = stream.GetTileOrNull(index);
                if (tileOrNull == nullptr || tileOrNull->GetHeader().TerrainRevision != expected ||
                    stream.GetTerrain().GetSize() != BORDER.GetSize() ||
                    stream.GetTerrain()[index]->GetTile().GetDescription().Revision != expected)
                {
                    return false;
                }
            }
            if (rhi::SetFrameTarget(device, surface, {SCENE_WIDTH, SCENE_HEIGHT, 0, 0, 0, 1}) !=
                    rhi::DeviceStatus::Ready ||
                stream.Submit(surface) != Raster::Ready)
            {
                return false;
            }
        }
    }
    return TryDrain(stream);
}

bool TryDrain(FoliageStream& inoutStream) noexcept
{
    const uint64 start = time::NowTicks();
    constexpr uint64 DEADLINE = 5 * time::NANOSECONDS_PER_SECOND;
    Raster result = inoutStream.Retire();
    while (result == Raster::Pending && time::NowTicks() - start < DEADLINE)
    {
        threading::YieldThread();
        result = inoutStream.Retire();
    }
    return result == Raster::Ready && inoutStream.GetRetiredBytes() == 0;
}
} // namespace ludus::gameplay::foliage::sample
