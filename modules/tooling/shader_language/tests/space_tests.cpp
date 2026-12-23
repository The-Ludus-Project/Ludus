#include "checker_test_support.hpp"
#include "preprocessor_test_support.hpp"

#include <ludus/tooling/shader_language/pipeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
namespace language = ludus::tooling::shader_language;
using language::DiagnosticCode;
using language::Status;
using language::SyntaxKind;
using language::test::CheckedSource;

/// Spaces, a camera and helpers shared by the tests.
constexpr std::string_view PRELUDE = R"(space Object;
space World;
space View;
space Clip;
space Pixel;
static const uint32 COLUMN_COUNT = 2;
struct Camera
{
    float32x4x4<World, View> WorldToView;
    float32x4x4<View, Clip> ViewToClip;
};
ConstantBuffer<Camera> camera;
struct Surface
{
    float32x3<World> NormalWorld;
    float32 Roughness;
};
float32 Shade(in float32x3<World> normalWorld, in float32x3<World> lightWorld)
{
    return dot(normalWorld, lightWorld);
}
)";

/// A function with `body` that may use the parameters below.
[[nodiscard]] std::string MakeFunction(std::string_view body)
{
    return std::string(PRELUDE) +
           "float32x4<Clip> Project(in float32x4x4<Object, World> objectToWorld, in float32x3<Object> positionObject, "
           "in float32x3<World> normalWorld, in float32x3<View> normalView, in float32x3 direction)\n{\n" +
           std::string(body) + "\n}\n";
}

void RequireValid(std::string_view body)
{
    const CheckedSource checked(MakeFunction(body));
    INFO(body << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Ready);
}

void RequireMismatch(std::string_view body)
{
    const CheckedSource checked(MakeFunction(body));
    INFO(body << "\n" << checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Failed);
    CHECK(checked.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 1);
}

[[nodiscard]] std::string GetMessage(const CheckedSource& checked, DiagnosticCode code)
{
    const language::Diagnostic* diagnosticOrNull = checked.FindDiagnosticOrNull(code);
    REQUIRE(diagnosticOrNull != nullptr);
    return std::string(diagnosticOrNull->Message.GetView());
}

bool Contains(const std::string& text, std::string_view part)
{
    return text.find(part) != std::string::npos;
}
} // namespace

TEST_CASE("LUSL parses space declarations as a contextual keyword", "[shader-language][spaces]")
{
    const CheckedSource checked("space World;\nfloat32 Count()\n{\n    float32 space = 1.0;\n    return space;\n}\n");
    INFO(checked.DescribeDiagnostics());
    CHECK(checked.GetStatus() == Status::Ready);
    const language::SyntaxTree& tree = checked.GetTree();
    const ludus::foundation::uint32 first = tree.Nodes[0].FirstChild;
    REQUIRE(first != language::NO_NODE);
    CHECK(tree.Nodes[first].Kind == SyntaxKind::SpaceDeclaration);
    CHECK(checked.GetModel().Symbols[checked.GetModel().NodeSymbols[first]].Kind == language::SymbolKind::Space);
}

TEST_CASE("LUSL values carry the spaces their types name", "[shader-language][spaces]")
{
    // Matrices map vectors and compose; untagged values adopt the space of their context.
    RequireValid("    float32x4x4<World, Clip> worldToClip = camera.ViewToClip * camera.WorldToView;\n"
                 "    float32x4<World> positionWorld = objectToWorld * float32x4(positionObject, 1.0);\n"
                 "    float32x3<World> lightWorld = normalize(float32x3(0.0, 1.0, 0.0));\n"
                 "    float32x3<World> tangentWorld = cross(normalWorld, direction) * 2.0 + positionWorld.xyz;\n"
                 "    float32 light = Shade(normalWorld, lightWorld) + Shade(direction, tangentWorld);\n"
                 "    Surface surface = { .NormalWorld = normalWorld, .Roughness = light };\n"
                 "    float32x4x4<Clip, World> clipToWorld = transpose(worldToClip);\n"
                 "    return worldToClip * positionWorld + float32x4(surface.Roughness);");
}

