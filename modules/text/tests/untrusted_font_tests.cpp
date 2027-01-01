// Bounded rejection of font bytes that FreeType parses before Ludus can inspect the face. LoadFont passes caller
// bytes to every enabled FreeType driver, so these cases reach the CID-keyed Type 1 driver as well as TrueType.
//
// Thanks to Adobe Systems, "Adobe CMap and CIDFont Files Specification" (Technical Note #5014), for the CIDFont
// layout, and to the FreeType Project, docs/CHANGES and src/cid/cidload.c (2.15.0), for the limit on overlapping
// subroutine data that the last CID case checks: https://github.com/freetype/freetype/blob/VER-2-15-0/docs/CHANGES

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/text/font_system.h>

#include "fixture_support.h"

#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string>

using namespace ludus::text;
using ludus::foundation::Array;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using ludus::text::test::LatinFont;
using ludus::text::test::LoadFixtureFont;

namespace
{
struct SystemGuard
{
    FontSystem* SystemOrNull = nullptr;
    SystemGuard()
    {
        REQUIRE(CreateFontSystem(FontSystemConfig{}, &SystemOrNull) == Status::Ok);
    }
    ~SystemGuard()
    {
        (void)DestroyFontSystem(SystemOrNull);
    }
};

/// Binary bytes after StartData: a one-glyph CID map, a subroutine map at SUBROUTINE_MAP_OFFSET, then padding.
constexpr uint32 CID_DATA_BYTES = 8192;
constexpr uint32 SUBROUTINE_MAP_OFFSET = 16;

/// Build a synthetic CID-keyed font whose dictionaries all name the same subroutine, which spans the whole data
/// section. One dictionary is a valid font. Each further one makes the driver copy the same bytes again.
Array<uint8> MakeCidFont(uint32 dictionaryCount)
{
    std::string text = "%!PS-Adobe-3.0 Resource-CIDFont\n"
                       "/CIDFontName /LudusSynthetic def\n"
                       "/CIDFontType 0 def\n"
                       "/FontBBox {0 0 1000 1000} def\n"
                       "/CIDMapOffset 0 def\n"
                       "/FDBytes 1 def\n"
                       "/GDBytes 2 def\n"
                       "/CIDCount 1 def\n";
    text += "/FDArray " + std::to_string(dictionaryCount) + " array\n";
    for (uint32 i = 0; i < dictionaryCount; ++i)
    {
        text += "dup " + std::to_string(i) + "\n%ADOBeginFontDict\n8 dict begin\n";
        text += "/FontMatrix [0.001 0 0 0.001 0 0] def\n";
        text += "/SubrMapOffset " + std::to_string(SUBROUTINE_MAP_OFFSET) + " def\n";
        text += "/SDBytes 2 def\n/SubrCount 1 def\n";
        text += "/Private 2 dict dup begin\n/lenIV -1 def\nend def\n";
        text += "currentdict end\n%ADOEndFontDict\nput\n";
    }
    text += "def\n(Binary) " + std::to_string(CID_DATA_BYTES) + " StartData ";

    const usize dataOffset = text.size();
    text.resize(dataOffset + CID_DATA_BYTES, '\0');
    // Big-endian offsets of the only subroutine: [0, CID_DATA_BYTES).
    text[dataOffset + SUBROUTINE_MAP_OFFSET + 2] = static_cast<char>(CID_DATA_BYTES >> 8U);
    text[dataOffset + SUBROUTINE_MAP_OFFSET + 3] = static_cast<char>(CID_DATA_BYTES & 0xFFU);

    Array<uint8> bytes;
    for (const char character : text)
    {
        bytes.Add(static_cast<uint8>(character));
    }
    return bytes;
}

/// A rejected font must leave the output clear, no bytes owned and the system able to load a good font.
void CheckRejected(FontSystem* system, std::span<const uint8> bytes)
{
    FontId font{ .Value = 1 };
    CHECK(LoadFont(system, bytes, 0, &font) == Status::UnsupportedFont);
    CHECK(font.IsValid() == false);
    CHECK(GetCounters(system).LoadedFonts == 0);
    CHECK(GetCounters(system).OwnedFontBytes == 0);

    const Array<uint8> latin = LoadFixtureFont(LatinFont());
    REQUIRE(latin.IsEmpty() == false);
    REQUIRE(LoadFont(system, latin, 0, &font) == Status::Ok);
    CHECK(UnloadFont(system, font) == Status::Ok);
}
} // namespace

TEST_CASE("The CID driver loads a well-formed CID-keyed font", "[text][untrusted]")
{
    // The rejection cases below mean nothing if the synthetic font never reaches this driver.
    SystemGuard guard;
    FontId font;
    REQUIRE(LoadFont(guard.SystemOrNull, MakeCidFont(1), 0, &font) == Status::Ok);
    uint32 glyphCount = 0;
    REQUIRE(GetGlyphCount(guard.SystemOrNull, font, &glyphCount) == Status::Ok);
    CHECK(glyphCount == 1);
}

TEST_CASE("A CID-keyed font cannot make the driver copy its bytes many times over", "[text][untrusted]")
{
    SystemGuard guard;
    CheckRejected(guard.SystemOrNull, MakeCidFont(32));
}

TEST_CASE("Truncated and unrecognized fonts are rejected without changing the system", "[text][untrusted]")
{
    SystemGuard guard;
    const Array<uint8> latin = LoadFixtureFont(LatinFont());
    const Array<uint8> cid = MakeCidFont(1);
    REQUIRE(latin.GetSize() > 1024);
    const std::span<const uint8> latinBytes(latin.GetData(), latin.GetSize());
    const std::span<const uint8> cidBytes(cid.GetData(), cid.GetSize());

    for (const usize size : {usize{1}, usize{4}, usize{12}, usize{64}, usize{1024}})
    {
        CAPTURE(size);
        CheckRejected(guard.SystemOrNull, latinBytes.first(size));
    }
    for (const usize size : {usize{16}, usize{31}, usize{200}, cid.GetSize() - CID_DATA_BYTES})
    {
        CAPTURE(size);
        CheckRejected(guard.SystemOrNull, cidBytes.first(size));
    }
}
