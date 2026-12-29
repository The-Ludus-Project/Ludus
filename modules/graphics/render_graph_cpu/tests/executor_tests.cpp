#include "kernel_fixture.hpp"

#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/threading/thread.hpp>

#include <atomic>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
using ludus::foundation::AllocationDomain;
using ludus::foundation::threading::JobGraph;
using ludus::foundation::threading::JobHandle;
using ludus::foundation::threading::JobOutcome;
using ludus::foundation::threading::JobStatus;
using ludus::foundation::threading::JobSystem;

constexpr uint32 WORKER_COUNTS[] = {0, 1, 3, 7};
constexpr uint32 FAILURE_TRIGGER = 0xFFFFFFFF;

/// Calls Body(x, y, z) for every invocation of a group range, as Slang's generated loop does.
template <typename Body>
void ForEachInvocation(const void* range, const uint32 (&groupSize)[3], const Body& body)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    for (uint32 z = groups.Start[2] * groupSize[2]; z < groups.End[2] * groupSize[2]; ++z)
    {
        for (uint32 y = groups.Start[1] * groupSize[1]; y < groups.End[1] * groupSize[1]; ++y)
        {
            for (uint32 x = groups.Start[0] * groupSize[0]; x < groups.End[0] * groupSize[0]; ++x)
            {
                body(x, y, z);
            }
        }
    }
}

struct GridConstants final
{
    uint32 Extent[3];
    uint32 Multiplier;
};

struct ScaleGlobals final
{
    const GridConstants* Constants;
    BufferSlot<const uint32> Source;
    BufferSlot<uint32> Destination;
};

constexpr uint32 SCALE_GROUP[] = {4, 3, 2};

/// destination[i] = destination[i] + source[i] * multiplier, skipping the tail of partial groups.
void RunScale(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const ScaleGlobals& bound = *static_cast<const ScaleGlobals*>(globals);
    const GridConstants& grid = *bound.Constants;
    ForEachInvocation(range, SCALE_GROUP, [&](uint32 x, uint32 y, uint32 z) {
        if (x >= grid.Extent[0] || y >= grid.Extent[1] || z >= grid.Extent[2])
        {
            return;
        }
        const usize index = (usize{z} * grid.Extent[1] + y) * grid.Extent[0] + x;
        if (index >= bound.Destination.Count || bound.Source.Data[index] == FAILURE_TRIGGER)
        {
            ++tAccessFailures;
            return;
        }
        bound.Destination.Data[index] += bound.Source.Data[index] * grid.Multiplier;
    });
}

[[nodiscard]] LayoutWriter MakeScaleWriter()
{
    LayoutWriter writer;
    writer.SetGroupSize({SCALE_GROUP[0], SCALE_GROUP[1], SCALE_GROUP[2]})
        .AddBuffer("constants", CpuParameterKind::ConstantBuffer, CpuResourceAccess::Constant, sizeof(GridConstants))
        .AddBuffer("source", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, sizeof(uint32))
        .AddBuffer("destination", CpuParameterKind::StructuredBuffer, CpuResourceAccess::ReadWrite, sizeof(uint32));
    return writer;
}

struct CountGlobals final
{
    BufferSlot<uint32> Counters;
};

/// Every invocation adds to one of four shared counters, like InterlockedAdd on a raw buffer.
void RunCount(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CountGlobals& bound = *static_cast<const CountGlobals*>(globals);
    constexpr uint32 GROUP[] = {8, 1, 1};
    ForEachInvocation(range, GROUP, [&](uint32 x, uint32 /*y*/, uint32 /*z*/) {
        std::atomic_ref<uint32>(bound.Counters.Data[x % 4]).fetch_add(x, std::memory_order_relaxed);
    });
}

[[nodiscard]] CpuKernel MakeCountKernel()
{
    LayoutWriter writer;
    writer.SetGroupSize({8, 1, 1}).AddBuffer("counters",
                                             CpuParameterKind::ByteAddressBuffer,
                                             CpuResourceAccess::ReadWrite,
                                             1);
    return writer.MakeKernel(RunCount);
}

[[nodiscard]] Array<uint32> MakeValues(usize count)
{
    Array<uint32> values;
    REQUIRE(values.TryResize(count) == true);
    for (usize index = 0; index < count; ++index)
    {
        values[index] = static_cast<uint32>(index * 2654435761U) >> 8U;
    }
    return values;
}

[[nodiscard]] CpuResourceVersion WriteGrid(CpuResourceStore& inoutStore, const GridConstants& grid)
{
    Array<GridConstants> constants;
    REQUIRE(constants.TryAdd(grid) == true);
    return WriteBuffer(inoutStore, constants);
}

[[nodiscard]] CpuPassBinding Read(CpuResourceVersion version)
{
    return { .Resource = version.Resource, .ReadVersion = version.Version };
}

[[nodiscard]] CpuPassBinding Update(CpuResource resource, uint32 readVersion, uint32 writeVersion)
{
    return { .Resource = resource, .ReadVersion = readVersion, .WriteVersion = writeVersion };
}

/// Store, executor and a 13 x 7 x 5 grid whose extents leave a partial group on every axis.
struct GridFixture
{
    static constexpr GridConstants GRID{ .Extent = {13, 7, 5}, .Multiplier = 3 };
    static constexpr uint32 ELEMENT_COUNT = 13 * 7 * 5;
    static constexpr uint32 GROUPS[] = {4, 3, 3};

    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    CpuKernel Scale = MakeScaleWriter().MakeKernel(RunScale);
    Array<uint32> SourceValues = MakeValues(ELEMENT_COUNT);
    CpuResourceVersion Constants;
    CpuResourceVersion Source;
    CpuResource Destination;
    CpuExecutionReport Report;

