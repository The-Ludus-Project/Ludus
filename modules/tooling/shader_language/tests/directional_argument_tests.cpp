// Directional argument bindings (docs/architecture/shading-language.md#directional-argument-bindings):
// `name = input`, `name => output` and `name <=> state` under both argument rules.

#include "checker_test_support.hpp"

#include <ludus/tooling/shader_language/pipeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace
{
namespace language = ludus::tooling::shader_language;
using language::ArgumentRule;
using language::CheckOptions;
using language::Diagnostic;
using language::DiagnosticCode;
using language::Severity;
using language::Status;
using language::StyleSetting;
using language::test::CheckedSource;
using language::test::Snapshot;
using ludus::foundation::usize;

/// Most repairs a call of this file needs, one per argument and pass.
constexpr usize MAX_REPAIRS = 16;

constexpr std::string_view PRELUDE = R"(static const uint32 ID_COUNT = 4;
static const uint32 PART_COUNT = 2;
struct Ray
{
    float32x3 Origin;
    float32 Range;
};
struct Queries
{
    uint32 Count;
    uint32 Ids[ID_COUNT];
    [mutating]
    void Push(in uint32 id, out bool isStored)
    {
        Ids[Count & 3] = id;
        Count = Count + 1;
        isStored = Count < 4;
    }
};
bool Trace(in Ray ray, out float32x3 radiance, inout Queries queries)
{
    radiance = ray.Origin;
    queries.Count = queries.Count + 1;
    return ray.Range > 0.0;
}
float32 Scale(in float32 value, in float32 factor = 2.0)
{
    return value * factor;
}
void Split(in float32 value, out float32 low, out float32 high, in float32 pivot = 0.5)
{
    low = value * pivot;
    high = value - pivot;
}
RWStructuredBuffer<uint32> counters;
)";

CheckOptions MakeDirectional(StyleSetting style = StyleSetting::Strict)
{
    CheckOptions options;
    options.Style = style;
    options.Arguments = ArgumentRule::Directional;
    return options;
}

CheckOptions MakeCompatible(StyleSetting style = StyleSetting::Off)
{
    CheckOptions options;
    options.Style = style;
    options.Arguments = ArgumentRule::Compatible;
    return options;
}

std::string MakeCaller(std::string_view body)
{
    std::string text(PRELUDE);
    text += "void Caller(in Ray ray, inout Queries queries)\n{\n    float32x3 radiance = 0;\n    float32 low = 0;\n"
            "    float32 high = 0;\n    float32 parts[PART_COUNT] = 0;\n    uint32 original = 0;\n    ";
    text += body;
    text += "\n}\n";
    return text;
}

void RequireValid(std::string_view body, const CheckOptions& options = MakeDirectional(StyleSetting::Off))
{
    const CheckedSource checked(MakeCaller(body), options);
    INFO(body << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Ready);
}

void RequireError(std::string_view body,
                  DiagnosticCode code,
                  const CheckOptions& options = MakeDirectional(StyleSetting::Off))
{
    const CheckedSource checked(MakeCaller(body), options);
    INFO(body << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() != Status::Ready);
    CHECK(checked.FindDiagnosticOrNull(code) != nullptr);
}

/// Apply the first offered fix until the source checks, and require `expected` in the result.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireRepairs(std::string_view body,
                    std::string_view expected,
                    const CheckOptions& options = MakeDirectional(StyleSetting::Off))
{
    std::string text = MakeCaller(body);
    for (usize round = 0; round < MAX_REPAIRS; ++round)
    {
        const CheckedSource checked(text, options);
        INFO(text << "\n" << checked.DescribeDiagnostics());
        if (checked.GetStatus() == Status::Ready)
        {
            CHECK(text.find(expected) != std::string::npos);
            return;
        }
        const Diagnostic* fixableOrNull = nullptr;
        for (const Diagnostic& diagnostic : checked.GetModel().Diagnostics)
        {
            if (diagnostic.Fix.EditCount > 0 && fixableOrNull == nullptr)
            {
                fixableOrNull = &diagnostic;
            }
        }
        for (const Diagnostic& diagnostic : checked.GetTree().Diagnostics)
        {
            fixableOrNull = diagnostic.Fix.EditCount > 0 ? &diagnostic : fixableOrNull;
        }
        REQUIRE(fixableOrNull != nullptr);
        text = checked.ApplyFix(fixableOrNull->Fix);
    }
    FAIL("the offered fixes do not converge: " << text);
}

