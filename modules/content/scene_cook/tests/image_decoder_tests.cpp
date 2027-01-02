// Image decoder tests against independently encoded fixtures (Pillow JPEGs,
// OpenEXR-library EXRs, Ward-format RGBE); see fixtures/generate_image_fixtures.py.

#include "import_test_support.h"

#include "importers/image/exr_reader.h"
#include "importers/image/image_reader.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <stb_image_config.h>

namespace
{
using namespace ludus::scene_import_tests;
using namespace ludus::content::scene_cook::importers;
using ludus::foundation::core::float32;
using ludus::foundation::core::uint32;
using ludus::foundation::core::usize;

constexpr usize FIXTURE_WIDTH = 8;
constexpr usize FIXTURE_HEIGHT = 4;

/// Mirrors linear_value() in generate_image_fixtures.py.
float32 GetExpected(usize x, usize y, usize channel)
{
    if (x == FIXTURE_WIDTH - 1 && y == FIXTURE_HEIGHT - 1)
    {
        const float32 hot[3] = {100.0F, 50.0F, 25.0F};
        return hot[channel];
    }
    const float32 values[3] = {static_cast<float32>(x) / 8.0F,
                               static_cast<float32>(y) / 4.0F,
                               0.25F + static_cast<float32>(channel) * 0.125F};
    return values[channel];
}

void CheckLinearRamp(const DecodedLightingImage& image, bool isRadiance)
{
    REQUIRE(image.Width == FIXTURE_WIDTH);
    REQUIRE(image.Height == FIXTURE_HEIGHT);
    REQUIRE(image.Rgb.GetSize() == FIXTURE_WIDTH * FIXTURE_HEIGHT * 3);
    for (usize y = 0; y < FIXTURE_HEIGHT; ++y)
    {
        for (usize x = 0; x < FIXTURE_WIDTH; ++x)
        {
            // All ramp values are exactly on RGBE bin edges. The shared step is 1/256 except
            // at the hot corner (100, 50, 25), where it is 1/2. EXR stores the values exactly.
            const bool isHotCorner = x == FIXTURE_WIDTH - 1 && y == FIXTURE_HEIGHT - 1;
            const float32 halfStep = isHotCorner == true ? 0.25F : 1.0F / 512.0F;
            const float32 offset = isRadiance == true ? halfStep : 0.0F;
            for (usize c = 0; c < 3; ++c)
            {
                const float32 expected = GetExpected(x, y, c);
                const float32 actual = image.Rgb[(y * FIXTURE_WIDTH + x) * 3 + c];
                INFO("pixel " << x << "," << y << " channel " << c);
                CHECK(actual == expected + offset);
            }
        }
    }
}
} // namespace

TEST_CASE("OpenEXR subset decodes reference-library files exactly", "[scene_cook][images]")
{
    for (const char* name : {"images/rgb-half-none.exr",
                             "images/rgb-half-rle.exr",
                             "images/rgb-half-zips.exr",
                             "images/rgb-float-zip.exr",
                             "images/rgb-half-tiled-zip.exr"})
    {
        INFO(name);
        const std::string bytes = ReadFileText(GetFixture(name));
        REQUIRE(bytes.empty() == false);
        DecodedLightingImage image;
        std::string_view message;
        REQUIRE(DecodeExr(AsBytes(bytes), image, message) == ImageResult::Ok);
        CheckLinearRamp(image, false);
        DecodedLightingImage lighting;
        REQUIRE(DecodeLightingImage(name, {AsBytes(bytes).data(), bytes.size()}, lighting, message) == ImageResult::Ok);
        CheckLinearRamp(lighting, false);
        // Colour textures clamp HDR to [0, 1] and encode sRGB.
        DecodedImage texture;
        REQUIRE(DecodeImage(name, AsBytes(bytes), texture, message) == ImageResult::Ok);
        CHECK(texture.WasHighDynamicRange == true);
        CHECK(texture.Texels[((FIXTURE_HEIGHT - 1) * FIXTURE_WIDTH + FIXTURE_WIDTH - 1) * 4] == 255);
        CHECK(texture.Texels[0] == 0);
    }
}

