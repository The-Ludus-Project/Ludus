// CPU checks of the RGBA8 minification chain the scene resources upload for material textures.

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

namespace
{
constexpr usize CHANNEL_COUNT = 4;
constexpr uint8 CODE_MAXIMUM = 255;
constexpr usize CHECKER_EXTENT = 2;
constexpr usize CHECKER_BYTES = CHECKER_EXTENT * CHECKER_EXTENT * CHANNEL_COUNT;
uint8 EncodeSrgbCode(float32 linear)
{
    return static_cast<uint8>(math::Floor(static_cast<float64>(math::EncodeSrgb(linear)) * CODE_MAXIMUM + 0.5));
}
} // namespace

TEST_CASE("mip level counts follow the largest extent", "[texture-mips]")
{
    CHECK(renderer::CountRgba8MipLevels(1, 1) == 1);
    CHECK(renderer::CountRgba8MipLevels(2, 1) == 2);
    CHECK(renderer::CountRgba8MipLevels(3, 1) == 2);
    CHECK(renderer::CountRgba8MipLevels(4, 7) == 3);
    CHECK(renderer::CountRgba8MipLevels(256, 1) == 9);
    CHECK(renderer::CountRgba8MipLevels(1 << 20, 1) == renderer::MAX_TEXTURE_MIP_LEVELS);
}

TEST_CASE("sRGB checker levels average in linear light while data averages its codes", "[texture-mips]")
{
    // Black and white checks: the mean of their linear light is 0.5, not the sRGB mid code 128.
    StaticArray<uint8, CHECKER_BYTES> checker{};
    for (usize texel = 0; texel < CHECKER_EXTENT * CHECKER_EXTENT; ++texel)
    {
        const uint8 code = (texel == 1 || texel == 2) ? CODE_MAXIMUM : 0;
        checker[texel * CHANNEL_COUNT] = code;
        checker[texel * CHANNEL_COUNT + 1] = code;
        checker[texel * CHANNEL_COUNT + 2] = code;
        checker[texel * CHANNEL_COUNT + 3] = CODE_MAXIMUM;
    }
    rhi::TextureCpuContent source;
    source.Bytes = checker.GetData();
    source.Size = checker.GetSize();
    source.RowPitch = CHECKER_EXTENT * CHANNEL_COUNT;
    source.Width = CHECKER_EXTENT;
    source.Height = CHECKER_EXTENT;

    SECTION("sRGB colour")
    {
        source.Format = rhi::RasterFormat::Rgba8Srgb;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
        REQUIRE(chain.LevelCount == 2);
        REQUIRE(chain.Bytes.GetSize() == CHECKER_BYTES + CHANNEL_COUNT);
        REQUIRE(chain.Mips.GetSize() == 2);
        CHECK(chain.Mips[0].Offset == 0);
        CHECK(chain.Mips[0].RowPitch == CHECKER_EXTENT * CHANNEL_COUNT);
        CHECK(chain.Mips[1].Offset == CHECKER_BYTES);
        CHECK(chain.Mips[1].RowPitch == CHANNEL_COUNT);
        const uint8 expected = EncodeSrgbCode(0.5F);
        CHECK(expected > 128);
        CHECK(chain.Bytes[CHECKER_BYTES] == expected);
        CHECK(chain.Bytes[CHECKER_BYTES + 1] == expected);
        CHECK(chain.Bytes[CHECKER_BYTES + 2] == expected);
        CHECK(chain.Bytes[CHECKER_BYTES + 3] == CODE_MAXIMUM);
    }
    SECTION("linear data")
    {
        source.Format = rhi::RasterFormat::Rgba8Unorm;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
        CHECK(chain.Bytes[CHECKER_BYTES] == 128);
        CHECK(chain.Bytes[CHECKER_BYTES + 3] == CODE_MAXIMUM);
    }
    SECTION("level zero drops row padding and a single level copies only")
    {
        constexpr usize PADDED_PITCH = CHECKER_EXTENT * CHANNEL_COUNT + CHANNEL_COUNT;
        StaticArray<uint8, PADDED_PITCH * CHECKER_EXTENT> padded{};
        for (usize row = 0; row < CHECKER_EXTENT; ++row)
        {
            for (usize byte = 0; byte < CHECKER_EXTENT * CHANNEL_COUNT; ++byte)
            {
                padded[row * PADDED_PITCH + byte] = checker[row * CHECKER_EXTENT * CHANNEL_COUNT + byte];
            }
        }
        source.Bytes = padded.GetData();
        source.Size = padded.GetSize();
        source.RowPitch = PADDED_PITCH;
        source.Format = rhi::RasterFormat::Rgba8Srgb;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 1, chain) == rhi::RasterStatus::Ready);
        REQUIRE(chain.Bytes.GetSize() == CHECKER_BYTES);
        for (usize byte = 0; byte < CHECKER_BYTES; ++byte)
        {
            CHECK(chain.Bytes[byte] == checker[byte]);
        }
    }
}

