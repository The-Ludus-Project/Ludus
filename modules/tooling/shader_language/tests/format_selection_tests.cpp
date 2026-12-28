#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "formatter_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using ludus::tooling::shader_language::Status;
using ludus::tooling::shader_language::test::SpellTokens;

using namespace ludus::tooling::shader_language;
using namespace ludus::foundation;

/// A source with its selections: `$` marks a caret and a pair of `@` a nonempty selection.
struct MarkedSource final
{
    std::string Text;
    Array<FormatSpan> Selections;
};

MarkedSource ReadMarks(std::string_view marked)
{
    MarkedSource source;
    bool isOpen = false;
    usize opened = 0;
    for (const char value : marked)
    {
        if (value == '$')
        {
            source.Selections.Add({source.Text.size(), 0});
        }
        else if (value == '@' && isOpen == false)
        {
            opened = source.Selections.GetSize();
            source.Selections.Add({source.Text.size(), 0});
            isOpen = true;
        }
        else if (value == '@')
        {
            source.Selections[opened].Size = source.Text.size() - source.Selections[opened].Offset;
            isOpen = false;
        }
        else
        {
            source.Text += value;
        }
    }
    REQUIRE(isOpen == false);
    return source;
}

const FormatStyle& GetStyle()
{
    static const FormatStyle STYLE = []() {
        FormatStyle style;
        filesystem::Directory root;
        REQUIRE(ResolveFormatStyle(root, {}, ShaderDialect::Lusl, style) == Status::Ready);
        return style;
    }();
    return STYLE;
}

struct Outcome final
{
    std::string Text;
    FormatRefusal Refusal;
    Array<FormatEdit> Edits;
};

/// Format and check what every accepted result promises.
Outcome Format(const std::string& text, const Array<FormatSpan>& selections)
{
    Outcome outcome;
    FormatResult result;
    const Status status = FormatSelections({text.data(), text.size()},
                                           GetStyle(),
                                           {selections.GetData(), selections.GetSize()},
                                           outcome.Refusal,
                                           result);
    INFO("text:\n" << text);
    if (status != Status::Ready)
    {
        REQUIRE(status == Status::Failed);
        REQUIRE(outcome.Refusal.Reason != FormatRefusalReason::None);
        REQUIRE(DescribeFormatRefusal(outcome.Refusal.Reason).empty() == false);
        REQUIRE(result.Text.IsEmpty() == true);
        REQUIRE(result.Edits.IsEmpty() == true);
        outcome.Text = text;
        return outcome;
    }
    REQUIRE(outcome.Refusal.Reason == FormatRefusalReason::None);
    outcome.Text.assign(result.Text.GetData(), result.Text.GetSize());
    std::string applied = text;
    usize next = text.size() + 1;
    for (usize i = result.Edits.GetSize(); i > 0; --i)
    {
        const FormatEdit& edit = result.Edits[i - 1];
        REQUIRE(edit.Original.Offset + edit.Original.Size < next);
        REQUIRE(edit.Original.Size + edit.ReplacementSize > 0);
        next = edit.Original.Offset;
        applied.replace(next, edit.Original.Size, outcome.Text, edit.ReplacementOffset, edit.ReplacementSize);
    }
    REQUIRE(applied == outcome.Text);
    outcome.Edits = Move(result.Edits);
    return outcome;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireSelected(std::string_view marked, std::string_view expected)
{
    const MarkedSource source = ReadMarks(marked);
    const Outcome outcome = Format(source.Text, source.Selections);
    INFO("marked:\n" << marked);
    CHECK(static_cast<int>(outcome.Refusal.Reason) == 0);
    CHECK(outcome.Text == expected);
}

std::string Slice(const std::string& text, const FormatSpan& span)
{
    return text.substr(span.Offset, span.Size);
}

/// Require a refusal and the code that its two repairs select.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order is that of FormatRefusal.
void RequireRefused(std::string_view marked,
                    FormatRefusalReason reason,
                    std::string_view statement = {},
                    std::string_view declaration = {})
{
    const MarkedSource source = ReadMarks(marked);
    const Outcome outcome = Format(source.Text, source.Selections);
    INFO("marked:\n" << marked);
    CHECK(static_cast<int>(outcome.Refusal.Reason) == static_cast<int>(reason));
    CHECK(Slice(source.Text, outcome.Refusal.Statement) == statement);
    CHECK(Slice(source.Text, outcome.Refusal.Declaration) == declaration);
}

constexpr std::string_view MESSY = R"(#include "common.luslh"
#if MODE == 1
#define SCALE(x) ((x)*2)
#endif
struct Tap{float32 Weight;
  float32x2 OffsetPixel = 0;};   // tap
enum class Mode{Off,On};
[stage(compute),threads(8,8,1)]
void Main(in uint32x3 id:DispatchThreadId){
  float32 sum=0; sum+=1; // two


  /* lead */ sum -= 1;
for(uint32 i=0;i<COUNT;i++){sum+=-Weights[i]*SCALE(i);}
     if(sum>1&&id.x==0)
  sum=1; else if(sum<2){sum=0;}
else{ }
switch(mode){case Mode::Off: sum = 0; break;
default: break;}
  Hit hit={.PositionWorld=p,
     .Count=1};
// own
Trace(scene,ray=r,
 outRadiance=out radiance);
do{sum-=1;}while(sum>0);
}
float32 Evaluate(in float32x3 positionWorld,in float32x3 normalWorld,in float32x2 samplePrimary,out float32 pdf,out bool isSpecular){
float32 a=1;
  const float32x3 longer = float32x3(1,2,3);
     uint32x2 c=2;
const float32x2x3 basis=float32x2x3(1.0,-20.0,300.0,-40.0,5.0,-6.0);
return a>0&&longer.x>0?a:c.x;
}
)";
} // namespace

