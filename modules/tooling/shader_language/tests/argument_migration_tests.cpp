// Migration of call arguments and parameter names to directional bindings
// (docs/modules/tooling/shader-language.md#argument-migration).

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/argument_migration.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <string>
#include <string_view>

namespace
{
namespace language = ludus::tooling::shader_language;
using language::MigrationIssue;
using language::MigrationNote;
using language::MigrationOptions;
using language::MigrationPlan;
using language::PreprocessRequest;
using language::SourceOwner;
using language::Status;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::usize;

[[nodiscard]] BorrowedView<const char> View(const std::string& text)
{
    return BorrowedView<const char>(text.data(), text.size());
}

/// Files and the programs that read them, migrated together.
class Project final
{
public:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a path, then the text of its file.
    Project& AddFile(std::string_view path, std::string_view text, SourceOwner owner = SourceOwner::Author)
    {
        mPaths.Add(std::string(path));
        mTexts.Add(std::string(text));
        mOwners.Add(owner);
        return *this;
    }

    Project& AddProgram(std::string_view path)
    {
        mPrograms.Add(std::string(path));
        return *this;
    }

    Project& Define(std::string_view name, std::string_view value)
    {
        mName = name;
        mValue = value;
        return *this;
    }

    /// Plan and apply; the files then hold the migrated text.
    void Migrate(bool shouldRename = true, bool areHeaderCallersKnown = true)
    {
        makeRequests();
        MigrationOptions options;
        options.ShouldRenameParameters = shouldRename;
        options.AreHeaderCallersKnown = areHeaderCallersKnown;
        options.Owners = BorrowedView<const SourceOwner>(mOwners.GetData(), mOwners.GetSize());
        REQUIRE(language::PlanArgumentMigration(
                    BorrowedView<const PreprocessRequest>(mRequests.GetData(), mRequests.GetSize()),
                    options,
                    mPlan) == Status::Ready);
        for (usize i = 0; i < mTexts.GetSize(); ++i)
        {
            Array<char> text;
            REQUIRE(language::ApplyMigration(mPlan, i, mTexts[i], text) == Status::Ready);
            mTexts[i] = std::string(text.GetData(), text.GetSize());
        }
    }

    [[nodiscard]] const MigrationPlan& GetPlan() const
    {
        return mPlan;
    }

    [[nodiscard]] const std::string& GetText(usize file = 0) const
    {
        return mTexts[file];
    }

    /// `issue line` of each note, joined by `; `.
    [[nodiscard]] std::string DescribeNotes() const
    {
        std::string text;
        for (const MigrationNote& note : mPlan.Notes)
        {
            text += text.empty() == true ? "" : "; ";
            text += language::GetMigrationIssueName(note.Issue);
            text += ' ';
            text += std::to_string(note.Location.Line);
        }
        return text;
    }

    /// Messages of the notes, for failure output.
    [[nodiscard]] std::string DescribeMessages() const
    {
        std::string text;
        for (const MigrationNote& note : mPlan.Notes)
        {
            text += note.Message.GetView();
            text += '\n';
        }
        return text;
    }

    /// Errors of the first program under the target rule and strict style.
    [[nodiscard]] std::string CheckDirectional()
    {
        makeRequests();
        language::PreprocessResult preprocessed;
        language::SyntaxTree tree;
        language::SemanticModel model;
        language::CheckOptions options;
        options.Arguments = language::ArgumentRule::Directional;
        REQUIRE(language::Preprocess(mRequests[0], preprocessed) == Status::Ready);
        REQUIRE(language::Parse(mRequests[0], preprocessed, tree) == Status::Ready);
        static_cast<void>(language::Check(mRequests[0], preprocessed, tree, options, model));
        std::string text;
        for (const language::Diagnostic& diagnostic : model.Diagnostics)
        {
            text += std::to_string(diagnostic.Location.Line);
            text += ": ";
            text += diagnostic.Message.GetView();
            text += '\n';
        }
        return text;
    }

private:
    void makeRequests()
    {
        mFiles.Clear();
        for (usize i = 0; i < mPaths.GetSize(); ++i)
        {
            mFiles.Add(ludus::tooling::shader_compiler::SourceFile{ .Path = View(mPaths[i]), .Text = View(mTexts[i]) });
        }
        mConfiguration = language::ConfigurationValue{ .Name = View(mName), .Value = View(mValue) };
        mRequests.Clear();
        for (const std::string& program : mPrograms)
        {
            PreprocessRequest request;
            request.Files =
                BorrowedView<const ludus::tooling::shader_compiler::SourceFile>(mFiles.GetData(), mFiles.GetSize());
            request.Source = View(program);
            request.Configuration =
                BorrowedView<const language::ConfigurationValue>(&mConfiguration, mName.empty() == true ? 0 : 1);
            mRequests.Add(request);
        }
    }