/// The generated Slang of `text`, without the line directives and the comments that name LUSL lines.
std::string Lower(const std::string& text, ArgumentRule rule)
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", text);
    (void)snapshot.Run();
    language::LoweringOptions options;
    options.Check = MakeDirectional(StyleSetting::Off);
    options.Check.Arguments = rule;
    language::LoweringResult result;
    const Status outcome = language::LowerToSlang(snapshot.GetRequest(), options, result);
    std::string diagnostics;
    for (const Diagnostic& diagnostic : result.Diagnostics)
    {
        diagnostics += diagnostic.Message.GetView();
        diagnostics += '\n';
    }
    INFO(diagnostics);
    REQUIRE(outcome == Status::Ready);
    return std::string(result.Text.GetData(), result.Text.GetSize());
}

bool Contains(const std::string& text, std::string_view part)
{
    return text.find(part) != std::string::npos;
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
} // namespace

TEST_CASE("LUSL directional bindings check under both argument rules", "[shader-language][directional]")
{
    const CheckOptions compatible = MakeCompatible();
    for (const CheckOptions& options : {compatible, MakeDirectional(StyleSetting::Off)})
    {
        // Both sides are written even when they have the same name.
        RequireValid("bool isHit = Trace(ray = ray, radiance => radiance, queries <=> queries);", options);
        RequireValid("bool isHit = Trace(queries <=> queries, radiance => radiance, ray = ray);", options);
        RequireValid("Split(high => parts[1], value = Scale(low), low => parts[0]);", options);
        RequireValid("bool isStored = false; queries.Push(id = 3, isStored => isStored);", options);
        // Calls with inputs only stay positional or named.
        RequireValid("low = Scale(high) + Scale(high, 3.0) + Scale(high, factor = 3.0) + Scale(factor = 1.0, value = "
                     "high);",
                     options);
    }
}

TEST_CASE("LUSL directional rule applies to extern, interface and template calls", "[shader-language][directional]")
{
    const std::string declarations = R"(extern slang
{
    void Decode(in uint32 word, out float32 value);
};
interface Sampler
{
    [mutating]
    float32 Next(inout uint32 state, out bool isLast);
};
struct Counter : Sampler
{
    uint32 Base;
    [mutating]
    float32 Next(inout uint32 state, out bool isLast)
    {
        state = state + Base;
        isLast = state > 8;
        return float32(state);
    }
};
template <Sampler S>
float32 Draw(inout S source, inout uint32 state)
{
    bool isLast = false;
    return source.Next(state <=> state, isLast => isLast);
}
template <typename T>
void Copy(in T value, out T result)
{
    result = value;
}
)";
    const CheckedSource valid(declarations + R"(void Caller(inout Counter counter, inout uint32 seed)
{
    float32 value = 0;
    Decode(word = seed, value => value);
    value = Draw(source <=> counter, state <=> seed);
    Copy(value = value <= 1.0, result => counter.Base);
}
)",
                              MakeDirectional());
    INFO(valid.DescribeDiagnostics());
    // The comparison is a bool, so only the template call is wrong.
    CHECK(valid.GetModel().Diagnostics.GetSize() == 1);
    const CheckedSource positional(declarations + R"(void Caller(inout Counter counter, inout uint32 seed)
{
    float32 value = 0;
    Decode(seed, out value);
    value = Draw(inout counter, inout seed);
    Copy(value, out value);
}
)",
                                   MakeDirectional());
    INFO(positional.DescribeDiagnostics());
    CHECK(positional.CountDiagnostics(DiagnosticCode::UnnamedArgument) == 6);
}