TEST_CASE("A caret formats the innermost complete statement", "[shader-language][formatter][selection]")
{
    RequireSelected("void F(){\na=G( b,$c );\n  d=1;}\n", "void F(){\n    a = G(b, c);\n  d=1;}\n");
    // Both sides of one statement on a shared line move to their own lines.
    RequireSelected("void F(){a=1;b$=2;c=3;}", "void F(){a=1;\n    b = 2;\n    c=3;}");
    // The caret touches two statements: the one after it.
    RequireSelected("void F(){\n    a=1;$b=2;\n}\n", "void F(){\n    a=1;\n    b = 2;\n}\n");
    RequireSelected("void F(){\n    a=1;$\n    b=2;\n}\n", "void F(){\n    a = 1;\n    b=2;\n}\n");
    // Indentation belongs to the statement after it, and blank lines are left alone.
    RequireSelected("void F()\n{\n\n\n\n $ a=1;\n}\n", "void F()\n{\n\n\n\n    a = 1;\n}\n");
    // Trailing blanks and a trailing comment belong to the statement.
    RequireSelected("void F()\n{\n    a=1;  // on$e\n}\n", "void F()\n{\n    a = 1;  // one\n}\n");
    RequireSelected("void F()\n{\n    a$=1;   \n}\n", "void F()\n{\n    a = 1;\n}\n");
    RequireSelected("void F()\n{\n  /* x$ */  a=1;\n}\n", "void F()\n{\n    /* x */ a = 1;\n}\n");
    RequireSelected("void F()\n{\n    /* x */  a$=1;\n}\n", "void F()\n{\n    /* x */ a = 1;\n}\n");
    RequireSelected("void F()\n{\n  // no$te\n  a=1;\n}\n", "void F()\n{\n    // note\n  a=1;\n}\n");
}

