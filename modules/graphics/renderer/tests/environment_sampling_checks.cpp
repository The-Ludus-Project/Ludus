#include "environment_sampling_checks.h"

#include "environment_sampling_cases.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>

namespace ludus::graphics::renderer::testing
{
using namespace ludus::foundation;

namespace
{
constexpr uint32 WIDTH = ENVIRONMENT_SAMPLING_GRID_WIDTH;
constexpr uint32 HEIGHT = ENVIRONMENT_SAMPLING_GRID_HEIGHT;
constexpr usize TEXEL_COUNT = usize{WIDTH} * HEIGHT;
constexpr math::Vector3 ENVIRONMENT_TINT{2, 1, .5F};
/// One ticket of each level (LUDUS_GPU_PREVIEW_ENVIRONMENT_TICKET_COUNT), as a probability.
constexpr float64 TICKET_PROBABILITY = 1.0 / 16777216.0;
/// Relative rounding of the shader's binary32 products and quotient, with fast math on Metal.
constexpr float64 DENSITY_RELATIVE_TOLERANCE = 2e-6;
/// Directions this close to a texel's edge, in texels, may round into the next texel.
constexpr float64 EDGE_DISTANCE_TEXELS = 1e-4;
constexpr float64 UNIT_LENGTH_TOLERANCE = 1e-6;

/// The CPU reference for one scene: the distribution and each texel's row probability, conditional probability and
/// solid angle, accumulated in binary64.
struct ExpectedEnvironment final
{
    internal::EnvironmentData Data;
    StaticArray<float64, HEIGHT> RowProbability{};
    StaticArray<float64, TEXEL_COUNT> ConditionalProbability{};
    StaticArray<float64, HEIGHT> SolidAngle{};
};

void BuildExpected(const EnvironmentSamplingScene& scene, ExpectedEnvironment& outExpected)
{
    internal::EnvironmentData& data = outExpected.Data;
    data.IsCpuOnly = true;
    data.Width = WIDTH;
    data.Height = HEIGHT;
    REQUIRE(data.Pixels.TryResize(TEXEL_COUNT) == true);
    for (usize texel = 0; texel < TEXEL_COUNT; ++texel)
    {
        const math::Vector3 radiance = math::Hadamard(scene.Pixels[texel], scene.Inputs.Environment);
        data.Pixels[texel] = {radiance.X, radiance.Y, radiance.Z, 0};
    }
    REQUIRE(internal::BuildEnvironmentDistribution(data) == rhi::RasterStatus::Ready);
    for (usize row = 0; row < HEIGHT; ++row)
    {
        const float64 top = math::kPi * static_cast<float64>(row) / HEIGHT;
        const float64 bottom = math::kPi * static_cast<float64>(row + 1) / HEIGHT;
        outExpected.SolidAngle[row] = math::kTau / WIDTH * (math::Cos(top) - math::Cos(bottom));
        const float64 rowBegin = row == 0 ? 0 : data.Distribution[row * WIDTH - 1];
        const float64 rowWeight = data.Distribution[row * WIDTH + WIDTH - 1] - rowBegin;
        outExpected.RowProbability[row] = data.Weight > 0 ? rowWeight / data.Weight : 0;
        for (usize column = 0; column < WIDTH; ++column)
        {
            const usize texel = row * WIDTH + column;
            const float64 previous = texel == 0 ? 0 : data.Distribution[texel - 1];
            outExpected.ConditionalProbability[texel] =
                rowWeight > 0 ? (data.Distribution[texel] - previous) / rowWeight : 0;
        }
    }
}

struct TexelPosition final
{
    usize Texel = 0;
    bool IsNearEdge = false;
};
TexelPosition FindTexel(math::Vector3 directionWorld)
{
    const float64 x = static_cast<float64>(directionWorld.X);
    const float64 y = static_cast<float64>(directionWorld.Y);
    const float64 z = static_cast<float64>(directionWorld.Z);
    const float64 longitude = math::Atan2(z, x) / math::kTau;
    const float64 column = (longitude < 0 ? longitude + 1 : longitude) * WIDTH;
    const float64 row = math::Atan2(math::Sqrt(x * x + z * z), y) / math::kPi * HEIGHT;
    const float64 columnFraction = column - math::Floor(column);
    const float64 rowFraction = row - math::Floor(row);
    const auto isNearEdge = [](float64 fraction) {
        return fraction < EDGE_DISTANCE_TEXELS || fraction > 1 - EDGE_DISTANCE_TEXELS;
    };
    return
    {
        .Texel = usize{math::Min(static_cast<uint32>(row), HEIGHT - 1)} * WIDTH +
                 math::Min(static_cast<uint32>(column), WIDTH - 1),
        .IsNearEdge = isNearEdge(columnFraction) == true || isNearEdge(rowFraction) == true,
    };
}

/// Each level's tickets round a probability by at most one ticket, because every lit entry of the map holds more than
/// one. The product of the levels then differs by at most one ticket of each level times the other's probability.
bool IsDensityClose(const ExpectedEnvironment& expected, usize texel, float32 density)
{
    const float64 row = expected.RowProbability[texel / WIDTH];
    const float64 conditional = expected.ConditionalProbability[texel];
    const float64 probability = static_cast<float64>(density) * expected.SolidAngle[texel / WIDTH];
    if (row * conditional == 0)
    {
        return density == 0;
    }
    return math::Abs(probability - row * conditional) <=
           (row + conditional) * TICKET_PROBABILITY + DENSITY_RELATIVE_TOLERANCE * row * conditional;
}
math::Vector3 GetDirection(math::Vector4 value)
{
    return {value.X, value.Y, value.Z};
}

void CheckDraws(const Array<EnvironmentSamplingRecord>& records, const ExpectedEnvironment& expected)
{
    StaticArray<usize, TEXEL_COUNT> counts{};
    usize edgeCount = 0;
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        INFO("case " << index);
        const EnvironmentSamplingRecord& record = records[index];
        const math::Vector3 directionWorld = GetDirection(record.Drawn);
        REQUIRE(math::Abs(static_cast<float64>(math::Length(directionWorld)) - 1) <= UNIT_LENGTH_TOLERANCE);
        const TexelPosition position = FindTexel(directionWorld);
        if (position.IsNearEdge == true)
        {
            ++edgeCount;
            continue;
        }
        ++counts[position.Texel];
        const math::Vector4& radiance = expected.Data.Pixels[position.Texel];
        REQUIRE(record.Incident.X == radiance.X);
        REQUIRE(record.Incident.Y == radiance.Y);
        REQUIRE(record.Incident.Z == radiance.Z);
        REQUIRE(record.Drawn.W > 0);
        REQUIRE(record.Drawn.W == record.Incident.W);
        REQUIRE(IsDensityClose(expected, position.Texel, record.Drawn.W) == true);
    }
    // Uniform tickets fall within the excluded border of either axis with four times its width in probability.
    const float64 caseCount = static_cast<float64>(records.GetSize());
    CHECK(static_cast<float64>(edgeCount) <= 1 + 8 * EDGE_DISTANCE_TEXELS * caseCount);