// A linear 8-bit intermediate would map the darkest sRGB codes to black and merge
// others. Alan "demofox" Wolfe, "Don't Convert sRGB U8 to Linear U8!", The blog at the
// bottom of the sea, 10 March 2018:
// https://blog.demofox.org/2018/03/10/dont-convert-srgb-u8-to-linear-u8/
TEST_CASE("uniform sRGB footprints reproduce every byte code in the next level", "[texture-mips]")
{
    constexpr usize CODE_COUNT = 256;
    constexpr usize BLOCK_EXTENT = 2;
    constexpr usize WIDTH = CODE_COUNT * BLOCK_EXTENT;
    constexpr usize ROW_BYTES = WIDTH * CHANNEL_COUNT;
    StaticArray<uint8, ROW_BYTES * BLOCK_EXTENT> blocks{};
    for (usize row = 0; row < BLOCK_EXTENT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            const usize offset = row * ROW_BYTES + column * CHANNEL_COUNT;
            const uint8 code = static_cast<uint8>(column / BLOCK_EXTENT);
            blocks[offset] = code;
            blocks[offset + 1] = code;
            blocks[offset + 2] = code;
            blocks[offset + 3] = CODE_MAXIMUM;
        }
    }
    rhi::TextureCpuContent source;
    source.Bytes = blocks.GetData();
    source.Size = blocks.GetSize();
    source.RowPitch = ROW_BYTES;
    source.Width = WIDTH;
    source.Height = BLOCK_EXTENT;
    source.Format = rhi::RasterFormat::Rgba8Srgb;
    renderer::Rgba8MipChain chain;
    REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
    REQUIRE(chain.Mips.GetSize() == 2);
    REQUIRE(chain.Mips[1].Offset == blocks.GetSize());
    REQUIRE(chain.Bytes.GetSize() == blocks.GetSize() + CODE_COUNT * CHANNEL_COUNT);
    usize changedCodeCount = 0;
    for (usize code = 0; code < CODE_COUNT; ++code)
    {
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            const usize expected = channel == 3 ? CODE_MAXIMUM : code;
            if (chain.Bytes[blocks.GetSize() + code * CHANNEL_COUNT + channel] != expected)
            {
                ++changedCodeCount;
            }
        }
    }
    CHECK(changedCodeCount == 0);
}

TEST_CASE("odd extents include every parent texel and invalid chains preserve output", "[texture-mips]")
{
    constexpr usize WIDTH = 3;
    constexpr usize HEIGHT = 1;
    StaticArray<uint8, WIDTH * HEIGHT * CHANNEL_COUNT> row{};
    for (usize texel = 0; texel < WIDTH; ++texel)
    {
        const uint8 code = static_cast<uint8>(texel * 100);
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            row[texel * CHANNEL_COUNT + channel] = code;
        }
    }
    rhi::TextureCpuContent source;
    source.Bytes = row.GetData();
    source.Size = row.GetSize();
    source.RowPitch = WIDTH * CHANNEL_COUNT;
    source.Width = WIDTH;
    source.Height = HEIGHT;
    source.Format = rhi::RasterFormat::Rgba8Unorm;
    renderer::Rgba8MipChain chain;
    REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
    REQUIRE(chain.LevelCount == 2);
    CHECK(chain.Bytes[WIDTH * CHANNEL_COUNT] == 100);

    renderer::Rgba8MipChain untouched;
    CHECK(renderer::BuildRgba8MipChain(source, 3, untouched) == rhi::RasterStatus::InvalidDescription);
    CHECK(renderer::BuildRgba8MipChain(source, 0, untouched) == rhi::RasterStatus::InvalidDescription);
    source.Format = rhi::RasterFormat::Rgba16Float;
    CHECK(renderer::BuildRgba8MipChain(source, 1, untouched) == rhi::RasterStatus::InvalidDescription);
    source.Format = rhi::RasterFormat::Rgba8Unorm;
    source.RowPitch = CHANNEL_COUNT;
    CHECK(renderer::BuildRgba8MipChain(source, 1, untouched) == rhi::RasterStatus::InvalidDescription);
    CHECK(untouched.LevelCount == 0);
    CHECK(untouched.Bytes.GetSize() == 0);
}