    Array<std::string> mPaths;
    Array<std::string> mTexts;
    Array<SourceOwner> mOwners;
    Array<std::string> mPrograms;
    std::string mName;
    std::string mValue;
    Array<ludus::tooling::shader_compiler::SourceFile> mFiles;
    language::ConfigurationValue mConfiguration;
    Array<PreprocessRequest> mRequests;
    MigrationPlan mPlan;
};

/// Migrate one source, require `expected` and that migrating again changes nothing.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): input then expected, as in CHECK.
void RequireMigrated(std::string_view input, std::string_view expected, std::string_view notes = {})
{
    Project project;
    project.AddFile("main.lusl", input).AddProgram("main.lusl");
    project.Migrate();
    INFO(project.DescribeMessages());
    CHECK(project.GetText() == expected);
    CHECK(project.DescribeNotes() == notes);
    if (notes.empty() == true)
    {
        CHECK(project.CheckDirectional().empty() == true);
    }
    project.Migrate();
    CHECK(project.GetPlan().Edits.IsEmpty() == true);
    CHECK(project.GetPlan().RewrittenCallCount == 0);
    CHECK(project.GetPlan().RenamedParameterCount == 0);
    CHECK(project.GetText() == expected);
}
} // namespace

TEST_CASE("LUSL migration renames parameters with their uses and labels", "[shader-language][migration]")
{
    RequireMigrated(R"(bool TryMeasure(in float32 extent, out float32 outAreaWorld, inout uint32 inoutSeed)
{
    outAreaWorld = extent * extent;
    inoutSeed = inoutSeed + 1;
    return outAreaWorld > 0.0;
}
float32 Caller(in float32 extent, inout uint32 inoutSeed)
{
    float32 outgoingWorld = 0.0;
    float32 sensorAreaWorld = 0.0;
    if (TryMeasure(extent, outAreaWorld = out sensorAreaWorld, inoutSeed = inout inoutSeed) == false)
    {
        return 0.0;
    }
    return outgoingWorld + sensorAreaWorld;
}
)",
                    R"(bool TryMeasure(in float32 extent, out float32 areaWorld, inout uint32 seed)
{
    areaWorld = extent * extent;
    seed = seed + 1;
    return areaWorld > 0.0;
}
float32 Caller(in float32 extent, inout uint32 seed)
{
    float32 outgoingWorld = 0.0;
    float32 sensorAreaWorld = 0.0;
    if (TryMeasure(extent = extent, areaWorld => sensorAreaWorld, seed <=> seed) == false)
    {
        return 0.0;
    }
    return outgoingWorld + sensorAreaWorld;
}
)");
}

