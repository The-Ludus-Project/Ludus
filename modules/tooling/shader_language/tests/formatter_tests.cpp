#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

#include "formatter_test_support.hpp"
#include "preprocessor_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using ludus::tooling::shader_language::Status;
using ludus::tooling::shader_language::test::FormatText;
using ludus::tooling::shader_language::test::SpellTokens;

using namespace ludus::tooling::shader_language;
using namespace ludus::foundation;

/// Check spellings, the edits a document client applies, and a second pass with no edits.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireFormatted(std::string_view input,
                      std::string_view expected,
                      std::string_view limit = {},
                      bool shouldKeepComments = true)
{
    filesystem::Directory root;
    FormatStyle style;
    REQUIRE(ResolveFormatStyle(root, {}, ShaderDialect::Lusl, style) == Status::Ready);
    if (limit.empty() == false)
    {
        StyleProperty setting;
        REQUIRE(setting.Key.TryAssign("ColumnLimit") == StringStatus::Ok);
        REQUIRE(setting.Value.TryAssign(limit) == StringStatus::Ok);
        REQUIRE(style.Properties.TryAdd(setting) == true);
    }
    FormatResult result;
    REQUIRE(FormatSource({input.data(), input.size()}, style, result) == Status::Ready);
    const std::string formatted(result.Text.GetData(), result.Text.GetSize());
    INFO("input:\n" << input << "\nformatted:\n" << formatted);
    CHECK(formatted == expected);
    CHECK(SpellTokens(formatted, shouldKeepComments) == SpellTokens(input, shouldKeepComments));
    std::string applied(input);
    usize next = input.size();
    for (usize i = result.Edits.GetSize(); i > 0; --i)
    {
        const FormatEdit& edit = result.Edits[i - 1];
        REQUIRE(edit.Original.Offset + edit.Original.Size <= next);
        next = edit.Original.Offset;
        for (const FormatSpan& span : result.ProtectedSpans)
        {
            CHECK((next + edit.Original.Size <= span.Offset || next >= span.Offset + span.Size));
        }
        applied.replace(next, edit.Original.Size, formatted, edit.ReplacementOffset, edit.ReplacementSize);
    }
    CHECK(applied == formatted);
    REQUIRE(FormatSource({formatted.data(), formatted.size()}, style, result) == Status::Ready);
    CHECK(result.Edits.IsEmpty() == true);
    CHECK(std::string_view(result.Text.GetData(), result.Text.GetSize()) == expected);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireAuthoredBreaks(std::string_view input, std::string_view expected)
{
    RequireFormatted(input, expected, "0");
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
static const uint32 COUNT = 4;  // number of taps
struct Tap
{
    float32   Weight;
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
    Hit                  hit = { .PositionWorld = p, .Count = 1 };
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
    RequireAuthoredBreaks("float32 Mix(in float32 a,\nin float32 b);\n",
                          "float32 Mix(in float32 a,\n            in float32 b);\n");
    RequireAuthoredBreaks("float32 Mix(\nin float32 a, in float32 b);\n",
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
                     "float32 Mix(const in float32 a, const float32 b);\n");
}

TEST_CASE("LUSL formatter keeps output initializers", "[shader-language][formatter]")
{
    RequireFormatted("bool TryAccept(in Ray candidate,in float32 scale=1.0, // input\n"
                     "out Ray outRay=0, /* fallback */ out uint32 outTriangle=NO_TRIANGLE,\n"
                     "out Ray outUnit={.Range=1.0})\n{\nreturn false;\n}\n",
                     "bool TryAccept(in Ray candidate, in float32 scale = 1.0,  // input\n"
                     "               out Ray outRay = 0, /* fallback */ out uint32 outTriangle = NO_TRIANGLE,\n"
                     "               out Ray outUnit = { .Range = 1.0 })\n{\n    return false;\n}\n");
    RequireFormatted("bool TryAcceptSample(in float32 scale=1, // defaulted input\n"
                     "out Ray ray=0, /* entry value */ out float32 plain,\n"
                     "inout RayQueryContext queries)\n{\n"
                     "plain=scale; // body write\nreturn true;\n}\n",
                     "bool TryAcceptSample(in float32 scale = 1,  // defaulted input\n"
                     "                     out Ray ray = 0, /* entry value */ out float32 plain,\n"
                     "                     inout RayQueryContext queries)\n{\n"
                     "    plain = scale;  // body write\n    return true;\n}\n");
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
    RequireAuthoredBreaks("void F()\n{\nFail(\nqueries<=>queries,\nreason=INVALID,\narea=>sensorArea);\n}\n",
                          "void F()\n{\n    Fail(\n        queries <=> queries,\n        reason   = INVALID,\n"
                          "        area     => sensorArea);\n}\n");
    // The first argument may follow the parenthesis.
    RequireAuthoredBreaks("Fail(queries <=> queries,\nreason = INVALID);\n",
                          "Fail(queries <=> queries,\n     reason   = INVALID);\n");
    // A call on one line, and a single binding, have nothing to align.
    RequireAuthoredBreaks("Fail(queries  <=>  queries, reason   = INVALID);\n",
                          "Fail(queries <=> queries, reason = INVALID);\n");
    RequireAuthoredBreaks("Fail(\nqueries   <=> queries);\n", "Fail(\n    queries <=> queries);\n");
    // Arguments that share a line keep single spaces; those that start one are aligned.
    RequireAuthoredBreaks("Fail(\na = 1, bcd = 2,\nlonger => x);\n",
                          "Fail(\n    a      = 1, bcd = 2,\n    longer => x);\n");
    RequireAuthoredBreaks("x = Pick<float32, 4>(\na = 1,\nlonger => y);\n",
                          "x = Pick<float32, 4>(\n    a      = 1,\n    longer => y);\n");
}

TEST_CASE("LUSL formatter aligns bindings around comments, wrapped values and nested calls",
          "[shader-language][formatter]")
{
    RequireAuthoredBreaks("Fail( // why\nqueries <=> queries, // state\n/* code */\nreason = INVALID, /* last */\n"
                          "area => sensorArea);\n",
                          "Fail(                      // why\n     queries <=> queries,  // state\n     /* code */\n   "
                          "  reason   = INVALID, "
                          "/* last */\n     area     => sensorArea);\n");
    // A nested call aligns on its own, and its continuation lines follow the padded value.
    RequireAuthoredBreaks(
        "Outer(\nlongLabel = 1,\na = Inner(x = 1,\nlong => y),\nb = p +\nq);\n",
        "Outer(\n    longLabel = 1,\n    a         = Inner(x    = 1,\n                      long => y),\n"
        "    b         = p +\n    q);\n");
    RequireAuthoredBreaks("Fail(\na = 1,\n#if WIDE\nlonger = 2,\n#endif\nb => c);\n",
                          "Fail(\n    a      = 1,\n#if WIDE\n    longer = 2,\n#endif\n    b      => c);\n");
}

TEST_CASE("LUSL formatter leaves other equals signs and comparisons unaligned", "[shader-language][formatter]")
{
    RequireAuthoredBreaks("Test(\na <= limit,\nlonger >= limit,\nb == c,\nPair<d, e>(f));\n",
                          "Test(\n    a <= limit,\n    longer >= limit,\n    b == c,\n    Pair<d, e>(f));\n");
    RequireAuthoredBreaks("Test(\na = b <= limit,\nlonger = c >= limit);\n",
                          "Test(\n    a      = b <= limit,\n    longer = c >= limit);\n");
    RequireAuthoredBreaks("for (i = 0,\nlonger = 1; i < 2; ++i)\nx = 1;\n",
                          "for (i = 0,\n     longer = 1; i < 2; ++i)\n    x = 1;\n");
    RequireAuthoredBreaks("void F(in float32 a = 1,\nin float32 longer = 2);\n",
                          "void F(in float32 a = 1,\n       in float32 longer = 2);\n");
    RequireAuthoredBreaks("a = 1;\nlonger = 2;\n", "a = 1;\nlonger = 2;\n");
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
                                        "2,\n};\nuint32 x = Pick(1, 2);\n";
    RequireFormatted("enum class Mode : uint32\n{\nOff = 0,\nOn = 1,\n    Auto = 2,\n};\nuint32 x = Pick(1,\n2);\n",
                     LAYOUT);
    RequireFormatted(LAYOUT, LAYOUT);
}

TEST_CASE("LUSL formatter keeps comments, blank lines and directives", "[shader-language][formatter]")
{
    RequireFormatted("// header\n\n\n\nx = 1; /* a */ // b\n", "// header\n\nx = 1; /* a */  // b\n");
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
    {  // limit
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

TEST_CASE("LUSL calls compare assignment layouts at the SampleKnife boundary", "[shader-language][formatter]")
{
    constexpr std::string_view INPUT = R"(void F()
{
    const bool hasValidSensorFootprint = TryComputeSensorFootprint(
        launch, float32x2(0), extent,
        out visibleSensorMinWorld, out visibleSensorMaxWorld, out visibleSensorAreaWorld);
}
)";
    constexpr std::string_view INLINE_LAYOUT = R"(void F()
{
    const bool hasValidSensorFootprint = TryComputeSensorFootprint(launch, float32x2(0), extent,
                                                                   out visibleSensorMinWorld, out visibleSensorMaxWorld,
                                                                   out visibleSensorAreaWorld);
}
)";
    constexpr std::string_view SPLIT = R"(void F()
{
    const bool hasValidSensorFootprint =
        TryComputeSensorFootprint(launch, float32x2(0), extent, out visibleSensorMinWorld, out visibleSensorMaxWorld,
                                  out visibleSensorAreaWorld);
}
)";
    RequireFormatted(INPUT, SPLIT, "119");
    RequireFormatted(INPUT, INLINE_LAYOUT, "120");
    RequireFormatted(INPUT, INLINE_LAYOUT, "121");
    RequireFormatted(SPLIT, INLINE_LAYOUT);
    RequireFormatted(INLINE_LAYOUT, SPLIT, "119");
    Status status = Status::InvalidRequest;
    CHECK(FormatText(INPUT, status) == INLINE_LAYOUT);
}

TEST_CASE("SampleKnife keeps directional labels and bindings in both branches", "[shader-language][formatter]")
{
    constexpr std::string_view INPUT = R"(void Test(){
#if ACTIVE
if(TryComputeSensorFootprint(
launch=launch,lowerPixel=float32x2(0.0),upperPixel=extent,
lowerWorld=>sensorLowerWorld,upperWorld=>sensorUpperWorld,areaWorld=>sensorAreaWorld)==false){
return RejectSensorSample(queries<=>queries,reason=SCENE_FAILURE_INVALID_ARGUMENT);
}
#else
Fallback(
legacy, input); // attached
#endif
}
)";
    constexpr std::string_view EXPECTED = R"(void Test()
{
#if ACTIVE
    if (TryComputeSensorFootprint(launch     = launch, lowerPixel = float32x2(0.0), upperPixel = extent,
                                  lowerWorld => sensorLowerWorld, upperWorld => sensorUpperWorld,
                                  areaWorld  => sensorAreaWorld) == false)
    {
        return RejectSensorSample(queries <=> queries, reason = SCENE_FAILURE_INVALID_ARGUMENT);
    }
#else
    Fallback(legacy, input);  // attached
#endif
}
)";
    RequireFormatted(INPUT, EXPECTED);
}