TEST_CASE("A caret on a header or brace formats the construct", "[shader-language][formatter][selection]")
{
    RequireSelected("void $F(){a=1;}\nvoid G(){}\n", "void F()\n{\n    a = 1;\n}\nvoid G(){}\n");
    RequireSelected("void F(){a=1;}$\nvoid G(){}\n", "void F()\n{\n    a = 1;\n}\nvoid G(){}\n");
    RequireSelected("[stage(comp$ute)]void F(){}\nint32 a=1;\n", "[stage(compute)] void F()\n{\n}\nint32 a=1;\n");
    RequireSelected("void F()\n{\n    i$f(a){b=1;}else if(c){d=1;}\n    e=1;\n}\n",
                    "void F()\n{\n    if (a)\n    {\n        b = 1;\n    }\n    else if (c)\n    {\n"
                    "        d = 1;\n    }\n    e=1;\n}\n");
    RequireSelected("void F()\n{\n    if(a){b$=1;}\n}\n", "void F()\n{\n    if(a){\n        b = 1;\n    }\n}\n");
    RequireSelected("struct A{int32 $B=1;int32 C=2;};\n", "struct A{\n    int32 B = 1;\n    int32 C=2;};\n");
    RequireSelected("struct $A{int32 B=1;};\nint32 c=1;\n", "struct A\n{\n    int32 B = 1;\n};\nint32 c=1;\n");
    RequireSelected("enum class M{A$=1,B=2};\n", "enum class M{\n    A = 1,B=2};\n");
    RequireSelected("void F()\n{\n    switch (a)\n    {\n    case$ 1 : b=1; break;\n    }\n}\n",
                    "void F()\n{\n    switch (a)\n    {\n        case 1:\n            b=1; break;\n    }\n}\n");
    RequireSelected("void F()\n{\n    do{a=1;}whi$le(b);\n}\n",
                    "void F()\n{\n    do\n    {\n        a = 1;\n    } while (b);\n}\n");
    // A header of statements for an including function.
    RequireSelected("if$(a){b=1;}else{b=2;}\nc=3;\n", "if (a)\n{\n    b = 1;\n}\nelse\n{\n    b = 2;\n}\nc=3;\n");
    RequireSelected("#if A\n#$define B 1\n#endif\n", "#if A\n#    define B 1\n#endif\n");
}

TEST_CASE("A caret in an aligned group takes the columns of Format Document", "[shader-language][formatter][selection]")
{
    RequireSelected("void F()\n{\nfloat32 $a=1;\n  const float32x3 longer=b;\n}\n",
                    "void F()\n{\n    float32         a      = 1;\n  const float32x3 longer=b;\n}\n");
    RequireSelected("void F()\n{\n    float32         a      = 1;\n  const float32x3 $longer=b;\n}\n",
                    "void F()\n{\n    float32         a      = 1;\n    const float32x3 longer = b;\n}\n");
}

TEST_CASE("Whitespace between statements chooses nothing", "[shader-language][formatter][selection]")
{
    RequireRefused("void F()\n{\n  a=1;\n$\n  b=1;\n}\n", FormatRefusalReason::NoTarget);
    RequireRefused("void F()\n{\n  a=1; $ b=1;\n}\n", FormatRefusalReason::NoTarget);
    RequireRefused("a=1;\n@\n\n@b=1;\n", FormatRefusalReason::NoTarget);
    RequireRefused("$", FormatRefusalReason::NoTarget);
    // A blank line inside a call is part of its statement.
    RequireSelected("void F()\n{\n    G(a,\n$\n      b);\n}\n", "void F()\n{\n    G(a,\n\n      b);\n}\n");
    // Other carets still format.
    RequireSelected("void F()\n{\n$\n    a$=1;\n}\n", "void F()\n{\n\n    a = 1;\n}\n");
}

