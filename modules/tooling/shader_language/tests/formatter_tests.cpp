#include "formatter_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using ludus::tooling::shader_language::Status;
using ludus::tooling::shader_language::test::FormatText;
using ludus::tooling::shader_language::test::SpellTokens;

/// Format `input`, require `expected`, and check that only whitespace changed and that the result
/// is a fixed point.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireFormatted(std::string_view input, std::string_view expected)
{
    Status status = Status::InvalidRequest;
    const std::string formatted = FormatText(input, status);
    INFO("input:\n" << input << "\nformatted:\n" << formatted);
    REQUIRE(status == Status::Ready);
    CHECK(formatted == expected);
    CHECK(SpellTokens(formatted) == SpellTokens(input));
    Status again = Status::InvalidRequest;
    CHECK(FormatText(formatted, again) == formatted);
    CHECK(again == Status::Ready);
}

constexpr std::string_view MESSY = R"(#pragma once
#include "common.luslh"
#if MODE == 1
#define SCALE(x) ((x) * 2)
#else
#  define SCALE(x) (x)
#endif
static const uint32 COUNT=4;   // number of taps
struct Tap{float32 Weight;float32x2 OffsetPixel = 0;};
[stage(compute),threads(8,8,1)]
void Main(in uint32x3 id:DispatchThreadId){
float32 sum=0;


for(uint32 i=0;i<COUNT;i++){sum+=-Weights[i]*SCALE(i);}
if(sum>1&&id.x==0){sum=1;}else{sum=0;}
switch(mode){case Mode::Off: sum = 0; break;
default: break;}
Texture2D<float32x4> t;
Hit hit={.PositionWorld=p,.Count=1};
Trace(scene,ray=r,outRadiance=out radiance);
do{sum-=1;}while(sum>0);
/* block
   comment */
}
)";

constexpr std::string_view CANONICAL = R"(#pragma once
#include "common.luslh"
#if MODE == 1
#    define SCALE(x) ((x) * 2)
#else
#    define SCALE(x) (x)
#endif
static const uint32 COUNT = 4; // number of taps
struct Tap
{
    float32 Weight;
    float32x2 OffsetPixel = 0;
};
[stage(compute), threads(8, 8, 1)]
void Main(in uint32x3 id : DispatchThreadId)
{
    float32 sum = 0;

    for (uint32 i = 0; i < COUNT; i++)
    {
        sum += -Weights[i] * SCALE(i);
    }
    if (sum > 1 && id.x == 0)
    {
        sum = 1;
    }
    else
    {
        sum = 0;
    }
    switch (mode)
    {
        case Mode::Off:
            sum = 0;
            break;
        default:
            break;
    }
    Texture2D<float32x4> t;
    Hit hit = { .PositionWorld = p, .Count = 1 };
    Trace(scene, ray = r, outRadiance = out radiance);
    do
    {
        sum -= 1;
    } while (sum > 0);
    /* block
   comment */
}
)";
} // namespace

TEST_CASE("LUSL formatter produces the canonical layout", "[shader-language][formatter]")
{
    RequireFormatted(MESSY, CANONICAL);
    RequireFormatted(CANONICAL, CANONICAL);
}

TEST_CASE("LUSL formatter aligns continued lines and keeps author line breaks", "[shader-language][formatter]")
{
    RequireFormatted("float32 Mix(in float32 a,\nin float32 b);\n",
                     "float32 Mix(in float32 a,\n            in float32 b);\n");
    RequireFormatted("float32 Mix(\nin float32 a, in float32 b);\n",
                     "float32 Mix(\n    in float32 a, in float32 b);\n");
    RequireFormatted("void F()\n{\nx = a +\nb;\nif (x)\n{\nreturn;\n}\n}\n",
                     "void F()\n{\n    x = a +\n        b;\n    if (x)\n    {\n        return;\n    }\n}\n");
    RequireFormatted("void F() { a = 1; b = 2; }", "void F()\n{\n    a = 1;\n    b = 2;\n}\n");
}

