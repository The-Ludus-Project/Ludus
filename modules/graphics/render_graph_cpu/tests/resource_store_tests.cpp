#include "kernel_fixture.hpp"

#include <ludus/foundation/memory/allocation_domain.hpp>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
using ludus::foundation::AllocationDomain;

[[nodiscard]] Array<uint32> MakeWords(usize count, uint32 first)
{
    Array<uint32> values;
    REQUIRE(values.TryResize(count) == true);
    for (usize index = 0; index < count; ++index)
    {
        values[index] = first + static_cast<uint32>(index);
    }
    return values;
}

/// Domain that fails once AllowedCount allocations have succeeded, and counts outstanding ones.
struct LimitedDomain final
{
    uint32 AllowedCount = 0;
    uint32 LiveCount = 0;

    [[nodiscard]] AllocationDomain Get()
    {
        return AllocationDomain(this, Allocate, Free);
    }

    static void* Allocate(void* context, usize byteCount, usize alignment) noexcept
    {
        LimitedDomain& self = *static_cast<LimitedDomain*>(context);
        if (self.AllowedCount == 0)
        {
            return nullptr;
        }
        --self.AllowedCount;
        ++self.LiveCount;
        return ludus::foundation::GetSystemAllocationDomain().TryAllocate(byteCount, alignment);
    }

    // AllocationDomain fixes this callback signature.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    static void Free(void* context, void* allocation, usize byteCount, usize alignment) noexcept
    {
        --static_cast<LimitedDomain*>(context)->LiveCount;
        ludus::foundation::GetSystemAllocationDomain().Free(allocation, byteCount, alignment);
    }
};
} // namespace

TEST_CASE("Logical versions keep their identity while host storage is reused", "[render-graph-cpu][store]")
{
    CpuResourceStore store;
    REQUIRE(store.Initialize() == CpuGraphStatus::Success);
    const Array<uint32> first = MakeWords(64, 100);
    const CpuResourceVersion one = WriteBuffer(store, first);
    CHECK(one.Version == 1);
    CpuBackingIdentity oneBacking;
    REQUIRE(store.GetBackingIdentity(one, oneBacking) == CpuGraphStatus::Success);

    // A live version never shares storage with a newer one.
    const Array<uint32> second = MakeWords(64, 900);
    CpuResourceVersion two;
    REQUIRE(store.Write(one.Resource, AsBytes(second), two) == CpuGraphStatus::Success);
    CpuBackingIdentity twoBacking;
    REQUIRE(store.GetBackingIdentity(two, twoBacking) == CpuGraphStatus::Success);
    CHECK(two.Version == 2);
    CHECK(twoBacking.Index != oneBacking.Index);
    CHECK(AreEqual(ReadVersion<uint32>(store, one, 64), first) == true);

    // One of two leases keeps the storage; the last lease makes it reusable under a new version number.
    REQUIRE(store.Retain(one) == CpuGraphStatus::Success);
    REQUIRE(store.Release(one) == CpuGraphStatus::Success);
    CHECK(AreEqual(ReadVersion<uint32>(store, one, 64), first) == true);
    CHECK(store.GetSnapshot().ReuseCount == 0);
    REQUIRE(store.Release(one) == CpuGraphStatus::Success);
    CpuResourceVersion three;
    REQUIRE(store.Write(one.Resource, AsBytes(first), three) == CpuGraphStatus::Success);
    CpuBackingIdentity threeBacking;
    REQUIRE(store.GetBackingIdentity(three, threeBacking) == CpuGraphStatus::Success);
    CHECK(three.Version == 3);
    CHECK(threeBacking.Index == oneBacking.Index);
    CHECK(threeBacking.Use > oneBacking.Use);
    CHECK(store.GetSnapshot().ReuseCount == 1);

    // The recycled version stays unreadable, although its old storage is live again.
    Array<uint32> words = MakeWords(64, 0);
    CHECK(store.Read(one, {reinterpret_cast<uint8*>(words.GetData()), 256}) == CpuGraphStatus::InvalidVersion);
    CHECK(store.Retain(one) == CpuGraphStatus::InvalidVersion);
    CHECK(store.Release(one) == CpuGraphStatus::InvalidVersion);
    CHECK(words[1] == 1);
}

