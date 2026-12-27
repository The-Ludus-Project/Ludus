// Runs kernels that slangc compiled through the CPU builder (build_kernels.py). CTest builds them first and names their
// directory in LUDUS_CPU_KERNEL_DIRECTORY.
#include "kernel_fixture.hpp"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <catch2/generators/catch_generators.hpp>

#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
using ludus::foundation::threading::JobStatus;
using ludus::foundation::threading::JobSystem;
namespace math = ludus::foundation::math;

constexpr uint32 WORKER_COUNTS[] = {0, 1, 7};
#if defined(__APPLE__)
constexpr const char* LIBRARY_NAME = "stage.dylib";
#else
constexpr const char* LIBRARY_NAME = "stage.so";
#endif

/// One output directory of build_kernels.py and its exported entry function.
struct CompiledProgram final
{
    const char* Name;
    const char* Entry = "rgEntry";
};

/// Loads one compiled kernel and unloads it after the last use.
class LoadedKernel final
{
public:
    CpuKernel Kernel;

    explicit LoadedKernel(const CompiledProgram& program)
    {
        const char* directoryOrNull = std::getenv("LUDUS_CPU_KERNEL_DIRECTORY");
        REQUIRE(directoryOrNull != nullptr);
        char path[1024] = {};
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/layout.bin", directoryOrNull, program.Name) <
                static_cast<int>(sizeof(path)));
        std::FILE* fileOrNull = std::fopen(path, "rb");
        REQUIRE(fileOrNull != nullptr);
        uint8 layout[8192] = {};
        const usize layoutBytes = std::fread(layout, 1, sizeof(layout), fileOrNull);
        REQUIRE(std::fclose(fileOrNull) == 0);
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/%s", directoryOrNull, program.Name, LIBRARY_NAME) <
                static_cast<int>(sizeof(path)));
        mLibraryOrNull = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        REQUIRE(mLibraryOrNull != nullptr);
        CpuKernelEntryPoints entryPoints;
        entryPoints.MainOrNull = reinterpret_cast<CpuKernelFunction>(dlsym(mLibraryOrNull, program.Entry));
        entryPoints.TakeAccessFailuresOrNull =
            reinterpret_cast<CpuKernelFailureFunction>(dlsym(mLibraryOrNull, CPU_KERNEL_FAILURE_SYMBOL));
        REQUIRE(Kernel.Prepare({layout, layoutBytes}, entryPoints) == CpuGraphStatus::Success);
    }
    LoadedKernel(const LoadedKernel&) = delete;
    LoadedKernel& operator=(const LoadedKernel&) = delete;
    LoadedKernel(LoadedKernel&&) = delete;
    LoadedKernel& operator=(LoadedKernel&&) = delete;
    ~LoadedKernel()
    {
        if (mLibraryOrNull != nullptr)
        {
            dlclose(mLibraryOrNull);
        }
    }

    /// Place a binding at its reflected position, so a test does not depend on declaration order.
    void Bind(CpuPassBinding (&outBindings)[MAX_CPU_BINDINGS], const char* name, const CpuPassBinding& binding) const
    {
        uint32 index = 0;
        REQUIRE(Kernel.FindParameter(name, index) == true);
        outBindings[index] = binding;
    }

    [[nodiscard]] CpuPass MakePass(const CpuPassBinding (&bindings)[MAX_CPU_BINDINGS], const GroupExtent& groups) const
    {
        return tests::MakePass(Kernel, {bindings, Kernel.GetParameters().GetSize()}, groups);
    }

private:
    void* mLibraryOrNull = nullptr;
};

struct Harness final
{
    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    JobSystem Jobs;
    JobSystem* JobSystemOrNull = nullptr;
    CpuExecutionReport Report;

    /// Unused storage is freed at once, so a sanitizer build detects a use after the last lease.
    explicit Harness(uint32 workerCount)
    {
        REQUIRE(Store.Initialize({ .MaxRetainedBytes = 0 }) == CpuGraphStatus::Success);
        REQUIRE(Executor.Initialize({ .GroupsPerRange = 3 }) == CpuGraphStatus::Success);
        if (workerCount != 0)
        {
            REQUIRE(Jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
            JobSystemOrNull = &Jobs;
        }
    }

    [[nodiscard]] CpuGraphStatus Run(BorrowedView<const CpuPass> passes, BorrowedView<const CpuResourceVersion> exports)
    {
        return Executor.Execute(Store,
                                { .Passes = passes, .Exports = exports, .JobSystemOrNull = JobSystemOrNull },
                                Report);
    }
};

[[nodiscard]] CpuPassBinding Read(CpuResourceVersion version)
{
    return { .Resource = version.Resource, .ReadVersion = version.Version };
}

[[nodiscard]] Array<uint32> MakeWords(BorrowedView<const uint32> words)
{
    Array<uint32> values;
    for (const uint32 word : words)
    {
        REQUIRE(values.TryAdd(word) == true);
    }
    return values;
}
} // namespace