    explicit GridFixture(const AllocationDomain& domain = ludus::foundation::GetSystemAllocationDomain())
    {
        REQUIRE(Store.Initialize({}, domain) == CpuGraphStatus::Success);
        REQUIRE(Executor.Initialize({ .GroupsPerRange = 2 }) == CpuGraphStatus::Success);
        Constants = WriteGrid(Store, GRID);
        Source = WriteBuffer(Store, SourceValues);
        Destination = MakeBuffer(Store, ELEMENT_COUNT * sizeof(uint32));
    }

    [[nodiscard]] CpuPass MakeScalePass(BorrowedView<const CpuPassBinding> bindings) const
    {
        return MakePass(Scale, bindings, {GROUPS[0], GROUPS[1], GROUPS[2]});
    }
};

struct CancelAfter final
{
    std::atomic<uint32> Remaining{0};

    [[nodiscard]] static bool IsRequested(void* context) noexcept
    {
        std::atomic<uint32>& remaining = static_cast<CancelAfter*>(context)->Remaining;
        uint32 value = remaining.load();
        while (value != 0 && remaining.compare_exchange_weak(value, value - 1) == false)
        {
        }
        return value == 0;
    }
};
} // namespace

TEST_CASE("Partial groups and ordered passes match for every worker count", "[render-graph-cpu][executor]")
{
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        GridFixture fixture;
        JobSystem jobs;
        REQUIRE(jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
        // Three passes accumulate into successive versions, and the last one also consumes the second one's output.
        const CpuResource final = MakeBuffer(fixture.Store, GridFixture::ELEMENT_COUNT * sizeof(uint32));
        const CpuPassBinding first[] = {Read(fixture.Constants),
                                        Read(fixture.Source),
                                        Update(fixture.Destination, 0, 1)};
        const CpuPassBinding second[] = {Read(fixture.Constants),
                                         Read(fixture.Source),
                                         Update(fixture.Destination, 1, 2)};
        const CpuPassBinding third[] = {Read(fixture.Constants),
                                        { .Resource = fixture.Destination, .ReadVersion = 2 },
                                        Update(final, 0, 1)};
        const CpuPass passes[] = {fixture.MakeScalePass(first),
                                  fixture.MakeScalePass(second),
                                  fixture.MakeScalePass(third)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 2}, {final, 1}};
        // Zero workers runs once without a job system and once through a serial one.
        JobSystem* jobSystemOrNull = workerCount == 0 ? nullptr : &jobs;
        REQUIRE(fixture.Executor.Execute(fixture.Store,
                                         { .Passes = passes, .Exports = exports, .JobSystemOrNull = jobSystemOrNull },
                                         fixture.Report) == CpuGraphStatus::Success);
        CHECK(fixture.Report.CompletedPassCount == 3);
        CHECK(fixture.Report.CompletedGroupCount == uint64{3} * 36);
        CHECK(fixture.Report.RangeCount == uint64{3} * 18);
        CHECK(fixture.Report.MaxJobCount == workerCount + 1);
        const Array<uint32> doubled = ReadVersion<uint32>(fixture.Store, exports[0], GridFixture::ELEMENT_COUNT);
        const Array<uint32> output = ReadVersion<uint32>(fixture.Store, exports[1], GridFixture::ELEMENT_COUNT);
        uint32 mismatchCount = 0;
        for (uint32 index = 0; index < GridFixture::ELEMENT_COUNT; ++index)
        {
            mismatchCount += doubled[index] == fixture.SourceValues[index] * 6 ? 0 : 1;
            mismatchCount += output[index] == fixture.SourceValues[index] * 18 ? 0 : 1;
        }
        CHECK(mismatchCount == 0);
        CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 4);
    }
}

TEST_CASE("A group range with a nonzero start runs only its own groups", "[render-graph-cpu][executor]")
{
    GridFixture fixture;
    const CpuPassBinding bindings[] = {Read(fixture.Constants),
                                       Read(fixture.Source),
                                       Update(fixture.Destination, 0, 1)};
    CpuPass pass = fixture.MakeScalePass(bindings);
    pass.Dispatch.Groups.Start[0] = 1;
    pass.Dispatch.Groups.Start[2] = 2;
    const CpuResourceVersion exports[] = {{fixture.Destination, 1}};
    REQUIRE(fixture.Executor.Execute(fixture.Store, { .Passes = {&pass, 1}, .Exports = exports }, fixture.Report) ==
            CpuGraphStatus::Success);
    CHECK(fixture.Report.CompletedGroupCount == 9);
    const Array<uint32> output = ReadVersion<uint32>(fixture.Store, exports[0], GridFixture::ELEMENT_COUNT);
    uint32 mismatchCount = 0;
    for (uint32 index = 0; index < GridFixture::ELEMENT_COUNT; ++index)
    {
        const bool isInside = index % 13 >= SCALE_GROUP[0] && index / (13 * 7) >= 2 * SCALE_GROUP[2];
        mismatchCount += output[index] == (isInside == true ? fixture.SourceValues[index] * 3 : 0) ? 0 : 1;
    }
    CHECK(mismatchCount == 0);
}

