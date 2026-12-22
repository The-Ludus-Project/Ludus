// The surface-visibility-origin advisory (docs/architecture/shading-language.md#visibility-origin-warning),
// checked against the renderer's real generated scene header.

#include "checker_test_support.hpp"
#include "preprocessor_test_support.hpp"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/tooling/shader_language/pipeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string>
#include <string_view>

using namespace ludus::tooling::shader_language;
using namespace ludus::tooling::shader_language::test;
using ludus::foundation::uint8;
using ludus::foundation::usize;

// The helpers take source texts of one type; every call names them, as the tests read best.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
namespace
{
/// The text of `name` in `directory`.
std::string ReadFile(const char* directoryPath, std::string_view name)
{
    ludus::foundation::filesystem::Directory directory;
    REQUIRE(directory.Open(directoryPath).Succeeded() == true);
    ludus::foundation::filesystem::File file;
    REQUIRE(directory.OpenRead(name, file).Succeeded() == true);
    std::string text(static_cast<usize>(file.Size()), '\0');
    const ludus::foundation::filesystem::ReadResult read =
        file.ReadAt(0, std::span<uint8>(reinterpret_cast<uint8*>(text.data()), text.size()));
    REQUIRE(read.Outcome.Succeeded() == true);
    return text;
}

const std::string& GetSceneHeader()
{
    static const std::string TEXT = ReadFile(LUDUS_RENDERER_SHADER_DIRECTORY, "scene_shader.luslh");
    return TEXT;
}

const std::string& GetMathHeader()
{
    static const std::string TEXT = ReadFile(LUDUS_MATH_SHADER_DIRECTORY, "math.luslh");
    return TEXT;
}

/// The SDK include that starts every test source.
constexpr std::string_view INCLUDE = "#include \"scene_shader.luslh\"\n";
/// A function whose parameters the test bodies use.
constexpr std::string_view PROLOGUE = R"(
float32 Shade(in SceneContext scene,
              in RayLaunch launch,
              inout RayQueryContext inoutQueries,
              in IncidentLightSample light,
              in LightSample legacyLight,
              in Ray ray)
{
)";
constexpr std::string_view EPILOGUE = "    return 0.0;\n}\n";

/// Check `main` beside the SDK headers, keeping every stage alive.
class VisibilityCheck final
{
public:
    explicit VisibilityCheck(const std::string& main,
                             const std::string& sceneHeader = GetSceneHeader(),
                             StyleSetting style = StyleSetting::Strict)
    {
        mSnapshot.AddFile("main.lusl", main);
        mSnapshot.AddFile("scene_shader.luslh", sceneHeader);
        mSnapshot.AddFile("math.luslh", GetMathHeader());
        REQUIRE(mSnapshot.Run() == Status::Ready);
        REQUIRE(Parse(mSnapshot.GetRequest(), mSnapshot.GetResult(), mTree) == Status::Ready);
        CheckOptions options;
        options.Style = style;
        mStatus = Check(mSnapshot.GetRequest(), mSnapshot.GetResult(), mTree, options, mModel);
    }

    [[nodiscard]] Status GetStatus() const
    {
        return mStatus;
    }

    [[nodiscard]] const SemanticModel& GetModel() const
    {
        return mModel;
    }

    [[nodiscard]] const PreprocessResult& GetPreprocessed() const
    {
        return mSnapshot.GetResult();
    }

    [[nodiscard]] usize CountWarnings() const
    {
        usize count = 0;
        for (const Diagnostic& diagnostic : mModel.Diagnostics)
        {
            count += diagnostic.Code == DiagnosticCode::SurfaceVisibilityOrigin ? 1 : 0;
        }
        return count;
    }

    [[nodiscard]] const Diagnostic& GetWarning(usize index) const
    {
        usize seen = 0;
        for (const Diagnostic& diagnostic : mModel.Diagnostics)
        {
            if (diagnostic.Code == DiagnosticCode::SurfaceVisibilityOrigin && seen++ == index)
            {
                return diagnostic;
            }
        }
        FAIL("no such warning");
        return mModel.Diagnostics[0];
    }