TEST_CASE("A selection formats complete units inside its bounds", "[shader-language][formatter][selection]")
{
    RequireSelected("void F()\n{\n@  a=1;\n  b=2;\n@  c=3;\n}\n", "void F()\n{\n    a = 1;\n    b = 2;\n  c=3;\n}\n");
    // Indentation grows at the start of the selection.
    RequireSelected("void F()\n{\n  @a=1;@\n}\n", "void F()\n{\n    a = 1;\n}\n");
    // A one-line statement formats even where its indentation is not selected.
    RequireSelected("void F()\n{\n        @a=1;@  \n}\n", "void F()\n{\n        a = 1;  \n}\n");
    RequireSelected("void F()\n{\n    a=1; @b=2;@ c=3;\n}\n", "void F()\n{\n    a=1; b = 2; c=3;\n}\n");
    RequireSelected("void F()\n{\n    a=1;@ b=2; @c=3;\n}\n", "void F()\n{\n    a=1;\n    b = 2;\n    c=3;\n}\n");
    RequireSelected("void F()\n{\n    a = 1;@\n\n\n    b=2;@\n}\n", "void F()\n{\n    a = 1;\n\n    b = 2;\n}\n");
    RequireSelected("@int32 a=1;\nvoid F(){}@", "int32 a = 1;\nvoid F()\n{\n}\n");
    // Comments beside the statement can stay outside.
    RequireSelected("void F()\n{\n    /* x */ @a=1;@  // y\n}\n", "void F()\n{\n    /* x */ a = 1;  // y\n}\n");
    // The braces of a construct are one unit.
    RequireSelected("void F()\n@{a=1;}@\n", "void F()\n{\n    a = 1;\n}\n");
}

TEST_CASE("A selection that cuts a unit is refused with its repairs", "[shader-language][formatter][selection]")
{
    RequireRefused("void F()\n{\n    a=G(@b,c)@;\n    d=1;\n}\n",
                   FormatRefusalReason::CrossesUnit,
                   "a=G(b,c);",
                   "void F()\n{\n    a=G(b,c);\n    d=1;\n}");
    RequireRefused("void F()\n{\n    a@=1;\n    d@=1;\n}\n",
                   FormatRefusalReason::CrossesUnit,
                   "a=1;\n    d=1;",
                   "void F()\n{\n    a=1;\n    d=1;\n}");
    // The end of one function and the start of the next.
    RequireRefused("void F()\n{\n    a=1;@\n}\nvoid G(@);\n",
                   FormatRefusalReason::CrossesUnit,
                   "void F()\n{\n    a=1;\n}\nvoid G();");
    RequireRefused("struct S\n{\n    int32 @A;\n    int32@ B;\n};\n",
                   FormatRefusalReason::CrossesUnit,
                   "int32 A;\n    int32 B;",
                   "struct S\n{\n    int32 A;\n    int32 B;\n};");
    // Expanding includes indentation that has to shrink.
    RequireRefused("void F()\n{\n      a@=1;@\n}\n",
                   FormatRefusalReason::CrossesUnit,
                   "  a=1;",
                   "void F()\n{\n      a=1;\n}");
    RequireRefused("void F()\n{\n      @if(a){b=1;}@\n}\n",
                   FormatRefusalReason::IndentationOutside,
                   "  if(a){b=1;}",
                   "void F()\n{\n      if(a){b=1;}\n}");
    RequireRefused("int32 a=1; // o@ne@\n", FormatRefusalReason::CrossesUnit, "int32 a=1; // one");
    // One refused selection refuses the request and says which one.
    const MarkedSource source = ReadMarks("a=1;$\nb=2;\nc@=3@;\n");
    const Outcome outcome = Format(source.Text, source.Selections);
    CHECK(outcome.Refusal.SelectionIndex == 1);
}

