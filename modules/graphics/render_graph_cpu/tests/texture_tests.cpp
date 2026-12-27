#include "../src/internal/shader_abi.hpp"
#include "kernel_fixture.hpp"

#include <ludus/foundation/math/half_float.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;
using ludus::foundation::float64;
using ludus::foundation::int32;
using ludus::foundation::threading::JobStatus;
using ludus::foundation::threading::JobSystem;
using ludus::graphics::render_graph_cpu::internal::ShaderSampler;
using ludus::graphics::render_graph_cpu::internal::ShaderStorageTexture;
using ludus::graphics::render_graph_cpu::internal::ShaderTexture;
using ludus::graphics::render_graph_cpu::internal::ShaderTextureDimensions;

constexpr float64 TOLERANCE = 1.0e-6;

struct Probe final
{
    float32 Location[2];
    float32 Level;
    uint32 Operation;
};

enum ProbeOperation : uint8
{
    PROBE_SAMPLE_LEVEL,
    PROBE_LOAD,
    PROBE_DIMENSIONS,
    PROBE_SAMPLE,
};

struct ProbeGlobals final
{
    ShaderTexture* Image;
    ShaderSampler Sampler;
    BufferSlot<const Probe> Probes;
    BufferSlot<float32[4]> Results;
};

/// Evaluates one texture operation for each probe, through the interface that Slang's generated code calls.
void RunProbe(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const ProbeGlobals& bound = *static_cast<const ProbeGlobals*>(globals);
    for (uint32 index = groups.Start[0]; index < groups.End[0]; ++index)
    {
        const Probe& probe = bound.Probes.Data[index];
        float32* result = bound.Results.Data[index];
        if (probe.Operation == PROBE_SAMPLE_LEVEL)
        {
            bound.Image->SampleLevel(bound.Sampler, probe.Location, probe.Level, result, 16);
        }
        else if (probe.Operation == PROBE_LOAD)
        {
            const int32 texel[] = {static_cast<int32>(probe.Location[0]),
                                   static_cast<int32>(probe.Location[1]),
                                   static_cast<int32>(probe.Level)};
            bound.Image->Load(texel, result, 16);
        }
        else if (probe.Operation == PROBE_DIMENSIONS)
        {
            const ShaderTextureDimensions dimensions = bound.Image->GetDimensions(static_cast<int>(probe.Level));
            result[0] = static_cast<float32>(dimensions.Width);
            result[1] = static_cast<float32>(dimensions.Height);
            result[2] = static_cast<float32>(dimensions.LevelCount);
        }
        else
        {
            bound.Image->Sample(bound.Sampler, probe.Location, result, 16);
        }
    }
}

struct PaintGlobals final
{
    ShaderStorageTexture* Target;
    BufferSlot<const float32[4]> Colors;
};

/// target[x, y] += color[x], including one column and row outside the texture.
void RunPaint(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const PaintGlobals& bound = *static_cast<const PaintGlobals*>(globals);
    for (uint32 y = groups.Start[1]; y < groups.End[1]; ++y)
    {
        for (uint32 x = groups.Start[0]; x < groups.End[0]; ++x)
        {
            const uint32 location[] = {x, y};
            float32* texel = static_cast<float32*>(bound.Target->GetTexel(location));
            for (uint32 channel = 0; channel < 4; ++channel)
            {
                texel[channel] += bound.Colors.Data[x % bound.Colors.Count][channel];
            }
        }
    }
}

struct TextureFixture final
{
    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    CpuExecutionReport Report;

    TextureFixture()
    {
        REQUIRE(Store.Initialize() == CpuGraphStatus::Success);
        REQUIRE(Executor.Initialize() == CpuGraphStatus::Success);
    }

    [[nodiscard]] CpuResourceVersion WriteTexture(const CpuTextureDescription& description,
                                                  BorrowedView<const uint8> bytes)
    {
        CpuResource resource;
        REQUIRE(Store.CreateTexture(description, resource) == CpuGraphStatus::Success);
        CpuResourceVersion version;
        REQUIRE(Store.Write(resource, bytes, version) == CpuGraphStatus::Success);
        return version;
    }