    /// The `main.lusl` text a warning's span covers.
    [[nodiscard]] std::string_view GetSpanText(const Diagnostic& diagnostic, const std::string& main) const
    {
        return std::string_view(main).substr(diagnostic.Location.ByteOffset, diagnostic.SpanBytes);
    }

    [[nodiscard]] std::string Describe() const
    {
        std::string text;
        for (const Diagnostic& diagnostic : mModel.Diagnostics)
        {
            text += GetDiagnosticCodeName(diagnostic.Code);
            text += " at ";
            text += std::to_string(diagnostic.Location.Line);
            text += ": ";
            text += diagnostic.Message.GetView();
            text += '\n';
        }
        return text;
    }

private:
    Snapshot mSnapshot;
    SyntaxTree mTree;
    SemanticModel mModel;
    Status mStatus = Status::InvalidRequest;
};

std::string MakeSource(std::string_view body, std::string_view before = {})
{
    std::string text(INCLUDE);
    text += before;
    text += PROLOGUE;
    text += body;
    text += EPILOGUE;
    return text;
}

/// A body that loads the visibility-buffer hit and then runs `test`, after the `before` declarations.
std::string WithLoadedHit(std::string_view test, std::string_view before = {})
{
    std::string body =
        "    SurfaceHit hit = void;\n"
        "    if (LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit) != SceneQuery::Surface)\n"
        "    {\n"
        "        return 0.0;\n"
        "    }\n";
    body += test;
    return MakeSource(body, before);
}

void RequireWarned(std::string_view test, std::string_view hitName = "hit")
{
    const std::string source = WithLoadedHit(test);
    const VisibilityCheck check(source);
    INFO(test);
    INFO(check.Describe());
    REQUIRE(check.GetStatus() == Status::Ready);
    REQUIRE(check.CountWarnings() == 1);
    const Diagnostic& warning = check.GetWarning(0);
    CHECK(warning.Level == Severity::Warning);
    CHECK(warning.Message.GetView().find("'receiver = " + std::string(hitName) + "'") != std::string_view::npos);
    CHECK(check.GetSpanText(warning, source).ends_with(".PositionWorld") == true);
    CHECK(check.GetSpanText(warning, source).find(hitName) != std::string_view::npos);
}

void RequireSilent(const std::string& source)
{
    const VisibilityCheck check(source);
    INFO(source);
    INFO(check.Describe());
    REQUIRE(check.GetStatus() == Status::Ready);
    CHECK(check.CountWarnings() == 0);
}
} // namespace
// NOLINTEND(bugprone-easily-swappable-parameters)

TEST_CASE("Preprocess recognizes the SDK scene header by exact content", "[shader-language][visibility-origin]")
{
    Snapshot snapshot;
    snapshot.AddFile("main.lusl", "#include \"staged/scene_shader.luslh\"\n#include \"copy/scene_shader.luslh\"\n");
    snapshot.AddFile("staged/scene_shader.luslh", GetSceneHeader());
    snapshot.AddFile("staged/math.luslh", GetMathHeader());
    // One byte more than the SDK header: an edited copy is not the SDK's.
    std::string edited = GetSceneHeader();
    edited += '\n';
    snapshot.AddFile("copy/scene_shader.luslh", edited);
    snapshot.AddFile("copy/math.luslh", GetMathHeader());
    snapshot.AddFile("unread.luslh", GetSceneHeader());
    // Both copies declare the same names; the lookalike is rejected as a redefinition only by the
    // checker, so preprocessing alone is enough here.
    REQUIRE(snapshot.Run() == Status::Ready);
    const PreprocessResult& result = snapshot.GetResult();
    REQUIRE(result.SdkHeaders.GetSize() == 6);
    CHECK(result.SdkHeaders[0] == SdkHeader::None);
    CHECK(result.SdkHeaders[1] == SdkHeader::SceneShader);
    CHECK(result.SdkHeaders[2] == SdkHeader::None);
    CHECK(result.SdkHeaders[3] == SdkHeader::None);
    CHECK(result.SdkHeaders[4] == SdkHeader::None);
    // A file the root never includes is not read, so it is not identified.
    CHECK(result.SdkHeaders[5] == SdkHeader::None);
}