TEST_CASE("LUSL directional rule names every argument of a writable call", "[shader-language][directional]")
{
    RequireError("Trace(ray, out radiance, inout queries);", DiagnosticCode::UnnamedArgument);
    RequireError("Trace(ray, radiance => radiance, queries <=> queries);", DiagnosticCode::UnnamedArgument);
    RequireError("Split(low, high, parts[0]);", DiagnosticCode::UnnamedArgument);
    RequireError("Trace(ray = ray, radiance = out radiance, queries <=> queries);", DiagnosticCode::LegacyArgumentMark);
    RequireError("Trace(ray => radiance, radiance => radiance, queries <=> queries);", DiagnosticCode::TypeMismatch);
    RequireError("Trace(ray = ray, radiance = radiance, queries <=> queries);", DiagnosticCode::DirectionMismatch);
    RequireError("Trace(ray = ray, radiance <=> radiance, queries <=> queries);", DiagnosticCode::DirectionMismatch);
    RequireError("Trace(ray = ray, radiance => radiance, queries => queries);", DiagnosticCode::DirectionMismatch);
    RequireError("low = Scale(value => high);", DiagnosticCode::DirectionMismatch);
    RequireError("Trace(ray = ray, radiance => radiance);", DiagnosticCode::MissingArgument);
    RequireError("Trace(ray = ray, ray = ray, radiance => radiance, queries <=> queries);",
                 DiagnosticCode::DuplicateArgument);
    RequireError("Trace(ray = ray, color => radiance, queries <=> queries);", DiagnosticCode::UnknownNamedArgument);
    RequireError("Trace(ray = ray, radiance => ray.Origin.xx, queries <=> queries);", DiagnosticCode::TypeMismatch);
    RequireError("Split(value = low, low => 1.0, high => high);", DiagnosticCode::NotAssignable);
}

TEST_CASE("LUSL argument diagnostics carry spans and converging repairs", "[shader-language][directional]")
{
    const std::string_view expected = "Trace(ray = ray, radiance => radiance, queries <=> queries)";
    RequireRepairs("bool isHit = Trace(ray, out radiance, inout queries);", expected);
    RequireRepairs("bool isHit = Trace(ray, radiance, queries);", expected);
    RequireRepairs("bool isHit = Trace(ray = ray, radiance = out radiance, queries = inout queries);", expected);
    RequireRepairs("bool isHit = Trace(ray, radiance = out radiance, queries => queries);", expected);
    RequireRepairs("bool isHit = Trace(ray <=> ray, radiance = radiance, queries => queries);", expected);
    RequireRepairs("bool isHit = Trace(ray = ray, radiance => out radiance, queries <=> queries);", expected);

    // Under the compatible rule the repair keeps the form the author uses.
    const CheckOptions compatible = MakeCompatible();
    RequireRepairs("bool isHit = Trace(ray, radiance, queries);",
                   "Trace(ray, out radiance, inout queries)",
                   compatible);
    RequireRepairs("bool isHit = Trace(ray = ray, radiance = radiance, queries => queries);",
                   "Trace(ray = ray, radiance = out radiance, queries <=> queries)",
                   compatible);

    const std::string text = MakeCaller("bool isHit = Trace(ray = ray, radiance = out radiance, queries <=> queries);");
    const CheckedSource checked(text, MakeDirectional(StyleSetting::Off));
    const Diagnostic* diagnosticOrNull = checked.FindDiagnosticOrNull(DiagnosticCode::LegacyArgumentMark);
    REQUIRE(diagnosticOrNull != nullptr);
    CHECK(text.substr(diagnosticOrNull->Location.ByteOffset, diagnosticOrNull->SpanBytes) == "radiance = out radiance");

    const CheckedSource missing(MakeCaller("Trace(ray = ray, radiance => radiance);"),
                                MakeDirectional(StyleSetting::Off));
    const Diagnostic* missingOrNull = missing.FindDiagnosticOrNull(DiagnosticCode::MissingArgument);
    REQUIRE(missingOrNull != nullptr);
    CHECK(Contains(std::string(missingOrNull->Message.GetView()), "add 'queries <=> value'"));
}

TEST_CASE("LUSL directions never decide between overloads", "[shader-language][directional]")
{
    const std::string text = R"(void Pick(in float32 value, out float32 result)
{
    result = value;
}
void Pick(in float32 value, inout float32 result, in float32 scale = 1.0)
{
    result = value * scale;
}
void Caller()
{
    float32 a = 0;
    float32 b = 0;
    Pick(value = a, result => b);
}
)";
    const CheckedSource directional(text, MakeDirectional());
    INFO(directional.DescribeDiagnostics());
    const CheckOptions compatible = MakeCompatible();
    const CheckedSource positional(text, compatible);
    // The same selection, or the same ambiguity, whichever operator is written.
    const std::string other = std::string(text).replace(text.find("result => b"), 11, "result <=> b");
    const CheckedSource update(other, MakeDirectional());
    INFO(update.DescribeDiagnostics());
    const bool isAmbiguous = directional.HasDiagnostic(DiagnosticCode::AmbiguousCall);
    CHECK(update.HasDiagnostic(DiagnosticCode::AmbiguousCall) == isAmbiguous);
    CHECK((directional.GetStatus() == Status::Ready && update.GetStatus() == Status::Ready) == false);
}