TEST_CASE("Incomplete code is refused and its neighbors still format", "[shader-language][formatter][selection]")
{
    RequireRefused("void F()\n{\n    a=G(b$\n}\n", FormatRefusalReason::IncompleteUnit, "a=G(b");
    RequireRefused("void $F()\n{\n    a=1\n}\n", FormatRefusalReason::IncompleteUnit, "void F()\n{\n    a=1\n}");
    RequireRefused("void F()\n{\n    a$=1;\n    b=2", FormatRefusalReason::None);
    RequireSelected("void F()\n{\n    a$=1;\n    b=2", "void F()\n{\n    a = 1;\n    b=2");
    RequireSelected("}\nint32 a$=1;\n", "}\nint32 a = 1;\n");
    FormatRefusal refusal;
    FormatResult result;
    const std::string_view broken = "a = 1; /*";
    const FormatSpan caret{0, 0};
    CHECK(FormatSelections({broken.data(), broken.size()}, GetStyle(), {&caret, 1}, refusal, result) == Status::Failed);
    CHECK(static_cast<int>(refusal.Reason) == 0);
    CHECK(result.Diagnostics.IsEmpty() == false);
}

TEST_CASE("Several carets and selections merge", "[shader-language][formatter][selection]")
{
    RequireSelected("void F(){\n  a$=1;\n  b$=2;b$=3;\n  c=4;\n  @d=5;@\n}\n",
                    "void F(){\n    a = 1;\n    b = 2;\n    b = 3;\n  c=4;\n    d = 5;\n}\n");
    // A caret inside a selected construct adds nothing.
    RequireSelected("@void F(){a$=1;}@\n", "void F()\n{\n    a = 1;\n}\n");
}

TEST_CASE("Selection formatting rejects unusable requests", "[shader-language][formatter][selection]")
{
    const std::string text = "// \xC3\xA9\na=1;\n";
    FormatRefusal refusal;
    FormatResult result;
    const FormatStyle unresolved;
    const FormatSpan whole{0, text.size()};
    const BorrowedView<const char> source{text.data(), text.size()};
    CHECK(FormatSelections(source, unresolved, {&whole, 1}, refusal, result) == Status::InvalidRequest);
    CHECK(FormatSelections(source, GetStyle(), {}, refusal, result) == Status::InvalidRequest);
    for (const FormatSpan& bad : {FormatSpan{text.size() + 1, 0},
                                  FormatSpan{0, text.size() + 1},
                                  FormatSpan{1, ~usize{0}},
                                  FormatSpan{4, 0},
                                  FormatSpan{0, 4}})
    {
        CHECK(FormatSelections(source, GetStyle(), {&bad, 1}, refusal, result) == Status::InvalidRequest);
    }
    CHECK(FormatSelections(source, GetStyle(), {&whole, 1}, refusal, result) == Status::Ready);
}

TEST_CASE("LUSL selections respect controls and keep standalone prose anchored",
          "[shader-language][formatter][selection]")
{
    RequireSelected("// lusl-format off\na$= 1;\n// lusl-format on\nb=2;\n",
                    "// lusl-format off\na= 1;\n// lusl-format on\nb=2;\n");
    RequireSelected("// lusl-format skip\n@a= 1;\nb=2;@\n", "// lusl-format skip\na= 1;\nb = 2;\n");
    RequireSelected("// lusl-format keep\na$=F(1,\n2);\n", "// lusl-format keep\na = F(1,\n      2);\n");
    RequireSelected("// A short sentence\n// on two lines.\na$=1;// attached\n",
                    "// A short sentence\n// on two lines.\na = 1;  // attached\n");
}