TEST_CASE("A raw surface position passed as a visibility origin warns", "[shader-language][visibility-origin]")
{
    SECTION("named arguments")
    {
        RequireWarned(
            "    TestVisibility(scene = scene, queries = inout inoutQueries, originWorld = hit.PositionWorld,\n"
            "                   light = light);\n");
    }
    SECTION("positional arguments")
    {
        RequireWarned("    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n");
    }
    SECTION("mixed arguments")
    {
        RequireWarned(
            "    TestVisibility(scene, inout inoutQueries, light = light, originWorld = hit.PositionWorld);\n");
    }
    SECTION("reordered named arguments")
    {
        RequireWarned(
            "    TestVisibility(light = light, originWorld = hit.PositionWorld, queries = inout inoutQueries,\n"
            "                   scene = scene);\n");
    }
    SECTION("the legacy light sample")
    {
        RequireWarned("    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, legacyLight);\n");
    }
    SECTION("parentheses")
    {
        RequireWarned("    TestVisibility(scene, inout inoutQueries, (hit.PositionWorld), light);\n");
        RequireWarned("    TestVisibility(scene, inout inoutQueries, ((hit)).PositionWorld, light);\n");
    }
    SECTION("a call nested in an expression")
    {
        RequireWarned("    float32 visible = TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light) ==\n"
                      "                              SceneQuery::Miss ? 1.0 : 0.0;\n");
    }
    SECTION("a whole copy, by declaration and by assignment")
    {
        RequireWarned("    SurfaceHit copy = hit;\n"
                      "    TestVisibility(scene, inout inoutQueries, copy.PositionWorld, light);\n",
                      "copy");
        RequireWarned("    SurfaceHit copy = 0;\n"
                      "    copy = (hit);\n"
                      "    TestVisibility(scene, inout inoutQueries, copy.PositionWorld, light);\n",
                      "copy");
    }
    SECTION("an intact hit after a branch that leaves it alone")
    {
        RequireWarned("    float32 scale = 1.0;\n"
                      "    if (light.HasSample == true)\n"
                      "    {\n"
                      "        scale = 2.0;\n"
                      "    }\n"
                      "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n");
    }
    SECTION("a loop that does not write the hit")
    {
        RequireWarned("    for (uint32 i = 0; i < 2; ++i)\n"
                      "    {\n"
                      "        TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"
                      "    }\n");
    }
}

TEST_CASE("Every engine hit producer and the closest-hit callback seed intact hits",
          "[shader-language][visibility-origin]")
{
    const std::string_view test = "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n";
    for (const std::string_view producer : {
             "TraceClosest(scene, inout inoutQueries, ray, out hit)",
             "TraceClosestExcludingTriangles(scene, inout inoutQueries, ray, uint32x2(0, 1), out hit)",
             "LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit)",
         })
    {
        std::string body = "    SurfaceHit hit = void;\n    SceneQuery status = ";
        body += producer;
        body += ";\n";
        body += test;
        const VisibilityCheck check(MakeSource(body));
        INFO(producer);
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        CHECK(check.CountWarnings() == 1);
    }
    {
        const VisibilityCheck check(MakeSource(
            std::string("    SurfaceHit hit = GetSurfaceHit(scene, 3, float32x2(0.25, 0.5));\n") + std::string(test)));
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        CHECK(check.CountWarnings() == 1);
    }
    SECTION("the closest-hit callback's hit")
    {
        const std::string callback = R"(#include "scene_shader.luslh"
struct Payload
{
    float32x3 Radiance;
};

void ShadeClosest(in SceneContext scene, in SurfaceHit hit, inout RayQueryContext inoutQueries, inout Payload inoutPayload)
{
    IncidentLightSample light = 0;
    if (TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light) == SceneQuery::Miss)
    {
        inoutPayload.Radiance = float32x3(1.0);
    }
}
)";
        const VisibilityCheck check(callback);
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        CHECK(check.CountWarnings() == 1);
        // A function the module calls is a helper, whatever its signature: its hit may be edited.
        std::string called = callback;
        called += R"(
void CallShade(in SceneContext scene, in SurfaceHit hit, inout RayQueryContext inoutQueries)
{
    Payload payload = 0;
    ShadeClosest(scene, hit, inout inoutQueries, inout payload);
}
)";
        RequireSilent(called);
    }
}