TEST_CASE("LUSL directional rule keeps alias and definite-assignment checks", "[shader-language][directional]")
{
    RequireError("Split(value = low, low => high, high => high);", DiagnosticCode::AliasedArguments);
    RequireError("Split(value = low, low => parts[0], high => parts[0]);", DiagnosticCode::AliasedArguments);
    RequireError("float32 unset; Split(value = unset, low => low, high => high);", DiagnosticCode::UseBeforeAssignment);
    RequireValid("float32 unset; Split(value = low, low => unset, high => high); low = unset;");
    RequireError("Queries fresh; Trace(ray = ray, radiance => radiance, queries <=> fresh);",
                 DiagnosticCode::UseBeforeAssignment);
}

TEST_CASE("LUSL directional rule drops the direction prefix from parameter names", "[shader-language][directional]")
{
    const std::string text =
        R"(void Shade(in float32x3 outgoingWorld, out float32 areaWorld, inout uint32 queries, out bool isVisible)
{
    areaWorld = outgoingWorld.x;
    queries = queries + 1;
    isVisible = areaWorld > 0.0;
}
)";
    const CheckedSource clean(text, MakeDirectional());
    INFO(clean.DescribeDiagnostics());
    CHECK(clean.GetStatus() == Status::Ready);
    const CheckedSource compatible(text, MakeCompatible(StyleSetting::Strict));
    CHECK(compatible.CountDiagnostics(DiagnosticCode::NamingStyle) == 3);

    const std::string bad =
        R"(void Shade(out float32 AreaWorld, inout uint32 query_state, out bool visible, in bool ready)
{
    AreaWorld = ready == true ? 1.0 : 0.0;
    query_state = query_state + 1;
    visible = AreaWorld > 0.0;
}
extern slang
{
    void trace_ray(out float32 Hit_Distance, inout bool state);
};
)";
    for (const StyleSetting style : {StyleSetting::Strict, StyleSetting::Warn, StyleSetting::Off})
    {
        const CheckedSource checked(bad, MakeDirectional(style));
        const std::string described = checked.DescribeDiagnostics();
        INFO(described);
        CHECK(checked.GetStatus() == (style == StyleSetting::Strict ? Status::Failed : Status::Ready));
        CHECK(checked.CountDiagnostics(DiagnosticCode::NamingStyle) == (style == StyleSetting::Off ? 0 : 4));
        for (const std::string_view suggestion : {"'areaWorld'", "'queryState'", "'isVisible'", "'isReady'"})
        {
            CHECK(Contains(described, suggestion) == (style != StyleSetting::Off));
        }
        if (style == StyleSetting::Warn)
        {
            CHECK(checked.FindDiagnosticOrNull(DiagnosticCode::NamingStyle)->Level == Severity::Warning);
        }
    }
    // A leftover prefix hides the question a bool name asks.
    const CheckedSource prefixed("void F(out bool outIsVisible)\n{\n    outIsVisible = true;\n}\n", MakeDirectional());
    INFO(prefixed.DescribeDiagnostics());
    CHECK(prefixed.CountDiagnostics(DiagnosticCode::NamingStyle) == 1);
}

