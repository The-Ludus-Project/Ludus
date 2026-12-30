#include "internal/lifecycle.h"
#include "internal/readback.h"
#include "renderer_flat.h"
#include "terrain_test_device.h"
#include "terrain_test_fixtures.h"
#include "test_files.hpp"

#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/playable_world/foliage_stream.h>
#include <ludus/gameplay/world/tick_driver.h>

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <cstring>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::terrain::testing;
using namespace ludus::gameplay::foliage;
namespace render = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace pages = ludus::content::foliage_pages;
namespace format = ludus::content::foliage_format;
namespace surface = ludus::content::terrain;
namespace terrain = ludus::gameplay::terrain;
namespace collision = ludus::physics::collision;
namespace world = ludus::gameplay::world;
using Status = terrain::TerrainStreamStatus;
using Raster = rhi::RasterStatus;
using Pair = StaticArray<usize, 2>;
constexpr Pair BORDER{0, 1};
constexpr Pair AWAY{2, 3};
constexpr uint32 CELLS = 2;
constexpr uint64 DOMAIN = 11;
constexpr uint64 SPECIES = 7;
constexpr usize LIMIT = 16384;
constexpr FoliageStreamBudget BUDGET{LIMIT, LIMIT, LIMIT, LIMIT};
constexpr uint32 UNIT = format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
constexpr int32 HEIGHT = format::ROOT_HEIGHT_UNITS_PER_METRE;
constexpr usize TILES = 4;
constexpr usize COLUMNS = CELLS * TILES + 1;
constexpr usize SAMPLES = COLUMNS * (CELLS + 1);

// Two authored roots a quarter sample either side of the signed seam. Raise its three samples
// so both roots move by three quarters of the ridge height on the canonical triangles.
Array<uint8> EncodeTile(uint64 revision, int32 column, int32 height)
{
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
        .Header = { .GeneratorVersion = 1, .PageSize = UNIT * CELLS, .DomainId = DOMAIN, .TerrainRevision = revision },
        .Layers = {&layer, 1},
        .Species = {&species, 1},
        .Pages = {&page, 1},
        .Placements = {&root, 1},
    };
    pages::FoliagePageDiagnostic diagnostic;
    Array<uint8> bytes;
    usize size = 0;
    REQUIRE(pages::GetFoliagePageSetBytes(description, {}, size, diagnostic) == pages::FoliagePageStatus::Ok);
    REQUIRE(bytes.TryResize(size) == true);
    REQUIRE(pages::WriteFoliagePageSet(description, {}, bytes.AsView(), size, diagnostic) ==
            pages::FoliagePageStatus::Ok);
    return bytes;
}

struct Revision final
{
    CookedFixture Field;
    StaticArray<Array<uint8>, TILES> Plants;

    Revision(uint64 revision, int32 elevation)
    {
        surface::TerrainRevisionLayout layout;
        layout.Revision = revision;
        layout.RecipeVersion = 1;
        layout.FirstPage = {-1, 0};
        layout.PagesX = TILES;
        layout.PagesZ = 1;
        layout.CellsPerPage = CELLS;
        layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, 1.0F / HEIGHT};
        StaticArray<float32, SAMPLES> heights{};
        for (usize i = CELLS; i < SAMPLES; i += COLUMNS)
        {
            heights[i] = static_cast<float32>(elevation);
        }
        REQUIRE(TryCookField(layout, heights, Field) == true);
        for (usize i = 0; i < TILES; ++i)
        {
            Plants[i] = EncodeTile(revision, static_cast<int32>(i) - 1, i < 2 ? elevation * HEIGHT * 3 / 4 : 0);
        }
    }

    uint64 Begin(FoliageStream& inoutStream, Pair pair = BORDER, usize required = 2) const
    {
        uint64 ticket = 0;
        REQUIRE(inoutStream.TryBegin(Field.Revision.GetManifestBytes(), {pair, {}}, required, ticket) ==
                Status::Success);
        return ticket;
    }

    void SupplyTerrain(FoliageStream& inoutStream) const
    {
        terrain::TerrainPageRequest request;
        const BorrowedView<const uint8> pack = Field.Revision.GetPagePackBytes();
        while (inoutStream.GetNext(request) == Status::Pending)
        {
            REQUIRE(inoutStream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) ==
                    Status::Success);
        }
        REQUIRE(inoutStream.GetNext(request) == Status::Success);
    }

    void SupplyPlants(FoliageStream& inoutStream, uint64 ticket, Pair pair = BORDER) const
    {
        for (usize i = pair.GetSize(); i > 0; --i)
        {
            REQUIRE(inoutStream.TrySupplyFoliage(ticket, i - 1, Plants[pair[i - 1]].AsView()) == Status::Success);
        }
    }

    uint64 Stage(FoliageStream& inoutStream, Pair pair = BORDER) const
    {
        const uint64 ticket = Begin(inoutStream, pair);
        SupplyTerrain(inoutStream);
        SupplyPlants(inoutStream, ticket, pair);
        return ticket;
    }
};