TEST_CASE("LUSL migration rewrites labels of parameters that were renamed before", "[shader-language][migration]")
{
    // An older copied project against a newer SDK helper: only the calls still carry the old names.
    RequireMigrated(R"(bool TryMeasure(in float32 extent, out float32 areaWorld, inout uint32 seed)
{
    areaWorld = extent * extent;
    seed = seed + 1;
    return areaWorld > 0.0;
}
float32 Caller(in float32 extent)
{
    uint32 seed = 0;
    float32 sensorAreaWorld = 0.0;
    TryMeasure(extent, outAreaWorld = out sensorAreaWorld, inoutSeed = inout seed);
    TryMeasure(extent = extent, outAreaWorld => sensorAreaWorld, seed <=> seed);
    return sensorAreaWorld;
}
)",
                    R"(bool TryMeasure(in float32 extent, out float32 areaWorld, inout uint32 seed)
{
    areaWorld = extent * extent;
    seed = seed + 1;
    return areaWorld > 0.0;
}
float32 Caller(in float32 extent)
{
    uint32 seed = 0;
    float32 sensorAreaWorld = 0.0;
    TryMeasure(extent = extent, areaWorld => sensorAreaWorld, seed <=> seed);
    TryMeasure(extent = extent, areaWorld => sensorAreaWorld, seed <=> seed);
    return sensorAreaWorld;
}
)");
}

TEST_CASE("LUSL migration joins updated calls with helpers that keep their prefixes", "[shader-language][migration]")
{
    // An updated template file names the current parameters; the package's other copied helper is older.
    constexpr std::string_view CALLER = R"(float32 Caller(in float32 extent)
{
    float32 sensorAreaWorld = 0.0;
    bool hasArea = false;
    TryMeasure(extent = extent, areaWorld => sensorAreaWorld, isValid => hasArea);
    return hasArea == true ? sensorAreaWorld : 0.0;
}
)";
    const std::string caller(CALLER);
    RequireMigrated("void TryMeasure(in float32 extent, out float32 outAreaWorld, out bool outIsValid)\n"
                    "{\n    outAreaWorld = extent * extent;\n    outIsValid = true;\n}\n" +
                        caller,
                    "void TryMeasure(in float32 extent, out float32 areaWorld, out bool isValid)\n"
                    "{\n    areaWorld = extent * extent;\n    isValid = true;\n}\n" +
                        caller);
    // A helper whose parameter must keep its name gets that name in the label instead.
    Project project;
    project.AddFile("main.lusl",
                    "void Measure(in float32 area, out float32 outArea)\n{\n    outArea = area;\n}\n"
                    "void Other(out float32 outWidth)\n{\n    float32 width = 1.0;\n    outWidth = width;\n}\n"
                    "void Caller()\n{\n    float32 size = 0.0;\n    Other(width => size);\n}\n");
    project.AddProgram("main.lusl");
    project.Migrate();
    CHECK(project.GetText(0).find("Other(outWidth => size);") != std::string::npos);
}

TEST_CASE("LUSL migration skips a program with errors and continues with the others", "[shader-language][migration]")
{
    constexpr std::string_view BROKEN = "void F(out float32 outValue)\n{\n    outValue = missing;\n}\n";
    Project project;
    project.AddFile("broken.lusl", BROKEN);
    project.AddFile("main.lusl", "void F(out float32 outValue)\n{\n    outValue = 1.0;\n}\n");
    project.AddProgram("broken.lusl").AddProgram("main.lusl");
    project.Migrate();
    CHECK(project.DescribeNotes() == "program-errors 3");
    CHECK(project.DescribeMessages().find("fix its first error") != std::string::npos);
    CHECK(project.GetText(0) == BROKEN);
    CHECK(project.GetText(1) == "void F(out float32 value)\n{\n    value = 1.0;\n}\n");
}

TEST_CASE("LUSL migration keeps order, expressions, comments and defaults", "[shader-language][migration]")
{
    RequireMigrated(
        R"(float32 Pick(in float32 value, out float32 outResult, in float32 scale = 2.0, in float32 bias = 0.0)
{
    outResult = value * scale + bias;
    return outResult;
}
float32 Caller(in float32 value)
{
    float32 result = 0.0;
    float32 other = Pick(/* first */ value * 2.0, // the input
                         out result, /* tail */ bias = 1.0);
    other = Pick(bias = value, outResult = out /* here */ result, value = Pick(value, out result));
    return other + result + max(value, 1.0);
}
)",
        R"(float32 Pick(in float32 value, out float32 result, in float32 scale = 2.0, in float32 bias = 0.0)
{
    result = value * scale + bias;
    return result;
}
float32 Caller(in float32 value)
{
    float32 result = 0.0;
    float32 other = Pick(/* first */ value = value * 2.0, // the input
                         result => result, /* tail */ bias = 1.0);
    other = Pick(bias = value, result => /* here */ result, value = Pick(value = value, result => result));
    return other + result + max(value, 1.0);
}
)");
}