TEST_CASE("Resource handles and descriptions are validated", "[render-graph-cpu][store]")
{
    CpuResourceStore store;
    CpuResource resource;
    CHECK(store.CreateBuffer(16, resource) == CpuGraphStatus::NotInitialized);
    CHECK(store.Initialize({ .MaxResources = 0 }) == CpuGraphStatus::InvalidArgument);
    REQUIRE(store.Initialize({ .MaxResources = 2, .MaxVersions = 2, .MaxBytes = 1024 }) == CpuGraphStatus::Success);
    CHECK(store.Initialize() == CpuGraphStatus::AlreadyInitialized);
    CHECK(store.CreateBuffer(0, resource) == CpuGraphStatus::InvalidArgument);
    CHECK(store.CreateBuffer(1025, resource) == CpuGraphStatus::BudgetExceeded);

    REQUIRE(store.CreateBuffer(16, resource) == CpuGraphStatus::Success);
    const CpuResource stale = resource;
    const uint8 bytes[16] = {1, 2, 3};
    CpuResourceVersion version;
    CHECK(store.Write(resource, BorrowedView<const uint8>(bytes, 15), version) == CpuGraphStatus::InvalidArgument);
    CHECK(store.Write(resource, BorrowedView<const uint8>(nullptr, 16), version) == CpuGraphStatus::InvalidArgument);
    REQUIRE(store.Write(resource, bytes, version) == CpuGraphStatus::Success);
    CHECK(store.Destroy(resource) == CpuGraphStatus::Busy);
    REQUIRE(store.Release(version) == CpuGraphStatus::Success);
    REQUIRE(store.Destroy(resource) == CpuGraphStatus::Success);
    CHECK(store.Destroy(resource) == CpuGraphStatus::InvalidResource);

    // The slot returns with another generation, so the old handle stays invalid.
    REQUIRE(store.CreateBuffer(16, resource) == CpuGraphStatus::Success);
    CHECK(resource.Index == stale.Index);
    CHECK(resource.Generation != stale.Generation);
    CHECK(store.Write(stale, bytes, version) == CpuGraphStatus::InvalidResource);
    CHECK(store.GetLatestVersion(stale) == CPU_NO_VERSION);

    CpuResource texture;
    CHECK(store.CreateTexture({ .Width = 0, .Height = 4 }, texture) == CpuGraphStatus::InvalidArgument);
    CHECK(store.CreateTexture({ .Width = MAX_CPU_TEXTURE_EXTENT + 1, .Height = 4 }, texture) ==
          CpuGraphStatus::InvalidArgument);
    CHECK(store.CreateTexture(
              {
                  .Width = 4,
                  .Height = 2,
                  .LevelCount = 4,
              },
              texture) == CpuGraphStatus::InvalidArgument);
    CHECK(store.CreateTexture({ .Format = CpuTextureFormat::Unknown, .Width = 4, .Height = 2 }, texture) ==
          CpuGraphStatus::InvalidArgument);
    usize byteExtent = 0;
    REQUIRE(TryGetCpuTextureByteExtent(
                {
                    .Format = CpuTextureFormat::Rgba16Float,
                    .Width = 5,
                    .Height = 2,
                    .LevelCount = 3,
                },
                byteExtent) == CpuGraphStatus::Success);
    CHECK(byteExtent == usize{10 + 2 + 1} * 8);
    REQUIRE(store.CreateTexture({ .Width = 4, .Height = 2, .LevelCount = 3 }, texture) == CpuGraphStatus::Success);
    CHECK(store.CreateBuffer(16, resource) == CpuGraphStatus::BudgetExceeded);
}

TEST_CASE("Byte and version budgets and allocation failure keep the store consistent", "[render-graph-cpu][store]")
{
    LimitedDomain limited{ .AllowedCount = 2 };
    const AllocationDomain domain = limited.Get();
    {
        CpuResourceStore store;
        REQUIRE(store.Initialize({ .MaxResources = 4, .MaxVersions = 3, .MaxBytes = 1024 }, domain) ==
                CpuGraphStatus::Success);
        const Array<uint32> small = MakeWords(64, 7);
        const Array<uint32> large = MakeWords(192, 9);
        const CpuResourceVersion one = WriteBuffer(store, small);
        const CpuResourceVersion big = WriteBuffer(store, large);
        const CpuResourceStoreSnapshot before = store.GetSnapshot();
        CHECK(before.LiveBytes == 1024);

        CpuResourceVersion next{ .Version = 77 };
        CHECK(store.Write(one.Resource, AsBytes(small), next) == CpuGraphStatus::BudgetExceeded);
        CHECK(next.Version == 77);
        CHECK(store.GetLatestVersion(one.Resource) == 1);
        CHECK(AreEqual(ReadVersion<uint32>(store, big, 192), large) == true);

        // Retained storage of the wrong size yields to a new allocation, which then fails cleanly.
        REQUIRE(store.Release(big) == CpuGraphStatus::Success);
        CHECK(store.GetSnapshot().RetainedBytes == 768);
        CHECK(store.Write(one.Resource, AsBytes(small), next) == CpuGraphStatus::OutOfMemory);
        CHECK(store.GetSnapshot().LiveBytes == 256);
        CHECK(store.GetSnapshot().LiveVersionCount == 1);
        limited.AllowedCount = 8;
        REQUIRE(store.Write(one.Resource, AsBytes(small), next) == CpuGraphStatus::Success);
        CHECK(next.Version == 2);
        CpuResourceVersion third;
        REQUIRE(store.Write(one.Resource, AsBytes(small), third) == CpuGraphStatus::Success);
        CHECK(store.Write(one.Resource, AsBytes(small), next) == CpuGraphStatus::BudgetExceeded);
        CHECK(store.GetSnapshot().LiveBackingCount == 3);
        store.Trim();
        CHECK(store.GetSnapshot().RetainedBytes == 0);
        CHECK(limited.LiveCount == 3);
    }
    CHECK(limited.LiveCount == 0);
}

TEST_CASE("A zero retention budget returns storage when the last lease ends", "[render-graph-cpu][store]")
{
    LimitedDomain limited{ .AllowedCount = 8 };
    const AllocationDomain domain = limited.Get();
    CpuResourceStore store;
    REQUIRE(store.Initialize({ .MaxRetainedBytes = 0 }, domain) == CpuGraphStatus::Success);
    const CpuResourceVersion version = WriteBuffer(store, MakeWords(32, 1));
    CHECK(limited.LiveCount == 1);
    REQUIRE(store.Release(version) == CpuGraphStatus::Success);
    CHECK(limited.LiveCount == 0);
    CHECK(store.GetSnapshot().LiveBytes == 0);
}