struct Session final
{
    DeviceOwner Owner;
    render::Renderer Renderer;
    FoliagePart Part;
    FoliageStreamView View;

    Session()
    {
        REQUIRE_PORTABLE_RASTER(Owner);
        render::Limits limits;
        limits.Meshes = 12;
        limits.Views = 2;
        REQUIRE(Renderer.Initialize(Owner.Device,
                                    ludus::shaders::renderer_flat::Vertex(),
                                    ludus::shaders::renderer_flat::Fragment(),
                                    limits) == Raster::Ready);
        const math::Vector3 positions[]{{-0.125F, 0, 0}, {0.125F, 0, 0}, {0, 0.75F, 0}};
        const uint32 indices[]{0, 1, 2};
        REQUIRE(Renderer.CreateMesh({positions, 3, indices, 3}, Part.Item.Geometry) == Raster::Ready);
        Part.SpeciesKey = SPECIES;
        Part.Item.Material.Color = {0, 1, 0, 1};
        View.Parts = {&Part, 1};
        View.Ground.Color = {0, 0, 1, 1};
        View.Camera.OrthographicCamera = true;
        View.Camera.WorldToClip = {{{0.5F, 0, 0, 0}, {0, 0.5F, 0, 0}, {0, -0.25F, -0.125F, 0}, {0, -0.125F, 0.75F, 1}}};
    }

    void Connect(FoliageStream& inoutStream, FoliageStreamBudget budget = BUDGET)
    {
        REQUIRE(inoutStream.TryInitialize(DOMAIN, TILES, CELLS, budget) == Status::Success);
        REQUIRE(inoutStream.TryConnect(Renderer, Owner.Device) == true);
    }

    void Submit(FoliageStream& inoutStream) const
    {
        REQUIRE(rhi::SetFrameTarget(Owner.Device, Owner.Surface, {SCENE_WIDTH, SCENE_HEIGHT, 0, 0, 0, 1}) ==
                rhi::DeviceStatus::Ready);
        REQUIRE(inoutStream.Submit(Owner.Surface) == Raster::Ready);
    }
};

uint64 Drain(FoliageStream& inoutStream)
{
    const uint64 start = time::NowTicks();
    Raster result = inoutStream.Retire();
    while (result == Raster::Pending && time::NowTicks() - start < 5000000000ULL)
    {
        threading::YieldThread();
        result = inoutStream.Retire();
    }
    const uint64 duration = time::NowTicks() - start;
    REQUIRE(result == Raster::Ready);
    CHECK(inoutStream.GetRetiredBytes() == 0);
    return duration;
}

struct Observation final
{
    uint64 Terrain = 0;
    uint64 Foliage = 0;
    StaticArray<pages::FoliageKey, 2> Keys{};
    StaticArray<int32, 2> Heights{};
    Array<uint8> Image;
};