TEST_CASE("OpenEXR outside the subset is unsupported, corruption is invalid", "[scene_cook][images]")
{
    const std::string piz = ReadFileText(GetFixture("images/rgb-half-piz.exr"));
    DecodedLightingImage image;
    std::string_view message;
    CHECK(DecodeExr(AsBytes(piz), image, message) == ImageResult::Unsupported);
    CHECK(image.Width == 0);

    const std::string zip = ReadFileText(GetFixture("images/rgb-half-zips.exr"));
    for (const std::size_t length : {std::size_t{8}, std::size_t{100}, zip.size() / 2, zip.size() - 1})
    {
        INFO("truncated to " << length);
        CHECK(DecodeExr(AsBytes(std::string_view(zip).substr(0, length)), image, message) == ImageResult::Invalid);
    }
    // Flip bytes inside the last compressed chunk.
    std::string corrupt = zip;
    for (std::size_t i = corrupt.size() - 6; i < corrupt.size(); ++i)
    {
        corrupt[i] = static_cast<char>(corrupt[i] ^ 0x5a);
    }
    CHECK(DecodeExr(AsBytes(corrupt), image, message) == ImageResult::Invalid);
    CHECK(DecodeExr(AsBytes("not an exr"), image, message) == ImageResult::Invalid);
}

TEST_CASE("Radiance RGBE keeps linear energy within RGBE precision", "[scene_cook][images]")
{
    const std::string bytes = ReadFileText(GetFixture("images/ramp.hdr"));
    DecodedLightingImage image;
    std::string_view message;
    REQUIRE(DecodeLightingImage("ramp.hdr", {AsBytes(bytes).data(), bytes.size()}, image, message) == ImageResult::Ok);
    CheckLinearRamp(image, true);
    DecodedImage texture;
    REQUIRE(DecodeImage("ramp.hdr", AsBytes(bytes), texture, message) == ImageResult::Ok);
    CHECK(texture.Width == FIXTURE_WIDTH);
    // A zero red mantissa in the first nonblack pixel decodes to 1/512 linear.
    REQUIRE(texture.Texels.GetSize() >= 4);
    CHECK(texture.Texels[0] == 6);
    CHECK(texture.Texels[3] == 255);
    CHECK(DecodeLightingImage("bad.hdr", {AsBytes("#?RADIANCE\nFORMAT=").data(), 18}, image, message) ==
          ImageResult::Invalid);
}

TEST_CASE("Radiance RLE keeps exponent-zero black distinct from a zero mantissa", "[scene_cook][images]")
{
    // Three constant component runs and a literal exponent plane. The first pixel
    // has no radiance even though all its component bytes match the remaining run.
    constexpr char SCANLINE[] = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 8\n"
                                "\x02\x02\x00\x08"
                                "\x88\x80\x88\x00\x88\xff"
                                "\x08\x00\x81\x81\x81\x81\x81\x81\x81";
    const std::span<const uint8> bytes = AsBytes({SCANLINE, sizeof(SCANLINE) - 1});
    DecodedLightingImage image;
    std::string_view message;
    REQUIRE(DecodeLightingImage("run.hdr", {bytes.data(), bytes.size()}, image, message) == ImageResult::Ok);
    REQUIRE(image.Rgb.GetSize() == 8 * LIGHTING_IMAGE_CHANNEL_COUNT);
    CHECK(image.Rgb[0] == 0.0F);
    CHECK(image.Rgb[1] == 0.0F);
    CHECK(image.Rgb[2] == 0.0F);
    for (usize i = LIGHTING_IMAGE_CHANNEL_COUNT; i < image.Rgb.GetSize(); i += LIGHTING_IMAGE_CHANNEL_COUNT)
    {
        CHECK(image.Rgb[i] == 128.5F / 128.0F);
        CHECK(image.Rgb[i + 1] == 0.5F / 128.0F);
        CHECK(image.Rgb[i + 2] == 255.5F / 128.0F);
    }
}