TEST_CASE("Anything but an intact engine hit's member stays silent", "[shader-language][visibility-origin]")
{
    SECTION("the receiver and exclusion overloads")
    {
        RequireSilent(WithLoadedHit("    TestVisibility(scene, inout inoutQueries, hit, light);\n"));
        RequireSilent(WithLoadedHit("    TestVisibility(scene = scene, queries = inout inoutQueries, receiver = hit,\n"
                                    "                   light = light);\n"));
        RequireSilent(
            WithLoadedHit("    TestVisibilityExcludingTriangles(scene, inout inoutQueries, hit.PositionWorld,\n"
                          "                                     light, uint32x2(hit.TriangleIndex, 0));\n"));
    }
    SECTION("vector aliases, computations, offsets and free points")
    {
        RequireSilent(WithLoadedHit("    float32x3 originWorld = hit.PositionWorld;\n"
                                    "    TestVisibility(scene, inout inoutQueries, originWorld, light);\n"));
        RequireSilent(WithLoadedHit(
            "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld + hit.GeometricNormalWorld,\n"
            "                   light);\n"));
        RequireSilent(WithLoadedHit(
            "    TestVisibility(scene, inout inoutQueries,\n"
            "                   OffsetPositionWorld(hit.PositionWorld, 0, hit.GeometricNormalWorld), light);\n"));
        RequireSilent(
            WithLoadedHit("    TestVisibility(scene, inout inoutQueries, float32x3(0.0, 1.0, 0.0), light);\n"));
        RequireSilent(WithLoadedHit("    TestVisibility(scene, inout inoutQueries, hit.PositionWorld.xyz, light);\n"));
    }
    SECTION("sample, volume and edge positions")
    {
        RequireSilent(WithLoadedHit("    TestVisibility(scene, inout inoutQueries, light.PositionWorld, light);\n"));
        RequireSilent(MakeSource("    EdgePoint edge = 0;\n"
                                 "    TestVisibility(scene, inout inoutQueries, edge.PositionWorld, light);\n",
                                 "struct EdgePoint\n{\n    float32x3 PositionWorld;\n};\n"));
    }
    SECTION("an arbitrary helper parameter")
    {
        RequireSilent(R"(#include "scene_shader.luslh"
float32 Shadow(in SceneContext scene, in SurfaceHit hit, inout RayQueryContext inoutQueries, in IncidentLightSample light)
{
    return TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light) == SceneQuery::Miss ? 1.0 : 0.0;
}
)");
    }
    SECTION("a user overload")
    {
        RequireSilent(MakeSource("    TestVisibility(hit = GetSurfaceHit(scene, 0, float32x2(0.0)));\n",
                                 "void TestVisibility(in SurfaceHit hit)\n{\n}\n"));
        RequireSilent(MakeSource("    SurfaceHit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\n"
                                 "    TestUserVisibility(scene, hit.PositionWorld);\n",
                                 "void TestUserVisibility(in SceneContext scene, in float32x3 originWorld)\n{\n}\n"));
    }
    SECTION("a lookalike scene header")
    {
        std::string lookalike = GetSceneHeader();
        lookalike += "// A project copy of the SDK header.\n";
        const VisibilityCheck original(
            MakeSource("    SurfaceHit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\n"
                       "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"));
        REQUIRE(original.GetStatus() == Status::Ready);
        CHECK(original.CountWarnings() == 1);
        const VisibilityCheck copied(
            MakeSource("    SurfaceHit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\n"
                       "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"),
            lookalike);
        REQUIRE(copied.GetStatus() == Status::Ready);
        CHECK(copied.CountWarnings() == 0);
    }
}

