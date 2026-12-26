#include "syntax_test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using ludus::tooling::shader_language::Diagnostic;
using ludus::tooling::shader_language::DiagnosticCode;
using ludus::tooling::shader_language::GetDiagnosticCodeName;
using ludus::tooling::shader_language::MAX_SYNTAX_DEPTH;
using ludus::tooling::shader_language::Parse;
using ludus::tooling::shader_language::PreprocessRequest;
using ludus::tooling::shader_language::PreprocessResult;
using ludus::tooling::shader_language::Status;
using ludus::tooling::shader_language::SyntaxKind;
using ludus::tooling::shader_language::SyntaxTree;
using ludus::tooling::shader_language::test::ParsedSource;

/// Parse `text` and return the dump of its first declaration; fails the test unless Ready.
std::string ParseFirst(const std::string& text)
{
    const ParsedSource parsed(text);
    INFO(text);
    for (const Diagnostic& diagnostic : parsed.GetTree().Diagnostics)
    {
        INFO(GetDiagnosticCodeName(diagnostic.Code)
             << " at " << diagnostic.Location.Line << ":" << diagnostic.Location.Column << ": "
             << diagnostic.Message.GetView());
        CHECK(false);
    }
    REQUIRE(parsed.GetStatus() == Status::Ready);
    return parsed.DumpFirstDeclaration();
}

/// Parse a function body and return the dump of its block.
std::string ParseBody(const std::string& body)
{
    const std::string dump = ParseFirst("void F()\n{\n" + body + "\n}\n");
    const std::string prefix = "(function-declaration F (type void) ";
    REQUIRE(dump.starts_with(prefix) == true);
    return dump.substr(prefix.size(), dump.size() - prefix.size() - 1);
}

/// Parse `text`, which must fail with `code`.
void RequireSyntaxError(const std::string& text, DiagnosticCode code)
{
    const ParsedSource parsed(text);
    INFO(text);
    REQUIRE(parsed.GetPreprocessStatus() == Status::Ready);
    CHECK(parsed.GetStatus() == Status::Failed);
    CHECK(parsed.HasDiagnostic(code) == true);
}
} // namespace

TEST_CASE("LUSL parser reads variable declarations", "[shader-language][parser]")
{
    CHECK(ParseFirst("static const uint32 COUNT = 4;") ==
          "(variable-declaration static const COUNT (type uint32) (number-literal 4))");
    CHECK(ParseFirst("float32 weights[COUNT][2] = 0;") ==
          "(variable-declaration weights (type float32) (array-size (name COUNT)) (array-size (number-literal 2)) "
          "(number-literal 0))");
    CHECK(ParseFirst("groupshared float32x4 tile[TILE] = void;") ==
          "(variable-declaration groupshared tile (type float32x4) (array-size (name TILE)) (void-initializer void))");
    CHECK(ParseFirst("Texture2D<float32x4> albedo;") ==
          "(variable-declaration albedo (type Texture2D (type float32x4)))");
    CHECK(ParseFirst("Outer<Inner<float32>, 4> nested;") ==
          "(variable-declaration nested (type Outer (type Inner (type float32)) (number-literal 4)))");
    CHECK(ParseFirst("Array<Array<uint32>> twice;") ==
          "(variable-declaration twice (type Array (type Array (type uint32))))");
    CHECK(ParseFirst("SceneQuery::Kind kind;") == "(variable-declaration kind (type Kind))");
}

TEST_CASE("LUSL parser reads functions, parameters and attributes", "[shader-language][parser]")
{
    CHECK(ParseFirst("[stage(compute), threads(8, 8, 1)]\nvoid Main(in uint32x3 id : DispatchThreadId) {}") ==
          "(function-declaration Main (attribute stage (name compute)) (attribute threads (number-literal 8) "
          "(number-literal 8) (number-literal 1)) (type void) (parameter in id (type uint32x3) (semantic "
          "DispatchThreadId)) (block))");
    CHECK(ParseFirst("bool Trace(SceneContext scene, out float32x3 radiance, inout uint32 seed = 1);") ==
          "(function-declaration Trace (type bool) (parameter scene (type SceneContext)) (parameter out radiance "
          "(type float32x3)) (parameter inout seed (type uint32) (number-literal 1)))");
}