TEST_CASE("Atomic updates from racing groups lose nothing", "[render-graph-cpu][executor][race]")
{
    constexpr uint32 GROUP_COUNT = 4096;
    constexpr uint32 INVOCATION_COUNT = GROUP_COUNT * 8;
    const CpuKernel kernel = MakeCountKernel();
    uint32 expected[4] = {};
    for (uint32 index = 0; index < INVOCATION_COUNT; ++index)
    {
        expected[index % 4] += index;
    }
    JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 7 }) == JobStatus::Ok);
    CpuResourceStore store;
    CpuGraphExecutor executor;
    REQUIRE(store.Initialize() == CpuGraphStatus::Success);
    REQUIRE(executor.Initialize({ .GroupsPerRange = 1 }) == CpuGraphStatus::Success);
    const CpuResource counters = MakeBuffer(store, sizeof(expected));
    for (uint32 frame = 1; frame <= 16; ++frame)
    {
        const CpuPassBinding bindings[] = {Update(counters, 0, frame)};
        const CpuPass pass = MakePass(kernel, bindings, {GROUP_COUNT});
        const CpuResourceVersion exports[] = {{counters, frame}};
        CpuExecutionReport report;
        REQUIRE(executor.Execute(store,
                                 {
                                     .Passes = {&pass, 1},
                                     .Exports = exports,
                                     .JobSystemOrNull = &jobs,
                                 },
                                 report) == CpuGraphStatus::Success);
        const Array<uint32> output = ReadVersion<uint32>(store, exports[0], 4);
        REQUIRE(std::memcmp(output.GetData(), expected, sizeof(expected)) == 0);
        REQUIRE(store.Release(exports[0]) == CpuGraphStatus::Success);
    }
    // Sixteen logical versions shared one allocation.
    CHECK(store.GetSnapshot().AllocationCount == 1);
    CHECK(store.GetSnapshot().ReuseCount == 15);
}

TEST_CASE("Storage is taken over only after the last use of a version", "[render-graph-cpu][executor][lifetime]")
{
    GridFixture fixture;
    CpuResourceStore& store = fixture.Store;
    const CpuResource final = MakeBuffer(store, GridFixture::ELEMENT_COUNT * sizeof(uint32));
    const CpuPassBinding produce[] = {Read(fixture.Constants), Read(fixture.Source), Update(fixture.Destination, 0, 1)};
    const CpuPassBinding update[] = {Read(fixture.Constants), Read(fixture.Source), Update(fixture.Destination, 1, 2)};
    const CpuPassBinding readOld[] = {Read(fixture.Constants),
                                      { .Resource = fixture.Destination, .ReadVersion = 1 },
                                      Update(final, 0, 1)};

    SECTION("a later reader keeps the old contents apart from the update")
    {
        const CpuPass passes[] = {fixture.MakeScalePass(produce),
                                  fixture.MakeScalePass(update),
                                  fixture.MakeScalePass(readOld)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 2}, {final, 1}};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = passes, .Exports = exports }, fixture.Report) ==
                CpuGraphStatus::Success);
        CHECK(ReadVersion<uint32>(store, exports[0], GridFixture::ELEMENT_COUNT)[5] == fixture.SourceValues[5] * 6);
        CHECK(ReadVersion<uint32>(store, exports[1], GridFixture::ELEMENT_COUNT)[5] == fixture.SourceValues[5] * 9);
        CHECK(store.GetSnapshot().AllocationCount == 5);
    }
    SECTION("the sole use updates the same storage in place")
    {
        const CpuPass passes[] = {fixture.MakeScalePass(produce), fixture.MakeScalePass(update)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 2}};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = passes, .Exports = exports }, fixture.Report) ==
                CpuGraphStatus::Success);
        CHECK(ReadVersion<uint32>(store, exports[0], GridFixture::ELEMENT_COUNT)[5] == fixture.SourceValues[5] * 6);
        CHECK(store.GetSnapshot().AllocationCount == 3);
    }
    SECTION("a caller lease from an earlier plan protects its version")
    {
        const CpuPass first[] = {fixture.MakeScalePass(produce)};
        const CpuResourceVersion firstExports[] = {{fixture.Destination, 1}};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = first, .Exports = firstExports }, fixture.Report) ==
                CpuGraphStatus::Success);
        const CpuPass next[] = {fixture.MakeScalePass(update)};
        const CpuResourceVersion nextExports[] = {{fixture.Destination, 2}};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = next, .Exports = nextExports }, fixture.Report) ==
                CpuGraphStatus::Success);
        CHECK(ReadVersion<uint32>(store, firstExports[0], GridFixture::ELEMENT_COUNT)[5] ==
              fixture.SourceValues[5] * 3);
        CpuBackingIdentity oldBacking;
        CpuBackingIdentity newBacking;
        REQUIRE(store.GetBackingIdentity(firstExports[0], oldBacking) == CpuGraphStatus::Success);
        REQUIRE(store.GetBackingIdentity(nextExports[0], newBacking) == CpuGraphStatus::Success);
        CHECK(oldBacking.Index != newBacking.Index);
    }
    SECTION("a pass that updates and reads the same version sees separate contents")
    {
        const CpuPassBinding overlap[] = {Read(fixture.Constants),
                                          { .Resource = fixture.Destination, .ReadVersion = 1 },
                                          Update(fixture.Destination, 1, 2)};
        const CpuPass passes[] = {fixture.MakeScalePass(produce), fixture.MakeScalePass(overlap)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 2}, {fixture.Destination, 2}};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = passes, .Exports = exports }, fixture.Report) ==
                CpuGraphStatus::Success);
        CHECK(ReadVersion<uint32>(store, exports[0], GridFixture::ELEMENT_COUNT)[5] == fixture.SourceValues[5] * 12);
        // Each export entry is one caller lease.
        CHECK(store.Release(exports[0]) == CpuGraphStatus::Success);
        CHECK(store.Release(exports[0]) == CpuGraphStatus::Success);
        CHECK(store.Release(exports[0]) == CpuGraphStatus::InvalidVersion);
    }
    SECTION("an output that nothing reads or exports ends with its pass")
    {
        const CpuPass passes[] = {fixture.MakeScalePass(produce)};
        REQUIRE(fixture.Executor.Execute(store, { .Passes = passes }, fixture.Report) == CpuGraphStatus::Success);
        CHECK(store.GetSnapshot().LiveVersionCount == 2);
        CHECK(store.GetLatestVersion(fixture.Destination) == 1);
    }
}

