#include "internal/code_json_strings.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QList>
#include <QString>
#include <QStringView>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
/// The string at `pointer`, or a default one with an empty pointer.
[[nodiscard]] CodeJsonString FindString(const QList<CodeJsonString>& strings, const QString& pointer)
{
    for (const CodeJsonString& string : strings)
    {
        if (string.Pointer == pointer)
        {
            return string;
        }
    }
    return {};
}
} // namespace

TEST_CASE("JSON string values carry their pointers, ranges and decoded values", "[editor][text][references]")
{
    const QString text = QStringLiteral("{\"version\": 1, \"configurations\": [\n"
                                        "  {\"id\": \"A\", \"nodes\": [{\"kind\": \"Subgraph\", \"asset\": "
                                        "\"x.lurender.json\"}, {\"id\": \"b\\\"q\"}]}\n"
                                        "], \"a/b\": {\"~\": \"\\u00e9\\n\"}, \"default\": \"A\"}");
    const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
    // Keys are not values.
    REQUIRE(strings.size() == 6);
    const CodeJsonString asset = FindString(strings, QStringLiteral("/configurations/0/nodes/0/asset"));
    CHECK(asset.Value == QStringLiteral("x.lurender.json"));
    CHECK(QStringView(text).sliced(asset.Start, asset.End - asset.Start) == QStringView(u"x.lurender.json"));
    CHECK(asset.IsTerminated == true);
    CHECK(FindString(strings, QStringLiteral("/configurations/0/nodes/0/kind")).Value == QStringLiteral("Subgraph"));
    const CodeJsonString escaped = FindString(strings, QStringLiteral("/configurations/0/nodes/1/id"));
    CHECK(escaped.Value == QStringLiteral("b\"q"));
    CHECK(escaped.End - escaped.Start == 4);
    // RFC 6901 escapes '/' as ~1 and '~' as ~0 in pointer segments.
    CHECK(FindString(strings, QStringLiteral("/a~1b/~0")).Value == QStringLiteral("é\n"));
    CHECK(FindString(strings, QStringLiteral("/default")).Value == QStringLiteral("A"));
    CHECK(FindString(strings, QStringLiteral("/configurations/0/id")).Value == QStringLiteral("A"));
}

TEST_CASE("JSON strings tolerate an edit in progress", "[editor][text][references]")
{
    // The author is still typing the value: it ends at its line, and later values still report.
    const QString text = QStringLiteral("{\"nodes\": [{\"asset\": \"ras\n}, {\"asset\": \"\U0001F600.json\"}]}");
    const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
    REQUIRE(strings.size() == 2);
    CHECK(strings.at(0).Pointer == QStringLiteral("/nodes/0/asset"));
    CHECK(strings.at(0).Value == QStringLiteral("ras"));
    CHECK(strings.at(0).IsTerminated == false);
    CHECK(strings.at(0).End == text.indexOf(QLatin1Char('\n')));
    // UTF-16 offsets: the emoji is two units.
    CHECK(strings.at(1).Pointer == QStringLiteral("/nodes/1/asset"));
    CHECK(strings.at(1).End - strings.at(1).Start == 7);

    // Containers past the depth limit are skipped; the scan resumes after them.
    QString deep = QStringLiteral("{\"deep\": ");
    for (int32 depth = 0; depth < CODE_JSON_MAX_DEPTH + 1; ++depth)
    {
        deep += QLatin1Char('[');
    }
    deep += QStringLiteral("\"hidden\"");
    for (int32 depth = 0; depth < CODE_JSON_MAX_DEPTH + 1; ++depth)
    {
        deep += QLatin1Char(']');
    }
    deep += QStringLiteral(", \"after\": \"shown\"}");
    const QList<CodeJsonString> bounded = FindCodeJsonStrings(deep);
    REQUIRE(bounded.size() == 1);
    CHECK(bounded.first().Pointer == QStringLiteral("/after"));
}

TEST_CASE("JSON pointer patterns, parents and string escapes", "[editor][text][references]")
{
    CHECK(IsCodeJsonPointerMatch(u"/configurations/0/nodes/2/asset", u"/configurations/*/nodes/*/asset") == true);
    CHECK(IsCodeJsonPointerMatch(u"/configurations/0/nodes/asset", u"/configurations/*/nodes/*/asset") == false);
    CHECK(IsCodeJsonPointerMatch(u"/default", u"/default") == true);
    CHECK(GetCodeJsonParentPointer(QStringLiteral("/a/0/b")) == QStringLiteral("/a/0"));
    CHECK(GetCodeJsonParentPointer(QStringLiteral("/a")).isEmpty() == true);
    CHECK(EscapeCodeJsonString(QStringLiteral("a\"b\\c\nd\x01")) == QStringLiteral("a\\\"b\\\\c\\nd\\u0001"));
    CHECK(EscapeCodeJsonString(QStringLiteral("main_shaders/color.slang")) ==
          QStringLiteral("main_shaders/color.slang"));
}