    [[nodiscard]] CpuGraphStatus RunProbes(CpuResourceVersion image,
                                           const CpuSamplerDescription& sampler,
                                           BorrowedView<const Probe> probes,
                                           Array<float32>& outResults)
    {
        LayoutWriter writer;
        writer.AddTexture("image", CpuParameterKind::Texture2D, CpuComponentType::Float32, 4)
            .AddSampler("imageSampler")
            .AddBuffer("probes", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, sizeof(Probe))
            .AddBuffer("results", CpuParameterKind::StructuredBuffer, CpuResourceAccess::ReadWrite, 16);
        const CpuKernel kernel = writer.MakeKernel(RunProbe);
        Array<Probe> probeValues;
        for (const Probe& probe : probes)
        {
            REQUIRE(probeValues.TryAdd(probe) == true);
        }
        const CpuResourceVersion probeVersion = WriteBuffer(Store, probeValues);
        const CpuResource results = MakeBuffer(Store, probes.GetSize() * 16);
        const CpuPassBinding bindings[] = {
            { .Resource = image.Resource, .ReadVersion = image.Version },
            { .Sampler = sampler },
            { .Resource = probeVersion.Resource, .ReadVersion = probeVersion.Version },
            { .Resource = results, .WriteVersion = 1 },
        };
        const CpuPass pass = MakePass(kernel, bindings, {static_cast<uint32>(probes.GetSize())});
        const CpuResourceVersion exports[] = {{results, 1}};
        const CpuGraphStatus status = Executor.Execute(Store, { .Passes = {&pass, 1}, .Exports = exports }, Report);
        if (status == CpuGraphStatus::Success)
        {
            outResults = ReadVersion<float32>(Store, exports[0], probes.GetSize() * 4);
        }
        return status;
    }
};
} // namespace

TEST_CASE("Sampling matches analytic filtering, addressing and mip selection", "[render-graph-cpu][texture]")
{
    TextureFixture fixture;
    // Level 0: 4 x 2 texels with value x + 10 y; level 1: 2 x 1 texels 100 and 200; level 2: 1000.
    float32 texels[11] = {0, 1, 2, 3, 10, 11, 12, 13, 100, 200, 1000};
    const CpuResourceVersion image =
        fixture.WriteTexture({ .Format = CpuTextureFormat::R32Float, .Width = 4, .Height = 2, .LevelCount = 3 },
                             {reinterpret_cast<const uint8*>(texels), sizeof(texels)});
    Array<float32> results;

    SECTION("nearest and dimensions")
    {
        const Probe probes[] = {
            {{0.30F, 0.75F}, 0, PROBE_SAMPLE_LEVEL},
            {{-3.0F, 9.0F}, 0, PROBE_SAMPLE_LEVEL},
            {{0.6F, 0.5F}, 1, PROBE_SAMPLE_LEVEL},
            {{3, 1}, 0, PROBE_LOAD},
            {{1, 0}, 1, PROBE_LOAD},
            {{0, 0}, 0, PROBE_DIMENSIONS},
            {{0, 0}, 2, PROBE_DIMENSIONS},
        };
        REQUIRE(fixture.RunProbes(image, { .MipFilter = CpuSamplerMipFilter::Nearest }, probes, results) ==
                CpuGraphStatus::Success);
        CHECK(results[0] == 11);
        CHECK(results[1] == 0);
        CHECK(results[3] == 1);
        CHECK(results[4] == 10);
        CHECK(results[8] == 200);
        CHECK(results[12] == 13);
        CHECK(results[16] == 200);
        CHECK(results[20] == 4);
        CHECK(results[21] == 2);
        CHECK(results[22] == 3);
        CHECK(results[24] == 1);
        CHECK(fixture.Report.OutsideTexelCount == 0);
    }
    SECTION("linear, repeat and trilinear")
    {
        const Probe probes[] = {
            {{0.5F, 0.5F}, 0, PROBE_SAMPLE_LEVEL},
            {{0.0F, 0.25F}, 0, PROBE_SAMPLE_LEVEL},
            {{1.25F, 0.25F}, 0, PROBE_SAMPLE_LEVEL},
            {{0.5F, 0.5F}, 0.25F, PROBE_SAMPLE_LEVEL},
            {{0.5F, 0.5F}, 1.5F, PROBE_SAMPLE_LEVEL},
            {{0.5F, 0.5F}, 50.0F, PROBE_SAMPLE_LEVEL},
        };
        const CpuSamplerDescription sampler
        {
            .Filter = CpuSamplerFilter::Linear,
            .MipFilter = CpuSamplerMipFilter::Linear,
            .HorizontalAddress = CpuSamplerAddress::Repeat,
        };
        REQUIRE(fixture.RunProbes(image, sampler, probes, results) == CpuGraphStatus::Success);
        using Catch::Matchers::WithinAbs;
        CHECK_THAT(float64{results[0]}, WithinAbs(6.5, TOLERANCE));
        // Halfway between texel 3 and texel 0 across the repeating edge.
        CHECK_THAT(float64{results[4]}, WithinAbs(1.5, TOLERANCE));
        CHECK_THAT(float64{results[8]}, WithinAbs(0.5, TOLERANCE));
        CHECK_THAT(float64{results[12]}, WithinAbs(0.75 * 6.5 + 0.25 * 150, 1.0e-4));
        CHECK_THAT(float64{results[16]}, WithinAbs(575, 1.0e-3));
        CHECK_THAT(float64{results[20]}, WithinAbs(1000, 1.0e-3));
    }
    SECTION("level limits, nonfinite coordinates and absent mip filtering")
    {
        const float32 infinity = ludus::foundation::math::DecodeHalfFloat(0x7C00);
        const Probe probes[] = {
            {{0.1F, 0.1F}, 9, PROBE_SAMPLE_LEVEL},
            {{infinity, -infinity}, infinity - infinity, PROBE_SAMPLE_LEVEL},
        };
        REQUIRE(fixture.RunProbes(image,
                                  {
                                      .MipFilter = CpuSamplerMipFilter::Nearest,
                                      .MaximumLevel = 1,
                                  },
                                  probes,
                                  results) == CpuGraphStatus::Success);
        CHECK(results[0] == 100);
        CHECK(results[4] == 0);
        REQUIRE(fixture.RunProbes(image, {}, probes, results) == CpuGraphStatus::Success);
        CHECK(results[0] == 0);
    }
    SECTION("loads outside a level return zero and are counted")
    {
        const Probe probes[] = {{{4, 0}, 0, PROBE_LOAD}, {{-1, 0}, 0, PROBE_LOAD}, {{0, 0}, 3, PROBE_LOAD}};
        REQUIRE(fixture.RunProbes(image, {}, probes, results) == CpuGraphStatus::Success);
        CHECK(results[0] == 0);
        CHECK(results[3] == 0);
        CHECK(fixture.Report.OutsideTexelCount == 3);
    }
    SECTION("implicit derivatives have no compute definition")
    {
        const Probe probes[] = {{{0.5F, 0.5F}, 0, PROBE_SAMPLE}};
        CHECK(fixture.RunProbes(image, {}, probes, results) == CpuGraphStatus::UnsupportedOperation);
        CHECK(fixture.Report.UnsupportedOperationCount == 1);
        CHECK(fixture.Report.AccessFailureCount == 0);
    }
}

