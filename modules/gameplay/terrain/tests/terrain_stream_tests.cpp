#include "terrain_stream_route.h"

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/physics/collision/status.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::terrain;
namespace surface = ludus::content::terrain;
using Status = TerrainStreamStatus;
constexpr uint32 CELLS = 8;
constexpr uint32 COLUMNS = 2 * CELLS + 1;
constexpr uint32 ROWS = CELLS + 1;
constexpr usize SAMPLES = static_cast<usize>(COLUMNS) * ROWS;

TEST_CASE("Terrain returns to an accepted seam after physical replacement and eviction", "[terrain][t5]")
{
    testing::ReturnTrace trace;
    REQUIRE(testing::TryRunTerrainRoute(trace) == true);
    CHECK(trace.Initial.Work.Reads == 2);
    CHECK(trace.Replacement.Work.Retired == 2);
    CHECK(trace.Cold.Work.Evictions == 2);
    CHECK(trace.Cold.Work.Bytes == trace.Replacement.Work.Bytes);
    CHECK(trace.Warm.Work.Bytes == 0);
    CHECK(trace.Warm.Work.Retired == 0);
}

TEST_CASE("Stale, missing and corrupt terrain ranges cannot replace committed coverage", "[terrain][t5]")
{
    surface::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.PagesX = 2;
    layout.PagesZ = 1;
    layout.CellsPerPage = CELLS;
    const StaticArray<float32, SAMPLES> heights{};
    surface::TerrainCookedRevision revision;
    REQUIRE(surface::TryCookTerrainRevision(layout, {COLUMNS, ROWS}, heights, revision) ==
            surface::TerrainCookStatus::Success);
    const BorrowedView<const uint8> manifest = revision.GetManifestBytes();
    const BorrowedView<const uint8> pack = revision.GetPagePackBytes();
    TerrainStream stream;
    REQUIRE(stream.TryInitialize(2, CELLS) == Status::Success);
    const usize west = 0;
    const usize east = 1;
    const TerrainDemand first{{&west, 1}, {&west, 1}};
    const TerrainDemand second{{&east, 1}, {&west, 1}};
    uint64 generation = 0;
    TerrainPageRequest request;
    REQUIRE(stream.TryBegin(manifest, first, generation) == Status::Success);
    REQUIRE(stream.GetNext(request) == Status::Pending);
    const BorrowedView<const uint8> range{pack.GetDataOrNull(), request.Bytes};
    TerrainStream other;
    REQUIRE(other.TryInitialize(2, CELLS) == Status::Success);
    uint64 otherGeneration = 0;
    REQUIRE(other.TryBegin(manifest, first, otherGeneration) == Status::Success);
    CHECK(other.TrySupply(request, range) == Status::Stale);
    CHECK(other.TryCommit(generation) == Status::Stale);
    REQUIRE(stream.TrySupply(request, range) == Status::Success);
    REQUIRE(stream.TryCommit(generation) == Status::Success);
    TerrainCoverage pin;
    REQUIRE(stream.TryPin(first.Physical, pin) == Status::Success);
    const surface::TerrainPage* originalOrNull = pin.GetPageOrNull(west);
    REQUIRE(originalOrNull != nullptr);

    uint64 cancelled = 0;
    REQUIRE(stream.TryBegin(manifest, second, cancelled) == Status::Success);
    REQUIRE(stream.GetNext(request) == Status::Pending);
    CHECK(request.Index == east);
    CHECK(stream.TryCommit(cancelled) == Status::Pending);
    stream.Cancel();
    REQUIRE(stream.TryBegin(manifest, second, generation) == Status::Success);
    CHECK(stream.TrySupply(request, range) == Status::Stale);
    CHECK(stream.TryCommit(cancelled) == Status::Stale);
    REQUIRE(stream.GetNext(request) == Status::Pending);
    CHECK(stream.TrySupply(request, range) == Status::Malformed);
    Array<uint8> bytes;
    REQUIRE(bytes.TryAddRange({pack.GetDataOrNull() + request.Offset, request.Bytes}) == true);
    bytes.GetLast() ^= 1;
    CHECK(stream.TrySupply(request, bytes.AsView()) == Status::Malformed);
    CHECK(stream.TryCommit(generation) == Status::Pending);
    CHECK(stream.GetActiveVisual()[0] == originalOrNull);
    bytes.GetLast() ^= 1;
    REQUIRE(stream.TrySupply(request, bytes.AsView()) == Status::Success);
    REQUIRE(stream.TryCommit(generation) == Status::Success);
    CHECK(stream.GetActiveVisual()[0]->GetRecord().Address.X == 1);
    CHECK(pin.GetPageOrNull(west) == originalOrNull);
    TerrainCoverage visualOnly;
    CHECK(stream.TryPin(second.Visual, visualOnly) == Status::NotResident);
    REQUIRE(stream.TryBegin(manifest, second, generation) == Status::Success);
    CHECK(stream.GetTrace().Hits == 2);
    stream.Cancel();
    CHECK(stream.TryCommit(generation) == Status::Stale);
    CHECK(stream.GetActiveVisual()[0]->GetRecord().Address.X == 1);
    CHECK(pin.GetMeshOrNull(west) != nullptr);
}