TEST_CASE("Formatting keeps the line endings of the source", "[shader-language][formatter][selection]")
{
    const std::string crlf = "void F(){ // open\r\na=1;b=2;\r\n\r\n\r\n  c=3; // one\r\n}\r\n";
    FormatResult result;
    REQUIRE(FormatSource(crlf, result) == Status::Ready);
    CHECK(std::string_view(result.Text.GetData(), result.Text.GetSize()) ==
          "void F()\r\n{  // open\r\n    a = 1;\r\n    b = 2;\r\n\r\n    c = 3;  // one\r\n}\r\n");
    RequireSelected("void F()\r\n{\r\n    // one\r\n    a=1;b$=2;\r\n}\r\n",
                    "void F()\r\n{\r\n    // one\r\n    a=1;\r\n    b = 2;\r\n}\r\n");
    // An editor cannot place a caret between the two bytes of a line break after a comment.
    RequireSelected("void F()\r\n{\r\n  @a=1; // one@\r\n}\r\n", "void F()\r\n{\r\n    a = 1;  // one\r\n}\r\n");
    // Mixed endings stay where they are.
    REQUIRE(FormatSource("int32 a=1;\r\nint32 b=2;\nint32 c=3;\r\n", result) == Status::Ready);
    CHECK(std::string_view(result.Text.GetData(), result.Text.GetSize()) ==
          "int32 a = 1;\r\nint32 b = 2;\nint32 c = 3;\r\n");
}

TEST_CASE("Selecting everything equals formatting the document", "[shader-language][formatter][selection]")
{
    const std::string text(MESSY);
    FormatResult whole;
    REQUIRE(FormatSource({text.data(), text.size()}, GetStyle(), whole) == Status::Ready);
    const Outcome selected = Format(text, {{0, text.size()}});
    CHECK(selected.Text == std::string(whole.Text.GetData(), whole.Text.GetSize()));
}

TEST_CASE("Every caret formats once and stays in its statement", "[shader-language][formatter][selection]")
{
    for (const bool hasCrLf : {false, true})
    {
        std::string text;
        for (const char value : MESSY)
        {
            text += value == '\n' && hasCrLf == true ? "\r\n" : std::string(1, value);
        }
        for (usize offset = 0; offset <= text.size(); ++offset)
        {
            CAPTURE(offset, hasCrLf);
            const Outcome outcome = Format(text, {{offset, 0}});
            if (outcome.Refusal.Reason != FormatRefusalReason::None)
            {
                REQUIRE(outcome.Refusal.Reason == FormatRefusalReason::NoTarget);
                continue;
            }
            // A caret at the start of a token keeps its statement across the edits.
            if (offset == text.size() || text[offset] == ' ' || text[offset] == '\r' || text[offset] == '\n')
            {
                continue;
            }
            // Between `;` and `}` it means the statement, so it stays behind an added line break.
            const bool isBeforeBrace = text[offset] == '}';
            usize moved = offset;
            for (const FormatEdit& edit : outcome.Edits)
            {
                if (edit.Original.Offset + edit.Original.Size <= offset &&
                    (isBeforeBrace == false || edit.Original.Offset < offset))
                {
                    moved += edit.ReplacementSize - edit.Original.Size;
                }
            }
            const Outcome again = Format(outcome.Text, {{moved, 0}});
            INFO("formatted:\n" << outcome.Text << "\nagain:\n" << again.Text);
            REQUIRE(again.Edits.IsEmpty() == true);
        }
    }
}

TEST_CASE("Every selection stays in bounds or offers a repair that works", "[shader-language][formatter][selection]")
{
    const std::string text(MESSY);
    constexpr usize STEP = 7;
    for (usize begin = 0; begin < text.size(); begin += STEP)
    {
        for (usize end = begin + 2; end <= text.size(); end += STEP)
        {
            CAPTURE(begin, end);
            const Outcome outcome = Format(text, {{begin, end - begin}});
            for (const FormatEdit& edit : outcome.Edits)
            {
                REQUIRE(edit.Original.Offset >= begin);
                REQUIRE(edit.Original.Offset + edit.Original.Size <= end);
            }
            REQUIRE(outcome.Refusal.Reason != FormatRefusalReason::IncompleteUnit);
            for (const FormatSpan& repair : {outcome.Refusal.Statement, outcome.Refusal.Declaration})
            {
                if (repair.Size != 0)
                {
                    REQUIRE(repair.Offset + repair.Size <= text.size());
                    const Outcome repaired = Format(text, {repair});
                    REQUIRE(static_cast<int>(repaired.Refusal.Reason) == 0);
                }
            }
            if (outcome.Refusal.Reason == FormatRefusalReason::CrossesUnit)
            {
                REQUIRE(outcome.Refusal.Statement.Size != 0);
            }
        }
    }
}