TEST_CASE("LUSL call packing wraps outside first and aligns only within the limit", "[shader-language][formatter]")
{
    RequireFormatted("Outer(\nalpha,Inner(x,y),beta);", "Outer(alpha, Inner(x, y), beta);\n");
    RequireFormatted("Outer(alpha, Inner(x, y), beta);", "Outer(alpha,\n      Inner(x, y),\n      beta);\n", "24");
    RequireFormatted(
        "Outer(alpha, Inner(firstValue, secondValue, thirdValue), beta);",
        "Outer(alpha,\n      Inner(firstValue,\n            secondValue,\n            thirdValue), beta);\n",
        "32");
    RequireFormatted("Outer(longArgument => value, a = Inner(x, yyyyyyyy));",
                     "Outer(\n    longArgument => value,\n    a = Inner(x,\n              yyyyyyyy));\n",
                     "27");
    constexpr std::string_view MIXED = "Fail(queries<=>queries,reason=INVALID,area=>sensorArea);";
    RequireFormatted(MIXED,
                     "Fail(queries <=> queries,\n     reason   = INVALID,\n     area     => sensorArea);\n",
                     "32");
    RequireFormatted(MIXED, "Fail(\n    queries <=> queries,\n    reason = INVALID,\n    area => sensorArea);\n", "24");
    RequireFormatted("F(\"e\u0301\", \"漢\", \"🙂\", longArgument, otherArgument);",
                     "F(\"e\u0301\", \"漢\", \"🙂\", longArgument,\n  otherArgument);\n",
                     "32");
    RequireFormatted("Call(a, // first\nb,c);", "Call(a,  // first\n     b, c);\n");
    RequireFormatted("#if A\nF(\nx, y);\n#else\nG(x,\ny);\n#endif\n", "#if A\nF(x, y);\n#else\nG(x, y);\n#endif\n");
    RequireFormatted("F(a,\n#if A\nb,\n#endif\nc);", "F(a,\n#if A\n  b,\n#endif\n  c);\n");
}