TEST_CASE("LUSL formatter indents an unbraced body without adding braces", "[shader-language][formatter]")
{
    // Deliberately unbraced: formatting changes whitespace only, so the missing block stays the author's fix.
    RequireFormatted("void F()\n{\nif (x)\nreturn;\n}\n", "void F()\n{\n    if (x)\n        return;\n}\n");
}

TEST_CASE("LUSL formatter keeps const parameter qualifiers", "[shader-language][formatter]")
{
    RequireFormatted(
        "float32x3 Shade(const   float32x3 normalWorld,const in  uniform uint32 mode){return normalWorld;}",
        "float32x3 Shade(const float32x3 normalWorld, const in uniform uint32 mode)\n{\n"
        "    return normalWorld;\n}\n");
    RequireFormatted("float32 Mix(const in float32 a,\nconst float32 b);\n",
                     "float32 Mix(const in float32 a,\n            const float32 b);\n");
}

TEST_CASE("LUSL formatter keeps output initializers", "[shader-language][formatter]")
{
    RequireFormatted("bool TryAccept(in Ray candidate,in float32 scale=1.0, // input\n"
                     "out Ray outRay=0, /* fallback */ out uint32 outTriangle=NO_TRIANGLE,\n"
                     "out Ray outUnit={.Range=1.0})\n{\nreturn false;\n}\n",
                     "bool TryAccept(in Ray candidate, in float32 scale = 1.0, // input\n"
                     "               out Ray outRay = 0, /* fallback */ out uint32 outTriangle = NO_TRIANGLE,\n"
                     "               out Ray outUnit = { .Range = 1.0 })\n{\n    return false;\n}\n");
    RequireFormatted("bool TryAcceptSample(in float32 scale=1, // defaulted input\n"
                     "out Ray ray=0, /* entry value */ out float32 plain,\n"
                     "inout RayQueryContext queries)\n{\n"
                     "plain=scale; // body write\nreturn true;\n}\n",
                     "bool TryAcceptSample(in float32 scale = 1, // defaulted input\n"
                     "                     out Ray ray = 0, /* entry value */ out float32 plain,\n"
                     "                     inout RayQueryContext queries)\n{\n"
                     "    plain = scale; // body write\n    return true;\n}\n");
}

TEST_CASE("LUSL formatter spaces operators by role", "[shader-language][formatter]")
{
    RequireFormatted("x=-y*~z-(+w);", "x = -y * ~z - (+w);\n");
    RequireFormatted("return -a;", "return -a;\n");
    RequireFormatted("x=a[i]-b(c)-d.e;", "x = a[i] - b(c) - d.e;\n");
    RequireFormatted("x=A::B;y=float32x3(1.0);", "x = A::B;\ny = float32x3(1.0);\n");
    RequireFormatted("x=y<z;w=c?a:b;", "x = y < z;\nw = c ? a : b;\n");
    RequireFormatted("Outer<Inner<float32>> q;", "Outer<Inner<float32>> q;\n");
    RequireFormatted("template<Material M> float32 F();", "template <Material M> float32 F();\n");
    RequireFormatted("Hit h={};", "Hit h = {};\n");
    RequireFormatted("[[fallthrough]];", "[[fallthrough]];\n");
    RequireFormatted("i ++;-- j;", "i++;\n--j;\n");
}

TEST_CASE("LUSL formatter spaces argument bindings", "[shader-language][formatter]")
{
    RequireFormatted("void F()\n{\nLoad(key=id,value=>values[i-1],state<=>state,range=-1);\n}\n",
                     "void F()\n{\n    Load(key = id, value => values[i - 1], state <=> state, range = -1);\n}\n");
}