    // Pearson's statistic over the lit texels, with those expecting under five draws in one bin.
    constexpr float64 MINIMUM_EXPECTED_COUNT = 5;
    constexpr float64 STANDARD_DEVIATIONS = 4;
    float64 statistic = 0;
    float64 pooledExpected = 0;
    float64 pooledCount = 0;
    usize binCount = 0;
    const auto addBin = [&statistic, &binCount](float64 count, float64 expectedCount) {
        statistic += (count - expectedCount) * (count - expectedCount) / expectedCount;
        ++binCount;
    };
    for (usize texel = 0; texel < TEXEL_COUNT; ++texel)
    {
        const float64 probability = expected.RowProbability[texel / WIDTH] * expected.ConditionalProbability[texel];
        const float64 count = static_cast<float64>(counts[texel]);
        if (probability == 0)
        {
            CAPTURE(texel);
            CHECK(counts[texel] == 0);
        }
        else if (probability * caseCount < MINIMUM_EXPECTED_COUNT)
        {
            pooledExpected += probability * caseCount;
            pooledCount += count;
        }
        else
        {
            addBin(count, probability * caseCount);
        }
    }
    if (pooledExpected >= MINIMUM_EXPECTED_COUNT)
    {
        addBin(pooledCount, pooledExpected);
    }
    // A chi-square variable of k degrees of freedom has mean k and variance 2k.
    const float64 degrees = static_cast<float64>(binCount - 1);
    CAPTURE(statistic, degrees);
    CHECK(statistic <= degrees + STANDARD_DEVIATIONS * math::Sqrt(2 * degrees));
}

void CheckUniformDraws(const Array<EnvironmentSamplingRecord>& records, math::Vector3 radiance)
{
    constexpr float32 UNIFORM_DENSITY = 1 / (4 * math::kPiF);
    constexpr float32 BINARY32_EPSILON = 0x1p-23F;
    math::Vector3 mean{};
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        INFO("case " << index);
        const EnvironmentSamplingRecord& record = records[index];
        REQUIRE(math::Abs(record.Drawn.W - UNIFORM_DENSITY) <= UNIFORM_DENSITY * BINARY32_EPSILON);
        REQUIRE(record.Drawn.W == record.Incident.W);
        REQUIRE(record.Drawn.W == record.Probe.W);
        REQUIRE(record.Incident.X == radiance.X);
        REQUIRE(record.Incident.Y == radiance.Y);
        REQUIRE(record.Incident.Z == radiance.Z);
        mean = mean + GetDirection(record.Drawn) / static_cast<float32>(records.GetSize());
    }
    // Each component of a uniform direction has variance 1/3, so the mean's length stays within a few standard errors.
    constexpr float32 MEAN_DIRECTION_LIMIT = .04F;
    CHECK(math::Length(mean) <= MEAN_DIRECTION_LIMIT);
}
} // namespace