TEST_CASE("Storage textures quantize to their format for every worker count", "[render-graph-cpu][texture]")
{
    const CpuTextureFormat format =
        GENERATE(CpuTextureFormat::Rgba8Unorm, CpuTextureFormat::Rgba16Float, CpuTextureFormat::Rgba32Float);
    constexpr uint32 WIDTH = 13;
    constexpr uint32 HEIGHT = 9;
    Array<float32> colors;
    for (const float32 value : {0.1F, 0.5F, 2.0F, -1.0F, 0.25F, 1.0F, 0.0F, 0.75F})
    {
        REQUIRE(colors.TryAdd(value) == true);
    }
    LayoutWriter writer;
    writer.AddTexture("target", CpuParameterKind::StorageTexture2D, CpuComponentType::Float32, 4, format)
        .AddBuffer("colors", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, 16);
    const CpuKernel kernel = writer.MakeKernel(RunPaint);
    const CpuTextureDescription description{ .Format = format, .Width = WIDTH, .Height = HEIGHT, .LevelCount = 2 };
    usize byteExtent = 0;
    REQUIRE(TryGetCpuTextureByteExtent(description, byteExtent) == CpuGraphStatus::Success);
    Array<uint8> reference;
    for (const uint32 workerCount : {0U, 5U})
    {
        CAPTURE(workerCount);
        TextureFixture fixture;
        JobSystem jobs;
        REQUIRE(jobs.Initialize({ .WorkerCount = workerCount }) == JobStatus::Ok);
        const CpuResourceVersion colorVersion = WriteBuffer(fixture.Store, colors);
        CpuResource target;
        REQUIRE(fixture.Store.CreateTexture(description, target) == CpuGraphStatus::Success);
        const CpuPassBinding first[] = {{ .Resource = target, .WriteVersion = 1 },
                                        { .Resource = colorVersion.Resource, .ReadVersion = 1 }};
        const CpuPassBinding second[] = {{ .Resource = target, .ReadVersion = 1, .WriteVersion = 2 },
                                         { .Resource = colorVersion.Resource, .ReadVersion = 1 }};
        const CpuPass passes[] = {MakePass(kernel, first, {WIDTH + 1, HEIGHT + 1}),
                                  MakePass(kernel, second, {WIDTH, HEIGHT})};
        const CpuResourceVersion exports[] = {{target, 2}};
        REQUIRE(fixture.Executor.Execute(fixture.Store,
                                         { .Passes = passes, .Exports = exports, .JobSystemOrNull = &jobs },
                                         fixture.Report) == CpuGraphStatus::Success);
        CHECK(fixture.Report.OutsideTexelCount == WIDTH + HEIGHT + 1);
        CHECK(fixture.Store.GetSnapshot().LiveBackingCount == 2);
        const Array<uint8> output = ReadVersion<uint8>(fixture.Store, exports[0], byteExtent);
        if (workerCount == 0)
        {
            reference = ReadVersion<uint8>(fixture.Store, exports[0], byteExtent);
            // The second row and the untouched second level.
            const usize texelBytes = GetCpuTexelBytes(format);
            CHECK(output[usize{WIDTH} * HEIGHT * texelBytes] == 0);
            if (format == CpuTextureFormat::Rgba8Unorm)
            {
                // round(0.1 * 255) = 26, then round((26 / 255 + 0.1) * 255) = round(51.5) = 52.
                CHECK(output[WIDTH * texelBytes] == 52);
                CHECK(output[WIDTH * texelBytes + 1] == 255);
                CHECK(output[WIDTH * texelBytes + 2] == 255);
                CHECK(output[WIDTH * texelBytes + 3] == 0);
            }
            else if (format == CpuTextureFormat::Rgba16Float)
            {
                ludus::foundation::uint16 bits = 0;
                std::memcpy(&bits, &output[WIDTH * texelBytes + 4], sizeof(bits));
                CHECK(ludus::foundation::math::DecodeHalfFloat(bits) == 4.0F);
            }
            else
            {
                float32 value = 0;
                std::memcpy(&value, &output[WIDTH * texelBytes + 12], sizeof(value));
                CHECK(value == -2.0F);
            }
        }
        CHECK(AreEqual(output, reference) == true);
    }
}