TEST_CASE("LUSL layout finds the callee before its generic arguments", "[shader-language][formatter]")
{
    RequireFormatted("LongFunction<float32>(firstArgument, secondArgument);",
                     "LongFunction<float32>(\n    firstArgument,\n    secondArgument);\n",
                     "24");
    RequireFormatted("LongFunction<Outer<Inner>>(firstArgument, secondArgument);",
                     "LongFunction<Outer<Inner>>(\n    firstArgument,\n    secondArgument);\n",
                     "24");
    RequireFormatted("longVariable = Pick<float32, 4>(a, b);",
                     "longVariable =\n    Pick<float32, 4>(a,\n                     b);\n",
                     "24");
    RequireFormatted("float32 Read<float32>(in float32 a,\nin float32 b);",
                     "float32 Read<float32>(in float32 a, in float32 b);\n");
}

TEST_CASE("LUSL layout bounds indentation, tokens and depth", "[shader-language][formatter]")
{
    const std::string name(80, 'A');
    const std::string atLimit(79, 'A');
    const std::string argument(34, 'y');
    RequireFormatted(atLimit + "(" + argument + ", " + argument + ");",
                     atLimit + "(" + argument + ",\n" + std::string(80, ' ') + argument + ");\n");
    RequireFormatted(name + "(" + argument + ", " + argument + ");",
                     name + "(\n    " + argument + ", " + argument + ");\n");
    const std::string value(50, 'x');
    RequireFormatted(name + "(" + value + ", " + value + ");", name + "(\n    " + value + ", " + value + ");\n");
    RequireFormatted("LongFunction(x, longIdentifier);", "LongFunction(\n    x, longIdentifier);\n", "24");
    const std::string indivisible(4096, 'a');
    RequireFormatted("Call(" + indivisible + ", b);", "Call(\n    " + indivisible + ",\n    b);\n");
    std::string nested = "x";
    for (usize i = 0; i < MAX_SYNTAX_DEPTH; ++i)
    {
        nested.insert(0, "F(");
        nested += ')';
    }
    FormatResult result;
    REQUIRE(FormatSource(nested, result) == Status::Ready);
    const std::string formatted(result.Text.GetData(), result.Text.GetSize());
    RequireFormatted(nested, formatted);
    REQUIRE(FormatSource("// protected\nF(x, y);", result) == Status::Ready);
    REQUIRE(result.ProtectedSpans.GetSize() == 1);
    REQUIRE(result.Edits.IsEmpty() == false);
    CHECK(FormatSource("F(" + nested + ")", result) == Status::Failed);
    CHECK(result.Text.IsEmpty() == true);
    CHECK(result.Edits.IsEmpty() == true);
    CHECK(result.ProtectedSpans.IsEmpty() == true);
    REQUIRE(result.Diagnostics.IsEmpty() == false);
    CHECK(result.Diagnostics[0].Code == DiagnosticCode::SyntaxDepthLimit);
    CHECK(FormatSource("F(/*", result) == Status::Failed);
    CHECK(result.Edits.IsEmpty() == true);
}