EnvironmentSamplingScene::EnvironmentSamplingScene(SampledEnvironment kind) : Kind(kind)
{
    Meshes[0].Geometry = {PositionsWorld.GetData(), PositionsWorld.GetSize(), Indices.GetData(), Indices.GetSize()};
    Items[0].SourceId = 1;
    Material.BaseColor = {0, 0, 0};
    Inputs.Materials = {&Material, 1};
    Inputs.Environment = ENVIRONMENT_TINT;
    if (kind == SampledEnvironment::Constant)
    {
        return;
    }
    REQUIRE(Pixels.TryResize(TEXEL_COUNT) == true);
    constexpr uint32 BLACK_ROW = 2;
    constexpr uint32 PARTLY_BLACK_ROW = 5;
    constexpr uint32 BLACK_TEXELS = 4;
    constexpr usize SUN_TEXEL = usize{3} * WIDTH + WIDTH - 1;
    constexpr float32 SUN_RADIANCE = 40;
    constexpr float32 LOWEST_RADIANCE = .05F;
    constexpr uint32 LEVEL_COUNT = 11;
    for (uint32 row = 0; row < HEIGHT; ++row)
    {
        for (uint32 column = 0; column < WIDTH; ++column)
        {
            const float32 level = static_cast<float32>((column * 7 + row * 3) % LEVEL_COUNT) / LEVEL_COUNT;
            const bool isBlack = kind == SampledEnvironment::BlackMap || row == BLACK_ROW ||
                                 (row == PARTLY_BLACK_ROW && column < BLACK_TEXELS);
            const float32 value = isBlack == true ? 0 : LOWEST_RADIANCE + level;
            Pixels[usize{row} * WIDTH + column] = {value, value * .5F, value * 2};
        }
    }
    if (kind == SampledEnvironment::Map)
    {
        Pixels[SUN_TEXEL] = {SUN_RADIANCE, SUN_RADIANCE, SUN_RADIANCE};
    }
    Inputs.EnvironmentWidth = WIDTH;
    Inputs.EnvironmentHeight = HEIGHT;
    Inputs.EnvironmentPixels = {Pixels.GetData(), Pixels.GetSize()};
}

void CheckEnvironmentSamplingRecords(const Array<EnvironmentSamplingRecord>& records,
                                     const EnvironmentSamplingScene& scene)
{
    REQUIRE(records.GetSize() == ENVIRONMENT_SAMPLING_CASE_COUNT);
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        INFO("case " << index);
        REQUIRE(records[index].State[0] == 1);
        REQUIRE(records[index].State[1] == 0);
        REQUIRE(std::bit_cast<float32>(records[index].State[2]) == records[index].Probe.W);
    }
    if (scene.Kind != SampledEnvironment::Map)
    {
        CheckUniformDraws(records,
                          scene.Kind == SampledEnvironment::Constant ? scene.Inputs.Environment : math::Vector3{});
        return;
    }
    ExpectedEnvironment expected;
    BuildExpected(scene, expected);
    constexpr usize POSITION_COUNT =
        usize{ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS} * ENVIRONMENT_SAMPLING_POSITIONS_PER_AXIS;
    StaticArray<usize, TEXEL_COUNT> probeCounts{};
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        INFO("probe " << index);
        const EnvironmentSamplingRecord& record = records[index];
        const math::Vector3 directionWorld = GetDirection(record.Probe);
        const TexelPosition position = FindTexel(directionWorld);
        REQUIRE(position.IsNearEdge == false);
        REQUIRE(position.Texel == index % TEXEL_COUNT);
        ++probeCounts[position.Texel];
        CAPTURE(record.Probe.W, internal::EvaluateEnvironmentPdf(expected.Data, directionWorld));
        REQUIRE(IsDensityClose(expected, position.Texel, record.Probe.W) == true);
        // The helper's probabilities are the public CPU density's, evaluated for the same direction.
        const float64 cpuDensity =
            static_cast<float64>(internal::EvaluateEnvironmentPdf(expected.Data, directionWorld));
        const float64 expectedDensity = expected.RowProbability[position.Texel / WIDTH] *
                                        expected.ConditionalProbability[position.Texel] /
                                        expected.SolidAngle[position.Texel / WIDTH];
        REQUIRE(math::Abs(cpuDensity - expectedDensity) <= DENSITY_RELATIVE_TOLERANCE * expectedDensity);
        REQUIRE(std::bit_cast<float32>(record.State[3]) == expected.Data.Pixels[position.Texel].Y);
    }
    for (const usize count : probeCounts)
    {
        CHECK(count >= POSITION_COUNT);
    }
    CheckDraws(records, expected);
}
} // namespace ludus::graphics::renderer::testing
