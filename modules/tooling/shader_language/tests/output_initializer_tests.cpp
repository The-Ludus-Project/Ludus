// Output parameter initializers (docs/architecture/shading-language.md#output-parameter-initializers):
// `out Ray outRay = 0` assigns a constant on entry, and the caller still supplies the destination.

#include "checker_test_support.hpp"

#include <ludus/tooling/shader_language/parameter_bindings.hpp>
#include <ludus/tooling/shader_language/pipeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <string>
#include <string_view>

namespace
{
namespace language = ludus::tooling::shader_language;
using language::ArgumentRule;
using language::CheckOptions;
using language::DeclaredParameter;
using language::Diagnostic;
using language::DiagnosticCode;
using language::NO_NODE;
using language::NO_SYMBOL;
using language::ParameterDirection;
using language::Status;
using language::StyleSetting;
using language::Symbol;
using language::SymbolKind;
using language::SyntaxKind;
using language::test::CheckedSource;
using language::test::Snapshot;
using ludus::foundation::uint32;
using ludus::foundation::usize;

constexpr std::string_view PRELUDE = R"(static const uint32 NO_TRIANGLE = 0xffffffff;
static const uint32 WEIGHT_COUNT = 4;
struct Ray
{
    float32x3 Origin;
    float32 Range;
};
enum class Mode : uint32
{
    Off,
    On,
};
)";

CheckOptions MakeOptions(ArgumentRule rule = ArgumentRule::Directional)
{
    CheckOptions options;
    options.Style = StyleSetting::Off;
    options.Arguments = rule;
    return options;
}

std::string MakeSource(std::string_view text)
{
    return std::string(PRELUDE) + std::string(text) + "\n";
}

void RequireValid(std::string_view text, ArgumentRule rule = ArgumentRule::Directional)
{
    const CheckedSource checked(MakeSource(text), MakeOptions(rule));
    INFO(text << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Ready);
}

void RequireError(std::string_view text, DiagnosticCode code, ArgumentRule rule = ArgumentRule::Directional)
{
    const CheckedSource checked(MakeSource(text), MakeOptions(rule));
    INFO(text << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Failed);
    CHECK(checked.HasDiagnostic(code) == true);
}

/// A rejected initializer reports `code` once, on the initializer, with a message holding `repair`.
/// A non-empty `repaired` is the source after the offered fix, and must check.
struct Rejection final
{
    std::string_view Text;
    std::string_view Initializer;
    DiagnosticCode Code = DiagnosticCode::InvalidInitializer;
    std::string_view Repair;
    std::string_view Repaired;
};

void RequireRejection(const Rejection& rejection)
{
    const std::string source = MakeSource(rejection.Text);
    const CheckedSource checked(source, MakeOptions());
    INFO(rejection.Text << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Failed);
    REQUIRE(checked.GetModel().Diagnostics.GetSize() == 1);
    const Diagnostic& diagnostic = checked.GetModel().Diagnostics[0];
    CHECK(diagnostic.Code == rejection.Code);
    CHECK(diagnostic.Message.GetView().find(rejection.Repair) != std::string_view::npos);
    // Within the initializer: an expression is reported at its operator or callee.
    const usize initializer = source.rfind(rejection.Initializer);
    REQUIRE(initializer != std::string::npos);
    CHECK(diagnostic.Location.ByteOffset >= initializer);
    CHECK(diagnostic.Location.ByteOffset < initializer + rejection.Initializer.size());
    CHECK((diagnostic.Fix.EditCount > 0) == (rejection.Repaired.empty() == false));
    if (rejection.Repaired.empty() == false)
    {
        const std::string repaired = checked.ApplyFix(diagnostic.Fix);
        CHECK(repaired == MakeSource(rejection.Repaired));
        RequireValid(rejection.Repaired);
    }
}

/// The generated Slang of `text`, and where each of its lines comes from.
struct Lowered final
{
    std::string Text;
    language::LoweringResult Result;
};