TEST_CASE("Companion lighting images use the caller's retained byte budget", "[scene_cook][images][environment]")
{
    const std::string bytes = ReadFileText(GetFixture("images/ramp.hdr"));
    constexpr usize SOURCE_PIXELS = FIXTURE_WIDTH * FIXTURE_HEIGHT;
    constexpr usize SOURCE_BYTES = SOURCE_PIXELS * LIGHTING_IMAGE_CHANNEL_COUNT * sizeof(float32);
    constexpr usize REDUCED_BYTES = SOURCE_BYTES / 4;
    DecodedLightingImage full;
    DecodedLightingImage reduced;
    std::string_view message;
    REQUIRE(DecodeLightingImage("ramp.hdr", {AsBytes(bytes).data(), bytes.size()}, full, message, true, SOURCE_BYTES) ==
            ImageResult::Ok);
    REQUIRE(
        DecodeLightingImage("ramp.hdr", {AsBytes(bytes).data(), bytes.size()}, reduced, message, true, REDUCED_BYTES) ==
        ImageResult::Ok);
    CHECK(full.Width == FIXTURE_WIDTH);
    CHECK(full.Height == FIXTURE_HEIGHT);
    CHECK(reduced.Width == FIXTURE_WIDTH / 2);
    CHECK(reduced.Height == FIXTURE_HEIGHT / 2);
    for (usize channel = 0; channel < LIGHTING_IMAGE_CHANNEL_COUNT; ++channel)
    {
        ludus::foundation::float64 fullSum = 0;
        ludus::foundation::float64 reducedSum = 0;
        for (usize sample = channel; sample < full.Rgb.GetSize(); sample += LIGHTING_IMAGE_CHANNEL_COUNT)
        {
            fullSum += static_cast<ludus::foundation::float64>(full.Rgb[sample]);
        }
        for (usize sample = channel; sample < reduced.Rgb.GetSize(); sample += LIGHTING_IMAGE_CHANNEL_COUNT)
        {
            reducedSum += static_cast<ludus::foundation::float64>(reduced.Rgb[sample]);
        }
        CHECK(std::abs(fullSum - reducedSum * 4) < 1e-5);
    }
    CHECK(DecodeLightingImage("ramp.hdr", {AsBytes(bytes).data(), bytes.size()}, reduced, message, true, 0) ==
          ImageResult::Invalid);
    CHECK(reduced.Width == FIXTURE_WIDTH / 2);
}

TEST_CASE("JPEG baseline and progressive match an independent decoder", "[scene_cook][images]")
{
    // Reference pixels decoded by Pillow; IDCT rounding may differ by a few levels.
    struct Probe
    {
        uint32 X;
        uint32 Y;
        int Rgb[3];
    };
    const Probe probes[] = {{0, 0, {0, 0, 127}}, {15, 7, {239, 225, 128}}, {8, 4, {128, 128, 126}}};
    for (const char* name : {"images/gradient-baseline.jpg", "images/gradient-progressive.jpg"})
    {
        INFO(name);
        const std::string bytes = ReadFileText(GetFixture(name));
        DecodedImage image;
        std::string_view message;
        REQUIRE(DecodeImage(name, AsBytes(bytes), image, message) == ImageResult::Ok);
        REQUIRE(image.Width == 16);
        REQUIRE(image.Height == 8);
        CHECK(image.WasHighDynamicRange == false);
        for (const Probe& probe : probes)
        {
            for (uint32 c = 0; c < 3; ++c)
            {
                const int actual = image.Texels[(probe.Y * 16 + probe.X) * 4 + c];
                CHECK(std::abs(actual - probe.Rgb[c]) <= 4);
            }
            CHECK(image.Texels[(probe.Y * 16 + probe.X) * 4 + 3] == 255);
        }
        // Detection is by content: a misleading extension does not matter.
        DecodedImage renamed;
        CHECK(DecodeImage("texture.png", AsBytes(bytes), renamed, message) == ImageResult::Ok);
        CHECK(DecodeImage(name, AsBytes(std::string_view(bytes).substr(0, 40)), image, message) ==
              ImageResult::Invalid);
    }
}

