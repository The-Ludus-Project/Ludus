// Fails each allocation of one traversal in turn. Every failure must read as Allocation, keep the last accepted
// generation and recover on retry, never as Terrain, which tells the caller to repair a valid range.
// This executable replaces the global allocation functions, as modules/animation/tests/animation_allocation_tests.cpp
// does. Sanitizer runtimes replace the same functions, so those builds rely on the replay.

#include "products.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdlib>
#include <new>

namespace
{
ludus::foundation::int64 gFailAfter = -1;

void* AllocateAligned(std::size_t bytes, std::size_t alignment) noexcept
{
    if (gFailAfter == 0)
    {
        return nullptr;
    }
    if (gFailAfter > 0)
    {
        --gFailAfter;
    }
    if (alignment < alignof(std::max_align_t))
    {
        alignment = alignof(std::max_align_t);
    }
    std::size_t rounded = (bytes + alignment - 1) & ~(alignment - 1);
    if (rounded == 0)
    {
        rounded = alignment;
    }
    return std::aligned_alloc(alignment, rounded);
}

void FreeAligned(void* pointerOrNull) noexcept
{
    std::free(pointerOrNull);
}
} // namespace

// libc++ names the replaceable allocation functions' parameters with reserved
// identifiers (`__sz`), so these replacements cannot match its declarations.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
void* operator new(std::size_t bytes)
{
    void* pointerOrNull = AllocateAligned(bytes, alignof(std::max_align_t));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, std::align_val_t alignment)
{
    void* pointerOrNull = AllocateAligned(bytes, static_cast<std::size_t>(alignment));
    if (pointerOrNull == nullptr)
    {
        throw std::bad_alloc{};
    }
    return pointerOrNull;
}
void* operator new(std::size_t bytes, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, alignof(std::max_align_t));
}
void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return AllocateAligned(bytes, static_cast<std::size_t>(alignment));
}
void operator delete(void* pointerOrNull) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::size_t, std::align_val_t) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
void operator delete(void* pointerOrNull, std::align_val_t, const std::nothrow_t&) noexcept
{
    FreeAligned(pointerOrNull);
}
// NOLINTEND(readability-inconsistent-declaration-parameter-name)

namespace ludus::gameplay::world::testing
{
namespace
{
using Result = TraversalStatus;
using Bounds = content::world_cells::WorldCellBounds;
constexpr Bounds LANDING{16, 0, 17, 1};
constexpr Bounds WEST{-2, 0, -1, 1};
constexpr usize LANDING_PAGE = 3;
constexpr usize WEST_PAGE = 0;
constexpr resources::Config TABLES{};
// Upper bound on the allocations of one step. Each loop stops at the first success.
constexpr int64 MAX_INJECTED_FAILURES = 256;

template <typename Step, typename Preserved>
void RequireEveryFailureRecovers(const Step& step, const Preserved& preserved)
{
    for (int64 failed = 0; failed < MAX_INJECTED_FAILURES; ++failed)
    {
        gFailAfter = failed;
        const Result result = step();
        gFailAfter = -1;
        INFO("Failed allocation " << failed);
        if (result == Result::Success)
        {
            REQUIRE(failed > 0);
            return;
        }
        REQUIRE(result == Result::Allocation);
        preserved();
    }
    FAIL("The step never succeeded");
}

Result SupplyTerrain(WorldTraversal& inoutStream, const Products& assets) noexcept
{
    terrain::TerrainPageRequest request;
    const BorrowedView<const uint8> pack = assets.Field.GetPagePackBytes();
    while (inoutStream.GetNext(request) == Result::Pending)
    {
        const Result supplied = inoutStream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes});
        if (supplied != Result::Success)
        {
            return supplied;
        }
    }
    return Result::Success;
}
} // namespace