TEST_CASE("Malformed plans are rejected before any kernel runs", "[render-graph-cpu][executor][validation]")
{
    GridFixture fixture;
    CpuPassBinding valid[] = {Read(fixture.Constants), Read(fixture.Source), Update(fixture.Destination, 0, 1)};
    CpuPassBinding bindings[] = {Read(fixture.Constants), Read(fixture.Source), Update(fixture.Destination, 1, 2)};
    CpuPass passes[] = {fixture.MakeScalePass(valid), fixture.MakeScalePass(bindings)};
    CpuPass& pass = passes[1];
    CpuResource texture;
    REQUIRE(fixture.Store.CreateTexture({ .Width = 4, .Height = 4 }, texture) == CpuGraphStatus::Success);
    CpuResourceVersion exported{fixture.Destination, 2};
    CpuKernel unprepared;
    CpuGraphStatus expected = CpuGraphStatus::InvalidBinding;
    uint32 expectedBinding = CPU_NO_INDEX;

    SECTION("missing kernel")
    {
        pass.KernelOrNull = nullptr;
        expected = CpuGraphStatus::InvalidArgument;
    }
    SECTION("unprepared kernel")
    {
        pass.KernelOrNull = &unprepared;
        expected = CpuGraphStatus::NotInitialized;
    }
    SECTION("dispatch version")
    {
        ++pass.Dispatch.Version;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("reserved flags")
    {
        pass.Dispatch.Flags = 1;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("empty group axis")
    {
        pass.Dispatch.Groups.End[1] = 0;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("invocation index overflow")
    {
        pass.Dispatch.Groups.Start[0] = 0x3FFFFFFF;
        pass.Dispatch.Groups.End[0] = 0x40000001;
        expected = CpuGraphStatus::InvalidDispatch;
    }
    SECTION("group budget")
    {
        pass.Dispatch.Groups.End[0] = 0x10000000;
        expected = CpuGraphStatus::BudgetExceeded;
    }
    SECTION("stale layout digest")
    {
        pass.Dispatch.LayoutDigest[31] ^= 1;
        expected = CpuGraphStatus::IncompatibleKernel;
    }
    SECTION("binding count")
    {
        pass.Dispatch.BindingCount = 2;
    }
    SECTION("binding view extent")
    {
        pass.Bindings = {bindings, 2};
    }
    SECTION("unknown resource")
    {
        bindings[1].Resource.Generation += 1;
        expected = CpuGraphStatus::InvalidResource;
        expectedBinding = 1;
    }
    SECTION("version never produced")
    {
        bindings[1].ReadVersion = 2;
        expected = CpuGraphStatus::InvalidVersion;
        expectedBinding = 1;
    }
    SECTION("missing read version")
    {
        bindings[1].ReadVersion = CPU_NO_VERSION;
        expectedBinding = 1;
    }
    SECTION("write through a read-only parameter")
    {
        bindings[1].WriteVersion = 2;
        expectedBinding = 1;
    }
    SECTION("read/write parameter without an output version")
    {
        bindings[2].WriteVersion = CPU_NO_VERSION;
        expectedBinding = 2;
    }
    SECTION("skipped output version")
    {
        bindings[2].WriteVersion = 3;
        expected = CpuGraphStatus::InvalidVersion;
        expectedBinding = 2;
    }
    SECTION("rewritten output version")
    {
        bindings[2].WriteVersion = 1;
        expected = CpuGraphStatus::InvalidVersion;
        expectedBinding = 2;
    }
    SECTION("reading the version that the pass writes")
    {
        bindings[1] = { .Resource = fixture.Destination, .ReadVersion = 2 };
        expected = CpuGraphStatus::InvalidVersion;
        expectedBinding = 1;
    }
    SECTION("texture bound as a buffer")
    {
        bindings[1].Resource = texture;
        expectedBinding = 1;
    }
    SECTION("misaligned offset")
    {
        bindings[1].ByteOffset = 8;
        expectedBinding = 1;
    }
    SECTION("offset past the end")
    {
        bindings[1].ByteOffset = 1824;
        expectedBinding = 1;
    }
    SECTION("extent past the end")
    {
        bindings[1].ByteOffset = 16;
        bindings[1].ByteExtent = 1820;
        expectedBinding = 1;
    }
    SECTION("extent that wraps")
    {
        bindings[1].ByteOffset = 16;
        bindings[1].ByteExtent = static_cast<usize>(-8);
        expectedBinding = 1;
    }
    SECTION("partial element")
    {
        bindings[1].ByteExtent = 18;
        expectedBinding = 1;
    }
    SECTION("constant buffer too small")
    {
        bindings[0].ByteExtent = 12;
        expectedBinding = 0;
    }
    SECTION("export of a version from before the plan")
    {
        exported = fixture.Source;
        expected = CpuGraphStatus::InvalidVersion;
    }
    SECTION("export of a version that no pass writes")
    {
        exported.Version = 3;
        expected = CpuGraphStatus::InvalidVersion;
    }

    const CpuResourceStoreSnapshot before = fixture.Store.GetSnapshot();
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = passes, .Exports = {&exported, 1} }, fixture.Report) ==
          expected);
    CHECK(fixture.Report.RangeCount == 0);
    CHECK(fixture.Report.FailedBinding == expectedBinding);
    const CpuResourceStoreSnapshot after = fixture.Store.GetSnapshot();
    CHECK(after.LiveVersionCount == before.LiveVersionCount);
    CHECK(after.LiveBytes == before.LiveBytes);
    CHECK(fixture.Store.GetLatestVersion(fixture.Destination) == 0);
    // The rejected plan left no lease behind: one release ends the caller's only one.
    CHECK(fixture.Store.Release(fixture.Source) == CpuGraphStatus::Success);
    CHECK(fixture.Store.Release(fixture.Source) == CpuGraphStatus::InvalidVersion);
}