Lowered Lower(std::string_view text, ArgumentRule rule = ArgumentRule::Directional)
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", MakeSource(text));
    (void)snapshot.Run();
    language::LoweringOptions options;
    options.Check = MakeOptions(rule);
    Lowered lowered;
    const Status outcome = language::LowerToSlang(snapshot.GetRequest(), options, lowered.Result);
    std::string diagnostics;
    for (const Diagnostic& diagnostic : lowered.Result.Diagnostics)
    {
        diagnostics += diagnostic.Message.GetView();
        diagnostics += '\n';
    }
    INFO(text << "\n" << diagnostics);
    REQUIRE(outcome == Status::Ready);
    lowered.Text.assign(lowered.Result.Text.GetData(), lowered.Result.Text.GetSize());
    return lowered;
}

/// `text` without `#line` directives, so modules whose statements sit on other lines compare equal.
std::string RemoveLineDirectives(const std::string& text)
{
    std::string kept;
    usize start = 0;
    while (start < text.size())
    {
        const usize end = text.find('\n', start);
        const usize next = end == std::string::npos ? text.size() : end + 1;
        if (text.compare(start, std::string_view("#line ").size(), "#line ") != 0)
        {
            kept.append(text, start, next - start);
        }
        start = next;
    }
    return kept;
}

/// The offsets of `parts` in `text` increase.
void RequireOrder(const std::string& text, std::initializer_list<std::string_view> parts)
{
    usize previous = 0;
    for (const std::string_view part : parts)
    {
        const usize found = text.find(part, previous);
        INFO("missing or out of order: " << part << "\n" << text);
        REQUIRE(found != std::string::npos);
        previous = found + 1;
    }
}

usize CountText(const std::string& text, std::string_view part)
{
    usize count = 0;
    for (usize found = text.find(part); found != std::string::npos; found = text.find(part, found + 1))
    {
        ++count;
    }
    return count;
}

/// Symbol of parameter `name` of function `function`.
uint32 FindParameter(const CheckedSource& checked, std::string_view function, std::string_view name)
{
    const language::SemanticModel& model = checked.GetModel();
    for (uint32 i = 0; i < model.Symbols.GetSize(); ++i)
    {
        const Symbol& symbol = model.Symbols[i];
        if (symbol.Kind == SymbolKind::Parameter && symbol.Declaration != NO_NODE &&
            checked.Spell(symbol.Declaration) == name && symbol.Parent != NO_SYMBOL &&
            checked.Spell(model.Symbols[symbol.Parent].Declaration) == function)
        {
            return i;
        }
    }
    return NO_SYMBOL;
}
} // namespace

TEST_CASE("LUSL outputs take constant initializers", "[shader-language][output-initializers]")
{
    // The diffraction sampler of the design: a zero ray and a scalar density.
    RequireValid(R"(bool TryAcceptSample(in Ray candidate, in float32 density,
                     out Ray outRay = 0, out float32 outAzimuthDensity = 0)
{
    if (density <= 0)
    {
        return false;
    }
    outRay = candidate;
    outAzimuthDensity = density;
    return true;
})");
    // A named sentinel, beside an output the body must still assign.
    RequireValid("bool F(in bool isOn, out uint32 outTriangle = NO_TRIANGLE, out float32 outWeight)\n"
                 "{ outWeight = 1.0; if (isOn == false) { return false; } outTriangle = 3; return true; }");
    RequireError("bool F(in bool isOn, out uint32 outTriangle = NO_TRIANGLE, out float32 outWeight)\n"
                 "{ if (isOn == false) { return false; } outWeight = 1.0; return true; }",
                 DiagnosticCode::OutParameterNotAssigned);
    // Every value form a constant takes, with an empty body.
    for (const std::string_view parameter : {"out bool isVisible = false",
                                             "out bool isVisible = 0",
                                             "out Mode mode = Mode::On",
                                             "out Mode mode = 0",
                                             "out float32x3 normal = float32x3(0.0, 0.0, 1.0)",
                                             "out float32x3 normal = 0",
                                             "out float32x2x2 basis = 0",
                                             "out float32 weights[WEIGHT_COUNT] = 0",
                                             "out Ray ray = { .Range = 1.0 }",
                                             "out float32 root = sqrt(2.0) * (1.0 + 0.5)",
                                             "out uint32 count = WEIGHT_COUNT * 2 + 1",
                                             "out int32 lowest = -1"})
    {
        RequireValid("void F(" + std::string(parameter) + ")\n{\n}");
    }
    // Methods, extensions and conforming implementations; conformance ignores the initializer.
    RequireValid(R"(interface Sampler2
{
    bool TrySample(in float32 value, out float32 density);
};
struct Lobe : Sampler2
{
    float32 Weight;
    bool TrySample(in float32 value, out float32 density = 0)
    {
        if (value < Weight) { return false; }
        density = value;
        return true;
    }
};
extension Lobe
{
    void Read(out float32 weight = 1.0) { weight = Weight; }
};)");
    // A definition may initialize what its earlier declaration leaves bare.
    RequireValid("bool F(out float32 x);\nbool F(out float32 x = 0) { return false; }\n"
                 "void G() { float32 y; bool isOk = F(x => y); }");
}