TEST_CASE("LUSL migration covers overloads, methods, booleans and atomics", "[shader-language][migration]")
{
    RequireMigrated(R"(RWStructuredBuffer<uint32> counters;
struct Tracker
{
    uint32 Count;
    [mutating] void Read(out uint32 outCount)
    {
        Count += 1;
        outCount = Count;
    }
};
void Load(in uint32 index, out float32 outValue)
{
    outValue = float32(index);
}
void Load(in uint32 index, out uint32 outValue)
{
    outValue = index;
}
void Test(in uint32 index, out bool outVisible, out bool outIsDone)
{
    outVisible = index > 0;
    outIsDone = false;
}
[stage(compute), threads(1, 1, 1)]
void Main(in uint32x3 id : DispatchThreadId)
{
    float32 weight = 0.0;
    uint32 word = 0;
    bool isVisible = false;
    bool isDone = false;
    Tracker tracker = { .Count = 0 };
    Load(id.x, out weight);
    Load(id.x, out word);
    Test(id.x, out isVisible, out isDone);
    tracker.Read(out word);
    InterlockedAdd(counters[0], 1, out word);
    InterlockedAdd(counters[0], 1);
    counters[1] = word + uint32(weight);
}
)",
                    R"(RWStructuredBuffer<uint32> counters;
struct Tracker
{
    uint32 Count;
    [mutating] void Read(out uint32 count)
    {
        Count += 1;
        count = Count;
    }
};
void Load(in uint32 index, out float32 value)
{
    value = float32(index);
}
void Load(in uint32 index, out uint32 value)
{
    value = index;
}
void Test(in uint32 index, out bool isVisible, out bool isDone)
{
    isVisible = index > 0;
    isDone = false;
}
[stage(compute), threads(1, 1, 1)]
void Main(in uint32x3 id : DispatchThreadId)
{
    float32 weight = 0.0;
    uint32 word = 0;
    bool isVisible = false;
    bool isDone = false;
    Tracker tracker = { .Count = 0 };
    Load(index = id.x, value => weight);
    Load(index = id.x, value => word);
    Test(index = id.x, isVisible => isVisible, isDone => isDone);
    tracker.Read(count => word);
    InterlockedAdd(destination = counters[0], value = 1, original => word);
    InterlockedAdd(counters[0], 1);
    counters[1] = word + uint32(weight);
}
)");
}

TEST_CASE("LUSL migration keeps mirrored Slang names", "[shader-language][migration]")
{
    RequireMigrated("extern slang\n{\n    void Trace(in float32 ray, out float32 outRadiance);\n};\n"
                    "void Shade(in float32 ray, out float32 outRadiance)\n{\n    Trace(ray, out outRadiance);\n}\n",
                    "extern slang\n{\n    void Trace(in float32 ray, out float32 outRadiance);\n};\n"
                    "void Shade(in float32 ray, out float32 radiance)\n{\n"
                    "    Trace(ray = ray, outRadiance => radiance);\n}\n");
}