TEST_CASE("LUSL formatter aligns the equals signs of multiline bindings", "[shader-language][formatter]")
{
    // The `=` characters line up, so the `<` of `<=>` stands one column before them.
    RequireFormatted("void F()\n{\nFail(\nqueries<=>queries,\nreason=INVALID,\narea=>sensorArea);\n}\n",
                     "void F()\n{\n    Fail(\n        queries <=> queries,\n        reason   = INVALID,\n"
                     "        area     => sensorArea);\n}\n");
    // The first argument may follow the parenthesis.
    RequireFormatted("Fail(queries <=> queries,\nreason = INVALID);\n",
                     "Fail(queries <=> queries,\n     reason   = INVALID);\n");
    // A call on one line, and a single binding, have nothing to align.
    RequireFormatted("Fail(queries  <=>  queries, reason   = INVALID);\n",
                     "Fail(queries <=> queries, reason = INVALID);\n");
    RequireFormatted("Fail(\nqueries   <=> queries);\n", "Fail(\n    queries <=> queries);\n");
    // Arguments that share a line keep single spaces; those that start one are aligned.
    RequireFormatted("Fail(\na = 1, bcd = 2,\nlonger => x);\n", "Fail(\n    a      = 1, bcd = 2,\n    longer => x);\n");
    RequireFormatted("x = Pick<float32, 4>(\na = 1,\nlonger => y);\n",
                     "x = Pick<float32, 4>(\n    a      = 1,\n    longer => y);\n");
}

TEST_CASE("LUSL formatter aligns bindings around comments, wrapped values and nested calls",
          "[shader-language][formatter]")
{
    RequireFormatted("Fail( // why\nqueries <=> queries, // state\n/* code */\nreason = INVALID, /* last */\n"
                     "area => sensorArea);\n",
                     "Fail( // why\n     queries <=> queries, // state\n     /* code */\n     reason   = INVALID, "
                     "/* last */\n     area     => sensorArea);\n");
    // A nested call aligns on its own, and its continuation lines follow the padded value.
    RequireFormatted("Outer(\nlongLabel = 1,\na = Inner(x = 1,\nlong => y),\nb = p +\nq);\n",
                     "Outer(\n    longLabel = 1,\n    a         = Inner(x    = 1,\n                      long => y),\n"
                     "    b         = p +\n    q);\n");
    RequireFormatted("Fail(\na = 1,\n#if WIDE\nlonger = 2,\n#endif\nb => c);\n",
                     "Fail(\n    a      = 1,\n#if WIDE\n    longer = 2,\n#endif\n    b      => c);\n");
}

TEST_CASE("LUSL formatter leaves other equals signs and comparisons unaligned", "[shader-language][formatter]")
{
    RequireFormatted("Test(\na <= limit,\nlonger >= limit,\nb == c,\nPair<d, e>(f));\n",
                     "Test(\n    a <= limit,\n    longer >= limit,\n    b == c,\n    Pair<d, e>(f));\n");
    RequireFormatted("Test(\na = b <= limit,\nlonger = c >= limit);\n",
                     "Test(\n    a      = b <= limit,\n    longer = c >= limit);\n");
    RequireFormatted("for (i = 0,\nlonger = 1; i < 2; ++i)\nx = 1;\n",
                     "for (i = 0,\n     longer = 1; i < 2; ++i)\n    x = 1;\n");
    RequireFormatted("void F(in float32 a = 1,\nin float32 longer = 2);\n",
                     "void F(in float32 a = 1,\n       in float32 longer = 2);\n");
    RequireFormatted("a = 1;\nlonger = 2;\n", "a = 1;\nlonger = 2;\n");
}

TEST_CASE("LUSL formatter puts a multiline initializer's brace on its own line", "[shader-language][formatter]")
{
    // The repository's initializer rule: `=` ends the line, `{` and `};` align with the statement,
    // members are indented one level, and one-line lists stay on one line.
    constexpr std::string_view LAYOUT =
        "void F()\n{\n    Pair p =\n    {\n        .A = 1,\n        .B = 2,\n    };\n}\n";
    RequireFormatted("void F()\n{\nPair p = {\n.A = 1,\n.B = 2,\n};\n}\n", LAYOUT);
    RequireFormatted("void F()\n{\n    Pair p =\n        {\n    .A = 1,\n            .B = 2,\n        };\n}\n", LAYOUT);
    RequireFormatted(LAYOUT, LAYOUT);
    RequireFormatted("Pair p = {.A = 1, .B = 2};", "Pair p = { .A = 1, .B = 2 };\n");
    // Nested lists follow the same rule at their own member's indentation.
    RequireFormatted("Outer o = {\n.Inner = {\n.A = 1,\n},\n};\n",
                     "Outer o =\n{\n    .Inner =\n    {\n        .A = 1,\n    },\n};\n");
}