TEST_CASE("LUSL parser reads const parameters", "[shader-language][parser]")
{
    CHECK(ParseFirst("float32x3 Shade(const float32x3 normalWorld, const in uniform uint32 mode);") ==
          "(function-declaration Shade (type float32x3) (parameter const normalWorld (type float32x3)) (parameter "
          "const in mode (type uint32)))");
    // The checker, not the parser, rejects `const` on a written parameter.
    CHECK(ParseFirst("void Store(const out float32 outValue);") ==
          "(function-declaration Store (type void) (parameter const out outValue (type float32)))");
}

TEST_CASE("LUSL parser moves a misplaced parameter const to the front", "[shader-language][parser]")
{
    // `const` follows the direction: the fix removes it there and inserts it before `in`.
    const ParsedSource misplaced("float32 F(in const float32 x);");
    REQUIRE(misplaced.GetTree().Diagnostics.GetSize() == 1);
    const Diagnostic& moved = misplaced.GetTree().Diagnostics[0];
    CHECK(moved.Code == DiagnosticCode::UnexpectedToken);
    CHECK(moved.Message.GetView().find("write 'const in ...'") != std::string_view::npos);
    REQUIRE(moved.Fix.EditCount == 2);
    CHECK(moved.Fix.Edits[1].Inserted.GetView() == "const ");

    // A repeated `const` is removed.
    const ParsedSource repeated("float32 F(const uniform const float32 x);");
    REQUIRE(repeated.GetTree().Diagnostics.GetSize() == 1);
    const Diagnostic& removed = repeated.GetTree().Diagnostics[0];
    CHECK(removed.Message.GetView().find("'const' appears twice") != std::string_view::npos);
    REQUIRE(removed.Fix.EditCount == 1);
    CHECK(removed.Fix.Edits[0].Inserted.GetView().empty() == true);
    RequireSyntaxError("float32 F(in uniform const float32 x);", DiagnosticCode::UnexpectedToken);
}

TEST_CASE("LUSL parser reads structs, enums, extern blocks and static asserts", "[shader-language][parser]")
{
    CHECK(ParseFirst("struct Hit\n{\n    float32x3 PositionWorld;\n    uint32 Count = 1;\n    float32 Get() { return "
                     "1; }\n};") ==
          "(struct-declaration Hit (variable-declaration PositionWorld (type float32x3)) (variable-declaration Count "
          "(type uint32) (number-literal 1)) (function-declaration Get (type float32) (block (return-statement return "
          "(number-literal 1)))))");
    CHECK(ParseFirst("enum class Mode : uint32 { Off, On = 2, };") ==
          "(enum-declaration Mode (type uint32) (enumerator Off) (enumerator On (number-literal 2)))");
    CHECK(ParseFirst("extern slang \"math.slang\"\n{\n    static const float32 PI;\n    float32 Luminance(in "
                     "float32x3 rgb);\n}") ==
          "(extern-slang-block \"math.slang\" (variable-declaration static const PI (type float32)) "
          "(function-declaration Luminance (type float32) (parameter in rgb (type float32x3))))");
    CHECK(ParseFirst("static_assert(COUNT > 1, \"need two\");") ==
          "(static-assert static_assert (binary-expression > (name COUNT) (number-literal 1)) (string-literal \"need "
          "two\"))");
}

TEST_CASE("LUSL parser reads statements", "[shader-language][parser]")
{
    CHECK(ParseBody("float32 x = 0; x += 2; x = Foo(x); i++; --j;") ==
          "(block (variable-declaration x (type float32) (number-literal 0)) (assignment-statement += (name x) "
          "(number-literal 2)) (assignment-statement = (name x) (call-expression (name Foo) (argument (name x)))) "
          "(increment-statement ++ (name i)) (increment-statement -- (name j)))");
    CHECK(ParseBody("if (a == true) { Go(); } else if (b) { Stop(); } else {}") ==
          "(block (if-statement (binary-expression == (name a) (boolean-literal true)) (block (expression-statement "
          "(call-expression (name Go)))) (if-statement (name b) (block (expression-statement (call-expression "
          "(name Stop)))) (block))))");
    CHECK(ParseBody("[unroll] for (uint32 i = 0; i < COUNT; i++) { continue; }") ==
          "(block (for-statement (attribute unroll) (variable-declaration i (type uint32) (number-literal 0)) "
          "(binary-expression < (name i) (name COUNT)) (increment-statement ++ (name i)) (block (continue-statement "
          "continue))))");
    CHECK(ParseBody("for (;;) { break; }") ==
          "(block (for-statement (empty) (empty) (empty) (block (break-statement break))))");
    CHECK(ParseBody("while (x < 1) { x += 1; } do { discard; } while (y);") ==
          "(block (while-statement (binary-expression < (name x) (number-literal 1)) (block (assignment-statement += "
          "(name x) (number-literal 1)))) (do-statement (block (discard-statement discard)) (name y)))");
    CHECK(ParseBody("switch (mode) { case Mode::Off: [[fallthrough]]; case Mode::On: return; default: break; }") ==
          "(block (switch-statement (name mode) (case-clause case (scope-expression :: (name Mode) (name Off)) "
          "(fallthrough-statement fallthrough)) (case-clause case (scope-expression :: (name Mode) (name On)) "
          "(return-statement return)) (case-clause default (break-statement break))))");
}