TEST_CASE("LUSL labels with a dropped prefix select the renamed parameter", "[shader-language][directional]")
{
    const CheckOptions directional = MakeDirectional(StyleSetting::Off);
    const CheckOptions compatible = MakeCompatible();
    const std::string_view legacy =
        "bool isHit = Trace(ray = ray, outRadiance = out radiance, inoutQueries = inout queries);";
    const std::string_view expected = "Trace(ray = ray, radiance => radiance, queries <=> queries)";
    // A copied project that still writes the old names keeps working while it is read with the old rule.
    RequireValid(legacy, compatible);
    RequireError(legacy, DiagnosticCode::LegacyArgumentName);
    RequireRepairs(legacy, expected);
    RequireRepairs("bool isHit = Trace(ray = ray, outRadiance => radiance, inoutQueries <=> queries);", expected);
    RequireError("bool isHit = Trace(ray = ray, radiance => radiance, outRadiance => radiance, queries <=> queries);",
                 DiagnosticCode::DuplicateArgument);
    // Only the prefix of the parameter's own direction, and only on a writable parameter, was ever dropped.
    for (const CheckOptions& options : {compatible, directional})
    {
        RequireError("bool isHit = Trace(ray = ray, inoutRadiance => radiance, queries <=> queries);",
                     DiagnosticCode::UnknownNamedArgument,
                     options);
        RequireError("bool isHit = Trace(outRay = ray, radiance => radiance, queries <=> queries);",
                     DiagnosticCode::UnknownNamedArgument,
                     options);
    }

    const std::string text = MakeCaller(legacy);
    const CheckedSource checked(text, directional);
    const Diagnostic* diagnosticOrNull = checked.FindDiagnosticOrNull(DiagnosticCode::LegacyArgumentName);
    REQUIRE(diagnosticOrNull != nullptr);
    CHECK(text.substr(diagnosticOrNull->Location.ByteOffset, diagnosticOrNull->SpanBytes) ==
          "outRadiance = out radiance");
    CHECK(Contains(std::string(diagnosticOrNull->Message.GetView()), "write 'radiance => value'"));
}

TEST_CASE("LUSL labels prefer the overload that has the written name", "[shader-language][directional]")
{
    const std::string_view text = R"(void Load(out float32 outValue, in float32 scale = 1.0)
{
    outValue = scale;
}
void Load(out float32 value, in uint32 index = 1)
{
    value = float32(index);
}
void Caller()
{
    float32 result = 0.0;
    Load(outValue => result);
    Load(value => result);
}
)";
    for (const CheckOptions& options : {MakeCompatible(), MakeDirectional(StyleSetting::Off)})
    {
        const CheckedSource checked(std::string(text), options);
        INFO(checked.DescribeDiagnostics());
        CHECK(checked.GetStatus() == Status::Ready);
    }
}

TEST_CASE("LUSL extern Slang functions keep their own labels", "[shader-language][directional]")
{
    const std::string_view source = R"(extern slang
{
    void TraceRay(in float32 range, out float32 outDistance);
    void MeasureRay(in float32 range, out float32 distance);
};
float32 Caller(in float32 range)
{
    float32 hit = 0.0;
    TraceRay(range = range, outDistance => hit);
    return hit;
}
)";
    const CheckedSource exact(std::string(source), MakeDirectional());
    INFO(exact.DescribeDiagnostics());
    CHECK(exact.GetStatus() == Status::Ready);
    std::string renamed(source);
    renamed.replace(renamed.find("TraceRay(range ="), std::string_view("TraceRay").size(), "MeasureRay");
    const CheckedSource checked(renamed, MakeDirectional());
    CHECK(checked.FindDiagnosticOrNull(DiagnosticCode::UnknownNamedArgument) != nullptr);
    CHECK(checked.FindDiagnosticOrNull(DiagnosticCode::LegacyArgumentName) == nullptr);
}

TEST_CASE("LUSL style reports a prefix that repeats the direction", "[shader-language][directional]")
{
    const std::string text = "void F(out float32 outAreaWorld, inout uint32 inoutSeed, in float32 outgoing)\n{\n"
                             "    outAreaWorld = outgoing;\n    inoutSeed = inoutSeed + 1;\n}\n";
    const CheckedSource checked(text, MakeDirectional());
    const std::string described = checked.DescribeDiagnostics();
    INFO(described);
    CHECK(checked.CountDiagnostics(DiagnosticCode::NamingStyle) == 2);
    CHECK(Contains(described, "'areaWorld'"));
    CHECK(Contains(described, "'seed'"));
    const CheckedSource compatible(text, MakeCompatible(StyleSetting::Strict));
    CHECK(compatible.GetStatus() == Status::Ready);
}