namespace
{
/// Decode `bytes` and check that the decoder kept none of its own memory.
ImageResult DecodeReleasingMemory(std::string_view bytes, DecodedImage& outImage)
{
    std::string_view message;
    const ImageResult result = DecodeImage("image", AsBytes(bytes), outImage, message);
    CHECK(ludus_stbi_get_live_bytes() == 0);
    // A rejected image names the cause.
    CHECK((result == ImageResult::Ok || message.empty() == false));
    return result;
}

void AppendBigEndian(std::string& inoutBytes, uint32 value)
{
    for (const uint32 shift : {24U, 16U, 8U, 0U})
    {
        inoutBytes.push_back(static_cast<char>((value >> shift) & 0xFFU));
    }
}

/// Append a PNG chunk. The checksum stays zero because stb_image does not read it.
void AppendPngChunk(std::string& inoutBytes, std::string_view type, std::string_view data)
{
    AppendBigEndian(inoutBytes, static_cast<uint32>(data.size()));
    inoutBytes.append(type);
    inoutBytes.append(data);
    AppendBigEndian(inoutBytes, 0);
}

struct PngCase
{
    const char* Name;
    uint32 Width;
    uint8 Depth;
    uint8 ColourType;
    std::string_view Palette;
    std::string_view Transparency;
    /// One scanline without its filter byte.
    std::string_view Scanline;
    /// Expected RGBA8 texels; empty when the file must be rejected.
    std::string_view Expected;
};

/// One-row PNG whose zlib stream is a single stored block.
std::string MakePng(const PngCase& png)
{
    std::string header;
    AppendBigEndian(header, png.Width);
    AppendBigEndian(header, 1);
    header.push_back(static_cast<char>(png.Depth));
    header.push_back(static_cast<char>(png.ColourType));
    header.append(3, '\0');
    const uint32 length = static_cast<uint32>(png.Scanline.size()) + 1;
    std::string stream("\x78\x01\x01", 3);
    stream.push_back(static_cast<char>(length));
    stream.push_back('\0');
    stream.push_back(static_cast<char>(~length));
    stream.push_back('\xFF');
    stream.push_back('\0');
    stream.append(png.Scanline);
    AppendBigEndian(stream, 0);
    std::string bytes("\x89PNG\r\n\x1a\n", 8);
    AppendPngChunk(bytes, "IHDR", header);
    if (png.Palette.empty() == false)
    {
        AppendPngChunk(bytes, "PLTE", png.Palette);
    }
    if (png.Transparency.empty() == false)
    {
        AppendPngChunk(bytes, "tRNS", png.Transparency);
    }
    AppendPngChunk(bytes, "IDAT", stream);
    AppendPngChunk(bytes, "IEND", {});
    return bytes;
}

template <usize Size>
constexpr std::string_view Literal(const char (&text)[Size])
{
    return {text, Size - 1};
}
} // namespace

TEST_CASE("Progressive JPEG decodes to the same pixels as its baseline encoding", "[scene_cook][images]")
{
    // stb_image 2.34 as tagged rejects or corrupts these files: its end-of-data test ignores
    // the bits that are still buffered. Ludus pins a later revision with the fix.
    struct Pair
    {
        const char* Baseline;
        const char* Progressive;
    };
    for (const Pair& pair : {Pair{"images/pattern-baseline.jpg", "images/pattern-progressive.jpg"},
                             Pair{"images/pattern-restart-baseline.jpg", "images/pattern-restart-progressive.jpg"}})
    {
        INFO(pair.Progressive);
        DecodedImage baseline;
        DecodedImage progressive;
        REQUIRE(DecodeReleasingMemory(ReadFileText(GetFixture(pair.Baseline)), baseline) == ImageResult::Ok);
        REQUIRE(DecodeReleasingMemory(ReadFileText(GetFixture(pair.Progressive)), progressive) == ImageResult::Ok);
        REQUIRE(progressive.Width == baseline.Width);
        REQUIRE(progressive.Height == baseline.Height);
        REQUIRE(progressive.Texels.GetSize() == baseline.Texels.GetSize());
        usize differentBytes = 0;
        for (usize i = 0; i < baseline.Texels.GetSize(); ++i)
        {
            differentBytes += progressive.Texels[i] != baseline.Texels[i] ? 1 : 0;
        }
        CHECK(differentBytes == 0);
    }
}