namespace
{
/// Format Slang selections with `layout` standing in for clang-format's output.
Outcome FormatSlang(const std::string& text, std::string_view layout, const Array<FormatSpan>& selections)
{
    Outcome outcome;
    FormatResult result;
    const Status status = FormatSlangSelections({text.data(), text.size()},
                                                {layout.data(), layout.size()},
                                                {selections.GetData(), selections.GetSize()},
                                                outcome.Refusal,
                                                result);
    INFO("text:\n" << text);
    REQUIRE((status == Status::Ready) == (outcome.Refusal.Reason == FormatRefusalReason::None));
    outcome.Text = status == Status::Ready ? std::string(result.Text.GetData(), result.Text.GetSize()) : text;
    outcome.Edits = Move(result.Edits);
    return outcome;
}

void RequireSlangSelected(std::string_view marked, std::string_view layout, std::string_view expected)
{
    const MarkedSource source = ReadMarks(marked);
    const Outcome outcome = FormatSlang(source.Text, layout, source.Selections);
    CHECK(static_cast<int>(outcome.Refusal.Reason) == 0);
    CHECK(outcome.Text == expected);
}

/// Require that the two texts are rejected without a refusal and with a reason.
void RequireSlangRejected(std::string_view text, std::string_view layout)
{
    const FormatSpan caret{};
    FormatRefusal refusal;
    FormatResult result;
    REQUIRE(FormatSlangSelections({text.data(), text.size()},
                                  {layout.data(), layout.size()},
                                  {&caret, 1},
                                  refusal,
                                  result) == Status::Failed);
    CHECK(refusal.Reason == FormatRefusalReason::None);
    CHECK(result.Text.IsEmpty() == true);
    CHECK(result.Edits.IsEmpty() == true);
    CHECK(result.Diagnostics.IsEmpty() == false);
}
} // namespace

TEST_CASE("Slang selections take the layout of the chosen code only", "[shader-language][formatter][selection]")
{
    constexpr std::string_view LAYOUT = "[shader(\"compute\")]\n"
                                        "void Main(uint id)\n"
                                        "{\n"
                                        "    float a = 1;\n"
                                        "    float b = Load<Texture2D<float>>(a);\n"
                                        "}\n"
                                        "struct Tap\n"
                                        "{\n"
                                        "    property float X\n"
                                        "    {\n"
                                        "        get { return 1; }\n"
                                        "    }\n"
                                        "}\n";
    RequireSlangSelected("[shader(\"compute\")] void Main(uint id){\n"
                         "float a=1;$\n"
                         "  float b=Load<Texture2D<float> >(a);\n"
                         "}\n"
                         "struct Tap{ property float X{get{return 1;}} }\n",
                         LAYOUT,
                         "[shader(\"compute\")] void Main(uint id){\n"
                         "    float a = 1;\n"
                         "  float b=Load<Texture2D<float> >(a);\n"
                         "}\n"
                         "struct Tap{ property float X{get{return 1;}} }\n");
    // Closing up `> >` would join two tokens, so that gap stays while the rest of the statement changes.
    RequireSlangSelected("[shader(\"compute\")] void Main(uint id){\n"
                         "float a=1;\n"
                         "@  float b=Load<Texture2D<float> >(a);\n"
                         "@}\n"
                         "struct Tap{ property float X{get{return 1;}} }\n",
                         LAYOUT,
                         "[shader(\"compute\")] void Main(uint id){\n"
                         "float a=1;\n"
                         "    float b = Load<Texture2D<float> >(a);\n"
                         "}\n"
                         "struct Tap{ property float X{get{return 1;}} }\n");
    // A type without its optional semicolon is a complete declaration.
    RequireSlangSelected("[shader(\"compute\")] void Main(uint id){\n"
                         "float a=1;\n"
                         "  float b=Load<Texture2D<float> >(a);\n"
                         "}\n"
                         "str$uct Tap{ property float X{get{return 1;}} }\n",
                         LAYOUT,
                         "[shader(\"compute\")] void Main(uint id){\n"
                         "float a=1;\n"
                         "  float b=Load<Texture2D<float> >(a);\n"
                         "}\n"
                         "struct Tap\n"
                         "{\n"
                         "    property float X\n"
                         "    {\n"
                         "        get { return 1; }\n"
                         "    }\n"
                         "}\n");
}