TEST_CASE("LUSL atomic arguments have stable labels", "[shader-language][directional]")
{
    const CheckOptions compatible = MakeCompatible();
    for (const CheckOptions& options : {compatible, MakeDirectional(StyleSetting::Off)})
    {
        // Without an original value the operation has no writable parameter.
        RequireValid("InterlockedAdd(counters[0], 1);", options);
        RequireValid("InterlockedAdd(destination = counters[0], value = 1);", options);
        RequireValid("InterlockedCompareStore(counters[0], 0, value = 7);", options);
        RequireValid("InterlockedMax(value = 1, original => original, destination = counters[0]);", options);
        RequireValid("InterlockedExchange(destination = counters[0], value = 1, original => original);", options);
        RequireValid("InterlockedCompareExchange(destination = counters[0], compare = 0, value = 1, original => "
                     "original);",
                     options);
        RequireError("InterlockedAdd(destination <=> counters[0], value = 1);", DiagnosticCode::InvalidAtomic, options);
        RequireError("InterlockedAdd(destination = counters[0], amount = 1);",
                     DiagnosticCode::UnknownNamedArgument,
                     options);
        RequireError("InterlockedAdd(destination = counters[0], compare = 1);",
                     DiagnosticCode::UnknownNamedArgument,
                     options);
        RequireError("InterlockedAdd(counters[0], destination = counters[1]);",
                     DiagnosticCode::DuplicateArgument,
                     options);
        RequireError("InterlockedExchange(destination = counters[0], value = 1);",
                     DiagnosticCode::MissingArgument,
                     options);
        RequireError("InterlockedAdd(destination = counters[0], value => original);",
                     DiagnosticCode::DirectionMismatch,
                     options);
        RequireError("InterlockedAdd(destination = counters[0], value = 1, original => ray.Range);",
                     DiagnosticCode::InvalidAtomic,
                     options);
    }
    RequireValid("InterlockedAdd(counters[0], 1, out original);", compatible);
    const std::string_view expected = "InterlockedAdd(destination = counters[0], value = 1, original => original)";
    RequireRepairs("InterlockedAdd(counters[0], 1, out original);", expected);
    RequireRepairs("InterlockedAdd(destination <=> counters[0], value = 1, original = original);", expected);
    RequireRepairs("InterlockedAdd(destination = counters[0], value = 1, original = out original);", expected);
}

TEST_CASE("LUSL directional calls lower like the marked calls they replace", "[shader-language][directional]")
{
    const std::string marked = MakeCaller(R"(Split(low, out parts[0], out parts[1]);
    Split(Scale(low), high = out parts[queries.Count & 1], low = out low);
    if (Trace(ray, out radiance, inout queries) == true) { high = 1.0; }
    InterlockedAdd(counters[queries.Count], 2, out original);
    InterlockedCompareExchange(counters[1], 0, original, out queries.Ids[original & 3]);)");
    const std::string directional = MakeCaller(R"(Split(value = low, low => parts[0], high => parts[1]);
    Split(value = Scale(low), high => parts[queries.Count & 1], low => low);
    if (Trace(ray = ray, radiance => radiance, queries <=> queries) == true) { high = 1.0; }
    InterlockedAdd(destination = counters[queries.Count], value = 2, original => original);
    InterlockedCompareExchange(destination = counters[1], compare = 0, value = original, original => queries.Ids[original & 3]);)");
    const std::string before = Lower(marked, ArgumentRule::Compatible);
    CHECK(before == Lower(directional, ArgumentRule::Compatible));
    CHECK(before == Lower(directional, ArgumentRule::Directional));
    // Pure atomic arguments need no temporaries, in any order.
    const std::string reordered =
        Lower(MakeCaller("InterlockedAdd(original => original, value = 2, destination = counters[1]);"),
              ArgumentRule::Directional);
    CHECK(Contains(reordered, "original = counters[1u].add(2u);"));
    CHECK(Contains(reordered, "_luslArgument") == false);
}