TEST_CASE("odd texture edges and shared texels contribute by area", "[texture-mips]")
{
    constexpr usize WIDTH = 5;
    constexpr usize HEIGHT = 3;
    constexpr usize ROW_BYTES = WIDTH * CHANNEL_COUNT;
    constexpr usize MIP_OFFSET = ROW_BYTES * HEIGHT;
    constexpr usize SECOND_TEXEL = MIP_OFFSET + CHANNEL_COUNT;
    constexpr float32 CENTER_COLUMN_WEIGHT = 1.0F / 5.0F;
    StaticArray<uint8, MIP_OFFSET> pixels{};
    for (usize row = 0; row < HEIGHT; ++row)
    {
        pixels[row * ROW_BYTES + (WIDTH / 2) * CHANNEL_COUNT + 1] = CODE_MAXIMUM;
    }
    constexpr usize CORNER_OFFSET = MIP_OFFSET - CHANNEL_COUNT;
    pixels[CORNER_OFFSET] = CODE_MAXIMUM;
    pixels[CORNER_OFFSET + 3] = CODE_MAXIMUM;

    rhi::TextureCpuContent source;
    source.Bytes = pixels.GetData();
    source.Size = pixels.GetSize();
    source.RowPitch = ROW_BYTES;
    source.Width = WIDTH;
    source.Height = HEIGHT;
    source.Format = rhi::RasterFormat::Rgba8Unorm;
    uint8 expectedCorner = 34;
    uint8 expectedCenterColumn = 51;
    uint8 expectedSecondGreen = expectedCenterColumn;
    SECTION("sRGB RGB with linear alpha")
    {
        // The first child has no coverage and keeps its plain mean. In the second, only the opaque red
        // corner is visible, so the transparent green column must not bleed into its associated colour.
        source.Format = rhi::RasterFormat::Rgba8Srgb;
        expectedCorner = CODE_MAXIMUM;
        expectedCenterColumn = EncodeSrgbCode(CENTER_COLUMN_WEIGHT);
        expectedSecondGreen = 0;
    }
    SECTION("linear data") {}

    renderer::Rgba8MipChain chain;
    REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
    REQUIRE(chain.Mips[1].Offset == MIP_OFFSET);
    REQUIRE(chain.Mips[1].RowPitch == 2 * CHANNEL_COUNT);
    CHECK(chain.Bytes[MIP_OFFSET] == 0);
    CHECK(chain.Bytes[MIP_OFFSET + 1] == expectedCenterColumn);
    CHECK(chain.Bytes[MIP_OFFSET + 3] == 0);
    CHECK(chain.Bytes[SECOND_TEXEL] == expectedCorner);
    CHECK(chain.Bytes[SECOND_TEXEL + 1] == expectedSecondGreen);
    CHECK(chain.Bytes[SECOND_TEXEL + 3] == 34);
}

TEST_CASE("sRGB colour levels filter associated colour so transparent texels do not bleed", "[texture-mips]")
{
    // An opaque red texel beside transparent texels: a straight average would darken the visible red edge.
    constexpr usize WIDTH = 2;
    constexpr usize LEVEL_ZERO_BYTES = WIDTH * CHANNEL_COUNT;
    constexpr uint8 HALF_COVERAGE = 128;
    StaticArray<uint8, LEVEL_ZERO_BYTES> pixels{};
    pixels[0] = CODE_MAXIMUM;
    pixels[3] = CODE_MAXIMUM;
    rhi::TextureCpuContent source;
    source.Bytes = pixels.GetData();
    source.Size = pixels.GetSize();
    source.RowPitch = LEVEL_ZERO_BYTES;
    source.Width = WIDTH;
    source.Height = 1;

    SECTION("partially covered colour keeps the visible texel's colour")
    {
        source.Format = rhi::RasterFormat::Rgba8Srgb;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES] == CODE_MAXIMUM);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 1] == 0);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 2] == 0);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 3] == HALF_COVERAGE);
    }
    SECTION("uncovered colour keeps its authored fill")
    {
        source.Format = rhi::RasterFormat::Rgba8Srgb;
        pixels[0] = 0;
        pixels[3] = 0;
        pixels[1] = CODE_MAXIMUM;
        pixels[CHANNEL_COUNT + 1] = CODE_MAXIMUM;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES] == 0);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 1] == CODE_MAXIMUM);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 3] == 0);
    }
    SECTION("linear data averages channels independently")
    {
        source.Format = rhi::RasterFormat::Rgba8Unorm;
        renderer::Rgba8MipChain chain;
        REQUIRE(renderer::BuildRgba8MipChain(source, 2, chain) == rhi::RasterStatus::Ready);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES] == HALF_COVERAGE);
        CHECK(chain.Bytes[LEVEL_ZERO_BYTES + 3] == HALF_COVERAGE);
    }
}