TEST_CASE("LUSL migration leaves unsafe renames with an explanation", "[shader-language][migration]")
{
    SECTION("two parameters would share a name")
    {
        RequireMigrated("void F(in float32 value, out float32 outValue)\n{\n    outValue = value;\n}\n",
                        "void F(in float32 value, out float32 outValue)\n{\n    outValue = value;\n}\n",
                        "name-collision 1");
        RequireMigrated("void F(inout float32 inoutValue, out float32 outValue)\n{\n    outValue = inoutValue;\n}\n",
                        "void F(inout float32 inoutValue, out float32 outValue)\n{\n    outValue = inoutValue;\n}\n",
                        "name-collision 1; name-collision 1");
    }
    SECTION("the name already means something in the body")
    {
        RequireMigrated(
            "static const float32 scale = 2.0;\nvoid F(out float32 outScale)\n{\n    outScale = scale;\n}\n",
            "static const float32 scale = 2.0;\nvoid F(out float32 outScale)\n{\n    outScale = scale;\n}\n",
            "name-capture 4");
        RequireMigrated("void F(out float32 outSum)\n{\n    float32 sum = 1.0;\n    outSum = sum;\n}\n",
                        "void F(out float32 outSum)\n{\n    float32 sum = 1.0;\n    outSum = sum;\n}\n",
                        "name-capture 3");
    }
    SECTION("a member with the name is not captured")
    {
        RequireMigrated("void F(in float32x3 value, out float32 outX)\n{\n    outX = value.x;\n}\n",
                        "void F(in float32x3 value, out float32 x)\n{\n    x = value.x;\n}\n");
    }
    SECTION("keywords, macros and reserved names")
    {
        RequireMigrated("void F(out float32 outSwitch)\n{\n    outSwitch = 1.0;\n}\n",
                        "void F(out float32 outSwitch)\n{\n    outSwitch = 1.0;\n}\n",
                        "reserved-name 1");
        RequireMigrated("#define level 1\nvoid F(out uint32 outLevel)\n{\n    outLevel = level;\n}\n",
                        "#define level 1\nvoid F(out uint32 outLevel)\n{\n    outLevel = level;\n}\n",
                        "reserved-name 2");
    }
}

TEST_CASE("LUSL migration leaves macro text and inactive code alone", "[shader-language][migration]")
{
    SECTION("a macro body uses the parameter")
    {
        RequireMigrated("#define CLEAR outValue = 0.0\nvoid F(out float32 outValue)\n{\n    CLEAR;\n}\n",
                        "#define CLEAR outValue = 0.0\nvoid F(out float32 outValue)\n{\n    CLEAR;\n}\n",
                        "macro-text 4");
    }
    SECTION("a macro writes an argument list")
    {
        RequireMigrated("#define TARGETS 1.0, out sink\nvoid F(in float32 value, out float32 outValue)\n{\n"
                        "    outValue = value;\n}\nvoid G()\n{\n    float32 sink = 0.0;\n    F(TARGETS);\n}\n",
                        "#define TARGETS 1.0, out sink\nvoid F(in float32 value, out float32 outValue)\n{\n"
                        "    outValue = value;\n}\nvoid G()\n{\n    float32 sink = 0.0;\n    F(TARGETS);\n}\n",
                        "name-collision 2; macro-text 9");
    }
    SECTION("a value that begins with a constant macro is labelled before it")
    {
        RequireMigrated(
            "#define ORIGIN 1.0\nvoid F(in float32 start, out float32 outValue)\n{\n"
            "    outValue = start;\n}\nvoid G()\n{\n    float32 sink = 0.0;\n    F(ORIGIN * 2.0, out sink);\n}\n",
            "#define ORIGIN 1.0\nvoid F(in float32 start, out float32 value)\n{\n"
            "    value = start;\n}\nvoid G()\n{\n    float32 sink = 0.0;\n"
            "    F(start = ORIGIN * 2.0, value => sink);\n}\n");
    }
    SECTION("an inactive group uses the parameter")
    {
        Project project;
        project
            .AddFile("main.lusl",
                     "void F(out float32 outValue)\n{\n    outValue = 0.0;\n#if WIDE\n    outValue = 1.0;\n#endif\n}\n"
                     "void G()\n{\n    float32 sink = 0.0;\n    F(out sink);\n#if WIDE\n    F(out sink);\n#endif\n}\n")
            .AddProgram("main.lusl")
            .Define("WIDE", "0");
        project.Migrate();
        CHECK(project.DescribeNotes() == "inactive-code 5; inactive-code 13");
        CHECK(project.GetText().find("outValue => sink") != std::string::npos);
        CHECK(project.GetText().find("#if WIDE\n    F(out sink);") != std::string::npos);
        // The configuration that compiles the rest finishes the call, and the notes say what remains.
        project.Define("WIDE", "1");
        project.Migrate();
        INFO(project.DescribeMessages());
        CHECK(project.DescribeNotes().empty() == true);
        CHECK(project.GetText() ==
              "void F(out float32 value)\n{\n    value = 0.0;\n#if WIDE\n    value = 1.0;\n#endif\n}\n"
              "void G()\n{\n    float32 sink = 0.0;\n    F(value => sink);\n#if WIDE\n    F(value => "
              "sink);\n#endif\n}\n");
    }
}

