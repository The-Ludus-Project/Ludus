#include <ludus/content/world_restore/world_graph.h>

#include <ludus/foundation/containers/span_compatibility.hpp>

#include <new>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content;
using namespace ludus::content::world_restore;
using namespace ludus::foundation;
using namespace ludus::foundation::identity;
using ludus::gameplay::world::EntityId;

namespace
{
thread_local bool shouldInjectFailure = false;
thread_local usize gRemainingAllocations = 0;

[[nodiscard]] bool ShouldFailAllocation() noexcept
{
    if (shouldInjectFailure == false)
    {
        return false;
    }
    if (gRemainingAllocations == 0)
    {
        return true;
    }
    --gRemainingAllocations;
    return false;
}

[[nodiscard]] Uuid MakeUuid(uint8 firstByte) noexcept
{
    Uuid uuid;
    uuid.Bytes[0] = firstByte;
    uuid.Bytes[UUID_VERSION_BYTE_INDEX] = 0x40;
    uuid.Bytes[UUID_VARIANT_BYTE_INDEX] = UUID_STANDARD_VARIANT_BITS;
    return uuid;
}

[[nodiscard]] bool ReadResource(void*, AssetId, BorrowedView<uint8> destination, usize& outWritten) noexcept
{
    destination[0] = 19;
    outWritten = 1;
    return true;
}
} // namespace

// Test-only replacements. Allocate through the corresponding throwing overload
// so successful requests still pair with the normal aligned or array delete.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
void* operator new(usize size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    if (ShouldFailAllocation() == true)
    {
        return nullptr;
    }
    try
    {
        return ::operator new(size, alignment);
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}

void* operator new[](usize size, const std::nothrow_t&) noexcept
{
    if (ShouldFailAllocation() == true)
    {
        return nullptr;
    }
    try
    {
        return ::operator new[](size);
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}
// NOLINTEND(readability-inconsistent-declaration-parameter-name)

TEST_CASE("Every World graph allocation failure preserves the accepted graph", "[restore][world-graph][oom]")
{
    constexpr WorldGraphTypeId TYPE{1};
    constexpr WorldGraphType TYPES[] = {{TYPE, {}, false, true}};
    const WorldGraphSchema schema{MakeUuid(1), 1, TYPES};
    const InstanceId instance{MakeUuid(2)};
    const WorldGraphRecord record
    {
        .Id = WorldGraphRecordId{1},
        .Object = {MakeUuid(3)},
        .Type = TYPE,
        .Resource = {MakeUuid(4)},
    };
    const WorldGraphResourceSource resources{ReadResource};
    WorldGraph active;
    WorldGraphError error;
    REQUIRE(TryBuildWorldGraph(schema, instance, {&record, 1}, resources, active, error) == WorldGraphStatus::Success);
    const WorldGraphNode* accepted = active.GetNodes().GetDataOrNull();
    REQUIRE(accepted != nullptr);
    const EntityId entity = accepted->Entity;
    Bytes bytes;
    REQUIRE(TrySaveWorldGraph(active, bytes) == WorldGraphStatus::Success);
    const BorrowedView<const uint8> source = MakeBorrowedView(bytes.Data());
    const uint8* saved = source.GetDataOrNull();

    gRemainingAllocations = 0;
    shouldInjectFailure = true;
    const WorldGraphStatus save = TrySaveWorldGraph(active, bytes);
    shouldInjectFailure = false;
    REQUIRE(save == WorldGraphStatus::AllocationFailure);
    REQUIRE(bytes.Data().data() == saved);

    constexpr usize MAX_ALLOCATION_ATTEMPTS = 32;
    usize failures = 0;
    bool hasFailedResourceAllocation = false;
    for (usize permitted = 0; permitted < MAX_ALLOCATION_ATTEMPTS; ++permitted)
    {
        gRemainingAllocations = permitted;
        shouldInjectFailure = true;
        const WorldGraphStatus load = TryLoadWorldGraph(source, schema, resources, active, error);
        shouldInjectFailure = false;
        if (load == WorldGraphStatus::Success)
        {
            break;
        }
        REQUIRE(load == WorldGraphStatus::AllocationFailure);
        if (error.Field == WorldGraphField::Resource)
        {
            CHECK(error.Record == record.Id);
            hasFailedResourceAllocation = true;
        }
        CHECK(active.FindNodeOrNull(entity) == accepted);
        BorrowedView<const uint8> resource;
        REQUIRE(active.TryGetResource(entity, resource));
        REQUIRE(resource.GetSize() == 1);
        CHECK(resource[0] == 19);
        ++failures;
    }
    constexpr usize MIN_ALLOCATIONS = 2;
    CHECK(failures > MIN_ALLOCATIONS);
    CHECK(failures < MAX_ALLOCATION_ATTEMPTS);
    CHECK(hasFailedResourceAllocation);
    CHECK(active.FindNodeOrNull(entity) == nullptr);
}