Observation Observe(const Session& session, FoliageStream& inoutStream)
{
    Observation frame;
    session.Submit(inoutStream);
    REQUIRE(frame.Image.TryResize(SCENE_IMAGE_BYTES) == true);
    REQUIRE(rhi::backend::ReadHeadlessPixels({frame.Image.GetData(), frame.Image.GetSize()}) == true);
    frame.Terrain = inoutStream.GetActive().Revision;
    REQUIRE(inoutStream.GetTerrain().GetSize() == 2);
    for (usize i = 0; i < 2; ++i)
    {
        const pages::FoliagePageSetView* plantsOrNull = inoutStream.GetTileOrNull(i);
        REQUIRE(plantsOrNull != nullptr);
        frame.Foliage = plantsOrNull->GetHeader().TerrainRevision;
        REQUIRE(frame.Foliage == frame.Terrain);
        const surface::TerrainTile& tile = inoutStream.GetTerrain()[i]->GetTile();
        REQUIRE(tile.GetDescription().Revision == frame.Terrain);
        pages::FoliagePlacement placement;
        REQUIRE(plantsOrNull->TryGetPlacement(0, placement) == pages::FoliagePageStatus::Ok);
        frame.Keys[i] = pages::GetFoliageKey(DOMAIN, placement);
        frame.Heights[i] = placement.Height;
        surface::TerrainSurfaceSample sample;
        REQUIRE(surface::TrySampleTerrainTile(tile, i == 0 ? 1.75 : 0.25, 1, sample) ==
                surface::TerrainTileStatus::Success);
        CHECK(math::Abs(sample.HeightMetres - static_cast<float64>(placement.Height) / HEIGHT) <= 1e-6);
    }
    return frame;
}

constexpr usize FRAMES = 4;
using Schedule = StaticArray<Observation, FRAMES>;

Schedule RunSchedule(Session& inoutSession, bool isFoliageFirst)
{
    const Revision original(1, 0);
    const Revision a(2, 2);
    const Revision b(3, 1);
    FoliageStream stream;
    inoutSession.Connect(stream);
    Schedule frames;
    uint64 initial = 0;
    REQUIRE(stream.TryBegin(original.Field.Revision.GetManifestBytes(), {BORDER, BORDER}, 2, initial) ==
            Status::Success);
    original.SupplyTerrain(stream);
    original.SupplyPlants(stream, initial);
    REQUIRE(stream.TryPublish(initial, inoutSession.View) == Raster::Ready);
    terrain::TerrainCoverage pin;
    REQUIRE(stream.TryPin(BORDER, pin) == Status::Success);
    const usize bytes = stream.GetActive().Bytes;
    frames[0] = Observe(inoutSession, stream);
    const uint64 old = a.Begin(stream);
    terrain::TerrainPageRequest late;
    REQUIRE(stream.GetNext(late) == Status::Pending);
    uint64 current = 0;
    REQUIRE(stream.TryBegin(b.Field.Revision.GetManifestBytes(), {BORDER, BORDER}, 2, current) == Status::Success);
    if (isFoliageFirst == true)
    {
        b.SupplyPlants(stream, current);
    }
    else
    {
        b.SupplyTerrain(stream);
    }
    CHECK(stream.TrySupplyFoliage(old, 0, a.Plants[0].AsView()) == Status::Stale);
    CHECK(stream.TryPublish(old, inoutSession.View) == Raster::InvalidHandle);
    REQUIRE(stream.TryPublish(current, inoutSession.View) == Raster::Pending);
    frames[1] = Observe(inoutSession, stream);
    if (isFoliageFirst == true)
    {
        b.SupplyTerrain(stream);
    }
    else
    {
        CHECK(stream.TrySupplyFoliage(current, 0, a.Plants[0].AsView()) == Status::Stale);
        b.SupplyPlants(stream, current);
    }
    // Submit once more without waiting for or reading back this frame. Hold the completion poll.
    inoutSession.Submit(stream);
    REQUIRE(stream.TryPublish(current, inoutSession.View) == Raster::Ready);
    REQUIRE(stream.GetRetiredBytes() == bytes);
    frames[2] = Observe(inoutSession, stream);
    CHECK(pin.GetRevision() == 1);
    CHECK(pin.GetMeshOrNull(0) != nullptr);
    terrain::TerrainCoverage replacement;
    REQUIRE(stream.TryPin(BORDER, replacement) == Status::Success);
    CHECK(replacement.GetRevision() == 3);
    CHECK(replacement.GetMeshOrNull(0) != pin.GetMeshOrNull(0));
    CHECK(stream.TrySupply(late, {}) == Status::Stale);
    CHECK(stream.TrySupplyFoliage(old, 1, a.Plants[1].AsView()) == Status::Stale);
    CHECK(stream.TryPublish(old, inoutSession.View) == Raster::InvalidHandle);
    frames[3] = Observe(inoutSession, stream);
    CHECK(stream.GetRetiredBytes() == bytes);
    // Both renderer slots must still be occupied. A failure at the later retirement budget
    // check would leave the third upload prepared and charged instead of releasing it.
    const uint64 retry = b.Stage(stream);
    CHECK(stream.TryPublish(retry, inoutSession.View) == Raster::CapacityExceeded);
    CHECK(stream.GetCandidate().UploadBytes == 0);
    CHECK(stream.GetActive().Generation == current);
    Drain(stream);
    REQUIRE(stream.TryPublish(retry, inoutSession.View) == Raster::Ready);
    return frames;
}

