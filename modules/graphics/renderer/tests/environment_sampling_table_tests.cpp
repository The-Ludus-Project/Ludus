// The packed two-level ticket table of an environment map (BuildEnvironmentSamplingTable, issue 3278) against the flat
// binary64 distribution of the CPU reference, at map sizes and contrasts that a shader fixture cannot sweep.

#include "../shaders/renderer_gpu_preview_layout.h"
#include "../src/internal/environment_data.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;

namespace
{
constexpr uint32 TICKET_COUNT = LUDUS_GPU_PREVIEW_ENVIRONMENT_TICKET_COUNT;

struct TicketInterval final
{
    uint32 Begin = 0;
    uint32 End = 0;
    [[nodiscard]] float64 GetProbability() const
    {
        return static_cast<float64>(End - Begin) / TICKET_COUNT;
    }
};
TicketInterval GetRowTickets(const internal::EnvironmentData& data, usize row)
{
    return { .Begin = row == 0 ? 0 : data.SamplingRows[row - 1].EndTicket, .End = data.SamplingRows[row].EndTicket };
}
TicketInterval GetTexelTickets(const internal::EnvironmentData& data, usize row, usize column)
{
    const usize texel = row * data.Width + column;
    const float32 begin = column == 0 ? 0 : data.Pixels[texel - 1].W;
    return { .Begin = static_cast<uint32>(begin), .End = static_cast<uint32>(data.Pixels[texel].W) };
}

// Each call names its extents; the radiance is last.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void Prepare(internal::EnvironmentData& outData, uint32 width, uint32 height, float32 radiance)
{
    outData.IsCpuOnly = true;
    outData.Width = width;
    outData.Height = height;
    REQUIRE(outData.Pixels.TryResize(usize{width} * height) == true);
    for (math::Vector4& pixel : outData.Pixels)
    {
        pixel = {radiance, radiance, radiance, 0};
    }
}
void Build(internal::EnvironmentData& inoutData)
{
    REQUIRE(internal::BuildEnvironmentDistribution(inoutData) == rhi::RasterStatus::Ready);
    REQUIRE(internal::BuildEnvironmentSamplingTable(inoutData) == rhi::RasterStatus::Ready);
}
/// Both levels ascend, end at the ticket count and give a ticket to exactly the lit entries.
void CheckCoverage(const internal::EnvironmentData& data)
{
    REQUIRE(data.SamplingRows.GetSize() == data.Height);
    CHECK(data.SamplingRows[data.Height - 1].EndTicket == TICKET_COUNT);
    for (usize row = 0; row < data.Height; ++row)
    {
        CAPTURE(row);
        bool isRowLit = false;
        for (usize column = 0; column < data.Width; ++column)
        {
            const TicketInterval tickets = GetTexelTickets(data, row, column);
            const math::Vector4& pixel = data.Pixels[row * data.Width + column];
            const bool isLit = pixel.X > 0 || pixel.Y > 0 || pixel.Z > 0;
            REQUIRE(tickets.End >= tickets.Begin);
            REQUIRE((tickets.End > tickets.Begin) == isLit);
            isRowLit = isRowLit == true || isLit == true;
        }
        const TicketInterval rowTickets = GetRowTickets(data, row);
        REQUIRE(rowTickets.End >= rowTickets.Begin);
        REQUIRE((rowTickets.End > rowTickets.Begin) == isRowLit);
        REQUIRE(GetTexelTickets(data, row, data.Width - 1).End == (isRowLit == true ? TICKET_COUNT : 0));
    }
}
} // namespace

TEST_CASE("Environment tickets keep every lit texel of a sun and sky map reachable", "[renderer][environment-sampling]")
{
    // A sun of 1e9 above a sky of 0.01 holds all but about 1e-4 of the power; a binary32 cumulative value over the
    // map's 524,288 texels cannot resolve the sky texels after it.
    constexpr uint32 WIDTH = 1024;
    constexpr uint32 HEIGHT = 512;
    constexpr uint32 BLACK_ROW = 100;
    constexpr usize SUN_TEXEL = usize{200} * WIDTH + 300;
    constexpr float32 SKY_RADIANCE = .01F;
    constexpr float32 SUN_RADIANCE = 1e9F;
    internal::EnvironmentData data;
    Prepare(data, WIDTH, HEIGHT, SKY_RADIANCE);
    for (usize column = 0; column < WIDTH; ++column)
    {
        data.Pixels[usize{BLACK_ROW} * WIDTH + column] = {};
    }
    data.Pixels[SUN_TEXEL] = {SUN_RADIANCE, SUN_RADIANCE, SUN_RADIANCE, 0};
    Build(data);
    CheckCoverage(data);
    // The floor of one ticket per lit row and texel takes at most that many tickets from the sun.
    CHECK(GetRowTickets(data, SUN_TEXEL / WIDTH).End - GetRowTickets(data, SUN_TEXEL / WIDTH).Begin ==
          TICKET_COUNT - (HEIGHT - 2));
    const TicketInterval sun = GetTexelTickets(data, SUN_TEXEL / WIDTH, SUN_TEXEL % WIDTH);
    CHECK(sun.End - sun.Begin == TICKET_COUNT - (WIDTH - 1));
}

TEST_CASE("Environment tickets differ from the CPU distribution by at most one per level",
          "[renderer][environment-sampling]")
{
    struct Extent final
    {
        uint32 Width = 0;
        uint32 Height = 0;
    };
    const Extent extent = GENERATE(Extent{1, 1}, Extent{2, 1}, Extent{16, 8}, Extent{256, 128});
    constexpr uint32 LEVEL_COUNT = 251;
    internal::EnvironmentData data;
    Prepare(data, extent.Width, extent.Height, 1);
    for (usize texel = 0; texel < data.Pixels.GetSize(); ++texel)
    {
        const float32 level = static_cast<float32>(1 + texel * 7919 % LEVEL_COUNT);
        data.Pixels[texel] = {level, level * .5F, level * .25F, 0};
    }
    Build(data);
    CheckCoverage(data);
    for (usize row = 0; row < data.Height; ++row)
    {
        const usize first = row * data.Width;
        const float64 rowBegin = first == 0 ? 0 : data.Distribution[first - 1];
        const float64 rowWeight = data.Distribution[first + data.Width - 1] - rowBegin;
        // Cumulative weights over a big map lose the last bits of binary64, far below a ticket.
        constexpr float64 TOLERANCE = 1 + 1e-3;
        CAPTURE(row);
        REQUIRE(math::Abs(GetRowTickets(data, row).GetProbability() - rowWeight / data.Weight) * TICKET_COUNT <=
                TOLERANCE);
        for (usize column = 0; column < data.Width; ++column)
        {
            const float64 begin = first + column == 0 ? 0 : data.Distribution[first + column - 1];
            const float64 probability = (data.Distribution[first + column] - begin) / rowWeight;
            CAPTURE(column);
            REQUIRE(math::Abs(GetTexelTickets(data, row, column).GetProbability() - probability) * TICKET_COUNT <=
                    TOLERANCE);
        }
    }
}

TEST_CASE("An environment without radiance has no sampling rows", "[renderer][environment-sampling]")
{
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    internal::EnvironmentData data;
    Prepare(data, WIDTH, HEIGHT, 1);
    Build(data);
    REQUIRE(data.SamplingRows.GetSize() == HEIGHT);
    // Rebuilding a map that lost its radiance drops the rows, so the shader returns to the uniform proposal.
    Prepare(data, WIDTH, HEIGHT, 0);
    Build(data);
    CHECK(data.SamplingRows.GetSize() == 0);
}