TEST_CASE("LUSL templates check output initializers per instance", "[shader-language][output-initializers]")
{
    RequireValid("template <typename T> bool TryCopy(in T value, out uint32 count = 0) { return false; }\n"
                 "void G(in float32 x) { uint32 n; bool isOk = TryCopy(value = x, count => n); }");
    // A plain template knows no zero of T; the body cannot write `= 0` either.
    RequireError("template <typename T> void Clear(in T value, out T result = 0) { }",
                 DiagnosticCode::InvalidZeroInitializer);
    // A specialized template checks and applies the constant once per concrete type.
    constexpr std::string_view SPECIALIZED = R"(interface Shape
{
    float32 GetArea();
};
struct Disk : Shape
{
    float32 Radius;
    float32 GetArea() { return Radius; }
};
concept Any<T> = (T : Shape);
template <Any T> bool TryCopy(in T value, in bool isOn, out T result = 0, out float32 area = 0.5)
{
    if (isOn == false) { return false; }
    result = value;
    area = value.GetArea();
    return true;
}
float32 G(in bool isOn)
{
    Disk disk = { .Radius = 1.0 };
    Disk copy;
    float32 area;
    bool isOk = TryCopy(value = disk, isOn = isOn, result => copy, area => area);
    return copy.Radius + area;
})";
    RequireValid(SPECIALIZED);
    const Lowered lowered = Lower(SPECIALIZED);
    RequireOrder(lowered.Text, {"_TryCopy(Disk value", "result = _luslZero", "area = 0.5f;", "result = value;"});
}