TEST_CASE("A compiled kernel handles partial groups and ordered passes", "[render-graph-cpu][compiled]")
{
    constexpr uint32 WIDTH = 37;
    constexpr uint32 HEIGHT = 11;
    constexpr uint32 VALUE_COUNT = WIDTH * HEIGHT * 4;
    const LoadedKernel shade({"shade_rows"});
    CHECK(shade.Kernel.GetHeader().GroupSize[0] == 4);
    CHECK(shade.Kernel.GetHeader().GroupSize[1] == 2);
    Array<float32> colors;
    for (uint32 index = 0; index < VALUE_COUNT; ++index)
    {
        REQUIRE(colors.TryAdd(static_cast<float32>(index % 97) * 0.125F) == true);
    }
    struct Settings final
    {
        uint32 Extent[2];
        float32 Gain;
        uint32 Frame;
    };
    Array<float32> reference;
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        CpuResourceVersion settings[2];
        for (uint32 frame = 0; frame < 2; ++frame)
        {
            Array<Settings> values;
            REQUIRE(values.TryAdd({ .Extent = {WIDTH, HEIGHT}, .Gain = 0.5F, .Frame = frame }) == true);
            settings[frame] = WriteBuffer(harness.Store, values);
        }
        const CpuResourceVersion source = WriteBuffer(harness.Store, colors);
        const CpuResource result = MakeBuffer(harness.Store, VALUE_COUNT * sizeof(float32));
        CpuPassBinding bindings[2][MAX_CPU_BINDINGS];
        CpuPass passes[2];
        for (uint32 frame = 0; frame < 2; ++frame)
        {
            shade.Bind(bindings[frame], "settings", Read(settings[frame]));
            shade.Bind(bindings[frame], "sourceColors", Read(source));
            shade.Bind(bindings[frame],
                       "resultColors",
                       { .Resource = result, .ReadVersion = frame, .WriteVersion = frame + 1 });
            passes[frame] = shade.MakePass(bindings[frame], {10, 6});
        }
        const CpuResourceVersion exports[] = {{result, 2}};
        REQUIRE(harness.Run(passes, exports) == CpuGraphStatus::Success);
        const Array<float32> output = ReadVersion<float32>(harness.Store, exports[0], VALUE_COUNT);
        if (workerCount == 0)
        {
            reference = ReadVersion<float32>(harness.Store, exports[0], VALUE_COUNT);
            // The last pixel lies in a partial group on both axes.
            const uint32 last = VALUE_COUNT - 4;
            const float32 shaded = math::Sqrt(colors[last]) * 0.5F;
            CHECK(math::NearlyEqual(output[last], shaded + shaded + 1.0F, 1.0e-5F, 0.0F) == true);
            CHECK(
                math::NearlyEqual(output[last + 1], math::Sqrt(colors[last + 1]) + 2.0F * (WIDTH - 1), 1.0e-4F, 0.0F) ==
                true);
        }
        CHECK(AreEqual(output, reference) == true);
    }
}

TEST_CASE("Compiled groups keep scratch and live lanes across repeated barriers", "[render-graph-cpu][compiled][race]")
{
    constexpr uint32 GROUP_COUNT = 126;
    constexpr uint32 LANES = 8;
    constexpr uint32 ACTIVE = 1003;
    constexpr uint32 COUNT = GROUP_COUNT * LANES;
    const LoadedKernel reduce({"reduce_groups"});
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        const CpuResource totals = MakeBuffer(harness.Store, GROUP_COUNT * sizeof(uint32));
        const CpuResource values = MakeBuffer(harness.Store, COUNT * sizeof(uint32));
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        reduce.Bind(bindings, "totals", { .Resource = totals, .WriteVersion = 1 });
        reduce.Bind(bindings, "values", { .Resource = values, .WriteVersion = 1 });
        const CpuPass pass = reduce.MakePass(bindings, {GROUP_COUNT});
        const CpuResourceVersion exports[] = {{totals, 1}, {values, 1}};
        REQUIRE(harness.Run({&pass, 1}, exports) == CpuGraphStatus::Success);
        const Array<uint32> sums = ReadVersion<uint32>(harness.Store, exports[0], GROUP_COUNT);
        const Array<uint32> exchanged = ReadVersion<uint32>(harness.Store, exports[1], COUNT);
        for (uint32 group = 0; group < GROUP_COUNT; ++group)
        {
            const uint32 begin = group * LANES;
            const uint32 end = begin + LANES < ACTIVE ? begin + LANES : ACTIVE;
            const uint32 count = end - begin;
            CHECK(sums[group] == count * (begin + 1 + end) / 2 + end + count);
        }
        for (uint32 index = 0; index < COUNT; ++index)
        {
            const uint32 neighbor = index ^ 1U;
            CHECK(exchanged[index] == (neighbor < ACTIVE ? neighbor + 1 : 0) + (index < ACTIVE ? 2 * (index + 1) : 0));
        }
    }
}