TEST_CASE("LUSL parser reads expressions with C precedence", "[shader-language][parser]")
{
    CHECK(ParseBody("x = a + b * c - d;") ==
          "(block (assignment-statement = (name x) (binary-expression - (binary-expression + (name a) "
          "(binary-expression * (name b) (name c))) (name d))))");
    CHECK(ParseBody("x = a || b && c == d << 1;") ==
          "(block (assignment-statement = (name x) (binary-expression || (name a) (binary-expression && (name b) "
          "(binary-expression == (name c) (binary-expression << (name d) (number-literal 1)))))))");
    CHECK(ParseBody("x = c ? -a : ~b;") ==
          "(block (assignment-statement = (name x) (conditional-expression (name c) (unary-expression - (name a)) "
          "(unary-expression ~ (name b)))))");
    CHECK(ParseBody("x = hit.Normals[i](1).xyz;") ==
          "(block (assignment-statement = (name x) (member-expression xyz (call-expression (index-expression "
          "(member-expression Normals (name hit)) (name i)) (argument (number-literal 1))))))");
    CHECK(ParseBody("x = (a + b) * float32(c);") ==
          "(block (assignment-statement = (name x) (binary-expression * (parenthesized-expression "
          "(binary-expression + (name a) (name b))) (call-expression (name float32) (argument (name c))))))");
}

TEST_CASE("LUSL parser reads named arguments, call marks and initializers", "[shader-language][parser]")
{
    CHECK(ParseBody("Trace(scene, inout seed, ray = r, outRadiance = out radiance);") ==
          "(block (expression-statement (call-expression (name Trace) (argument (name scene)) (argument inout (name "
          "seed)) (argument ray (name r)) (argument out outRadiance (name radiance)))))");
    CHECK(ParseBody("Hit hit = { .PositionWorld = p, .Count = 1, };") ==
          "(block (variable-declaration hit (type Hit) (initializer-list { (field-initializer PositionWorld (name p)) "
          "(field-initializer Count (number-literal 1)))))");
    CHECK(ParseBody("hit = {};") == "(block (assignment-statement = (name hit) (initializer-list {)))");
}

TEST_CASE("LUSL parser reads directional argument bindings", "[shader-language][parser]")
{
    CHECK(ParseBody("Trace(ray = ray, radiance => radiance, seed <=> seeds[i]);") ==
          "(block (expression-statement (call-expression (name Trace) (argument ray (name ray)) (argument out radiance "
          "(name radiance)) (argument inout seed (index-expression (name seeds) (name i))))))");
    // The value is a whole expression: comparisons and nested calls stay inside it.
    CHECK(ParseBody("Take(isLess = a <= b, isMore = a >= Pick(value = c));") ==
          "(block (expression-statement (call-expression (name Take) (argument isLess (binary-expression <= (name a) "
          "(name b))) (argument isMore (binary-expression >= (name a) (call-expression (name Pick) (argument value "
          "(name c))))))))");
}