TEST_CASE("LUSL formatter starts each enumerator on its own line", "[shader-language][formatter]")
{
    constexpr std::string_view LAYOUT = "enum class Mode : uint32\n{\n    Off = 0,\n    On = 1,\n    Auto = "
                                        "2,\n};\nuint32 x = Pick(1,\n                2);\n";
    RequireFormatted("enum class Mode : uint32\n{\nOff = 0,\nOn = 1,\n    Auto = 2,\n};\nuint32 x = Pick(1,\n2);\n",
                     LAYOUT);
    RequireFormatted(LAYOUT, LAYOUT);
}

TEST_CASE("LUSL formatter keeps comments, blank lines and directives", "[shader-language][formatter]")
{
    RequireFormatted("// header\n\n\n\nx = 1; /* a */ // b\n", "// header\n\nx = 1; /* a */ // b\n");
    RequireFormatted("#if A\n#if B\n#define X 1\n#endif\n#endif\n",
                     "#if A\n#    if B\n#        define X 1\n#    endif\n#endif\n");
    RequireFormatted("#define LONG(a) a + \\\n    a\nx = LONG(1);\n", "#define LONG(a) a + \\\n    a\nx = LONG(1);\n");
    RequireFormatted("void F()\n{\n\n    x = 1;\n\n}\n", "void F()\n{\n    x = 1;\n}\n");
    RequireFormatted("", "");
}

TEST_CASE("LUSL formatter lays out braced control flow without blank lines between arms",
          "[shader-language][formatter]")
{
    constexpr std::string_view INPUT = R"(void F(bool isUseTint, float32 distance, float32 maximumDistance)
{
if (distance <= 0.0) { return; } else if (distance > maximumDistance) { // limit
return;
} else { return; }
[unroll] for (uint32 i = 0; i < COUNT; ++i) { sum += i; }
#if HAS_TINT != 0
if (isUseTint == true) { color = tint; }
else
#endif
{ color = float32x3(1); }
}
)";
    constexpr std::string_view EXPECTED = R"(void F(bool isUseTint, float32 distance, float32 maximumDistance)
{
    if (distance <= 0.0)
    {
        return;
    }
    else if (distance > maximumDistance)
    { // limit
        return;
    }
    else
    {
        return;
    }
    [unroll] for (uint32 i = 0; i < COUNT; ++i)
    {
        sum += i;
    }
#if HAS_TINT != 0
    if (isUseTint == true)
    {
        color = tint;
    }
    else
#endif
    {
        color = float32x3(1);
    }
}
)";
    RequireFormatted(INPUT, EXPECTED);
}

TEST_CASE("LUSL formatter survives a case label left open across its switch", "[shader-language][formatter]")
{
    // Found by the front-end fuzzer: the label's ':' arrives after the switch body has closed.
    Status status = Status::InvalidRequest;
    const std::string_view source = "switch (x) { case } : y;\ncase ; = } ;\n";
    const std::string formatted = FormatText(source, status);
    CHECK(status == Status::Ready);
    CHECK(SpellTokens(formatted) == SpellTokens(source));
    Status again = Status::InvalidRequest;
    CHECK(FormatText(formatted, again) == formatted);
}

TEST_CASE("LUSL formatter rejects sources it cannot lex", "[shader-language][formatter]")
{
    Status status = Status::Ready;
    CHECK(FormatText("x = 1; /* open", status).empty() == true);
    CHECK(status == Status::Failed);
    CHECK(FormatText("x = \"open;\n", status).empty() == true);
    CHECK(status == Status::Failed);
    CHECK(FormatText(std::string_view("a\0b", 3), status).empty() == true);
    CHECK(status == Status::InvalidRequest);
    CHECK(FormatText("x = \xff;", status).empty() == true);
    CHECK(status == Status::InvalidRequest);
}