TEST_CASE("Incompatible texture and sampler bindings are rejected", "[render-graph-cpu][texture][validation]")
{
    TextureFixture fixture;
    const uint8 bytes[256] = {};
    const CpuResourceVersion depth =
        fixture.WriteTexture({ .Format = CpuTextureFormat::Depth32Float, .Width = 2, .Height = 2 }, {bytes, 16});
    const CpuResourceVersion identifiers =
        fixture.WriteTexture({ .Format = CpuTextureFormat::R32Uint, .Width = 2, .Height = 2 }, {bytes, 16});
    const Probe probes[] = {{{0, 0}, 0, PROBE_LOAD}};
    Array<float32> results;
    CHECK(fixture.RunProbes(depth, {}, probes, results) == CpuGraphStatus::Success);
    CHECK(fixture.RunProbes(identifiers, {}, probes, results) == CpuGraphStatus::InvalidBinding);
    CHECK(fixture.Report.FailedBinding == 0);
    CHECK(fixture.RunProbes(depth, { .MinimumLevel = 2, .MaximumLevel = 1 }, probes, results) ==
          CpuGraphStatus::InvalidBinding);
    CHECK(fixture.Report.FailedBinding == 1);
    CHECK(fixture.RunProbes(depth, { .Filter = static_cast<CpuSamplerFilter>(2) }, probes, results) ==
          CpuGraphStatus::InvalidBinding);

    LayoutWriter writer;
    writer.AddTexture("target", CpuParameterKind::StorageTexture2D, CpuComponentType::Float32, 4)
        .AddBuffer("colors", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, 16);
    LayoutWriter declared;
    declared
        .AddTexture("target",
                    CpuParameterKind::StorageTexture2D,
                    CpuComponentType::Float32,
                    4,
                    CpuTextureFormat::Rgba16Float)
        .AddBuffer("colors", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, 16);
    Array<float32> color;
    REQUIRE(color.TryResize(4) == true);
    const CpuResourceVersion colors = WriteBuffer(fixture.Store, color);
    CpuResource image;
    REQUIRE(fixture.Store.CreateTexture({ .Width = 2, .Height = 2 }, image) == CpuGraphStatus::Success);
    const CpuPassBinding colorBinding{ .Resource = colors.Resource, .ReadVersion = 1 };
    // Depth is sampled only.
    const CpuPassBinding toDepth[] = {{ .Resource = depth.Resource, .WriteVersion = 2 }, colorBinding};
    const CpuKernel anyFormat = writer.MakeKernel(RunPaint);
    const CpuPass depthPass = MakePass(anyFormat, toDepth, {1});
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&depthPass, 1} }, fixture.Report) ==
          CpuGraphStatus::InvalidBinding);
    // The declared storage format must match.
    const CpuPassBinding toImage[] = {{ .Resource = image, .WriteVersion = 1 }, colorBinding};
    const CpuKernel halfFormat = declared.MakeKernel(RunPaint);
    const CpuPass imagePass = MakePass(halfFormat, toImage, {1});
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&imagePass, 1} }, fixture.Report) ==
          CpuGraphStatus::InvalidBinding);
    const CpuPass goodPass = MakePass(anyFormat, toImage, {1});
    CHECK(fixture.Executor.Execute(fixture.Store, { .Passes = {&goodPass, 1} }, fixture.Report) ==
          CpuGraphStatus::Success);
}