TEST_CASE("LUSL rejects output initializers it cannot apply", "[shader-language][output-initializers]")
{
    RequireRejection(
    {
        .Text = "void F(inout float32 state = 0) { state += 1.0; }",
        .Initializer = "0)",
        .Code = DiagnosticCode::DirectionMismatch,
        .Repair = "declare the parameter 'out'",
        .Repaired = "void F(inout float32 state) { state += 1.0; }",
    });
    RequireRejection(
    {
        .Text = "void F(out float32 x = void) { x = 1.0; }",
        .Initializer = "void)",
        .Code = DiagnosticCode::InvalidInitializer,
        .Repair = "write a constant",
        .Repaired = "void F(out float32 x) { x = 1.0; }",
    });
    RequireRejection(
    {
        .Text = "void F(in float32 x = void) { }",
        .Initializer = "void)",
        .Code = DiagnosticCode::InvalidInitializer,
        .Repair = "write a constant",
        .Repaired = "void F(in float32 x) { }",
    });
    // Declarations without a LUSL body.
    RequireRejection(
    {
        .Text = "extern slang { bool Load(in uint32 key, out float32 x = 0); };",
        .Initializer = "0)",
        .Code = DiagnosticCode::InvalidInitializer,
        .Repair = "Slang file",
        .Repaired = "extern slang { bool Load(in uint32 key, out float32 x); };",
    });
    RequireRejection(
    {
        .Text = "interface Source { bool TryRead(out float32 x[WEIGHT_COUNT] = 0); };",
        .Initializer = "0)",
        .Code = DiagnosticCode::InvalidInitializer,
        .Repair = "write it on the definition",
        .Repaired = "interface Source { bool TryRead(out float32 x[WEIGHT_COUNT]); };",
    });
    RequireRejection(
    {
        .Text = "void F(out float32 x = 0);\nvoid F(out float32 x) { x = 1.0; }",
        .Initializer = "0)",
        .Code = DiagnosticCode::InvalidInitializer,
        .Repair = "write it on the definition",
        .Repaired = "void F(out float32 x);\nvoid F(out float32 x) { x = 1.0; }",
    });
    // Run-time values move into the body.
    for (const std::string_view value :
         {"scale", "scale * 2.0", "Compute()", "image.Load(int32x3(0, 0, 0)).x", "ddx(1.0)", "values[0]"})
    {
        const std::string text = "Texture2D<float32x4> image;\nRWStructuredBuffer<float32> values;\n"
                                 "float32 Compute() { return 1.0; }\nvoid F(in float32 scale, out float32 x = " +
                                 std::string(value) + ") { }";
        RequireRejection(
        {
            .Text = text,
            .Initializer = value,
            .Code = DiagnosticCode::NotConstant,
            .Repair = "assign a run-time value at the start of the body",
            .Repaired = {},
        });
    }
    // Ill-typed constants name a value that fits.
    RequireRejection(
    {
        .Text = "void F(out Ray ray = 1) { }",
        .Initializer = "1)",
        .Code = DiagnosticCode::TypeMismatch,
        .Repair = "write 0 or '{ .Field = value }'",
        .Repaired = {},
    });
    RequireRejection(
    {
        .Text = "void F(out float32 x[WEIGHT_COUNT] = 0.5) { }",
        .Initializer = "0.5)",
        .Code = DiagnosticCode::TypeMismatch,
        .Repair = "write 0 and assign elements in the body",
        .Repaired = {},
    });
    RequireRejection(
    {
        .Text = "void F(out uint32 x = 1.5) { }",
        .Initializer = "1.5)",
        .Code = DiagnosticCode::TypeMismatch,
        .Repair = "write an integer constant",
        .Repaired = {},
    });
    RequireRejection(
    {
        .Text = "void F(out float32x3 x = 0.5) { }",
        .Initializer = "0.5)",
        .Code = DiagnosticCode::TypeMismatch,
        .Repair = "float32x3(value)",
        .Repaired = "void F(out float32x3 x = float32x3(0.5)) { }",
    });
    RequireRejection(
    {
        .Text = "void F(out uint32 x = -1) { }",
        .Initializer = "-1)",
        .Code = DiagnosticCode::ConstantOutOfRange,
        .Repair = "does not fit",
        .Repaired = {},
    });
    // An unknown name is one error, not also a non-constant value.
    RequireRejection(
    {
        .Text = "void F(out uint32 x = NO_SUCH) { }",
        .Initializer = "NO_SUCH",
        .Code = DiagnosticCode::UnknownName,
        .Repair = "NO_SUCH",
        .Repaired = {},
    });
}

