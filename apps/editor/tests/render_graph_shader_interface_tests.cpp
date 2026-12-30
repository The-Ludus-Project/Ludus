#include "internal/render_graph_shader_edits.h"
#include "internal/render_graph_shader_interface.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedPointer>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QTextOption>
#include <QWidget>

using namespace ludus::editor;

namespace
{
QByteArray ReadFixture(const QString& profile)
{
    QFile file(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/%1/main.lushader.json.in").arg(profile));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll().replace("@RG2_TEST_PROFILES@", "[\"metal\",\"wgsl\"]");
}
} // namespace

TEST_CASE("Shader API describes the connected resource contract for either shader language", "[editor][shader-api]")
{
    QString extension = QStringLiteral(".slang");
    QString returnType = QStringLiteral("float3");
    QString parameter = QStringLiteral("BuildEdgesResources resources");
    SECTION("Slang") {}
    SECTION("LUSL")
    {
        extension = QStringLiteral(".lusl");
        returnType = QStringLiteral("float32x3");
        parameter.prepend(QStringLiteral("in "));
    }
    const QString file = QStringLiteral("edges") + extension;
    const QJsonObject program{{QStringLiteral("id"), QStringLiteral("Edges")},
                              {QStringLiteral("stage"), QStringLiteral("compute")},
                              {QStringLiteral("source"), file},
                              {QStringLiteral("function"), QStringLiteral("BuildEdges")},
                              {QStringLiteral("input"), QStringLiteral("RayLaunch")},
                              {QStringLiteral("output"), QStringLiteral("Radiance")}};
    const QByteArray manifest = QJsonDocument(QJsonObject{{QStringLiteral("programs"), QJsonArray{program}}}).toJson();
    const QJsonArray recordArrays{QJsonObject{{QStringLiteral("name"), QStringLiteral("Edges")},
                                              {QStringLiteral("element_type"), QStringLiteral("Edge")},
                                              {QStringLiteral("capacity"), 256}}};
    QJsonObject field{{QStringLiteral("name"), QStringLiteral("Edges")},
                      {QStringLiteral("type"), QStringLiteral("EdgesData")},
                      {QStringLiteral("writable"), false},
                      {QStringLiteral("record_arrays"), recordArrays}};
    const QJsonArray resources{QJsonObject{{QStringLiteral("program"), QStringLiteral("Edges")},
                                           {QStringLiteral("fields"), QJsonArray{field}}}};
    const QString text = DescribeShaderInterface(manifest, file, {}, resources);
    CHECK(text.contains(returnType + QStringLiteral(" BuildEdges(")) == true);
    CHECK(text.contains(parameter) == true);
    CHECK(text.contains(QStringLiteral("resources.Edges · EdgesData · read-only")) == true);
    CHECK(text.contains(QStringLiteral("Load(index)")) == true);
    CHECK(text.contains(QStringLiteral("Store(index, value)")) == false);
    CHECK(text.contains(QStringLiteral("Edge Edges[256] · LoadEdges(recordIndex, elementIndex)")) == true);
    CHECK(text.contains(QStringLiteral("StoreEdges(")) == false);
    CHECK(text.contains(QStringLiteral("GetActiveCount()")) == false);
    field.insert(QStringLiteral("external"), true);
    const QJsonArray externalResources{QJsonObject{{QStringLiteral("program"), QStringLiteral("Edges")},
                                                   {QStringLiteral("fields"), QJsonArray{field}}}};
    CHECK(DescribeShaderInterface(manifest, file, {}, externalResources)
              .contains(QStringLiteral("Bound loops with GetActiveCount()")) == true);
    field.remove(QStringLiteral("external"));
    field.insert(QStringLiteral("writable"), true);
    const QJsonArray writableResources{QJsonObject{{QStringLiteral("program"), QStringLiteral("Edges")},
                                                   {QStringLiteral("fields"), QJsonArray{field}}}};
    CHECK(DescribeShaderInterface(manifest, file, {}, writableResources)
              .contains(QStringLiteral("StoreEdges(recordIndex, elementIndex, element)")) == true);
}

TEST_CASE("Buffer access updates existing shader source without replacing its body", "[editor][shader-api]")
{
    QString error;
    const QString function = QStringLiteral("ShaderMain");
    SECTION("Slang keeps the positional shader body and can add named access")
    {
        const QByteArray source =
            "float3 ShaderMain(SceneContext scene, RayLaunch launch, inout RayQueryContext queries) {\n"
            "    return float3(GraphBuffer0[0].x);\n}\n";
        const QByteArray updated = AddShaderBufferParameter(source, function, false, error);
        CHECK(error.isEmpty() == true);
        CHECK(updated == QByteArrayLiteral(
                             "float3 ShaderMain(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, "
                             "ShaderMainResources resources) {\n    return float3(GraphBuffer0[0].x);\n}\n"));
        CHECK(AddShaderBufferParameter(updated, function, false, error) == updated);
    }
    SECTION("LUSL adds both edits and preserves comments and CRLF")
    {
        const QByteArray source = "// #include \"graph_resources.luslh\"\r\n"
                                  "float32x3 ShaderMain(in SceneContext scene, in RayLaunch launch,\r\n"
                                  "    inout RayQueryContext queries /* comment */) { return float32x3(0); }\r\n";
        const QByteArray updated = AddShaderBufferParameter(source, function, true, error);
        CHECK(error.isEmpty() == true);
        CHECK(updated.startsWith("#include \"graph_resources.luslh\"\r\n") == true);
        CHECK(updated.contains("queries, in ShaderMainResources resources /* comment */)") == true);
        CHECK(AddShaderBufferParameter(updated, function, true, error) == updated);
    }
    SECTION("An unrecognized signature needs a manual edit")
    {
        CHECK(AddShaderBufferParameter(QByteArrayLiteral("float3 ShaderMain(RayLaunch launch) {}"),
                                       function,
                                       false,
                                       error)
                  .isNull() == true);
        CHECK(error.contains(QStringLiteral("ShaderMainResources resources")) == true);
    }
}

TEST_CASE("Shared shader includes use the source-relative path and preserve header guards", "[editor][shader-api]")
{
    const QString target = QStringLiteral("main_shaders/common.luslh");
    const QString header = QStringLiteral("main_shaders/layout/edge.luslh");
    const QString relative = GetSharedShaderIncludePath(target, header);
    CHECK(relative == QStringLiteral("layout/edge.luslh"));
    CHECK(GetSharedShaderIncludePath(QStringLiteral("main_shaders/producer.slang"), header).isEmpty() == true);
    CHECK(GetSharedShaderIncludePath(QStringLiteral("main_shaders/producer.slang"), QStringLiteral("edge.slang"))
              .isEmpty() == true);
    const QByteArray source = QByteArrayLiteral("\xef\xbb\xbf#pragma once\r\nstruct Table {};\r\n");
    const QByteArray updated = InsertShaderInclude(source, relative);
    CHECK(updated ==
          QByteArrayLiteral("\xef\xbb\xbf#pragma once\r\n#include \"layout/edge.luslh\"\r\nstruct Table {};\r\n"));
    CHECK(InsertShaderInclude(updated, relative) == updated);
}

TEST_CASE("Ray callbacks expose their actual fields without scene-only APIs", "[editor][shader-api]")
{
    const QByteArray manifest = ReadFixture(QStringLiteral("raytracing"));
    const QString closest = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/closest.slang"));
    CHECK(closest.contains(QStringLiteral("float3 ShadeClosest(RayHit input);")) == true);
    CHECK(closest.contains(QStringLiteral("struct RayHit\n{")) == true);
    CHECK(closest.contains(QStringLiteral("Ray IncomingRay;")) == true);
    CHECK(closest.contains(QStringLiteral("float3 NormalWorld;")) == true);
    CHECK(closest.contains(QStringLiteral("float2 Barycentric;")) == true);
    CHECK(closest.contains(QStringLiteral("float4 Color;")) == true);
    CHECK(closest.contains(QStringLiteral("float MinDistanceWorld;")) == true);
    CHECK(closest.contains(QStringLiteral("SceneContext")) == false);
    CHECK(closest.contains(QStringLiteral("EvaluateMaterial")) == false);
    const QString generate = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/generate.slang"));
    CHECK(generate.contains(QStringLiteral("Ray GenerateRay(RayLaunch input);")) == true);
    CHECK(generate.contains(QStringLiteral("uint2 ExtentPixel;")) == true);
    CHECK(generate.contains(QStringLiteral("SampleIndex")) == false);
    const QString miss = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/miss.slang"));
    CHECK(miss.contains(QStringLiteral("float3 ShadeMiss(Ray input);")) == true);
    CHECK(miss.contains(QStringLiteral("RayHit")) == false);
}

TEST_CASE("Scene callback references include query functions and the current payload draft", "[editor][shader-api]")
{
    const QByteArray manifest = ReadFixture(QStringLiteral("scene_ray"));
    QMap<QString, QByteArray> sources;
    sources.insert(QStringLiteral("main_shaders/payload.slang"),
                   QByteArrayLiteral("struct ScenePayload\n{\n    float3 Radiance;\n    uint BounceCount;\n};"));
    const QString closest = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/closest.slang"), sources);
    CHECK(closest.contains(QStringLiteral("void ShadeClosest(")) == true);
    CHECK(closest.contains(QStringLiteral("SurfaceHit hit,")) == true);
    CHECK(closest.contains(QStringLiteral("inout RayQueryContext queries,")) == true);
    CHECK(closest.contains(QStringLiteral("inout ScenePayload payload);")) == true);
    CHECK(closest.contains(QStringLiteral("float3 GeometricNormalWorld;")) == true);
    CHECK(closest.contains(QStringLiteral("float2 TexcoordUv;")) == true);
    CHECK(closest.contains(QStringLiteral("uint BounceCount;")) == true);
    CHECK(closest.contains(QStringLiteral("MaterialSample EvaluateMaterial(SceneContext scene, SurfaceHit hit);")) ==
          true);
    CHECK(closest.contains(
              QStringLiteral("SceneQuery TraceClosest(SceneContext scene, inout RayQueryContext inoutQueries, "
                             "Ray ray, out SurfaceHit outHit);")) == true);
    CHECK(closest.contains(
              QStringLiteral("SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, "
                             "SurfaceHit receiver, LightSample light);")) == true);
    // A return type the formatter placed on its own line is listed beside the function name.
    CHECK(closest.contains(QStringLiteral("StandardBsdfTransportSample SampleDielectricTransport(")) == true);
    CHECK(closest.contains(QStringLiteral("enum class SceneQuery : uint")) == true);
    CHECK(closest.contains(QStringLiteral("    Surface = 1u,")) == true);
    CHECK(closest.contains(QStringLiteral("enum class SceneLightKind : uint")) == true);
    CHECK(closest.contains(QStringLiteral("SceneLightKind Kind;")) == true);
    CHECK(closest.contains(QStringLiteral("static const SceneQuery SCENE_QUERY_SURFACE = SceneQuery::Surface;")) ==
          true);
    CHECK(closest.contains(QStringLiteral("return result")) == false);
    CHECK(closest.contains(QStringLiteral("struct RayHit")) == false);
    sources[QStringLiteral("main_shaders/payload.slang")] =
        QByteArrayLiteral("struct ScenePayload { float Throughput; };");
    const QString updated = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/closest.slang"), sources);
    CHECK(updated.contains(QStringLiteral("float Throughput;")) == true);
    CHECK(updated.contains(QStringLiteral("BounceCount")) == false);
    CHECK(DescribeShaderInterface(manifest, QStringLiteral("main_shaders/closest.slang"))
              .contains(QStringLiteral("ScenePayload declaration unavailable: main_shaders/payload.slang")) == true);
    const QString generate = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/generate.slang"), sources);
    CHECK(generate.contains(QStringLiteral("float3 GenerateRay(")) == true);
    CHECK(generate.contains(QStringLiteral("uint SampleIndex;")) == true);
    CHECK(generate.contains(QStringLiteral("inout RayQueryContext queries);")) == true);
    const QString miss = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/miss.slang"), sources);
    CHECK(miss.contains(QStringLiteral("void ShadeMiss(")) == true);
    CHECK(miss.contains(QStringLiteral("Ray ray,")) == true);
}

TEST_CASE("Scene shader API exposes shared resampling functions and cell-reader contracts", "[editor][shader-api]")
{
    const QString reference =
        DescribeShaderInterface(ReadFixture(QStringLiteral("scene_ray")), QStringLiteral("main_shaders/closest.slang"));
    CHECK(reference.contains(QStringLiteral("TryComputePairwiseShiftedTarget")) == true);
    CHECK(reference.contains(QStringLiteral("TryComputePairwiseNeighborMis")) == true);
    CHECK(reference.contains(QStringLiteral("TryComputeStochasticMisWeight")) == true);
    CHECK(reference.contains(QStringLiteral("TryComputePairwiseContributionWeight")) == true);
    CHECK(reference.contains(QStringLiteral("interface IPairwiseCellReader")) == true);
    CHECK(reference.contains(QStringLiteral("SampleReuseCellNeighbor<T")) == true);
}

TEST_CASE("Scene shader API exposes the engine functions templates share", "[editor][shader-api]")
{
    const QString reference =
        DescribeShaderInterface(ReadFixture(QStringLiteral("scene_ray")), QStringLiteral("main_shaders/closest.slang"));
    CHECK(reference.contains(QStringLiteral("ComputeMultipleImportanceWeight")) == true);
    CHECK(reference.contains(QStringLiteral("ComputeMultipleImportancePowerWeight")) == true);
    CHECK(reference.contains(QStringLiteral("MakeMultipleImportanceRule")) == true);
    CHECK(reference.contains(QStringLiteral("MakeOrthonormalBasis")) == true);
    CHECK(reference.contains(QStringLiteral("float2 SampleUnitAperture(uint bladeCount, float2 unitSample)")) == true);
    CHECK(reference.contains(QStringLiteral("ComputeComplexExponential32")) == true);
    CHECK(reference.contains(QStringLiteral("DivideComplex64")) == true);
    CHECK(reference.contains(QStringLiteral("TraceAndStorePrimaryHit")) == true);
    CHECK(reference.contains(QStringLiteral("LoadPrimaryHitSurface")) == true);
    CHECK(reference.contains(QStringLiteral("struct PrimaryHitRecord")) == true);
    CHECK(reference.contains(QStringLiteral("IsSceneAnalyticLight")) == true);
    CHECK(reference.contains(QStringLiteral("ValidateSceneRadiance")) == true);
    CHECK(reference.contains(QStringLiteral("ComputeSceneLinearLuminance")) == true);
    CHECK(reference.contains(QStringLiteral("TryLoadPrimaryShadingPoint")) == true);
    CHECK(reference.contains(QStringLiteral("struct PrimaryShadingPoint")) == true);
    CHECK(reference.contains(QStringLiteral("TryMakeSceneEmitterChord")) == true);
    CHECK(reference.contains(QStringLiteral("struct EmitterLineProposal")) == true);
    CHECK(reference.contains(QStringLiteral("TryIntersectRayTriangle")) == true);
    // Scene query interface v2 (scene_query.slang).
    CHECK(reference.contains(QStringLiteral("TraceClosestInteraction")) == true);
    CHECK(reference.contains(QStringLiteral("struct SceneHitRecord")) == true);
    CHECK(reference.contains(QStringLiteral("DecodeSceneHitRecord")) == true);
    // Its analytic spheres and planes (scene_analytic.slang).
    CHECK(reference.contains(QStringLiteral("struct SceneAnalyticSurface")) == true);
    CHECK(reference.contains(QStringLiteral("GetAnalyticSurfaceCount")) == true);
    CHECK(reference.contains(QStringLiteral("EvaluateSceneField")) == true);
    CHECK(reference.contains(QStringLiteral("EvaluateInteractionLightAlongRay")) == true);
    // The environment's proposal density depends on the direction, and its description says how.
    CHECK(reference.contains(QStringLiteral(
              "float EvaluateIncidentEnvironmentPdfSolidAngle(SceneContext scene, float3 directionWorld)")) == true);
    CHECK(reference.contains(QStringLiteral("An HDR map's density is proportional to texel luminance")) == true);
    // Coherent single-wavelength connections for custom wave shading.
    CHECK(reference.contains(QStringLiteral("struct WaveConnectionField")) == true);
    CHECK(reference.contains(QStringLiteral("TryMakeUtdEdge")) == true);
    CHECK(reference.contains(QStringLiteral("AddUtdEdgeToWaveConnectionField")) == true);
    // Checked diffraction points on mesh edges (scene_edge_hit.slang).
    CHECK(reference.contains(QStringLiteral("struct EdgeHit")) == true);
    CHECK(reference.contains(QStringLiteral("MakeEdgeHit")) == true);
    CHECK(reference.contains(QStringLiteral("IsEdgeHitCurrent")) == true);
    // Visibility from and to such a point (scene_edge_visibility.slang).
    CHECK(reference.contains(QStringLiteral("TestVisibilityToEdge")) == true);
    CHECK(reference.contains(QStringLiteral("EdgeHit receiver, IncidentLightSample light")) == true);
    CHECK(reference.contains(QStringLiteral("EdgeHit receiver, LightSample light")) == true);
    CHECK(reference.contains(QStringLiteral("ScaleWaveWavelengthWorld")) == true);
    CHECK(reference.contains(QStringLiteral("ConvertSpectralRadiance")) == true);
}

TEST_CASE("Scene callback references display the pipeline payload without a project helper", "[editor][shader-api]")
{
    QJsonObject manifest = QJsonDocument::fromJson(ReadFixture(QStringLiteral("scene_ray"))).object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques.at(index).toObject();
        if (technique.contains(QStringLiteral("scene_interface")) == true)
        {
            QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
            interface.remove(QStringLiteral("payload"));
            technique.insert(QStringLiteral("scene_interface"), interface);
            techniques.replace(index, technique);
        }
    }
    manifest.insert(QStringLiteral("techniques"), techniques);
    const QString reference =
        DescribeShaderInterface(QJsonDocument(manifest).toJson(), QStringLiteral("main_shaders/closest.slang"));
    CHECK(reference.contains(QStringLiteral("Pipeline default payload")) == true);
    CHECK(reference.contains(QStringLiteral("struct ScenePayload")) == true);
    CHECK(reference.contains(QStringLiteral("float3 Radiance;")) == true);
    CHECK(reference.contains(QStringLiteral("declaration unavailable")) == false);
}