TEST_CASE("Two writes of one resource in a pass are rejected", "[render-graph-cpu][executor][validation]")
{
    LayoutWriter writer;
    writer.AddBuffer("first", CpuParameterKind::ByteAddressBuffer, CpuResourceAccess::ReadWrite, 1)
        .AddBuffer("second", CpuParameterKind::ByteAddressBuffer, CpuResourceAccess::ReadWrite, 1);
    const CpuKernel kernel = writer.MakeKernel(RunCount);
    GridFixture fixture;
    const CpuPassBinding bindings[] = {Update(fixture.Destination, 0, 1), Update(fixture.Destination, 0, 2)};
    const CpuPass pass = MakePass(kernel, bindings, {1});
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&pass, 1} }, fixture.Report) ==
          CpuGraphStatus::InvalidBinding);
    CHECK(fixture.Report.FailedPass == 0);
    CHECK(fixture.Report.FailedBinding == 1);
}

TEST_CASE("The lowest failing group range is reported for every worker count", "[render-graph-cpu][executor]")
{
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        GridFixture fixture;
        JobSystem jobs;
        REQUIRE(jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
        Array<uint32> values = MakeValues(GridFixture::ELEMENT_COUNT);
        // Element (12, 4, 2) lies in group (3, 1, 1). The last slice, in later groups, fails too.
        values[(2 * 7 + 4) * 13 + 12] = FAILURE_TRIGGER;
        for (uint32 index = 4 * 7 * 13; index < GridFixture::ELEMENT_COUNT; ++index)
        {
            values[index] = FAILURE_TRIGGER;
        }
        CpuResourceVersion failing;
        REQUIRE(fixture.Store.Write(fixture.Source.Resource, AsBytes(values), failing) == CpuGraphStatus::Success);
        const CpuPassBinding good[] = {Read(fixture.Constants),
                                       Read(fixture.Source),
                                       Update(fixture.Destination, 0, 1)};
        const CpuPassBinding bad[] = {Read(fixture.Constants), Read(failing), Update(fixture.Destination, 1, 2)};
        const CpuPass passes[] = {fixture.MakeScalePass(good), fixture.MakeScalePass(bad)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 1}, {fixture.Destination, 2}};
        const CpuPlan plan{ .Passes = passes, .Exports = exports, .JobSystemOrNull = &jobs };
        REQUIRE(fixture.Executor.Execute(fixture.Store, plan, fixture.Report) == CpuGraphStatus::AccessViolation);
        CHECK(fixture.Report.FailedPass == 1);
        CHECK(fixture.Report.CompletedPassCount == 1);
        CHECK(fixture.Report.AccessFailureCount > 0);
        CHECK(fixture.Report.FailedGroups.Start[0] == 2);
        CHECK(fixture.Report.FailedGroups.Start[1] == 1);
        CHECK(fixture.Report.FailedGroups.Start[2] == 1);
        CHECK(fixture.Report.FailedGroups.End[0] == 4);
        // Not even the pass that succeeded publishes, and its version number is available again.
        CHECK(fixture.Store.GetLatestVersion(fixture.Destination) == 0);
        CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 3);
        CHECK(fixture.Executor.Execute(fixture.Store,
                                       { .Passes = {passes, 1}, .Exports = {exports, 1}, .JobSystemOrNull = &jobs },
                                       fixture.Report) == CpuGraphStatus::Success);
        CHECK(fixture.Report.FailedPass == CPU_NO_INDEX);
    }
}