TEST_CASE("LUSL calls supply the destination of an initialized output", "[shader-language][output-initializers]")
{
    constexpr std::string_view DECLARATIONS = R"(uint32 Next(inout uint32 state) { state += 1; return state; }
bool TrySample(in float32 value, out Ray ray = 0, out float32 density = 0, in float32 scale = 1.0)
{
    if (value <= 0) { return false; }
    density = value * scale;
    return true;
}
)";
    const auto makeCaller = [&DECLARATIONS](std::string_view call) { // ludus-style: inferred-type: lambda closure
        return std::string(DECLARATIONS) +
               "void G(const in float32 fixed, inout uint32 state)\n{\n    Ray ray;\n    float32 density;\n"
               "    float32 parts[WEIGHT_COUNT] = 0;\n    " +
               std::string(call) + "\n}";
    };
    for (const ArgumentRule rule : {ArgumentRule::Compatible, ArgumentRule::Directional})
    {
        RequireValid(makeCaller("TrySample(value = 1.0, ray => ray, density => density);"), rule);
        RequireValid(makeCaller("TrySample(density => parts[1], scale = 2.0, ray => ray, value = 1.0);"), rule);
        // The input keeps its default; the initialized outputs are never optional.
        RequireError(makeCaller("TrySample(value = 1.0, density => density);"), DiagnosticCode::MissingArgument, rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray);"), DiagnosticCode::MissingArgument, rule);
        RequireError(makeCaller("TrySample(value = 1.0);"), DiagnosticCode::MissingArgument, rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray, density => density, density => parts[0]);"),
                     DiagnosticCode::DuplicateArgument,
                     rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray, density = density);"),
                     DiagnosticCode::DirectionMismatch,
                     rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray, density <=> density);"),
                     DiagnosticCode::DirectionMismatch,
                     rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray, density => fixed);"),
                     DiagnosticCode::NotAssignable,
                     rule);
        RequireError(makeCaller("TrySample(value = 1.0, ray => ray, density => ray.Range);"),
                     DiagnosticCode::AliasedArguments,
                     rule);
    }
    RequireValid(makeCaller("TrySample(1.0, out ray, out density);"), ArgumentRule::Compatible);

    // Overload choice reads types and names only.
    constexpr std::string_view OVERLOADS = "void Pick(in float32 value, out float32 x = 0) { }\n"
                                           "void Pick(in float32 value, out uint32 x) { x = 1; }\n"
                                           "void Pick(in float32 value) { }\n";
    const CheckedSource overloads(
        MakeSource(
            std::string(OVERLOADS) +
            "void G() { float32 a; uint32 b; Pick(value = 1.0, x => a); Pick(value = 1.0, x => b); Pick(1.0); }"),
        MakeOptions());
    INFO(overloads.DescribeDiagnostics());
    REQUIRE(overloads.GetStatus() == Status::Ready);
    usize parameterCounts[3] = {};
    usize call = 0;
    for (uint32 node = 0; node < overloads.GetTree().Nodes.GetSize(); ++node)
    {
        if (overloads.GetTree().Nodes[node].Kind == SyntaxKind::CallExpression && call < 3)
        {
            const Symbol& chosen = overloads.GetModel().Symbols[overloads.GetModel().NodeSymbols[node]];
            parameterCounts[call] = chosen.MemberCount;
            ++call;
        }
    }
    CHECK(call == 3);
    CHECK(parameterCounts[0] == 2);
    CHECK(parameterCounts[1] == 2);
    CHECK(parameterCounts[2] == 1);
    // An initializer cannot tell two overloads apart.
    RequireError("void Pick(out float32 x = 0) { }\nvoid Pick(out float32 x) { x = 1.0; }",
                 DiagnosticCode::Redeclaration);

    // An indexed destination is evaluated once, where it is written.
    const Lowered reordered = Lower(makeCaller("TrySample(density => parts[Next(state <=> state) & 3], ray => ray, "
                                               "value = float32(Next(state <=> state)));"),
                                    ArgumentRule::Directional);
    const usize caller = reordered.Text.find("void G(");
    REQUIRE(caller != std::string::npos);
    CHECK(CountText(reordered.Text.substr(caller), "Next(state)") == 2);
    RequireOrder(reordered.Text.substr(caller), {"parts[", "Next(state)", "float(Next(state))"});
}

TEST_CASE("LUSL initialized outputs are assigned on entry", "[shader-language][output-initializers]")
{
    // Readable at once, whole, in part and as an inout argument.
    RequireValid("void Add(inout float32 x) { x += 1.0; }\n"
                 "void F(out float32 x = 0, out Ray ray = 0, out float32 y)\n"
                 "{ y = x + ray.Range; ray.Range = 2.0; Add(x <=> x); }");
    // Early failure, success and a failure after a write leave nothing unassigned.
    RequireValid("bool F(in float32 a, out float32 x = 0, out float32 y = 0)\n"
                 "{ if (a < 0) { return false; } x = a; if (a > 1.0) { return false; } y = a; return true; }");
    // The rules of every other parameter stand.
    RequireError("void F(out float32 x = 0, out float32 y) { x = y; y = 1.0; }", DiagnosticCode::UseBeforeAssignment);
    RequireError("void F(out float32 x = 0, out float32 y) { x = 1.0; }", DiagnosticCode::OutParameterNotAssigned);
    RequireError("void Add(inout float32 x) { x += 1.0; }\nvoid F(out float32 x = 0) { float32 y; Add(x <=> y); }",
                 DiagnosticCode::UseBeforeAssignment);
    // Outside its function, an initialized output writes the destination like any other.
    RequireValid("void F(out float32 x = 0) { }\nfloat32 G() { float32 y; F(x => y); return y; }");
    RequireError("void F(out float32 x = 0) { }\nfloat32 G() { float32 y; float32 z = y; F(x => y); return z; }",
                 DiagnosticCode::UseBeforeAssignment);
}