TEST_CASE("A lane leaving a compiled group early fails without publication", "[render-graph-cpu][compiled]")
{
    const LoadedKernel divergent({"divergent_group"});
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        Harness harness(workerCount);
        const CpuResource result = MakeBuffer(harness.Store, 4 * sizeof(uint32));
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        divergent.Bind(bindings, "resultWords", { .Resource = result, .WriteVersion = 1 });
        const CpuPass pass = divergent.MakePass(bindings, {1});
        const CpuResourceVersion exports[] = {{result, 1}};
        CHECK(harness.Run({&pass, 1}, exports) == CpuGraphStatus::AccessViolation);
        CHECK(harness.Report.AccessFailureCount == 1);
        CHECK(harness.Store.GetLatestVersion(result) == 0);
    }
}

TEST_CASE("Compiled atomics on every storage form lose no update", "[render-graph-cpu][compiled][race]")
{
    constexpr uint32 GROUP_COUNT = 3000;
    constexpr uint32 INVOCATION_COUNT = GROUP_COUNT * 8;
    const LoadedKernel count({"count_atomics"});
    uint32 expectedSums[4] = {};
    uint32 expectedXor = 0;
    for (uint32 index = 0; index < INVOCATION_COUNT; ++index)
    {
        expectedSums[index % 4] += index;
        expectedXor ^= index;
    }
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        const uint32 initial[] = {0xFFFFFFFF, 0, 0};
        const CpuResourceVersion extrema = WriteBuffer(harness.Store, MakeWords(initial));
        const CpuResource counters = MakeBuffer(harness.Store, 16);
        const CpuResource tickets = MakeBuffer(harness.Store, 4);
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        count.Bind(bindings, "rawCounters", { .Resource = counters, .WriteVersion = 1 });
        count.Bind(bindings, "extrema", { .Resource = extrema.Resource, .ReadVersion = 1, .WriteVersion = 2 });
        count.Bind(bindings, "tickets", { .Resource = tickets, .WriteVersion = 1 });
        const CpuPass pass = count.MakePass(bindings, {GROUP_COUNT});
        const CpuResourceVersion exports[] = {{counters, 1}, {extrema.Resource, 2}, {tickets, 1}};
        REQUIRE(harness.Run({&pass, 1}, exports) == CpuGraphStatus::Success);
        CHECK(AreEqual(ReadVersion<uint32>(harness.Store, exports[0], 4), MakeWords(expectedSums)) == true);
        const Array<uint32> bounds = ReadVersion<uint32>(harness.Store, exports[1], 3);
        CHECK(bounds[0] == 5);
        CHECK(bounds[1] == (INVOCATION_COUNT - 1) * 3);
        CHECK(bounds[2] == expectedXor);
        CHECK(ReadVersion<uint32>(harness.Store, exports[2], 1)[0] == INVOCATION_COUNT);
    }
}

TEST_CASE("A compiled kernel samples, loads depth and writes a storage texture", "[render-graph-cpu][compiled]")
{
    const LoadedKernel resample({"resample_image"});
    const float32 color[] = {0, 0, 0, 1, 1, 0, 0, 1};
    const float32 depth[] = {0, 0.25F, 0.5F, 1};
    Array<uint8> reference;
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        CpuResource colorTexture;
        CpuResource depthTexture;
        CpuResource resultTexture;
        REQUIRE(harness.Store.CreateTexture({ .Format = CpuTextureFormat::Rgba32Float, .Width = 2, .Height = 1 },
                                            colorTexture) == CpuGraphStatus::Success);
        REQUIRE(harness.Store.CreateTexture({ .Format = CpuTextureFormat::Depth32Float, .Width = 4, .Height = 1 },
                                            depthTexture) == CpuGraphStatus::Success);
        REQUIRE(harness.Store.CreateTexture({ .Width = 4, .Height = 1 }, resultTexture) == CpuGraphStatus::Success);
        CpuResourceVersion colorVersion;
        CpuResourceVersion depthVersion;
        REQUIRE(harness.Store.Write(colorTexture,
                                    {reinterpret_cast<const uint8*>(color), sizeof(color)},
                                    colorVersion) == CpuGraphStatus::Success);
        REQUIRE(harness.Store.Write(depthTexture,
                                    {reinterpret_cast<const uint8*>(depth), sizeof(depth)},
                                    depthVersion) == CpuGraphStatus::Success);
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        resample.Bind(bindings, "sourceImage", Read(colorVersion));
        resample.Bind(bindings, "sourceDepth", Read(depthVersion));
        resample.Bind(bindings, "linearClamp", { .Sampler = { .Filter = CpuSamplerFilter::Linear } });
        resample.Bind(bindings, "resultImage", { .Resource = resultTexture, .WriteVersion = 1 });
        const CpuPass pass = resample.MakePass(bindings, {2});
        const CpuResourceVersion exports[] = {{resultTexture, 1}};
        REQUIRE(harness.Run({&pass, 1}, exports) == CpuGraphStatus::Success);
        const Array<uint8> output = ReadVersion<uint8>(harness.Store, exports[0], 16);
        if (workerCount == 0)
        {
            reference = ReadVersion<uint8>(harness.Store, exports[0], 16);
            // Red ramps 0, 1/4, 3/4, 1 between the two source texel centers; alpha is the depth.
            CHECK(output[0] == 0);
            CHECK(output[4] == 64);
            CHECK(output[8] == 191);
            CHECK(output[12] == 255);
            CHECK(output[7] == 64);
            CHECK(output[11] == 128);
        }
        CHECK(AreEqual(output, reference) == true);
    }
}