TEST_CASE("Cancellation stops between ranges and publishes nothing", "[render-graph-cpu][executor][cancel]")
{
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        for (const uint32 allowedPolls : {0U, 1U, 7U, 25U})
        {
            CAPTURE(workerCount, allowedPolls);
            GridFixture fixture;
            JobSystem jobs;
            REQUIRE(jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
            const CpuPassBinding first[] = {Read(fixture.Constants),
                                            Read(fixture.Source),
                                            Update(fixture.Destination, 0, 1)};
            const CpuPassBinding second[] = {Read(fixture.Constants),
                                             Read(fixture.Source),
                                             Update(fixture.Destination, 1, 2)};
            const CpuPass passes[] = {fixture.MakeScalePass(first), fixture.MakeScalePass(second)};
            const CpuResourceVersion exports[] = {{fixture.Destination, 2}};
            CancelAfter cancel{ .Remaining = allowedPolls };
            CpuPlan plan{ .Passes = passes, .Exports = exports, .JobSystemOrNull = &jobs };
            plan.Cancellation = { .IsRequestedOrNull = CancelAfter::IsRequested, .ContextOrNull = &cancel };
            REQUIRE(fixture.Executor.Execute(fixture.Store, plan, fixture.Report) == CpuGraphStatus::Cancelled);
            CHECK(fixture.Report.RangeCount <= allowedPolls);
            CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 2);
            CHECK(fixture.Store.GetLatestVersion(fixture.Destination) == 0);
            // The same plan runs again on the same executor and store.
            plan.Cancellation = {};
            REQUIRE(fixture.Executor.Execute(fixture.Store, plan, fixture.Report) == CpuGraphStatus::Success);
            CHECK(ReadVersion<uint32>(fixture.Store, exports[0], GridFixture::ELEMENT_COUNT)[9] ==
                  fixture.SourceValues[9] * 6);
        }
    }
}

namespace
{
/// Fails the allocation with index FailedIndex.
struct FailingDomain final
{
    uint32 AllocationIndex = 0;
    uint32 FailedIndex = 0xFFFFFFFF;

    static void* Allocate(void* context, usize byteCount, usize alignment) noexcept
    {
        FailingDomain& self = *static_cast<FailingDomain*>(context);
        return self.AllocationIndex++ == self.FailedIndex
                   ? nullptr
                   : ludus::foundation::GetSystemAllocationDomain().TryAllocate(byteCount, alignment);
    }
    static void Free(void* /*context*/, void* allocation, usize byteCount, usize alignment) noexcept
    {
        ludus::foundation::GetSystemAllocationDomain().Free(allocation, byteCount, alignment);
    }
};
} // namespace

TEST_CASE("Every allocation failure rolls the plan back", "[render-graph-cpu][executor][allocation]")
{
    uint32 failureCount = 0;
    for (uint32 failedOffset = 0;; ++failedOffset)
    {
        CAPTURE(failedOffset);
        FailingDomain failing;
        const AllocationDomain domain(&failing, FailingDomain::Allocate, FailingDomain::Free);
        GridFixture fixture(domain);
        const CpuResource final = MakeBuffer(fixture.Store, GridFixture::ELEMENT_COUNT * sizeof(uint32));
        const CpuPassBinding produce[] = {Read(fixture.Constants),
                                          Read(fixture.Source),
                                          Update(fixture.Destination, 0, 1)};
        const CpuPassBinding update[] = {Read(fixture.Constants),
                                         Read(fixture.Source),
                                         Update(fixture.Destination, 1, 2)};
        const CpuPassBinding readOld[] = {Read(fixture.Constants),
                                          { .Resource = fixture.Destination, .ReadVersion = 1 },
                                          Update(final, 0, 1)};
        const CpuPass passes[] = {fixture.MakeScalePass(produce),
                                  fixture.MakeScalePass(update),
                                  fixture.MakeScalePass(readOld)};
        const CpuResourceVersion exports[] = {{fixture.Destination, 2}, {final, 1}};
        failing.FailedIndex = failing.AllocationIndex + failedOffset;
        const CpuGraphStatus status =
            fixture.Executor.Execute(fixture.Store, { .Passes = passes, .Exports = exports }, fixture.Report);
        if (status == CpuGraphStatus::Success)
        {
            break;
        }
        ++failureCount;
        REQUIRE(status == CpuGraphStatus::OutOfMemory);
        CHECK(fixture.Report.FailedPass == failedOffset);
        CHECK(fixture.Report.FailedBinding == 2);
        CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 2);
        CHECK(fixture.Store.GetSnapshot().LiveBackingCount == 2);
        CHECK(AreEqual(ReadVersion<uint32>(fixture.Store, fixture.Source, GridFixture::ELEMENT_COUNT),
                       fixture.SourceValues) == true);
        CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = passes, .Exports = exports }, fixture.Report) ==
              CpuGraphStatus::Success);
    }
    CHECK(failureCount == 3);
}

namespace
{
std::atomic<uint32> gActiveInvocations{0};

/// Marks its whole range as active and yields inside it, so an early release would overlap a running invocation.
void RunSlowCopy(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    struct Globals final
    {
        BufferSlot<const uint32> Source;
        BufferSlot<uint32> Destination;
    };
    gActiveInvocations.fetch_add(1);
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const Globals& bound = *static_cast<const Globals*>(globals);
    for (uint32 x = groups.Start[0]; x < groups.End[0]; ++x)
    {
        ludus::foundation::threading::YieldThread();
        bound.Destination.Data[x] = bound.Source.Data[x] + 1;
    }
    gActiveInvocations.fetch_sub(1);
}

/// Counts frees, and frees that happened while a kernel was running.
struct FreeObserver final
{
    uint32 FreeCount = 0;
    uint32 EarlyFreeCount = 0;

    static void* Allocate(void* /*context*/, usize byteCount, usize alignment) noexcept
    {
        return ludus::foundation::GetSystemAllocationDomain().TryAllocate(byteCount, alignment);
    }
    // AllocationDomain fixes this callback signature.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    static void Free(void* context, void* allocation, usize byteCount, usize alignment) noexcept
    {
        FreeObserver& self = *static_cast<FreeObserver*>(context);
        ++self.FreeCount;
        self.EarlyFreeCount += gActiveInvocations.load() == 0 ? 0 : 1;
        ludus::foundation::GetSystemAllocationDomain().Free(allocation, byteCount, alignment);
    }
};
} // namespace