TEST_CASE("LUSL rejects values of different spaces meeting", "[shader-language][spaces]")
{
    RequireMismatch("    float32x4<World> positionWorld = objectToWorld * float32x4(positionObject, 1.0);\n"
                    "    float32x4<Clip> positionClip = camera.WorldToView * positionWorld;\n    return positionClip;");
    RequireMismatch("    float32 light = Shade(normalView, normalWorld);\n    return float32x4(light);");
    RequireMismatch("    float32x3 sum = normalWorld + normalView;\n    return float32x4(sum, 1.0);");
    RequireMismatch("    float32 cosine = dot(normalWorld, normalView);\n    return float32x4(cosine);");
    RequireMismatch("    bool isSame = all(normalWorld == normalView);\n"
                    "    return float32x4(0.0);");
    RequireMismatch("    float32x3 chosen = normalWorld.x > 0.5 ? normalWorld : normalView;\n"
                    "    return float32x4(chosen, 1.0);");
    RequireMismatch(
        "    Surface surface = { .NormalWorld = normalView, .Roughness = 0.5 };\n    return float32x4(0.0);");
    RequireMismatch("    float32x3<World> target = normalWorld;\n    target = normalView;\n    return float32x4(0.0);");
    RequireMismatch("    return float32x4(normalView, 1.0);");
    // A composed matrix reports its mismatch once.
    RequireMismatch(
        "    float32x4x4<Object, Clip> chain = camera.ViewToClip * objectToWorld;\n    return float32x4(0.0);");
}

TEST_CASE("LUSL coordinates survive component access, construction and numeric conversion", "[shader-language][spaces]")
{
    RequireValid(R"(    const float32<World> sensorXWorld = normalWorld.x;
    float32<World> offsetWorld = abs(sensorXWorld - normalWorld[1]);
    uint32<Pixel> columnPixel = 1;
    uint32x2<Pixel> positionPixel = uint32x2(columnPixel, 0);
    int32x2<Pixel> deltaPixel = int32x2(positionPixel.yx) - int32x2(1);
    float32<Pixel> samplePixel = float32(deltaPixel[0]) + 0.5;
    float32x2<Pixel> centerPixel = float32x2(samplePixel, float32(positionPixel.y));
    return float32x4(0.0);)");
    RequireMismatch("    uint32x2<Pixel> positionPixel = 0;\n    uint32<World> rowWorld = 0;\n"
                    "    positionPixel.y += rowWorld;\n    return float32x4(0.0);");
    RequireMismatch("    int32x2<Pixel> positionPixel = 0;\n    int32x2<View> otherView = 0;\n"
                    "    int32x2 sum = positionPixel + otherView;\n    return float32x4(0.0);");
    RequireMismatch("    float32<View> xView = normalWorld.x;\n    return float32x4(0.0);");
    RequireMismatch("    float32<View> yView = normalWorld[1];\n    return float32x4(0.0);");
    RequireMismatch("    float32x2 pair = float32x2(normalWorld.x, normalView.y);\n    return float32x4(0.0);");
    RequireMismatch("    float32x4 full = float32x4(normalWorld, normalView.x);\n    return float32x4(0.0);");
    RequireMismatch("    return float32x4(normalWorld.x);");
    RequireMismatch("    uint32x2<Pixel> positionPixel = 0;\n    int32x2<View> otherView = int32x2(positionPixel);\n"
                    "    return float32x4(0.0);");
    RequireMismatch("    int32x2<Pixel> positionPixel = 0;\n    positionPixel.x = int32(normalView.x);\n"
                    "    return float32x4(0.0);");
    RequireMismatch(
        "    uint32<Pixel> columnsPixel[COLUMN_COUNT] = 0;\n    float32<World> xWorld = float32(columnsPixel[0]);\n"
        "    return float32x4(0.0);");
}