TEST_CASE("World joins terrain and foliage at the seam in either completion order", "[terrain][foliage][f5][gpu]")
{
    Session session;
    const Schedule first = RunSchedule(session, false);
    const Schedule second = RunSchedule(session, true);
    for (usize i = 0; i < FRAMES; ++i)
    {
        CAPTURE(i);
        CHECK(first[i].Terrain == (i < 2 ? 1 : 3));
        CHECK(first[i].Terrain == second[i].Terrain);
        CHECK(first[i].Foliage == second[i].Foliage);
        for (usize side = 0; side < 2; ++side)
        {
            CHECK(first[i].Keys[side] == first[0].Keys[side]);
            CHECK(first[i].Keys[side] == second[i].Keys[side]);
            CHECK(first[i].Heights[side] == second[i].Heights[side]);
            CHECK(first[i].Heights[side] == (i < 2 ? 0 : HEIGHT * 3 / 4));
        }
        CHECK(std::memcmp(first[i].Image.GetData(), second[i].Image.GetData(), SCENE_IMAGE_BYTES) == 0);
        CHECK(std::memcmp(first[i].Image.GetData(), first[i < 2 ? 0 : 2].Image.GetData(), SCENE_IMAGE_BYTES) == 0);
    }
    usize movedPlants = 0;
    usize movedGround = 0;
    for (usize i = 0; i < SCENE_IMAGE_BYTES; i += SCENE_CHANNELS)
    {
        movedPlants += first[0].Image[i + 1] != first[2].Image[i + 1] ? 1 : 0;
        movedGround += first[0].Image[i + 2] != first[2].Image[i + 2] ? 1 : 0;
    }
    CHECK(movedPlants > 0);
    CHECK(movedGround > 0);
    if (std::getenv("LUDUS_FOLIAGE_CAPTURE") != nullptr)
    {
        for (const usize i : {0U, 2U})
        {
            REQUIRE(ludus::test_support::WriteFile(i == 0 ? "before.rgba" : "after.rgba", MakeSpan(first[i].Image)) ==
                    true);
        }
    }
}

TEST_CASE("Rejected terrain and foliage replacements keep the drawable pair", "[terrain][foliage][f5][gpu]")
{
    Session session;
    FoliageStream stream;
    session.Connect(stream);
    const Revision original(1, 0);
    const Revision next(2, 1);
    REQUIRE(stream.TryPublish(original.Stage(stream), session.View) == Raster::Ready);
    const Observation before = Observe(session, stream);
    const uint64 superseded = next.Begin(stream, AWAY);
    const uint64 ticket = next.Begin(stream);
    CHECK(stream.TrySupplyFoliage(superseded, 0, next.Plants[2].AsView()) == Status::Stale);
    CHECK(stream.TrySupplyFoliage(ticket, 0, {}) == Status::InvalidArgument);
    CHECK(stream.TrySupplyFoliage(ticket, 0, {next.Plants[0].GetData(), 1}) == Status::Malformed);
    const Array<uint8> detached = EncodeTile(2, -1, 0);
    REQUIRE(stream.TrySupplyFoliage(ticket, 0, detached.AsView()) == Status::Success);
    REQUIRE(stream.TrySupplyFoliage(ticket, 1, next.Plants[1].AsView()) == Status::Success);
    next.SupplyTerrain(stream);
    CHECK(stream.GetPreparedTileOrNull(ticket, 0) == nullptr);
    CHECK(stream.TryPublish(ticket, session.View) == Raster::InvalidDescription);
    const uint64 replacement = next.Stage(stream);
    FoliagePart missing;
    missing.SpeciesKey = SPECIES;
    FoliageStreamView invalid = session.View;
    invalid.Parts = {&missing, 1};
    CHECK(stream.TryPublish(replacement, invalid) != Raster::Ready);
    const Observation after = Observe(session, stream);
    CHECK(after.Terrain == before.Terrain);
    CHECK(std::memcmp(before.Image.GetData(), after.Image.GetData(), SCENE_IMAGE_BYTES) == 0);
    REQUIRE(stream.TryPublish(replacement, session.View) == Raster::Ready);
    Drain(stream);
    const uint64 partial = next.Begin(stream, BORDER, 1);
    next.SupplyTerrain(stream);
    REQUIRE(stream.TrySupplyFoliage(partial, 0, next.Plants[0].AsView()) == Status::Success);
    REQUIRE(stream.TrySupplyFoliage(partial, 1, {}) == Status::Success);
    REQUIRE(stream.TryPublish(partial, session.View) == Raster::Ready);
    CHECK(stream.GetActive().Omitted == 1);
    CHECK(stream.GetActive().Resident == 1);
    CHECK(stream.GetTileOrNull(1) == nullptr);
}