TEST_CASE("LUSL controls protect complete declarations and statements in every scope", "[shader-language][formatter]")
{
    RequireFormatted("// lusl-format skip\nstruct T{ uint32  x; };\nvoid F(){\n"
                     "// lusl-format skip\n  for(i=0;i<n;++i) if(x){ F( y ); }else x= 0;\n"
                     "// lusl-format keep\nif(x){a=F(1,\n2);b=3;}\n"
                     "// lusl-format skip\n do{x=0;}while(x);\nx=4;}",
                     "// lusl-format skip\nstruct T{ uint32  x; };\nvoid F()\n{\n"
                     "    // lusl-format skip\n  for(i=0;i<n;++i) if(x){ F( y ); }else x= 0;\n"
                     "    // lusl-format keep\n    if (x) { a = F(1,\n                   2); b = 3; }\n"
                     "    // lusl-format skip\n do{x=0;}while(x);\n    x = 4;\n}\n");
    RequireFormatted("// lusl-format off\r\n \tX=  Y;  \r\n\r\n\r\n # define P(x) x\r\n// lusl-format on\nx=1;",
                     "// lusl-format off\r\n \tX=  Y;  \r\n\r\n\r\n # define P(x) x\r\n// lusl-format on\nx = 1;\r\n");
    RequireFormatted("F(\n// lusl-format off\na  ,   b,\n// lusl-format on\nc);",
                     "F(\n    // lusl-format off\na  ,   b,\n// lusl-format on\n    c);\n");
    RequireFormatted("F(\"// lusl-format off\");// lusl-format off\nx=1;",
                     "F(\"// lusl-format off\");  // lusl-format off\nx = 1;\n");
}