TEST_CASE("LUSL parser requires both sides of a named argument", "[shader-language][parser]")
{
    for (const std::string_view call : {"G(ray =);",
                                        "G(ray =>);",
                                        "G(queries <=>);",
                                        "G(ray =>, seed = 1);",
                                        "G(=> ray);",
                                        "G(<=> queries);",
                                        "G(= launch);"})
    {
        INFO(call);
        RequireSyntaxError("void F() { " + std::string(call) + " }", DiagnosticCode::IncompleteArgumentBinding);
    }
    // Outside an argument the operators are not expressions, and a mark cannot repeat them.
    RequireSyntaxError("void F() { bool isLess = a => b; }", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("void F() { a <=> b; }", DiagnosticCode::ExpressionWithoutEffect);
    RequireSyntaxError("void F() { G(a + b => c); }", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("void F() { G(values[0] => c); }", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("void F() { G(ray => out r); }", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("void F() { G(ray => r, 2); }", DiagnosticCode::PositionalAfterNamed);
}

TEST_CASE("LUSL parser enforces LUSL syntax rules", "[shader-language][parser]")
{
    RequireSyntaxError("float32 a, b;", DiagnosticCode::MultipleDeclarators);
    RequireSyntaxError("void F() { if (a = b) {} }", DiagnosticCode::AssignmentInExpression);
    RequireSyntaxError("void F() { G(x += 1); }", DiagnosticCode::AssignmentInExpression);
    RequireSyntaxError("void F() { x = y++; }", DiagnosticCode::AssignmentInExpression);
    RequireSyntaxError("void F() { if (!a) {} }", DiagnosticCode::LogicalNot);
    RequireSyntaxError("void F() { x = (float32)y; }", DiagnosticCode::CStyleCast);
    RequireSyntaxError("void F() { a + b; }", DiagnosticCode::ExpressionWithoutEffect);
    RequireSyntaxError("void F() { ; }", DiagnosticCode::ExpressionWithoutEffect);
    RequireSyntaxError("void F() { G(a = 1, 2); }", DiagnosticCode::PositionalAfterNamed);
    RequireSyntaxError("enum Mode : uint32 { A };", DiagnosticCode::UnscopedEnum);
    RequireSyntaxError("dynamic Material other;", DiagnosticCode::LaterPhaseConstruct);
    RequireSyntaxError("dynamic Material m;", DiagnosticCode::LaterPhaseConstruct);
    RequireSyntaxError("template <Material M> struct Holder { };", DiagnosticCode::LaterPhaseConstruct);
    RequireSyntaxError("float32 return = 1;", DiagnosticCode::KeywordAsName);
    RequireSyntaxError("float32 x = 1", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("void F() { case 1: break; }", DiagnosticCode::UnexpectedToken);
    RequireSyntaxError("Hit hit = { 1, 2 };", DiagnosticCode::PositionalInitializer);
    RequireSyntaxError("Hit hit = { .A = 1, 2 };", DiagnosticCode::PositionalInitializer);
    RequireSyntaxError("void F() { G({ a }); }", DiagnosticCode::PositionalInitializer);
    RequireSyntaxError("Hit hit = { .A = 1;", DiagnosticCode::UnexpectedToken);
}

TEST_CASE("LUSL parser names the repair of a positional initializer list", "[shader-language][parser]")
{
    const ParsedSource parsed(
        "void F()\n{\n    float32x3 corners[COUNT] =\n    {\n        a,\n        b,\n    };\n}\n");
    REQUIRE(parsed.GetTree().Diagnostics.GetSize() == 1);
    const Diagnostic& diagnostic = parsed.GetTree().Diagnostics[0];
    CHECK(diagnostic.Code == DiagnosticCode::PositionalInitializer);
    CHECK(diagnostic.Location.Line == 5);
    CHECK(diagnostic.Location.Column == 9);
    CHECK(diagnostic.Message.GetView().find("'= 0' and assign each element") != std::string_view::npos);
    CHECK(diagnostic.Message.GetView().find("{ .Name = value }") != std::string_view::npos);
}

TEST_CASE("LUSL parser offers the missing '.' of a designated initializer", "[shader-language][parser]")
{
    const ParsedSource parsed("Hit hit = { Count = 1 };");
    REQUIRE(parsed.GetTree().Diagnostics.GetSize() == 1);
    const Diagnostic& diagnostic = parsed.GetTree().Diagnostics[0];
    CHECK(diagnostic.Code == DiagnosticCode::UnexpectedToken);
    CHECK(diagnostic.Message.GetView().find("'.Count = value'") != std::string_view::npos);
    REQUIRE(diagnostic.Fix.EditCount == 1);
    CHECK(diagnostic.Fix.Edits[0].Inserted.GetView() == ".");
}

TEST_CASE("LUSL parser keeps block braces after an initializer-list error", "[shader-language][parser]")
{
    // The list's own '}' must not end the loop body: the statements after it, and the
    // declarations after the function, parse without cascading errors.
    const ParsedSource parsed(
        "void F()\n{\n    for (uint32 i = 0; i < n; ++i)\n    {\n        float32x3 p[COUNT] =\n"
        "        {\n            { x, y },\n            q,\n        };\n        x = (float32)y;\n"
        "    }\n    for (uint32 j = 0; j < n; ++j)\n    {\n        Done();\n    }\n    return;\n}\n"
        "uint32 after = 1;\n");
    CHECK(parsed.GetStatus() == Status::Failed);
    REQUIRE(parsed.GetTree().Diagnostics.GetSize() == 2);
    CHECK(parsed.GetTree().Diagnostics[0].Code == DiagnosticCode::PositionalInitializer);
    CHECK(parsed.GetTree().Diagnostics[1].Code == DiagnosticCode::CStyleCast);
    CHECK(parsed.Dump().find("(expression-statement (call-expression (name Done)))") != std::string::npos);
    CHECK(parsed.Dump().find("(variable-declaration after (type uint32) (number-literal 1))") != std::string::npos);

    // An unterminated list stops at its ';' and leaves the enclosing block intact.
    const ParsedSource unterminated("void F()\n{\n    Hit hit = { .A = 1;\n    Good();\n}\nuint32 after = 1;\n");
    REQUIRE(unterminated.GetTree().Diagnostics.GetSize() == 1);
    CHECK(unterminated.Dump().find("(expression-statement (call-expression (name Good)))") != std::string::npos);
    CHECK(unterminated.Dump().find("(variable-declaration after (type uint32) (number-literal 1))") !=
          std::string::npos);
}

TEST_CASE("LUSL parser recovers and reports independent errors", "[shader-language][parser]")
{
    const ParsedSource parsed("float32 a, b;\nvoid F()\n{\n    x = (float32)y;\n    Good();\n    a + b;\n}\nuint32 "
                              "after = 1;\n");
    CHECK(parsed.GetStatus() == Status::Failed);
    CHECK(parsed.HasDiagnostic(DiagnosticCode::MultipleDeclarators) == true);
    CHECK(parsed.HasDiagnostic(DiagnosticCode::CStyleCast) == true);
    CHECK(parsed.HasDiagnostic(DiagnosticCode::ExpressionWithoutEffect) == true);
    CHECK(parsed.GetTree().Diagnostics.GetSize() == 3);
    // The declaration after the errors is still parsed.
    CHECK(parsed.Dump().find("(variable-declaration after (type uint32) (number-literal 1))") != std::string::npos);
    CHECK(parsed.Dump().find("(expression-statement (call-expression (name Good)))") != std::string::npos);
}

TEST_CASE("LUSL parser skips the rest of a call after an argument error", "[shader-language][parser]")
{
    const ParsedSource parsed("void F()\n{\n    G(a = 1, 2, (3));\n    H();\n}\n");
    CHECK(parsed.GetStatus() == Status::Failed);
    REQUIRE(parsed.GetTree().Diagnostics.GetSize() == 1);
    CHECK(parsed.GetTree().Diagnostics[0].Code == DiagnosticCode::PositionalAfterNamed);
    CHECK(parsed.Dump().find("(expression-statement (call-expression (name H)))") != std::string::npos);
}

TEST_CASE("LUSL parser records token ranges and locations", "[shader-language][parser]")
{
    const ParsedSource parsed("\nvoid F()\n{\n    float32 x = 1;\n}\n");
    REQUIRE(parsed.GetStatus() == Status::Ready);
    const SyntaxTree& tree = parsed.GetTree();
    const ludus::foundation::uint32 function = tree.Nodes[0].FirstChild;
    CHECK(parsed.Spell(tree.Nodes[function].FirstToken) == "void");
    CHECK(parsed.Spell(tree.Nodes[function].LastToken) == "}");
    CHECK(tree.Nodes[0].FirstToken == 0);
    CHECK(parsed.Spell(tree.Nodes[0].LastToken) == "}");

    const ParsedSource failing("void F()\n{\n    x = (float32)y;\n}\n");
    REQUIRE(failing.GetTree().Diagnostics.GetSize() == 1);
    CHECK(failing.GetTree().Diagnostics[0].Location.Line == 3);
}

TEST_CASE("LUSL parser bounds its nesting", "[shader-language][parser]")
{
    std::string deep = "void F() { x = ";
    for (ludus::foundation::usize i = 0; i < MAX_SYNTAX_DEPTH * 2; ++i)
    {
        deep += '(';
    }
    deep += '1';
    for (ludus::foundation::usize i = 0; i < MAX_SYNTAX_DEPTH * 2; ++i)
    {
        deep += ')';
    }
    deep += "; }";
    RequireSyntaxError(deep, DiagnosticCode::SyntaxDepthLimit);
}

TEST_CASE("LUSL parser needs a successful preprocessing result", "[shader-language][parser]")
{
    const PreprocessRequest request;
    const PreprocessResult preprocessed;
    SyntaxTree tree;
    CHECK(Parse(request, preprocessed, tree) == Status::InvalidRequest);
    CHECK(tree.Diagnostics.GetSize() == 1);

    const ParsedSource expanded("#define DECLARE(type, name) type name = 0;\nDECLARE(float32, x)\n");
    REQUIRE(expanded.GetStatus() == Status::Ready);
    CHECK(expanded.DumpFirstDeclaration() == "(variable-declaration x (type float32) (number-literal 0))");
    const SyntaxTree& expandedTree = expanded.GetTree();
    CHECK(expandedTree.Nodes[expandedTree.Nodes[0].FirstChild].Kind == SyntaxKind::VariableDeclaration);
}

TEST_CASE("LUSL parser accepts braced control flow in every form", "[shader-language][parser]")
{
    CHECK(ParseBody("if (a == true) {} else if (b == true) {} else {}") ==
          "(block (if-statement (binary-expression == (name a) (boolean-literal true)) (block) (if-statement "
          "(binary-expression == (name b) (boolean-literal true)) (block) (block))))");
    CHECK(ParseBody("if constexpr (false) {} else if constexpr (true) {} else {}") ==
          "(block (if-statement (boolean-literal false) (block) (if-statement (boolean-literal true) (block) "
          "(block))))");
    CHECK(ParseBody("if (a == true) { if (b == true) { return; } else { continue; } }") ==
          "(block (if-statement (binary-expression == (name a) (boolean-literal true)) (block (if-statement "
          "(binary-expression == (name b) (boolean-literal true)) (block (return-statement return)) (block "
          "(continue-statement continue))))))");
    CHECK(ParseBody("[branch] if (a == true) { return; } [unroll] for (;;) {} [loop] while (a == true) {} "
                    "do {} while (a == true);") ==
          "(block (if-statement (attribute branch) (binary-expression == (name a) (boolean-literal true)) (block "
          "(return-statement return))) (for-statement (attribute unroll) (empty) (empty) (empty) (block)) "
          "(while-statement (attribute loop) (binary-expression == (name a) (boolean-literal true)) (block)) "
          "(do-statement (block) (binary-expression == (name a) (boolean-literal true))))");
    CHECK(ParseBody("switch (mode) { case 0: return; case 1: [[fallthrough]]; default: break; }") ==
          "(block (switch-statement (name mode) (case-clause case (number-literal 0) (return-statement return)) "
          "(case-clause case (number-literal 1) (fallthrough-statement fallthrough)) (case-clause default "
          "(break-statement break))))");

    const ParsedSource macroBraced("#define RETURN_BLOCK { return; }\nvoid F(bool isOn) { if (isOn == true) "
                                   "RETURN_BLOCK }\n");
    INFO(macroBraced.Dump());
    CHECK(macroBraced.GetStatus() == Status::Ready);
}

TEST_CASE("LUSL parser requires braced branch and loop bodies", "[shader-language][parser]")
{
    struct Case
    {
        std::string_view Source;
        std::string_view Construct;
        std::string_view Found;
        ludus::foundation::uint32 Line;
        ludus::foundation::uint32 Column;
    };

    constexpr Case CASES[] = {
        {
            .Source = "void F(bool isOn)\n{\n    if (isOn == true)\n        return;\n}\n",
            .Construct = "'if'",
            .Found = "'return'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    if (isOn == true)\n        ;\n}\n",
            .Construct = "'if'",
            .Found = "';'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F()\n{\n    if constexpr (false)\n        return;\n}\n",
            .Construct = "'if constexpr'",
            .Found = "'return'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F()\n{\n    if constexpr (true)\n    {\n    }\n    else\n        ;\n}\n",
            .Construct = "'else'",
            .Found = "';'",
            .Line = 7,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn, bool isOff)\n{\n    if (isOn == true)\n    {\n    }\n"
                      "    else if (isOff == true)\n        return;\n}\n",
            .Construct = "'if'",
            .Found = "'return'",
            .Line = 7,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    if (isOn == true)\n    {\n    }\n    else\n        return;\n}\n",
            .Construct = "'else'",
            .Found = "'return'",
            .Line = 7,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn, bool isOff)\n{\n    if (isOn == true)\n    {\n    }\n"
                      "    else [branch] if (isOff == true)\n    {\n    }\n}\n",
            .Construct = "'else'",
            .Found = "'['",
            .Line = 6,
            .Column = 10,
        },
        {
            .Source = "void F()\n{\n    [unroll] for (uint32 i = 0; i < COUNT; ++i)\n        continue;\n}\n",
            .Construct = "'for'",
            .Found = "'continue'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F()\n{\n    for (;;)\n        ;\n}\n",
            .Construct = "'for'",
            .Found = "';'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    while (isOn == true)\n        continue;\n}\n",
            .Construct = "'while'",
            .Found = "'continue'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    while (isOn == true)\n        ;\n}\n",
            .Construct = "'while'",
            .Found = "';'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    do\n        return;\n    while (isOn == true);\n}\n",
            .Construct = "'do'",
            .Found = "'return'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn)\n{\n    do\n        ;\n    while (isOn == true);\n}\n",
            .Construct = "'do'",
            .Found = "';'",
            .Line = 4,
            .Column = 9,
        },
        {
            .Source = "void F(bool isOn, bool isOff)\n{\n    if (isOn == true)\n    {\n        if (isOff == true)\n"
                      "            return;\n    }\n}\n",
            .Construct = "'if'",
            .Found = "'return'",
            .Line = 6,
            .Column = 13,
        },
    };

    for (const Case& test : CASES)
    {
        const ParsedSource parsed{std::string(test.Source)};
        INFO(test.Source);
        REQUIRE(parsed.GetPreprocessStatus() == Status::Ready);
        CHECK(parsed.GetStatus() == Status::Failed);
        REQUIRE(parsed.GetTree().Diagnostics.GetSize() == 1);
        const Diagnostic& diagnostic = parsed.GetTree().Diagnostics[0];
        CHECK(diagnostic.Code == DiagnosticCode::UnexpectedToken);
        CHECK(diagnostic.Location.Line == test.Line);
        CHECK(diagnostic.Location.Column == test.Column);
        CHECK(diagnostic.Message.GetView().find("expected '{'") != std::string_view::npos);
        CHECK(diagnostic.Message.GetView().find(test.Construct) != std::string_view::npos);
        CHECK(diagnostic.Message.GetView().find(test.Found) != std::string_view::npos);
        CHECK(diagnostic.Message.GetView().find("wrap the body in '{ ... }'") != std::string_view::npos);
    }

    // Macro expansions are checked after preprocessing and report both definition and call site.
    const ParsedSource macroUnbraced("#define GUARD(condition, statement) if (condition) statement\n"
                                     "void F(bool isOn)\n{\n    GUARD(isOn == true, return;)\n}\n");
    CHECK(macroUnbraced.GetStatus() == Status::Failed);
    REQUIRE(macroUnbraced.GetTree().Diagnostics.GetSize() == 1);
    const Diagnostic& macroDiagnostic = macroUnbraced.GetTree().Diagnostics[0];
    CHECK(macroDiagnostic.Code == DiagnosticCode::UnexpectedToken);
    CHECK(macroDiagnostic.Message.GetView().find("'if'") != std::string_view::npos);
    CHECK(macroDiagnostic.Message.GetView().find("wrap the body in '{ ... }'") != std::string_view::npos);
    CHECK(macroDiagnostic.ExpansionLocation.IsValid() == true);
    CHECK(macroDiagnostic.ExpansionLocation.Line == 4);
}

TEST_CASE("LUSL parser recovers cleanly after missing control-flow braces", "[shader-language][parser]")
{
    const ParsedSource doWhile(
        "void F(uint32 step)\n{\n    do\n        step += 1;\n    while (step < 4);\n    x = (float32)y;\n}\n");
    CHECK(doWhile.GetStatus() == Status::Failed);
    REQUIRE(doWhile.GetTree().Diagnostics.GetSize() == 2);
    CHECK(doWhile.GetTree().Diagnostics[0].Code == DiagnosticCode::UnexpectedToken);
    CHECK(doWhile.GetTree().Diagnostics[0].Message.GetView().find("'do'") != std::string_view::npos);
    CHECK(doWhile.GetTree().Diagnostics[1].Code == DiagnosticCode::CStyleCast);

    const ParsedSource loneSemicolon(
        "void F(bool isOn)\n{\n    if (isOn == true)\n        ;\n    else\n    {\n        Stop();\n    }\n"
        "    x = (float32)y;\n}\n");
    CHECK(loneSemicolon.GetStatus() == Status::Failed);
    REQUIRE(loneSemicolon.GetTree().Diagnostics.GetSize() == 2);
    CHECK(loneSemicolon.GetTree().Diagnostics[0].Code == DiagnosticCode::UnexpectedToken);
    CHECK(loneSemicolon.GetTree().Diagnostics[1].Code == DiagnosticCode::CStyleCast);

    const ParsedSource nestedIf(
        "void F(bool isOn, bool isOff)\n{\n    if (isOn == true)\n        if (isOff == true)\n            return;\n"
        "    x = (float32)y;\n}\n");
    CHECK(nestedIf.GetStatus() == Status::Failed);
    REQUIRE(nestedIf.GetTree().Diagnostics.GetSize() == 3);
    CHECK(nestedIf.GetTree().Diagnostics[0].Code == DiagnosticCode::UnexpectedToken);
    CHECK(nestedIf.GetTree().Diagnostics[0].Location.Line == 4);
    CHECK(nestedIf.GetTree().Diagnostics[1].Code == DiagnosticCode::UnexpectedToken);
    CHECK(nestedIf.GetTree().Diagnostics[1].Location.Line == 5);
    CHECK(nestedIf.GetTree().Diagnostics[2].Code == DiagnosticCode::CStyleCast);

    const ParsedSource elseChain(
        "void F(bool isOn)\n{\n    if (isOn == true)\n        return;\n    else\n        return;\n"
        "    x = (float32)y;\n}\n");
    CHECK(elseChain.GetStatus() == Status::Failed);
    REQUIRE(elseChain.GetTree().Diagnostics.GetSize() == 3);
    CHECK(elseChain.GetTree().Diagnostics[0].Message.GetView().find("'if'") != std::string_view::npos);
    CHECK(elseChain.GetTree().Diagnostics[1].Message.GetView().find("'else'") != std::string_view::npos);
    CHECK(elseChain.GetTree().Diagnostics[2].Code == DiagnosticCode::CStyleCast);

    const ParsedSource missingBeforeElse(
        "void F(bool isOn)\n{\n    if (isOn == true)\n    else\n    {\n        x = (float32)y;\n    }\n}\n");
    CHECK(missingBeforeElse.GetStatus() == Status::Failed);
    REQUIRE(missingBeforeElse.GetTree().Diagnostics.GetSize() == 2);
    CHECK(missingBeforeElse.GetTree().Diagnostics[0].Message.GetView().find("'if'") != std::string_view::npos);
    CHECK(missingBeforeElse.GetTree().Diagnostics[1].Code == DiagnosticCode::CStyleCast);

    const ParsedSource missingBeforeClose(
        "void F(bool isOn)\n{\n    if (isOn == true)\n    {\n    }\n    else\n}\nuint32 after = 1;\n");
    CHECK(missingBeforeClose.GetStatus() == Status::Failed);
    REQUIRE(missingBeforeClose.GetTree().Diagnostics.GetSize() == 1);
    CHECK(missingBeforeClose.GetTree().Diagnostics[0].Message.GetView().find("'else'") != std::string_view::npos);
    CHECK(missingBeforeClose.Dump().find("(variable-declaration after (type uint32) (number-literal 1))") !=
          std::string::npos);
}