TEST_CASE("LUSL output initializers lower to entry assignments", "[shader-language][output-initializers]")
{
    constexpr std::string_view INITIALIZED = R"(bool TryAcceptSample(in Ray candidate, in float32 density,
    out Ray outRay = 0,
    out uint32 outTriangle = NO_TRIANGLE,
    out float32 outUnset,
    out float32x3 outNormal = float32x3(0.0, 0.0, 1.0),
    out Ray outUnit = { .Range = 1.0 },
    out float32 outWeights[WEIGHT_COUNT] = 0)
{
    outUnset = density;
    if (density <= 0)
    {
        return false;
    }
    outRay = candidate;
    return true;
}
struct Lobe
{
    float32 Weight;
    void Read(out float32 outWeight = 1.0)
    {
        outWeight += Weight;
    }
};)";
    constexpr std::string_view ASSIGNED = R"(bool TryAcceptSample(in Ray candidate, in float32 density,
    out Ray outRay,
    out uint32 outTriangle,
    out float32 outUnset,
    out float32x3 outNormal,
    out Ray outUnit,
    out float32 outWeights[WEIGHT_COUNT])
{
    outRay = 0;
    outTriangle = NO_TRIANGLE;
    outNormal = float32x3(0.0, 0.0, 1.0);
    outUnit = { .Range = 1.0 };
    outWeights = 0;
    outUnset = density;
    if (density <= 0)
    {
        return false;
    }
    outRay = candidate;
    return true;
}
struct Lobe
{
    float32 Weight;
    void Read(out float32 outWeight)
    {
        outWeight = 1.0;
        outWeight += Weight;
    }
};)";
    const Lowered initialized = Lower(INITIALIZED);
    INFO(initialized.Text);
    CHECK(RemoveLineDirectives(initialized.Text) == RemoveLineDirectives(Lower(ASSIGNED).Text));

    // Each assignment maps to the line that declares its parameter.
    const std::string source = MakeSource(INITIALIZED);
    for (const std::string_view name : {"outRay", "outTriangle", "outNormal", "outUnit", "outWeights"})
    {
        const usize assignment = initialized.Text.find("        " + std::string(name) + " = ") != std::string::npos
                                     ? initialized.Text.find("        " + std::string(name) + " = ")
                                     : initialized.Text.find("    " + std::string(name) + " = ");
        const usize declaration = source.find(name);
        REQUIRE(assignment != std::string::npos);
        REQUIRE(declaration != std::string::npos);
        const usize generatedLine = 1 + CountText(initialized.Text.substr(0, assignment), "\n");
        const usize declaredLine = 1 + CountText(source.substr(0, declaration), "\n");
        bool isMapped = false;
        for (const language::SourceMapEntry& entry : initialized.Result.SourceMap)
        {
            isMapped =
                isMapped == true || (entry.GeneratedLine == generatedLine && entry.Location.Line == declaredLine);
        }
        INFO(name << " generated on line " << generatedLine << ", declared on line " << declaredLine);
        CHECK(isMapped == true);
    }

    // The definition's initializer applies when a declaration precedes it.
    CHECK(Lower("void F(out float32 x);\nvoid F(out float32 x = 2.0) { }").Text.find("x = 2.0f;") != std::string::npos);
}