TEST_CASE("Shader API lookup searches immediately and keeps position across refreshes", "[editor][shader-api]")
{
    QWidget parent;
    QPlainTextEdit* text = new QPlainTextEdit(&parent);
    QWidget* page = CreateShaderInterfaceView(text, &parent);
    page->resize(500, 350);
    page->show();
    const QString declarations =
        DescribeShaderInterface(ReadFixture(QStringLiteral("scene_ray")), QStringLiteral("main_shaders/closest.slang"));
    UpdateShaderInterfaceView(*text, QStringLiteral("closest.slang"), declarations);
    QLineEdit* searchOrNull = page->findChild<QLineEdit*>(QStringLiteral("shaderApiSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("EvaluateMaterial"));
    CHECK(text->textCursor().selectedText() == QStringLiteral("EvaluateMaterial"));
    const ludus::foundation::int32 position = text->textCursor().position();
    const ludus::foundation::int32 scrollPosition = text->verticalScrollBar()->value();
    UpdateShaderInterfaceView(*text, QStringLiteral("closest.slang"), declarations);
    CHECK(text->textCursor().position() == position);
    CHECK(text->verticalScrollBar()->value() == scrollPosition);
    UpdateShaderInterfaceView(*text,
                              QStringLiteral("closest.slang"),
                              declarations + QStringLiteral("\n// changed payload"));
    CHECK(text->verticalScrollBar()->value() == scrollPosition);
    searchOrNull->setText(QStringLiteral("noSuchField"));
    CHECK(searchOrNull->toolTip() == QStringLiteral("No matching declaration."));
    searchOrNull->setText(QStringLiteral("PositionWorld"));
    QPushButton* nextOrNull = page->findChild<QPushButton*>(QStringLiteral("shaderApiFindNext"));
    REQUIRE(nextOrNull != nullptr);
    const ludus::foundation::int32 first = text->textCursor().position();
    nextOrNull->click();
    CHECK(text->textCursor().selectedText() == QStringLiteral("PositionWorld"));
    CHECK(text->textCursor().position() != first);
    // The narrow side panel wraps declarations at its edge, breaking long words anywhere.
    CHECK(text->lineWrapMode() == QPlainTextEdit::WidgetWidth);
    CHECK(text->wordWrapMode() == QTextOption::WrapAtWordBoundaryOrAnywhere);
    UpdateShaderInterfaceView(*text, QStringLiteral("miss.slang"), QStringLiteral("float3 ShadeMiss(Ray input);"));
    CHECK(text->verticalScrollBar()->value() == 0);
    const QString capture = qEnvironmentVariable("LUDUS_SHADER_API_CAPTURE");
    if (capture.isEmpty() == false)
    {
        searchOrNull->clear();
        page->resize(520, 650);
        UpdateShaderInterfaceView(*text,
                                  QStringLiteral("closest.slang"),
                                  DescribeShaderInterface(ReadFixture(QStringLiteral("raytracing")),
                                                          QStringLiteral("main_shaders/closest.slang")));
        QApplication::processEvents();
        REQUIRE(page->grab().save(capture) == true);
    }
}

TEST_CASE("Visibility ray references expose depth reconstruction and the codec", "[editor][shader-api]")
{
    const QByteArray manifest = ReadFixture(QStringLiteral("visibility"));
    const QString generate = DescribeShaderInterface(manifest, QStringLiteral("main_shaders/generate.slang"));
    CHECK(generate.contains(QStringLiteral("SceneQuery LoadVisibilitySurface(")) == true);
    CHECK(generate.contains(QStringLiteral("SceneQuery LoadVisibilityInteraction(")) == true);
    CHECK(generate.contains(QStringLiteral("SceneQuery ResolveHybridPrimaryInteraction(")) == true);
    CHECK(generate.contains(QStringLiteral("PrimaryVisibilityRoute")) == true);
    CHECK(generate.contains(QStringLiteral("PrimarySensorContract")) == true);
    CHECK(generate.contains(QStringLiteral("SelectPrimaryVisibilityRoute")) == true);
    CHECK(generate.contains(QStringLiteral("CanUseVisibilityPrimary")) == true);
    CHECK(generate.contains(QStringLiteral("float4 EncodeVisibility(")) == true);
    CHECK(generate.contains(QStringLiteral("float4x4 CameraClipToWorld;")) == true);
    CHECK(generate.contains(QStringLiteral("Ray SpawnSurfaceRay(")) == true);
}

TEST_CASE("Shader API normalises hanging indentation and wraps cleanly at narrow widths", "[editor][shader-api]")
{
    const QString declarations = DescribeShaderInterface(ReadFixture(QStringLiteral("scene_ray")),
                                                         QStringLiteral("main_shaders/generate.slang"));
    REQUIRE(declarations.isEmpty() == false);

    // Multi-line function signatures and constants must not carry clang-format hanging indentation
    // (15–60 leading spaces), which pushes tokens against the right edge of the narrow side panel.
    constexpr ludus::foundation::int32 MAX_EXPECTED_INDENT = 4;
    const QStringList lines = declarations.split(QLatin1Char('\n'));
    for (const QString& line : lines)
    {
        ludus::foundation::int32 leadingSpaces = 0;
        while (leadingSpaces < line.size() && line.at(leadingSpaces) == QLatin1Char(' '))
        {
            ++leadingSpaces;
        }
        INFO(line.toStdString());
        CHECK(leadingSpaces <= MAX_EXPECTED_INDENT);
    }

    // The 7-parameter SampleLight overload and multi-line constants collapse to clean single-line
    // declarations consistent with the 4-parameter overloads.
    CHECK(declarations.contains(
              QStringLiteral("SceneLightSample SampleLight(SceneContext scene, SurfaceHit shadingHit, "
                             "RayLaunch launch, uint selectionDimension, uint incidentDimension, "
                             "LightSelectionPolicy policy, inout RayQueryContext inoutQueries);")) == true);
    CHECK(declarations.contains(QStringLiteral("static const float3x3 SPECTRUM_XYZ_TO_LINEAR_SRGB = float3x3(")) ==
          true);

    // Verify rendering inside a narrow side panel produces no horizontal overflow or clipped lines.
    QPlainTextEdit* text = new QPlainTextEdit;
    QScopedPointer<QWidget> page(CreateShaderInterfaceView(text, nullptr));
    REQUIRE(page != nullptr);
    constexpr ludus::foundation::int32 NARROW_PANEL_WIDTH = 280;
    constexpr ludus::foundation::int32 NARROW_PANEL_HEIGHT = 480;
    page->resize(NARROW_PANEL_WIDTH, NARROW_PANEL_HEIGHT);
    page->show();
    UpdateShaderInterfaceView(*text, QStringLiteral("main_shaders/generate.slang"), declarations);
    QApplication::processEvents();

    QLineEdit* searchOrNull = page->findChild<QLineEdit*>(QStringLiteral("shaderApiSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("SampleLight("));
    QApplication::processEvents();
    const QPixmap rendered = page->grab();
    CHECK(rendered.isNull() == false);

    CHECK(text->horizontalScrollBar()->maximum() == 0);
    CHECK(text->horizontalScrollBar()->value() == 0);

    const ludus::foundation::int32 viewportWidth = text->viewport()->width();
    REQUIRE(viewportWidth > 0);
    const QTextBlock matchedBlock = text->textCursor().block();
    REQUIRE(matchedBlock.isValid() == true);
    const QTextLayout* layoutOrNull = matchedBlock.layout();
    REQUIRE(layoutOrNull != nullptr);
    REQUIRE(layoutOrNull->lineCount() > 0);
    for (ludus::foundation::int32 lineIndex = 0; lineIndex < layoutOrNull->lineCount(); ++lineIndex)
    {
        const QTextLine visualLine = layoutOrNull->lineAt(lineIndex);
        CHECK(visualLine.naturalTextWidth() <= static_cast<qreal>(viewportWidth));
    }
}

TEST_CASE("Shader API scopes a shared file to the stage's program", "[editor][shader-api]")
{
    const QByteArray manifest = QByteArrayLiteral(
        R"({"programs":[{"id":"First","function":"FirstEntry","source":"kernels.lusl","stage":"compute"},)"
        R"({"id":"Second","function":"SecondEntry","source":"kernels.lusl","stage":"compute"}]})");
    const QString source = QStringLiteral("kernels.lusl");
    const QString selected = DescribeShaderInterface(manifest, source, {}, {}, QStringLiteral("Second"));
    CHECK(selected.contains(QStringLiteral("SecondEntry")) == true);
    CHECK(selected.contains(QStringLiteral("FirstEntry")) == false);
    CHECK(DescribeShaderInterface(manifest, source).contains(QStringLiteral("FirstEntry")) == true);
}
