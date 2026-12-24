// Resolved parameters and call arguments for editors and migration tools
// (docs/modules/tooling/shader-language.md#parameter-bindings).

#include "checker_test_support.hpp"

#include <ludus/tooling/shader_language/parameter_bindings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <utility>

namespace
{
namespace language = ludus::tooling::shader_language;
using language::ArgumentBinding;
using language::CheckOptions;
using language::NO_SYMBOL;
using language::ParameterBindings;
using language::ParameterDirection;
using language::ParameterOccurrence;
using language::ParameterUse;
using language::ResolvedArgument;
using language::SourceSpan;
using language::Status;
using language::StyleSetting;
using language::test::CheckedSource;
using ludus::foundation::uint32;
using ludus::foundation::usize;

/// A checked source with its collected bindings.
class BoundSource final
{
public:
    explicit BoundSource(std::string text) : mText(text), mChecked(std::move(text), makeOptions())
    {
        INFO(mChecked.DescribeDiagnostics());
        REQUIRE(language::CollectParameterBindings(mChecked.GetSnapshot().GetRequest(),
                                                   mChecked.GetSnapshot().GetResult(),
                                                   mChecked.GetTree(),
                                                   mChecked.GetModel(),
                                                   mBindings) == Status::Ready);
    }

    [[nodiscard]] const ParameterBindings& Get() const
    {
        return mBindings;
    }

    [[nodiscard]] const CheckedSource& GetChecked() const
    {
        return mChecked;
    }

    [[nodiscard]] std::string Spell(const SourceSpan& span) const
    {
        return span.Location.IsValid() == true ? mText.substr(span.Location.ByteOffset, span.Bytes) : std::string{};
    }

    /// `label operator mark value -> name direction position`, one argument per line.
    [[nodiscard]] std::string Describe() const
    {
        std::string text;
        for (const ResolvedArgument& argument : mBindings.Arguments)
        {
            for (const SourceSpan& span : {argument.Label, argument.Operator, argument.Mark, argument.Value})
            {
                text += Spell(span);
                text += '|';
            }
            text += argument.Name;
            text += argument.Direction == ParameterDirection::Out     ? " out "
                    : argument.Direction == ParameterDirection::Inout ? " inout "
                                                                      : " in ";
            text += std::to_string(argument.Position);
            text += '\n';
        }
        return text;
    }

    /// Lines on which parameter `name` of function `function` occurs, with the use's letter.
    [[nodiscard]] std::string FindOccurrences(std::string_view name) const
    {
        std::string text;
        for (const ParameterOccurrence& occurrence : mBindings.Occurrences)
        {
            CHECK(occurrence.Name.IsEditable == true);
            if (Spell(occurrence.Name) == name)
            {
                text += occurrence.Use == ParameterUse::Declaration ? 'D'
                        : occurrence.Use == ParameterUse::Label     ? 'L'
                                                                    : 'R';
                text += std::to_string(occurrence.Name.Location.Line);
                text += ' ';
            }
        }
        return text;
    }

private:
    static CheckOptions makeOptions()
    {
        CheckOptions options;
        options.Style = StyleSetting::Off;
        // Bindings also describe the calls of sources that are still to be migrated.
        options.Arguments = language::ArgumentRule::Compatible;
        return options;
    }

    std::string mText;
    CheckedSource mChecked;
    ParameterBindings mBindings;
};
} // namespace

TEST_CASE("LUSL parameter bindings resolve labels apart from caller values", "[shader-language][bindings-api]")
{
    const BoundSource source(R"(void Store(in float32 value, out float32 result, inout uint32 seed)
{
    result = value;
    seed = seed + 1;
}
void Caller(in float32 value, inout uint32 seed)
{
    float32 result = 0;
    Store(value = value, result => result, seed <=> seed);
    Store(value * 2.0, seed = inout seed, result = out result);
    Store(1.0, out result, inout seed);
}
)");
    CHECK(source.Describe() == "value|=||value|value in 0\n"
                               "result|=>||result|result out 1\n"
                               "seed|<=>||seed|seed inout 2\n"
                               "|||value * 2.0|value in 0\n"
                               "seed|=|inout|seed|seed inout 2\n"
                               "result|=|out|result|result out 1\n"
                               "|||1.0|value in 0\n"
                               "||out|result|result out 1\n"
                               "||inout|seed|seed inout 2\n");
    // `result` in the caller is a local: only its labels name the parameter. A read of the inout
    // parameter is a reference like its write.
    CHECK(source.FindOccurrences("result") == "D1 R3 L9 L10 ");
    CHECK(source.FindOccurrences("seed") == "D1 R4 R4 D6 L9 R9 L10 R10 R11 ");

    // The label belongs to the callee's parameter and the value beside it to the caller's.
    uint32 label = NO_SYMBOL;
    uint32 value = NO_SYMBOL;
    for (const ParameterOccurrence& occurrence : source.Get().Occurrences)
    {
        if (source.Spell(occurrence.Name) == "seed" && occurrence.Name.Location.Line == 9)
        {
            (occurrence.Use == ParameterUse::Label ? label : value) = occurrence.Parameter;
        }
    }
    CHECK(label != NO_SYMBOL);
    CHECK(value != NO_SYMBOL);
    CHECK(label != value);
}