TEST_CASE("LUSL skipped declarations cannot anchor alignment or matrix layout", "[shader-language][formatter]")
{
    RequireFormatted("// lusl-format skip\nuint32  a=1;\nuint32 longerName=2;\nuint32 b=3;",
                     "// lusl-format skip\nuint32  a=1;\nuint32 longerName = 2;\nuint32 b          = 3;\n");
    RequireFormatted("// lusl-format skip\nx=float32x2x2(1,2,3,4);\ny=float32x2x2(1,2,3,4);",
                     "// lusl-format skip\nx=float32x2x2(1,2,3,4);\ny = float32x2x2(1, 2,\n                3, 4);\n");
}

TEST_CASE("LUSL rejects incomplete overrides at the marker before publishing", "[shader-language][formatter]")
{
    for (const std::string_view bad : {"// lusl-format on",
                                       "// lusl-format off\nx=1;",
                                       "// lusl-format keep",
                                       "// lusl-format skip\nif(x){",
                                       "// lusl-format keep\n}",
                                       "// lusl-format skip\nuint32 a = {1, 2}"})
    {
        FormatResult result;
        REQUIRE(FormatSource("x=0;\n" + std::string(bad), result) == Status::Failed);
        REQUIRE(result.Diagnostics.IsEmpty() == false);
        CHECK(result.Diagnostics[0].Location.Line == 2);
        CHECK(result.Diagnostics[0].Message.GetView().contains("lusl-format") == true);
        CHECK(result.Text.IsEmpty() == true);
        CHECK(result.Edits.IsEmpty() == true);
        CHECK(result.ProtectedSpans.IsEmpty() == true);
    }
    FormatResult nested;
    REQUIRE(FormatSource("// lusl-format off\n// lusl-format off\n// lusl-format on", nested) == Status::Failed);
    REQUIRE(nested.Diagnostics.IsEmpty() == false);
    CHECK(nested.Diagnostics[0].Location.Line == 2);
}

TEST_CASE("LUSL comment alignment respects width and keeps arguments attached", "[shader-language][formatter]")
{
    RequireFormatted("x=1;// first\nlonger=0;// last\n", "x = 1;       // first\nlonger = 0;  // last\n");
    RequireFormatted("x=1;// first\nlonger=0;// last\n", "x = 1;  // first\nlonger = 0;  // last\n", "20");
    RequireFormatted("F(a,// first\nb);// second\n", "F(a,  // first\n  b);  // second\n", "14");
    constexpr std::string_view OPAQUE = R"(// | X | Y | Z |
// | a | b | c |

// ```
// sample code here
// ```

// ***********
// Weight each sample
// ***********

// - one long list item
// - two long list items

// https://example.org/very/long/url
// Follow this link.

//   +----+
//   |    |
)";
    RequireFormatted(OPAQUE, OPAQUE, "12");
    RequireFormatted("// Please do not create a marker.\n// lusl-format\n// off\n",
                     "// Please do not create a marker.\n// lusl-format\n// off\n",
                     "33");
    RequireFormatted("// This is a hard break.  \n// Here is more.\n",
                     "// This is a hard break.  \n// Here is more.\n",
                     "12");
}