TEST_CASE("Rejected terrain collision admission leaves a pending visual range usable", "[terrain][t5]")
{
    surface::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.PagesX = 2;
    layout.PagesZ = 1;
    layout.CellsPerPage = CELLS;
    layout.Codec = {surface::TerrainHeightEncoding::Signed32, 0, 1};
    StaticArray<float32, SAMPLES> heights{};
    heights[0] = ludus::physics::collision::MAX_COORDINATE_METERS + 1;
    surface::TerrainCookedRevision revision;
    REQUIRE(surface::TryCookTerrainRevision(layout, {COLUMNS, ROWS}, heights, revision) ==
            surface::TerrainCookStatus::Success);
    const BorrowedView<const uint8> manifest = revision.GetManifestBytes();
    const BorrowedView<const uint8> pack = revision.GetPagePackBytes();
    TerrainStream stream;
    REQUIRE(stream.TryInitialize(2, CELLS) == Status::Success);
    const usize west = 0;
    const usize east = 1;
    uint64 generation = 0;
    TerrainPageRequest request;
    REQUIRE(stream.TryBegin(manifest, {{&west, 1}, {}}, generation) == Status::Success);
    REQUIRE(stream.GetNext(request) == Status::Pending);
    REQUIRE(stream.TrySupply(request, {pack.GetDataOrNull(), request.Bytes}) == Status::Success);
    REQUIRE(stream.TryCommit(generation) == Status::Success);
    REQUIRE(stream.TryBegin(manifest, {{&east, 1}, {}}, generation) == Status::Success);
    REQUIRE(stream.GetNext(request) == Status::Pending);
    uint64 rejected = 0;
    CHECK(stream.TryBegin(manifest, {{}, {&west, 1}}, rejected) == Status::CollisionFailed);
    CHECK(rejected == 0);
    CHECK(stream.GetTrace().CollisionNanoseconds == 0);
    REQUIRE(stream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) == Status::Success);
    REQUIRE(stream.TryCommit(generation) == Status::Success);
    CHECK(stream.GetActiveVisual()[0]->GetRecord().Address.X == 1);
}
} // namespace

TEST_CASE("Trace terrain replacement, retirement and both returns", "[terrain][.terrain-stream-timing]")
{
    constexpr usize TRIALS = 40;
    for (usize trial = 0; trial < TRIALS; ++trial)
    {
        testing::ReturnTrace trace;
        REQUIRE(testing::TryRunTerrainRoute(trace) == true);
        const auto report = [&](const char* phase, const testing::Visit& visit, uint64 cook) {
            WARN("terrain_ns " << trial << " " << phase << " " << cook << " " << visit.IoNanoseconds << " "
                               << visit.Work.DecodeNanoseconds << " " << visit.Work.CollisionNanoseconds << " "
                               << visit.InstallNanoseconds << " " << visit.TotalNanoseconds << " " << visit.Work.Bytes
                               << " " << visit.Work.Retired << " " << visit.Work.Evictions);
        };
        report("initial", trace.Initial, trace.EncodeNanoseconds);
        report("replacement", trace.Replacement, trace.RecookNanoseconds);
        report("outbound", trace.Outbound, 0);
        report("destination", trace.Destination, 0);
        report("cold", trace.Cold, 0);
        report("warm", trace.Warm, 0);
    }
}