TEST_CASE("LUSL migration keeps every configuration of a call split by directives", "[shader-language][migration]")
{
    constexpr std::string_view FUNCTION =
        "void F(in float32 v, out float32 outArea)\n{\n    outArea = v;\n}\nvoid G()\n{\n    float32 s = 0.0;\n";
    constexpr std::string_view MARKED = "    F(1.0,\n#if WIDE\n    out s\n#else\n    out s\n#endif\n    );\n}\n";
    constexpr std::string_view LABELLED =
        "    F(v = 1.0,\n#if WIDE\n    outArea => s\n#else\n    outArea => s\n#endif\n    );\n}\n";
    for (const std::string_view value : {"0", "1"})
    {
        // Either branch may be the one this configuration compiles.
        Project marked;
        marked.AddFile("main.lusl", std::string(FUNCTION) + std::string(MARKED))
            .AddProgram("main.lusl")
            .Define("WIDE", value);
        marked.Migrate();
        INFO(marked.DescribeMessages());
        CHECK(marked.DescribeNotes().find("inactive-code 8") != std::string::npos);
        CHECK(marked.GetText().ends_with(MARKED) == true);

        // A label in the other branch keeps the parameter's name everywhere.
        Project labelled;
        labelled.AddFile("main.lusl", std::string(FUNCTION) + std::string(LABELLED))
            .AddProgram("main.lusl")
            .Define("WIDE", value);
        labelled.Migrate();
        INFO(labelled.DescribeMessages());
        CHECK(labelled.DescribeNotes().starts_with("unavailable-caller ") == true);
        CHECK(labelled.GetText() == std::string(FUNCTION) + std::string(LABELLED));
    }
    // The label may also stand in a macro that this configuration does not use.
    Project macro;
    macro
        .AddFile("main.lusl",
                 "#define TARGET outArea => s\n" + std::string(FUNCTION) +
                     "#if WIDE\n    F(v = 1.0, TARGET);\n#endif\n}\n")
        .AddProgram("main.lusl")
        .Define("WIDE", "0");
    macro.Migrate();
    CHECK(macro.DescribeNotes() == "unavailable-caller 1");
    CHECK(macro.GetText().find("out float32 outArea") != std::string::npos);
}

TEST_CASE("LUSL migration keeps output initializers", "[shader-language][migration]")
{
    RequireMigrated("static const float32 NONE = 1.0;\n"
                    "void F(in float32 v, out float32 outArea = NONE, out float32 outWeight = 0)\n{\n"
                    "    outArea = outArea + v;\n}\n"
                    "void G()\n{\n    float32 s;\n    float32 w;\n    F(1.0, out s, out w);\n}\n",
                    "static const float32 NONE = 1.0;\n"
                    "void F(in float32 v, out float32 area = NONE, out float32 weight = 0)\n{\n"
                    "    area = area + v;\n}\n"
                    "void G()\n{\n    float32 s;\n    float32 w;\n    F(v = 1.0, area => s, weight => w);\n}\n");
    // The shorter name would capture the constant the initializer reads.
    RequireMigrated("static const float32 area = 1.0;\nvoid F(out float32 outArea = area)\n{\n}\n",
                    "static const float32 area = 1.0;\nvoid F(out float32 outArea = area)\n{\n}\n",
                    "name-capture 2");
}