TEST_CASE("LUSL reflows standalone prose and preserves parameter association across edits",
          "[shader-language][formatter]")
{
    constexpr std::string_view SOURCE = "// This short paragraph\n// fits.\nx=2;\n"
                                        "/// Trace a bright ray with a long sentence that should really wrap.\n"
                                        "/// @param x a good value with several words to wrap.\n"
                                        "/// @param longer a longer value.\n/// @return nothing.\nvoid F();";
    constexpr std::string_view EXPECTED =
        "// This short paragraph fits.\nx = 2;\n"
        "/// Trace a bright ray with a long\n/// sentence that should really\n/// wrap.\n///\n"
        "/// @param x      a good value with\n///               several words to\n///               wrap.\n"
        "/// @param longer a longer value.\n///\n/// @return nothing.\nvoid F();\n";
    RequireFormatted("// This short paragraph\r\n// fits.\r\nx=2;\r\n",
                     "// This short paragraph fits.\r\nx = 2;\r\n",
                     "35",
                     false);
    RequireFormatted("// Wrap these words across lines.\r\nx=2;\r\n",
                     "// Wrap these words\r\n// across lines.\r\nx = 2;\r\n",
                     "20",
                     false);
    RequireFormatted(SOURCE, EXPECTED, "35", false);
}

TEST_CASE("LUSL keeps branch expansions and macro boundaries while aligning simple definitions",
          "[shader-language][formatter]")
{
    const std::string source = R"(#include "z.luslh"
#include "a.luslh"
#define STR(x) #x
#define CAT(x,y) x ## y
#define EMPTY \
    // lusl-format off
#if ACTIVE
#define A 1
#define LONG 22
#define ADD(x) x + \
    LONG
#else
#define A 2
#define LONG 33
#define ADD(x) x - LONG
#endif
CAT(v,ar)=ADD(A);
STR(a+b)
)";
    const std::string expected = R"(#include "z.luslh"
#include "a.luslh"
#define STR(x) #x
#define CAT(x,y) x ## y
#define EMPTY \
    // lusl-format off
#if ACTIVE
#    define A    1
#    define LONG 22
#    define ADD(x) x + \
    LONG
#else
#    define A    2
#    define LONG 33
#    define ADD(x) x - LONG
#endif
CAT(v,ar) = ADD(A);
STR(a+b)
)";
    RequireFormatted(source, expected);
    for (const std::string_view active : {"0", "1"})
    {
        const auto expand = [&](const std::string& text) {
            test::Snapshot snapshot;
            snapshot.AddFile("main.lusl", text).AddFile("z.luslh", "first").AddFile("a.luslh", "second");
            snapshot.AddConfiguration("ACTIVE", std::string(active));
            REQUIRE(snapshot.Run() == Status::Ready);
            return snapshot.GetText();
        };
        CHECK(expand(source) == expand(expected));
        CHECK(expand(expected).starts_with("first second var = ") == true);
        CHECK(expand(expected).ends_with("\"a+b\"") == true);
    }
}

TEST_CASE("LUSL signatures align directions, types and names only when wrapping", "[shader-language][formatter]")
{
    constexpr std::string_view SIGNATURE = "void Shade(float32 a, in uint32x3 position, out float32x4 color);\n";
    constexpr std::string_view WRAPPED = "void Shade(    float32   a,\n"
                                         "           in  uint32x3  position,\n"
                                         "           out float32x4 color);\n";
    RequireFormatted(SIGNATURE, WRAPPED, "64");
    RequireFormatted(WRAPPED, SIGNATURE, "65");
    RequireFormatted(WRAPPED, SIGNATURE, "66");
    RequireAuthoredBreaks(SIGNATURE, SIGNATURE);
    RequireFormatted("void F(in float32 a, // direction\nout uint32 value);",
                     "void F(in float32 a,  // direction\n       out uint32 value);\n",
                     "24");
}