TEST_CASE("Damaged JPEG data is rejected and releases decoder memory", "[scene_cook][images]")
{
    constexpr usize END_MARKER_BYTES = 2;
    for (const char* name : {"images/pattern-baseline.jpg",
                             "images/pattern-progressive.jpg",
                             "images/pattern-restart-baseline.jpg",
                             "images/pattern-restart-progressive.jpg"})
    {
        INFO(name);
        const std::string bytes = ReadFileText(GetFixture(name));
        const std::string_view complete(bytes);
        REQUIRE(complete.size() > END_MARKER_BYTES);
        DecodedImage image;
        // Every truncation fails, including one that removes only the end-of-image marker.
        usize acceptedTruncations = 0;
        for (usize length = 0; length < complete.size(); ++length)
        {
            acceptedTruncations += DecodeReleasingMemory(complete.substr(0, length), image) == ImageResult::Ok ? 1 : 0;
        }
        CHECK(acceptedTruncations == 0);
        // 0x02 is a reserved marker code.
        std::string reserved(complete.substr(0, complete.size() - END_MARKER_BYTES));
        reserved.append("\xFF\x02\x00\x02\xFF\xD9", 6);
        CHECK(DecodeReleasingMemory(reserved, image) == ImageResult::Invalid);
        // Bytes after the end-of-image marker stay harmless.
        CHECK(DecodeReleasingMemory(bytes + std::string(16, '\0'), image) == ImageResult::Ok);
        // A damaged byte may still decode. It must neither leak nor leave the declared bounds.
        for (usize i = 0; i < bytes.size(); ++i)
        {
            std::string damaged = bytes;
            damaged[i] = static_cast<char>(damaged[i] ^ 0x5A);
            (void)DecodeReleasingMemory(damaged, image);
        }
    }
}

TEST_CASE("PNG colour types and depths convert to RGBA8", "[scene_cook][images]")
{
    const PngCase cases[] = {
        {"1-bit gray",
         4,
         1,
         0,
         {},
         {},
         Literal("\xA0"),
         Literal("\xFF\xFF\xFF\xFF\x00\x00\x00\xFF\xFF\xFF\xFF\xFF\x00\x00\x00\xFF")},
        {"2-bit gray", 2, 2, 0, {}, {}, Literal("\x60"), Literal("\x55\x55\x55\xFF\xAA\xAA\xAA\xFF")},
        {"4-bit gray", 2, 4, 0, {}, {}, Literal("\x1E"), Literal("\x11\x11\x11\xFF\xEE\xEE\xEE\xFF")},
        {"8-bit gray with a transparent value",
         2,
         8,
         0,
         {},
         Literal("\x00\x07"),
         Literal("\x07\x08"),
         Literal("\x07\x07\x07\x00\x08\x08\x08\xFF")},
        {"16-bit gray", 1, 16, 0, {}, {}, Literal("\x12\xFF"), Literal("\x12\x12\x12\xFF")},
        {"8-bit gray and alpha", 1, 8, 4, {}, {}, Literal("\x20\x30"), Literal("\x20\x20\x20\x30")},
        {"8-bit RGB", 1, 8, 2, {}, {}, Literal("\x01\x02\x03"), Literal("\x01\x02\x03\xFF")},
        {"16-bit RGBA", 1, 16, 6, {}, {}, Literal("\x11\x00\x22\x00\x33\x00\x44\x00"), Literal("\x11\x22\x33\x44")},
        {"2-bit palette with partial transparency",
         2,
         2,
         3,
         Literal("\x01\x02\x03\x04\x05\x06"),
         Literal("\x40"),
         Literal("\x10"),
         Literal("\x01\x02\x03\x40\x04\x05\x06\xFF")},
        {"4-bit RGB is not a PNG format", 1, 4, 2, {}, {}, Literal("\x12\x30"), {}},
        {"16-bit palette is not a PNG format", 1, 16, 3, Literal("\x01\x02\x03"), {}, Literal("\x00\x00"), {}},
        {"palette image without a palette", 1, 8, 3, {}, {}, Literal("\x00"), {}},
        {"scanline shorter than the declared width", 4, 8, 2, {}, {}, Literal("\x01\x02\x03"), {}},
    };
    for (const PngCase& png : cases)
    {
        INFO(png.Name);
        DecodedImage image;
        const ImageResult result = DecodeReleasingMemory(MakePng(png), image);
        if (png.Expected.empty() == true)
        {
            CHECK(result == ImageResult::Invalid);
            continue;
        }
        REQUIRE(result == ImageResult::Ok);
        CHECK(image.Width == png.Width);
        CHECK(image.Height == 1);
        REQUIRE(image.Texels.GetSize() == png.Expected.size());
        for (usize i = 0; i < png.Expected.size(); ++i)
        {
            INFO("byte " << i);
            CHECK(image.Texels[i] == static_cast<uint8>(png.Expected[i]));
        }
    }
}