TEST_CASE("All four stream budgets reject pressure before changing coverage", "[terrain][foliage][f5][gpu]")
{
    Session session;
    const Revision original(1, 0);
    FoliageStream measured;
    session.Connect(measured);
    REQUIRE(measured.TryPublish(original.Stage(measured), session.View) == Raster::Ready);
    const FoliageCoverage full = measured.GetActive();
    REQUIRE(full.UploadBytes > 0);
    REQUIRE(full.Bytes > full.UploadBytes);
    measured.Disconnect();

    FoliageStreamBudget budget{full.Bytes, full.Bytes, full.UploadBytes, 0};
    SECTION("live payload")
    {
        --budget.ActiveBytes;
    }
    SECTION("replacement payload")
    {
        --budget.CandidateBytes;
    }
    SECTION("upload")
    {
        --budget.UploadBytes;
    }
    SECTION("retirement")
    {
        FoliageStream stream;
        session.Connect(stream, budget);
        REQUIRE(stream.TryPublish(original.Stage(stream), session.View) == Raster::Ready);
        session.Submit(stream);
        const uint64 generation = stream.GetActive().Generation;
        const uint64 replacement = original.Stage(stream, AWAY);
        CHECK(stream.TryPublish(replacement, session.View) == Raster::CapacityExceeded);
        CHECK(stream.GetActive().Generation == generation);
        CHECK(stream.GetRetiredBytes() == 0);
        Drain(stream);
        ++session.View.Tree.Version.Revision;
        CHECK(stream.TryPublish(replacement, session.View) == Raster::InvalidHandle);
        REQUIRE(stream.TryPublish(replacement, session.View) == Raster::Ready);
        return;
    }
    SECTION("encoded tile read")
    {
        FoliageStream stream;
        budget.CandidateBytes = original.Plants[0].GetSize() - 1;
        session.Connect(stream, budget);
        const uint64 ticket = original.Begin(stream);
        CHECK(stream.TrySupplyFoliage(ticket, 0, original.Plants[0].AsView()) == Status::BudgetExceeded);
        CHECK(stream.GetCandidate().Bytes == 0);
        return;
    }
    FoliageStream stream;
    session.Connect(stream, budget);
    const uint64 initial = original.Begin(stream, BORDER, 1);
    original.SupplyTerrain(stream);
    REQUIRE(stream.TrySupplyFoliage(initial, 0, original.Plants[0].AsView()) == Status::Success);
    REQUIRE(stream.TrySupplyFoliage(initial, 1, {}) == Status::Success);
    REQUIRE(stream.TryPublish(initial, session.View) == Raster::Ready);
    REQUIRE(stream.TryPublish(original.Stage(stream), session.View) == Raster::CapacityExceeded);
    CHECK(stream.GetActive().Generation == initial);
    CHECK(stream.GetActive().Omitted == 1);
    session.Submit(stream);
    Drain(stream);
}