TEST_CASE("LUSL parameter bindings separate shadowing names and members", "[shader-language][bindings-api]")
{
    const BoundSource source(R"(struct Hit
{
    float32 result;
    void Load(out float32 result)
    {
        result = 1.0;
    }
};
void Resolve(in Hit hit, inout float32 result)
{
    result = result + hit.result;
    if (result > 0.0)
    {
        float32 inner = hit.result;
        hit.Load(result => inner);
    }
}
)");
    INFO(source.GetChecked().DescribeDiagnostics());
    // `hit.result` is the member; the method's parameter and the function's are different symbols.
    CHECK(source.FindOccurrences("result") == "D4 R6 D9 R11 R11 R12 L15 ");
    CHECK(source.Describe() == "result|=>||inner|result out 0\n");
}

TEST_CASE("LUSL parameter bindings label built-in arguments", "[shader-language][bindings-api]")
{
    const BoundSource source(R"(RWStructuredBuffer<uint32> counters;
void Count(in uint32 index)
{
    uint32 original = 0;
    InterlockedAdd(value = 1, original => original, destination = counters[index]);
    InterlockedAdd(counters[0], 1);
}
)");
    INFO(source.GetChecked().DescribeDiagnostics());
    CHECK(source.Describe() == "value|=||1|value in 1\n"
                               "original|=>||original|original out 2\n"
                               "destination|=||counters[index]|destination in 0\n"
                               "|||counters[0]|destination in 0\n"
                               "|||1|value in 1\n");
    for (const ResolvedArgument& argument : source.Get().Arguments)
    {
        CHECK(argument.Parameter == NO_SYMBOL);
    }

    language::BuiltInParameter parameter;
    REQUIRE(language::GetBuiltInParameter("InterlockedCompareExchange", 3, parameter) == true);
    CHECK(parameter.Name == "original");
    CHECK(parameter.Direction == ParameterDirection::Out);
    CHECK(parameter.IsOptional == false);
    REQUIRE(language::GetBuiltInParameter("InterlockedAdd", 2, parameter) == true);
    CHECK(parameter.IsOptional == true);
    REQUIRE(language::GetBuiltInParameter("InterlockedCompareStore", 1, parameter) == true);
    CHECK(parameter.Name == "compare");
    CHECK(language::GetBuiltInParameter("InterlockedCompareStore", 3, parameter) == false);
    CHECK(language::GetBuiltInParameter("dot", 0, parameter) == false);
    CHECK(parameter.Name == "compare");
}

TEST_CASE("LUSL parameter bindings report a specialized template once", "[shader-language][bindings-api]")
{
    const BoundSource source(R"(interface Sampler
{
    static const uint32 COUNT;
    float32 Next(inout uint32 state);
};
struct Fixed : Sampler
{
    static const uint32 COUNT = 1;
    float32 Value;
    float32 Next(inout uint32 state)
    {
        state = state + 1;
        return Value;
    }
};
struct Other : Sampler
{
    static const uint32 COUNT = 1;
    float32 Next(inout uint32 state)
    {
        return 0.0;
    }
};
concept Single<S> = (S : Sampler) && (S::COUNT == 1);
template <Single S>
void Draw(in S source, inout uint32 seed, out float32 drawn)
{
    drawn = source.Next(state <=> seed);
}
void Caller(in Fixed fixed, in Other other)
{
    uint32 seed = 0;
    float32 value = 0;
    Draw(source = fixed, seed <=> seed, drawn => value);
    Draw(source = other, seed <=> seed, drawn => value);
}
)");
    INFO(source.GetChecked().DescribeDiagnostics());
    REQUIRE(source.GetChecked().GetModel().Specializations.GetSize() == 2);
    CHECK(source.FindOccurrences("seed") == "D26 R28 L34 L35 ");
    CHECK(source.FindOccurrences("drawn") == "D26 R28 L34 L35 ");
    uint32 drawn = NO_SYMBOL;
    for (const ParameterOccurrence& occurrence : source.Get().Occurrences)
    {
        if (source.Spell(occurrence.Name) == "drawn")
        {
            drawn = drawn == NO_SYMBOL ? occurrence.Parameter : drawn;
            CHECK(occurrence.Parameter == drawn);
        }
    }
}

TEST_CASE("LUSL parameter bindings survive errors and mark macro text", "[shader-language][bindings-api]")
{
    const std::string text = R"(#define TARGET result
void Store(in float32 value, out float32 result)
{
    result = value;
}
void Caller()
{
    float32 result = 0;
    Store(value = 1.0, TARGET => result);
    Missing(result);
}
)";
    const CheckedSource checked(text);
    CHECK(checked.GetStatus() == Status::Failed);
    ParameterBindings bindings;
    REQUIRE(language::CollectParameterBindings(checked.GetSnapshot().GetRequest(),
                                               checked.GetSnapshot().GetResult(),
                                               checked.GetTree(),
                                               checked.GetModel(),
                                               bindings) == Status::Ready);
    REQUIRE(bindings.Arguments.GetSize() == 2);
    CHECK(bindings.Arguments[0].Label.IsEditable == true);
    CHECK(bindings.Arguments[1].Label.IsEditable == false);
    CHECK(bindings.Arguments[1].Operator.IsEditable == true);

    language::SemanticModel empty;
    CHECK(language::CollectParameterBindings(checked.GetSnapshot().GetRequest(),
                                             checked.GetSnapshot().GetResult(),
                                             checked.GetTree(),
                                             empty,
                                             bindings) == Status::InvalidRequest);
    CHECK(bindings.Arguments.IsEmpty() == true);
}