TEST_CASE("LUSL aligns declaration and assignment groups without moving fields", "[shader-language][formatter]")
{
    RequireFormatted("struct Data{float32x4 Position:Position; float32 Weight:TEXCOORD0;};",
                     "struct Data\n{\n    float32x4 Position : Position;\n    float32   Weight   : TEXCOORD0;\n};\n");
    RequireFormatted("float32 a=1; const float32x3 vector=0;\n\nx+=12; total=3;",
                     "float32         a      = 1;\nconst float32x3 vector = 0;\n\nx    += 12;\ntotal = 3;\n");
    RequireFormatted("a=1;longName=2;\n\na=3;\n// split\nlargerName=4;\n#if FLAG\na=5;\n#endif\nlongerName=6;",
                     "a        = 1;\nlongName = 2;\n\na = 3;\n// split\nlargerName = 4;\n#if FLAG\na = 5;\n#endif\n"
                     "longerName = 6;\n");
    RequireFormatted("float32 aVeryLongIdentifier=1;float32 x=UnbreakableValue;",
                     "float32 aVeryLongIdentifier = 1;\nfloat32 x = UnbreakableValue;\n",
                     "44");
}

TEST_CASE("LUSL wraps control clauses and keeps short groups intact", "[shader-language][formatter]")
{
    RequireFormatted("if(alpha>0&&beta>1&&(inside==true||valid==true)){}"
                     "else if(inside==true&&isEnabled==true&&visible==true){}"
                     "while(hasMoreSamples==true&&offset<endIndex){}"
                     "for(uint32 index=begin;index<end;index+=stride){}",
                     R"(if (   alpha > 0
    && beta > 1
    && (inside == true || valid == true))
{
}
else if (   inside == true
         && isEnabled == true
         && visible == true)
{
}
while (   hasMoreSamples == true
       && offset < endIndex)
{
}
for (uint32 index = begin;
     index < end;
     index += stride)
{
}
)",
                     "44");
}

TEST_CASE("LUSL breaks math at low precedence and indents nested true arms", "[shader-language][formatter]")
{
    RequireFormatted("result=firstContribution+secondContribution*(scale+offset)-finalContribution;",
                     "result = firstContribution\n       + secondContribution\n           * (scale + offset)\n"
                     "       - finalContribution;\n",
                     "44");
    RequireFormatted("weight=isDiffuse?diffuseWeight:isVeryGlossy?specularWeight:fallbackWeight;",
                     "weight = isDiffuse    ? diffuseWeight\n       : isVeryGlossy ? specularWeight\n"
                     "                      : fallbackWeight;\n",
                     "44");
    RequireFormatted("weight=enabled?useA?firstValue:alternateValue:fallback;",
                     "weight = enabled\n       ? useA\n           ? firstValue\n           : alternateValue\n"
                     "       : fallback;\n",
                     "44");
    RequireFormatted("x=Outer(alpha+beta+gamma+delta+epsilon+zeta,shortValue);",
                     "x = Outer(\n    alpha\n        + beta\n        + gamma\n        + delta\n        + epsilon\n"
                     "        + zeta, shortValue);\n",
                     "44");
}

TEST_CASE("LUSL wraps methods and fields without detaching swizzles or indexing", "[shader-language][formatter]")
{
    RequireFormatted(
        "result=scene.GetSamples(pixel).GetElement(index).Color[0].xyz;",
        "result = scene.GetSamples(pixel)\n              .GetElement(index)\n              .Color[0].xyz;\n",
        "44");
    RequireFormatted("x=object.First.LongField.Second.ThirdField.Value.xyz;",
                     "x = object.First.LongField.Second.ThirdField\n          .Value.xyz;\n",
                     "44");
    // The assignment break must not change the suffix measured for the index call on the next pass.
    RequireFormatted("void F(){resources.Table.Words[GetTileWord(tile.Index,0)]=\n"
                     "uint32x4(binCount,emitterCount,asuint(cumulative),value);}",
                     "void F()\n{\n    resources.Table.Words[GetTileWord(\n        tile.Index,\n"
                     "        0)] = uint32x4(\n            binCount,\n            emitterCount,\n"
                     "            asuint(cumulative),\n            value);\n}\n",
                     "32");
}