TEST_CASE("Stream recovers the committed pair after a device fault during replacement", "[terrain][foliage][f5][gpu]")
{
    const Revision original(1, 0);
    const Revision next(2, 1);
    FoliageStream stream;
    Observation before;
    uint64 stale = 0;
    for (usize pass = 0; pass < 2; ++pass)
    {
        Session session;
        struct Connection final
        {
            FoliageStream& Stream;
            ~Connection()
            {
                Stream.Disconnect();
            }
        } connection{stream};
        if (pass == 0)
        {
            session.Connect(stream);
            REQUIRE(stream.TryPublish(original.Stage(stream), session.View) == Raster::Ready);
            before = Observe(session, stream);
            stale = next.Stage(stream);
            rhi::internal::FaultRasterSession(rhi::StartupError::DeviceLost);
            REQUIRE(stream.TryPublish(stale, session.View) == Raster::DeviceLost);
            CHECK(stream.GetActive().Revision == 1);
        }
        else
        {
            REQUIRE(stream.TryConnect(session.Renderer, session.Owner.Device) == true);
            CHECK(stream.TryPublish(stale, session.View) == Raster::InvalidHandle);
            REQUIRE(stream.TryPublish(stream.GetActive().Generation, session.View) == Raster::Ready);
            const Observation restored = Observe(session, stream);
            CHECK(std::memcmp(before.Image.GetData(), restored.Image.GetData(), SCENE_IMAGE_BYTES) == 0);
            Drain(stream);
        }
    }
}

struct Simulation final
{
    InteractiveTree& Tree;
    TreeAction Action = TreeAction::UpdateDemand;

    static world::Status Commit(void* contextOrNull, world::TickInput) noexcept
    {
        if (contextOrNull == nullptr)
        {
            return world::Status::InvalidConfiguration;
        }
        Simulation& simulation = *static_cast<Simulation*>(contextOrNull);
        return simulation.Tree.TryCommit(simulation.Tree.GetFrame().Version, true, simulation.Action);
    }
};

TEST_CASE("A streamed tree survives camera eviction and replays its harvest before drawing",
          "[terrain][foliage][f5][gpu]")
{
    Session session;
    FoliageStream stream;
    session.Connect(stream);
    const Revision field(1, 0);
    REQUIRE(stream.TryPublish(field.Stage(stream), session.View) == Raster::Ready);
    world::EntityRegistry registry;
    collision::GeometryStore geometry;
    collision::CollisionWorld collisionWorld;
    REQUIRE(registry.TryInitialize(1) == world::Status::Success);
    REQUIRE(geometry.TryInitialize({1}) == collision::Status::Success);
    REQUIRE(collisionWorld.TryInitialize(geometry, {1}) == collision::Status::Success);
    const TreeRecipe recipe
    {
        .Key = {DOMAIN, -1, 1, 1, 0},
        .SpeciesKey = SPECIES,
        .HeightMetres = 0.75F,
        .RadiusMetres = 0.125F,
    };
    world::TickDriver driver;
    driver.SetMode(world::TickMode::Paused);
    TreeSave save{};
    {
        InteractiveTree tree(registry, geometry, collisionWorld);
        Simulation simulation{tree};
        REQUIRE(stream.GetTileOrNull(0) != nullptr);
        REQUIRE(tree.TryInstall(*stream.GetTileOrNull(0), recipe) == world::Status::Success);
        REQUIRE(driver.Step({Simulation::Commit, &simulation}) == world::Status::Success);
        const TreeFrame standing = tree.GetFrame();
        CHECK(standing.RootToWorld.Translation.X == -0.25F);
        session.View.Tree = standing;
        REQUIRE(stream.TryPublish(field.Stage(stream, AWAY), session.View) == Raster::Ready);
        REQUIRE(driver.Step({Simulation::Commit, &simulation}) == world::Status::Success);
        CHECK(tree.GetFrame().Trunk == standing.Trunk);
        CHECK(tree.GetFrame().Version == standing.Version);
        collision::ColliderDescription trunk;
        REQUIRE(collisionWorld.TryGetCollider(standing.Trunk, trunk) == collision::Status::Success);
        CHECK(trunk.Pose.PositionWorld.X == -0.25);
        CHECK(stream.GetTerrain()[0]->GetRecord().Address.X == 1);
        simulation.Action = TreeAction::Harvest;
        REQUIRE(driver.Step({Simulation::Commit, &simulation}) == world::Status::Success);
        REQUIRE(tree.TrySave(save) == true);
        CHECK(collisionWorld.GetColliderCount() == 0);
        CHECK(registry.IsActive(tree.GetFrame().Harvest) == true);
    }
    const uint64 ticket = field.Stage(stream);
    const pages::FoliagePageSetView* reloadedOrNull = stream.GetPreparedTileOrNull(ticket, 0);
    REQUIRE(reloadedOrNull != nullptr);
    InteractiveTree restored(registry, geometry, collisionWorld);
    REQUIRE(restored.TryInstall(*reloadedOrNull, recipe, &save) == world::Status::Success);
    Simulation simulation{restored};
    REQUIRE(driver.Step({Simulation::Commit, &simulation}) == world::Status::Success);
    session.View.Tree = restored.GetFrame();
    REQUIRE(stream.TryPublish(ticket, session.View) == Raster::Ready);
    CHECK(stream.GetActive().Placements == 1);
    CHECK(registry.IsActive(restored.GetFrame().Harvest) == true);
    CHECK(collisionWorld.GetColliderCount() == 0);
    const Observation suppressed = Observe(session, stream);
    simulation.Action = TreeAction::Reset;
    REQUIRE(driver.Step({Simulation::Commit, &simulation}) == world::Status::Success);
    session.View.Tree = restored.GetFrame();
    REQUIRE(stream.TryPublish(field.Stage(stream), session.View) == Raster::Ready);
    CHECK(stream.GetActive().Placements == 2);
    CHECK(collisionWorld.GetColliderCount() == 1);
    const Observation reset = Observe(session, stream);
    CHECK(std::memcmp(suppressed.Image.GetData(), reset.Image.GetData(), SCENE_IMAGE_BYTES) != 0);
    Drain(stream);
}