TEST_CASE("Slang selections keep Slang spellings, comments and line endings", "[shader-language][formatter][selection]")
{
    // The marks of ReadMarks are Slang spellings here, so this case names its caret by offset.
    const std::string text = "float F(float x){\r\n"
                             "//keep  é\r\n"
                             "return spirv_asm{ result:$$float = OpFNegate $x; };\r\n"
                             "}\r\n"
                             "let s=R\"tag(a)\"b\r\n"
                             "$)tag\"+'\"'+\"\\0\";\r\n";
    const std::string layout = "float F(float x)\r\n"
                               "{\r\n"
                               "    // keep é\r\n"
                               "    return spirv_asm{ result:$$float = OpFNegate $x; };\r\n"
                               "}\r\n"
                               "let s = R\"tag(a)\"b\r\n"
                               "$)tag\" + '\"' + \"\\0\";\r\n";
    const Outcome function = FormatSlang(text, layout, {{text.find("F("), 0}});
    CHECK(function.Text == "float F(float x)\r\n"
                           "{\r\n"
                           "    //keep  é\r\n"
                           "    return spirv_asm{ result:$$float = OpFNegate $x; };\r\n"
                           "}\r\n" +
                               text.substr(text.find("let")));
    const Outcome string = FormatSlang(text, layout, {{text.find("let"), 0}});
    CHECK(string.Text == text.substr(0, text.find("let")) + layout.substr(layout.find("let")));
}

TEST_CASE("Slang selections are refused like LUSL selections", "[shader-language][formatter][selection]")
{
    const MarkedSource source = ReadMarks("void F(){\n  a@=1; b=@2;\n}\n");
    const Outcome outcome = FormatSlang(source.Text, "void F()\n{\n    a = 1;\n    b = 2;\n}\n", source.Selections);
    CHECK(outcome.Refusal.Reason == FormatRefusalReason::CrossesUnit);
    CHECK(Slice(source.Text, outcome.Refusal.Statement) == "a=1; b=2;");
    CHECK(Slice(source.Text, outcome.Refusal.Declaration) == source.Text.substr(0, source.Text.size() - 1));
}

TEST_CASE("Slang selections reject a layout of other code", "[shader-language][formatter][selection]")
{
    RequireSlangRejected("a = 1;\n", "a = 2;\n");
    RequireSlangRejected("a = 1;\n", "a = 1;\nb;\n");
    RequireSlangRejected("a = 1;\nb;\n", "a = 1;\n");
    RequireSlangRejected("a = 1; // one\n", "a = 1; // two\n");
    RequireSlangRejected("a = \"\n", "a = 1;\n");
    FormatRefusal refusal;
    FormatResult result;
    const FormatSpan outside{ .Offset = 9, .Size = 0 };
    CHECK(FormatSlangSelections({"a;\n", 3}, {"a;\n", 3}, {&outside, 1}, refusal, result) == Status::InvalidRequest);
    CHECK(FormatSlangSelections({"a;\n", 3}, {"a;\n", 3}, {}, refusal, result) == Status::InvalidRequest);
}