TEST_CASE("Radiance images may change from RLE to flat scanlines", "[scene_cook][images]")
{
    constexpr usize WIDTH = 8;
    std::string bytes(Literal("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 8\n"
                              "\x02\x02\x00\x08"
                              "\x88\x10\x88\x20\x88\x30\x88\x88"));
    for (usize x = 0; x < WIDTH; ++x)
    {
        bytes.append(Literal("\x40\x50\x60\x88"));
    }
    DecodedLightingImage image;
    std::string_view message;
    REQUIRE(DecodeLightingImage("mixed.hdr", {AsBytes(bytes).data(), bytes.size()}, image, message) == ImageResult::Ok);
    CHECK(ludus_stbi_get_live_bytes() == 0);
    REQUIRE(image.Height == 2);
    REQUIRE(image.Rgb.GetSize() == WIDTH * 2 * LIGHTING_IMAGE_CHANNEL_COUNT);
    // The shared exponent 0x88 makes one mantissa step 1.0; values are bin centres.
    const float32 rows[2][LIGHTING_IMAGE_CHANNEL_COUNT] = {{16.5F, 32.5F, 48.5F}, {64.5F, 80.5F, 96.5F}};
    for (usize i = 0; i < image.Rgb.GetSize(); ++i)
    {
        INFO("value " << i);
        CHECK(image.Rgb[i] == rows[i / (WIDTH * LIGHTING_IMAGE_CHANNEL_COUNT)][i % LIGHTING_IMAGE_CHANNEL_COUNT]);
    }
}

TEST_CASE("The stb_image allocator accounts for every live byte", "[scene_cook][images]")
{
    constexpr usize SMALL_BYTES = 100;
    constexpr usize LARGE_BYTES = 1000;
    REQUIRE(ludus_stbi_get_live_bytes() == 0);
    // Requests above the live limit, and sizes that would overflow with the header, fail unaccounted.
    for (const usize size : {LUDUS_STBI_MAX_LIVE_BYTES, LUDUS_STBI_MAX_LIVE_BYTES + 1, ~usize{0}})
    {
        CHECK(ludus_stbi_malloc(size) == nullptr);
        CHECK(ludus_stbi_get_live_bytes() == 0);
    }
    void* blockOrNull = ludus_stbi_malloc(SMALL_BYTES);
    REQUIRE(blockOrNull != nullptr);
    CHECK(ludus_stbi_get_live_bytes() == SMALL_BYTES);
    static_cast<uint8*>(blockOrNull)[SMALL_BYTES - 1] = 7;
    // A refused growth leaves the block and its accounting intact.
    CHECK(ludus_stbi_realloc(blockOrNull, LUDUS_STBI_MAX_LIVE_BYTES) == nullptr);
    CHECK(ludus_stbi_get_live_bytes() == SMALL_BYTES);
    void* grownOrNull = ludus_stbi_realloc(blockOrNull, LARGE_BYTES);
    REQUIRE(grownOrNull != nullptr);
    CHECK(static_cast<uint8*>(grownOrNull)[SMALL_BYTES - 1] == 7);
    CHECK(ludus_stbi_get_live_bytes() == LARGE_BYTES);
    ludus_stbi_free(grownOrNull);
    CHECK(ludus_stbi_get_live_bytes() == 0);
}