TEST_CASE("LUSL describes declared parameters to tools", "[shader-language][output-initializers][bindings-api]")
{
    const std::string source = MakeSource(R"(#define FALLBACK 0
void F(in float32 plain, float32 scale = 1.5, out Ray ray = 0, out uint32 id = (NO_TRIANGLE), out float32 bare,
       inout float32 state, out Ray unit = { .Range = 1.0 }, out float32 macro = FALLBACK)
{
    bare = plain;
}
interface Source { bool TryRead(out float32 value); };)");
    const CheckedSource checked(source, MakeOptions());
    INFO(checked.DescribeDiagnostics());
    REQUIRE(checked.GetStatus() == Status::Ready);
    struct Expected final
    {
        std::string_view Function;
        std::string_view Name;
        ParameterDirection Direction = ParameterDirection::Unmarked;
        bool IsRequired = true;
        std::string_view Initializer;
    };
    for (const Expected& expected : {Expected{"F", "plain", ParameterDirection::In, true, ""},
                                     Expected{"F", "scale", ParameterDirection::Unmarked, false, "1.5"},
                                     Expected{"F", "ray", ParameterDirection::Out, true, "0"},
                                     Expected{"F", "id", ParameterDirection::Out, true, "(NO_TRIANGLE)"},
                                     Expected{"F", "bare", ParameterDirection::Out, true, ""},
                                     Expected{"F", "state", ParameterDirection::Inout, true, ""},
                                     Expected{"F", "unit", ParameterDirection::Out, true, "{ .Range = 1.0 }"},
                                     Expected{"TryRead", "value", ParameterDirection::Out, true, ""}})
    {
        INFO(expected.Function << " " << expected.Name);
        DeclaredParameter described;
        REQUIRE(language::DescribeParameter(checked.GetSnapshot().GetRequest(),
                                            checked.GetSnapshot().GetResult(),
                                            checked.GetTree(),
                                            checked.GetModel(),
                                            FindParameter(checked, expected.Function, expected.Name),
                                            described) == true);
        CHECK(described.Name == expected.Name);
        CHECK(described.Direction == expected.Direction);
        CHECK(described.IsRequired == expected.IsRequired);
        CHECK((described.InitializerNode == NO_NODE) == expected.Initializer.empty());
        CHECK(described.Initializer.IsEditable == (expected.Initializer.empty() == false));
        CHECK(source.substr(described.Initializer.Location.IsValid() == true ? described.Initializer.Location.ByteOffset
                                                                             : 0,
                            described.Initializer.Bytes) == expected.Initializer);
    }
    // Text a macro produced has no span of its own to edit.
    DeclaredParameter macro;
    REQUIRE(language::DescribeParameter(checked.GetSnapshot().GetRequest(),
                                        checked.GetSnapshot().GetResult(),
                                        checked.GetTree(),
                                        checked.GetModel(),
                                        FindParameter(checked, "F", "macro"),
                                        macro) == true);
    CHECK(macro.IsRequired == true);
    CHECK(macro.InitializerNode != NO_NODE);
    CHECK(macro.Initializer.IsEditable == false);
    // Not a parameter: the output is unchanged.
    DeclaredParameter unchanged;
    unchanged.Name = "kept";
    CHECK(language::DescribeParameter(checked.GetSnapshot().GetRequest(),
                                      checked.GetSnapshot().GetResult(),
                                      checked.GetTree(),
                                      checked.GetModel(),
                                      NO_SYMBOL,
                                      unchanged) == false);
    CHECK(unchanged.Name == "kept");
}