TEST_CASE("LUSL measures lengths in their space and cancels same-space scalar ratios", "[shader-language][spaces]")
{
    // Use the ratio directly. An untagged local would hide a wrongly propagated World tag.
    RequireValid(R"(    float32<World> spanWorld = length(normalWorld);
    float32<World> offsetWorld = distance(normalWorld, direction);
    float32<Pixel> widthPixel = 2.0;
    float32<Pixel> xPixel = widthPixel * (offsetWorld / spanWorld);
    float32<Pixel> yPixel = widthPixel * (normalWorld.x / normalWorld.y);
    float32<Pixel> weightPixel = widthPixel * dot(normalWorld, normalWorld);
    float32<Pixel> endPixel = lerp(xPixel, yPixel, smoothstep(0.0, spanWorld, offsetWorld));
    return float32x4(0.0);)");
    RequireMismatch("    float32<View> dView = length(normalWorld);\n    return float32x4(0.0);");
    RequireMismatch("    float32<View> dView = distance(direction, normalWorld);\n    return float32x4(0.0);");
    RequireMismatch("    float32 ratio = length(normalWorld) / length(normalView);\n    return float32x4(0.0);");
    RequireMismatch("    float32<View> dView = normalWorld.x / 2.0;\n    return float32x4(0.0);");
    RequireMismatch("    float32<View> dView = 2.0 * abs(-normalWorld.x);\n    return float32x4(0.0);");
    RequireMismatch("    float32x3 scaled = normalWorld * normalView.x;\n    return float32x4(0.0);");
    RequireMismatch("    bool isNear = normalWorld.x < normalView.y;\n    return float32x4(0.0);");
    RequireMismatch("    float32 d = max(normalWorld.x, normalView.y);\n    return float32x4(0.0);");
    RequireMismatch("    float32 d = true ? normalWorld.x : normalView.y;\n    return float32x4(0.0);");
}

TEST_CASE("LUSL checks signed and unsigned pixel coordinates at function boundaries", "[shader-language][spaces]")
{
    const std::string source = R"(space Pixel;
space Tile;
int32<Pixel> Column(in uint32x2<Pixel> positionPixel)
{
    return int32(positionPixel.x);
}
int32<Tile> Read(in uint32x2<Tile> positionTile)
{
    return Column(positionTile);
}
)";
    const CheckedSource checked(source);
    INFO(checked.DescribeDiagnostics());
    CHECK(checked.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 2);
    const std::string message = GetMessage(checked, DiagnosticCode::SpaceMismatch);
    CHECK(Contains(message, "parameter 'positionPixel' is in Pixel, but this value is in Tile") == true);
    CHECK(Contains(message, "Use a value expressed in Pixel") == true);
}

TEST_CASE("LUSL checks space tags in constants and default values", "[shader-language][spaces]")
{
    const CheckedSource checked(R"(space Pixel;
space Tile;
static const uint32<Pixel> WIDTH_PIXEL = 2;
static const uint32<Tile> WIDTH_TILE = WIDTH_PIXEL;
struct Grid
{
    uint32<Tile> SizeTile = WIDTH_PIXEL;
};
uint32 Read(in uint32<Tile> countTile = WIDTH_PIXEL)
{
    return countTile;
}
)");
    INFO(checked.DescribeDiagnostics());
    CHECK(checked.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 3);
}

TEST_CASE("LUSL keeps resource element spaces separate from addresses and dimensions", "[shader-language][spaces]")
{
    const std::string resources = R"(space Pixel;
space Tile;
StructuredBuffer<uint32<Pixel>> columns;
Texture2D<float32x2<Tile>> offsets;
)";
    const CheckedSource valid(resources + R"(uint32<Pixel> Read(in uint32<Tile> indexTile)
{
    uint32<Tile> countTile = columns.GetDimensions();
    return columns[indexTile % countTile];
}
)");
    INFO(valid.DescribeDiagnostics());
    CHECK(valid.GetStatus() == Status::Ready);
    const CheckedSource invalid(resources + R"(uint32<Tile> Read()
{
    float32<Pixel> offsetPixel = offsets.Load(int32x3(0)).x;
    return (columns)[0];
}
)");
    INFO(invalid.DescribeDiagnostics());
    CHECK(invalid.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 2);
}