TEST_CASE("Writes, writable calls and uncertain flow invalidate an intact hit", "[shader-language][visibility-origin]")
{
    const std::string_view test = "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n";
    const auto requireSilentAfter = [&test](std::string_view before, std::string_view declarations = {}) {
        std::string body(before);
        body += test;
        RequireSilent(WithLoadedHit(body, declarations));
    };
    SECTION("partial writes")
    {
        requireSilentAfter("    hit.PositionWorld = hit.PositionWorld + hit.GeometricNormalWorld;\n");
        requireSilentAfter("    hit.DistanceWorld = 0.0;\n");
        requireSilentAfter("    hit.PositionWorld.x += 1.0;\n");
    }
    SECTION("unknown assignments")
    {
        requireSilentAfter("    hit = 0;\n");
        requireSilentAfter("    SurfaceHit other = 0;\n    hit = other;\n");
    }
    SECTION("writable calls other than producers")
    {
        requireSilentAfter("    Nudge(inout hit);\n", "void Nudge(inout SurfaceHit inoutHit)\n{\n}\n");
        requireSilentAfter("    Replace(out hit);\n", "void Replace(out SurfaceHit outHit)\n{\n    outHit = 0;\n}\n");
        requireSilentAfter("    Nudge(inout hit.PositionWorld);\n",
                           "void Nudge(inout float32x3 inoutPositionWorld)\n{\n}\n");
    }
    SECTION("producers that may not run")
    {
        RequireSilent(MakeSource("    SurfaceHit hit = 0;\n"
                                 "    if (light.HasSample == true)\n"
                                 "    {\n"
                                 "        LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit);\n"
                                 "    }\n"
                                 "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"));
        RequireSilent(MakeSource(
            "    SurfaceHit hit = 0;\n"
            "    bool isSurface = light.HasSample == true &&\n"
            "        LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit) == SceneQuery::Surface;\n"
            "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"));
    }
    SECTION("loop-carried writes")
    {
        requireSilentAfter("    for (uint32 i = 0; i < 2; ++i)\n"
                           "    {\n"
                           "        TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"
                           "        hit.DistanceWorld = 1.0;\n"
                           "    }\n");
        requireSilentAfter("    uint32 i = 0;\n"
                           "    while (i < 2)\n"
                           "    {\n"
                           "        hit = 0;\n"
                           "        i++;\n"
                           "    }\n");
        requireSilentAfter("    switch (launch.SampleIndex)\n"
                           "    {\n"
                           "        case 0:\n"
                           "            hit = 0;\n"
                           "            break;\n"
                           "        default:\n"
                           "            break;\n"
                           "    }\n");
    }
    SECTION("an argument that writes the hit before the call")
    {
        RequireSilent(WithLoadedHit("    TestVisibility(scene, inout inoutQueries, hit.PositionWorld,\n"
                                    "                   Relight(out hit, light));\n",
                                    "IncidentLightSample Relight(out SurfaceHit outHit, in IncidentLightSample light)\n"
                                    "{\n    outHit = 0;\n    return light;\n}\n"));
    }
    SECTION("a producer inside the loop seeds the loop body")
    {
        const VisibilityCheck check(
            MakeSource("    SurfaceHit hit = void;\n"
                       "    for (uint32 i = 0; i < 2; ++i)\n"
                       "    {\n"
                       "        TraceClosest(scene, inout inoutQueries, ray, out hit);\n"
                       "        TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"
                       "    }\n"));
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        CHECK(check.CountWarnings() == 1);
    }
    SECTION("both branches produce the hit")
    {
        const VisibilityCheck check(
            MakeSource("    SurfaceHit hit = void;\n"
                       "    if (light.HasSample == true)\n"
                       "    {\n"
                       "        TraceClosest(scene, inout inoutQueries, ray, out hit);\n"
                       "    }\n"
                       "    else\n"
                       "    {\n"
                       "        LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit);\n"
                       "    }\n"
                       "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n"));
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        CHECK(check.CountWarnings() == 1);
    }
}

