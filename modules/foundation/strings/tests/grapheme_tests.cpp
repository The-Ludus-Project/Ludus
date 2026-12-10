#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/grapheme.hpp>

#include "internal/utf8_sequence.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;

TEST_CASE("Unicode 17 default extended grapheme conformance", "[foundation][strings][grapheme]")
{
    std::ifstream fixture(LUDUS_GRAPHEME_TEST_FIXTURE);
    REQUIRE(fixture.is_open());
    std::string line;
    usize lineNumber = 0;
    usize caseCount = 0;
    while (std::getline(fixture, line))
    {
        ++lineNumber;
        if (line.empty() || line.front() == '#')
        {
            continue;
        }
        CAPTURE(lineNumber, line);
        std::istringstream words(line);
        std::string token;
        std::string text;
        core::Array<usize> boundaries;
        while (words >> token)
        {
            if (token == "\u00F7")
            {
                boundaries.Add(text.size());
            }
            else if (token != "\u00D7")
            {
                const uint32 scalar = static_cast<uint32>(std::stoul(token, nullptr, 16));
                char units[detail::UTF8_FOUR_BYTE_LENGTH];
                detail::EncodeUtf8Scalar(scalar, units);
                text.append(units, detail::GetUtf8EncodedLength(scalar));
            }
        }
        Utf8View validated;
        usize errorOffset = 0;
        REQUIRE(ValidateUtf8(text, validated, errorOffset) == StringStatus::Ok);
        REQUIRE(boundaries.GetSize() >= 2);
        for (usize cluster = 1; cluster < boundaries.GetSize(); ++cluster)
        {
            for (usize offset = boundaries[cluster - 1]; offset < boundaries[cluster]; ++offset)
            {
                const GraphemeBoundaries actual = FindGraphemeBoundaries(validated, offset);
                CHECK(actual.AtOrBefore == boundaries[cluster - 1]);
                CHECK(actual.Next == boundaries[cluster]);
            }
        }
        CHECK(FindGraphemeBoundaries(validated, text.size()).Next == text.size());
        ++caseCount;
    }
    CHECK(caseCount == 766);
}
} // namespace