TEST_CASE("LUSL evaluates named arguments once, as written", "[shader-language][directional]")
{
    const std::string functions = R"(uint32 Next(inout uint32 state)
{
    state = state + 1;
    return state;
}
void Set(in uint32 value, out uint32 result)
{
    result = value;
}
)";
    // A generated adapter takes reordered arguments of a function in written order.
    const std::string call =
        Lower(functions + MakeCaller("Set(result => queries.Ids[Next(state <=> original)], value = Next(state <=> "
                                     "original));"),
              ArgumentRule::Directional);
    RequireOrder(call, {"queries.Ids[Next(original)]", ", Next(original)"});

    const std::string atomic =
        Lower(functions + MakeCaller("InterlockedAdd(original => queries.Ids[Next(state <=> original)], value = "
                                     "Next(state <=> original), destination = counters[Next(state <=> original)]);"),
              ArgumentRule::Directional);
    RequireOrder(atomic, {"= Next(original);", "= Next(original);", "= Next(original);", ".add("});
    CHECK(atomic.find("Next(original)", atomic.find(".add(")) == std::string::npos);

    // An exchange into a buffer names its destination in every target branch, but evaluates it once
    // and ahead of the value.
    const std::string exchange =
        Lower(functions + MakeCaller("InterlockedExchange(destination = counters[Next(state <=> original)], value = "
                                     "Next(state <=> queries.Count), original => original);"),
              ArgumentRule::Directional);
    RequireOrder(exchange, {"= Next(original);", "= Next(queries.Count);", "__target_switch"});
    CHECK(exchange.find("Next(", exchange.find("__target_switch")) == std::string::npos);

    // A `for` header has no room for the temporaries.
    RequireValid("for (uint32 i = 0; i < 2; InterlockedAdd(destination = counters[0], value = 1)) { i++; }");
    Snapshot snapshot;
    snapshot.AddFile("main.lusl",
                     functions +
                         MakeCaller("for (uint32 i = 0; i < 2; InterlockedAdd(value = Next(state <=> original), "
                                    "destination = counters[Next(state <=> original)])) { i++; }"));
    (void)snapshot.Run();
    language::LoweringOptions options;
    options.Check = MakeDirectional(StyleSetting::Off);
    language::LoweringResult result;
    CHECK(language::LowerToSlang(snapshot.GetRequest(), options, result) == Status::Failed);
    REQUIRE(result.Diagnostics.IsEmpty() == false);
    CHECK(result.Diagnostics[0].Code == DiagnosticCode::InvalidAtomic);
}

TEST_CASE("An unfinished call may leave out required arguments", "[shader-language][directional]")
{
    // `|` marks the function name of the call the author is still writing.
    const auto check = [](const std::string& body) {
        std::string text = std::string(PRELUDE) + "void Overload(in uint32 count, in uint32 size)\n{\n}\n" +
                           "void Overload(in uint32 count, in float32 weight)\n{\n}\n" +
                           "void Caller(in Ray ray, inout Queries queries)\n{\n    " + body + "\n}\n";
        CheckOptions options = MakeDirectional(StyleSetting::Off);
        const usize mark = text.find('|');
        if (mark != std::string::npos)
        {
            text.erase(mark, 1);
            options.UnfinishedCall = static_cast<ludus::foundation::uint32>(mark);
        }
        return CheckedSource(text, options);
    };
    const CheckedSource complete = check("Trace(queries <=> queries);");
    CHECK(complete.HasDiagnostic(DiagnosticCode::MissingArgument) == true);
    CHECK(complete.GetModel().HasFlowResults == false);

    const CheckedSource unfinished = check("|Trace(queries <=> queries);");
    INFO(unfinished.DescribeDiagnostics());
    CHECK(unfinished.GetStatus() == Status::Ready);
    CHECK(unfinished.GetModel().HasFlowResults == true);

    // The written arguments keep every rule: direction, types, initialization and overlap.
    CHECK(check("|Trace(queries => queries);").GetStatus() == Status::Failed);
    CHECK(check("|Trace(queries <=> ray);").GetStatus() == Status::Failed);
    const CheckedSource uninitialized = check("Queries local;\n    |Trace(queries <=> local);");
    CHECK(uninitialized.GetStatus() == Status::Failed);
    CHECK(uninitialized.GetModel().HasFlowResults == true);

    // The option names one call, and only its missing arguments could choose between the overloads.
    CHECK(check("|Trace(queries <=> queries);\n    Trace(ray = ray);").HasDiagnostic(DiagnosticCode::MissingArgument) ==
          true);
    CHECK(check("|Overload(count = 1);").HasDiagnostic(DiagnosticCode::AmbiguousCall) == true);
    CHECK(check("|Overload(count = 1, size = 2);").GetStatus() == Status::Ready);
}