TEST_CASE("Stream teleports and reprioritizes under a held submission", "[terrain][foliage][f5][gpu]")
{
    Session session;
    FoliageStream stream;
    session.Connect(stream);
    const Revision field(1, 0);
    REQUIRE(stream.TryPublish(field.Stage(stream), session.View) == Raster::Ready);
    constexpr usize VISITS = 200;
    StaticArray<uint64, VISITS> prepare{};
    StaticArray<uint64, VISITS> retirement{};
    for (usize i = 0; i < VISITS; ++i)
    {
        const bool isOutbound = i % 2 == 0;
        const Pair destination = isOutbound == true ? AWAY : BORDER;
        const uint64 stale = field.Begin(stream, {destination[1], destination[0]});
        session.Submit(stream);
        const usize retained = stream.GetActive().Bytes;
        session.View.Camera.WorldToClip.Columns[3].X = isOutbound == true ? -2.0F : 0.0F;
        const uint64 ticket = field.Stage(stream, destination);
        const uint64 start = time::NowTicks();
        const Raster result = stream.TryPublish(ticket, session.View);
        prepare[i] = time::NowTicks() - start;
        REQUIRE(result == Raster::Ready);
        REQUIRE(stream.GetRetiredBytes() == retained);
        CHECK(stream.GetActive().Bytes <= LIMIT);
        CHECK(stream.GetActive().UploadBytes <= LIMIT);
        CHECK(stream.TrySupplyFoliage(stale, 0, field.Plants[destination[1]].AsView()) == Status::Stale);
        retirement[i] = Drain(stream);
    }
    const auto less = [](uint64 left, uint64 right) { return left < right; };
    Sort(prepare.GetData(), VISITS, less);
    Sort(retirement.GetData(), VISITS, less);
    constexpr usize P95 = VISITS * 95 / 100 - 1;
    constexpr usize P99 = VISITS * 99 / 100 - 1;
    CAPTURE(prepare[P95],
            prepare[P99],
            retirement[P95],
            retirement[P99],
            stream.GetActive().Bytes,
            stream.GetActive().UploadBytes);
    CHECK(prepare[P95] > 0);
    CHECK(retirement[P95] > 0);
}
} // namespace