TEST_CASE("Storage outlives the last completed use on every worker", "[render-graph-cpu][executor][lifetime]")
{
    constexpr uint32 PASS_COUNT = 12;
    constexpr uint32 ELEMENT_COUNT = 512;
    LayoutWriter writer;
    writer.AddBuffer("source", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, sizeof(uint32))
        .AddBuffer("destination", CpuParameterKind::StructuredBuffer, CpuResourceAccess::ReadWrite, sizeof(uint32));
    const CpuKernel kernel = writer.MakeKernel(RunSlowCopy);
    FreeObserver observer;
    const AllocationDomain domain(&observer, FreeObserver::Allocate, FreeObserver::Free);
    JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 7 }) == JobStatus::Ok);
    CpuResourceStore store;
    CpuGraphExecutor executor;
    REQUIRE(store.Initialize({ .MaxRetainedBytes = 0 }, domain) == CpuGraphStatus::Success);
    REQUIRE(executor.Initialize({ .GroupsPerRange = 8 }) == CpuGraphStatus::Success);
    const Array<uint32> values = MakeValues(ELEMENT_COUNT);
    // Two resources alternate, so each pass reads the only remaining use of the previous pass's output.
    const CpuResourceVersion initial = WriteBuffer(store, values);
    const CpuResource resources[] = {initial.Resource, MakeBuffer(store, ELEMENT_COUNT * sizeof(uint32))};
    CpuPassBinding bindings[PASS_COUNT][2];
    CpuPass passes[PASS_COUNT];
    for (uint32 index = 0; index < PASS_COUNT; ++index)
    {
        const uint32 sourceVersion = index / 2 + 1;
        bindings[index][0] = { .Resource = resources[index % 2], .ReadVersion = sourceVersion };
        bindings[index][1] =
        {
            .Resource = resources[(index + 1) % 2],
            .WriteVersion = index % 2 == 0 ? sourceVersion : sourceVersion + 1,
        };
        passes[index] = MakePass(kernel, bindings[index], {ELEMENT_COUNT});
    }
    const CpuResourceVersion exports[] = {{resources[0], PASS_COUNT / 2 + 1}};
    CpuExecutionReport report;
    REQUIRE(executor.Execute(store, { .Passes = passes, .Exports = exports, .JobSystemOrNull = &jobs }, report) ==
            CpuGraphStatus::Success);
    CHECK(observer.EarlyFreeCount == 0);
    // Every intermediate version was freed, and at most the caller's version, one source and one output were live.
    CHECK(observer.FreeCount == PASS_COUNT - 1);
    CHECK(store.GetSnapshot().PeakLiveBytes == usize{3} * ELEMENT_COUNT * sizeof(uint32));
    const Array<uint32> output = ReadVersion<uint32>(store, exports[0], ELEMENT_COUNT);
    CHECK(output[ELEMENT_COUNT - 1] == values[ELEMENT_COUNT - 1] + PASS_COUNT);
}

TEST_CASE("The executor reports its own limits and an unavailable job system", "[render-graph-cpu][executor]")
{
    GridFixture fixture;
    const CpuPassBinding bindings[] = {Read(fixture.Constants),
                                       Read(fixture.Source),
                                       Update(fixture.Destination, 0, 1)};
    const CpuPass pass = fixture.MakeScalePass(bindings);
    CpuGraphExecutor executor;
    CHECK(executor.Execute(fixture.Store, {}, fixture.Report) == CpuGraphStatus::NotInitialized);
    CHECK(executor.Initialize({ .MaxPasses = 0 }) == CpuGraphStatus::InvalidArgument);
    CHECK(executor.Initialize({ .GroupsPerRange = 0 }) == CpuGraphStatus::InvalidArgument);
    REQUIRE(executor.Initialize({ .MaxPasses = 1 }) == CpuGraphStatus::Success);
    CHECK(executor.Initialize() == CpuGraphStatus::AlreadyInitialized);
    const CpuPass two[] = {pass, pass};
    CHECK(executor.Execute(fixture.Store, { .Passes = two }, fixture.Report) == CpuGraphStatus::BudgetExceeded);
    CpuResourceStore emptyStore;
    CHECK(executor.Execute(emptyStore, {}, fixture.Report) == CpuGraphStatus::NotInitialized);
    CHECK(executor.Execute(fixture.Store,
                           {
                               .Passes = {nullptr, 1},
                           },
                           fixture.Report) == CpuGraphStatus::InvalidArgument);
    CHECK(executor.Execute(fixture.Store, {}, fixture.Report) == CpuGraphStatus::Success);

    JobSystem uninitialized;
    CHECK(executor.Execute(fixture.Store,
                           {
                               .Passes = {&pass, 1},
                               .JobSystemOrNull = &uninitialized,
                           },
                           fixture.Report) == CpuGraphStatus::JobSystemUnavailable);
    CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 2);

    // Nesting in a job would wait for the calling job itself.
    struct NestedCall final
    {
        CpuGraphExecutor& Executor;
        GridFixture& Fixture;
        const CpuPass& Pass;
        JobSystem& Jobs;
        CpuGraphStatus Status = CpuGraphStatus::Success;
    };
    JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 1 }) == JobStatus::Ok);
    NestedCall nested{executor, fixture, pass, jobs};
    JobGraph graph;
    JobHandle handle;
    REQUIRE(graph.Initialize({ .MaxJobs = 1, .MaxDependencies = 0 }) == JobStatus::Ok);
    REQUIRE(graph.Add(
                [](void* context) noexcept {
                    NestedCall& call = *static_cast<NestedCall*>(context);
                    call.Status = call.Executor.Execute(call.Fixture.Store,
                                                        { .Passes = {&call.Pass, 1}, .JobSystemOrNull = &call.Jobs },
                                                        call.Fixture.Report);
                    return JobOutcome::Succeeded;
                },
                &nested,
                handle) == JobStatus::Ok);
    REQUIRE(graph.Seal() == JobStatus::Ok);
    REQUIRE(jobs.Submit(graph) == JobStatus::Ok);
    JobOutcome outcome = JobOutcome::Pending;
    REQUIRE(jobs.Wait(outcome, false) == JobStatus::Ok);
    CHECK(nested.Status == CpuGraphStatus::JobSystemUnavailable);
    CHECK(fixture.Store.GetSnapshot().LiveVersionCount == 2);
}