TEST_CASE("LUSL grids use the matrix shape and retain constructor order", "[shader-language][formatter]")
{
    RequireFormatted("x=float32x2x3(1,-20,300,-40,5,-6);",
                     "x = float32x2x3(  1, -20, 300,\n                -40,   5,  -6);\n");
    RequireFormatted("x=float32x2x2(cosTheta,-sinTheta,sinTheta,cosTheta);",
                     "x = float32x2x2(cosTheta, -sinTheta,\n                sinTheta,  cosTheta);\n");
    RequireFormatted("x=float32x2x2(float32x2(1),float32x2(2));", "x = float32x2x2(float32x2(1), float32x2(2));\n");
    RequireFormatted("x=float32x2x2(other);", "x = float32x2x2(other);\n");
    RequireFormatted("x=Custom2x2(1,2,3,4);", "x = Custom2x2(1, 2, 3, 4);\n");
    RequireAuthoredBreaks("x=float32x2x2(1,2,3,4);", "x = float32x2x2(1, 2, 3, 4);\n");
}

TEST_CASE("LUSL preserves attribute lists and designated initializer punctuation", "[shader-language][formatter]")
{
    RequireFormatted("[stage(compute),threads(8,8,1),someAttribute(123)]\n[unroll]\nvoid Main(){}",
                     "[stage(compute),\n threads(8, 8, 1),\n someAttribute(123)]\n[unroll]\nvoid Main()\n{\n}\n",
                     "44");
    RequireFormatted("Pair p={.First=firstComponent,.Second=secondComponent};",
                     "Pair p =\n{\n    .First = firstComponent,\n    .Second = secondComponent\n};\n",
                     "44");
    RequireFormatted("Pair p={\n.First=1,.Second=2,\n};", "Pair p =\n{\n    .First = 1,\n    .Second = 2,\n};\n");
    // Positional initializers are rejected by the language. Do not invent designators or row breaks.
    RequireFormatted("Pair p = { firstComponent, secondComponent };",
                     "Pair p = { firstComponent, secondComponent };\n",
                     "32");
}

TEST_CASE("LUSL wraps a header after an attribute and a list inside an argument", "[shader-language][formatter]")
{
    RequireFormatted("[unroll] for(uint32 index=begin;index<end;index+=stride){}",
                     "[unroll]\nfor (uint32 index = begin;\n     index < end;\n     index += stride)\n{\n}\n",
                     "32");
    RequireFormatted("if(firstLongArgument==secondLongArgument){}",
                     "if (firstLongArgument\n    == secondLongArgument)\n{\n}\n",
                     "32");
    RequireFormatted("F({.A=firstLongArgument,.B=secondLongArgument});",
                     "F({\n      .A = firstLongArgument,\n      .B = secondLongArgument\n  });\n",
                     "32");
    RequireFormatted("x=Pair(first,float32x2x2(1,2,-3,-4));",
                     "x = Pair(\n    first,\n    float32x2x2( 1,  2,\n                -3, -4));\n",
                     "32");
}

TEST_CASE("LUSL reflows only complete statements after comments", "[shader-language][formatter]")
{
    RequireFormatted("void F(){float32 x=1 /* hi */ + firstContribution+secondContribution+thirdContribution;"
                     "/* next */\nfloat32 y=firstContribution+secondContribution;}",
                     "void F()\n{\n    float32 x = 1 /* hi */ + firstContribution + secondContribution + "
                     "thirdContribution; /* next */\n"
                     "    float32 y = firstContribution\n              + secondContribution;\n}\n",
                     "44");
    RequireFormatted("void F(){float32 x=1 // keep\n+ firstContribution+secondContribution+thirdContribution;}",
                     "void F()\n{\n    float32 x = 1  // keep\n        + firstContribution + secondContribution + "
                     "thirdContribution;\n}\n",
                     "44");
}