TEST_CASE("Compiled bounds checks fail the plan instead of reading past a buffer", "[render-graph-cpu][compiled]")
{
    const bool isRaw = GENERATE(false, true);
    const LoadedKernel overrun({isRaw == true ? "overrun_raw_buffer" : "overrun_buffer"});
    // Only element 9, in group 2, indexes outside: one past the structured buffer, or a misaligned raw offset.
    uint32 words[16] = {};
    words[9] = isRaw == true ? 2 : 16;
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(isRaw, workerCount);
        Harness harness(workerCount);
        const CpuResourceVersion source = WriteBuffer(harness.Store, MakeWords(words));
        const CpuResource result = MakeBuffer(harness.Store, 64);
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        overrun.Bind(bindings, "sourceWords", Read(source));
        overrun.Bind(bindings, "resultWords", { .Resource = result, .WriteVersion = 1 });
        const CpuPass pass = overrun.MakePass(bindings, {4});
        const CpuResourceVersion exports[] = {{result, 1}};
        CHECK(harness.Run({&pass, 1}, exports) == CpuGraphStatus::AccessViolation);
        CHECK(harness.Report.AccessFailureCount == 1);
        CHECK(harness.Report.FailedGroups.Start[0] == 0);
        CHECK(harness.Store.GetLatestVersion(result) == 0);
        // Five groups also write past the result.
        const CpuPass tooWide = overrun.MakePass(bindings, {5});
        CHECK(harness.Run({&tooWide, 1}, exports) == CpuGraphStatus::AccessViolation);
    }
}

TEST_CASE("A program from the complete CPU package builder runs", "[render-graph-cpu][compiled][package]")
{
    const LoadedKernel color({"package_color", "EvaluateStage"});
    struct Varying final
    {
        float32 PositionClip[4];
        float32 Color[4];
    };
    Harness harness(3);
    Array<Varying> varyings;
    REQUIRE(varyings.TryResize(50) == true);
    Array<float32> material;
    for (const float32 value : {0.25F, 0.5F, 1.0F, 2.0F})
    {
        REQUIRE(material.TryAdd(value) == true);
    }
    const CpuResourceVersion input = WriteBuffer(harness.Store, varyings);
    const CpuResourceVersion constants = WriteBuffer(harness.Store, material);
    const CpuResource result = MakeBuffer(harness.Store, usize{50} * 16);
    CpuPassBinding bindings[MAX_CPU_BINDINGS];
    color.Bind(bindings, "material", Read(constants));
    color.Bind(bindings, "inputValues", Read(input));
    color.Bind(bindings, "outputValues", { .Resource = result, .WriteVersion = 1 });
    const CpuPass pass = color.MakePass(bindings, {50});
    const CpuResourceVersion exports[] = {{result, 1}};
    REQUIRE(harness.Run({&pass, 1}, exports) == CpuGraphStatus::Success);
    const Array<float32> output = ReadVersion<float32>(harness.Store, exports[0], 200);
    uint32 mismatchCount = 0;
    for (uint32 index = 0; index < 50; ++index)
    {
        const bool isExpected = output[usize{index} * 4] == 0.5F && output[usize{index} * 4 + 1] == 1.0F &&
                                output[usize{index} * 4 + 2] == 2.0F && output[usize{index} * 4 + 3] == 1.0F;
        mismatchCount += isExpected == true ? 0 : 1;
    }
    CHECK(mismatchCount == 0);
}