TEST_CASE("A traversal reports exhausted storage as Allocation and recovers on retry", "[world][terrain][alloc]")
{
    Products assets;
    REQUIRE(assets.TryCook() == true);
    WorldTraversal stream;
    RequireEveryFailureRecovers([&]() { return stream.TryInitialize(assets.Source, LIMITS); },
                                [&]() {
                                    TraversalReader empty;
                                    CHECK(stream.TryRead(empty) == false);
                                });

    // Publish one generation first. The landing page has no required resource, so only terrain and foliage allocate.
    uint64 accepted = 0;
    REQUIRE(stream.TryBegin(LANDING, {}, accepted) == Result::Success);
    REQUIRE(SupplyTerrain(stream, assets) == Result::Success);
    REQUIRE(stream.TrySupplyFoliage({ .Generation = accepted, .Ordinal = 0 }, assets.Plants[LANDING_PAGE].AsView()) ==
            Result::Success);
    REQUIRE(stream.TryCommit(accepted) == Result::Success);
    const auto preserved = [&]() {
        TraversalReader reader;
        REQUIRE(stream.TryRead(reader) == true);
        CHECK(reader.GetView().Generation == accepted);
        CHECK(reader.GetView().CollisionOrNull->GetMeshOrNull(LANDING_PAGE) != nullptr);
    };

    uint64 next = 0;
    RequireEveryFailureRecovers([&]() { return stream.TryBegin(LANDING, {}, next); },
                                [&]() {
                                    CHECK(next == 0);
                                    CHECK(stream.GetTrace().PendingBytes == 0);
                                    preserved();
                                });
    RequireEveryFailureRecovers([&]() { return SupplyTerrain(stream, assets); }, preserved);
    RequireEveryFailureRecovers(
        [&]() {
            return stream.TrySupplyFoliage({ .Generation = next, .Ordinal = 0 }, assets.Plants[LANDING_PAGE].AsView());
        },
        preserved);
    RequireEveryFailureRecovers([&]() { return stream.TryCommit(next); },
                                [&]() {
                                    terrain::TerrainPageRequest none;
                                    CHECK(stream.GetNext(none) == Result::Success);
                                    preserved();
                                });

    TraversalReader reader;
    REQUIRE(stream.TryRead(reader) == true);
    CHECK(reader.GetView().Generation == next);
    CHECK(next != accepted);
    CHECK(stream.GetTrace().Cancelled == 0);
}

TEST_CASE("A traversal reports full resource tables as Budget and recovers once they drain", "[world][resources]")
{
    Products assets;
    REQUIRE(assets.TryCook() == true);
    assets.IsReady = true;
    resources::Manager& manager = assets.Manager;
    content::ResourceId id;
    REQUIRE(id.Set("level/bridge") == true);
    resources::AssetHandle bridge;
    REQUIRE(manager.Resolve(id, assets.Binding.Type, bridge) == resources::Status::Ok);
    WorldTraversal stream;
    REQUIRE(stream.TryInitialize(assets.Source, LIMITS) == Result::Success);
    uint64 generation = 0;

    SECTION("Requests")
    {
        StaticArray<resources::RequestHandle, TABLES.Requests> requests{};
        for (resources::RequestHandle& request : requests)
        {
            REQUIRE(manager.BeginAcquire(assets.Source.Scope, bridge, request) == resources::Status::Ok);
        }
        CHECK(stream.TryBegin(WEST, {}, generation) == Result::Budget);
        CHECK(generation == 0);
        for (const resources::RequestHandle request : requests)
        {
            REQUIRE(manager.EndRequest(request) == resources::Status::Ok);
        }
        CHECK(stream.TryBegin(WEST, {}, generation) == Result::Success);
    }
    SECTION("Leases")
    {
        StaticArray<resources::Lease, TABLES.Leases> leases;
        for (resources::Lease& lease : leases)
        {
            resources::RequestHandle request;
            REQUIRE(manager.BeginAcquire(assets.Source.Scope, bridge, request) == resources::Status::Ok);
            manager.Service(TABLES.Operations + TABLES.Versions + TABLES.Transactions);
            REQUIRE(manager.TakeLease(request, lease) == resources::Status::Ok);
        }
        REQUIRE(stream.TryBegin(WEST, {}, generation) == Result::Success);
        REQUIRE(SupplyTerrain(stream, assets) == Result::Success);
        REQUIRE(stream.TrySupplyFoliage(
                    {
                        .Generation = generation,
                        .Ordinal = 0,
                    },
                    assets.Plants[WEST_PAGE].AsView()) == Result::Success);
        manager.Service(TABLES.Operations + TABLES.Versions + TABLES.Transactions);
        CHECK(stream.TryCommit(generation) == Result::Budget);
        REQUIRE(manager.Release(leases[0].Token()) == resources::Status::Ok);
        CHECK(stream.TryCommit(generation) == Result::Success);
    }
}