TEST_CASE("LUSL admits every numeric coordinate width", "[shader-language][spaces]")
{
    RequireValid(R"(    float16<Pixel> halfPixel = 0;
    float64<Pixel> widePixel = 0;
    int16<Pixel> leftPixel = 0;
    int64<Pixel> rightPixel = 0;
    uint16<Pixel> rowPixel = 0;
    uint64<Pixel> indexPixel = 0;
    int16x3<Pixel> smallPixel = int16x3(leftPixel);
    int64x4<Pixel> largePixel = int64x4(rightPixel);
    uint16x3<Pixel> rowsPixel = uint16x3(rowPixel);
    uint64x4<Pixel> indicesPixel = uint64x4(indexPixel);
    return float32x4(0.0);)");
}

TEST_CASE("LUSL const locals keep the spaces of their declared types", "[shader-language][spaces]")
{
    RequireValid(
        "    const float32x3<World> lightWorld = normalize(normalWorld + float32x3(0.0, 1.0, 0.0));\n"
        "    const Surface surface = { .NormalWorld = normalWorld, .Roughness = Shade(normalWorld, lightWorld) };\n"
        "    const float32x4<World> positionWorld = objectToWorld * float32x4(positionObject, 1.0);\n"
        "    return camera.ViewToClip * (camera.WorldToView * positionWorld) + float32x4(surface.Roughness);");
    RequireMismatch("    const float32x3<World> lightWorld = normalView;\n    return float32x4(0.0);");
    RequireMismatch("    const Surface surface = { .NormalWorld = normalView, .Roughness = 0.5 };\n"
                    "    return float32x4(surface.Roughness);");
    RequireMismatch("    const float32x3<World> lightWorld = normalize(normalWorld);\n"
                    "    const float32 light = Shade(normalView, lightWorld);\n    return float32x4(light);");
}

TEST_CASE("LUSL const parameters keep the spaces of their declared types", "[shader-language][spaces]")
{
    const std::string shade = "float32 ShadeConst(const float32x3<World> normalWorld, const in float32x3<World> "
                              "lightWorld)\n{\n    return dot(normalWorld, lightWorld);\n}\n";
    const CheckedSource matched(std::string(PRELUDE) + shade +
                                "float32 Use(in float32x3<World> normalWorld)\n{\n"
                                "    return ShadeConst(normalWorld, normalWorld);\n}\n");
    INFO(matched.DescribeDiagnostics());
    CHECK(matched.GetStatus() == Status::Ready);
    const CheckedSource mismatched(std::string(PRELUDE) + shade +
                                   "float32 Use(in float32x3<World> normalWorld, in float32x3<View> normalView)\n{\n"
                                   "    return ShadeConst(normalView, normalWorld);\n}\n");
    CHECK(mismatched.GetStatus() == Status::Failed);
    CHECK(mismatched.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 1);
}

TEST_CASE("LUSL space errors name both spaces and the repair", "[shader-language][spaces]")
{
    const CheckedSource product(
        MakeFunction("    float32x4x4<World, Clip> worldToClip = camera.ViewToClip * camera.WorldToView;\n"
                     "    return worldToClip * float32x4(positionObject, 1.0);"));
    const std::string productMessage = GetMessage(product, DiagnosticCode::SpaceMismatch);
    INFO(productMessage);
    CHECK(Contains(productMessage, "'*' applies a matrix from World to Clip to a vector in Object") == true);
    CHECK(Contains(productMessage, "use a matrix from Object, or transform the operand to World first") == true);

    const CheckedSource argument(MakeFunction("    return float32x4(Shade(normalView, normalWorld));"));
    const std::string argumentMessage = GetMessage(argument, DiagnosticCode::SpaceMismatch);
    INFO(argumentMessage);
    CHECK(Contains(argumentMessage, "parameter 'normalWorld' is in World, but this value is in View") == true);
    CHECK(Contains(argumentMessage, "transform it with a matrix from View to World") == true);
}