TEST_CASE("The warning keeps every style setting's outcome, through macros and lowering",
          "[shader-language][visibility-origin]")
{
    const std::string source = MakeSource("    Hit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\n"
                                          "    TestVisibility(scene, inout inoutQueries, ORIGIN, light);\n",
                                          "#define Hit SurfaceHit\n#define ORIGIN hit.PositionWorld\n");
    for (const StyleSetting style : {StyleSetting::Strict, StyleSetting::Warn, StyleSetting::Off})
    {
        const VisibilityCheck check(source, GetSceneHeader(), style);
        INFO(check.Describe());
        REQUIRE(check.GetStatus() == Status::Ready);
        REQUIRE(check.CountWarnings() == 1);
        const Diagnostic& warning = check.GetWarning(0);
        // Spelled in the macro body, used on the call's line.
        CHECK(warning.Location.Line == 3);
        CHECK(warning.ExpansionLocation.IsValid() == true);
        CHECK(warning.ExpansionLocation.Line == 13);
        CHECK(warning.SpanBytes == std::string_view("hit.PositionWorld").size());
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): both texts are named at each call.
    const auto lower = [](const std::string& main, const std::string& sceneHeader, LoweringResult& outResult) {
        Snapshot snapshot;
        snapshot.AddFile("main.lusl", main);
        snapshot.AddFile("scene_shader.luslh", sceneHeader);
        snapshot.AddFile("math.luslh", GetMathHeader());
        // Lowering resolves the files the math declarations name.
        snapshot.AddFile("math.slang", ReadFile(LUDUS_MATH_SHADER_DIRECTORY, "math.slang"));
        snapshot.AddFile("complex.slang", ReadFile(LUDUS_MATH_SHADER_DIRECTORY, "complex.slang"));
        snapshot.AddFile("double_float.slang", ReadFile(LUDUS_MATH_SHADER_DIRECTORY, "double_float.slang"));
        REQUIRE(snapshot.Run() == Status::Ready);
        const Status outcome = LowerToSlang(snapshot.GetRequest(), LoweringOptions{}, outResult);
        std::string diagnostics;
        for (const Diagnostic& diagnostic : outResult.Diagnostics)
        {
            diagnostics += GetDiagnosticCodeName(diagnostic.Code);
            diagnostics += ": ";
            diagnostics += diagnostic.Message.GetView();
            diagnostics += '\n';
        }
        INFO(diagnostics);
        REQUIRE(outcome == Status::Ready);
    };
    LoweringResult warned;
    lower(source, GetSceneHeader(), warned);
    std::string lookalike = GetSceneHeader();
    lookalike += "// A project copy of the SDK header.\n";
    LoweringResult silent;
    lower(source, lookalike, silent);
    usize warnings = 0;
    for (const Diagnostic& diagnostic : warned.Diagnostics)
    {
        warnings += diagnostic.Code == DiagnosticCode::SurfaceVisibilityOrigin ? 1 : 0;
    }
    CHECK(warnings == 1);
    CHECK(silent.Diagnostics.IsEmpty() == true);
    // The advisory changes nothing a build publishes.
    CHECK(std::string_view(warned.Text.GetData(), warned.Text.GetSize()) ==
          std::string_view(silent.Text.GetData(), silent.Text.GetSize()));
    CHECK(warned.Bindings.GetSize() == silent.Bindings.GetSize());
    CHECK(warned.SourceMap.GetSize() == silent.SourceMap.GetSize());
}

TEST_CASE("Many findings stay bounded and never displace errors", "[shader-language][visibility-origin]")
{
    constexpr usize CALL_COUNT = 300;
    std::string body = "    SurfaceHit hit = GetSurfaceHit(scene, 0, float32x2(0.0));\n";
    for (usize i = 0; i < CALL_COUNT; ++i)
    {
        body += "    TestVisibility(scene, inout inoutQueries, hit.PositionWorld, light);\n";
    }
    SECTION("warnings only")
    {
        const VisibilityCheck check(MakeSource(body));
        REQUIRE(check.GetStatus() == Status::Ready);
        const usize retained = check.CountWarnings();
        CHECK(retained > 0);
        CHECK(retained + 64 <= MAX_DIAGNOSTICS);
        CHECK(check.GetModel().DroppedDiagnosticCount == CALL_COUNT - retained);
    }
    SECTION("with style errors")
    {
        // A strict naming error is reported before the advisory runs, and stays retained.
        const VisibilityCheck check(MakeSource(body + "    float32 Badly = 0.0;\n"));
        REQUIRE(check.GetStatus() == Status::Failed);
        bool hasError = false;
        for (const Diagnostic& diagnostic : check.GetModel().Diagnostics)
        {
            hasError =
                hasError || (diagnostic.Code == DiagnosticCode::NamingStyle && diagnostic.Level == Severity::Error);
        }
        CHECK(hasError == true);
        CHECK(check.CountWarnings() > 0);
    }
}