TEST_CASE("A traversal reports a failed resource load as Resource and recovers on a new ticket", "[world][resources]")
{
    Products assets;
    REQUIRE(assets.TryCook() == true);
    assets.IsReady = true;
    WorldTraversal stream;
    REQUIRE(stream.TryInitialize(assets.Source, LIMITS) == Result::Success);
    constexpr usize SERVICE_STEPS = TABLES.Operations + TABLES.Versions + TABLES.Transactions;
    for (const resources::Status failure :
         {resources::Status::OutOfMemory, resources::Status::QueueFull, resources::Status::BudgetExceeded})
    {
        INFO("Load result " << static_cast<uint32>(failure));
        assets.LoadResult = failure;
        uint64 failed = 0;
        REQUIRE(stream.TryBegin(WEST, {}, failed) == Result::Success);
        assets.Manager.Service(SERVICE_STEPS);
        CHECK(stream.TryCommit(failed) == Result::Resource);

        // The failed load is final. Polling the same ticket cannot recover even when storage is free again.
        assets.LoadResult = resources::Status::Ok;
        assets.Manager.Service(SERVICE_STEPS);
        CHECK(stream.TryCommit(failed) == Result::Resource);
        stream.Cancel(failed);
        assets.Manager.Service(SERVICE_STEPS);

        uint64 retried = 0;
        REQUIRE(stream.TryBegin(WEST, {}, retried) == Result::Success);
        REQUIRE(SupplyTerrain(stream, assets) == Result::Success);
        REQUIRE(stream.TrySupplyFoliage({ .Generation = retried, .Ordinal = 0 }, assets.Plants[WEST_PAGE].AsView()) ==
                Result::Success);
        assets.Manager.Service(SERVICE_STEPS);
        CHECK(stream.TryCommit(retried) == Result::Success);
        // Publish an unbound cut so the next failure starts from an unloaded bridge.
        uint64 landing = 0;
        REQUIRE(stream.TryBegin(LANDING, {}, landing) == Result::Success);
        REQUIRE(SupplyTerrain(stream, assets) == Result::Success);
        REQUIRE(stream.TrySupplyFoliage(
                    {
                        .Generation = landing,
                        .Ordinal = 0,
                    },
                    assets.Plants[LANDING_PAGE].AsView()) == Result::Success);
        REQUIRE(stream.TryCommit(landing) == Result::Success);
        stream.Collect();
        assets.Manager.Service(SERVICE_STEPS);
    }
}

TEST_CASE("Cancelled acquires free their table slots when the manager is serviced", "[world][resources]")
{
    Products assets;
    REQUIRE(assets.TryCook() == true);
    WorldTraversal stream;
    REQUIRE(stream.TryInitialize(assets.Source, LIMITS) == Result::Success);
    uint64 generation = 0;
    Result result = Result::Success;
    for (usize attempt = 0; attempt <= TABLES.Operations && result == Result::Success; ++attempt)
    {
        result = stream.TryBegin(WEST, {}, generation);
        stream.Cancel(generation);
    }
    CHECK(result == Result::Budget);
    assets.Manager.Service(TABLES.Operations + TABLES.Versions + TABLES.Transactions);
    CHECK(stream.TryBegin(WEST, {}, generation) == Result::Success);
}

TEST_CASE("A traversal still reports a damaged terrain range as Terrain", "[world][terrain]")
{
    Products assets;
    REQUIRE(assets.TryCook() == true);
    WorldTraversal stream;
    REQUIRE(stream.TryInitialize(assets.Source, LIMITS) == Result::Success);
    uint64 generation = 0;
    REQUIRE(stream.TryBegin(LANDING, {}, generation) == Result::Success);
    terrain::TerrainPageRequest request;
    REQUIRE(stream.GetNext(request) == Result::Pending);
    Array<uint8> damaged;
    REQUIRE(damaged.TryResize(request.Bytes, 0) == true);
    CHECK(stream.TrySupply(request, damaged.AsView()) == Result::Terrain);
    CHECK(SupplyTerrain(stream, assets) == Result::Success);
}
} // namespace ludus::gameplay::world::testing