TEST_CASE("LUSL rejects malformed spaces", "[shader-language][spaces]")
{
    const auto requireCode = [](std::string_view text, DiagnosticCode code) {
        const CheckedSource checked(std::string(PRELUDE) + std::string(text));
        INFO(text << "\n" << checked.DescribeDiagnostics());
        CHECK(checked.HasDiagnostic(code) == true);
    };
    requireCode("float32x3<Model> Lift(in float32x3 value)\n{\n    return value;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("float32x3<Surface> Lift(in float32x3 value)\n{\n    return value;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("float32x3<World, View> Lift(in float32x3 value)\n{\n    return value;\n}\n",
                DiagnosticCode::InvalidSpace);
    requireCode("float32x4x4<World> Lift(in float32x4x4 value)\n{\n    return value;\n}\n",
                DiagnosticCode::InvalidSpace);
    requireCode("uint32<Pixel, View> Read()\n{\n    return 0;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("int32x2<Unknown> Read()\n{\n    return 0;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("bool<World> Read()\n{\n    return true;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("boolx2<World> Read()\n{\n    return 0;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("uint32x2x2<World, View> Read()\n{\n    return 0;\n}\n", DiagnosticCode::InvalidSpace);
    requireCode("float32 Use()\n{\n    return World;\n}\n", DiagnosticCode::TypeMismatch);
    requireCode("space world;\n", DiagnosticCode::NamingStyle);
}

TEST_CASE("LUSL checks spaces in each specialization once", "[shader-language][spaces]")
{
    const CheckedSource checked(std::string(PRELUDE) + R"(interface Material
{
    static const uint32 LOBE_COUNT;
};
struct Plastic : Material
{
    static const uint32 LOBE_COUNT = 1;
};
struct CarPaint : Material
{
    static const uint32 LOBE_COUNT = 3;
};
concept Lobed<T> = (T : Material) && (T::LOBE_COUNT > 0);
template <typename T> requires Lobed<T> == true
float32 Layer(in T material, in float32x3<World> normalWorld, in float32x3<View> normalView)
{
    return dot(normalWorld, normalView) * float32(T::LOBE_COUNT);
}
float32 Combine(in float32x3<World> normalWorld, in float32x3<View> normalView)
{
    const Plastic plastic = 0;
    const CarPaint paint = 0;
    return Layer(plastic, normalWorld, normalView) + Layer(paint, normalWorld, normalView);
}
)");
    INFO(checked.DescribeDiagnostics());
    CHECK(checked.GetModel().Specializations.GetSize() == 2);
    CHECK(checked.CountDiagnostics(DiagnosticCode::SpaceMismatch) == 1);
}

TEST_CASE("LUSL lowering erases spaces", "[shader-language][spaces]")
{
    language::test::Snapshot snapshot;
    snapshot.AddFile("main.lusl",
                     "space World;\nfloat32x3<World> Lift(in float32x3<World> positionWorld)\n{\n"
                     "    return positionWorld;\n}\n");
    (void)snapshot.Run();
    language::LoweringResult result;
    const Status status = language::LowerToSlang(snapshot.GetRequest(), language::LoweringOptions{}, result);
    REQUIRE(status == Status::Ready);
    const std::string text(result.Text.GetData(), result.Text.GetSize());
    INFO(text);
    CHECK(Contains(text, "float3 Lift(float3 positionWorld)") == true);
    CHECK(Contains(text, "World>") == false);
    CHECK(Contains(text, "space") == false);
}

TEST_CASE("Numeric coordinate annotations emit the same Slang as untagged types", "[shader-language][spaces]")
{
    const auto lower = [](const std::string& source) {
        language::test::Snapshot snapshot;
        snapshot.AddFile("main.lusl", source);
        (void)snapshot.Run();
        language::LoweringResult result;
        REQUIRE(language::LowerToSlang(snapshot.GetRequest(), language::LoweringOptions{}, result) == Status::Ready);
        return std::string(result.Text.GetData(), result.Text.GetSize());
    };
    const std::string body = "\n{\n    return float32(positionPixel.x) + float32(deltaPixel.y);\n}\n";
    CHECK(lower("space Pixel;\nfloat32<Pixel> Offset(in uint32x2<Pixel> positionPixel, in int32x2<Pixel> deltaPixel)" +
                body) == lower("\nfloat32 Offset(in uint32x2 positionPixel, in int32x2 deltaPixel)" + body));
}