TEST_CASE("LUSL output initializers cover emissive sentinel and TrySample fixtures",
          "[shader-language][output-initializers]")
{
    const std::string body = R"(struct EmitterCandidate
{
    uint32 EmitterIndex;
    float32 SelectionPmf;
};
struct QueryState
{
    bool HasFailed;
};
bool TrySelectEmissiveTriangle(in uint32 total, in uint32 ticket, out uint32 triangle = NO_TRIANGLE, out float32 pmf = 0)
{
    if (total == 0)
    {
        return false;
    }
    if (ticket >= total)
    {
        triangle = ticket;
        return false;
    }
    uint32 selectedTriangle = ticket;
    float32 selectedPmf = 1.0 / float32(total);
    triangle = selectedTriangle;
    pmf = selectedPmf;
    return true;
}
struct AuthoredProposal
{
    uint32 EmitterCount;
    bool TrySample(in uint32 seed, inout QueryState queries, out EmitterCandidate candidate = 0)
    {
        const uint32 ticket = seed + 1;
        if (queries.HasFailed == true || ticket >= EmitterCount)
        {
            queries.HasFailed = true;
            return false;
        }
        EmitterCandidate drawn = 0;
        drawn.EmitterIndex = ticket;
        drawn.SelectionPmf = 1.0 / float32(EmitterCount);
        candidate = drawn;
        return true;
    }
};
bool Use(in uint32 total, in uint32 ticket, inout AuthoredProposal proposal, inout QueryState queries)
{
    uint32 triangle;
    float32 pmf;
    bool isSelected = TrySelectEmissiveTriangle(total = total, ticket = ticket, triangle => triangle, pmf => pmf);
    EmitterCandidate candidate;
    bool isSampled = proposal.TrySample(seed = ticket, queries <=> queries, candidate => candidate);
    return isSelected == true && isSampled == true;
})";
    const std::string assignedBody = R"(struct EmitterCandidate
{
    uint32 EmitterIndex;
    float32 SelectionPmf;
};
struct QueryState
{
    bool HasFailed;
};
bool TrySelectEmissiveTriangle(in uint32 total, in uint32 ticket, out uint32 triangle, out float32 pmf)
{
    triangle = NO_TRIANGLE;
    pmf = 0;
    if (total == 0)
    {
        return false;
    }
    if (ticket >= total)
    {
        triangle = ticket;
        return false;
    }
    uint32 selectedTriangle = ticket;
    float32 selectedPmf = 1.0 / float32(total);
    triangle = selectedTriangle;
    pmf = selectedPmf;
    return true;
}
struct AuthoredProposal
{
    uint32 EmitterCount;
    bool TrySample(in uint32 seed, inout QueryState queries, out EmitterCandidate candidate)
    {
        candidate = 0;
        const uint32 ticket = seed + 1;
        if (queries.HasFailed == true || ticket >= EmitterCount)
        {
            queries.HasFailed = true;
            return false;
        }
        EmitterCandidate drawn = 0;
        drawn.EmitterIndex = ticket;
        drawn.SelectionPmf = 1.0 / float32(EmitterCount);
        candidate = drawn;
        return true;
    }
};
bool Use(in uint32 total, in uint32 ticket, inout AuthoredProposal proposal, inout QueryState queries)
{
    uint32 triangle;
    float32 pmf;
    bool isSelected = TrySelectEmissiveTriangle(total = total, ticket = ticket, triangle => triangle, pmf => pmf);
    EmitterCandidate candidate;
    bool isSampled = proposal.TrySample(seed = ticket, queries <=> queries, candidate => candidate);
    return isSelected == true && isSampled == true;
})";
    const Lowered lowered = Lower(body, ArgumentRule::Directional);
    const Lowered assigned = Lower(assignedBody, ArgumentRule::Directional);
    CHECK(RemoveLineDirectives(lowered.Text) == RemoveLineDirectives(assigned.Text));
    CHECK(lowered.Text.find("ticket = seed + 1u;") != std::string::npos);

    // Removing an initialized output gives an actionable destination diagnostic.
    const std::string source = MakeSource(body);
    const std::string omittedTriangle = source.substr(0, source.find(", triangle => triangle, pmf => pmf")) +
                                        ", pmf => pmf);\n" +
                                        source.substr(source.find("    EmitterCandidate candidate;"));
    const CheckedSource missingTriangle(omittedTriangle, MakeOptions());
    const Diagnostic* triangleErrorOrNull = missingTriangle.FindDiagnosticOrNull(DiagnosticCode::MissingArgument);
    REQUIRE(triangleErrorOrNull != nullptr);
    CHECK(std::string(triangleErrorOrNull->Message.GetView()).find("needs a destination for parameter 'triangle'") !=
          std::string::npos);
    CHECK(std::string(triangleErrorOrNull->Message.GetView()).find("initialized on entry, still required") !=
          std::string::npos);
    CHECK(std::string(triangleErrorOrNull->Message.GetView()).find("add 'triangle => value'") != std::string::npos);

    const std::string omittedCandidate = source.substr(0, source.find(", candidate => candidate")) + ");\n" +
                                         source.substr(source.find("    return isSelected == true"));
    const CheckedSource missingCandidate(omittedCandidate, MakeOptions());
    const Diagnostic* candidateErrorOrNull = missingCandidate.FindDiagnosticOrNull(DiagnosticCode::MissingArgument);
    REQUIRE(candidateErrorOrNull != nullptr);
    CHECK(std::string(candidateErrorOrNull->Message.GetView()).find("needs a destination for parameter 'candidate'") !=
          std::string::npos);
    CHECK(std::string(candidateErrorOrNull->Message.GetView()).find("initialized on entry, still required") !=
          std::string::npos);
    CHECK(std::string(candidateErrorOrNull->Message.GetView()).find("add 'candidate => value'") != std::string::npos);
}
