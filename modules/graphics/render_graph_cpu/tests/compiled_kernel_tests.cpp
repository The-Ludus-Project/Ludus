// Runs kernels that slangc compiled through the CPU builder (build_kernels.py). CTest builds them first and names their
// directory in LUDUS_CPU_KERNEL_DIRECTORY.
#include "compiled_kernel.hpp"
#include "kernel_fixture.hpp"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
namespace math = ludus::foundation::math;

constexpr uint32 WORKER_COUNTS[] = {0, 1, 7};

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

TEST_CASE("Authored stages from the complete CPU package builder rasterize", "[render-graph-cpu][compiled][package]")
{
    constexpr uint32 EXTENT = 80;
    const LoadedKernel vertex({"bound_Geometry", "EvaluateStage"});
    const LoadedKernel color({"bound_Color", "EvaluateStage"});
    const LoadedKernel masked({"masked_Color", "EvaluateStage"});
    const LoadedKernel guarded({"guarded_Color", "EvaluateStage"});
    const LoadedKernel unguarded({"unguarded_Color", "EvaluateStage"});
    const LoadedKernel resample({"resample_image"});
    CHECK(vertex.Kernel.GetHeader().Stage == CpuStage::Vertex);
    CHECK(color.Kernel.GetHeader().Stage == CpuStage::Fragment);
    // PositionMesh, then the rows of a clip transform with W 2, and a color whose red runs from 0 to 1.
    struct Vertex final
    {
        float32 PositionMesh[3];
        float32 Color[4];
    };
    Array<Vertex> vertices;
    for (const Vertex& corner : {Vertex{{-1, 1, 0.5F}, {0, 0.25F, 0.5F, 1}},
                                 Vertex{{-1, -1, 0.5F}, {0, 0.25F, 0.5F, 1}},
                                 Vertex{{1, -1, 0.5F}, {1, 0.25F, 0.5F, 1}},
                                 Vertex{{1, 1, 0.5F}, {1, 0.25F, 0.5F, 1}}})
    {
        REQUIRE(vertices.TryAdd(corner) == true);
    }
    const uint32 indexValues[] = {0, 1, 2, 0, 2, 3};
    Array<float32> rows;
    for (const float32 value :
         {2.0F, 0.0F, 0.0F, 0.0F, 0.0F, 2.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 2.0F})
    {
        REQUIRE(rows.TryAdd(value) == true);
    }
    Array<float32> material;
    for (const float32 value : {0.25F, 0.5F, 1.0F, 0.5F})
    {
        REQUIRE(material.TryAdd(value) == true);
    }
    const CpuVertexAttribute attributes[] = {{ .Location = 0, .Stream = 0, .ByteOffset = 0, .ComponentCount = 3 },
                                             { .Location = 1, .Stream = 1, .ByteOffset = 0, .ComponentCount = 4 },
                                             { .Location = 2, .Stream = 1, .ByteOffset = 16, .ComponentCount = 4 },
                                             { .Location = 3, .Stream = 1, .ByteOffset = 32, .ComponentCount = 4 },
                                             { .Location = 4, .Stream = 1, .ByteOffset = 48, .ComponentCount = 4 },
                                             { .Location = 5, .Stream = 0, .ByteOffset = 12, .ComponentCount = 4 }};
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        const CpuResourceVersion vertexBuffer = WriteBuffer(harness.Store, vertices);
        const CpuResourceVersion rowBuffer = WriteBuffer(harness.Store, rows);
        const CpuResourceVersion indexBuffer = WriteBuffer(harness.Store, MakeWords(indexValues));
        const CpuPassBinding constants[] = {Read(WriteBuffer(harness.Store, material))};
        const CpuVertexStream streams[] = {
            { .Resource = vertexBuffer.Resource, .ReadVersion = 1, .Stride = sizeof(Vertex) },
            { .Resource = rowBuffer.Resource, .ReadVersion = 1, .Stride = 64, .IsPerInstance = true }};
        CpuColorAttachment target;
        CpuRasterPass raster;
        CpuResource result;
        REQUIRE(harness.Store.CreateTexture({ .Width = EXTENT, .Height = EXTENT }, target.Resource) ==
                CpuGraphStatus::Success);
        REQUIRE(
            harness.Store.CreateTexture({ .Format = CpuTextureFormat::Depth32Float, .Width = EXTENT, .Height = EXTENT },
                                        raster.Depth.Resource) == CpuGraphStatus::Success);
        REQUIRE(harness.Store.CreateTexture({ .Width = EXTENT, .Height = EXTENT }, result) == CpuGraphStatus::Success);
        target.WriteVersion = 1;
        raster.ColorOrNull = &target;
        raster.Depth.WriteVersion = 1;
        raster.Viewport = { .Width = EXTENT, .Height = EXTENT };
        CpuRasterDraw draws[] = {
        {
            .VertexOrNull = &vertex.Kernel,
            .FragmentOrNull = &masked.Kernel,
            .FragmentBindings = constants,
            .Streams = streams,
            .Attributes = attributes,
            .Indices = { .Resource = indexBuffer.Resource, .ReadVersion = 1 },
            .VertexCount = 6,
        }};
        raster.Draws = draws;
        // A compute pass of the same plan reads both attachments.
        CpuPassBinding bindings[MAX_CPU_BINDINGS];
        resample.Bind(bindings, "sourceImage", { .Resource = target.Resource, .ReadVersion = 1 });
        resample.Bind(bindings, "sourceDepth", { .Resource = raster.Depth.Resource, .ReadVersion = 1 });
        resample.Bind(bindings, "linearClamp", {});
        resample.Bind(bindings, "resultImage", { .Resource = result, .WriteVersion = 1 });
        CpuPass passes[2];
        passes[0].RasterOrNull = &raster;
        passes[1] = resample.MakePass(bindings, {EXTENT / 2, EXTENT / 2});
        const CpuResourceVersion exports[] = {{result, 1}};
        REQUIRE(harness.Run(passes, exports) == CpuGraphStatus::Success);
        CHECK(harness.Report.CompletedPassCount == 2);
        CHECK(harness.Report.FragmentCount == uint64{EXTENT} * EXTENT);
        const Array<uint8> output = ReadVersion<uint8>(harness.Store, exports[0], usize{EXTENT} * EXTENT * 4);
        uint32 mismatchCount = 0;
        for (uint32 pixel = 0; pixel < EXTENT * EXTENT; ++pixel)
        {
            // The masked program discards where red exceeds one half: the right half keeps the clear values.
            const bool isKept = pixel % EXTENT < EXTENT / 2;
            const uint8 expected[] = {static_cast<uint8>(isKept == true ? 32 : 0),
                                      static_cast<uint8>(isKept == true ? 64 : 0),
                                      static_cast<uint8>(isKept == true ? 128 : 0),
                                      static_cast<uint8>(isKept == true ? 64 : 255)};
            mismatchCount += std::memcmp(&output[usize{pixel} * 4], expected, sizeof(expected)) == 0 ? 0U : 1U;
        }
        CHECK(mismatchCount == 0);

        // The unmasked program covers every pixel.
        draws[0].FragmentOrNull = &color.Kernel;
        target.WriteVersion = 2;
        raster.Depth.WriteVersion = 2;
        const CpuResourceVersion colorExport[] = {{target.Resource, 2}};
        REQUIRE(harness.Run({passes, 1}, colorExport) == CpuGraphStatus::Success);
        const Array<uint8> colors = ReadVersion<uint8>(harness.Store, colorExport[0], usize{EXTENT} * EXTENT * 4);
        const uint8 expected[] = {32, 64, 128, 255};
        CHECK(std::memcmp(&colors[0], expected, sizeof(expected)) == 0);
        CHECK(std::memcmp(&colors[colors.GetSize() - 4], expected, sizeof(expected)) == 0);

        // A discard that guards a buffer read drops the fragment and does not fail the plan.
        Array<float32> gains;
        REQUIRE(gains.TryAdd(0.5F) == true);
        const CpuPassBinding gainBinding = Read(WriteBuffer(harness.Store, gains));
        const auto bindFragment = [&](const LoadedKernel& kernel, CpuPassBinding(&outBindings)[MAX_CPU_BINDINGS]) {
            kernel.Bind(outBindings, "gains", gainBinding);
            kernel.Bind(outBindings, "material", constants[0]);
            draws[0].FragmentOrNull = &kernel.Kernel;
            draws[0].FragmentBindings = {outBindings, 2};
        };
        CpuPassBinding guardedBindings[MAX_CPU_BINDINGS];
        bindFragment(guarded, guardedBindings);
        target.WriteVersion = 3;
        raster.Depth.WriteVersion = 3;
        const CpuResourceVersion guardedExport[] = {{target.Resource, 3}};
        REQUIRE(harness.Run({passes, 1}, guardedExport) == CpuGraphStatus::Success);
        CHECK(harness.Report.AccessFailureCount == 0);
        const Array<uint8> guardedColors =
            ReadVersion<uint8>(harness.Store, guardedExport[0], usize{EXTENT} * EXTENT * 4);
        uint32 guardedMismatchCount = 0;
        for (uint32 pixel = 0; pixel < EXTENT * EXTENT; ++pixel)
        {
            const bool isKept = pixel % EXTENT < EXTENT / 2;
            const uint8 value[] = {static_cast<uint8>(isKept == true ? 32 : 0),
                                   static_cast<uint8>(isKept == true ? 64 : 0),
                                   static_cast<uint8>(isKept == true ? 128 : 0),
                                   static_cast<uint8>(isKept == true ? 255 : 0)};
            guardedMismatchCount += std::memcmp(&guardedColors[usize{pixel} * 4], value, sizeof(value)) == 0 ? 0U : 1U;
        }
        CHECK(guardedMismatchCount == 0);

        // A discarded fragment does not hide the failure of a later one on the same worker.
        CpuPassBinding unguardedBindings[MAX_CPU_BINDINGS];
        bindFragment(unguarded, unguardedBindings);
        target.WriteVersion = 4;
        raster.Depth.WriteVersion = 4;
        const CpuResourceVersion unguardedExport[] = {{target.Resource, 4}};
        CHECK(harness.Run({passes, 1}, unguardedExport) == CpuGraphStatus::AccessViolation);
        CHECK(harness.Report.AccessFailureCount != 0);
    }
}