TEST_CASE("LUSL migration drops a repeated prefix at once", "[shader-language][migration]")
{
    RequireMigrated("void F(out float32 outOutArea)\n{\n    outOutArea = 1.0;\n}\n",
                    "void F(out float32 area)\n{\n    area = 1.0;\n}\n");
}

TEST_CASE("LUSL migration covers headers shared by programs", "[shader-language][migration]")
{
    constexpr std::string_view HEADER = "#pragma once\nvoid Load(in uint32 index, out uint32 outWord);\n"
                                        "void Load(in uint32 index, out uint32 outWord)\n{\n    outWord = index;\n}\n";
    constexpr std::string_view FIRST = "#include \"load.luslh\"\nvoid A()\n{\n    uint32 word = 0;\n"
                                       "    Load(1, outWord = out word);\n}\n";
    constexpr std::string_view SECOND = "#include \"load.luslh\"\nvoid B()\n{\n    uint32 word = 0;\n"
                                        "    Load(outWord => word, index = 2);\n}\n";
    SECTION("every caller is given")
    {
        Project project;
        project.AddFile("load.luslh", HEADER).AddFile("a.lusl", FIRST).AddFile("b.lusl", SECOND);
        project.AddProgram("a.lusl").AddProgram("b.lusl");
        project.Migrate();
        INFO(project.DescribeMessages());
        CHECK(project.DescribeNotes().empty() == true);
        CHECK(project.GetPlan().RenamedParameterCount == 2);
        CHECK(project.GetPlan().RewrittenCallCount == 1);
        CHECK(project.GetText(0) == "#pragma once\nvoid Load(in uint32 index, out uint32 word);\n"
                                    "void Load(in uint32 index, out uint32 word)\n{\n    word = index;\n}\n");
        CHECK(project.GetText(1).find("Load(index = 1, word => word);") != std::string::npos);
        CHECK(project.GetText(2).find("Load(word => word, index = 2);") != std::string::npos);
        project.Migrate();
        CHECK(project.GetPlan().Edits.IsEmpty() == true);
    }
    SECTION("a program outside the migration names the parameter")
    {
        Project project;
        project.AddFile("load.luslh", HEADER).AddFile("a.lusl", FIRST).AddFile("b.lusl", SECOND);
        project.AddProgram("a.lusl");
        project.Migrate();
        CHECK(project.DescribeNotes() == "unavailable-caller 5");
        CHECK(project.GetText(0) == HEADER);
        CHECK(project.GetText(1).find("Load(index = 1, outWord => word);") != std::string::npos);
        CHECK(project.GetText(2) == SECOND);
    }
    SECTION("other callers may exist")
    {
        Project project;
        project.AddFile("load.luslh", HEADER).AddFile("a.lusl", FIRST).AddProgram("a.lusl");
        project.Migrate(true, false);
        CHECK(project.DescribeNotes() == "unavailable-caller 2; unavailable-caller 3");
        CHECK(project.GetText(1).find("Load(index = 1, outWord => word);") != std::string::npos);
    }
    SECTION("the compatible rule keeps the names")
    {
        Project project;
        project.AddFile("load.luslh", HEADER).AddFile("a.lusl", FIRST).AddProgram("a.lusl");
        project.Migrate(false);
        CHECK(project.DescribeNotes().empty() == true);
        CHECK(project.GetText(0) == HEADER);
        CHECK(project.GetText(1).find("Load(index = 1, outWord => word);") != std::string::npos);
    }
}