TEST_CASE("Version capacity is checked before the first kernel", "[render-graph-cpu][executor][validation]")
{
    const CpuKernel kernel = MakeCountKernel();
    CpuResourceStore store;
    CpuGraphExecutor executor;
    REQUIRE(store.Initialize({ .MaxResources = 1, .MaxVersions = 2 }) == CpuGraphStatus::Success);
    REQUIRE(executor.Initialize() == CpuGraphStatus::Success);
    const CpuResource counters = MakeBuffer(store, 16);
    const CpuPassBinding bindings[] = {Update(counters, 0, 1), Update(counters, 1, 2), Update(counters, 2, 3)};
    CpuPass passes[3];
    for (uint32 index = 0; index < 3; ++index)
    {
        passes[index] = MakePass(kernel, {bindings + index, 1}, {1});
    }
    CpuExecutionReport report;
    CHECK(executor.Execute(store, { .Passes = passes }, report) == CpuGraphStatus::BudgetExceeded);
    CHECK(report.FailedPass == 2);
    CHECK(report.RangeCount == 0);
    CHECK(executor.Execute(store, { .Passes = {passes, 2} }, report) == CpuGraphStatus::Success);
}

TEST_CASE("CPU resolve converts exactly and cancellation at the final joined pass publishes nothing")
{
    CpuResourceStore store;
    CpuGraphExecutor executor;
    REQUIRE(store.Initialize({}) == CpuGraphStatus::Success);
    REQUIRE(executor.Initialize() == CpuGraphStatus::Success);
    Array<float32> values;
    for (const float32 value : {0.5F, 0.0F, 1.0F, 42.0F})
    {
        REQUIRE(values.TryAdd(value) == true);
    }
    const CpuResourceVersion source = WriteBuffer(store, values);
    for (const CpuTextureFormat format :
         {CpuTextureFormat::Rgba8Unorm, CpuTextureFormat::Rgba16Float, CpuTextureFormat::Rgba32Float})
    {
        CAPTURE(format);
        CpuResource destination;
        REQUIRE(store.CreateTexture({format, 1, 1}, destination) == CpuGraphStatus::Success);
        const CpuColorResolve resolve{source, {destination, 1}};
        const CpuPass pass{ .ResolveOrNull = &resolve };
        bool hasJoined = false;
        CpuPlan plan
        {
            .Passes = {&pass, 1},
            .Exports = {&resolve.Destination, 1},
            .Cancellation = {[](void* context) noexcept { return *static_cast<const bool*>(context); }, &hasJoined},
            .Progress = {[](void* context, const CpuExecutionReport& current, uint32 total) noexcept {
                             *static_cast<bool*>(context) = current.CompletedPassCount == 1 && total == 1;
                         },
                         &hasJoined},
        };
        CpuExecutionReport report;
        REQUIRE(executor.Validate(store, plan, report) == CpuGraphStatus::Success);
        CHECK(hasJoined == false);
        CHECK(store.GetLatestVersion(destination) == CPU_NO_VERSION);
        REQUIRE(executor.Execute(store, plan, report) == CpuGraphStatus::Cancelled);
        CHECK(hasJoined == true);
        CHECK(report.CompletedPassCount == 1);
        CHECK(store.GetLatestVersion(destination) == CPU_NO_VERSION);
        plan.Cancellation = {};
        REQUIRE(executor.Execute(store, plan, report) == CpuGraphStatus::Success);
        if (format == CpuTextureFormat::Rgba8Unorm)
        {
            const Array<uint8> pixel = ReadVersion<uint8>(store, resolve.Destination, 4);
            CHECK(pixel[0] == 128);
            CHECK(pixel[1] == 0);
            CHECK(pixel[2] == 255);
            CHECK(pixel[3] == 255);
        }
        else if (format == CpuTextureFormat::Rgba16Float)
        {
            const Array<ludus::foundation::uint16> pixel =
                ReadVersion<ludus::foundation::uint16>(store, resolve.Destination, 4);
            CHECK(pixel[0] == 0x3800);
            CHECK(pixel[1] == 0);
            CHECK(pixel[2] == 0x3c00);
            CHECK(pixel[3] == 0x3c00);
        }
        else
        {
            const Array<float32> pixel = ReadVersion<float32>(store, resolve.Destination, 4);
            CHECK(pixel[0] == 0.5F);
            CHECK(pixel[1] == 0);
            CHECK(pixel[2] == 1);
            CHECK(pixel[3] == 1);
        }
        REQUIRE(store.Release(resolve.Destination) == CpuGraphStatus::Success);
        CHECK(store.GetSnapshot().LiveVersionCount == 1);
    }
}