TEST_CASE("LUSL migration names the owner of files it does not edit", "[shader-language][migration]")
{
    constexpr std::string_view HEADER = "// Generated by a test; do not edit.\n#pragma once\n"
                                        "void Load(out uint32 outWord)\n{\n    outWord = 1;\n}\n"
                                        "void Twice(out uint32 outWord)\n{\n    Load(out outWord);\n}\n";
    constexpr std::string_view MAIN =
        "#include \"load.luslh\"\nvoid A()\n{\n    uint32 word = 0;\n    Twice(out word);\n}\n";
    CHECK(language::IsGeneratedSource(HEADER) == true);
    CHECK(language::IsGeneratedSource(MAIN) == false);
    for (const SourceOwner owner : {SourceOwner::Generator, SourceOwner::External})
    {
        Project project;
        project.AddFile("load.luslh", HEADER, owner).AddFile("main.lusl", MAIN).AddProgram("main.lusl");
        project.Migrate();
        CHECK(project.DescribeNotes() == (owner == SourceOwner::Generator ? "generated-file 3" : "external-file 9"));
        CHECK(project.GetText(0) == HEADER);
        CHECK(project.GetText(1).find("Twice(outWord => word);") != std::string::npos);
    }
}

TEST_CASE("LUSL migration covers templates by the programs that use them", "[shader-language][migration]")
{
    constexpr std::string_view TEMPLATE = "interface Shape\n{\n    float32 GetArea();\n};\n"
                                          "struct Square : Shape\n{\n    float32 Side;\n    float32 GetArea()\n    {\n"
                                          "        return Side * Side;\n    }\n};\n"
                                          "void Store(in float32 value, out float32 outValue)\n{\n"
                                          "    outValue = value;\n}\n"
                                          "template <typename T> requires (T : Shape)\n"
                                          "void Measure(in T shape, out float32 outArea)\n{\n"
                                          "    Store(shape.GetArea(), out outArea);\n}\n";
    SECTION("used")
    {
        Project project;
        project.AddFile(
            "main.lusl",
            std::string(TEMPLATE) +
                "void Main(in Square square)\n{\n    float32 area = 0.0;\n    Measure(square, out area);\n}\n");
        project.AddProgram("main.lusl");
        project.Migrate();
        INFO(project.DescribeMessages());
        CHECK(project.DescribeNotes() == "name-collision 13");
        CHECK(project.GetText().find("Store(value = shape.GetArea(), outValue => area);") != std::string::npos);
        CHECK(project.GetText().find("Measure(shape = square, area => area);") != std::string::npos);
    }
    SECTION("unused")
    {
        Project project;
        project.AddFile("main.lusl", TEMPLATE).AddProgram("main.lusl");
        project.Migrate();
        CHECK(project.GetPlan().Edits.IsEmpty() == true);
        CHECK(project.DescribeNotes().find("inactive-code") != std::string::npos);
    }
}

TEST_CASE("LUSL migration withdraws renames that change which overload a call selects", "[shader-language][migration]")
{
    // Named arguments tell these overloads apart; without prefixes both take `value`.
    Project project;
    project.AddFile("main.lusl",
                    "void Load(out float32 outValue, in float32 scale = 1.0)\n{\n    outValue = scale;\n}\n"
                    "void Load(out float32 value, in uint32 index = 1)\n{\n    value = float32(index);\n}\n"
                    "void Main()\n{\n    float32 result = 0.0;\n    Load(outValue = out result);\n}\n");
    project.AddProgram("main.lusl");
    project.Migrate();
    INFO(project.DescribeMessages());
    CHECK(project.DescribeNotes() == "verification-failed 0");
    CHECK(project.GetText().find("Load(outValue => result);") != std::string::npos);
}

TEST_CASE("LUSL migration rejects programs over different files", "[shader-language][migration]")
{
    MigrationPlan plan;
    CHECK(language::PlanArgumentMigration({}, MigrationOptions{}, plan) == Status::InvalidRequest);
    Array<char> text;
    plan.Edits.Add(language::MigrationEdit{});
    plan.Edits[0].Edit.FileIndex = 0;
    plan.Edits[0].Edit.ByteOffset = 9; // ludus-style: magic-number past the text
    CHECK(language::ApplyMigration(plan, 0, "short", text) == Status::InvalidRequest);
}
